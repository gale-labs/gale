#pragma once

#ifndef GALE_DESKTOP_MODULE_BUILD
#include "logic_base.hpp"

#include <random>
#endif

#ifndef LRDESKTOP_EXPORT
#define LRDESKTOP_EXPORT
#endif

LRDESKTOP_EXPORT namespace lrdesktop {


namespace detail {

// The server settings the window can edit, in the order they are drawn. The
// list is fixed rather than derived from the document: a config written by an
// older version has fewer fields, and a field this build does not know how to
// render must not appear as an empty row that a save would then blank.
inline std::vector<Setting> readSettings(const Json &server) {
    std::vector<Setting> out;
    const auto add = [&out, &server](std::string_view key, Label label, Label group,
                                     std::string_view kind, int minimum, int maximum,
                                     std::vector<std::string> choices = {}, Label hint = {}) {
        const auto it = server.find(std::string{key});
        if (it == server.end()) {
            return;
        }
        Setting setting;
        setting.key = std::string{key};
        setting.label = tr(label);
        setting.group = tr(group);
        setting.kind = std::string{kind};
        setting.minimum = minimum;
        setting.maximum = maximum;
        setting.choices = std::move(choices);
        setting.hint = hint.en == nullptr ? std::string{} : tr(hint);
        if (it->is_boolean()) {
            setting.value = it->get<bool>() ? "true" : "false";
        } else if (it->is_number()) {
            setting.value = it->dump();
        } else if (it->is_string()) {
            setting.value = it->get<std::string>();
        }
        out.push_back(std::move(setting));
    };

    const Label connection{"Connection", "连接"};
    const Label routing{"Routing", "路由"};
    const Label cache{"Response cache", "响应缓存"};
    const Label telemetry{"Logs and telemetry", "日志与遥测"};
    const Label updates{"Updates", "软件更新"};

    add("host", {"Listen host", "监听地址"}, connection, "text", 0, 0, {}, {});
    add("port", {"Port", "端口"}, connection, "number", 0, 65535,
        {}, {"Restart required", "需要重启生效"});
    add("tls_cert_file", {"TLS certificate", "TLS 证书"}, connection, "text", 0, 0, {},
        {"PEM chain; set together with the key", "PEM 证书链，须与私钥成对设置"});
    add("tls_key_file", {"TLS private key", "TLS 私钥"}, connection, "text", 0, 0, {}, {});
    add("reload_on_change", {"Reload on config change", "配置变更即重载"}, connection, "switch",
        0, 0);

    add("routing_policy", {"Routing policy", "路由策略"}, routing, "choice", 0, 0,
        {"priority", "fastest", "cheapest", "round_robin"}, {});
    add("max_attempts", {"Maximum attempts", "最大尝试次数"}, routing, "number", 0, 0);
    add("request_deadline_sec", {"Request deadline (s)", "请求截止时间（秒）"}, routing, "number",
        0, 0, {}, {"0 disables the deadline", "0 表示不设截止时间"});
    add("session_affinity_sec", {"Session affinity (s)", "会话保持（秒）"}, routing, "number", 0,
        0);
    add("pass_through_unknown", {"Pass through unknown fields", "透传未知字段"}, routing, "switch",
        0, 0);
    add("circuit_failure_threshold", {"Circuit failure threshold", "熔断失败阈值"}, routing,
        "number", 0, 0);
    add("circuit_cooldown_sec", {"Circuit cooldown (s)", "熔断冷却（秒）"}, routing, "number", 1,
        0);
    add("skip_open_circuits", {"Skip open circuits", "跳过已熔断的中转站"}, routing, "switch", 0,
        0);

    add("response_cache_ttl_sec", {"Cache TTL (s)", "缓存有效期（秒）"}, cache, "number", 0, 0, {},
        {"0 turns the cache off", "0 表示关闭缓存"});
    add("response_cache_max_entries", {"Cache entries", "缓存条目上限"}, cache, "number", 1, 0);

    add("log_capacity", {"Log capacity", "日志容量"}, telemetry, "number", 16, 0);
    add("log_body_limit", {"Body limit (bytes)", "报文体上限（字节）"}, telemetry, "number", 0, 0);
    add("log_bodies", {"Store request bodies", "记录请求体"}, telemetry, "switch", 0, 0, {},
        {"Prompt text is written to the log file", "提示词会写入日志文件"});
    add("persist_telemetry", {"Persist telemetry", "持久化遥测"}, telemetry, "switch", 0, 0);
    add("traffic_bucket_sec", {"Traffic bucket (s)", "流量分桶（秒）"}, telemetry, "number", 60,
        86400);
    add("traffic_bucket_count", {"Traffic buckets", "流量桶数量"}, telemetry, "number", 2, 10000);
    add("otlp_endpoint", {"OTLP endpoint", "OTLP 端点"}, telemetry, "text", 0, 0, {},
        {"Empty disables export", "留空表示不导出"});
    add("check_updates", {"Check for updates at startup", "启动时自动检查更新"}, updates, "switch",
        0, 0, {},
        {"Silently checks GitHub Releases once on launch", "启动时在后台静默检查一次 GitHub Releases 新版本"});
    add("china_mirror", {"China mirror", "国内镜像"}, updates, "switch", 0, 0, {},
        {"Prefer byte-identical jsDelivr mirrors for plugins and channel picks",
         "优先使用逐字节一致的 jsDelivr 国内镜像拉取插件与更新通道清单"});
    add("update_channel", {"Update channel", "更新通道"}, updates, "choice", 0, 0,
        {"every", "stable", "daily"},
        {"every = every release; stable / daily follow the repository channels branch",
         "every 跟随每次发布；stable / daily 跟随仓库 channels 分支"});
    add("update_source", {"Update source", "更新源"}, updates, "choice", 0, 0,
        {"auto", "github"},
        {"auto tries China mirror fallback; github uses GitHub endpoints only",
         "auto 允许国内镜像回退；github 仅使用 GitHub 端点"});
    add("update_mirror", {"Download mirror prefix", "下载镜像前缀"}, updates, "text", 0, 0, {},
        {"Optional prefix before GitHub URLs (e.g. https://gh-proxy.com/); SHA-256 & signature are still verified",
         "可选的 GitHub 下载代理前缀（如 https://gh-proxy.com/），下载后仍严格验签与校验 SHA-256"});
    return out;
}

// `server.api_key` is drawn as a write-only field: the gateway never sends the
// stored value, so the row is always empty and an empty submit keeps whatever
// the file already holds. `api_key_clear` is only sent when the user asks for
// the key to be removed.
inline Setting readAdminKey(const Json &server) {
    Setting setting;
    setting.key = "api_key";
    setting.label = tr({"Administrator key", "管理员密钥"});
    setting.group = tr({"Connection", "连接"});
    setting.kind = "secret";
    setting.value = std::string{};
    setting.hint = tr({"Leave empty to keep the stored key", "留空则保留已保存的密钥"});
    const auto it = server.find("api_key");
    if (it != server.end() && it->is_string() && !it->get<std::string>().empty()) {
        // A `${VAR}` reference is shown as-is: it names a variable, not a key,
        // and hiding it would make the field look unset when it is not.
        setting.value = it->get<std::string>();
        setting.kind = "text";
    }
    return setting;
}

} // namespace detail

// ── settings ────────────────────────────────────────────────────────────────

// Writes one server setting into the redacted document. Numbers stay numbers
// and switches stay booleans because the server rejects a config whose types
// moved; a field the window does not know is left untouched.
inline std::string setSetting(std::string_view json, std::string_view key, std::string_view value,
                              std::string &error) {
    error.clear();
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        error = tr({"Not a config document", "不是配置文档"});
        return std::string{json};
    }
    Json out = root;
    Json &target = out.contains("config") && out["config"].is_object() ? out["config"] : out;
    auto server = target.find("server");
    if (server == target.end() || !server->is_object()) {
        error = tr({"No server section", "没有 server 配置"});
        return std::string{json};
    }
    Json &field = (*server)[std::string{key}];
    const bool numeric = field.is_number() || key == "port" || key == "max_attempts" ||
                         key == "request_deadline_sec" || key == "session_affinity_sec" ||
                         key == "circuit_failure_threshold" || key == "circuit_cooldown_sec" ||
                         key == "log_capacity" || key == "log_body_limit" ||
                         key == "traffic_bucket_sec" || key == "traffic_bucket_count" ||
                         key == "response_cache_ttl_sec" ||
                         key == "response_cache_max_entries" ||
                         key == "compact_after_turns" || key == "compaction_keep_recent" ||
                         key == "compaction_timeout_sec";
    if (numeric) {
        int parsed = 0;
        const auto [end, failure] =
            std::from_chars(value.data(), value.data() + value.size(), parsed);
        if (failure != std::errc{} || end != value.data() + value.size()) {
            error = std::format("{} · {}", tr({"Not a number", "不是数字"}), key);
            return std::string{json};
        }
        field = parsed;
        return out.dump(2);
    }
    if (field.is_boolean() || key == "reload_on_change" || key == "pass_through_unknown" ||
        key == "skip_open_circuits" || key == "log_bodies" || key == "persist_telemetry" ||
        key == "check_updates" || key == "china_mirror" || key == "api_key_clear") {
        field = value == "true";
        return out.dump(2);
    }
    // The administrator key is write-only. An empty value keeps the stored one;
    // only an explicit request sends `api_key_clear`.
    field = std::string{value};
    return out.dump(2);
}

inline SettingsSection settingsSectionOfKey(std::string_view key) {
    if (key == "api_key" || key == "api_key_clear" || key == "host" || key == "port" ||
        key == "tls_cert_file" || key == "tls_key_file" || key == "reload_on_change") {
        return SettingsSection::Connection;
    }
    if (key == "routing_policy" || key == "max_attempts" || key == "request_deadline_sec" ||
        key == "session_affinity_sec" || key == "pass_through_unknown" ||
        key == "circuit_failure_threshold" || key == "circuit_cooldown_sec" ||
        key == "skip_open_circuits") {
        return SettingsSection::Routing;
    }
    if (key == "response_cache_ttl_sec" || key == "response_cache_max_entries") {
        return SettingsSection::Cache;
    }
    if (key == "log_capacity" || key == "log_bodies" || key == "log_body_limit" ||
        key == "persist_telemetry" || key == "traffic_bucket_sec" ||
        key == "traffic_bucket_count" || key == "otlp_endpoint") {
        return SettingsSection::Telemetry;
    }
    if (key == "check_updates" || key == "china_mirror" || key == "update_channel" ||
        key == "update_source" || key == "update_mirror") {
        return SettingsSection::Updates;
    }
    return SettingsSection::Configuration;
}

inline Label settingsSectionLabel(SettingsSection section) {
    switch (section) {
        case SettingsSection::Connection:
            return {"Connection & Access", "连接与访问"};
        case SettingsSection::Routing:
            return {"Routing & Resilience", "路由与容错"};
        case SettingsSection::Cache:
            return {"Response Cache", "响应缓存"};
        case SettingsSection::Telemetry:
            return {"Logs & Telemetry", "日志与遥测"};
        case SettingsSection::Updates:
            return {"Updates", "软件更新"};
        case SettingsSection::Configuration:
        default:
            return {"Configuration File", "配置文件"};
    }
}

// The validation banner is a jump list: a path naming `server.port` opens the
// Connection section, while a problem under `providers` opens the JSON file.
inline SettingsSection settingsSectionForIssue(std::string_view path) {
    if (path.starts_with("providers") || path.starts_with("routes") ||
        path.starts_with("plugin")) {
        return SettingsSection::Configuration;
    }
    const std::size_t dot = path.find('.');
    if (dot == std::string_view::npos) {
        return SettingsSection::Configuration;
    }
    return settingsSectionOfKey(path.substr(dot + 1));
}

inline std::string generateAdminKey() {
    std::random_device device;
    std::mt19937_64 generator((std::uint64_t{device()} << 32) ^ device());
    std::uniform_int_distribution<int> digit(0, 9);
    std::string out{"lr_"};
    for (int i = 0; i < 32; ++i) {
        out.push_back(static_cast<char>('0' + digit(generator)));
    }
    return out;
}

// The key is cleared only on request, and the request is a separate flag rather
// than an empty string, because an empty string already means "keep it".
inline std::string clearAdminKey(std::string_view json, std::string &error) {    error.clear();
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        error = tr({"Not a config document", "不是配置文档"});
        return std::string{json};
    }
    Json out = root;
    Json &target = out.contains("config") && out["config"].is_object() ? out["config"] : out;
    auto server = target.find("server");
    if (server == target.end() || !server->is_object()) {
        error = tr({"No server section", "没有 server 配置"});
        return std::string{json};
    }
    (*server)["api_key"] = std::string{};
    (*server)["api_key_clear"] = true;
    return out.dump(2);
}

// A file import must never turn a parse failure into an empty configuration.
// Keep credentials verbatim; only the gateway may validate and persist them.
inline std::string configImport(std::string_view text, std::string &error) {
    error.clear();
    const Json root = Json::parse(text, nullptr, false);
    if (!root.is_object()) {
        error = tr({"Configuration must be a JSON object", "配置必须是 JSON 对象"});
        return {};
    }
    const auto nested = root.find("config");
    const Json &doc = nested == root.end() ? root : *nested;
    if (!doc.is_object() || !doc.contains("server") || !doc["server"].is_object() ||
        !doc.contains("providers") || !doc["providers"].is_array() ||
        !doc.contains("routes") || !doc["routes"].is_array()) {
        error = tr({"Configuration needs server, providers and routes",
                    "配置需要 server 对象、providers 数组和 routes 数组"});
        return {};
    }
    return doc.dump(2);
}

// ── cache: clear ────────────────────────────────────────────────────────────

struct CacheReply {
    bool ok = false;
    std::uint64_t cleared = 0;
    std::string error;
};

inline CacheReply parseCacheReply(int status, std::string_view body) {
    CacheReply out;
    const Json root = Json::parse(body, nullptr, false);
    if (status != 200 || root.is_discarded() || !root.is_object()) {
        out.error = std::format("HTTP {}", status);
        return out;
    }
    out.ok = detail::flag(root, "ok", false);
    out.cleared = detail::count(root, "cleared");
    if (!out.ok) {
        out.error = tr({"The gateway refused", "网关拒绝了"});
    }
    return out;
}


} // namespace lrdesktop
