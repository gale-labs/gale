module;

#include "lr_http.h"

module gale.core;

import std;
import nlohmann.json;

#include "lr_proxy_internal.h"
#include "lr_log_json.h"

namespace gale {
using namespace proxy_detail;

namespace {

json validationJson(const ValidationReport &report) {
    json issues = json::array();
    for (const auto &issue : report.issues) {
        issues.push_back({{"level", issue.levelName()},
                          {"path", issue.path},
                          {"message", issue.message}});
    }
    json out = json::object();
    out["ok"] = report.ok();
    out["summary"] = report.summary();
    out["issues"] = std::move(issues);
    return out;
}

// ── Prometheus text exposition ──────────────────────────────────────────────

// A label value, escaped as the exposition format requires: a relay id is free
// text, and an unescaped quote in one would corrupt every line after it.
std::string metricLabel(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (const char c : value) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\n': out += "\\n"; break;
        default: out.push_back(c); break;
        }
    }
    return out;
}

// `# TYPE`/`# HELP` then one line per sample. Counters keep their `_total`
// suffix, gauges do not, and the same snapshot the console renders is what a
// scraper reads — one source of truth for both.
std::string metricsText(const Snapshot &snapshot) {
    std::string out;
    const auto header = [&out](std::string_view name, std::string_view type, std::string_view help) {
        out += std::format("# HELP {} {}\n# TYPE {} {}\n", name, help, name, type);
    };
    const auto sample = [&out](std::string_view name, const std::string &labels, double value) {
        if (value == std::floor(value) && std::abs(value) < 1e15) {
            out += std::format("{}{} {}\n", name, labels, static_cast<long long>(value));
        } else {
            out += std::format("{}{} {:.3f}\n", name, labels, value);
        }
    };
    const auto counter = [&out](std::string_view name, const std::string &labels,
                                std::uint64_t value) {
        out += std::format("{}{} {}\n", name, labels, value);
    };

    header("gale_build_info", "gauge", "Build information; the value is always 1.");
    out += std::format("gale_build_info{{version=\"{}\"}} 1\n", metricLabel(snapshot.version));

    header("gale_running", "gauge", "1 while the listener is accepting requests.");
    sample("gale_running", "", snapshot.running ? 1 : 0);
    header("gale_uptime_seconds", "gauge", "Seconds since this listener started.");
    sample("gale_uptime_seconds", "", snapshot.uptime_sec);
    header("gale_active_requests", "gauge", "Requests currently in flight.");
    sample("gale_active_requests", "", static_cast<double>(snapshot.active_requests));
    header("gale_breakers_open", "gauge", "Relays whose breaker is open right now.");
    sample("gale_breakers_open", "", snapshot.breakers_open);

    header("gale_requests_total", "counter", "Requests finished, by outcome.");
    counter("gale_requests_total", "", snapshot.total_requests);
    counter("gale_successes_total", "", snapshot.total_success);
    counter("gale_failures_total", "", snapshot.total_failure);
    header("gale_log_entries_total", "counter",
           "Request log entries written since this instance started.");
    counter("gale_log_entries_total", "", snapshot.log_seq);
    header("gale_bytes_out_total", "counter", "Response bytes relayed to clients.");
    counter("gale_bytes_out_total", "", snapshot.bytes_out);
    header("gale_tokens_total", "counter", "Tokens reported by relays.");
    counter("gale_tokens_prompt_total", "", snapshot.tokens_prompt);
    counter("gale_tokens_completion_total", "", snapshot.tokens_completion);
    header("gale_cost_usd_total", "counter",
           "Estimated spend, from the tokens relays reported and the prices configured for "
           "them. Relays without a price contribute nothing, so this is a floor.");
    sample("gale_cost_usd_total", "", snapshot.cost_usd);
    header("gale_latency_ms_avg", "gauge",
           "Exponentially weighted average request latency, in milliseconds.");
    sample("gale_latency_ms_avg", "", snapshot.latency_ms_avg);

    header("gale_relay_requests_total", "counter", "Attempts sent to a relay.");
    header("gale_relay_successes_total", "counter", "Attempts a relay answered usefully.");
    header("gale_relay_failures_total", "counter", "Attempts a relay failed.");
    header("gale_relay_aborted_total", "counter",
           "Attempts the client abandoned, which count against nobody.");
    header("gale_relay_retries_in_total", "counter",
           "Attempts a relay absorbed after another one failed.");
    header("gale_relay_bytes_in_total", "counter", "Request bytes sent to a relay.");
    header("gale_relay_bytes_out_total", "counter", "Response bytes received from a relay.");
    header("gale_relay_tokens_prompt_total", "counter", "Prompt tokens a relay reported.");
    header("gale_relay_tokens_completion_total", "counter",
           "Completion tokens a relay reported.");
    header("gale_relay_latency_ms_last", "gauge", "Latency of a relay's last attempt.");
    header("gale_relay_latency_ms_avg", "gauge", "A relay's average latency.");
    header("gale_relay_latency_ms_p95", "gauge",
           "A relay's 95th percentile latency over its recent attempts.");
    header("gale_relay_last_used_unixtime", "gauge", "When a relay was last tried.");
    header("gale_relay_healthy", "gauge",
           "1 when a relay is usable, 0 while its breaker is open or it is disabled.");
    header("gale_relay_cooldown_seconds", "gauge",
           "Seconds left in a relay's breaker window.");
    header("gale_relay_cost_usd_total", "counter",
           "Estimated spend on this relay, from the tokens it reported and its configured "
           "prices.");
    for (const auto &stat : snapshot.providers) {
        const std::string labels = std::format("{{relay=\"{}\"}}", metricLabel(stat.provider));
        counter("gale_relay_requests_total", labels, stat.requests);
        counter("gale_relay_successes_total", labels, stat.successes);
        counter("gale_relay_failures_total", labels, stat.failures);
        counter("gale_relay_aborted_total", labels, stat.aborted);
        counter("gale_relay_retries_in_total", labels, stat.retries_in);
        counter("gale_relay_bytes_in_total", labels, stat.bytes_in);
        counter("gale_relay_bytes_out_total", labels, stat.bytes_out);
        counter("gale_relay_tokens_prompt_total", labels, stat.tokens_prompt);
        counter("gale_relay_tokens_completion_total", labels, stat.tokens_completion);
        sample("gale_relay_latency_ms_last", labels, stat.latency_ms_last);
        sample("gale_relay_latency_ms_avg", labels, stat.latency_ms_avg);
        sample("gale_relay_latency_ms_p95", labels, stat.latency_ms_p95);
        sample("gale_relay_last_used_unixtime", labels, stat.last_used_unix);
        sample("gale_relay_cost_usd_total", labels, stat.cost_usd);
    }
    for (const auto &health : snapshot.health) {
        const std::string labels = std::format("{{relay=\"{}\"}}", metricLabel(health.provider));
        sample("gale_relay_healthy", labels,
               health.state == ProviderHealth::State::Healthy ? 1 : 0);
        sample("gale_relay_cooldown_seconds", labels, health.cooldown_remaining);
    }
    header("gale_cache_enabled", "gauge",
           "1 while the local response cache is storing answers.");
    sample("gale_cache_enabled", "", snapshot.cache_enabled ? 1 : 0);
    header("gale_cache_hits_total", "counter",
           "Requests answered from the local response cache without asking a relay.");
    counter("gale_cache_hits_total", "", snapshot.cache_hits);
    header("gale_cache_misses_total", "counter",
           "Cache lookups that found nothing usable, including expired entries.");
    counter("gale_cache_misses_total", "", snapshot.cache_misses);
    header("gale_cache_entries", "gauge", "Answers currently held in the cache.");
    sample("gale_cache_entries", "", static_cast<double>(snapshot.cache_entries));
    return out;
}

bool isSensitiveHeader(std::string_view name, std::string_view value) {
    const std::string key = toLower(name);
    const std::string text = toLower(trim(value));
    return key == "authorization" || key == "proxy-authorization" ||
           key == "api-key" || key == "x-api-key" || key == "x-goog-api-key" ||
           endsWith(key, "-key") || endsWith(key, "_key") || key.find("apikey") != std::string::npos ||
           key.find("token") != std::string::npos || key.find("secret") != std::string::npos ||
           key.find("password") != std::string::npos || key.find("auth") != std::string::npos ||
           startsWith(text, "bearer ") || startsWith(text, "basic ") ||
           (isSecretReference(value) && value.find(":-") != std::string_view::npos);
}

constexpr std::array<std::pair<const char *, std::string ProviderConfig::*>, 4> kProviderSecrets{{
    {"api_key", &ProviderConfig::api_key},
    {"aws_access_key", &ProviderConfig::aws_access_key},
    {"aws_secret_key", &ProviderConfig::aws_secret_key},
    {"aws_session_token", &ProviderConfig::aws_session_token},
}};

bool isSafeSecretReference(std::string_view raw) {
    const std::string text = trim(raw);
    const std::string name = secretReferenceName(text);
    if (name.empty()) return false;
    const auto letter = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
    if (!letter(name.front()) || !std::ranges::all_of(name, [&](char c) { return letter(c) || (c >= '0' && c <= '9'); })) return false;
    return text == "$" + name || text == "${" + name + "}";
}

void hideConfigSecret(json &entry, const std::string &field) {
    const std::string raw = entry.value(field, std::string{});
    if (raw.empty()) return;
    if (isSafeSecretReference(raw)) {
        entry[field + "_source"] = "env";
    } else {
        entry[field] = "";
        entry[field + "_source"] = "literal";
    }
}

void inheritStoredProviderSecrets(ProviderConfig &provider, const json &entry,
                                  const ProviderConfig *stored) {
    for (const auto &[field, member] : kProviderSecrets) {
        if (entry.value(std::string{field} + "_clear", false)) {
            (provider.*member).clear();
        } else if ((provider.*member).empty() && stored != nullptr) {
            provider.*member = stored->*member;
        }
    }
    for (auto &[name, value] : provider.headers) {
        bool clearing = false;
        if (const auto flags = entry.find("headers_clear");
            flags != entry.end() && flags->is_array()) {
            for (const auto &flag : *flags) {
                if (flag.is_string() && ciEqual(name, flag.get<std::string>())) clearing = true;
            }
        }
        if (!value.empty() || clearing || stored == nullptr) continue;
        for (const auto &[old_name, old_value] : stored->headers) {
            if (ciEqual(name, old_name) && isSensitiveHeader(old_name, old_value)) {
                value = old_value;
                break;
            }
        }
    }
}

} // namespace

void ProxyServer::Impl::registerAdminRoutes(ProxyServer &owner) {
    auto &srv = *server;
    const std::string admin{ProxyServer::kAdminPrefix};
// The console's config view. A secret written literally into the file never
// leaves the machine: it is blanked and labelled, while a `${VAR}` reference
// passes through untouched — it names a variable, not a key.
srv.Get(admin + "/config", [this](const h::Request &, h::Response &res) {
    const auto [cfg, cfg_revision] = snapshotConfigRevision();
    json doc = json::parse(toJsonString(cfg), nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        doc = json::object();
    }
    if (doc.contains("server")) hideConfigSecret(doc["server"], "api_key");
    if (auto providers = doc.find("providers");
        providers != doc.end() && providers->is_array()) {
        for (auto &entry : *providers) {
            if (!entry.is_object()) {
                continue;
            }
            for (const auto &[field, member] : kProviderSecrets) {
                (void)member;
                hideConfigSecret(entry, field);
            }
            if (auto headers = entry.find("headers"); headers != entry.end()) {
                json sources = json::object();
                for (auto it = headers->begin(); it != headers->end(); ++it) {
                    const std::string raw = it.value().get<std::string>();
                    if (raw.empty() || !isSensitiveHeader(it.key(), raw)) continue;
                    if (isSafeSecretReference(raw)) {
                        sources[it.key()] = "env";
                    } else {
                        it.value() = "";
                        sources[it.key()] = "literal";
                    }
                }
                if (!sources.empty()) entry["headers_source"] = std::move(sources);
            }
        }
    }
    const std::string path = configPath();
    std::error_code ec;
    json root = json::object();
    root["path"] = path;
    root["exists"] = !path.empty() && std::filesystem::is_regular_file(pathFromUtf8(path), ec);
    root["revision"] = cfg_revision;
    root["config"] = std::move(doc);
    root["validation"] = validationJson(validateActiveConfig(cfg));
    std::vector<std::string> protocols;
    std::vector<std::string> strategies;
    auto presets = json::array();
    auto panels = json::array();
    auto pages = json::array();
    for (const auto &p : js_plugins.snapshot()) {
        if (!p->error.empty()) continue;
        if (p->provider && p->id != detail::kWorkBuddy) {
            protocols.push_back("plugin:js-" + p->id);
            for (const auto &preset : p->presets) presets.push_back(preset);
        }
        for (const auto &name : p->strategies()) strategies.push_back(p->id + "/" + name);
        if (p->enabled && p->ui.contains("panels")) {
            for (const auto &slot : p->ui["panels"]) panels.push_back({{"id", p->id}, {"slot", slot}, {"title", p->ui["title"]}});
        }
        // A plugin that declared `ui.page` gets a destination of its own.
        // Managed pages own the login entry point on behalf of their relays.
        if (p->enabled && p->ui.is_object() && p->ui.value("page", false) && p->ui.contains("title")) {
            pages.push_back({{"id", p->id}, {"title", p->ui["title"]}});
            if (p->ui.value("management", false)) pages.back()["management"] = true;
        }
    }
    root["plugin_protocols"] = std::move(protocols);
    root["plugin_strategies"] = std::move(strategies);
    root["plugin_providers"] = std::move(presets);
    root["plugin_panels"] = std::move(panels);
    root["plugin_pages"] = std::move(pages);
    auto relay_logins = json::object();
    for (const auto &provider : cfg.providers) {
        const auto plugin = js_plugins.provider(provider.protocol);
        if (plugin && plugin->oauth) {
            relay_logins[provider.id] = plugin_logins.relayStatus(provider, plugin->id, *plugin->oauth);
        }
    }
    root["relay_login_statuses"] = std::move(relay_logins);
    res.status = 200;
    res.set_content(dumpJson(root, 2), "application/json");
});

// Writes the whole config back. Editing the file's shape field by field
// would mean a dozen endpoints and a dozen chances to leave the file
// inconsistent; one atomic write validated as a whole cannot do that.
//
// Secrets round-trip without ever reaching the client: a provider whose
// `api_key` arrives empty keeps the value already stored under that id
// (which is what makes it safe for the console to PUT back what it got from
// the redacting GET), and `api_key_clear: true` is the explicit way to
// actually empty it.
srv.Put(admin + "/config", [this](const h::Request &req, h::Response &res) {
    std::scoped_lock write{config_write_mutex};
    const json body = json::parse(req.body, nullptr, false);
    if (body.is_discarded() || !body.is_object()) {
        sendError(res, 400, "expected a config object", "invalid_request", "bad_config_body");
        return;
    }
    const auto nested = body.find("config");
    const json doc = (nested != body.end() && nested->is_object()) ? *nested : body;

    const auto [current, current_revision] = snapshotConfigRevision();
    if (const auto expected = body.find("expected_revision");
        expected != body.end() && !expected->is_null()) {
        std::uint64_t expected_rev = 0;
        if (expected->is_number_unsigned()) {
            expected_rev = expected->get<std::uint64_t>();
        } else if (expected->is_number_integer() && expected->get<long long>() >= 0) {
            expected_rev = static_cast<std::uint64_t>(expected->get<long long>());
        } else {
            sendError(res, 400, "expected_revision must be a non-negative integer",
                      "invalid_request", "bad_config_revision");
            return;
        }
        if (expected_rev != current_revision) {
            json conflict = errorBody("configuration changed since it was loaded; reload and retry",
                                      "conflict", "config_conflict");
            conflict["error"]["current_revision"] = current_revision;
            res.status = 409;
            res.set_content(dumpJson(conflict), "application/json");
            return;
        }
    }

    auto parsed = appConfigFromJson(dumpJson(doc));
    if (!parsed) {
        sendError(res, 422, parsed.error(), "invalid_config", "config_invalid");
        return;
    }

    // Metadata is API-only; the on-disk codec deliberately never stores it.
    for (std::size_t i = 0; i < parsed->providers.size(); ++i) {
        auto &provider = parsed->providers[i];
        const auto &entry = doc.at("providers").at(i);
        inheritStoredProviderSecrets(provider, entry, current.provider(provider.id));
    }

    // The general editor round-trips managed rows unchanged. Reject stale
    // documents too: a settings save must not erase a just-connected account.
    const auto managedRows = [](const AppConfig &source) {
        AppConfig managed;
        for (const auto &relay : source.providers)
            if (relay.protocol == detail::kWorkBuddyProtocol) managed.providers.push_back(relay);
        return toJsonString(managed);
    };
    if (managedRows(current) != managedRows(*parsed)) {
        sendError(res, 409, "Manage WorkBuddy accounts on the WorkBuddy page", "invalid_request", "managed_relay");
        return;
    }

    const bool clear_server = doc.contains("server") && doc.at("server").value("api_key_clear", false);
    if (clear_server) parsed->server.api_key.clear();
    else if (parsed->server.api_key.empty()) parsed->server.api_key = current.server.api_key;

    const ValidationReport report = validateActiveConfig(*parsed);
    if (!report.ok()) {
        // Nothing is written and nothing takes effect: a half-applied bad
        // config would be the worst of both.
        json refused = validationJson(report);
        refused["ok"] = false;
        res.status = 422;
        res.set_content(dumpJson(refused, 2), "application/json");
        return;
    }

    const std::string path = configPath();
    bool saved = false;
    if (!path.empty()) {
        ConfigStore store;
        store.config() = *parsed;
        if (auto written = store.saveAs(pathFromUtf8(path)); !written) {
            sendError(res, 500, written.error(), "write_failed", "config_write_failed");
            return;
        }
        saved = true;
    }
    applyConfig(*parsed);

    json root = validationJson(report);
    root["ok"] = true;
    root["saved"] = saved;
    root["revision"] = configRevision();
    root["path"] = path;
    res.status = 200;
    res.set_content(dumpJson(root, 2), "application/json");
    recordSystem(saved ? "config written from the console"
                              : "config updated in memory (no config path)",
                        report.count(ValidationIssue::Level::Warning) > 0 ? "warn" : "info");
});

srv.Get(admin + "/status", [this, &owner](const h::Request &, h::Response &res) {
    res.status = 200;
    res.set_content(toJsonString(owner.snapshot()), "application/json");
});

srv.Get(admin + "/explain", [this](const h::Request &req, h::Response &res) {
    const std::string model = req.has_param("model") ? req.get_param_value("model") : "";
    if (model.empty()) {
        sendError(res, 400, "a model query parameter is required", "invalid_request",
                  "missing_model");
        return;
    }
    res.status = 200;
    res.set_content(dumpJson(routeExplanation(model), 2), "application/json");
});

// The same numbers the console renders, in the format a scraper reads. On
// the management surface, so it inherits the same key check as everything
// else there: a scraper can send a bearer token, and these counters reveal
// which relays exist and how they behave.
srv.Get(admin + "/metrics", [this, &owner](const h::Request &, h::Response &res) {
    res.status = 200;
    res.set_content(metricsText(owner.snapshot()), "text/plain; version=0.0.4; charset=utf-8");
});

srv.Get(admin + "/logs", [this](const h::Request &req, h::Response &res) {
    std::uint64_t since = 0;
    std::size_t limit = 500;
    if (req.has_param("since")) {
        try {
            since = std::stoull(req.get_param_value("since"));
        } catch (...) {
        }
    }
    if (req.has_param("limit")) {
        try {
            limit = std::min<std::size_t>(2000, std::stoul(req.get_param_value("limit")));
        } catch (...) {
        }
    }
    std::vector<LogEntry> rows;
    std::uint64_t head_seq = 0;
    std::uint64_t next_since = since;
    std::string generation;
    {
        std::scoped_lock lock{telemetry_mutex};
        rows = log.since(since, limit);
        head_seq = log.next_seq > 0 ? log.next_seq - 1 : 0;
        next_since = !rows.empty()
                         ? rows.back().seq
                         : (since == 0 || head_seq < since ? head_seq : since);
        generation = log_generation;
    }
    json entries = json::array();
    for (const auto &entry : rows) {
        entries.push_back(detail::logEntryToJson(entry));
    }
    json root = json::object();
    root["entries"] = std::move(entries);
    root["seq"] = head_seq;
    root["next_since"] = next_since;
    root["generation"] = generation;
    res.status = 200;
    res.set_content(dumpJson(root), "application/json");
});

srv.Post(admin + "/reload", [this](const h::Request &, h::Response &res) {
    std::scoped_lock write{config_write_mutex};
    const std::string path = configPath();
    if (path.empty()) {
        sendError(res, 400, "this server was started without a config path");
        return;
    }
    auto loaded = ConfigStore::load(pathFromUtf8(path));
    if (!loaded) {
        sendError(res, 422, loaded.error(), "invalid_config", "config_invalid");
        return;
    }
    const ValidationReport report = validateActiveConfig(loaded->config());
    if (report.ok()) applyConfig(loaded->config());

    json root = validationJson(report);
    res.status = report.ok() ? 200 : 422;
    res.set_content(dumpJson(root, 2), "application/json");
    recordSystem(report.ok() ? "config reloaded from disk"
                                    : "config reload refused; keeping the active config",
                        report.ok() ? "info" : "warn");
});

srv.Post(admin + "/reset-stats", [this, &owner](const h::Request &, h::Response &res) {
    owner.resetStats();
    res.status = 200;
    res.set_content(R"({"ok":true})", "application/json");
});

srv.Post(admin + "/cache/clear", [this](const h::Request &, h::Response &res) {
    json root = json::object();
    root["ok"] = true;
    root["cleared"] = response_cache.clear();
    res.status = 200;
    res.set_content(dumpJson(root), "application/json");
});

srv.Post(admin + "/shutdown", [this, &owner](const h::Request &, h::Response &res) {
    res.status = 200;
    res.set_content(R"({"ok":true,"message":"shutting down"})", "application/json");
    // Off the request thread: stop() joins the accept loop, and doing that
    // from inside a handler is the loop waiting on itself. The owner keeps
    // this thread joinable, so a ProxyServer cannot be destroyed while the
    // delayed callback still holds its pointer.
    scheduleShutdown(&owner);
});

// Probes a relay two ways: by id, for a configured entry the console's
// "Test" button points at, or from an inline object, so the same button
// works on a form entry that has not been written to disk yet.
srv.Post(admin + "/probe", [this](const h::Request &req, h::Response &res) {
    const json body = json::parse(req.body, nullptr, false);
    if (body.is_discarded() || !body.is_object()) {
        sendError(res, 400, R"(expected a provider object, or {"provider": "<id>"})");
        return;
    }
    ProviderConfig provider;
    // Probe a configured relay by id: the secret is resolved here, on the
    // machine that holds it, and never travels over the wire.
    if (const auto by_id = body.find("provider");
        by_id != body.end() && by_id->is_string()) {
        const std::string id = by_id->get<std::string>();
        const AppConfig cfg = snapshotConfig();
        const ProviderConfig *stored = cfg.provider(id);
        if (stored == nullptr) {
            sendError(res, 404, std::format("no provider `{}` in the running config", id),
                      "not_found", "no_such_provider");
            return;
        }
        provider = *stored;
        provider.timeout_sec = std::clamp(provider.timeout_sec, 3, 30);
        res.status = 200;
        res.set_content(toJsonString(probeActiveProvider(provider)),
                        "application/json");
        return;
    }
    // Accept both the documented flat provider object and a `{"provider": {...}}`
    // envelope so older console requests keep working too.
    const auto wrapped = body.find("provider");
    if (wrapped != body.end() && !wrapped->is_object()) {
        sendError(res, 422, R"(expected a provider object, or {"provider": "<id>"})");
        return;
    }
    json entry = wrapped != body.end() ? *wrapped : body;
    const bool had_explicit_id = entry.contains("id") && entry["id"].is_string() &&
                                 !entry["id"].get<std::string>().empty();
    if (!had_explicit_id) entry["id"] = "inline-probe";
    auto parsed = appConfigFromJson(dumpJson(json{{"providers", json::array({entry})}}));
    if (!parsed || parsed->providers.empty()) {
        sendError(res, 422, parsed ? "expected a provider object" : parsed.error());
        return;
    }
    if (had_explicit_id) {
        const AppConfig current = snapshotConfig();
        inheritStoredProviderSecrets(parsed->providers.front(), entry,
                                     current.provider(parsed->providers.front().id));
    }
    const auto report = validateActiveConfig(*parsed);
    if (!report.ok()) {
        res.status = 422;
        res.set_content(dumpJson(validationJson(report)), "application/json");
        return;
    }
    provider = std::move(parsed->providers.front());
    provider.timeout_sec = std::clamp(provider.timeout_sec, 3, 30);
    provider.connect_timeout_sec = std::clamp(provider.connect_timeout_sec, 1, 20);
    const ProviderProbe probe = probeActiveProvider(provider);
    res.status = 200;
    res.set_content(toJsonString(probe), "application/json");
});
}

} // namespace gale
