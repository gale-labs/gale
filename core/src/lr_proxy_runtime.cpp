module;

#include "lr_http.h"
#include <openssl/pem.h>
#include <openssl/err.h>

module gale.core;

import std;
import nlohmann.json;

#include "lr_tls.h"
#include "lr_proxy_internal.h"

namespace gale {
using namespace proxy_detail;

void ProxyServer::Impl::restoreWorkBuddy(const AppConfig &current) {
    const auto plugin = js_plugins.provider("plugin:js-workbuddy-provider");
    if (plugin && plugin->oauth) plugin_logins.restoreWorkBuddy(current, *plugin->oauth);
}

std::filesystem::path ProxyServer::Impl::jsDirectory() const {
    const auto path = configPath();
    return path.empty() ? std::filesystem::path{} : pathFromUtf8(path).parent_path() / "plugins";
}

void ProxyServer::Impl::startJsUsage() {
    std::scoped_lock lock{js_usage_mutex};
    js_usage_stop = false;
    js_usage_worker = std::thread([this] {
        std::unique_lock lock{js_usage_mutex};
        for (;;) {
            js_usage_cv.wait(lock, [this] { return js_usage_stop || !js_usage.empty(); });
            if (js_usage_stop) return;
            auto [run, row] = std::move(js_usage.front());
            js_usage.pop_front();
            lock.unlock();
            run->usage(row);
            lock.lock();
        }
    });
}

void ProxyServer::Impl::stopJsUsage() {
    {
        std::scoped_lock lock{js_usage_mutex};
        js_usage_stop = true;
        js_usage.clear();
    }
    js_usage_cv.notify_all();
    if (js_usage_worker.joinable()) js_usage_worker.join();
}

void ProxyServer::Impl::startPluginUpdates() {
    if (plugin_update_worker.joinable()) return;
    if (std::getenv("GALE_NO_PLUGIN_AUTO_UPDATE") != nullptr) return;
    plugin_update_stop.store(false, std::memory_order_relaxed);
    plugin_update_worker = std::thread([this] {
        std::unique_lock lock{plugin_update_mutex};
        while (true) {
            plugin_update_cv.wait_for(lock, kPluginUpdateInterval,
                                      [this] { return plugin_update_stop.load(std::memory_order_relaxed); });
            if (plugin_update_stop.load(std::memory_order_relaxed)) return;
            lock.unlock();
            try {
                const auto report = js_plugins.checkPluginUpdates(
                    snapshotConfig().server.china_mirror, true);
                if (!report["updated"].empty()) {
                    std::scoped_lock write{config_write_mutex};
                    if (!js_plugins.supportsCodexLogin()) plugin_logins.clearCodex();
                    plugin_logins.retain(js_plugins.activeOAuth());
                    recordSystem(std::format("plugin auto-update installed {} plugin(s)",
                                             report["updated"].size()));
                }
            } catch (const std::exception &e) {
                recordSystem(std::format("plugin auto-update failed: {}", e.what()), "error");
            } catch (...) {
                recordSystem("plugin auto-update failed", "error");
            }
            lock.lock();
        }
    });
}

void ProxyServer::Impl::stopPluginUpdates() {
    plugin_update_stop.store(true, std::memory_order_relaxed);
    plugin_update_cv.notify_all();
    if (plugin_update_worker.joinable()) plugin_update_worker.join();
}

void ProxyServer::Impl::validatePluginProviders(const AppConfig &config, ValidationReport &report) const {
    for (std::size_t i = 0; i < config.providers.size(); ++i) {
        const auto &provider = config.providers[i];
        if (!provider.enabled || !detail::isPluginProtocol(provider.protocol)) continue;
        const auto plugin = js_plugins.provider(provider.protocol);
        if (plugin && plugin->codex_login && !detail::validCodexTransport(provider)) {
            report.issues.push_back({ValidationIssue::Level::Error, std::format("providers[{}].protocol", i),
                                     std::string{detail::kCodexTransportError}});
        } else if (plugin && plugin->oauth && !detail::validPluginTransport(provider, *plugin->oauth)) {
            report.issues.push_back({ValidationIssue::Level::Error, std::format("providers[{}].protocol", i),
                                     detail::kPluginTransportError});
        } else if (!plugin) {
            auto path = std::format("providers[{}].protocol", i);
            if (std::ranges::any_of(report.issues, [&](const auto &issue) {
                    return issue.level == ValidationIssue::Level::Error && issue.path == path;
                })) continue;
            report.issues.push_back({ValidationIssue::Level::Error,
                std::move(path),
                "Plugin protocol is not loaded"});
        }
    }
}

ValidationReport ProxyServer::Impl::validateActiveConfig(const AppConfig &config) const {
    auto report = validate(config);
    validatePluginProviders(config, report);
    return report;
}

ProviderProbe ProxyServer::Impl::probeActiveProvider(const ProviderConfig &provider) {
    if (!detail::isPluginProtocol(provider.protocol)) return probeProvider(provider, provider.timeout_sec);
    const auto plugin = js_plugins.provider(provider.protocol);
    if (!plugin) return {.detail = "Plugin protocol is not loaded"};
    if (plugin->codex_login) {
        const auto transport = plugin_logins.transport(provider);
        if (!transport) return {.detail = transport.error()};
        return detail::probeCodexModels(*transport, provider.timeout_sec);
    }
    std::optional<ProviderConfig> oauth_transport;
    if (plugin->oauth) {
        auto transport = plugin_logins.transport(provider, plugin->id, *plugin->oauth);
        if (!transport) return {.detail = transport.error()};
        oauth_transport = std::move(*transport);
    }
    if (plugin->id == detail::kWorkBuddy && oauth_transport)
        return detail::workBuddyModels(*oauth_transport, plugin->models_path);
    if (plugin->has("models")) {
        json state = json::object();
        auto result = plugin->call("models", json{{"provider", provider.id},
                                                 {"model_ids", provider.models}}, json::object(), state);
        if (result && result->is_array() && result->size() <= 4096 &&
            std::ranges::all_of(*result, [](const auto &v) { return v.is_string() && !v.empty(); })) {
            return {.reachable = true, .status = 200, .models = result->get<std::vector<std::string>>()};
        }
        return {.detail = "Plugin model discovery failed"};
    }
    return detail::probePluginProvider(oauth_transport ? *oauth_transport : provider, provider.timeout_sec, plugin->models_path);
}

std::expected<void, std::string> ProxyServer::Impl::saveAccounts(const AppConfig &next) {
    if (!validateActiveConfig(next).ok()) return std::unexpected("Invalid plugin account");
    const auto path = configPath();
    if (!path.empty()) {
        ConfigStore store;
        store.config() = next;
        if (auto written = store.saveAs(pathFromUtf8(path)); !written)
            return std::unexpected("Could not save plugin account");
    }
    applyConfig(next);
    return {};
}

std::expected<std::string, std::string> ProxyServer::Impl::connectWorkBuddy(const detail::PluginOAuth &oauth,
                                                       const ProviderConfig &transport) {
    const auto plugin = js_plugins.provider(detail::kWorkBuddyProtocol);
    if (!plugin || !plugin->oauth || *plugin->oauth != oauth || plugin->presets.empty())
        return std::unexpected("Unknown login provider");
    auto next = snapshotConfig();
    const auto &preset = plugin->presets.front();
    const bool creating = transport.id.empty();
    auto *relay = next.provider(transport.id);
    if (creating) {
        const auto suffix = hexId(6);
        const auto id = preset.at("id").get<std::string>() + "-" + suffix;
        if (suffix.empty() || next.provider(id)) return std::unexpected("Invalid plugin account");
        relay = &next.providers.emplace_back();
        relay->id = id;
        relay->name = preset.at("name").get<std::string>() + " · " + suffix.substr(0, 6);
        relay->base_url = oauth.base_url;
        relay->supports_stream = preset.value("supports_stream", true);
        relay->protocol = detail::kWorkBuddyProtocol;
    } else if (!relay || relay->protocol != detail::kWorkBuddyProtocol ||
               !detail::validPluginTransport(*relay, oauth)) {
        return std::unexpected("Unknown login provider");
    }
    auto catalog = detail::workBuddyModels(transport, plugin->models_path);
    relay->enabled = true;
    // A transient catalog error must not throw away a successful login.
    // Discovery never selects models, even on first login or after clearing the selection.
    if (auto saved = saveAccounts(next); !saved) return std::unexpected(saved.error());
    workbuddy_catalogs[relay->id] = std::move(catalog.models);
    return relay->id;
}

// Swaps the routing model in one place, because two callers need it: the
// console's edit and the file watcher below. In-flight requests keep the
// config they began with; the next request sees this one.
void ProxyServer::Impl::applyConfig(const AppConfig &config) {
    const auto previous = snapshotConfig();
    for (const auto &old : previous.providers) {
        if (!old.protocol.starts_with(detail::kJsProtocolPrefix)) continue;
        const auto *next = config.provider(old.id);
        if (old.protocol == detail::kWorkBuddyProtocol && (!next || next->protocol != old.protocol))
            workbuddy_catalogs.erase(old.id);
        if ((!next || next->protocol != old.protocol) &&
            !plugin_logins.forgetRelay(old.protocol.substr(detail::kJsProtocolPrefix.size()), old.id))
            recordSystem("Could not clear WorkBuddy login from the system keyring", "warn");
    }
    {
        std::scoped_lock lock{config_mutex};
        this->config = config;
        ++config_revision;
    }
    router.setConfig(config);
    upstream_limiter.setConfig(config);
    response_cache.configure(config.server.response_cache_ttl_sec,
                            config.server.response_cache_max_entries);
    {
        std::scoped_lock lock{telemetry_mutex};
        traffic_bucket_sec = std::clamp(config.server.traffic_bucket_sec, 60, 86400);
        traffic_bucket_count =
            static_cast<std::size_t>(std::clamp(config.server.traffic_bucket_count, 2, 10000));
        log.setCapacity(static_cast<std::size_t>(std::max(16, config.server.log_capacity)));
        // A narrower window than the trend currently holds trims it now
        // rather than at the next bucket boundary, so the chart reflects
        // the setting the operator just saved.
        while (hourly.size() > traffic_bucket_count) {
            hourly.pop_front();
        }
    }
    {
        std::scoped_lock lock{otlp_mutex};
        otlp_endpoint = config.server.otlp_endpoint;
    }
    // A live edit decides whether the next flush writes anything, and marking
    // it dirty is what makes switching the flag on take effect now rather than
    // at the next request.
    setPersistence(config.server.persist_telemetry);
    markStateDirty();
}

void ProxyServer::Impl::rememberConfigStamp() {
    const std::string path = configPath();
    if (path.empty()) {
        config_stamp_valid = false;
        return;
    }
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(pathFromUtf8(path), ec);
    if (ec) {
        config_stamp_valid = false;
        return;
    }
    config_stamp = stamp;
    config_size = std::filesystem::file_size(pathFromUtf8(path), ec);
    config_stamp_valid = !ec;
}

void ProxyServer::Impl::checkConfigFile() {
    std::scoped_lock write{config_write_mutex};
    const std::string path = configPath();
    if (path.empty() || !snapshotConfig().server.reload_on_change) {
        return;
    }
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(pathFromUtf8(path), ec);
    if (ec) {
        return; // the file went away; the server keeps the config it has
    }
    const std::uintmax_t size = std::filesystem::file_size(pathFromUtf8(path), ec);
    if (ec) {
        return;
    }
    if (config_stamp_valid && stamp == config_stamp && size == config_size) {
        return;
    }
    rememberConfigStamp();

    auto loaded = ConfigStore::load(pathFromUtf8(path));
    if (!loaded) {
        recordSystem(std::format("config changed on disk but did not load: {}", loaded.error()),
                     "error");
        return;
    }
    // The console's own save writes the file too; reloading what is already
    // running would only log a line that says nothing happened.
    if (toJsonString(loaded->config()) == toJsonString(snapshotConfig())) {
        return;
    }
    const auto report = validateActiveConfig(loaded->config());
    if (!report.ok()) {
        recordSystem("config changed on disk but failed validation; keeping the active config", "error");
        return;
    }
    applyConfig(loaded->config());
    recordSystem(std::format("config reloaded from {} (file changed)", path));
}

} // namespace gale
