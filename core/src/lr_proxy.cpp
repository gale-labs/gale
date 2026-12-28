// The proxy itself: listener, request pipeline, failover, SSE relay, telemetry.
//
// One design note the rest of the file follows from. Streaming failover has a
// constraint ordinary failover does not: once the client has received a byte of
// a streamed answer that answer is committed, because a retry would append the
// second attempt's tokens to the first's inside the same response body. So the
// gate sits at the response headers. An attempt may fail over only if it fails
// *before* headers arrive — connection error, timeout, or a retryable status.
// After that the stream belongs to the client and nothing is retried.
//
// That is why the upstream leg runs on its own thread while the server's thread
// holds the downstream sink, and why the two are joined by a bounded queue
// rather than a plain call.
module;

#include "lr_http.h"
#include <openssl/pem.h>
#include <openssl/err.h>

module gale.core;

import std;
import nlohmann.json;

#include "lr_tls.h"
#include "lr_http_tls.h"
#include "lr_proxy_internal.h"

namespace gale {
using namespace proxy_detail;

namespace proxy_detail {

HealthProbe healthProbeFor(std::string_view path) {
    if (path == "/health" || path == "/health/live") {
        return HealthProbe::Live;
    }
    if (path == "/health/ready") {
        return HealthProbe::Ready;
    }
    return HealthProbe::None;
}

std::string errorText(h::Error error) {
    switch (error) {
    case h::Error::Success: return "success";
    case h::Error::Unknown: return "unknown error";
    case h::Error::Connection: return "connection failed";
    case h::Error::BindIPAddress: return "cannot bind local address";
    case h::Error::Read: return "read error";
    case h::Error::Write: return "write error";
    case h::Error::ExceedRedirectCount: return "too many redirects";
    case h::Error::Canceled: return "canceled";
    case h::Error::SSLConnection: return "TLS handshake failed";
    case h::Error::SSLLoadingCerts: return "cannot load CA certificates";
    case h::Error::SSLServerVerification: return "upstream certificate rejected";
    case h::Error::SSLServerHostnameVerification: return "upstream certificate hostname mismatch";
    case h::Error::Compression: return "compression error";
    case h::Error::ConnectionTimeout: return "connection timed out";
    case h::Error::ProxyConnection: return "proxy connection failed";
    case h::Error::ConnectionClosed: return "upstream closed the connection";
    case h::Error::Timeout: return "upstream timed out";
    case h::Error::ResourceExhaustion: return "out of resources";
    case h::Error::UnsupportedContentEncoding: return "unsupported content encoding";
    default: return "transport error";
    }
}

bool ciEqual(std::string_view a, std::string_view b) {
    return a.size() == b.size() && toLower(a) == toLower(b);
}

bool safeAdminWrite(const h::Request &req) {
    if (req.method == "GET" || req.method == "HEAD" || req.method == "OPTIONS") return true;
    if (toLower(req.get_header_value("Sec-Fetch-Site")) == "cross-site") return false;
    if (!req.has_header("Origin")) return true; // CLI and non-browser admin clients.
    const std::string origin = toLower(trim(req.get_header_value("Origin")));
    const auto scheme_end = origin.find("://");
    if (scheme_end == std::string::npos) return false;
    const auto scheme = origin.substr(0, scheme_end);
    if (scheme != "http" && scheme != "https") return false;
    const std::string transport = req.ssl != nullptr ? "https" : "http";
    if (scheme != transport && !(transport == "http" && scheme == "https" &&
                                toLower(req.get_header_value("X-Forwarded-Proto")) == "https")) return false;
    const std::string authority = origin.substr(scheme_end + 3);
    if (authority.empty() || authority.find_first_of("/@?#\\ \t\r\n") != std::string::npos) return false;
    const auto canonical = [&scheme](std::string host) {
        const std::string port = scheme == "https" ? ":443" : ":80";
        if (endsWith(host, port)) host.resize(host.size() - port.size());
        return host;
    };
    // Use the actual HTTP authority so a same-origin reverse proxy remains usable.
    return canonical(authority) == canonical(toLower(trim(req.get_header_value("Host"))));
}

bool headerExists(const std::vector<std::pair<std::string, std::string>> &headers,
                  std::string_view name) {
    return std::ranges::any_of(headers, [name](const auto &entry) {
        return ciEqual(entry.first, name);
    });
}

std::string headerValue(const std::vector<std::pair<std::string, std::string>> &headers,
                        std::string_view name) {
    for (const auto &[key, value] : headers) {
        if (ciEqual(key, name)) {
            return value;
        }
    }
    return {};
}

std::string headerValue(const std::map<std::string, std::string> &headers,
                        std::string_view name) {
    for (const auto &[key, value] : headers) {
        if (ciEqual(key, name)) {
            return value;
        }
    }
    return {};
}

std::string stripTags(std::string_view html) {
    std::string out;
    bool in_tag = false;
    for (char c : html) {
        if (c == '<') {
            in_tag = true;
        } else if (c == '>') {
            in_tag = false;
            if (!out.empty() && out.back() != ' ') {
                out.push_back(' ');
            }
        } else if (!in_tag) {
            if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
                if (!out.empty() && out.back() != ' ') {
                    out.push_back(' ');
                }
            } else {
                out.push_back(c);
            }
        }
    }
    return trim(out);
}

std::string extractTagContent(std::string_view html, std::string_view tag) {
    const std::string lower = toLower(html);
    const std::string open = "<" + toLower(tag);
    const std::string close = "</" + toLower(tag) + ">";

    const std::size_t start = lower.find(open);
    if (start == std::string::npos) {
        return {};
    }
    const std::size_t open_close = html.find('>', start);
    if (open_close == std::string::npos) {
        return {};
    }
    const std::size_t end = lower.find(close, open_close + 1);
    if (end == std::string::npos) {
        return {};
    }
    return stripTags(html.substr(open_close + 1, end - open_close - 1));
}

bool isHopByHop(std::string_view name) {
    static constexpr std::array<std::string_view, 11> names{
        "connection",          "keep-alive", "proxy-authenticate", "proxy-authorization",
        "te",                  "trailer",    "transfer-encoding",  "upgrade",
        "content-length",      "content-encoding", "set-cookie",
    };
    return std::ranges::any_of(names, [name](std::string_view candidate) {
        return ciEqual(candidate, name);
    });
}

std::string contentTypeOf(const UpstreamResult &result) {
    if (const auto it = result.headers.find("content-type"); it != result.headers.end()) {
        return it->second;
    }
    return "application/json";
}

std::string contentTypeOf(const std::vector<std::pair<std::string, std::string>> &headers) {
    const std::string value = headerValue(headers, "content-type");
    return value.empty() ? std::string{"application/json"} : value;
}

json errorBody(std::string message, std::string type, std::string code) {
    json error = json::object();
    error["message"] = std::move(message);
    error["type"] = std::move(type);
    error["code"] = std::move(code);
    json root = json::object();
    root["error"] = std::move(error);
    return root;
}

void sendError(h::Response &res, int status, std::string message,
               std::string type, std::string code) {
    res.status = status;
    res.set_content(dumpJson(errorBody(std::move(message), std::move(type), std::move(code))),
                    "application/json");
}

std::int64_t currentProcessId() {
#ifdef _WIN32
    return static_cast<std::int64_t>(::GetCurrentProcessId());
#else
    return static_cast<std::int64_t>(::getpid());
#endif
}


std::string existingInstance(const ServerConfig &server,
                             const std::filesystem::path &pid_path) {
    const std::string &host = server.host;
    const int port = server.port;
    // 0.0.0.0 and :: are bind addresses, not destinations.
    const bool wildcard = host.empty() || host == "0.0.0.0" || host == "::" || host == "[::]";
    ServerConfig target = server;
    if (wildcard) target.host = (host == "::" || host == "[::]") ? "::1" : "127.0.0.1";
    h::Client client{serverBaseUrl(target)};
    if (!client.is_valid()) return {};
    applyAdminTransport(client, serverBaseUrl(target));
    client.set_connection_timeout(0, 400000);
    client.set_read_timeout(0, 400000);
    const auto res = client.Get("/health");
    if (!res || res->status != 200) {
        return {};
    }
    const std::string &body = res->body;
    if (body.find("\"status\"") == std::string::npos || body.find("ok") == std::string::npos) {
        return {};
    }

    // The pid file is a courtesy, not the detector: it is what turns "something
    // is there" into "that process is there".
    std::string holder;
    if (std::ifstream input{pid_path, std::ios::binary}; input) {
        const std::string text{std::istreambuf_iterator<char>{input},
                               std::istreambuf_iterator<char>{}};
        const json doc = json::parse(text, nullptr, false);
        if (!doc.is_discarded() && doc.is_object() && doc.value("pid", 0) > 0) {
            holder = std::format(" (pid {})", doc.value("pid", 0));
        }
    }
    return std::format("{}:{} already answers as a gale listener{}; refusing to share the "
                       "port — stop that instance, or serve this one on another port",
                       host, port, holder);
}

// The config is saved by writing a temp file in its own directory and renaming
// it (see ConfigStore::saveAs), so "can the config be saved" is really "does
// that directory accept a new file". Probed once when the path is chosen: the
// answer cannot change under a running process, and the console would rather
// know it up front than learn it from a 500 after the user clicks Save.
bool configTargetWritable(const std::string &path) {
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    std::filesystem::path destination = pathFromUtf8(path);
    if (const auto status = std::filesystem::symlink_status(destination, ec);
        !ec && std::filesystem::is_symlink(status)) {
        destination = std::filesystem::canonical(destination, ec);
        if (ec) {
            return false;
        }
    }
    // A path that names a directory is not writable as a file; saveAs refuses it
    // for the same reason, and the probe must not report otherwise just because
    // the directory's parent accepts a temp file.
    if (std::filesystem::is_directory(destination, ec)) {
        return false;
    }
    std::filesystem::path parent = destination.parent_path();
    if (parent.empty()) {
        parent = ".";
    }
    // A uniquely named temp file, then removed. The nonce is only there so a
    // stray probe can never be mistaken for, or clobber, a real file.
    const std::filesystem::path probe =
        parent / std::format(".gale-write-probe-{}",
                             std::chrono::steady_clock::now().time_since_epoch().count());
    std::ofstream output{probe, std::ios::binary | std::ios::trunc};
    if (!output) {
        return false;
    }
    output.close();
    std::filesystem::remove(probe, ec);
    return true;
}

// The listening process's own record: who is on this port, since when, and with
// which config. Written after the bind (the bound port is what identifies the
// instance) and removed by stop().
bool writePidFile(const std::filesystem::path &path, const ServerConfig &server,
                  const std::string &config_path) {
    // Called from start(), above which there is no handler: an exception here
    // would abort a proxy that has already bound its port and is about to
    // serve. `dumpJson` cannot throw on the bytes any more, but this stays
    // because the file is a courtesy — the same reason the failed-open branch
    // below returns false rather than failing the start.
    try {
        std::error_code ec;
        if (!path.parent_path().empty()) {
            std::filesystem::create_directories(path.parent_path(), ec);
        }
        json doc = json::object();
        doc["pid"] = static_cast<std::int64_t>(currentProcessId());
        doc["port"] = server.port;
        doc["base_url"] = serverBaseUrl(server);
        doc["started_unix"] = nowUnix();
        doc["config"] = config_path;
        std::ofstream output{path, std::ios::binary | std::ios::trunc};
        if (!output) {
            return false; // a courtesy file is never a reason to refuse to listen
        }
        const std::string text = dumpJson(doc, 2) + "\n";
        output.write(text.data(), static_cast<std::streamsize>(text.size()));
        output.flush();
        return static_cast<bool>(output);
    } catch (const std::exception &) {
        return false;
    } catch (...) {
        return false;
    }
}

} // namespace proxy_detail

AppConfig ProxyServer::Impl::snapshotConfig() const {
    std::scoped_lock lock{config_mutex};
    return config;
}

std::pair<AppConfig, std::uint64_t> ProxyServer::Impl::snapshotConfigRevision() const {
    std::scoped_lock lock{config_mutex};
    return {config, config_revision};
}

std::uint64_t ProxyServer::Impl::configRevision() const {
    std::scoped_lock lock{config_mutex};
    return config_revision;
}

std::string ProxyServer::Impl::configPath() const {
    std::scoped_lock lock{config_mutex};
    return config_path;
}

bool ProxyServer::Impl::configWritable() const {
    std::scoped_lock lock{config_mutex};
    return config_writable;
}

void ProxyServer::Impl::scheduleShutdown(ProxyServer *owner) {
    std::scoped_lock lock{shutdown_mutex};
    if (shutdown_scheduled) {
        return;
    }
    shutdown_scheduled = true;
    shutdown_thread = std::thread([owner] {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        owner->stop();
    });
}

void ProxyServer::Impl::joinShutdownThread() {
    std::thread thread;
    {
        std::scoped_lock lock{shutdown_mutex};
        if (!shutdown_thread.joinable() ||
            shutdown_thread.get_id() == std::this_thread::get_id()) {
            return;
        }
        thread = std::move(shutdown_thread);
    }
    thread.join();
    std::scoped_lock lock{shutdown_mutex};
    shutdown_scheduled = false;
}

void ProxyServer::Impl::setConfigPath(std::string path) {
    const bool writable = configTargetWritable(path);
    std::scoped_lock lock{config_mutex};
    config_path = std::move(path);
    config_writable = writable;
}

// ── auth ─────────────────────────────────────────────────────────────────

std::string ProxyServer::Impl::requestKey(const h::Request &req) {
    std::map<std::string, std::string, std::less<>> headers;
    for (const auto &[name, value] : req.headers) {
        headers.emplace(toLower(name), value);
    }
    return extractApiKey(headers);
}


// Single-user admission. Configured carriers: `server.api_key` is the one
// credential this build knows. When it is empty the listener is open — the
// documented behaviour, because binding to loopback is already the boundary
// on a machine with one operator.
bool ProxyServer::Impl::authorized(const AppConfig &cfg, const h::Request &req) {
    if (cfg.server.api_key.empty()) return true;
    const std::string expected = resolveSecret(cfg.server.api_key);
    // A configured reference resolving to nothing is not an open listener.
    return !expected.empty() && secureEquals(expected, requestKey(req));
}

bool ProxyServer::Impl::admitClient(const h::Request &req, h::Response &res, RequestContext &ctx) {
    if (authorized(ctx.config, req)) return true;
    sendError(res, 401, "missing or invalid API key; send `Authorization: Bearer <key>`",
              "authentication_error", "invalid_api_key");
    return false;
}

void ProxyServer::Impl::applyCors(const h::Request &req, h::Response &res) {
    res.set_header("Access-Control-Allow-Origin", "*");
    const std::string requested = req.get_header_value("Access-Control-Request-Headers");
    if (req.method == "OPTIONS" && !requested.empty()) {
        res.set_header("Access-Control-Allow-Headers", requested);
        res.set_header("Vary", "Access-Control-Request-Headers");
    } else {
        res.set_header("Access-Control-Allow-Headers",
                       "Authorization, Content-Type, x-api-key, openai-beta, openai-organization, "
                       "anthropic-version, anthropic-beta");
    }
    res.set_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
    res.set_header("Access-Control-Max-Age", "86400");
}

// ─────────────────────────────────────────────────────────────────────────────
// ProxyServer
// ─────────────────────────────────────────────────────────────────────────────

ProxyServer::ProxyServer() : impl_(std::make_unique<Impl>()) {}

ProxyServer::~ProxyServer() {
    stop();
    // Belt and braces: stop() returns early when it already ran, so join the
    // plugin update worker here too — it must never outlive the plugins it
    // touches.
    if (impl_) impl_->stopPluginUpdates();
}

bool ProxyServer::running() const {
    return impl_->running.load();
}

std::string ProxyServer::boundAddress() const {
    std::scoped_lock lock{impl_->config_mutex};
    return impl_->bound_server.host;
}

int ProxyServer::boundPort() const {
    return impl_->bound_port.load();
}

void ProxyServer::setConfigPath(std::string path) {
    impl_->setConfigPath(std::move(path));
}

std::expected<void, std::string> ProxyServer::start(const AppConfig &config) {
    ensureLocalTimezone();
    if (impl_->running.load()) {
        return std::unexpected(std::string{"server is already running"});
    }

    // TLS is a startup invariant, including --force: invalid credentials must
    // never silently turn a requested HTTPS listener into plaintext HTTP.
    impl_->js_plugins.reload(impl_->jsDirectory());
    for (const auto &issue : impl_->validateActiveConfig(config).issues) {
        if (issue.level == ValidationIssue::Level::Error &&
            (startsWith(issue.path, "server.tls_") || issue.path.ends_with(".protocol"))) {
            return std::unexpected(issue.path + ": " + issue.message);
        }
    }
    {
        std::scoped_lock lock{impl_->config_mutex};
        impl_->config = config;
        impl_->bound_server = config.server;
    }
    impl_->workbuddy_catalogs.clear();
    impl_->plugin_logins.setStoragePath(impl_->configPath());
    impl_->restoreWorkBuddy(config);
    impl_->router.setConfig(config);
    // The gates are configured here as well as in applyConfig(), because start()
    // does not go through applyConfig() and a freshly started server must not
    // run with the previous process's limits — or, on a first start, with none.
    impl_->upstream_limiter.setConfig(config);
    impl_->response_cache.configure(config.server.response_cache_ttl_sec,
                                   config.server.response_cache_max_entries);
    impl_->traffic_bucket_sec = std::clamp(config.server.traffic_bucket_sec, 60, 86400);
    impl_->traffic_bucket_count =
        static_cast<std::size_t>(std::clamp(config.server.traffic_bucket_count, 2, 10000));
    {
        std::scoped_lock lock{impl_->otlp_mutex};
        impl_->otlp_endpoint = config.server.otlp_endpoint;
    }
    {
        std::scoped_lock lock{impl_->telemetry_mutex};
        impl_->log.setCapacity(static_cast<std::size_t>(std::max(16, config.server.log_capacity)));
        impl_->log_generation = hexId(8);
    }
    impl_->setPersistence(config.server.persist_telemetry);
    // A verified health probe produces a friendlier diagnostic than bind's
    // address-in-use error; exclusive socket options below remain authoritative.
    if (config.server.port != 0) {
        const std::filesystem::path pid_path = defaultPidPath(config.server.port);
        if (const std::string clash = existingInstance(config.server, pid_path);
            !clash.empty()) {
            return std::unexpected(clash);
        }
    }
    impl_->stopping.store(false);
    // A restarted server must run its periodic plugin checks again: the previous
    // stop() left this flag set, and startPluginUpdates() would then spin up a
    // worker that exits on its first tick.
    impl_->plugin_update_stop.store(false, std::memory_order_relaxed);

    if (config.server.tls_cert_file.empty()) {
        impl_->server = std::make_unique<h::Server>();
    } else {
        // Load PEM through native filesystem paths on all platforms, retaining
        // the chain and never handing OpenSSL a lossy ANSI filename.
        const auto cert_path = pathFromUtf8(config.server.tls_cert_file);
        const auto key_path = pathFromUtf8(config.server.tls_key_file);
        impl_->server = std::make_unique<h::SSLServer>([cert_path, key_path](h::tls::ctx_t context) {
            auto *ctx = static_cast<SSL_CTX *>(context);
            SSL_CTX_set_default_passwd_cb(ctx, [](char *, int, int, void *) -> int { return 0; });
            return detail::loadCertificateChain(ctx, cert_path) && detail::loadPrivateKey(ctx, key_path);
        });
        if (!impl_->server->is_valid()) {
            return std::unexpected(std::string{"cannot initialize HTTPS listener from TLS files"});
        }
    }
    auto &server = *impl_->server;
    // Do not share the listening port, even when a TLS probe cannot verify an
    // existing instance's private CA. SO_REUSEADDR still permits quick restarts.
    server.set_socket_options([](auto sock) {
        int yes = 1;
#ifdef _WIN32
        setsockopt(sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&yes), sizeof(yes));
#else
        setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&yes), sizeof(yes));
#endif
    });
    server.set_payload_max_length(kMaxRequestBody);
    server.set_keep_alive_max_count(64);
    // SSE is the leg this whole proxy exists for, and it is the one leg that
    // writes a burst of tiny payloads back to back. With Nagle on (httplib's
    // default) the first chunk leaves immediately and every following one waits
    // for the previous to be ACKed; a client that delays that ACK — the default
    // on Linux and Windows — then adds its timer to every single chunk. Measured
    // on loopback against a relay that answers in 0.1 ms: the buffered path
    // (one large write) stays at 0.7 ms, the streamed path sat at 42 ms for the
    // whole answer, and the same stream dropped to 0.9 ms the moment the client
    // ACKed immediately. The cost is a handful of extra small packets per
    // answer, which is exactly what the proxy already emits one frame at a time.
    server.set_tcp_nodelay(true);
    // httplib >=0.64 compresses JSON responses by default when a client advertises
    // gzip. Keep loopback gateway responses uncompressed so local UI transports
    // (such as HuxerUI/libsoup3) and SDKs never hit transport compression mismatches.
    server.set_compress(false);
    // 0 means "no write deadline". A streamed answer can legitimately idle for
    // a long time between tokens, and a write timeout would cut it off.
    server.set_write_timeout(0, 0);

    server.set_pre_routing_handler([this](const h::Request &req, h::Response &res) {
        // CORS belongs to the client-facing API only. `Access-Control-Allow-Origin: *`
        // on the management surface would let any page the operator visits read
        // this proxy's log — which can hold prompts — and POST /shutdown.
        if (startsWith(req.path, kAdminPrefix)) {
            res.set_header("Cache-Control", "no-store");
        } else {
            Impl::applyCors(req, res);
        }
        if (startsWith(req.path, kAdminPrefix) && !safeAdminWrite(req)) {
            sendError(res, 403, "cross-origin management writes are not allowed",
                      "authentication_error", "cross_origin_admin_request");
            return h::Server::HandlerResponse::Handled;
        }
        if (req.method == "OPTIONS") {
            res.status = 204;
            return h::Server::HandlerResponse::Handled;
        }
        // Liveness answers unauthenticated, as both protocol documents promise:
        // whatever runs a healthcheck does not carry the operator's key.
        if (healthProbeFor(req.path) != HealthProbe::None && req.method == "GET") {
            return h::Server::HandlerResponse::Unhandled;
        }
        if (Impl::authorized(impl_->snapshotConfig(), req)) {
            return h::Server::HandlerResponse::Unhandled;
        }
        sendError(res, 401, "missing or invalid API key; send `Authorization: Bearer <key>`",
                  "authentication_error", "invalid_api_key");
        return h::Server::HandlerResponse::Handled;
    });

    server.set_exception_handler(
        [](const h::Request &, h::Response &res, std::exception_ptr ep) {
            std::string detail = "unknown error";
            try {
                std::rethrow_exception(ep);
            } catch (const std::exception &ex) {
                detail = ex.what();
            } catch (...) {
            }
            sendError(res, 500, std::format("gale internal error: {}", detail),
                      "internal_error", "internal_error");
        });

    server.set_error_handler([](const h::Request &, h::Response &res) {
        // A provider-backed response owns its own framing: injecting a body
        // here would leave httplib with a Content-Length and a live content
        // provider at the same time, and it resolves that contradiction by
        // taking the Content-Length path — where the provider's sink has no
        // done() callback. Both conditions matter.
        if (res.body.empty() && !res.content_provider_) {
            const int status = res.status > 0 ? res.status : 500;
            sendError(res, status, "the request could not be routed", "invalid_request_error",
                      "not_found");
        }
    });


    impl_->registerApiRoutes();
    impl_->registerPluginRoutes(*this);
    impl_->registerAdminRoutes(*this);

    // ── bind ────────────────────────────────────────────────────────────────

    const std::string host = config.server.host;
    int bound = 0;
    if (config.server.port == 0) {
        bound = server.bind_to_any_port(host);
        if (bound <= 0) {
            return std::unexpected(std::format("cannot bind {}:0 — no free port", host));
        }
    } else {
        if (!server.bind_to_port(host, config.server.port)) {
            return std::unexpected(std::format(
                "cannot bind {}:{} — {} (is another gale already listening?)", host,
                config.server.port, std::strerror(errno)));
        }
        bound = config.server.port;
    }
    impl_->bound_port.store(bound);
    {
        std::scoped_lock lock{impl_->config_mutex};
        impl_->bound_server.port = bound;
    }
    // The telemetry file belongs to the instance, and the port is what names it.
    // Computed here rather than before the bind for two reasons: a config asking
    // for port 0 has no name until the kernel picks one, and the accept loop has
    // not started yet, so nothing can be counted before the previous run's
    // numbers are back in place.
    //
    // Read once per process: a later start() (the console's Stop then Start)
    // already holds this process's telemetry in memory, and re-reading the file
    // would drag the counters backwards.
    impl_->state_path = defaultTelemetryPath(bound);
    if (!impl_->state_restored) {
        impl_->state_restored = true;
        impl_->loadState();
    }
    // Named by the port actually bound: a config asking for port 0 is otherwise
    // unidentifiable, and the file is what a later start reads to name the
    // process holding the port it wants.
    const std::filesystem::path pid_path = defaultPidPath(bound);
    auto listening = config.server;
    listening.port = bound;
    if (writePidFile(pid_path, listening, impl_->configPath())) {
        impl_->pid_path = pid_path;
    }
    impl_->started_unix = nowUnix();
    impl_->running.store(true);

    impl_->runner = std::thread([this] {
        impl_->server->listen_after_bind();
        impl_->running.store(false);
    });
    impl_->server->wait_until_ready();

    if (!impl_->running.load()) {
        if (impl_->runner.joinable()) {
            impl_->runner.join();
        }
        return std::unexpected(std::string{"the accept loop stopped during startup"});
    }

    impl_->recordSystem("listening on " + snapshot().base_url);
    impl_->startJsUsage();
    impl_->startPluginUpdates();
    // Remember what the config file looks like now, so that a change is a change.
    impl_->rememberConfigStamp();
    // Started last: everything above can still fail and return, and a flusher
    // is only wanted once there is a server whose telemetry it can write.
    impl_->startFlusher();
    return {};
}

void ProxyServer::stop() {
    if (!impl_) {
        return;
    }
    const bool shouldStop = !impl_->stopping.exchange(true);
    if (!shouldStop) {
        impl_->joinShutdownThread();
        return;
    }
    // A ProxyServer that was constructed but never started has no httplib Server
    // to stop. This is not a hypothetical edge: the console builds one at
    // startup and only creates the listener when the user presses Start, so
    // reaching through a null unique_ptr here crashed on every clean exit that
    // had not started a server first. The exchange above is what makes the
    // second stop() call (from the destructor) a no-op.
    if (!impl_->server) {
        impl_->running.store(false);
        // Nothing was ever started, so there is nothing to write; this is also
        // the branch the destructor takes for a console that never pressed
        // Start.
        impl_->joinFlusher();
        impl_->stopPluginUpdates();
        impl_->joinShutdownThread();
        return;
    }

    impl_->server->stop();
    if (impl_->runner.joinable()) {
        impl_->runner.join();
    }
    // Released rather than kept: the socket is closed, the accept loop is
    // joined, and no handler can run again, so holding the object would only
    // pin a decommissioned listener and its address for the process lifetime.
    impl_->server.reset();
    impl_->running.store(false);
    // The listener is gone, so the record of it should be too — a stale file
    // would otherwise be indistinguishable from one whose process is hung.
    if (!impl_->pid_path.empty()) {
        std::error_code ec;
        std::filesystem::remove(impl_->pid_path, ec);
        impl_->pid_path.clear();
    }
    impl_->recordSystem("stopped");
    // Last, so the entry above is part of what gets written, and so no thread is
    // still holding the document when the object goes away.
    impl_->stopFlusher();
    impl_->stopJsUsage();
    impl_->stopPluginUpdates();
    impl_->plugin_logins.clear();
    detail::closeIdleUpstreamConnections();
    impl_->joinShutdownThread();
}

void ProxyServer::updateConfig(const AppConfig &config) {
    std::scoped_lock write{impl_->config_write_mutex};
    ValidationReport plugin_report;
    impl_->validatePluginProviders(config, plugin_report);
    if (!plugin_report.ok()) {
        impl_->recordSystem(plugin_report.issues.front().message, "warn");
        return;
    }
    impl_->applyConfig(config);
}

AppConfig ProxyServer::config() const {
    return impl_->snapshotConfig();
}

} // namespace gale
