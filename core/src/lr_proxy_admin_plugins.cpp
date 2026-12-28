module;

#include "lr_http.h"

module gale.core;

import std;
import nlohmann.json;

#include "lr_proxy_internal.h"

namespace gale {
using namespace proxy_detail;

namespace {

void sendPluginBusinessError(h::Response &res, int status, std::string message,
                             std::string type, std::string code, std::string reason) {
    json body = errorBody(std::move(message), std::move(type), std::move(code));
    body["error"]["reason"] = std::move(reason);
    res.status = status;
    res.set_content(dumpJson(body), "application/json");
}

} // namespace

void ProxyServer::Impl::registerPluginRoutes(ProxyServer &owner) {
    auto &srv = *server;
// ── management surface ──────────────────────────────────────────────────

const std::string admin{ProxyServer::kAdminPrefix};

srv.Get(admin + "/plugins", [this](const h::Request &, h::Response &res) {
    res.set_content(dumpJson(js_plugins.describe(&plugin_logins)), "application/json");
});
const auto allowPluginWrite = [this, &owner](const h::Request &req, h::Response &res, std::string_view operation = "install") {
    const bool login = operation == "login";
    const bool removal = operation == "remove";
    const bool update = operation == "update";
    const auto config = snapshotConfig();
    const auto localHost = [](std::string_view host) {
        return host == "127.0.0.1" || host == "localhost" || host == "[::1]" ||
               startsWith(host, "127.0.0.1:") || startsWith(host, "localhost:") || startsWith(host, "[::1]:");
    };
    if (!Impl::authorized(config, req) ||
        (config.server.api_key.empty() && owner.boundAddress() != "127.0.0.1" &&
         owner.boundAddress() != "::1" && owner.boundAddress() != "localhost") ||
        (config.server.api_key.empty() && !localHost(req.get_header_value("Host")))) {
        sendError(res, 403, login ? "Plugin login requires a loopback listener or an API key" :
                  removal ? "Plugin removal requires a loopback listener or an API key" :
                  update ? "Plugin updates require a loopback listener or an API key" :
                  "Plugin installation requires a loopback listener or an API key",
                  "authentication_error", login ? "plugin_login_forbidden" : removal ? "plugin_remove_forbidden" :
                  update ? "plugin_update_forbidden" : "plugin_install_forbidden");
        return false;
    }
    // An update request may carry no body at all (`check-updates` defaults
    // to apply_auto), so only a body has to declare itself as JSON.
    if (update && req.body.empty()) return true;
    const auto content_type = req.get_header_value("Content-Type");
    if (!ciEqual(trim(std::string_view{content_type}.substr(0, content_type.find(';'))), "application/json")) {
        sendError(res, 415, login ? "Expected a JSON login request" : removal ? "Expected a JSON plugin removal request" :
                  update ? "Expected a JSON plugin update request" : "Expected a JSON plugin upload", "invalid_request",
                  login ? "plugin_login_failed" : removal ? "plugin_remove_failed" :
                  update ? "plugin_update_failed" : "plugin_install_failed");
        return false;
    }
    return true;
};
// Mutate only a named relay in the latest configuration. A panel never
// receives the full document or supplies a protocol, origin or credential.
const auto accounts = [this, allowPluginWrite](const h::Request &req, h::Response &res) {
    std::scoped_lock write{config_write_mutex};
    const bool change = req.method == "POST";
    if (change && !allowPluginWrite(req, res, "login")) return;
    const std::string id = req.matches[1].str();
    const std::string protocol = std::string{detail::kJsProtocolPrefix} + id;
    const auto plugin = js_plugins.provider(protocol);
    if (!plugin || !plugin->enabled || !plugin->ui.is_object() || !plugin->ui.value("management", false)) {
        sendError(res, 404, "Unknown management page", "invalid_request", "unknown_plugin");
        return;
    }
    auto config = snapshotConfig();
    if (!change) {
        json rows = json::array();
        const auto metrics = [](const ProviderStat &s) {
            return json{{"requests", s.requests}, {"successes", s.successes}, {"failures", s.failures},
                        {"aborted", s.aborted}, {"tokens_prompt", s.tokens_prompt},
                        {"tokens_completion", s.tokens_completion}, {"latency_ms_total", s.latency_ms_total},
                        {"cost_usd", s.cost_usd}};
        };
        ProviderStat total;
        for (const auto &relay : config.providers) {
            if (relay.protocol != protocol) continue;
            ProviderStat usage;
            {
                std::scoped_lock lock{telemetry_mutex};
                const auto it = stats.find(relay.id);
                if (it != stats.end() &&
                    (it->second.protocol.empty() || it->second.protocol == protocol)) usage = it->second;
            }
            total.requests += usage.requests;
            total.successes += usage.successes;
            total.failures += usage.failures;
            total.aborted += usage.aborted;
            total.tokens_prompt += usage.tokens_prompt;
            total.tokens_completion += usage.tokens_completion;
            total.latency_ms_total += usage.latency_ms_total;
            total.cost_usd += usage.cost_usd;
            rows.push_back({{"id", relay.id}, {"name", relay.name}, {"enabled", relay.enabled},
                            {"models", relay.models}, {"usage", metrics(usage)},
                            {"available_models", workbuddy_catalogs[relay.id]},
                            {"login_status", plugin->oauth ?
                                plugin_logins.relayStatus(relay, id, *plugin->oauth) : "signed_out"}});
        }
        res.set_content(dumpJson(json{{"plugin", id}, {"accounts", rows},
                                  {"total", metrics(total)}}), "application/json");
        return;
    }
    const auto body = json::parse(req.body, nullptr, false);
    const auto invalid = [&] {
        sendError(res, 400, "Invalid plugin account", "invalid_request", "invalid_account");
    };
    if (!body.is_object() || !body.contains("id") || !body["id"].is_string() ||
        !body.contains("action") || !body["action"].is_string()) return invalid();
    const auto account = body["id"].get<std::string>();
    const auto action = body["action"].get<std::string>();
    auto *relay = config.provider(account);
    if (id != detail::kWorkBuddy || !relay || relay->protocol != protocol) return invalid();
    if (action == "refresh" && body.size() == 2 && plugin->oauth) {
        auto transport = plugin_logins.transport(*relay, id, *plugin->oauth);
        if (!transport) {
            sendError(res, 409, "Sign in to the provider plugin first", "invalid_request", "login_required");
            return;
        }
        auto catalog = detail::workBuddyModels(*transport, plugin->models_path);
        if (catalog.models.empty()) {
            sendError(res, 502, "Could not load WorkBuddy models", "upstream_error", "model_discovery_failed");
            return;
        }
        workbuddy_catalogs[account] = std::move(catalog.models);
        res.set_content(R"({"ok":true})", "application/json");
        return;
    } else if ((action == "add_model" || action == "remove_model") && body.size() == 3 &&
               body.contains("model") && body["model"].is_string()) {
        const auto model = body["model"].get<std::string>();
        if (action == "add_model") {
            const auto found = workbuddy_catalogs.find(account);
            if (found == workbuddy_catalogs.end() || !std::ranges::contains(found->second, model))
                return invalid();
            if (!std::ranges::contains(relay->models, model)) relay->models.push_back(model);
        } else if (!std::erase(relay->models, model)) return invalid();
    } else if (action == "unlink" && body.size() == 2) {
        std::erase_if(config.providers, [&](const auto &p) { return p.protocol == protocol && p.id == account; });
    } else return invalid();
    if (auto saved = saveAccounts(config); !saved) {
        sendError(res, 422, saved.error(), "invalid_request", "account_write_failed");
        return;
    }
    res.set_content(R"({"ok":true})", "application/json");
};
const auto accountPath = admin + "/plugins/([A-Za-z0-9_.-]+)/accounts";
srv.Get(accountPath, accounts);
srv.Post(accountPath, accounts);

const auto installedPluginReply = [this](h::Response &res, const std::expected<std::string, std::string> &installed) {
    if (!installed) {
        const auto &error = installed.error();
        const int status = error == "Plugin is already installed" ? 409 :
                           error == "Unknown marketplace plugin" ? 404 :
                           error == "Cannot download marketplace plugin" || error == "Marketplace plugin integrity check failed" ||
                           error == "Cannot download plugin from the selected source" ||
                           error == "Plugin package integrity check failed" ? 502 : 422;
        sendError(res, status, error, "invalid_request", "plugin_install_failed");
        return;
    }
    res.status = 201;
    auto result = js_plugins.describe(&plugin_logins);
    result["installed"] = *installed;
    res.set_content(dumpJson(result), "application/json");
};
srv.Get(admin + "/plugins/market", [this](const h::Request &req, h::Response &res) {
    const bool refresh = req.has_param("refresh") && req.get_param_value("refresh") == "1";
    res.set_content(dumpJson(detail::pluginMarketCatalog(
                        snapshotConfig().server.china_mirror, refresh)),
                    "application/json");
});
srv.Post(admin + "/plugins/market/install", [this, allowPluginWrite, installedPluginReply](const h::Request &req, h::Response &res) {
    if (!allowPluginWrite(req, res)) return;
    const auto body = req.body.size() <= 1024 ? json::parse(req.body, nullptr, false) : json{};
    if (!body.is_object() || body.size() != 1 || !body.contains("id") || !body["id"].is_string()) {
        sendError(res, 400, "Expected a marketplace plugin ID", "invalid_request", "plugin_install_failed");
        return;
    }
    installedPluginReply(res, js_plugins.installFromMarket(
                                body["id"].get_ref<const std::string &>(),
                                snapshotConfig().server.china_mirror));
});
srv.Post(admin + "/plugins/install", [this, allowPluginWrite, installedPluginReply](const h::Request &req, h::Response &res) {
    if (!allowPluginWrite(req, res)) return;
    if (req.body.size() > detail::kMaxPluginUpload) {
        sendError(res, 413, "Invalid plugin package files or size", "invalid_request", "plugin_install_failed");
        return;
    }
    const auto body = json::parse(req.body, nullptr, false);
    if (!body.is_object()) {
        sendError(res, 400, "Invalid plugin package files or size", "invalid_request", "plugin_install_failed");
        return;
    }
    installedPluginReply(res, js_plugins.install(body));
});
srv.Post(admin + "/plugins/remove", [this, allowPluginWrite](const h::Request &req, h::Response &res) {
    std::scoped_lock write{config_write_mutex};
    if (!allowPluginWrite(req, res, "remove")) return;
    const auto body = req.body.size() <= 1024 ? json::parse(req.body, nullptr, false) : json{};
    if (!body.is_object() || body.size() != 1 || !body.contains("id") || !body["id"].is_string()) {
        sendError(res, 400, "Expected a JSON plugin removal request", "invalid_request", "plugin_remove_failed");
        return;
    }
    const auto &id = body["id"].get_ref<const std::string &>();
    const auto protocol = "plugin:js-" + id;
    if (std::ranges::any_of(snapshotConfig().providers, [&](const auto &p) {
            return p.enabled && p.protocol == protocol;
        })) {
        sendError(res, 409, "Disable the relays that use this plugin first", "invalid_request", "plugin_in_use");
        return;
    }
    const auto removed = js_plugins.remove(id);
    if (!removed) {
        sendError(res, removed.error() == "Unknown plugin" ? 404 : 500, removed.error(),
                  "invalid_request", "plugin_remove_failed");
        return;
    }
    if (id == detail::kCodexPlugin) plugin_logins.clearCodex();
    if (id == "workbuddy-provider") {
        for (const auto &relay : snapshotConfig().providers) {
            if (relay.protocol == protocol && !plugin_logins.forgetRelay(id, relay.id))
                recordSystem("Could not clear WorkBuddy login from the system keyring", "warn");
        }
    }
    plugin_logins.retain(js_plugins.activeOAuth());
    restoreWorkBuddy(snapshotConfig());
    auto reply = js_plugins.describe(&plugin_logins);
    reply["cleanup_pending"] = !*removed;
    res.set_content(dumpJson(reply), "application/json");
});
for (const std::string_view action : {"start", "complete", "cancel"}) {
    srv.Post(admin + "/plugins/login/" + std::string{action},
                [this, allowPluginWrite, action](const h::Request &req, h::Response &res) {
        std::scoped_lock write{config_write_mutex};
        if (!allowPluginWrite(req, res, "login")) return;
        const auto body = req.body.size() <= 16 * 1024 ? json::parse(req.body, nullptr, false) : json{};
        const char *key = action == "start" ? "provider" : "id";
        // A poll login has no callback to paste, so `complete` accepts an
        // empty string for it. `start` may name the relay it signs in for,
        // which is how one plugin holds a token per account.
        const bool has_account = action == "start" && body.contains("account");
        const auto fields = action == "complete" || has_account ? 2u : 1u;
        if (!body.is_object() || body.size() != fields ||
            !body.contains(key) || !body[key].is_string() || body[key] == "" ||
            (has_account && !body["account"].is_string()) ||
            (action == "complete" && (!body.contains("callback") || !body["callback"].is_string()))) {
            sendPluginBusinessError(res, 400, "Expected a JSON login request", "invalid_request",
                                    "plugin_login_failed", "invalid_request");
            return;
        }
        const auto &value = body[key].get_ref<const std::string &>();
        if (has_account && !body["account"].get_ref<const std::string &>().empty() &&
            (value == "codex" || value == detail::kCodexPlugin)) {
            sendPluginBusinessError(res, 400, "Expected a JSON login request", "invalid_request",
                                    "plugin_login_failed", "invalid_request");
            return;
        }
        const auto result = [&]() -> std::expected<json, std::string> {
            if (action == "cancel") return plugin_logins.cancel(value);
            if (action == "complete") {
                return plugin_logins.complete(value, body["callback"].get_ref<const std::string &>(),
                    [this](const detail::PluginOAuth &oauth, const ProviderConfig &transport) {
                        return connectWorkBuddy(oauth, transport);
                    });
            }
            // The desktop historically sent the short name. Both names share
            // the same plugin-wide session and enabled-plugin check.
            if (value == "codex" || value == detail::kCodexPlugin) {
                if (!js_plugins.supportsCodexLogin()) return std::unexpected("Enable the Codex subscription plugin first");
                return plugin_logins.start("codex");
            }
            // A relay id signs in for that one relay, so the same plugin can
            // hold a token per account. A bare plugin id keeps the older
            // one-token-per-plugin shape.
            const auto account = body.value("account", std::string{});
            if (!account.empty()) {
                // `snapshotConfig()` returns a copy, so the relay is taken by
                // value: a pointer into that temporary would dangle before
                // the comparison runs.
                const auto config = snapshotConfig();
                const auto *relay = config.provider(account);
                if (!relay || relay->protocol != std::string{detail::kJsProtocolPrefix} + value)
                    return std::unexpected("Unknown login provider");
            }
            const auto plugin = js_plugins.provider(std::string{detail::kJsProtocolPrefix} + value);
            if (!plugin || !plugin->oauth) return std::unexpected("Unknown login provider");
            if (value == detail::kWorkBuddy && (plugin->oauth->mode != "poll" ||
                !plugin->ui.is_object() || !plugin->ui.value("management", false)))
                return std::unexpected("Unknown login provider");
            return plugin_logins.start(plugin->id, *plugin->oauth, account);
        }();
        if (!result) {
            const auto &error = result.error();
            const auto failure = [&]() -> std::pair<int, std::string_view> {
                if (error == "Unknown login provider") return {400, "unknown_provider"};
                if (error == detail::kInvalidPluginCallback) return {400, "invalid_callback"};
                if (error == "Unknown plugin login session") return {404, "session_not_found"};
                if (error == "A plugin login is already in progress") return {409, "login_in_progress"};
                if (error == "Plugin login is busy") return {409, "login_busy"};
                if (error == "Enable the Codex subscription plugin first") return {409, "plugin_disabled"};
                return {502, "upstream_failed"};
            }();
            sendPluginBusinessError(res, failure.first, error, "invalid_request", "plugin_login_failed",
                                    std::string{failure.second});
            return;
        }
        if (!result->value("persisted", true))
            recordSystem("WorkBuddy login is available only for this session", "warn");
        res.set_content(dumpJson(*result), "application/json");
    });
}
srv.Post(admin + "/plugins/action", [this, allowPluginWrite](const h::Request &req, h::Response &res) {
    if (!allowPluginWrite(req, res, "login")) return;
    const auto body = req.body.size() <= 1024 ? json::parse(req.body, nullptr, false) : json{};
    if (!body.is_object() || body.size() != 2 || !body.contains("id") || !body["id"].is_string() ||
        !body.contains("action") || !body["action"].is_string()) {
        sendPluginBusinessError(res, 400, "Invalid plugin action request", "invalid_request_error",
                                "invalid_request", "invalid_request");
        return;
    }
    const auto plugin = js_plugins.provider(std::string{detail::kJsProtocolPrefix} + body["id"].get<std::string>());
    if (!plugin || !plugin->oauth || !plugin->ui.contains("actions")) {
        sendPluginBusinessError(res, 404, "Unknown plugin action", "invalid_request_error",
                                "invalid_request", "unknown_action");
        return;
    }
    const auto &actions = plugin->ui["actions"];
    const auto action = std::ranges::find_if(actions, [&](const auto &entry) { return entry["key"] == body["action"]; });
    if (action == actions.end()) {
        sendPluginBusinessError(res, 404, "Unknown plugin action", "invalid_request_error",
                                "invalid_request", "unknown_action");
        return;
    }
    ProviderConfig provider{.base_url = plugin->oauth->base_url, .timeout_sec = 10, .connect_timeout_sec = 4};
    const auto transport = plugin_logins.transport(provider, plugin->id, *plugin->oauth);
    if (!transport) {
        sendPluginBusinessError(res, 409, transport.error(), "invalid_request_error",
                                "invalid_request", "credentials_unavailable");
        return;
    }
    const auto result = detail::requestPluginAction(*transport, (*action)["path"].get_ref<const std::string &>(),
        (*action)["method"] == "POST", action->value("results", json::array()));
    if (!result) {
        sendPluginBusinessError(res, 502, result.error(), "invalid_request_error",
                                "invalid_request", "upstream_failed");
        return;
    }
    res.set_content(dumpJson(json{{"values", *result}}), "application/json");
});
srv.Post(admin + "/plugins", [this](const h::Request &req, h::Response &res) {
    std::scoped_lock write{config_write_mutex};
    auto body = req.body.size() <= 512 * 1024 ? json::parse(req.body, nullptr, false) : json{};
    if (!body.is_object() || !body.contains("id") || !body["id"].is_string()) {
        sendError(res, 400, "Expected a plugin id and settings", "invalid_request", "invalid_plugin_settings");
        return;
    }
    const auto id = body["id"].get<std::string>();
    if (body.contains("enabled") && body["enabled"] == false &&
        std::ranges::any_of(snapshotConfig().providers, [&](const auto &p) {
            return p.enabled && p.protocol == "plugin:js-" + id;
        })) {
        sendError(res, 409, "Disable the relays that use this plugin first", "invalid_request", "plugin_in_use");
        return;
    }
    if (auto edited = js_plugins.edit(id, body); !edited) {
        sendError(res, 422, edited.error(), "invalid_request", "invalid_plugin_settings");
        return;
    }
    if (id == detail::kCodexPlugin && !js_plugins.supportsCodexLogin()) plugin_logins.clearCodex();
    plugin_logins.retain(js_plugins.activeOAuth());
    restoreWorkBuddy(snapshotConfig());
    res.set_content(dumpJson(js_plugins.describe(&plugin_logins)), "application/json");
});
srv.Post(admin + "/plugins/reload", [this](const h::Request &, h::Response &res) {
    std::scoped_lock write{config_write_mutex};
    js_plugins.reload(jsDirectory());
    if (!js_plugins.supportsCodexLogin()) plugin_logins.clearCodex();
    plugin_logins.retain(js_plugins.activeOAuth());
    restoreWorkBuddy(snapshotConfig());
    res.set_content(dumpJson(js_plugins.describe(&plugin_logins)), "application/json");
});
srv.Post(admin + "/plugins/check-updates", [this, allowPluginWrite](const h::Request &req, h::Response &res) {
    std::scoped_lock write{config_write_mutex};
    if (!allowPluginWrite(req, res, "update")) return;
    const auto body = req.body.size() <= 1024 ? json::parse(req.body, nullptr, false) : json{};
    const bool apply_auto = body.is_object() && body.value("apply_auto", true);
    auto report = js_plugins.checkPluginUpdates(
        snapshotConfig().server.china_mirror, apply_auto);
    if (!js_plugins.supportsCodexLogin()) plugin_logins.clearCodex();
    plugin_logins.retain(js_plugins.activeOAuth());
    restoreWorkBuddy(snapshotConfig());
    report["plugins"] = js_plugins.describe(&plugin_logins)["plugins"];
    res.set_content(dumpJson(report), "application/json");
});
srv.Post(admin + "/plugins/update", [this, allowPluginWrite](const h::Request &req, h::Response &res) {
    std::scoped_lock write{config_write_mutex};
    if (!allowPluginWrite(req, res, "update")) return;
    const auto body = req.body.size() <= 1024 ? json::parse(req.body, nullptr, false) : json{};
    if (!body.is_object() || body.size() != 1 || !body.contains("id") || !body["id"].is_string()) {
        sendError(res, 400, "Expected a plugin id", "invalid_request", "plugin_update_failed");
        return;
    }
    const auto updated = js_plugins.updatePlugin(
        body["id"].get_ref<const std::string &>(), snapshotConfig().server.china_mirror);
    if (!updated) {
        const auto &error = updated.error();
        const int status = error == "Unknown plugin" ? 404 :
                           error == "Cannot download marketplace plugin" ||
                           error == "Marketplace plugin integrity check failed" ||
                           error == "No downloadable update for this plugin" ? 502 : 422;
        sendError(res, status, error, "invalid_request", "plugin_update_failed");
        return;
    }
    if (!js_plugins.supportsCodexLogin()) plugin_logins.clearCodex();
    plugin_logins.retain(js_plugins.activeOAuth());
    restoreWorkBuddy(snapshotConfig());
    res.set_content(dumpJson(js_plugins.describe(&plugin_logins)), "application/json");
});
}

} // namespace gale
