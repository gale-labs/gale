#pragma once

#ifndef GALE_DESKTOP_MODULE_BUILD
#include "logic_runtime.hpp"
#include "logic_overview.hpp"
#include "logic_logs.hpp"
#include "logic_settings.hpp"
#include "logic_providers.hpp"
#include "logic_plugins.hpp"
#endif

#ifndef LRDESKTOP_EXPORT
#define LRDESKTOP_EXPORT
#endif

LRDESKTOP_EXPORT namespace lrdesktop {

// ── page parsing ────────────────────────────────────────────────────────────

inline PageData parsePage(std::size_t page, int status, std::string_view body) {
    PageData out;
    out.status = status;
    if (status != 200) {
        return out;
    }
    const Json root = Json::parse(body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return out;
    }
    if (page == 0) {
        return detail::readOverviewPage(root, out);
    }
    if (page == 3) {
        return detail::readLogsPage(root, out);
    }
    if (page == 4) {
        return detail::readPluginsPage(root, out);
    }
    const Json *doc = detail::document(root);
    if (doc == nullptr) {
        return out;
    }
    if (page == 1 || page == 2 || page == 5) {
        out.config_json = root.dump(2);
        out.config_path = detail::text(root, "path");
        out.routing_policy = routingPolicyOf(root);
    }
    detail::readConfigExtras(root, out);
    if (page == 5) {
        // The validation banner and the read-only warning are drawn above the
        // form, so they are read before the server block is checked.
        if (const auto validation = root.find("validation");
            validation != root.end() && validation->is_object()) {
            if (const auto issues = validation->find("issues");
                issues != validation->end() && issues->is_array()) {
                for (const auto &item : *issues) {
                    if (!item.is_object()) {
                        continue;
                    }
                    out.issues.push_back({detail::text(item, "level"), detail::text(item, "path"),
                                          detail::text(item, "message")});
                }
            }
        }
        out.config_read_only = isConfigReadOnly(root);
        const auto server = doc->find("server");
        if (server == doc->end() || !server->is_object()) {
            return out;
        }
        detail::addMetric(out, {"Listen host", "监听地址"}, detail::text(*server, "host"));
        detail::addMetric(out, {"Port", "端口"}, detail::text(*server, "port"));
        detail::addMetric(out, {"Config file", "配置文件"}, out.config_path);
        out.settings = detail::readSettings(*server);
        // The key is not a normal row: it is never read back, so it is appended
        // separately and drawn as a write-only field.
        const Setting key = detail::readAdminKey(*server);
        out.settings.push_back(key);
        out.valid = true;
        return out;
    }
    if (page == 1) {
        const auto providers = doc->find("providers");
        if (providers == doc->end() || !providers->is_array()) {
            return out;
        }
        out.providers = detail::readProviders(*doc);
        for (auto &relay : out.providers) {
            relay.managed_login = std::ranges::any_of(out.plugin_pages, [&](const PluginPage &owner) {
                return owner.management && relay.protocol == "plugin:js-" + owner.id;
            });
        }
        const auto logins = root.find("relay_login_statuses");
        if (logins != root.end() && logins->is_object()) {
            for (auto &provider : out.providers) {
                const auto status = logins->find(provider.id);
                if (status != logins->end() && status->is_string()) {
                    provider.relay_login_status = status->get<std::string>();
                }
            }
        }
        out.valid = true;
        return out;
    }
    if (page == 2) {
        // The relay list is read here too, not only on its own page: the
        // mapping preview needs both halves, and a second GET for the same
        // document would only open a window where the two disagree.
        out.providers = detail::readProviders(*doc);
        out.routes = detail::readRoutes(*doc);
        out.valid = true;
        return out;
    }
    return out;
}

} // namespace lrdesktop
