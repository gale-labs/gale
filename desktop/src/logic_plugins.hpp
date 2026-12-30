#pragma once

#ifndef GALE_DESKTOP_MODULE_BUILD
#include "logic_base.hpp"

#include <regex>
#endif

#ifndef LRDESKTOP_EXPORT
#define LRDESKTOP_EXPORT
#endif

LRDESKTOP_EXPORT namespace lrdesktop {


namespace detail {

inline PageData &readPluginsPage(const Json &root, PageData &out) {
        const auto plugins = root.find("plugins");
        if (plugins == root.end() || !plugins->is_array()) {
            return out;
        }
        for (const auto &entry : *plugins) {
            if (!entry.is_object()) {
                continue;
            }
            Plugin plugin;
            plugin.id = detail::text(entry, "id");
            plugin.login_status = detail::text(entry, "login_status");
            plugin.login = detail::text(entry, "login");
            plugin.login_provider = detail::text(entry, "login_provider");
            plugin.error = detail::text(entry, "error");
            plugin.enabled = detail::flag(entry, "enabled", true);
            plugin.failures = detail::integer(entry, "failures", 0);
            plugin.calls = static_cast<std::uint64_t>(std::max<std::int64_t>(
                0, detail::integer(entry, "calls", 0)));
            plugin.avg_ms = detail::number(entry, "avg_ms", 0.0);
            plugin.max_ms = detail::number(entry, "max_ms", 0.0);
            plugin.last_error = detail::text(entry, "last_error");
            if (const auto hooks = entry.find("hooks"); hooks != entry.end() && hooks->is_array()) {
                for (const auto &hook : *hooks) {
                    if (hook.is_string() && !hook.get_ref<const std::string &>().empty()) {
                        plugin.hooks.push_back(hook.get<std::string>());
                    }
                }
            }
            plugin.version = detail::text(entry, "version");
            plugin.source = detail::text(entry, "source");
            plugin.latest_version = detail::text(entry, "latest_version");
            plugin.official = detail::flag(entry, "official", false);
            plugin.auto_update = detail::text(entry, "auto_update");
            plugin.auto_update_effective = detail::flag(entry, "auto_update_effective", false);
            plugin.pinned = detail::flag(entry, "pinned", false);
            plugin.update_available = detail::flag(entry, "update_available", false);
            if (const auto options = entry.find("options");
                options != entry.end() && options->is_object()) {
                plugin.options = options->dump(2);
            }
            // Either `{authorize, token, upstream}` or a list of strings/objects.
            if (const auto endpoints = entry.find("login_endpoints"); endpoints != entry.end()) {
                if (endpoints->is_array()) {
                    for (const auto &endpoint : *endpoints) {
                        if (endpoint.is_string()) {
                            const std::string value = endpoint.get<std::string>();
                            if (!value.empty()) {
                                plugin.login_endpoints.push_back({value, value});
                            }
                        } else if (endpoint.is_object()) {
                            LoginEndpoint item;
                            item.name = detail::text(endpoint, "name");
                            item.url = detail::text(endpoint, "url");
                            if (item.name.empty()) {
                                item.name = item.url;
                            }
                            if (!item.url.empty()) {
                                plugin.login_endpoints.push_back(std::move(item));
                            }
                        }
                    }
                } else if (endpoints->is_object()) {
                    for (auto it = endpoints->begin(); it != endpoints->end(); ++it) {
                        if (it.value().is_string() && !it.value().get<std::string>().empty()) {
                            plugin.login_endpoints.push_back(
                                {it.key(), it.value().get<std::string>()});
                        }
                    }
                }
            }
            if (const auto ui = entry.find("ui"); ui != entry.end() && ui->is_object()) {
                plugin.title = detail::localized(detail::child(*ui, "title"));
                plugin.page = detail::flag(*ui, "page", false);
                plugin.management = plugin.page && detail::flag(*ui, "management", false);
                if (const auto fields = ui->find("fields");
                    fields != ui->end() && fields->is_array()) {
                    for (const auto &item : *fields) {
                        if (!item.is_object()) {
                            continue;
                        }
                        PluginField field;
                        field.key = detail::text(item, "key");
                        if (field.key.empty()) {
                            continue;
                        }
                        // The plugin spells the control `type`; the docs show
                        // both, so either key is accepted.
                        field.kind = detail::text(item, "kind");
                        if (field.kind.empty()) {
                            field.kind = detail::text(item, "type");
                        }
                        if (field.kind.empty()) {
                            field.kind = "text";
                        }
                        field.label = detail::localized(detail::child(item, "label"));
                        if (field.label.empty()) {
                            field.label = field.key;
                        }
                        field.hint = detail::localized(detail::child(item, "hint"));
                        plugin.fields.push_back(std::move(field));
                    }
                }
                if (const auto actions = ui->find("actions");
                    actions != ui->end() && actions->is_array()) {
                    for (const auto &item : *actions) {
                        if (!item.is_object()) {
                            continue;
                        }
                        PluginAction action;
                        action.key = detail::text(item, "key");
                        if (action.key.empty()) {
                            continue;
                        }
                        action.label = detail::localized(detail::child(item, "label"));
                        if (action.label.empty()) {
                            action.label = action.key;
                        }
                        action.method = detail::text(item, "method");
                        if (action.method.empty()) {
                            action.method = "GET";
                        }
                        if (const auto results = item.find("results");
                            results != item.end() && results->is_array()) {
                            for (const auto &field : *results) {
                                if (!field.is_object()) {
                                    continue;
                                }
                                const std::string key = detail::text(field, "key");
                                if (key.empty()) {
                                    continue;
                                }
                                std::string label = detail::localized(detail::child(field, "label"));
                                action.results.push_back({label.empty() ? key : std::move(label), key});
                            }
                        }
                        plugin.actions.push_back(std::move(action));
                    }
                }
            }
            out.plugins.push_back(std::move(plugin));
        }
    out.valid = true;
    return out;
}

} // namespace detail

inline PageData parsePluginsPage(int status, std::string_view body) {
    PageData out;
    out.status = status;
    if (status != 200) {
        return out;
    }
    const Json root = Json::parse(body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return out;
    }
    return detail::readPluginsPage(root, out);
}

// What the market search and kind filter show. Market entries have no localized
// description on the wire here, so the human-facing names are paired in both
// languages and the id stays filterable in either.
inline Label marketKindLabel(std::string_view kind) {
    if (kind == "middleware") return {"Middleware", "中间件"};
    if (kind == "provider") return {"Provider", "中转提供方"};
    return {"All types", "全部类型"};
}

// Short descriptions for the market entries the project ships. Unknown ids get
// no invented copy: the id, kind, version and source are still shown.
inline Label marketDescription(std::string_view id) {
    if (id == "model-map") return {"Rewrites model names before a request reaches a relay.",
                                  "请求到达中转站前重写模型名。"};
    if (id == "system-prompt") return {"Adds a system prompt to requests that do not carry one.",
                                      "为没有系统提示词的请求补上系统提示词。"};
    if (id == "word-guard") return {"Blocks or replaces configured words in prompts.",
                                   "拦截或替换提示词中配置的词语。"};
    if (id == "think-tags") return {"Normalizes reasoning tags between protocols.",
                                   "在不同协议间规范思考标签。"};
    if (id == "param-override") return {"Overrides request parameters with configured values.",
                                        "用配置值覆盖请求参数。"};
    if (id == "example-provider") return {"A minimal provider plugin example.", "最小中转提供方插件示例。"};
    if (id == "codex-subscription") return {"Signs Codex subscription requests in with a local browser flow.",
                                           "用本地浏览器流程登录 Codex 订阅请求。"};
    return {};
}

// The gateway accepts lowercase letters, digits, underscores and hyphens.
// Checking before upload turns a rejected install into a field error instead of
// a failed request.
inline bool validPluginId(std::string_view id) {
    if (id.empty()) {
        return false;
    }
    for (const char c : id) {
        const bool letter = c >= 'a' && c <= 'z';
        const bool digit = c >= '0' && c <= '9';
        if (!letter && !digit && c != '_' && c != '-') {
            return false;
        }
    }
    return true;
}

inline bool marketMatches(const MarketEntry &entry, std::string_view query,
                          std::string_view kind) {
    if (kind == "middleware" || kind == "provider") {
        const std::string actual = lower(entry.kind);
        // Provider plugins declare either `provider` or `example-provider`.
        if (kind == "provider" ? actual.find("provider") == std::string::npos
                                : actual.find("provider") != std::string::npos) {
            return false;
        }
    }
    if (query.empty()) {
        return true;
    }
    const std::string needle = lower(query);
    for (const std::string *field : {&entry.id, &entry.kind, &entry.source, &entry.url}) {
        if (lower(*field).find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

// The market's two kinds, plus `all`. `provider` entries can be added as a
// relay; `middleware` entries only as a plugin.
inline bool filterMarket(const MarketEntry &entry, std::string_view query, std::string_view kind) {
    if (kind != "all" && entry.kind != kind) {
        return false;
    }
    const std::string needle = lower(query);
    if (needle.empty()) {
        return true;
    }
    for (const std::string *field : {&entry.id, &entry.kind, &entry.version, &entry.source, &entry.url}) {
        if (lower(*field).find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

// `GET /plugins/market` answers `{entries:[{id,kind,version,source,url}]}`. An
// entry the gateway already has is marked rather than removed: a market that
// hides what is installed cannot answer "is this already here?".
inline MarketCatalog parseMarket(int status, std::string_view body,
                                 const std::vector<Plugin> &installed) {
    MarketCatalog out;
    if (status != 200) {
        return out;
    }
    const Json root = Json::parse(body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return out;
    }
    const auto entries = root.find("entries");
    if (entries == root.end() || !entries->is_array()) {
        return out;
    }
    out.unavailable = detail::flag(root, "offline", false);
    for (const auto &entry : *entries) {
        if (!entry.is_object()) {
            continue;
        }
        MarketEntry item;
        item.id = detail::text(entry, "id");
        item.name = detail::text(entry, "name");
        item.kind = detail::text(entry, "kind");
        item.version = detail::text(entry, "version");
        item.source = detail::text(entry, "source");
        item.url = detail::text(entry, "url");
        item.official = detail::flag(entry, "official", false);
        if (const auto summary = entry.find("summary");
            summary != entry.end() && summary->is_object()) {
            // Kept as strings, not a Label: the Label's views must outlive the
            // parse, and a std::string member is the copy that survives the
            // move into the returned vector.
            item.summary_en = detail::text(*summary, "en");
            item.summary_zh = detail::text(*summary, "zh");
        }
        if (item.id.empty()) {
            continue;
        }
        item.installed = std::ranges::any_of(
            installed, [&item](const Plugin &plugin) { return plugin.id == item.id; });
        out.entries.push_back(std::move(item));
    }
    return out;
}

// The catalog's own copy, resolved at draw time so the Label points at strings
// the entry still owns. Falls back to the built-in description.
inline Label marketSummary(const MarketEntry &entry) {
    if (!entry.summary_en.empty() && !entry.summary_zh.empty()) {
        return {entry.summary_en.c_str(), entry.summary_zh.c_str()};
    }
    return marketDescription(entry.id);
}

inline std::string marketInstallRequest(std::string_view id) {
    return Json{{"id", id}}.dump();
}

inline std::string pluginRemoveRequest(std::string_view id) {
    return Json{{"id", id}}.dump();
}

// `POST /plugins/update` takes `{id}` and swaps the plugin's files for the
// catalog version, keeping its options, enabled flag and auto-update choice.
inline std::string pluginUpdateRequest(std::string_view id) {
    return Json{{"id", id}}.dump();
}

// `POST /plugins` also accepts `auto_update` (`""`, `"on"` or `"off"`), which
// the gateway stores in the plugin's `.gale-meta.json`.
inline std::string pluginAutoUpdateRequest(std::string_view id, std::string_view mode) {
    return Json{{"id", id}, {"auto_update", mode}}.dump();
}

// `POST /plugins/check-updates` takes `{apply_auto}` and answers
// `{checked, updated, errors, plugins}`.
inline std::string pluginCheckUpdatesRequest(bool apply_auto) {
    return Json{{"apply_auto", apply_auto}}.dump();
}

// `POST /plugins` takes `{id, enabled}` and answers with the whole plugin list.
// Options are deliberately not sent: this window does not edit them, and a body
// that carries a stale `options` object would overwrite what the web console
// wrote.
inline std::string pluginToggleRequest(std::string_view id, bool enabled) {
    return Json{{"id", id}, {"enabled", enabled}}.dump();
}

// `POST /plugins/action` runs one named hook on one plugin. The action is a
// closed set the plugin itself declares, so the console offers the list rather
// than a free-form box.
inline std::string pluginActionRequest(std::string_view id, std::string_view action) {
    return Json{{"id", id}, {"action", action}}.dump();
}

// `POST /plugins/action` answers `{values:{key: number|bool}}`. Only the fields
// the action declared under `results` are drawn: a plugin can return anything,
// and showing an undeclared key would put a token on screen.
inline std::vector<Metric> parsePluginActionReply(int status, std::string_view body,
                                                  const PluginAction &action,
                                                  std::string &error) {
    error.clear();
    std::vector<Metric> out;
    if (status != 200) {
        // Not `formatSaveReply`: that helper lives below with the config
        // writer, and an action failure is a message rather than a save report.
        const Json failure = Json::parse(body, nullptr, false);
        error = !failure.is_discarded() && failure.is_object() && failure.contains("error") &&
                        failure["error"].is_string()
                    ? std::format("HTTP {} · {}", status,
                                  failure["error"].get<std::string>())
                    : std::format("HTTP {}", status);
        return out;
    }
    const Json root = Json::parse(body, nullptr, false);
    const auto values = root.is_object() ? root.find("values") : root.end();
    if (values == root.end() || !values->is_object()) {
        error = tr({"Invalid plugin action response", "无效的插件动作响应"});
        return out;
    }
    for (const auto &field : action.results) {
        const auto value = values->find(field.value);
        if (value == values->end()) {
            continue;
        }
        std::string shown;
        if (value->is_boolean()) {
            shown = value->get<bool>() ? tr({"yes", "是"}) : tr({"no", "否"});
        } else if (value->is_number_integer()) {
            shown = std::to_string(value->get<long long>());
        } else if (value->is_number_float()) {
            shown = std::format("{:.4f}", value->get<double>());
        } else if (value->is_string()) {
            shown = value->get<std::string>();
        } else {
            continue;
        }
        out.push_back({field.label, std::move(shown)});
    }
    return out;
}

// ── model-map preview ───────────────────────────────────────────────────────

// A model-map plugin rewrites the model name a client asked for before the
// request goes upstream. The rules are a JSON object of either exact
// `"from": "to"` pairs or `/regex/flags` keys; `keep_upstream_name` is a
// setting, not a rule.
//
// This mirrors the marketplace plugin's own rules so the window can answer
// "what would this request become?" without executing plugin code. It stops
// after 16 hops, because two rules that point at each other would otherwise
// loop forever.
inline std::string previewMapping(std::string name, std::string_view options, std::string &error) {
    error.clear();
    const Json root = Json::parse(options, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        error = tr({"Options must be a JSON object", "选项必须是 JSON 对象"});
        return {};
    }
    const Json &rules =
        root.contains("mapping") && root["mapping"].is_object() ? root["mapping"] : root;
    std::vector<std::pair<std::string, std::string>> exact;
    std::vector<std::pair<std::regex, std::string>> patterns;
    for (auto it = rules.begin(); it != rules.end(); ++it) {
        if (it.key() == "keep_upstream_name" || !it->is_string()) {
            continue;
        }
        const std::string &key = it.key();
        const std::string &target = it->get_ref<const std::string &>();
        if (key.size() >= 3 && key.front() == '/') {
            const auto last = key.rfind('/');
            if (last != 0) {
                try {
                    patterns.emplace_back(
                        std::regex{key.substr(1, last - 1),
                                   key.find('i', last) != std::string::npos
                                       ? std::regex_constants::icase
                                       : std::regex_constants::ECMAScript},
                        target);
                } catch (const std::regex_error &) {
                    error = std::format("{} · {}", tr({"Bad pattern", "正则表达式有误"}), key);
                    return {};
                }
                continue;
            }
        }
        exact.emplace_back(key, target);
    }
    std::vector<std::string> seen{name};
    for (int hop = 0; hop < 16; ++hop) {
        std::string next;
        bool found = false;
        for (const auto &[from, to] : exact) {
            if (from == name) {
                next = to;
                found = true;
                break;
            }
        }
        if (!found) {
            for (const auto &[pattern, to] : patterns) {
                if (std::regex_search(name, pattern)) {
                    next = std::regex_replace(name, pattern, to);
                    found = true;
                    break;
                }
            }
        }
        if (!found || std::ranges::find(seen, next) != seen.end()) {
            break;
        }
        if (next.size() > 8192) {
            error = tr({"The result is too long", "结果过长"});
            return {};
        }
        name = std::move(next);
        seen.push_back(name);
    }
    return name;
}

inline std::string accountRequest(std::string action, std::string id, std::string model = {}) {
    Json body{{"action", action}, {"id", id}};
    if (action == "add_model" || action == "remove_model") body["model"] = model;
    return body.dump();
}

inline AccountUsage readAccountUsage(const Json &node) {
    return {detail::count(node, "requests"), detail::count(node, "successes"),
            detail::count(node, "failures"), detail::count(node, "aborted"),
            detail::count(node, "tokens_prompt"), detail::count(node, "tokens_completion"),
            detail::number(node, "latency_ms_total", 0), detail::number(node, "cost_usd", 0)};
}

inline bool readAccounts(Plugin &plugin, std::string_view body) {
    const auto root = Json::parse(body, nullptr, false);
    if (!root.is_object() || detail::text(root, "plugin") != plugin.id ||
        !root.contains("accounts") || !root["accounts"].is_array() ||
        !root.contains("total") || !root["total"].is_object()) return false;
    std::vector<PluginAccount> accounts;
    for (const auto &row : root["accounts"]) {
        if (!row.is_object() || detail::text(row, "id").empty()) return false;
        auto relay = detail::readProvider(row);
        relay.relay_login_status = detail::text(row, "login_status");
        std::vector<std::string> available;
        if (const auto it = row.find("available_models"); it != row.end() && it->is_array()) {
            for (const auto &model : *it)
                if (model.is_string()) available.push_back(model.get<std::string>());
        }
        accounts.push_back({std::move(relay), readAccountUsage(detail::child(row, "usage")), std::move(available)});
    }
    plugin.accounts = std::move(accounts);
    plugin.total = readAccountUsage(root["total"]);
    return true;
}

// ── plugins: install from disk, npm or GitHub ──────────────────────────────────────

// `POST /plugins/install` takes `{id?, folder?, files:[{path, source}]}`. The
// window reads the directory itself and sends its text files; there is no
// server-side path access, so a remote console cannot make the gateway read a
// file it was not given.
inline std::string pluginInstallRequest(std::string_view id, std::string_view folder,
                                        const std::vector<std::pair<std::string, std::string>> &files) {
    Json body = Json::object();
    if (!id.empty()) {
        body["id"] = id;
    }
    if (!folder.empty()) {
        body["folder"] = folder;
    }
    Json entries = Json::array();
    for (const auto &[path, source] : files) {
        entries.push_back(Json{{"path", path}, {"source", source}});
    }
    body["files"] = std::move(entries);
    return body.dump();
}

// Options are edited as one JSON object per plugin. A malformed object is
// refused here rather than by the server, so the text stays in the field.
inline std::string pluginOptionsRequest(std::string_view id, std::string_view json,
                                        std::string &error) {
    error.clear();
    const Json parsed = Json::parse(json, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        error = tr({"Options must be a JSON object", "选项必须是 JSON 对象"});
        return {};
    }
    return Json{{"id", id}, {"options", parsed}}.dump();
}

// A `string-map` value is edited as `key=value` lines and a `string-list` as one
// value per line, because that is all a text area can carry. A line without `=`
// in a map keeps its text as the key with an empty value rather than being
// dropped, so a typo stays visible in the field.
inline Json pluginFieldValue(const PluginField &field, std::string_view text) {
    if (field.kind == "boolean") {
        return text == "true";
    }
    if (field.kind == "number") {
        double parsed = 0.0;
        const auto [end, failure] =
            std::from_chars(text.data(), text.data() + text.size(), parsed);
        // A non-numeric entry stays a string here and is refused by
        // `validatePluginOptions`, so the operator sees the value they typed.
        return failure == std::errc{} && end == text.data() + text.size()
                   ? Json{parsed}
                   : Json{std::string{text}};
    }
    if (field.kind == "string-map") {
        Json out = Json::object();
        for (const auto &line : detail::lines(text)) {
            const auto equals = line.find('=');
            if (equals == std::string::npos) {
                out[line] = std::string{};
                continue;
            }
            out[detail::trim(std::string_view{line}.substr(0, equals))] =
                detail::trim(std::string_view{line}.substr(equals + 1));
        }
        return out;
    }
    if (field.kind == "string-list") {
        Json out = Json::array();
        for (const auto &line : detail::lines(text)) {
            out.push_back(line);
        }
        return out;
    }
    return std::string{text};
}

// A flat model-map options object is what the plugin stores until somebody
// edits it with a structured form. Normalising it keeps one rule shape for the
// form and the preview without rewriting the gateway's own options.
inline std::string normalizeModelMapOptions(std::string_view options) {
    const Json root = Json::parse(options, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return "{}";
    }
    if (root.contains("mapping") && root["mapping"].is_object()) {
        return root.dump(2);
    }
    Json mapping = Json::object();
    Json out = Json::object();
    for (auto it = root.begin(); it != root.end(); ++it) {
        if (it.value().is_string()) {
            mapping[it.key()] = it.value();
        } else {
            out[it.key()] = it.value();
        }
    }
    out["mapping"] = std::move(mapping);
    return out.dump(2);
}

// The plain-text values a declared form starts from. Maps are `key=value`
// lines, lists one value per line, and model-map's flat rules are shown as a
// nested `mapping` so the same form edits both shapes.
inline std::vector<std::string> pluginFormValues(const std::vector<PluginField> &fields,
                                                 std::string_view options) {
    const Json root = Json::parse(options, nullptr, false);
    std::vector<std::string> out;
    out.reserve(fields.size());
    for (const auto &field : fields) {
        std::string value;
        const auto it = root.is_object() ? root.find(field.key) : root.end();
        if (it != root.end()) {
            if (it->is_string()) value = it->get<std::string>();
            else if (it->is_boolean()) value = it->get<bool>() ? "true" : "false";
            else if (it->is_number()) value = it->dump();
            else value = it->dump(2);
        }
        if (field.kind == "string-map") {
            value.clear();
            const Json *source = it != root.end() && it->is_object() ? &*it : nullptr;
            if (source == nullptr && field.key == "mapping" && root.is_object()) {
                for (auto entry = root.begin(); entry != root.end(); ++entry) {
                    if (entry.key() == "keep_upstream_name" || !entry.value().is_string()) {
                        continue;
                    }
                    if (!value.empty()) value += "\n";
                    value += entry.key() + "=" + entry.value().get<std::string>();
                }
            } else if (source != nullptr) {
                for (auto entry = source->begin(); entry != source->end(); ++entry) {
                    if (!value.empty()) value += "\n";
                    value += entry.key() + "=" +
                             (entry.value().is_string() ? entry.value().get<std::string>()
                                                        : entry.value().dump());
                }
            }
        }
        if (field.kind == "string-list" && it != root.end() && it->is_array()) {
            value.clear();
            for (const auto &item : *it) {
                if (!value.empty()) value += "\n";
                value += item.is_string() ? item.get<std::string>() : item.dump();
            }
        }
        out.push_back(std::move(value));
    }
    return out;
}

struct PluginMapRowData {
    std::string id;
    std::pair<std::string, std::string> fields;

    bool operator==(const PluginMapRowData &) const = default;
};

inline std::vector<PluginMapRowData> pluginMapRows(std::string_view text) {
    std::vector<PluginMapRowData> rows;
    for (const std::string &line : detail::lines(text)) {
        const auto equals = line.find('=');
        if (equals == std::string::npos) {
            rows.push_back({detail::nextRowId(), {line, std::string{}}});
        } else {
            rows.push_back({detail::nextRowId(),
                            {detail::trim(std::string_view{line}.substr(0, equals)),
                             detail::trim(std::string_view{line}.substr(equals + 1))}});
        }
    }
    return rows;
}

inline std::string joinPluginMapRows(const std::vector<PluginMapRowData> &rows) {
    std::string out;
    for (const auto &row : rows) {
        if (!out.empty()) out += "\n";
        out += row.fields.first + "=" + row.fields.second;
    }
    return out;
}

// The options object a form submits: every declared field from its form value,
// then every key the form does not declare carried over from `previous`. Without
// the carry-over, opening a plugin's form and saving would erase the settings the
// plugin wrote itself.
inline std::string buildPluginOptionsFromForm(const std::vector<PluginField> &fields,
                                              const Json &previous) {
    Json out = previous.is_object() ? previous : Json::object();
    for (const auto &field : fields) {
        if (field.key.empty()) {
            continue;
        }
        out[field.key] = pluginFieldValue(field, field.value);
    }
    return out.dump(2);
}

// Pretty-prints the options a form produced, refusing a `number` field whose text
// was not a number. The gateway would accept the string and then behave
// unpredictably, so the field is named here instead.
inline std::string validatePluginOptions(const std::vector<PluginField> &fields,
                                        const Json &options, std::string &error) {
    error.clear();
    if (!options.is_object()) {
        error = tr({"Options must be a JSON object", "选项必须是 JSON 对象"});
        return {};
    }
    for (const auto &field : fields) {
        if (field.kind != "number") {
            continue;
        }
        const auto it = options.find(field.key);
        if (it == options.end() || !it->is_string()) {
            continue;
        }
        error = std::format("{} · {}", tr({"Not a number", "不是数字"}),
                            field.label.empty() ? field.key : field.label);
        return {};
    }
    return options.dump(2);
}

inline std::string pluginLoginProvider(const Plugin &plugin) {
    if (!plugin.login_provider.empty()) {
        return plugin.login_provider;
    }
    // Older gateways do not report login_provider. Keep their conventions:
    // Codex used the short alias, while other plugins took their own id.
    return plugin.login == "codex" ? "codex" : plugin.id;
}

inline std::string loginStartRequest(std::string_view provider, std::string_view account = {}) {
    Json body{{"provider", provider}};
    // A relay id signs in for that one relay, so one plugin can hold a token
    // per account. An empty account keeps the one-token-per-plugin shape.
    if (!account.empty()) body["account"] = account;
    return body.dump();
}

inline std::string loginCompleteRequest(std::string_view id, std::string_view callback) {
    return Json{{"id", id}, {"callback", callback}}.dump();
}

inline std::string loginCancelRequest(std::string_view id) {
    return Json{{"id", id}}.dump();
}

struct LoginReply {
    bool poll = false;
    std::string id;
    std::string url;
    std::string status;
    std::string error;
};

inline LoginReply parseLoginReply(int status, std::string_view body) {
    LoginReply reply;
    const Json root = Json::parse(body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        reply.error = std::format("HTTP {}", status);
        return reply;
    }
    reply.poll = detail::text(root, "mode") == "poll";
    reply.id = detail::text(root, "id");
    reply.url = detail::text(root, "url");
    reply.status = detail::text(root, "status");
    if (status != 200) {
        reply.error = detail::text(root, "message");
        if (reply.error.empty() && root.contains("error") && root["error"].is_object()) {
            reply.error = detail::text(root["error"], "message");
        }
        if (reply.error.empty()) {
            reply.error = std::format("HTTP {}", status);
        }
    }
    return reply;
}


} // namespace lrdesktop
