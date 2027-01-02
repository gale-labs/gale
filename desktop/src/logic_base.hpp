// The native console's request/response logic: no sockets, no widgets.
//
// Everything here is a function of (status, body), so it is exercised by
// `tests/test_console.cpp` on a machine with no display and no gateway. The
// transport and the view live in `app.cpp`; keeping them apart is what makes
// the rules below testable at all, and the rules are the part that can silently
// corrupt a config file.
//
// Header-only on purpose: mcpp builds one binary per `tests/*.cpp`, and a test
// that includes this file needs no link step against the application target.
#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lrdesktop {

using Json = nlohmann::json;

// ── copy ────────────────────────────────────────────────────────────────────

struct Label {
    const char *en;
    const char *zh;
};

inline constexpr std::array pages{
    Label{"Overview", "概览"}, Label{"Providers", "中转站"}, Label{"Routes", "路由"},
    Label{"Logs", "日志"},     Label{"Plugins", "插件"},     Label{"Settings", "设置"}};

// Resolved from the environment at startup, then owned by the window so the
// sidebar can switch language without a restart.
inline bool chinese() {
    for (const char *var : {"GALE_LANG", "LC_ALL", "LC_MESSAGES", "LANG"}) {
        const char *value = std::getenv(var);
        if (value != nullptr && *value != '\0' && std::string_view{value} != "auto") {
            return std::string_view{value}.starts_with("zh");
        }
    }
    return false;
}

// The language is a parameter so a test can read both columns from one process.
inline const char *tr(Label label, bool use_chinese) {
    return use_chinese ? label.zh : label.en;
}

// The window's current language. A reference rather than a value so the toggle
// writes it in place; the UI reads it through the same `tr()` every call site
// already uses.
inline bool &languageFlag() {
    static bool zh = chinese();
    return zh;
}

inline void setLanguage(bool use_chinese) {
    languageFlag() = use_chinese;
}

inline const char *tr(Label label) {
    return tr(label, languageFlag());
}

// Every URL the window builds goes through here, so a kernel-assigned port is
// used by construction rather than remembered at each call site.
inline std::string routePreviewPath(std::string_view model) {
    constexpr std::string_view hex = "0123456789ABCDEF";
    std::string path = "/explain?model=";
    for (unsigned char byte : model) {
        if ((byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') ||
            (byte >= '0' && byte <= '9') || byte == '-' || byte == '_' || byte == '.' || byte == '~') {
            path += static_cast<char>(byte);
        } else {
            path += '%';
            path += hex[byte >> 4];
            path += hex[byte & 15];
        }
    }
    return path;
}

inline std::string consoleUrl(bool https, int port, std::string_view path = {}) {
    return std::format("{}://127.0.0.1:{}{}", https ? "https" : "http", port, path);
}

// ── page state ──────────────────────────────────────────────────────────────

struct Metric {
    std::string label;
    std::string value;
};

// One interval of the recorded traffic history. `bucket_sec` travels with the
// bucket rather than being assumed: `server.traffic_bucket_sec` can change
// between runs, and a reader that hard-coded an hour would mislabel a restored
// history recorded at minute resolution.
struct TrafficBucket {
    double hour_unix = 0.0;
    int bucket_sec = 3600;
    std::uint64_t requests = 0;
    std::uint64_t successes = 0;
    std::uint64_t failures = 0;
    std::uint64_t bytes_out = 0;
    double cost_usd = 0.0;
};

// One row of the per-model usage table.
struct ModelStat {
    std::string model;
    std::uint64_t requests = 0;
    std::uint64_t successes = 0;
    std::uint64_t failures = 0;
    std::uint64_t tokens_prompt = 0;
    std::uint64_t tokens_completion = 0;
    double cost_usd = 0.0;
    double latency_ms_avg = 0.0;
    double last_used_unix = 0.0;
};

// One relay's breaker state, as `GET /status` reports it under `health`.
struct RelayHealth {
    std::string provider;
    std::string state = "unknown"; // healthy | degraded | open | unknown
    int consecutive_failures = 0;
    std::uint64_t total_failures = 0;
    std::string last_error;
    double cooldown_remaining = 0.0;
};

// One relay's counters, as `GET /status` reports it under `providers`.
struct RelayStat {
    std::string provider;
    std::uint64_t requests = 0;
    std::uint64_t successes = 0;
    std::uint64_t failures = 0;
    std::uint64_t aborted = 0;
    std::uint64_t retries_in = 0;
    std::uint64_t bytes_out = 0;
    std::uint64_t bytes_in = 0;
    std::uint64_t tokens_prompt = 0;
    std::uint64_t tokens_completion = 0;
    double latency_ms_avg = 0.0;
    double latency_ms_p95 = 0.0;
    double cost_usd = 0.0;
};

// One row of the `/v1/models` answer. `targets` is the chain the gateway would
// walk for that name, already formatted by the server, so the panel does not
// have to re-derive it from the config document.
struct AvailableModel {
    std::string id;
    std::vector<std::string> targets;
    bool enabled = true;
    std::string policy;
};

// Everything the overview draws. Kept as one struct rather than folded into
// `metrics`: the panels below the tiles need typed rows, and a flat list of
// formatted strings would make a chart or a table impossible to render.
struct Overview {
    std::string version;
    bool running = false;
    double uptime_sec = 0.0;
    std::uint64_t total_requests = 0;
    std::uint64_t total_success = 0;
    std::uint64_t total_failure = 0;
    std::uint64_t active_requests = 0;
    std::uint64_t bytes_out = 0;
    std::uint64_t tokens_prompt = 0;
    std::uint64_t tokens_completion = 0;
    double latency_ms_avg = 0.0;
    double cost_usd = 0.0;
    int breakers_open = 0;
    int traffic_bucket_sec = 3600;
    bool cache_enabled = false;
    std::uint64_t cache_hits = 0;
    std::uint64_t cache_misses = 0;
    std::uint64_t cache_entries = 0;
    // What `/v1/models` advertises. `/status` does not send it, so it is empty
    // unless the caller merged that second answer in.
    std::vector<std::string> available_models;
    std::vector<AvailableModel> models_available;
    bool models_unavailable = false;
    std::vector<TrafficBucket> hourly;
    std::vector<ModelStat> models;
    std::vector<RelayStat> relays;
    std::vector<RelayHealth> health;
};

struct Header {
    std::string name;
    std::string value;
};

// One per-model price override. A relay with a single price leaves the list
// empty and uses `price_in` / `price_out`.
struct ModelPrice {
    std::string model;
    double price_in = 0.0;
    double price_out = 0.0;
};

// One relay, as the window shows and edits it. Only the fields the editor can
// write are carried: `model_prices` and the cloud-credential pair stay in the
// document untouched, which is what keeps a save from erasing them.
struct Provider {
    std::string id;
    std::string name;
    std::string base_url;
    // "literal" or "env": the server never sends the secret itself. An empty
    // string means the provider stores no key at all.
    std::string api_key_source;
    std::string relay_login_status;
    bool managed_login = false;
    std::vector<std::string> models;
    int priority = 100;
    int weight = 1;
    bool enabled = false;
    std::string protocol = "openai";
    std::string chat_path;
    std::string api_version;
    std::string region;
    std::string project;
    std::string credentials_file;
    std::string note;
    std::vector<std::string> groups;
    std::vector<Header> headers;
    int timeout_sec = 120;
    int connect_timeout_sec = 15;
    int max_concurrent = 0;
    int requests_per_minute = 0;
    double price_in = 0.0;
    double price_out = 0.0;
    bool supports_stream = true;
    std::string embeddings_path;
    // `openai_responses` relays can be asked to drop the encrypted reasoning
    // state before the answer is returned.
    bool strip_responses_state = false;
    // Where each withheld secret came from: "env" is still a reference the
    // server resolves, "literal" means it was blanked and is stored in the file.
    std::string aws_access_key_source;
    std::string aws_secret_key_source;
    std::string aws_session_token_source;
    // The gateway sends a per-header map here; this scalar is filled only when a
    // document carries a scalar, and stays empty for the map.
    std::string headers_source;
    std::vector<ModelPrice> model_prices;
};

// A target is exactly one of: a relay (`provider`), a relay group (`group`), or
// another route (`route`). `policy` overrides the scheduling for this hop.
inline Label relayLoginLabel(std::string_view status) {
    if (status == "connected") return {"Signed in", "已登录"};
    if (status == "pending") return {"Waiting for sign-in", "等待登录"};
    if (status == "refresh_due") return {"Login needs refresh", "登录待刷新"};
    if (status == "reauthorize") return {"Sign in again", "需要重新登录"};
    if (status == "busy") return {"Checking login status", "正在检查登录状态"};
    if (status == "invalid_config") return {"Check relay settings", "请检查中转站配置"};
    return {"Not signed in", "未登录"};
}

struct RouteTarget {
    std::string provider;
    std::string model;
    std::string group;
    std::string route;
    std::string policy;
};

struct Route {
    std::string model;
    std::string policy;
    std::vector<RouteTarget> targets;
    bool enabled = false;
    // Parsed only, so a save round-trips it: the editor has no field for it.
    std::string note;
};

struct LogLine {
    std::string time;
    std::string kind;
    std::string model;
    std::string provider;
    std::string status;
    std::string level;
    // The fields a filter reads. They are carried rather than parsed on demand
    // because filtering runs on every keystroke and re-parsing 80 entries each
    // time would make the field feel slow.
    std::string message;
    std::string request_id;
    std::string path;
    std::string upstream_model;
    std::string cache_status;
    bool compacted = false;
    bool failover = false;
    double latency_ms = 0.0;
    std::uint64_t prompt_tokens = 0;
    std::uint64_t completion_tokens = 0;
    double cost_usd = 0.0;
    // The ring's own ordering, and what the incremental fetch pages by.
    std::uint64_t seq = 0;
    std::string ingress_protocol;
    std::string upstream_protocol;
    std::string client_ip;
    std::string user_agent;
    bool stream = false;
    // `bytes_in` is what was sent upstream, `bytes_out` the response size.
    std::uint64_t bytes_in = 0;
    std::uint64_t bytes_out = 0;
    int attempt = 0;
    int attempts_total = 0;
    // Where the latency went: queueing, first byte, then the stream.
    double wait_ms = 0.0;
    double ttfb_ms = 0.0;
    double stream_ms = 0.0;
    std::string error;
    std::string request_body;
    std::string response_body;
    std::string datetime;
};

// One button a plugin declares under `ui.actions`. `key` is what
// `POST /plugins/action` takes; the labels are the plugin's own copy, so they
// are resolved here rather than looked up in this window's dictionary.
struct PluginAction {
    std::string key;
    std::string label;
    std::string method = "GET";
    // The values the action reports, in the order the plugin lists them. Only
    // the ones the reply actually carries are shown.
    std::vector<Metric> results;
};

// One slot a plugin fills (`ui.panels`). The window draws a row on the page
// named by `slot`, and opening it shows that plugin's own controls: the same
// dialog the plugins page opens, so a panel is a shortcut, not a second UI.
struct PluginPanel {
    std::string id;
    std::string slot;
    std::string title;
};

// A plugin that declared `ui.page`: it gets a destination of its own in the
// sidebar. Managed pages also own the sign-in controls for their relays.
struct PluginPage {
    std::string id;
    std::string title;
    bool management = false;
    bool operator==(const PluginPage &) const = default;
};

// A relay a plugin can create. The gateway projects these from the plugin
// manifest and refuses any field outside `id`/`name`/`base_url`/`models`/
// `supports_stream`, so a preset can never smuggle credentials or headers in.
struct ProviderPreset {
    std::string key;
    std::string id;
    std::string name;
    std::string base_url;
    std::string protocol;
    std::vector<std::string> models;
    bool supports_stream = false;
};

// One control a plugin declares under `ui.fields`. `kind` is one of
// `boolean`, `text`, `number`, `string-map` or `string-list`, and decides which
// control the options dialog draws.
struct PluginField {
    std::string key;
    std::string kind;
    std::string label;
    std::string hint;
    std::string value;
};

struct LoginEndpoint {
    std::string name;
    std::string url;
};

struct AccountUsage {
    std::uint64_t requests{}, successes{}, failures{}, aborted{}, prompt{}, completion{};
    double elapsed{}, cost{};
};

struct PluginAccount {
    Provider relay;
    AccountUsage usage;
    std::vector<std::string> available;
};

struct Plugin {
    std::string id;
    std::string login_status;
    std::string login; // "codex" | "oauth2_pkce" | ""
    // Provider name the gateway expects on `/plugins/login/start`. Empty on
    // older gateways, where `pluginLoginProvider()` keeps the legacy fallback.
    std::string login_provider;
    std::string error;
    bool enabled = false;
    // The gateway refuses to disable a plugin a relay still uses; saying so up
    // front is better than a 409 after the click.
    int failures = 0;
    std::uint64_t calls = 0;
    double avg_ms = 0.0;
    double max_ms = 0.0;
    std::string last_error;
    std::vector<std::string> hooks;
    // `ui.title`, localized. Empty when the plugin declares no UI.
    std::string title;
    // `ui.page`: the plugin has a page of its own rather than only panels.
    bool page = false;
    bool management = false;
    std::vector<PluginAccount> accounts;
    AccountUsage total;
    // `ui.actions`, already filtered to what the plugin declares. An action
    // that reaches the network is marked `POST`, and the window asks first.
    std::vector<PluginAction> actions;
    // The plugin's own settings object, pretty-printed. Edited as one JSON
    // document: the shape is the plugin's business, and a fixed form would have
    // to be rebuilt every time a plugin added a key.
    std::string options = "{}";
    // `ui.fields`, already localized. Empty means the plugin declares no form
    // and the dialog edits its options as JSON.
    std::vector<PluginField> fields;
    // The OAuth endpoints a login walks through, named by the plugin.
    std::vector<LoginEndpoint> login_endpoints;
    // Provenance from the marketplace's `.gale-meta.json`. A plugin
    // installed from disk has empty strings and `official == false`.
    std::string version;
    std::string source;
    std::string latest_version;
    bool official = false;
    // "" means "follow the default policy"; "on"/"off" are explicit choices.
    std::string auto_update;
    bool auto_update_effective = false;
    bool pinned = false;
    bool update_available = false;
};

// A server setting the window can edit. `kind` decides which control draws it:
// `number`, `text`, `switch` or `choice`. `key` is the JSON field name under
// `server`, which is also the PUT path, so no lookup table is needed elsewhere.
struct Setting {
    std::string key;
    std::string label;
    std::string group;
    std::string kind; // "number" | "text" | "switch" | "choice"
    std::string value; // always text; the control converts back
    int minimum = 0;
    int maximum = 0; // 0 means unbounded
    std::vector<std::string> choices;
    // Shown under the control. Empty for the obvious ones.
    std::string hint;
};

// One entry of GET /plugins/market. `source` is a git remote and `url` its
// page; both are shown because two catalogs can carry the same id.
struct MarketEntry {
    std::string id;
    std::string name;
    std::string kind;
    std::string version;
    std::string source;
    std::string url;
    // `summary` is the catalog's own bilingual copy; the window prefers it and
    // falls back to its built-in description.
    std::string summary_en;
    std::string summary_zh;
    bool official = false;
    bool installed = false;
};

struct MarketCatalog {
    std::vector<MarketEntry> entries;
    bool unavailable = true;
};

// One page's parsed state. `valid` is false when the body was not the shape the
// page expects: a wrong response is a different problem from an empty one, and
// the window says which rather than drawing a blank table.
// One entry of the gateway's `validation.issues`. `path` is a config path such
// as `providers[2].base_url`, which is what makes the message locatable.
struct ValidationIssue {
    std::string level; // "error" | "warning" | "info"
    std::string path;
    std::string message;
};

struct PageData {
    int status = 0;
    bool valid = false;
    std::string error;
    std::vector<Metric> metrics;
    // The typed view of `GET /status`. `metrics` above stays as the flat tile
    // list the older tests assert on; the panels read this one.
    Overview overview;
    std::vector<Provider> providers;
    std::vector<Route> routes;
    std::string routing_policy = "priority";
    std::vector<LogLine> logs;
    std::vector<Plugin> plugins;
    std::vector<Setting> settings;
    // `plugin_providers`: relays the installed plugins offer to create.
    std::vector<ProviderPreset> presets;
    // `plugin_panels`: the slots plugins want drawn on other pages.
    std::vector<PluginPanel> panels;
    // `plugin_pages`: plugins with a page of their own.
    std::vector<PluginPage> plugin_pages;
    std::string config_path;
    // The redacted document exactly as the gateway sent it. Every edit re-sends
    // this document, so a secret the server withheld stays withheld: an empty
    // `api_key` in a PUT means "keep the stored one", and only
    // `api_key_clear: true` empties it.
    std::string config_json;
    // `validation.issues`: what the gateway would refuse, shown before a save.
    std::vector<ValidationIssue> issues;
    // The config file cannot be written on this deployment, so Save is refused
    // before it is sent.
    bool config_read_only = false;
    bool has_log_seq = false;
    std::uint64_t log_seq = 0;
    bool has_log_next_since = false;
    std::uint64_t log_next_since = 0;
    std::string log_generation;
    std::string stale_error;
};

// Which of the three states the sidebar's gateway card reports. It answers
// "is this thing running and does it accept me" before any page is read, so it
// is derived from the same reply the page body renders: a card that said
// "Online" beside "Gateway unavailable" misinformed the operator exactly in the
// two situations they opened the window to diagnose.
enum class GatewayState { Online, Offline, AuthRequired };

inline GatewayState gatewayState(const PageData &page) {
    if (!page.error.empty()) {
        return GatewayState::Offline;
    }
    if (page.status == 401 || page.status == 403) {
        return GatewayState::AuthRequired;
    }
    // 0 is the not-yet-read snapshot the window opens with.
    if (page.status == 0 || page.status == 200) {
        return GatewayState::Online;
    }
    return GatewayState::Offline;
}

inline Label gatewayLabel(GatewayState state) {
    switch (state) {
        case GatewayState::Offline:
            return {"Offline", "离线"};
        case GatewayState::AuthRequired:
            return {"Auth required", "需要密钥"};
        case GatewayState::Online:
            break;
    }
    return {"Online", "在线"};
}

inline std::string_view pagePath(std::size_t page) {
    constexpr std::array paths{"/status", "/config", "/config", "/logs?since=0&limit=80",
                               "/plugins", "/config"};
    return page >= paths.size() ? std::string_view{"/plugins"} : std::string_view{paths[page]};
}

// A log read that starts after the newest entry this window already holds. The
// gateway numbers its ring, so `since` is a cursor rather than a timestamp: a
// poll asks for what arrived, not for a time window that would re-send rows.
inline std::string logsPath(std::uint64_t since, std::size_t limit = 80) {
    return std::format("/logs?since={}&limit={}", since, limit);
}

// ── small readers ───────────────────────────────────────────────────────────

// Case-folded copy for the search boxes. Shared by the page filters, so it sits
// above them rather than inside one of the two `detail` blocks.
inline std::string lower(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

// A config document the deployment cannot write (a read-only bind mount, a
// container layer). Both the root and the server object are checked because the
// gateway has reported it in each place across versions.
inline bool isConfigReadOnly(const Json &root) {
    for (const auto *object : {&root}) {
        const auto flag = object->find("read_only");
        if (flag != object->end() && flag->is_boolean()) {
            return flag->get<bool>();
        }
    }
    const auto server = root.find("server");
    if (server != root.end() && server->is_object()) {
        const auto flag = server->find("read_only");
        if (flag != server->end() && flag->is_boolean()) {
            return flag->get<bool>();
        }
    }
    return false;
}

enum class SettingsSection : std::size_t {
    Connection,
    Routing,
    Cache,
    Telemetry,
    Configuration,
    Updates,
};


namespace detail {

inline std::string text(const Json &object, const char *key) {
    const auto it = object.find(key);
    if (it == object.end() || it->is_null()) {
        return {};
    }
    if (it->is_string()) {
        return it->get<std::string>();
    }
    if (it->is_number_integer()) {
        return std::to_string(it->get<long long>());
    }
    if (it->is_number_unsigned()) {
        return std::to_string(it->get<unsigned long long>());
    }
    if (it->is_number_float()) {
        return std::format("{:.1f}", it->get<double>());
    }
    if (it->is_boolean()) {
        return it->get<bool>() ? "yes" : "no";
    }
    return {};
}

inline bool flag(const Json &object, const char *key, bool fallback) {
    const auto it = object.find(key);
    return it == object.end() || !it->is_boolean() ? fallback : it->get<bool>();
}

// `/v1/models` answers an OpenAI-shaped list where each entry may carry a
// `gale` block naming the chain the gateway would walk. Read here so the
// overview panel and the page loader agree on what a model row is.
inline std::vector<AvailableModel> readModels(const Json &root) {
    std::vector<AvailableModel> out;
    const auto items = root.find("data");
    if (items == root.end() || !items->is_array()) {
        return out;
    }
    for (const auto &item : *items) {
        if (!item.is_object()) {
            continue;
        }
        AvailableModel row;
        row.id = text(item, "id");
        if (row.id.empty()) {
            continue;
        }
        if (const auto meta = item.find("gale");
            meta != item.end() && meta->is_object()) {
            row.enabled = flag(*meta, "enabled", true);
            row.policy = text(*meta, "policy");
            if (const auto hops = meta->find("targets");
                hops != meta->end() && hops->is_array()) {
                for (const auto &hop : *hops) {
                    if (hop.is_string()) {
                        row.targets.push_back(hop.get<std::string>());
                    }
                }
            }
        }
        out.push_back(std::move(row));
    }
    return out;
}

// A non-200 answer advertises nothing rather than pretending the gateway has no
// models.
inline std::vector<AvailableModel> parseModels(int status, std::string_view body) {
    if (status != 200) {
        return {};
    }
    const Json root = Json::parse(body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return {};
    }
    return readModels(root);
}


inline int integer(const Json &object, const char *key, int fallback) {
    const auto it = object.find(key);
    return it == object.end() || !it->is_number_integer() ? fallback : it->get<int>();
}

inline double number(const Json &object, const char *key, double fallback) {
    const auto it = object.find(key);
    return it == object.end() || !it->is_number() ? fallback : it->get<double>();
}

inline std::uint64_t count(const Json &object, const char *key) {
    const auto it = object.find(key);
    return it == object.end() || !it->is_number() ? 0 : it->get<std::uint64_t>();
}

// A child object, or a null one when the key is absent. Reading through a null
// object is what lets `localized()` take a missing label without a branch at
// every call site.
inline const Json &child(const Json &object, const char *key) {
    static const Json empty = Json::object();
    const auto it = object.find(key);
    return it == object.end() || !it->is_object() ? empty : *it;
}

// A plugin label is either a plain string or `{"en": ..., "zh": ...}`. The
// plugin wrote both columns, so this window picks one rather than translating.
inline std::string localized(const Json &label) {
    if (label.is_string()) {
        return label.get<std::string>();
    }
    if (!label.is_object()) {
        return {};
    }
    std::string value = text(label, languageFlag() ? "zh" : "en");
    if (value.empty()) {
        value = text(label, "en");
    }
    return value;
}

// The document a GET /config answer wraps: `{path, exists, config, validation}`.
inline const Json *document(const Json &root) {
    if (!root.is_object()) {
        return nullptr;
    }
    const auto nested = root.find("config");
    if (nested != root.end() && nested->is_object()) {
        return &*nested;
    }
    return root.contains("providers") ? &root : nullptr;
}


// One provider entry, with the defaults the server omits left in place.
inline Provider readProvider(const Json &entry) {
    Provider provider;
    provider.id = text(entry, "id");
    provider.name = text(entry, "name");
    if (provider.name.empty()) {
        provider.name = provider.id;
    }
    provider.base_url = text(entry, "base_url");
    provider.api_key_source = text(entry, "api_key_source");
    provider.priority = integer(entry, "priority", 100);
    provider.weight = integer(entry, "weight", 1);
    provider.enabled = flag(entry, "enabled", true);
    provider.protocol = text(entry, "protocol");
    if (provider.protocol.empty()) {
        provider.protocol = "openai";
    }
    provider.chat_path = text(entry, "chat_path");
    provider.embeddings_path = text(entry, "embeddings_path");
    provider.strip_responses_state = flag(entry, "strip_responses_state", false);
    provider.aws_access_key_source = text(entry, "aws_access_key_source");
    provider.aws_secret_key_source = text(entry, "aws_secret_key_source");
    provider.aws_session_token_source = text(entry, "aws_session_token_source");
    provider.api_version = text(entry, "api_version");
    provider.region = text(entry, "region");
    provider.project = text(entry, "project");
    provider.credentials_file = text(entry, "credentials_file");
    provider.note = text(entry, "note");
    provider.timeout_sec = integer(entry, "timeout_sec", 120);
    provider.connect_timeout_sec = integer(entry, "connect_timeout_sec", 15);
    provider.max_concurrent = integer(entry, "max_concurrent", 0);
    provider.requests_per_minute = integer(entry, "requests_per_minute", 0);
    provider.supports_stream = flag(entry, "supports_stream", true);
    provider.price_in = number(entry, "price_in_per_million", 0.0);
    provider.price_out = number(entry, "price_out_per_million", 0.0);
    if (const auto models = entry.find("models"); models != entry.end() && models->is_array()) {
        for (const auto &model : *models) {
            if (model.is_string()) {
                provider.models.push_back(model.get<std::string>());
            }
        }
    }
    if (const auto groups = entry.find("groups"); groups != entry.end() && groups->is_array()) {
        for (const auto &group : *groups) {
            if (group.is_string()) {
                provider.groups.push_back(group.get<std::string>());
            }
        }
    }
    if (const auto headers = entry.find("headers"); headers != entry.end() && headers->is_object()) {
        for (auto it = headers->begin(); it != headers->end(); ++it) {
            if (it.value().is_string()) {
                provider.headers.push_back({it.key(), it.value().get<std::string>()});
            }
        }
    }
    // The gateway reports the source per header; the editor wants one verdict,
    // and "a secret is stored literally" is the part that changes what it does.
    if (const auto sources = entry.find("headers_source");
        sources != entry.end() && sources->is_object()) {
        provider.headers_source = "env";
        for (auto it = sources->begin(); it != sources->end(); ++it) {
            if (it.value().is_string() && it.value().get<std::string>() == "literal") {
                provider.headers_source = "literal";
                break;
            }
        }
    } else {
        provider.headers_source = text(entry, "headers_source");
    }
    if (const auto prices = entry.find("model_prices"); prices != entry.end() && prices->is_object()) {
        for (auto it = prices->begin(); it != prices->end(); ++it) {
            if (!it.value().is_object()) {
                continue;
            }
            ModelPrice price;
            price.model = it.key();
            price.price_in = number(it.value(), "price_in_per_million", 0.0);
            price.price_out = number(it.value(), "price_out_per_million", 0.0);
            provider.model_prices.push_back(std::move(price));
        }
        // Sorted so the editor's rows do not jump around between refreshes.
        std::sort(provider.model_prices.begin(), provider.model_prices.end(),
                  [](const ModelPrice &left, const ModelPrice &right) {
                      return left.model < right.model;
                  });
    }
    return provider;
}

inline std::vector<Provider> readProviders(const Json &doc) {
    std::vector<Provider> out;
    const auto providers = doc.find("providers");
    if (providers == doc.end() || !providers->is_array()) {
        return out;
    }
    for (const auto &entry : *providers) {
        if (entry.is_object()) {
            out.push_back(readProvider(entry));
        }
    }
    return out;
}

// Rows of the per-model price editor and the plugin key/value editor are edited
// in place, so each one needs an identity that survives a delete in the middle.
// A stable id (never the vector index) is what lets a row keep its own widget
// state instead of inheriting the deleted row's.
inline std::string nextRowId() {
    static std::atomic<std::uint64_t> counter{0};
    return std::format("row-{}", counter.fetch_add(1, std::memory_order_relaxed));
}

inline std::vector<std::string> lines(std::string_view text) {
    std::vector<std::string> out;
    for (const auto part : std::views::split(text, '\n')) {
        std::string item{part.begin(), part.end()};
        const auto first = item.find_first_not_of(" \t\r");
        const auto last = item.find_last_not_of(" \t\r");
        if (first == std::string::npos) {
            continue;
        }
        out.push_back(item.substr(first, last - first + 1));
    }
    return out;
}


inline char lower(char c) {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}


inline std::string trim(std::string_view text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
        --end;
    }
    return std::string{text.substr(begin, end - begin)};
}


inline void addMetric(PageData &out, Label label, std::string value) {
    if (!value.empty()) {
        out.metrics.push_back({tr(label), std::move(value)});
    }
}

inline void readConfigExtras(const Json &root, PageData &out) {
    if (const auto presets = root.find("plugin_providers");
        presets != root.end() && presets->is_array()) {
        for (const auto &item : *presets) {
            if (!item.is_object()) {
                continue;
            }
            ProviderPreset preset;
            preset.key = detail::text(item, "key");
            preset.id = detail::text(item, "id");
            preset.name = detail::text(item, "name");
            preset.base_url = detail::text(item, "base_url");
            preset.protocol = detail::text(item, "protocol");
            preset.supports_stream = detail::flag(item, "supports_stream", false);
            if (preset.id.empty() || preset.base_url.empty()) {
                continue;
            }
            if (preset.name.empty()) {
                preset.name = preset.id;
            }
            if (const auto models = item.find("models");
                models != item.end() && models->is_array()) {
                for (const auto &model : *models) {
                    if (model.is_string()) {
                        preset.models.push_back(model.get<std::string>());
                    }
                }
            }
            out.presets.push_back(std::move(preset));
        }
    }
    if (const auto panels = root.find("plugin_panels");
        panels != root.end() && panels->is_array()) {
        for (const auto &item : *panels) {
            if (!item.is_object()) {
                continue;
            }
            PluginPanel panel;
            panel.id = detail::text(item, "id");
            panel.slot = detail::text(item, "slot");
            panel.title = detail::localized(detail::child(item, "title"));
            if (panel.id.empty() || panel.slot.empty()) {
                continue;
            }
            if (panel.title.empty()) {
                panel.title = panel.id;
            }
            out.panels.push_back(std::move(panel));
        }
    }
    if (const auto pages = root.find("plugin_pages");
        pages != root.end() && pages->is_array()) {
        for (const auto &item : *pages) {
            if (!item.is_object()) {
                continue;
            }
            PluginPage entry;
            entry.management = detail::flag(item, "management", false);
            entry.id = detail::text(item, "id");
            entry.title = detail::localized(detail::child(item, "title"));
            if (entry.id.empty()) {
                continue;
            }
            if (entry.title.empty()) {
                entry.title = entry.id;
            }
            out.plugin_pages.push_back(std::move(entry));
        }
    }

}

} // namespace detail

inline std::string parseConfigPath(int status, std::string_view body) {
    if (status != 200) {
        return {};
    }
    const Json root = Json::parse(body, nullptr, false);
    if (root.is_discarded() || !root.is_object() || detail::document(root) == nullptr) {
        return {};
    }
    return detail::text(root, "path");
}

// ── probe ───────────────────────────────────────────────────────────────────

inline std::string probeRequest(std::string_view id) {
    return Json{{"provider", id}}.dump();
}

// The model ids a probe discovered, in the order the relay listed them. The
// discovery panel merges these into the draft; nothing here writes.
inline std::vector<std::string> probeModels(std::string_view body) {
    std::vector<std::string> out;
    const Json root = Json::parse(body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return out;
    }
    const auto models = root.find("models");
    if (models == root.end() || !models->is_array()) {
        return out;
    }
    for (const auto &model : *models) {
        if (model.is_string() && !model.get<std::string>().empty()) {
            out.push_back(model.get<std::string>());
        }
    }
    return out;
}

// A probe can also test a draft that is not in the config yet: `/probe` accepts
// the flat provider object directly in place of `{"provider": "<id>"}`, so an
// unsaved relay can be checked before it is added.
inline std::string inlineProbeRequest(const Json &providerEntry) {
    if (providerEntry.is_object()) {
        return providerEntry.dump();
    }
    return Json::object().dump();
}

inline std::string formatProbe(int status, std::string_view body) {
    if (status != 200) {
        const Json root = Json::parse(body, nullptr, false);
        if (!root.is_discarded() && root.is_object()) {
            std::string detail_msg;
            if (const auto issues = root.find("issues");
                issues != root.end() && issues->is_array() && !issues->empty()) {
                for (const auto &issue : *issues) {
                    if (detail::text(issue, "level") == "error") {
                        detail_msg = detail::text(issue, "message");
                        if (!detail_msg.empty()) break;
                    }
                }
                if (detail_msg.empty()) {
                    detail_msg = detail::text(issues->front(), "message");
                }
            }
            if (detail_msg.empty()) {
                if (const auto err = root.find("error"); err != root.end() && err->is_object()) {
                    detail_msg = detail::text(*err, "message");
                }
            }
            if (detail_msg.empty()) {
                detail_msg = detail::text(root, "message");
            }
            if (!detail_msg.empty()) {
                return std::format("HTTP {} · {}", status, detail_msg);
            }
        }
        return std::format("HTTP {}", status);
    }
    const Json root = Json::parse(body, nullptr, false);
    if (root.is_discarded() || !root.is_object() || !root.contains("models")) {
        return tr({"Invalid probe response", "无效的探测响应"});
    }
    const auto models = root.find("models");
    return std::format("{} · HTTP {} · {:.0f} ms · {} {}", detail::flag(root, "reachable", false)
                           ? tr({"Reachable", "可达"})
                           : tr({"Unreachable", "不可达"}),
                       detail::integer(root, "status", 0),
                       root.contains("latency_ms") && root["latency_ms"].is_number()
                           ? root["latency_ms"].get<double>()
                           : 0.0,
                       models->is_array() ? models->size() : 0, tr({"models", "个模型"}));
}

// Reads the monotonic gateway revision carried on `GET /config`, if present.
inline std::optional<std::uint64_t> configRevisionOf(std::string_view json) {
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return std::nullopt;
    }
    const auto rev = root.find("revision");
    if (rev != root.end() && rev->is_number_unsigned()) {
        return rev->get<std::uint64_t>();
    }
    return std::nullopt;
}

// Re-attaches (or clears) a draft's original `revision` on top of an edited
// document so `putBody()` forwards `expected_revision` even when an editor
// normalized or imported only the inner config object.
inline std::string withConfigRevision(std::string_view json,
                                      std::optional<std::uint64_t> revision) {
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return std::string{json};
    }
    Json out = root.contains("config") && root["config"].is_object()
                   ? root
                   : Json{{"config", root}};
    if (revision.has_value()) {
        out["revision"] = *revision;
    } else {
        out.erase("revision");
    }
    return out.dump(2);
}

// The body of `PUT /config`. The document this console holds is the whole
// `GET /config` answer — path, exists, config — so the config object is lifted
// out of it here. Sending that answer unchanged would nest a second `config`
// key and the server would read a document with no providers at all.
inline std::string putBody(std::string_view json) {
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return Json{{"config", Json::object()}}.dump();
    }
    const auto nested = root.find("config");
    const Json &doc = (nested != root.end() && nested->is_object()) ? *nested : root;
    Json payload = {{"config", doc}};
    if (const auto rev = root.find("revision"); rev != root.end() && rev->is_number_unsigned()) {
        payload["expected_revision"] = *rev;
    }
    return payload.dump();
}

// "Save refused" arrives as a validation report, not an error object.
inline std::string formatSaveReply(int status, std::string_view body) {
    if (status == 200) {
        const Json root = Json::parse(body, nullptr, false);
        if (root.is_discarded() || !root.is_object()) {
            return tr({"Saved", "已保存"});
        }
        return detail::flag(root, "saved", false) ? tr({"Saved", "已保存"})
                                                  : tr({"Saved in memory", "已保存到内存"});
    }
    const Json root = Json::parse(body, nullptr, false);
    if (!root.is_discarded() && root.is_object()) {
        if (const auto issues = root.find("issues"); issues != root.end() && issues->is_array() &&
                                                      !issues->empty()) {
            const std::string first = detail::text(issues->front(), "message");
            if (!first.empty()) {
                return std::format("{} · {}", tr({"Save refused", "保存被拒绝"}), first);
            }
        }
        std::string message = detail::text(root, "message");
        std::string code;
        if (const auto err = root.find("error"); err != root.end() && err->is_object()) {
            if (message.empty()) {
                message = detail::text(*err, "message");
            }
            code = detail::text(*err, "code");
        }
        if (status == 409 && code == "config_conflict") {
            return std::string{tr({"Config changed elsewhere — reloaded latest version; please retry",
                                   "配置已在别处修改，已重新加载最新配置，请重试"})};
        }
        if (!message.empty()) {
            return std::format("{} · {}", tr({"Save refused", "保存被拒绝"}), message);
        }
    }
    return std::format("{} · HTTP {}", tr({"Save refused", "保存被拒绝"}), status);
}

// ── formatting ──────────────────────────────────────────────────────────────

// Decimal token counts matching `gale::humanTokens`: B means billion (not G),
// with K/M/B/T promotion at 999.5 so rounded values never print as 1000.
inline std::string humanTokens(std::uint64_t value) {
    if (value < 1000) {
        return std::to_string(value);
    }
    static constexpr std::array<std::string_view, 4> units{"K", "M", "B", "T"};
    double scaled = static_cast<double>(value);
    std::size_t divisions = 0;
    do {
        scaled /= 1000.0;
        ++divisions;
    } while (scaled >= 999.5 && divisions < units.size());

    const std::string_view unit = units[divisions - 1];
    return scaled < 10.0 ? std::format("{:.1f}{}", std::round(scaled * 10.0) / 10.0, unit)
                         : std::format("{:.0f}{}", std::round(scaled), unit);
}

// The exact count with thousands separators, for the dialog behind a rounded
// tile. Copyable as-is, which `humanTokens` deliberately is not.
inline std::string exactTokenString(std::uint64_t value) {
    const std::string digits = std::to_string(value);
    std::string out;
    out.reserve(digits.size() + digits.size() / 3);
    for (std::size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && (digits.size() - i) % 3 == 0) {
            out.push_back(',');
        }
        out.push_back(digits[i]);
    }
    return out;
}

inline std::string humanCount(std::uint64_t value) {
    if (value < 1000) {
        return std::to_string(value);
    }
    if (value < 1000000) {
        return std::format("{:.1f}k", static_cast<double>(value) / 1000.0);
    }
    if (value < 1000000000) {
        return std::format("{:.1f}M", static_cast<double>(value) / 1000000.0);
    }
    return std::format("{:.1f}G", static_cast<double>(value) / 1000000000.0);
}

inline std::string humanMillis(double ms) {
    return ms < 10.0 ? std::format("{:.2f} ms", ms) : std::format("{:.0f} ms", ms);
}

// Byte counts as the console shows them. 1024-based, because these are
// transferred bytes and an operator comparing them against `du` expects the
// same unit.
inline std::string humanBytes(std::uint64_t value) {
    constexpr double kKb = 1024.0;
    constexpr double kMb = kKb * 1024.0;
    constexpr double kGb = kMb * 1024.0;
    const double bytes = static_cast<double>(value);
    if (bytes < kKb) {
        return std::format("{} B", value);
    }
    if (bytes < kMb) {
        return std::format("{:.1f} KB", bytes / kKb);
    }
    if (bytes < kGb) {
        return std::format("{:.1f} MB", bytes / kMb);
    }
    return std::format("{:.2f} GB", bytes / kGb);
}

// A duration as `1d 4h` / `3h 12m` / `45s`. Negative input is not a duration,
// and printing `0s` for it would make a value that is not a measurement look
// like one.
inline std::string humanUptime(double seconds) {
    if (seconds < 0.0) {
        return "—";
    }
    const auto total = static_cast<std::uint64_t>(seconds);
    const std::uint64_t days = total / 86400;
    const std::uint64_t hours = (total % 86400) / 3600;
    const std::uint64_t minutes = (total % 3600) / 60;
    if (days > 0) {
        return std::format("{}d {}h", days, hours);
    }
    if (hours > 0) {
        return std::format("{}h {}m", hours, minutes);
    }
    if (minutes > 0) {
        return std::format("{}m {}s", minutes, total % 60);
    }
    return std::format("{}s", total);
}

// A success rate. A ratio over zero requests is not 0%: nothing was attempted,
// and claiming a rate would read as a total outage.
inline std::string percentOf(std::uint64_t part, std::uint64_t whole) {
    if (whole == 0) {
        return "—";
    }
    return std::format("{:.1f}%", 100.0 * static_cast<double>(part) / static_cast<double>(whole));
}

inline std::string usd(double value) {
    return value > 0.0 ? std::format("${:.4f}", value) : std::string{"—"};
}

// Uniform YYYY-MM-DD extraction from an ISO-8601 timestamp or date string.
inline std::string formatCalendarDate(std::string_view iso) {
    if (iso.size() >= 10 && iso[4] == '-' && iso[7] == '-') {
        return std::string{iso.substr(0, 10)};
    }
    return iso.empty() ? std::string{"—"} : std::string{iso};
}

// Uniform MM/DD HH:MM(:SS) or HH:MM:SS display matching `clockLabel`.
inline std::string formatLogTimestamp(std::string_view time_str, std::string_view datetime_str,
                                      bool include_date = false) {
    if (datetime_str.size() >= 19 && datetime_str[4] == '-' && datetime_str[7] == '-' &&
        (datetime_str[10] == 'T' || datetime_str[10] == ' ')) {
        const std::string_view mm = datetime_str.substr(5, 2);
        const std::string_view dd = datetime_str.substr(8, 2);
        const std::string_view hhmmss = datetime_str.substr(11, 8);
        if (include_date) {
            return std::format("{}/{} {}", mm, dd, hhmmss);
        }
        return std::string{hhmmss};
    }
    if (!time_str.empty()) {
        return std::string{time_str};
    }
    return datetime_str.empty() ? std::string{"—"} : std::string{datetime_str};
}

inline std::string formatUpdateProgress(std::uint64_t downloaded, std::uint64_t total) {
    if (total > 0) {
        const double pct =
            std::min(100.0, 100.0 * static_cast<double>(downloaded) / static_cast<double>(total));
        return std::format("{} / {} ({:.0f}%)", humanBytes(downloaded), humanBytes(total), pct);
    }
    return humanBytes(downloaded);
}

namespace detail {

inline std::vector<std::string> readConfigStrings(const Json &configRoot, const char *key) {
    std::vector<std::string> out;
    const auto it = configRoot.is_object() ? configRoot.find(key) : configRoot.end();
    if (it == configRoot.end() || !it->is_array()) {
        return out;
    }
    for (const auto &item : *it) {
        if (item.is_string() && !item.get<std::string>().empty()) {
            out.push_back(item.get<std::string>());
        }
    }
    return out;
}

} // namespace detail

// The strategy names installed plugins offer (`plugin_strategies`). They are
// accepted by `server.routing_policy` and by a route's `policy`.
inline std::vector<std::string> pluginStrategies(const Json &configRoot) {
    return detail::readConfigStrings(configRoot, "plugin_strategies");
}

// The protocol names plugins contribute (`plugin:js-<id>`). A relay may be
// saved with one, so the protocol picker has to offer them.
inline std::vector<std::string> pluginProtocols(const Json &configRoot) {
    return detail::readConfigStrings(configRoot, "plugin_protocols");
}

} // namespace lrdesktop
