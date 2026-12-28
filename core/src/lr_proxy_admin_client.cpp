module;

#include "lr_http.h"
#include <openssl/pem.h>
#include <openssl/err.h>

module gale.core;

import std;
import nlohmann.json;

#include "lr_tls.h"
#include "lr_http_tls.h"
#include "lr_proxy_client_internal.h"

namespace gale {
using namespace proxy_detail;

namespace proxy_detail {

// ── admin transport ─────────────────────────────────────────────────────────

// True when `root` names this machine. `serve`'s pre-bind instance check and
// `status` both talk to a loopback gale, and tunnelling that through a
// corporate proxy would break the two commands that have to work before
// anything else does.
bool isLoopbackRoot(std::string_view root) {
    const auto sep = root.find("://");
    std::string_view authority = sep == std::string_view::npos ? root : root.substr(sep + 3);
    if (const auto slash = authority.find('/'); slash != std::string_view::npos) {
        authority = authority.substr(0, slash);
    }
    std::string_view host = authority;
    // A bracketed IPv6 literal keeps its brackets; anything else loses the port.
    if (host.size() >= 2 && host.front() == '[') {
        if (const auto close = host.find(']'); close != std::string_view::npos) {
            host = host.substr(0, close + 1);
        }
    } else if (const auto colon = host.rfind(':'); colon != std::string_view::npos) {
        host = host.substr(0, colon);
    }
    return host == "127.0.0.1" || host == "localhost" || host == "[::1]" ||
           host == "::1" || startsWith(host, "127.");
}

// The transport half of an admin client, which the three admin clients below
// share so a change here cannot reach only two of them: the trust store, and the
// upstream proxy. Timeouts stay with each caller because they differ — the
// instance check waits on a peer that may be mid-start, the admin calls do not.
void applyAdminTransport(h::Client &client, std::string_view root) {
    if (const auto bundle = resolveCaBundle(); !bundle.empty() && startsWith(root, "https://")) {
        detail::applyCaBundle(client, bundle);
    }
    client.enable_server_certificate_verification(true);

    // A remote instance behind the corporate proxy is reached through it, the
    // same way a relay is; a loopback one never is.
    if (isLoopbackRoot(root)) {
        return;
    }
    if (const UpstreamProxy proxy = resolveUpstreamProxy(); proxy.enabled) {
        client.set_proxy(proxy.host, proxy.port);
        if (!proxy.username.empty()) {
            client.set_proxy_basic_auth(proxy.username, proxy.password);
        }
        if (const auto no_proxy = resolveNoProxyList(); !no_proxy.empty()) {
            client.set_no_proxy(no_proxy);
        }
    }
}

} // namespace proxy_detail

// ─────────────────────────────────────────────────────────────────────────────
// Admin client — what `gale status` and `gale log` use.
// ─────────────────────────────────────────────────────────────────────────────

AdminStatus fetchStatus(std::string_view base_url, std::string_view api_key) {
    AdminStatus out;

    std::string root;
    std::string prefix;
    std::string scheme;
    if (!splitBaseUrl(base_url, root, prefix, scheme)) {
        out.error = std::format("invalid address `{}`", base_url);
        return out;
    }
    if (!isLoopbackRoot(root)) {
        const auto proxy = resolveUpstreamProxy();
        if (proxy.scheme == "https" && !proxy.warning.empty()) { out.error = proxy.warning; return out; }
    }

    h::Client client{root};
    if (!client.is_valid()) {
        out.error = std::format("invalid address `{}`", base_url);
        return out;
    }
    applyAdminTransport(client, root);
    client.set_connection_timeout(2, 0);
    client.set_read_timeout(5, 0);

    h::Headers headers;
    headers.emplace("Accept", "application/json");
    if (!api_key.empty()) {
        headers.emplace("Authorization", std::format("Bearer {}", resolveSecret(api_key)));
    }

    auto result =
        client.Get(std::format("{}{}/status", prefix, ProxyServer::kAdminPrefix), headers);
    if (!result) {
        out.error = errorText(result.error());
        return out;
    }
    if (result->status != 200) {
        out.error =
            std::format("HTTP {} from {}{}/status", result->status, base_url, ProxyServer::kAdminPrefix);
        return out;
    }

    const json parsed = json::parse(result->body, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        out.error = "the server replied with something that is not a status object";
        return out;
    }
    out.reachable = true;

    Snapshot &s = out.snapshot;
    s.running = parsed.value("running", false);
    s.host = parsed.value("host", std::string{});
    s.port = parsed.value("port", 0);
    s.base_url = parsed.value("base_url", std::string{});
    s.uptime_sec = parsed.value("uptime_sec", 0.0);
    s.started_unix = parsed.value("started_unix", 0.0);
    s.config_path = parsed.value("config_path", std::string{});
    s.config_writable = parsed.value("config_writable", false);
    s.version = parsed.value("version", std::string{});
    s.total_requests = parsed.value("total_requests", std::uint64_t{0});
    s.total_success = parsed.value("total_success", std::uint64_t{0});
    s.total_failure = parsed.value("total_failure", std::uint64_t{0});
    s.active_requests = parsed.value("active_requests", std::uint64_t{0});
    s.bytes_out = parsed.value("bytes_out", std::uint64_t{0});
    s.tokens_prompt = parsed.value("tokens_prompt", std::uint64_t{0});
    s.tokens_completion = parsed.value("tokens_completion", std::uint64_t{0});
    s.latency_ms_avg = parsed.value("latency_ms_avg", 0.0);
    s.log_seq = parsed.value("log_seq", std::uint64_t{0});
    s.breakers_open = parsed.value("breakers_open", 0);
    s.cost_usd = parsed.value("cost_usd", 0.0);
    s.traffic_bucket_sec = parsed.value("traffic_bucket_sec", 3600);
    s.traffic_bucket_count = parsed.value("traffic_bucket_count", 24);
    s.cache_enabled = parsed.value("cache_enabled", false);
    s.cache_hits = parsed.value("cache_hits", std::uint64_t{0});
    s.cache_misses = parsed.value("cache_misses", std::uint64_t{0});
    s.cache_entries = parsed.value("cache_entries", std::uint64_t{0});
    if (const auto it = parsed.find("model_stats"); it != parsed.end() && it->is_array()) {
        for (const auto &item : *it) if (item.is_object()) s.model_stats.push_back(modelStatFromJson(item));
    }

    if (const auto it = parsed.find("providers"); it != parsed.end() && it->is_array()) {
        for (const auto &item : *it) {
            if (item.is_object()) {
                s.providers.push_back(providerStatFromJson(item));
            }
        }
    }

    if (const auto it = parsed.find("hourly"); it != parsed.end() && it->is_array()) {
        for (const auto &item : *it) {
            if (!item.is_object()) {
                continue;
            }
            s.hourly.push_back(trafficBucketFromJson(item));
        }
    }

    if (const auto it = parsed.find("health"); it != parsed.end() && it->is_array()) {
        for (const auto &item : *it) {
            if (!item.is_object()) {
                continue;
            }
            ProviderHealth health;
            health.provider = item.value("provider", std::string{});
            const std::string state = item.value("state", std::string{"unknown"});
            health.state = state == "healthy"    ? ProviderHealth::State::Healthy
                           : state == "open"     ? ProviderHealth::State::Open
                           : state == "degraded" ? ProviderHealth::State::Degraded
                                                 : ProviderHealth::State::Unknown;
            health.consecutive_failures = item.value("consecutive_failures", 0);
            health.total_failures = item.value("total_failures", std::uint64_t{0});
            health.last_error = item.value("last_error", std::string{});
            health.cooldown_remaining = item.value("cooldown_remaining", 0.0);
            s.health.push_back(std::move(health));
        }
    }
    return out;
}

// ─────────────────────────────────────────────────────────────────────────────
// Admin client, part two: the log reader and the management POSTs.
// ─────────────────────────────────────────────────────────────────────────────

namespace {

// A client aimed at one running gale, with the auth header applied once.
// `prefix` receives the base URL's own path component, so `--config` pointing at
// a reverse-proxied instance still works.
std::optional<h::Client> makeAdminClient(std::string_view base_url, std::string_view api_key,
                                         std::string &prefix, std::string &error) {
    std::string root;
    std::string scheme;
    if (!splitBaseUrl(base_url, root, prefix, scheme)) {
        error = std::format("invalid address `{}`", base_url);
        return std::nullopt;
    }
    if (!isLoopbackRoot(root)) {
        const auto proxy = resolveUpstreamProxy();
        if (proxy.scheme == "https" && !proxy.warning.empty()) { error = proxy.warning; return std::nullopt; }
    }
    h::Client client{root};
    if (!client.is_valid()) {
        error = std::format("invalid address `{}`", base_url);
        return std::nullopt;
    }
    applyAdminTransport(client, root);
    client.set_connection_timeout(2, 0);
    client.set_read_timeout(5, 0);
    if (!api_key.empty()) {
        h::Headers headers;
        headers.emplace("Authorization", std::format("Bearer {}", resolveSecret(api_key)));
        client.set_default_headers(std::move(headers));
    }
    return client;
}

} // namespace

std::expected<std::string, std::string> runningServerBaseUrl(
    const ServerConfig &server, const std::filesystem::path &config_path) {
    const auto destination = [](ServerConfig target) {
        if (target.host == "0.0.0.0") target.host = "127.0.0.1";
        else if (target.host == "::" || target.host == "[::]") target.host = "::1";
        return serverBaseUrl(target);
    };
    if (server.port != 0) return destination(server);
    if (config_path.empty()) return std::unexpected("dynamic port discovery needs a config path");
    const auto normalize = [](const std::filesystem::path &path) {
        std::error_code ec;
        const auto canonical = std::filesystem::weakly_canonical(path, ec);
        return ec ? path.lexically_normal() : canonical;
    };
    const auto wanted = normalize(config_path);
    std::optional<std::string> found;
    std::error_code ec;
    std::filesystem::directory_iterator entries{defaultStateDir(), ec};
    const std::filesystem::directory_iterator end;
    for (; !ec && entries != end; entries.increment(ec)) {
        const auto &entry = *entries;
        std::error_code entryError;
        const auto name = pathToUtf8(entry.path().filename());
        if (!startsWith(name, "gale-") || !endsWith(name, ".pid") ||
            !entry.is_regular_file(entryError) || entryError ||
            entry.file_size(entryError) > 16384 || entryError) continue;
        try {
            std::ifstream input{entry.path(), std::ios::binary};
            const std::string text{std::istreambuf_iterator<char>{input},
                                   std::istreambuf_iterator<char>{}};
            const json record = json::parse(text, nullptr, false);
            if (!record.is_object() || record.value("pid", 0) <= 0) continue;
            if (normalize(pathFromUtf8(record.value("config", std::string{}))) != wanted) continue;
            const int port = record.value("port", 0);
            if (port < 1 || port > 65535) continue;
            auto target = server;
            target.port = port;
            // Older records have no scheme; newer records reflect the active
            // listener, even when the saved TLS config has since been edited.
            const auto recorded = record.value("base_url", std::string{});
            // Never let an unsigned courtesy file downgrade an HTTPS
            // administrator credential to plaintext. Scheme changes require a
            // matching CLI configuration or explicit restart, not auto-downgrade.
            if (startsWith(recorded, "https://")) target.tls_cert_file = "active-https";
            else if (startsWith(recorded, "http://") && !server.tls_cert_file.empty()) continue;
            const std::string url = destination(target);
            const auto live = fetchStatus(url, server.api_key);
            if (!live.reachable || !live.snapshot.running || live.snapshot.port != port ||
                normalize(pathFromUtf8(live.snapshot.config_path)) != wanted) continue;
            if (found && *found != url)
                return std::unexpected("multiple running instances use this config; use a fixed port");
            found = url;
        } catch (const std::exception &) {
            // A corrupt or stale courtesy file must never crash a management client.
        }
    }
    if (!found) return std::unexpected("no running instance found for this config's dynamic port");
    return *found;
}

AdminLogs fetchLogs(std::string_view base_url, std::uint64_t since, std::size_t limit,
                    std::string_view api_key) {
    AdminLogs out;

    std::string prefix;
    std::string error;
    auto client = makeAdminClient(base_url, api_key, prefix, error);
    if (!client) {
        out.error = std::move(error);
        return out;
    }

    auto result = client->Get(std::format("{}{}/logs?since={}&limit={}", prefix,
                                          ProxyServer::kAdminPrefix, since, limit));
    if (!result) {
        out.error = errorText(result.error());
        return out;
    }
    if (result->status != 200) {
        out.error = std::format("HTTP {} from {}{}/logs", result->status, base_url,
                                ProxyServer::kAdminPrefix);
        return out;
    }

    const json parsed = json::parse(result->body, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        out.error = "the server replied with something that is not a log page";
        return out;
    }
    out.reachable = true;
    out.seq = parsed.value("seq", std::uint64_t{0});
    out.next_since = parsed.value("next_since", out.seq);
    if (const auto gen = parsed.find("generation"); gen != parsed.end() && gen->is_string()) {
        out.generation = gen->get<std::string>();
    }

    if (const auto it = parsed.find("entries"); it != parsed.end() && it->is_array()) {
        for (const auto &item : *it) {
            if (item.is_object()) {
                out.entries.push_back(logEntryFromJson(item));
            }
        }
    }
    return out;
}

AdminReply adminPost(std::string_view base_url, std::string_view path, std::string_view body,
                     std::string_view api_key) {
    AdminReply out;

    std::string prefix;
    std::string error;
    auto client = makeAdminClient(base_url, api_key, prefix, error);
    if (!client) {
        out.error = std::move(error);
        return out;
    }

    const std::string target = std::format("{}{}{}", prefix, ProxyServer::kAdminPrefix, path);
    auto result = body.empty() ? client->Post(target)
                               : client->Post(target, std::string{body}, "application/json");
    if (!result) {
        out.error = errorText(result.error());
        return out;
    }
    out.reachable = true;
    out.status = result->status;
    out.body = result->body;
    return out;
}

AdminReply adminGet(std::string_view base_url, std::string_view path, std::string_view api_key) {
    AdminReply out;
    std::string prefix;
    std::string error;
    auto client = makeAdminClient(base_url, api_key, prefix, error);
    if (!client) {
        out.error = std::move(error);
        return out;
    }
    const std::string target = std::format("{}{}{}", prefix, ProxyServer::kAdminPrefix, path);
    auto result = client->Get(target);
    if (!result) {
        out.error = errorText(result.error());
        return out;
    }
    out.reachable = true;
    out.status = result->status;
    out.body = result->body;
    return out;
}

} // namespace gale
