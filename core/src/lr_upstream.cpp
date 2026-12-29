// The single-hop upstream call. Nothing here knows about routes or failover —
// it takes one relay and one request and reports what came back, which is what
// makes it reusable for both the proxy's per-attempt work and the console's
// "Test" button.
module;

#include "lr_http.h"
#include <openssl/pem.h>
#include <openssl/err.h>

module gale.core;

import std;
import nlohmann.json;

#include "lr_tls.h"
#include "lr_http_tls.h"
#include "lr_js_plugins.h"
#include "lr_plugin_login.h"

namespace gale {

namespace {

namespace h = httplib;
using json = nlohmann::json;

bool ciEqual(std::string_view a, std::string_view b) {
    return a.size() == b.size() && toLower(a) == toLower(b);
}

// Ordered, case-insensitively de-duplicated header list. A relay's own
// `headers` map must be able to override the defaults (some relays want a
// custom auth header instead of a bearer), and httplib's `Headers` is a
// multimap that would happily send both.
class HeaderSet {
public:
    void put(std::string key, std::string value) {
        for (auto &entry : entries_) {
            if (ciEqual(entry.first, key)) {
                entry.second = std::move(value);
                return;
            }
        }
        entries_.emplace_back(std::move(key), std::move(value));
    }

    void putIfAbsent(std::string key, std::string value) {
        for (const auto &entry : entries_) {
            if (ciEqual(entry.first, key)) {
                return;
            }
        }
        entries_.emplace_back(std::move(key), std::move(value));
    }

    bool has(std::string_view key) const {
        return std::ranges::any_of(entries_, [key](const auto &entry) {
            return ciEqual(entry.first, key);
        });
    }

    h::Headers toHttplib() const {
        h::Headers out;
        for (const auto &[key, value] : entries_) {
            out.emplace(key, value);
        }
        return out;
    }

    std::map<std::string, std::string, std::less<>> toMap() const {
        std::map<std::string, std::string, std::less<>> out;
        for (const auto &[key, value] : entries_) {
            out.emplace(toLower(key), value);
        }
        return out;
    }

private:
    std::vector<std::pair<std::string, std::string>> entries_;
};

// The real builder. It needs the method, the path and the body because a SigV4
// signature covers all three — an auth layer that only saw the provider could
// not sign a Bedrock request at all, and one that signed a different path than
// the request carries would produce a signature the relay rejects.
std::expected<HeaderSet, std::string> buildHeaders(
    const ProviderConfig &provider, std::string_view accept, std::string_view method,
    std::string_view path, std::string_view body, double now_unix,
    const std::vector<std::pair<std::string, std::string>> &plugin_headers = {}) {
    HeaderSet headers;
    headers.put("Content-Type", "application/json");
    headers.put("Accept", std::string{accept});
    headers.put("User-Agent", std::string{kUserAgent});

    // Plugin-supplied headers remain strictly literal (never run resolveSecret)
    // and stay subordinate to host authentication and operator provider.headers.
    for (const auto &[name, value] : plugin_headers) {
        if (detail::isPluginHeader(name) && detail::isPluginHeaderValue(value)) {
            headers.put(name, value);
        }
    }

    auto auth = upstreamAuthHeaders(provider, method, path, body, now_unix);
    if (!auth) {
        return std::unexpected(auth.error());
    }
    for (const auto &header : *auth) {
        headers.put(header.name, header.value);
    }
    // Relays with a non-bearer scheme express it here; `put` means their
    // Authorization replaces the default rather than joining it.
    for (const auto &[name, value] : provider.headers) {
        if (!name.empty()) {
            headers.put(name, isSecretReference(value) ? resolveSecret(value) : value);
        }
    }
    return headers;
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
    case h::Error::UnsupportedMultipartBoundaryChars: return "unsupported multipart boundary";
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

// `data[].id` is the OpenAI shape. A relay that answers with a bare array, or
// with `models[].name`, is still read — the point of a probe is discovery, not
// strictness.
std::vector<std::string> parseModelIds(std::string_view body) {
    std::vector<std::string> out;
    const json root = json::parse(body, nullptr, false);
    if (root.is_discarded()) {
        return out;
    }

    const json *list = nullptr;
    if (root.is_array()) {
        list = &root;
    } else if (root.is_object()) {
        for (const char *key : {"data", "models"}) {
            if (const auto it = root.find(key); it != root.end() && it->is_array()) {
                list = &*it;
                break;
            }
        }
    }
    if (list == nullptr) {
        return out;
    }

    for (const auto &item : *list) {
        if (item.is_string()) {
            std::string id = item.get<std::string>();
            if (startsWith(id, "models/")) {
                id = id.substr(7);
            }
            out.push_back(std::move(id));
            continue;
        }
        if (!item.is_object()) {
            continue;
        }
        for (const char *key : {"id", "name", "model"}) {
            if (const auto it = item.find(key); it != item.end() && it->is_string()) {
                std::string id = it->get<std::string>();
                if (startsWith(id, "models/")) {
                    id = id.substr(7);
                }
                out.push_back(std::move(id));
                break;
            }
        }
    }
    std::ranges::sort(out);
    out.erase(std::ranges::unique(out).begin(), out.end());
    return out;
}

// ── upstream proxy ───────────────────────────────────────────────────────────
//
// A relay behind a corporate network is reached through a proxy, and every
// request gale makes has to go the same way. The proxy is a property of
// the machine rather than of a relay, so it comes from the environment (see
// resolveUpstreamProxy) and not from the config file.
//
// Applied to the client once, at construction, which is why it belongs in
// configure() beside the timeouts and the trust store: a client is built,
// configured and then pooled, and the pool key covers everything configure()
// reads so an edited environment never silently reuses a socket dialled a
// different way.
//
// Deliberately NOT cached in a function-local static. configure() runs once per
// client construction rather than once per request, so caching would buy
// nothing, and a frozen first read is untestable: a test could never point the
// proxy at a stub after an earlier call had resolved the environment to empty.

// A malformed proxy variable is worth saying out loud exactly once — the
// alternative is an operator wondering why their proxy is being ignored. There
// is no logger in core, and this is a startup-shaped diagnostic rather than a
// per-request one, so it goes to stderr. `std::cerr`, not std::println(stderr,
// ...): the latter does not compile against this toolchain's libc++ when the
// unit has done `import std;`.
void reportProxyWarningOnce(const std::string &warning) {
    if (warning.empty()) {
        return;
    }
    static std::once_flag reported;
    std::call_once(reported, [&warning] {
        std::cerr << "gale: " << warning << '\n';
    });
}

void configure(h::Client &client, const ProviderConfig &provider) {
    reportProxyWarningOnce(resolveUpstreamProxy().warning);
    // A relay URL is an explicit credential boundary. Even a same-host HTTP
    // redirect can downgrade TLS or select another account; httplib strips only
    // generic Authorization/Cookie on cross-origin redirects, not API-key or
    // operator-defined credentials. Require the operator to configure the final
    // URL instead of replaying prompts and credentials to a Location target.
    client.set_follow_location(false);
    // Blocking mode: the proxy's own worker thread is the concurrency unit, so
    // httplib should not peel off a second one per request.
    client.set_connection_timeout(provider.connect_timeout_sec, 0);
    client.set_read_timeout(provider.timeout_sec, 0);
    client.set_write_timeout(provider.timeout_sec, 0);
    client.set_keep_alive(true);
    // The same Nagle problem as the server socket, on the leg that carries the
    // request. A chat request goes out as a header block followed by the body;
    // with Nagle on, the second write waits for the first to be ACKed, and a
    // relay that delays that ACK adds its timer before the body has even
    // arrived. Measured on loopback against a stub answering in 0.1 ms: 0.7 ms
    // with TCP_NODELAY, 42 ms without — and every request paid it, buffered
    // ones included, which is what made it read as a proxy-wide latency floor
    // rather than a streaming quirk.
    client.set_tcp_nodelay(true);
    // Tunnelling. httplib sends CONNECT for an https upstream and an absolute
    // request line for an http one, and re-dials the proxy on its own after a
    // pooled socket dies, so nothing here has to know which leg it is on.
    if (const UpstreamProxy proxy = resolveUpstreamProxy(); proxy.enabled) {
        reportProxyWarningOnce(proxy.warning);
        client.set_proxy(proxy.host, proxy.port);
        if (!proxy.username.empty()) {
            client.set_proxy_basic_auth(proxy.username, proxy.password);
        }
        // A local relay or a loopback OTLP collector must not be tunnelled,
        // which is what NO_PROXY is for; the empty list leaves the proxy
        // applied to every host, as before.
        if (const auto no_proxy = resolveNoProxyList(); !no_proxy.empty()) {
            client.set_no_proxy(no_proxy);
        }
    }
    // An enterprise relay behind a private CA is the one case where the trust
    // store is a decision rather than a default; GALE_CA_BUNDLE covers it,
    // and resolveCaBundle() covers the far more common case of mcpp's
    // source-built OpenSSL not knowing where this machine keeps its roots.
    std::string root, prefix, scheme;
    if (splitBaseUrl(provider.base_url, root, prefix, scheme) && scheme == "https") {
        if (const auto bundle = resolveCaBundle(); !bundle.empty()) detail::applyCaBundle(client, bundle);
        client.enable_server_certificate_verification(true);
        client.enable_server_hostname_verification(true);
    }
}

// ── upstream connection reuse ────────────────────────────────────────────────
//
// Dialing a fresh TLS connection for every chat request costs a full handshake
// in front of a call that may take a second — real money on a proxy whose whole
// job is forwarding HTTP. Reusing the socket is the obvious fix, but httplib's
// blocking Client owns exactly ONE socket and asserts that concurrent requests
// on it come from the same thread. Share idle connections across workers,
// never an in-flight client. The stream reader and downstream sink can both
// retain a lease, so return it only when the last handle goes away.
using PoolClock = std::chrono::steady_clock;
struct PoolEntry {
    std::string key;
    std::shared_ptr<h::Client> client;
    PoolClock::time_point released{};
    bool busy = true;
};

struct ConnectionPool {
    std::mutex mutex;
    std::list<std::shared_ptr<PoolEntry>> entries;
};

ConnectionPool &connectionPool() {
    static ConnectionPool pool;
    return pool;
}

struct ClientLease {
    std::shared_ptr<PoolEntry> entry;
    ~ClientLease() {
        if (!entry) return;
        std::scoped_lock lock{connectionPool().mutex};
        entry->released = PoolClock::now();
        entry->busy = false;
    }
};

constexpr std::size_t kMaxPooledConnections = 128;
constexpr std::size_t kMaxPooledPerKey = 20;
constexpr auto kIdleLifetime = std::chrono::seconds{90};

std::string poolKey(std::string_view root, const ProviderConfig &provider) {
    // The proxy belongs in the key for the same reason the timeouts do: it
    // changes which socket is dialled, so a client configured against a
    // different proxy is a different connection and not a cache hit.
    //
    // NO_PROXY belongs in it for a sharper reason: it decides whether the proxy
    // applies to a *particular host* at all. Leaving it out made a client built
    // while NO_PROXY was unset (proxy applied to everything) a cache hit for a
    // request that should have bypassed the proxy — the bypass would silently
    // not happen, which is the direction that costs a tunnelled loopback call.
    const UpstreamProxy proxy = resolveUpstreamProxy();
    std::string proxy_part;
    if (proxy.enabled) {
        // The password is deliberately NOT part of the key. It does not change
        // which socket is dialled — CONNECT authenticates once, on a connection
        // that is then reused — and a map key is a long-lived string that has no
        // business holding a credential. Host, port and username are what
        // distinguish one proxy endpoint from another.
        proxy_part = std::format("{}://{}@{}:{}", proxy.scheme, proxy.username, proxy.host,
                                 proxy.port);
        for (const auto &pattern : resolveNoProxyList()) {
            proxy_part += ',';
            proxy_part += pattern;
        }
    }
    return std::format("{}|{}|{}|{}|{}", root, provider.connect_timeout_sec,
                       provider.timeout_sec, pathToUtf8(resolveCaBundle()), proxy_part);
}

// Move evicted clients out of the mutex before TLS shutdown or destruction.
template<class Predicate>
void removeConnections(Predicate selected) {
    auto &pool = connectionPool();
    decltype(pool.entries) removed;
    std::scoped_lock lock{pool.mutex};
    for (auto it = pool.entries.begin(); it != pool.entries.end();) {
        auto current = it++;
        const auto &entry = **current;
        if (selected(entry))
            removed.splice(removed.end(), pool.entries, current);
    }
}

void evictClient(const h::Client *failed) {
    removeConnections([&](const PoolEntry &entry) { return entry.client.get() == failed; });
}

std::shared_ptr<h::Client> acquireClientHandle(std::string_view root,
                                               const ProviderConfig &provider,
                                               const std::string &key, bool fresh = false) {
    auto &pool = connectionPool();
    auto lease = std::make_shared<ClientLease>();
    decltype(pool.entries) removed;
    {
        std::scoped_lock lock{pool.mutex};
        const auto now = PoolClock::now();
        for (auto it = pool.entries.begin(); it != pool.entries.end();) {
            auto current = it++;
            auto &entry = **current;
            if (entry.busy) continue;
            if (now - entry.released >= kIdleLifetime) {
                removed.splice(removed.end(), pool.entries, current);
            } else if (!fresh && entry.key == key &&
                       (!lease->entry || entry.released > lease->entry->released)) {
                lease->entry = *current;
            }
        }
        if (lease->entry) {
            lease->entry->busy = true;
            return {lease, lease->entry->client.get()};
        }
    }
    // Configure outside the lock. Capacity limits retained sockets, never
    // parallelism: overflow clients remain private to their caller.
    auto client = std::make_shared<h::Client>(std::string{root});
    if (!client->is_valid()) return client;
    configure(*client, provider);
    auto entry = std::make_shared<PoolEntry>(key, client);
    std::scoped_lock lock{pool.mutex};
    if (std::ranges::count_if(pool.entries, [&](const auto &e) { return e->key == key; })
        >= kMaxPooledPerKey) return client;
    if (pool.entries.size() >= kMaxPooledConnections) {
        auto oldest = pool.entries.end();
        for (auto it = pool.entries.begin(); it != pool.entries.end(); ++it) {
            if (!(*it)->busy && (oldest == pool.entries.end() || (*it)->released < (*oldest)->released))
                oldest = it;
        }
        if (oldest == pool.entries.end()) return client;
        removed.splice(removed.end(), pool.entries, oldest);
    }
    pool.entries.push_back(entry);
    lease->entry = std::move(entry);
    return {lease, client.get()};
}

// A half-open keep-alive socket surfaces as `Error::Connection` (the stale
// socket failed its liveness check and the reconnect did not happen). Retrying
// once on a FRESH connection is free of duplicate-side-effect risk precisely
// because no HTTP payload was sent. A failed TLS handshake is equally safe. Every
// other transport error is left alone — a `Write` or `Read` failure may well
// mean the upstream already processed the call, and re-sending an LLM request is
// the caller's money.

} // namespace

UpstreamResult upstreamPost(const ProviderConfig &provider, std::string_view path,
                            std::string_view body, int timeout_sec_override) {
    return upstreamPostRaw(provider, path, body, {}, "application/json",
                           timeout_sec_override);
}

UpstreamResult upstreamPostRaw(const ProviderConfig &provider, std::string_view path,
                              std::string_view body, std::string_view content_type,
                              std::string_view accept, int timeout_sec_override) {
    return detail::upstreamPostWithPluginHeaders(provider, path, body, content_type, accept, {},
                                                 timeout_sec_override);
}

UpstreamResult detail::upstreamPostWithPluginHeaders(
    const ProviderConfig &provider, std::string_view path, std::string_view body,
    std::string_view content_type, std::string_view accept,
    const std::vector<std::pair<std::string, std::string>> &plugin_headers,
    int timeout_sec_override) {
    UpstreamResult out;
    if (detail::isPluginProtocol(provider.protocol)) {
        out.error = "Protocol plugins require the running proxy";
        return out;
    }
    const double started = nowUnix();

    if (const auto proxy = resolveUpstreamProxy(); proxy.scheme == "https" && !proxy.warning.empty()) {
        out.error = proxy.warning;
        return out;
    }

    std::string root;
    std::string prefix;
    std::string scheme;
    if (!splitBaseUrl(provider.base_url, root, prefix, scheme)) {
        out.error = std::format("invalid base_url `{}`", provider.base_url);
        return out;
    }

    // A per-call override (the console's Test button) must not poison a pooled
    // connection configured for the relay's normal timeout, so it bypasses the
    // pool entirely.
    const bool pooled = timeout_sec_override <= 0;
    const std::string key = poolKey(root, provider);
    const std::string target = joinPath(prefix, path);
    auto built = buildHeaders(provider, accept, "POST", target, body, nowUnix(), plugin_headers);
    if (!built) {
        // A credential that cannot be produced at all (a Vertex token exchange
        // that failed, a Bedrock relay with no keys) is reported as a transport
        // error, which is what the caller already knows how to fail over on.
        out.error = built.error();
        return out;
    }
    auto header_set = std::move(*built);
    // Multipart framing and its boundary belong to the payload, not a relay's
    // default JSON headers. Preserve the exact media type selected by the caller.
    // Empty is used by the legacy JSON wrapper to retain its provider-header
    // override behavior. Media callers supply an explicit payload MIME type.
    if (!content_type.empty()) header_set.put("Content-Type", std::string{content_type});
    const auto headers = header_set.toHttplib();
    const auto attempt = [&](h::Client &client) {
        if (!client.is_valid()) return h::Result{nullptr, h::Error::Connection};
        // HeaderSet already selected the content type. Post's MIME argument
        // appends another header instead of replacing it, so leave it empty.
        return client.Post(target, headers, std::string{body}, "");
    };

    h::Result result;
    std::shared_ptr<h::Client> connection;
    if (pooled) {
        connection = acquireClientHandle(root, provider, key);
        result = attempt(*connection);
        if (!result && detail::retryBeforeRequest(result.error())) {
            // Failed connection or handshake: drop it and dial once more. See the note on
            // evictClient().
            evictClient(connection.get());
            connection = acquireClientHandle(root, provider, key, true);
            result = attempt(*connection);
        }
    } else {
        h::Client client{root};
        configure(client, provider);
        client.set_read_timeout(timeout_sec_override, 0);
        client.set_write_timeout(timeout_sec_override, 0);
        result = attempt(client);
    }

    out.latency_ms = (nowUnix() - started) * 1000.0;
    if (!result) {
        out.ok = false;
        out.error = errorText(result.error());
        if (pooled) {
            // Any transport failure retires the socket; the next request dials
            // clean rather than inheriting whatever went wrong.
            evictClient(connection.get());
        }
        return out;
    }

    if (result->status >= 300 && result->status < 400 && result->has_header("Location")) {
        out.error = "upstream redirects are disabled; configure the final base_url";
        if (pooled) evictClient(connection.get());
        return out;
    }
    out.ok = true;
    out.status = result->status;
    out.body = result->body;
    for (const auto &[name, value] : result->headers) {
        out.headers.emplace(toLower(name), value);
    }
    return out;
}

double estimateCost(double price_in_per_million, double price_out_per_million,
                    std::uint64_t prompt_tokens, std::uint64_t completion_tokens) {
    // 0 means "price not written down", and an unpriced relay costs nothing to
    // this estimate rather than costing a guess. The prices are taken as numbers
    // rather than as a ProviderConfig because the caller on the hot path already
    // has them and copying a whole provider per attempt would be absurd.
    return (static_cast<double>(prompt_tokens) / 1'000'000.0) * price_in_per_million +
           (static_cast<double>(completion_tokens) / 1'000'000.0) * price_out_per_million;
}

UpstreamConnection checkoutUpstreamConnection(std::string_view root,
                                              const ProviderConfig &provider) {
    return acquireClientHandle(root, provider, poolKey(root, provider));
}

void retireUpstreamConnection(std::string_view root, const ProviderConfig &provider) {
    const auto key = poolKey(root, provider);
    removeConnections([&](const PoolEntry &entry) { return entry.key == key; });
}

void detail::closeIdleUpstreamConnections() {
    removeConnections([](const PoolEntry &entry) { return !entry.busy; });
}

void retireUpstreamConnection(const UpstreamConnection &connection) {
    if (connection) evictClient(static_cast<const h::Client *>(connection.get()));
}

// ── failure classification ──────────────────────────────────────────────────
//
// Two of the three reasons a failed hop is still worth retrying are properties
// of the answer itself rather than of its status code, so they live next to the
// call that produces the answer instead of in the proxy.

bool isHtmlResponseBody(std::string_view contentType, std::string_view body) {
    const std::string ct = toLower(contentType);
    if (ct.find("text/html") != std::string::npos ||
        ct.find("application/xhtml+xml") != std::string::npos) {
        return true;
    }
    const std::string trimmed = trim(body);
    if (trimmed.size() >= 5) {
        const std::string prefix =
            toLower(trimmed.substr(0, std::min<std::size_t>(trimmed.size(), 64)));
        if (prefix.starts_with("<!doctype html") || prefix.starts_with("<html")) {
            return true;
        }
    }
    return false;
}

bool isCloudflareBlockedBody(int status, std::string_view server,
                             std::string_view cfRay, std::string_view body) {
    // A relay behind Cloudflare still uses `server: cloudflare` and `cf-ray`
    // for its own JSON errors. Those headers identify the edge, not a WAF
    // challenge, so only the body can prove that the edge blocked us.
    (void)server;
    (void)cfRay;
    if (status != 403 && status != 503 && status != 429) {
        return false;
    }
    const std::string lower = toLower(body);
    return lower.find("cloudflare") != std::string::npos &&
           (lower.find("attention required") != std::string::npos ||
            lower.find("sorry, you have been blocked") != std::string::npos ||
            lower.find("just a moment...") != std::string::npos ||
            lower.find("turnstile") != std::string::npos ||
            lower.find("cf-wrapper") != std::string::npos);
}

UpstreamFailure classifyUpstreamFailure(
    int status, std::string_view body,
    const std::vector<std::pair<std::string, std::string>> &headers) {
    // Read only the three headers the verdict needs rather than copying the
    // map: this runs on every failed hop.
    std::string server;
    std::string cf_ray;
    std::string content_type;
    for (const auto &[name, value] : headers) {
        if (ciEqual(name, "server")) {
            server = value;
        } else if (ciEqual(name, "cf-ray")) {
            cf_ray = value;
        } else if (ciEqual(name, "content-type")) {
            content_type = value;
        }
    }

    UpstreamFailure failure;
    if (status < 400) {
        return failure;
    }
    failure.cloudflare_blocked = isCloudflareBlockedBody(status, server, cf_ray, body);
    failure.html_page = isHtmlResponseBody(content_type, body);
    failure.worth_retrying =
        Router::retryableStatus(status) || failure.cloudflare_blocked ||
        // An HTML error page is a portal or a WAF, not the API's own opinion
        // about the request, so the next relay may well answer normally. A 401
        // or a 404 is still the relay's own answer about this key or this path.
        (failure.html_page && status != 401 && status != 404) ||
        Router::isCapacityErrorBody(status, body);
    return failure;
}

static ProviderProbe probeAtPath(const ProviderConfig &provider, int timeout_sec,
                                 std::string_view models_path) {
    ProviderProbe probe;
    const double started = nowUnix();
    if (const auto proxy = resolveUpstreamProxy(); proxy.scheme == "https" && !proxy.warning.empty()) {
        probe.detail = proxy.warning;
        return probe;
    }

    std::string root;
    std::string prefix;
    std::string scheme;
    if (!splitBaseUrl(provider.base_url, root, prefix, scheme)) {
        probe.detail = std::format("invalid base_url `{}`", provider.base_url);
        return probe;
    }

    h::Client client{root};
    if (!client.is_valid()) {
        probe.detail = "cannot initialize upstream client";
        return probe;
    }
    configure(client, provider);
    client.set_keep_alive(false); // a one-shot probe should not leave a socket behind
    client.set_read_timeout(timeout_sec, 0);
    client.set_write_timeout(timeout_sec, 0);

    const std::string target = joinPath(prefix, models_path);
    auto built = buildHeaders(provider, "application/json", "GET", target, "", nowUnix());
    if (!built) {
        probe.detail = built.error();
        return probe;
    }
    auto result = client.Get(target, built->toHttplib());

    probe.latency_ms = (nowUnix() - started) * 1000.0;
    if (!result) {
        probe.detail = errorText(result.error());
        return probe;
    }

    probe.reachable = true;
    probe.status = result->status;

    if (result->status >= 300 && result->status < 400 && result->has_header("Location")) {
        probe.detail = "upstream redirects are disabled; configure the final base_url";
        return probe;
    }

    if (result->status >= 200 && result->status < 300) {
        // `data[].id` is the OpenAI shape; a relay that answers with a bare
        // array or a `models[].name` still gets read, because the point here
        // is discovery, not strictness.
        if (auto parsed = parseModelIds(result->body); !parsed.empty()) {
            probe.models = std::move(parsed);
            probe.detail = std::format("{} models advertised", probe.models.size());
        } else {
            probe.detail = "reachable, but no model list in the reply";
        }
    } else if (result->status == 401 || result->status == 403) {
        probe.detail = "reachable, but the key was rejected";
    } else {
        probe.detail = truncateUtf8(trim(result->body), 200);
        if (probe.detail.empty()) {
            probe.detail = std::format("HTTP {}", result->status);
        }
    }
    return probe;
}

ProviderProbe probeProvider(const ProviderConfig &provider, int timeout_sec) {
    if (detail::isPluginProtocol(provider.protocol)) {
        return {.detail = "Protocol plugins require the running proxy"};
    }
    return probeAtPath(provider, timeout_sec, resolveModelsPath(provider));
}

ProviderProbe detail::probePluginProvider(const ProviderConfig &provider, int timeout_sec,
                                          std::string_view models_path) {
    if (models_path.empty()) return {.detail = "Plugin protocol does not advertise a models_path"};
    return probeAtPath(provider, timeout_sec, models_path);
}

namespace {
// Unlike the generic buffered upstream path, these endpoints are bounded and
// need no pooled connection. In particular, never replay a token exchange.
template<class Read>
h::Result codexHttp(const ProviderConfig &transport, std::string_view root, std::string path,
                    std::string_view body, std::string_view content_type, std::string_view accept, Read read,
                    bool post = false) {
    if (const auto proxy = resolveUpstreamProxy(); proxy.scheme == "https" && !proxy.warning.empty()) return {};
    h::Client client{std::string{root}};
    if (!client.is_valid()) return {};
    configure(client, transport);
    client.set_keep_alive(false);
    client.set_max_timeout(std::chrono::seconds(transport.timeout_sec));
    h::Request req;
    req.method = post || !body.empty() ? "POST" : "GET";
    req.path = std::move(path);
    req.body = body;
    auto headers = buildHeaders(transport, accept, req.method, req.path, body, nowUnix());
    if (!headers) return {};
    if (!body.empty()) headers->put("Content-Type", std::string{content_type});
    req.headers = headers->toHttplib();
    int status = 0;
    req.response_handler = [&](const h::Response &res) { status = res.status; return true; };
    req.content_receiver = [&](const char *data, std::size_t len, std::size_t, std::size_t) {
        return status != 200 || read(std::string_view{data, len});
    };
    return client.send(req);
}
} // namespace

// Read only model identifiers. The authenticated response may also contain
// unrelated account data, which must never reach the plugin or management API.
ProviderProbe detail::workBuddyModels(const ProviderConfig &transport, std::string_view path) {
    ProviderProbe probe;
    const auto started = nowUnix();
    std::string root, prefix, scheme;
    if (!splitBaseUrl(transport.base_url, root, prefix, scheme) || scheme != "https" ||
        !fixedPluginPath(path) || transport.api_key.empty()) return probe;
    auto config = transport;
    config.timeout_sec = 8;
    config.connect_timeout_sec = 8;
    for (const auto endpoint : {path, std::string_view{"/console/enterprises/personal/models"}}) {
        std::string body;
        const auto response = codexHttp(config, root, joinPath(prefix, endpoint), "", "application/json",
            "application/json", [&](std::string_view chunk) {
                if (chunk.size() > 2 * 1024 * 1024 - body.size()) return false;
                body += chunk;
                return true;
            });
        probe.latency_ms = (nowUnix() - started) * 1000;
        probe.reachable = bool(response);
        probe.status = response ? response->status : 0;
        if (probe.status == 200) {
            const auto doc = json::parse(body, nullptr, false);
            if (doc.is_object() && doc.contains("code") && doc["code"] != 0 && doc["code"] != 200) break;
            const json *list = &doc;
            if (doc.is_object() && doc.contains("data")) list = &doc["data"];
            if (list->is_object()) {
                for (auto key : {"models", "modelList", "items", "list"}) {
                    if (list->contains(key) && (*list)[key].is_array()) {
                        list = &(*list)[key];
                        break;
                    }
                }
            }
            if (list->is_array() && list->size() <= 4096) {
                std::set<std::string> seen;
                for (const auto &row : *list) {
                    std::string id;
                    if (row.is_string()) id = row.get<std::string>();
                    if (row.is_object()) {
                        if ((row.contains("enabled") && row["enabled"] == false) ||
                            (row.contains("available") && row["available"] == false) ||
                            (row.contains("disabled") && row["disabled"] == true)) continue;
                        for (auto key : {"modelId", "model_id", "id", "model", "name"}) {
                            if (row.contains(key) && row[key].is_string() && row[key] != "") {
                                id = row[key].get<std::string>();
                                break;
                            }
                        }
                    }
                    if (id.starts_with("global:")) id.erase(0, 7);
                    if (id.empty() || id.size() > 256 || id == transport.api_key ||
                        std::ranges::any_of(id, [](unsigned char c) { return c <= 0x20 || c == 0x7f; })) continue;
                    if (seen.insert(id).second) probe.models.push_back("global:" + id);
                }
            }
            if (!probe.models.empty()) {
                probe.detail = std::format("{} models advertised", probe.models.size());
                return probe;
            }
        }
        if (path != "/v2/enterprises/personal/models" ||
            (probe.status != 404 && probe.status != 200)) break;
    }
    probe.detail = "Could not load WorkBuddy models";
    return probe;
}

std::expected<json, std::string> detail::exchangeCodexToken(std::string_view form) {
    auto result = exchangePluginToken("https://auth.openai.com/oauth/token", form);
    if (!result) return std::unexpected("Codex token exchange failed");
    return result;
}

std::expected<json, std::string> detail::exchangePluginToken(std::string_view url, std::string_view form) {
    return exchangePluginTokenHeader(url, form, {});
}

std::expected<json, std::string> detail::exchangePluginTokenHeader(std::string_view url, std::string_view form,
    const std::vector<std::pair<std::string, std::string>> &headers) {
    constexpr auto error = "Plugin OAuth token exchange failed";
    std::string root, path, scheme;
    if (!splitBaseUrl(url, root, path, scheme) || scheme != "https" || !fixedPluginPath(path)) return std::unexpected(error);
    auto transport = ProviderConfig{.base_url = root, .timeout_sec = 10, .connect_timeout_sec = 4};
    // A provider that renews on its own endpoint reads the token from a header
    // instead of the body. Names come from a validated manifest and are applied
    // before the fixed set, so they can never displace the content type.
    for (const auto &[name, value] : headers) {
        if (!name.empty() && !value.empty()) transport.headers.insert_or_assign(name, value);
    }
    std::string body;
    const auto res = codexHttp(transport, root, std::move(path), form,
                               "application/x-www-form-urlencoded", "application/json", [&](std::string_view chunk) {
        if (chunk.size() > 64 * 1024 - body.size()) return false;
        body += chunk;
        return true;
    }, true);
    if (!res || res->status != 200) return std::unexpected(error);
    return json::parse(body, nullptr, false);
}

// Only the login manager consumes this response. Management actions must
// continue filtering their results to declared numeric and boolean metrics.
std::expected<json, std::string> detail::requestLoginPoll(std::string_view url, std::string_view state) {
    constexpr auto error = "Plugin login request failed";
    std::string root, path, scheme;
    if (!splitBaseUrl(url, root, path, scheme) || scheme != "https") {
        return std::unexpected(error);
    }
    // A manifest may carry one fixed query on a poll endpoint; it is a
    // validated constant (`?platform=CLI`), never caller input. `state` is
    // added by the host, so it cannot be smuggled in through this query.
    std::string fixed_query;
    if (const auto mark = path.find('?'); mark != std::string_view::npos) {
        fixed_query = path.substr(mark);
        path.erase(mark);
    }
    if (!fixedPluginPath(path)) return std::unexpected(error);
    const bool start = state.empty();
    if (!start) path += "?state=" + httplib::encode_uri_component(std::string{state});
    else path += fixed_query;
    auto transport = ProviderConfig{.base_url = root, .timeout_sec = 15, .connect_timeout_sec = 5};
    // The state endpoint is asked before there is any credential. WorkBuddy
    // wants the absence declared explicitly instead of left implicit; the
    // token poll only declares the absence of authorization for WorkBuddy.
    if (start) {
        transport.headers = {{"X-No-Authorization", "true"}, {"X-No-User-Id", "true"},
                             {"X-No-Enterprise-Id", "true"}, {"X-No-Department-Info", "true"}};
    } else {
        // A cached pending response must not outlive the browser handoff.
        transport.headers = {{"Cache-Control", "no-cache, no-store"}};
        if (root == "https://www.workbuddy.ai" && path.starts_with("/v2/plugin/auth/token?"))
            transport.headers["X-No-Authorization"] = "true";
    }
    std::string body;
    const auto res = codexHttp(transport, root, std::move(path), start ? "{}" : "", "application/json",
        "application/json", [&](std::string_view chunk) {
            if (chunk.size() > 64 * 1024 - body.size()) return false;
            body += chunk;
            return true;
        }, start);
    if (!res) return std::unexpected(error);
    if (!start && (res->status == 202 || res->status == 204)) return json::object();
    if (res->status != 200) return std::unexpected(error);
    auto result = json::parse(body, nullptr, false);
    if (!result.is_object()) return std::unexpected(error);
    return detail::unwrapLoginPoll(std::move(result), start);
}

std::expected<json, std::string> detail::unwrapLoginPoll(json result, bool start) {
    constexpr auto error = "Plugin login request failed";
    if (!result.contains("code")) return result;
    const auto &code = result["code"];
    if (!code.is_number_integer()) return std::unexpected(error);
    if (!start && code == 11217) return json::object();
    // A refusal may omit data entirely. Never forward its message or credentials.
    if (code != 0) return std::unexpected(error);
    if (!result.contains("data")) return result;
    if (!result["data"].is_object()) return std::unexpected(error);
    return std::move(result["data"]);
}

std::expected<json, std::string> detail::requestLoginAccount(std::string_view url, std::string_view token,
                                                             std::string_view state) {
    constexpr auto error = "Plugin login account request failed";
    std::string root, path, scheme;
    if (!splitBaseUrl(url, root, path, scheme) || scheme != "https" ||
        token.empty() || state.empty()) return std::unexpected(error);
    if (const auto mark = path.find('?'); mark != std::string_view::npos) path.erase(mark);
    if (!fixedPluginPath(path)) return std::unexpected(error);
    path += "?state=" + httplib::encode_uri_component(std::string{state});
    auto transport = ProviderConfig{.base_url = root, .timeout_sec = 15, .connect_timeout_sec = 5};
    transport.headers["Authorization"] = "Bearer " + std::string{token};
    std::string body;
    const auto res = codexHttp(transport, root, std::move(path), "", "application/json",
        "application/json", [&](std::string_view chunk) {
            if (chunk.size() > 64 * 1024 - body.size()) return false;
            body += chunk;
            return true;
        });
    if (!res || res->status != 200) return std::unexpected(error);
    auto result = json::parse(body, nullptr, false);
    if (!result.is_object()) return std::unexpected(error);
    if (result.contains("code") && result.contains("data") && result["data"].is_object()) {
        return result["code"] == 0 ? result["data"] : json::object();
    }
    return result;
}

std::expected<json, std::string> detail::requestPluginAction(const ProviderConfig &transport, std::string_view path,
                                                            bool post, const json &fields) {
    constexpr auto error = "Plugin action failed";
    std::string root, prefix, scheme;
    if (!splitBaseUrl(transport.base_url, root, prefix, scheme) || scheme != "https" || !fixedPluginPath(path)) {
        return std::unexpected(error);
    }
    std::string body;
    const auto response = codexHttp(transport, root, joinPath(prefix, path), post ? "{}" : "", "application/json",
        "application/json", [&](std::string_view chunk) {
            if (chunk.size() > 64 * 1024 - body.size()) return false;
            body += chunk;
            return true;
        }, post);
    if (!response || (response->status != 200 && response->status != 204)) return std::unexpected(error);
    auto out = json::object();
    if (fields.empty()) return out;
    const auto doc = json::parse(body, nullptr, false);
    if (!doc.is_object()) return std::unexpected(error);
    // A management action returns displayable metrics, not arbitrary strings or diagnostics.
    for (const auto &field : fields) {
        if (const auto value = doc.find(field["key"].get_ref<const std::string &>());
            value != doc.end() && (value->is_number() || value->is_boolean())) out[field["key"].get<std::string>()] = *value;
    }
    return out;
}

ProviderProbe detail::probeCodexModels(const ProviderConfig &transport, int timeout_sec) {
    auto config = transport;
    config.timeout_sec = std::clamp(timeout_sec, 1, 30);
    const auto started = nowUnix();
    std::string body;
    const auto res = codexHttp(config, "https://chatgpt.com", "/backend-api/codex/models?client_version=0.169.1",
                               {}, {}, "application/json", [&](std::string_view chunk) {
        if (chunk.size() > 4 * 1024 * 1024 - body.size()) return false;
        body += chunk;
        return true;
    });
    ProviderProbe out;
    out.latency_ms = (nowUnix() - started) * 1000;
    out.reachable = static_cast<bool>(res);
    out.status = res ? res->status : 0;
    if (!res || res->status != 200) { out.detail = "Codex model discovery failed"; return out; }
    const auto payload = json::parse(body, nullptr, false);
    if (const auto models = payload.find("models"); models != payload.end() && models->is_array()) {
        for (const auto &entry : *models) {
            if (!entry.is_object()) continue;
            const auto slug = entry.find("slug");
            if (slug == entry.end() || !slug->is_string() || slug->empty() || slug->get_ref<const std::string &>().size() > 256) continue;
            out.models.push_back(slug->get<std::string>());
        }
    }
    std::ranges::sort(out.models);
    out.models.erase(std::ranges::unique(out.models).begin(), out.models.end());
    out.detail = out.models.empty() ? "Codex returned no models" : std::format("{} models advertised", out.models.size());
    return out;
}

UpstreamResult detail::postCodexBuffered(const ProviderConfig &transport, std::string_view body) {
    const auto started = nowUnix();
    CodexEvents events;
    const auto res = codexHttp(transport, "https://chatgpt.com", "/backend-api/codex/responses", body,
                               "application/json", "text/event-stream", [&](std::string_view chunk) { return events.feed(chunk); });
    UpstreamResult out;
    out.latency_ms = (nowUnix() - started) * 1000;
    if (!res || (res->status == 200 && !events.response().is_object())) {
        out.error = "Codex response did not complete";
        return out;
    }
    out.status = res->status;
    out.ok = true;
    out.headers.emplace("content-type", "application/json");
    if (res->has_header("Retry-After")) out.headers.emplace("retry-after", res->get_header_value("Retry-After"));
    // Do not relay backend diagnostic bodies that may describe an account.
    out.body = res->status == 200 ? events.response().dump() : R"({"error":{"message":"Codex request failed","type":"upstream_error"}})";
    return out;
}

namespace {

// Hosts a marketplace download may reach. Anything else is refused before a
// socket is opened: the catalog URL is operator-overridable, and a fetcher that
// follows whatever it is handed is an SSRF primitive.
bool allowedMarketUrl(std::string_view url) {
    std::string root, prefix, scheme;
    if (!splitBaseUrl(url, root, prefix, scheme)) return false;
    const auto host_begin = root.find("://");
    std::string_view host{root};
    if (host_begin != std::string::npos) host.remove_prefix(host_begin + 3);
    if (const auto colon = host.find(':'); colon != std::string_view::npos) host = host.substr(0, colon);
    const std::string lower = toLower(host);
    if (scheme == "https") {
        return lower == "raw.githubusercontent.com" || lower == "cdn.jsdelivr.net";
    }
    // Loopback plain HTTP exists for the tests' mock index and nothing else.
    return lower == "127.0.0.1" || lower == "localhost";
}

std::optional<std::string> downloadPluginBytes(const std::string &root, const std::string &path,
                                               std::size_t max_bytes) {
    const auto proxy = resolveUpstreamProxy();
    if (proxy.scheme == "https" && !proxy.warning.empty()) return std::nullopt;
    const ProviderConfig transport{.base_url = root, .timeout_sec = 5, .connect_timeout_sec = 4};
    h::Client client{root};
    if (!client.is_valid()) return std::nullopt;
    // Reuse TLS and proxy policy, never gateway or provider credentials. No redirects.
    configure(client, transport);
    client.set_keep_alive(false);
    client.set_max_timeout(std::chrono::seconds(12));
    std::string body;
    const auto res = client.Get(path,
        [](const h::Response &reply) { return reply.status == 200; },
        [&](const char *data, std::size_t length) {
            if (length > max_bytes - body.size()) return false;
            body.append(data, length);
            return true;
        });
    if (res && res->status == 200 && !body.empty()) return body;
    return std::nullopt;
}
} // namespace

std::optional<std::string> detail::downloadPluginArchive(std::string_view host, const std::string &path,
                                                         std::size_t max_bytes) {
    if ((host != "registry.npmjs.org" && host != "codeload.github.com") || !path.starts_with('/')) {
        return std::nullopt;
    }
    return downloadPluginBytes("https://" + std::string{host}, path, max_bytes);
}

std::expected<std::string, std::string> detail::downloadMarketUrl(std::string_view url, bool china_mirror,
                                                                 std::size_t max_bytes) {
    constexpr auto kError = "Cannot download marketplace plugin";
    if (!allowedMarketUrl(url)) return std::unexpected(kError);
    for (const auto &candidate : resolveSourceUrls(url, china_mirror)) {
        std::string root, prefix, scheme;
        if (!splitBaseUrl(candidate, root, prefix, scheme) || !allowedMarketUrl(candidate)) continue;
        if (auto body = downloadPluginBytes(root, prefix, max_bytes)) return std::move(*body);
    }
    std::cerr << "gale: marketplace download failed: " << url << '\n';
    return std::unexpected(kError);
}

} // namespace gale
