#pragma once

#ifndef GALE_DESKTOP_MODULE_BUILD
#include "logic_routes.hpp"
#include <unordered_set>
#endif

#ifndef LRDESKTOP_EXPORT
#define LRDESKTOP_EXPORT
#endif

LRDESKTOP_EXPORT namespace lrdesktop {

// The providers page's search box and two chips. `query` is a substring of any
// field an operator would type; an empty query matches, so the unfiltered page
// needs no special case.
inline bool filterProviders(const Provider &provider, std::string_view query,
                            std::string_view status, std::string_view group) {
    if (status == "enabled" && !provider.enabled) {
        return false;
    }
    if (status == "disabled" && provider.enabled) {
        return false;
    }
    if (!group.empty() && std::ranges::find(provider.groups, group) == provider.groups.end()) {
        return false;
    }
    const std::string needle = lower(query);
    if (needle.empty()) {
        return true;
    }
    if (lower(provider.id).find(needle) != std::string::npos ||
        lower(provider.name).find(needle) != std::string::npos ||
        lower(provider.base_url).find(needle) != std::string::npos ||
        lower(provider.protocol).find(needle) != std::string::npos) {
        return true;
    }
    for (const auto &list : {&provider.groups, &provider.models}) {
        for (const auto &item : *list) {
            if (lower(item).find(needle) != std::string::npos) {
                return true;
            }
        }
    }
    return false;
}

// What a probe discovered merged into what the relay already lists. The current
// order is kept so a save does not reorder a hand-written list.
inline std::vector<std::string> mergeDiscoveredModels(const std::vector<std::string> &current,
                                                     const std::vector<std::string> &discovered) {
    std::vector<std::string> out = current;
    for (const auto &model : discovered) {
        if (!model.empty() && std::ranges::find(out, model) == out.end()) {
            out.push_back(model);
        }
    }
    return out;
}

// A preset becomes a relay on the providers page. The id is made unique here
// rather than by the server: a duplicate id would be refused on save, and the
// operator would have to guess which one the gateway meant.
inline Provider presetProvider(const ProviderPreset &preset, const std::vector<Provider> &existing) {
    Provider provider;
    provider.id = preset.id;
    for (int suffix = 2; std::ranges::any_of(existing, [&](const Provider &p) {
             return p.id == provider.id;
         });
         ++suffix) {
        provider.id = std::format("{}-{}", preset.id, suffix);
    }
    provider.name = preset.name;
    provider.base_url = preset.base_url;
    provider.protocol = preset.protocol;
    provider.models = preset.models;
    provider.supports_stream = preset.supports_stream;
    provider.enabled = true;
    return provider;
}

// The six relays a first-time operator can add in one click. These live in the
// window rather than the gateway so the list can grow without a config change.
inline const std::vector<ProviderPreset> &builtinProviderPresets() {
    static const std::vector<ProviderPreset> presets{
        ProviderPreset{"openai", "openai", "OpenAI", "https://api.openai.com/v1", "openai",
                       {"gpt-4o", "gpt-4o-mini"}, true},
        ProviderPreset{"deepseek", "deepseek", "DeepSeek", "https://api.deepseek.com/v1",
                       "openai", {"deepseek-chat", "deepseek-reasoner"}, true},
        ProviderPreset{"anthropic", "anthropic", "Anthropic", "https://api.anthropic.com",
                       "anthropic", {"claude-sonnet-4-20250514", "claude-3-5-haiku-20241022"},
                       true},
        ProviderPreset{"gemini", "gemini", "Gemini",
                       "https://generativelanguage.googleapis.com/v1beta", "gemini",
                       {"gemini-2.5-flash", "gemini-2.5-pro"}, true},
        ProviderPreset{"ollama", "ollama", "Ollama", "http://127.0.0.1:11434/v1", "openai",
                       {}, true},
        ProviderPreset{"openrouter", "openrouter", "OpenRouter",
                       "https://openrouter.ai/api/v1", "openai", {}, true},
    };
    return presets;
}

inline Label presetTagLabel(std::string_view key) {
    if (key == "ollama") {
        return {"Local", "本地"};
    }
    if (key == "openai" || key == "deepseek" || key == "anthropic" || key == "gemini") {
        return {"Official", "官方"};
    }
    if (key == "openrouter") {
        return {"Aggregator", "聚合"};
    }
    return {"Preset", "预设"};
}

// ── editing ─────────────────────────────────────────────────────────────────

// What one provider edit carries. Every field is a string because that is what
// a text control hands back; the writer converts and validates, and a bad number
// is an error rather than a silently-zeroed field. `api_key` empty means "keep
// the stored one", exactly as the server reads it — there is no path from this
// window that clears a key without saying so through `clear_key`.
struct ProviderDraft {
    std::string id;
    std::string name;
    std::string base_url;
    std::string api_key;
    bool clear_key = false;
    bool enabled = true;
    std::string priority = "100";
    std::string weight = "1";
    std::string protocol = "openai";
    std::string chat_path;
    std::string api_version;
    std::string region;
    std::string project;
    std::string credentials_file;
    std::string note;
    // One model id per line. Newlines are the separator because a text area is
    // the only multi-value control this toolkit offers.
    std::string models;
    std::string groups;
    std::string headers;
    // `model, price_in, price_out` per line. A text area is the only repeating
    // control this toolkit offers, so the per-model price table is edited as
    // text and parsed on save.
    std::string model_prices;
    std::string embeddings_path;
    std::string aws_access_key;
    std::string aws_secret_key;
    std::string aws_session_token;
    bool clear_aws = false;
    bool strip_responses_state = false;
    std::string timeout_sec = "120";
    std::string connect_timeout_sec = "15";
    std::string max_concurrent = "0";
    std::string requests_per_minute = "0";
    std::string price_in = "0";
    std::string price_out = "0";
    bool supports_stream = true;
};


namespace detail {

// "Name: value" per line. A line without a colon is an error: silently dropping
// it would make a typo look like a header that was accepted.
inline bool parseHeaders(std::string_view text, Json &out, std::string &error) {
    out = Json::object();
    for (const auto &line : lines(text)) {
        const auto colon = line.find(':');
        if (colon == std::string::npos) {
            error = std::format("{} · {}", tr({"A header needs `Name: value`", "请求头需要写成 `名称: 值`"}),
                                line);
            return false;
        }
        std::string name = line.substr(0, colon);
        std::string value = line.substr(colon + 1);
        const auto first = name.find_first_not_of(' ');
        const auto last = name.find_last_not_of(' ');
        if (first == std::string::npos) {
            error = tr({"A header has no name", "有请求头缺少名称"});
            return false;
        }
        name = name.substr(first, last - first + 1);
        const auto vfirst = value.find_first_not_of(' ');
        value = vfirst == std::string::npos ? std::string{} : value.substr(vfirst);
        out[name] = value;
    }
    return true;
}

inline bool wholeNumber(std::string_view text, int &out) {
    if (text.empty()) {
        return false;
    }
    const auto [end, failure] = std::from_chars(text.data(), text.data() + text.size(), out);
    return failure == std::errc{} && end == text.data() + text.size();
}

inline bool amount(std::string_view text, double &out) {
    if (text.empty()) {
        return false;
    }
    const auto [end, failure] = std::from_chars(text.data(), text.data() + text.size(), out);
    return failure == std::errc{} && end == text.data() + text.size() && out >= 0.0;
}

// The per-model price table as rows, and back again. A row is
// `model, in, out`; a half-typed row is kept as written rather than dropped,
// because the editor commits on every keystroke and losing one would look like
// a rejected edit. `parseModelPrices` is what refuses an incomplete row on save.
struct ModelPriceRow {
    std::string id;
    std::array<std::string, 3> fields{};

    bool operator==(const ModelPriceRow &) const = default;
};

inline std::vector<ModelPriceRow> modelPriceRows(std::string_view text) {
    std::vector<ModelPriceRow> out;
    for (const auto &line : lines(text)) {
        ModelPriceRow row{.id = nextRowId()};
        std::size_t slot = 0;
        for (const auto part : std::views::split(line, ',')) {
            if (slot >= row.fields.size()) {
                break;
            }
            std::string item{part.begin(), part.end()};
            const auto first = item.find_first_not_of(" \t");
            const auto last = item.find_last_not_of(" \t");
            row.fields[slot++] = first == std::string::npos
                                     ? std::string{}
                                     : item.substr(first, last - first + 1);
        }
        out.push_back(std::move(row));
    }
    return out;
}

struct MissingModelPrices {
    std::vector<std::string> ids;
    std::size_t existing = 0;
};

// Work from the live rows, not the saved config: even a half-typed price or a
// deliberate zero reserves its ID. Preserve draft order and exact spelling.
inline MissingModelPrices missingModelPrices(std::string_view models,
                                             const std::vector<ModelPriceRow> &rows) {
    std::unordered_set<std::string> reserved, seen;
    for (const auto &row : rows) {
        reserved.insert(trim(row.fields[0]));
    }
    MissingModelPrices request;
    for (const auto &id : lines(models)) {
        // A comma cannot round-trip through the editor's `model, in, out` format.
        if (id.contains('*') || id.contains(',') ||
            std::ranges::any_of(id, [](unsigned char c) { return c < 0x20 || c == 0x7f; }) ||
            !seen.insert(id).second) {
            continue;
        }
        if (reserved.contains(id)) {
            ++request.existing;
        } else {
            request.ids.push_back(id);
        }
    }
    return request;
}

// The headless editor tests don't import gale.core. Only the catalog's two
// optional USD-per-million prices are needed here; missing is not zero.
inline std::vector<ModelPriceRow> modelPriceAdditions(const std::vector<std::string> &ids,
                                                     const auto &catalog) {
    std::vector<ModelPriceRow> additions;
    const auto valid = [](const std::optional<double> &price) {
        return price && std::isfinite(*price) && *price >= 0.0;
    };
    for (const auto &id : ids) {
        const auto found = catalog.find(id);
        if (found == catalog.end()) continue;
        const auto &model = found->second;
        if (!valid(model.price_in) || !valid(model.price_out)) continue;
        additions.push_back({.id = nextRowId(),
                             .fields = {id, std::format("{}", *model.price_in),
                                        std::format("{}", *model.price_out)}});
    }
    return additions;
}

// A row with no model is dropped: an empty row is what "+ Add model price"
// creates, and it must not turn into a config entry named "".
inline std::string joinModelPriceRows(const std::vector<ModelPriceRow> &rows) {
    std::string out;
    for (const auto &entry : rows) {
        const auto &row = entry.fields;
        if (row[0].empty()) {
            continue;
        }
        if (!out.empty()) {
            out.push_back('\n');
        }
        out += std::format("{}, {}, {}", row[0], row[1].empty() ? "0" : row[1],
                           row[2].empty() ? "0" : row[2]);
    }
    return out;
}

// `model, price_in, price_out` per line into the `model_prices` object. A line
// with the wrong number of parts is an error rather than a skipped row: a
// silently ignored price is a bill nobody expected.
inline bool parseModelPrices(std::string_view text, Json &out, std::string &error) {
    out = Json::object();
    for (const auto &line : lines(text)) {
        std::vector<std::string> parts;
        for (const auto part : std::views::split(line, ',')) {
            std::string item{part.begin(), part.end()};
            const auto first = item.find_first_not_of(" \t");
            const auto last = item.find_last_not_of(" \t");
            parts.push_back(first == std::string::npos ? std::string{}
                                                      : item.substr(first, last - first + 1));
        }
        if (parts.size() != 3 || parts[0].empty()) {
            error = std::format("{} · {}",
                                tr({"Expected `model, price in, price out`",
                                    "应写成 `模型, 输入价, 输出价`"}),
                                line);
            return false;
        }
        double price_in = 0.0;
        double price_out = 0.0;
        if (!amount(parts[1], price_in) || !amount(parts[2], price_out)) {
            error = std::format("{} · {}", tr({"Not a price", "不是价格"}), line);
            return false;
        }
        Json entry = Json::object();
        if (price_in > 0.0) {
            entry["price_in_per_million"] = price_in;
        }
        if (price_out > 0.0) {
            entry["price_out_per_million"] = price_out;
        }
        out[parts[0]] = std::move(entry);
    }
    return true;
}

// Writes the fields an editor owns onto one provider entry. Fields absent from
// `ProviderDraft` — `model_prices`, the AWS triple, `headers_clear` — are left
// exactly as received, so a save cannot erase what the window never showed.
inline bool applyProviderEdit(Json &entry, const ProviderDraft &edit, bool creating,
                              std::string &error) {
    if (edit.id.empty()) {
        error = tr({"A relay needs an id", "中转站需要一个 id"});
        return false;
    }
    if (edit.base_url.empty()) {
        error = tr({"A relay needs a base URL", "中转站需要一个 base URL"});
        return false;
    }
    if (!edit.base_url.starts_with("http://") && !edit.base_url.starts_with("https://")) {
        error = tr({"The base URL must start with http:// or https://",
                    "base URL 必须以 http:// 或 https:// 开头"});
        return false;
    }
    int priority = 0;
    int weight = 0;
    int timeout = 0;
    int connect = 0;
    int concurrent = 0;
    int rpm = 0;
    double price_in = 0.0;
    double price_out = 0.0;
    if (!wholeNumber(edit.priority, priority)) {
        error = std::format("{} · priority", tr({"Not a number", "不是数字"}));
        return false;
    }
    if (!wholeNumber(edit.weight, weight) || weight < 1) {
        error = std::format("{} · weight", tr({"Not a positive number", "不是正整数"}));
        return false;
    }
    if (!wholeNumber(edit.timeout_sec, timeout) || timeout < 1) {
        error = std::format("{} · timeout_sec", tr({"Not a positive number", "不是正整数"}));
        return false;
    }
    if (!wholeNumber(edit.connect_timeout_sec, connect) || connect < 1) {
        error = std::format("{} · connect_timeout_sec", tr({"Not a positive number", "不是正整数"}));
        return false;
    }
    if (!wholeNumber(edit.max_concurrent, concurrent) || concurrent < 0) {
        error = std::format("{} · max_concurrent", tr({"Not a number", "不是数字"}));
        return false;
    }
    if (!wholeNumber(edit.requests_per_minute, rpm) || rpm < 0) {
        error = std::format("{} · requests_per_minute", tr({"Not a number", "不是数字"}));
        return false;
    }
    if (!amount(edit.price_in, price_in) || !amount(edit.price_out, price_out)) {
        error = std::format("{} · price", tr({"Not a price", "不是价格"}));
        return false;
    }
    Json headers = Json::object();
    if (!parseHeaders(edit.headers, headers, error)) {
        return false;
    }
    // The server rejects an unknown protocol with a path-qualified issue; naming
    // the accepted values here is the difference between a typo and a guess.
    static constexpr std::array protocols{"openai",          "anthropic", "gemini",
                                          "openai_responses", "azure",    "vertex",
                                          "bedrock",         "ollama"};
    const std::string protocol = edit.protocol.empty() ? std::string{"openai"} : edit.protocol;
    if (!protocol.starts_with("plugin:") &&
        std::ranges::find(protocols, protocol) == protocols.end()) {
        error = std::format("{} · {}", tr({"Unknown protocol", "未知协议"}), protocol);
        return false;
    }

    entry["id"] = edit.id;
    entry["name"] = edit.name.empty() ? edit.id : edit.name;
    entry["base_url"] = edit.base_url;
    entry["enabled"] = edit.enabled;
    entry["priority"] = priority;
    entry["weight"] = weight;
    entry["timeout_sec"] = timeout;
    entry["connect_timeout_sec"] = connect;
    entry["max_concurrent"] = concurrent;
    entry["requests_per_minute"] = rpm;
    entry["price_in_per_million"] = price_in;
    entry["price_out_per_million"] = price_out;
    entry["supports_stream"] = edit.supports_stream;
    entry["protocol"] = protocol;
    entry["models"] = lines(edit.models);
    entry["groups"] = lines(edit.groups);
    entry["headers"] = headers;
    // An empty text field means "use the default", and writing an empty string
    // would make the config carry a key the server then has to reinterpret.
    const auto assign = [&entry](const char *key, const std::string &value) {
        if (value.empty()) {
            entry.erase(key);
        } else {
            entry[key] = value;
        }
    };
    assign("chat_path", edit.chat_path);
    assign("embeddings_path", edit.embeddings_path);
    assign("api_version", edit.api_version);
    assign("region", edit.region);
    assign("project", edit.project);
    assign("credentials_file", edit.credentials_file);
    assign("note", edit.note);
    if (edit.strip_responses_state) {
        entry["strip_responses_state"] = true;
    } else {
        entry.erase("strip_responses_state");
    }
    Json prices = Json::object();
    if (!parseModelPrices(edit.model_prices, prices, error)) {
        return false;
    }
    if (prices.empty()) {
        entry.erase("model_prices");
    } else {
        entry["model_prices"] = std::move(prices);
    }
    // The AWS triple is write-only like `api_key`: empty keeps the stored value,
    // and `clear_aws` is the explicit way to drop all three at once.
    for (const auto *field : {"aws_access_key", "aws_secret_key", "aws_session_token"}) {
        if (edit.clear_aws) {
            entry[std::string{field} + "_clear"] = true;
        }
    }
    if (!edit.aws_access_key.empty()) {
        entry["aws_access_key"] = edit.aws_access_key;
    }
    if (!edit.aws_secret_key.empty()) {
        entry["aws_secret_key"] = edit.aws_secret_key;
    }
    if (!edit.aws_session_token.empty()) {
        entry["aws_session_token"] = edit.aws_session_token;
    }
    // The key is write-only. Empty keeps what the server has stored (matched by
    // id), and only an explicit request clears it.
    if (edit.clear_key) {
        entry["api_key"] = std::string{};
        entry["api_key_clear"] = true;
    } else if (!edit.api_key.empty() || creating) {
        entry["api_key"] = edit.api_key;
    }
    return true;
}

} // namespace detail

// `models` and `groups` are edited as one id per line, so the text control's
// value and the stored array need a pair of converters. Trimming and dropping
// blank lines is what makes a trailing newline harmless.
inline std::vector<std::string> parseStringList(std::string_view text) {
    return detail::lines(text);
}

inline std::string joinStringList(const std::vector<std::string> &items) {
    std::string out;
    for (const auto &item : items) {
        if (!out.empty()) {
            out.push_back('\n');
        }
        out += item;
    }
    return out;
}

// Index of the provider whose `id` matches, or npos. Editing by id rather than by
// array position means a malformed (non-object) entry in `providers[]` can never
// make an edit land on the wrong relay.
inline std::size_t providerIndexById(std::string_view json, std::string_view id) {
    constexpr auto kNone = std::numeric_limits<std::size_t>::max();
    if (id.empty()) {
        return kNone;
    }
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return kNone;
    }
    const Json &target = root.contains("config") && root["config"].is_object() ? root["config"] : root;
    const auto providers = target.find("providers");
    if (providers == target.end() || !providers->is_array()) {
        return kNone;
    }
    for (std::size_t i = 0; i < providers->size(); ++i) {
        if ((*providers)[i].is_object() && detail::text((*providers)[i], "id") == id) {
            return i;
        }
    }
    return kNone;
}

// Replaces one provider's editable fields in the redacted document. The `id`
// stays as it was: it is the key the server matches a stored secret against, so
// renaming the id would orphan the key. Every field the editor does not own is
// left untouched.
inline std::string editProvider(std::string_view json, std::string_view id,
                                const ProviderDraft &edit, std::string &error) {
    error.clear();
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        error = tr({"Not a config document", "不是配置文档"});
        return std::string{json};
    }
    Json out = root;
    Json &target = out.contains("config") ? out["config"] : out;
    auto providers = target.find("providers");
    const std::size_t index = providerIndexById(json, id);
    if (providers == target.end() || !providers->is_array() ||
        index >= providers->size()) {
        error = tr({"No such provider", "没有这个中转站"});
        return std::string{json};
    }
    ProviderDraft wanted = edit;
    wanted.id = detail::text((*providers)[index], "id");
    if (!detail::applyProviderEdit((*providers)[index], wanted, false, error)) {
        return std::string{json};
    }
    return out.dump(2);
}

// Appends one relay. The id must be free: two relays sharing an id would make
// every route that names it ambiguous, and the server rejects the document
// rather than guessing which one was meant.
inline std::string addProvider(std::string_view json, const ProviderDraft &edit, std::string &error) {
    error.clear();
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        error = tr({"Not a config document", "不是配置文档"});
        return std::string{json};
    }
    Json out = root;
    Json &target = out.contains("config") ? out["config"] : out;
    if (!target.contains("providers") || !target["providers"].is_array()) {
        target["providers"] = Json::array();
    }
    for (const auto &entry : target["providers"]) {
        if (detail::text(entry, "id") == edit.id) {
            error = std::format("{} · {}", tr({"That id is already used", "该 id 已被使用"}), edit.id);
            return std::string{json};
        }
    }
    Json entry = Json::object();
    if (!detail::applyProviderEdit(entry, edit, true, error)) {
        return std::string{json};
    }
    target["providers"].push_back(std::move(entry));
    return out.dump(2);
}

// How many route targets a removal would take with it. Counted before the write
// so the window can say what is about to disappear rather than report it after.
struct ProviderImpact {
    int targets = 0;
    std::vector<std::string> routes;
};

inline ProviderImpact providerRemovalImpact(std::string_view json, std::string_view id) {
    ProviderImpact impact;
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return impact;
    }
    const Json &target = root.contains("config") && root["config"].is_object() ? root["config"] : root;
    const auto routes = target.find("routes");
    if (routes == target.end() || !routes->is_array()) {
        return impact;
    }
    for (const auto &route : *routes) {
        const auto targets = route.find("targets");
        if (targets == route.end() || !targets->is_array()) {
            continue;
        }
        int here = 0;
        int total = 0;
        for (const auto &entry : *targets) {
            ++total;
            if (detail::text(entry, "provider") == id) {
                ++here;
            }
        }
        if (here == 0) {
            continue;
        }
        impact.targets += here;
        if (here == total) {
            impact.routes.push_back(detail::text(route, "model"));
        }
    }
    return impact;
}

// Removes one relay and every target that named it. A route left with no
// targets is dropped rather than kept as an empty shell: the server rejects a
// route with no targets, so keeping it would make the whole save fail.
inline std::string removeProvider(std::string_view json, std::string_view id, std::string &error) {
    error.clear();
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        error = tr({"Not a config document", "不是配置文档"});
        return std::string{json};
    }
    Json out = root;
    Json &target = out.contains("config") ? out["config"] : out;
    auto providers = target.find("providers");
    if (providers == target.end() || !providers->is_array()) {
        error = tr({"No relays to remove", "没有可删除的中转站"});
        return std::string{json};
    }
    const auto found = std::ranges::find_if(*providers, [&](const Json &entry) {
        return detail::text(entry, "id") == id;
    });
    if (found == providers->end()) {
        error = tr({"No such provider", "没有这个中转站"});
        return std::string{json};
    }
    providers->erase(found);
    if (auto routes = target.find("routes"); routes != target.end() && routes->is_array()) {
        Json kept = Json::array();
        for (auto &route : *routes) {
            auto targets = route.find("targets");
            if (targets == route.end() || !targets->is_array()) {
                kept.push_back(std::move(route));
                continue;
            }
            Json survivors = Json::array();
            for (auto &entry : *targets) {
                if (detail::text(entry, "provider") != id) {
                    survivors.push_back(std::move(entry));
                }
            }
            if (survivors.empty()) {
                continue;
            }
            route["targets"] = std::move(survivors);
            kept.push_back(std::move(route));
        }
        *routes = std::move(kept);
    }
    return out.dump(2);
}

// One relay's raw entry, for the editor that wants the untouched object rather
// than the parsed struct. Empty when the index is past the end or the entry is
// not an object.
inline Json providerEntryAt(std::string_view json, std::size_t index) {
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return Json::object();
    }
    const Json &target = root.contains("config") && root["config"].is_object() ? root["config"] : root;
    const auto providers = target.find("providers");
    if (providers == target.end() || !providers->is_array() || index >= providers->size() ||
        !(*providers)[index].is_object()) {
        return Json::object();
    }
    return (*providers)[index];
}

// The protocols the dropdown offers: the built-in eight, then whatever the
// installed plugins declare. A plugin protocol is `plugin:<id>`, which is what
// the server stores, so the choice is used verbatim.
inline std::vector<std::string> providerProtocolChoices(const Json &configRoot) {
    std::vector<std::string> out{"openai",    "anthropic", "gemini", "openai_responses",
                                 "azure",     "vertex",    "bedrock", "ollama"};
    for (const auto &protocol : pluginProtocols(configRoot)) {
        if (std::ranges::find(out, protocol) == out.end()) {
            out.push_back(protocol);
        }
    }
    return out;
}

// A free id derived from `base`, for the duplicate action. Two relays sharing an
// id make every route that names it ambiguous, so the copy is renamed on the
// way in rather than refused after a save.
inline std::string uniqueProviderId(const std::vector<Provider> &providers, std::string_view base) {
    const auto taken = [&providers](const std::string &id) {
        return std::ranges::any_of(providers, [&id](const Provider &p) { return p.id == id; });
    };
    for (int suffix = 2;; ++suffix) {
        const std::string candidate = std::format("{}-{}", base, suffix);
        if (!taken(candidate)) {
            return candidate;
        }
    }
}

struct RelaySuggestion {
    std::string id;
    std::string protocol = "openai";
};

inline std::string normalizeRelayUrl(std::string_view input) {
    const auto first = input.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return {};
    }
    std::string url{input.substr(first, input.find_last_not_of(" \t\r\n") - first + 1)};
    if (!url.contains("://")) {
        const auto host = url.substr(0, url.find_first_of(":/"));
        const bool local = host == "localhost" || host == "127.0.0.1" || url.starts_with("[::1]");
        url.insert(0, local ? "http://" : "https://");
    }
    // A copied request endpoint is useful input, while provider config stores its base.
    if (!url.contains('?') && !url.contains('#')) {
        while (url.ends_with('/')) {
            url.pop_back();
        }
        for (const std::string_view endpoint : {"/chat/completions", "/responses", "/messages", "/models"}) {
            if (url.ends_with(endpoint)) {
                url.resize(url.size() - endpoint.size());
                break;
            }
        }
    }
    return url;
}

// Only inspect the authority. Paths and query strings can contain private values.
inline RelaySuggestion suggestRelay(std::string_view url, const std::vector<Provider> &providers) {
    if (!url.starts_with("https://") && !url.starts_with("http://")) {
        return {};
    }
    url.remove_prefix(url.find("://") + 3);
    const auto authority = url.substr(0, url.find_first_of("/?#"));
    if (authority.contains('@')) {
        return {};
    }
    const auto host = authority.starts_with('[')
                          ? lower(authority.substr(1, authority.find(']') - 1))
                          : lower(authority.substr(0, authority.find(':')));
    RelaySuggestion result;
    if (host == "api.anthropic.com") {
        result.protocol = "anthropic";
    } else if (host == "generativelanguage.googleapis.com") {
        result.protocol = "gemini";
    }
    for (char c : host) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            result.id += c;
        } else if (!result.id.empty() && result.id.back() != '-') {
            result.id += '-';
        }
    }
    if (result.id.ends_with('-')) {
        result.id.pop_back();
    }
    if (!result.id.empty() && std::any_of(providers.begin(), providers.end(),
                                          [&result](const Provider &provider) {
                                              return provider.id == result.id;
                                          })) {
        result.id = uniqueProviderId(providers, result.id);
    }
    return result;
}

// One relay's `enabled` flag, flipped in place. The card's switch saves at once,
// so this writes the smallest possible change: every other field of every other
// relay is re-sent exactly as the gateway sent it.
inline std::string setProviderEnabled(std::string_view json, std::string_view id, bool enabled,
                                     std::string &error) {
    error.clear();
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        error = tr({"Not a config document", "不是配置文档"});
        return std::string{json};
    }
    Json out = root;
    Json &target = out.contains("config") ? out["config"] : out;
    auto providers = target.find("providers");
    if (providers == target.end() || !providers->is_array()) {
        error = tr({"No relays to change", "没有可修改的中转站"});
        return std::string{json};
    }
    for (auto &entry : *providers) {
        if (detail::text(entry, "id") == id) {
            entry["enabled"] = enabled;
            return out.dump(2);
        }
    }
    error = tr({"No such provider", "没有这个中转站"});
    return std::string{json};
}

// ── automatic model mapping ─────────────────────────────────────────────────
//
// A port of `web/src/lib/auto-mapping.ts`, kept behaviour-for-behaviour: the two
// consoles must propose the same routes from the same config, or moving between
// them silently rewrites a route table. The rule that matters most is the last
// one — a target always keeps the relay's own model id, even when the route
// name is the normalized public spelling.

struct MappingTarget {
    std::string provider;
    std::string model;
    bool selected = false;
};

struct MappingProposal {
    std::string key;
    std::string model;
    bool selected = true;
    std::vector<MappingTarget> targets;
};

struct MappingPreview {
    std::vector<MappingProposal> proposals;
    std::size_t skipped = 0;
};


namespace detail {

inline bool startsWith(std::string_view text, std::string_view prefix) {
    if (text.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (lower(text[i]) != lower(prefix[i])) {
            return false;
        }
    }
    return true;
}

// `(?:[-_.\d]|$)` after a family name.
inline bool boundary(std::string_view rest) {
    return rest.empty() || rest.front() == '-' || rest.front() == '_' || rest.front() == '.' ||
           std::isdigit(static_cast<unsigned char>(rest.front())) != 0;
}

// `[-_.]` after a family name.
inline bool separator(std::string_view rest) {
    return !rest.empty() && (rest.front() == '-' || rest.front() == '_' || rest.front() == '.');
}

inline bool familyName(std::string_view text) {
    static constexpr std::array<std::string_view, 12> names{
        "chatgpt", "mistral", "mixtral", "codestral", "devstral", "ministral",
        "deepseek", "gemini", "claude", "llama", "qwen", "gpt"};
    for (const auto name : names) {
        if (startsWith(text, name) && boundary(text.substr(name.size()))) {
            return true;
        }
    }
    // `o1`..`o9`, the reasoning models.
    return text.size() >= 2 && lower(text[0]) == 'o' && text[1] >= '1' && text[1] <= '9' &&
           boundary(text.substr(2));
}

struct Identity {
    std::string key;
    std::string name;
    bool prefixed = false;
};


inline std::string normalize(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    bool gap = false;
    for (const char c : text) {
        if (c == '_' || std::isspace(static_cast<unsigned char>(c)) != 0) {
            gap = true;
            continue;
        }
        if (gap && !out.empty()) {
            out.push_back('-');
        }
        gap = false;
        out.push_back(lower(c));
    }
    return out;
}

// One row per (vendor namespace, its own model family, which boundary the
// family name must be followed by). A namespace is stripped ONLY when the rest
// still names that vendor's model: `anthropic/gpt-4o` is a relay's own label and
// stays whole, which is what keeps unrelated models out of one route.
struct Namespace {
    std::string_view prefix;
    std::string_view family;
    bool separator_only;
};

inline constexpr std::array namespaces{
    Namespace{"openai/", "gpt", false},      Namespace{"openai/", "chatgpt", false},
    Namespace{"openai/", "o", false},        Namespace{"anthropic/", "claude", true},
    Namespace{"google/", "gemini", true},     Namespace{"models/", "gemini", true},
    Namespace{"deepseek/", "deepseek", true}, Namespace{"qwen/", "qwen", false},
    Namespace{"meta-llama/", "llama", false}, Namespace{"meta/", "llama", false},
    Namespace{"mistralai/", "mistral", true}, Namespace{"mistralai/", "mixtral", true},
    Namespace{"mistralai/", "codestral", true},
    Namespace{"mistralai/", "devstral", true},
    Namespace{"mistralai/", "ministral", true},
};

inline bool familyFollows(std::string_view rest, std::string_view family, bool separator_only) {
    if (!startsWith(rest, family)) {
        return false;
    }
    const std::string_view tail = rest.substr(family.size());
    if (separator_only) {
        return separator(tail);
    }
    // The `o` prefix covers o1..o9; a bare `o` is not a family.
    if (family == "o") {
        return !tail.empty() && tail.front() >= '1' && tail.front() <= '9' && boundary(tail.substr(1));
    }
    return boundary(tail);
}

inline Identity identity(std::string_view raw) {
    const std::string trimmed = trim(raw);
    std::string text = trimmed;
    for (const auto &entry : namespaces) {
        if (startsWith(text, entry.prefix) &&
            familyFollows(std::string_view{text}.substr(entry.prefix.size()), entry.family,
                          entry.separator_only)) {
            text = std::string{std::string_view{text}.substr(entry.prefix.size())};
            break;
        }
    }

    // Unknown names, path-like identifiers and fine-tunes require an exact
    // match: `ft:gpt-4o:org:x` must never be merged with `gpt-4o`.
    if (!familyName(text) || text.find('/') != std::string::npos ||
        text.find(':') != std::string::npos) {
        return {"exact:" + trimmed, trimmed, false};
    }
    const std::string name = normalize(text);
    std::string key = "known:";
    for (const char c : name) {
        key.push_back(c == '.' ? '-' : c);
    }
    return {key, name, name != normalize(trimmed)};
}

inline bool matchPattern(std::string_view pattern, std::string_view model) {
    if (pattern.find('*') == std::string_view::npos) {
        return pattern == model;
    }
    // `*` is the only metacharacter, so this is a plain backtracking match
    // rather than a regex: patterns are user input and a config file is not a
    // place to compile one.
    std::size_t p = 0;
    std::size_t m = 0;
    std::size_t star = std::string_view::npos;
    std::size_t resume = 0;
    while (m < model.size()) {
        if (p < pattern.size() && (pattern[p] == '*' || pattern[p] == model[m])) {
            if (pattern[p] == '*') {
                star = p++;
                resume = m;
            } else {
                ++p;
                ++m;
            }
        } else if (star != std::string_view::npos) {
            p = star + 1;
            m = ++resume;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') {
        ++p;
    }
    return p == pattern.size();
}

} // namespace detail

inline MappingPreview buildMappingPreview(const std::vector<Provider> &providers,
                                          const std::vector<Route> &routes) {
    struct Group {
        std::string key;
        std::vector<detail::Identity> names;
        std::vector<MappingTarget> targets;
    };
    std::vector<Group> groups;

    // Same priority / descending weight / declaration tie-break as automatic
    // routing, so the order a proposal writes is the order it would be tried.
    std::vector<const Provider *> ordered;
    for (const auto &provider : providers) {
        if (provider.enabled && !provider.id.empty()) {
            ordered.push_back(&provider);
        }
    }
    std::ranges::stable_sort(ordered, [](const Provider *a, const Provider *b) {
        if (a->priority != b->priority) {
            return a->priority < b->priority;
        }
        return a->weight > b->weight;
    });

    for (const Provider *provider : ordered) {
        std::vector<std::string> models = provider->models;
        std::ranges::sort(models);
        models.erase(std::unique(models.begin(), models.end()), models.end());
        for (const auto &model : models) {
            const bool trimmed = !model.empty() && model.front() != ' ' && model.back() != ' ' &&
                                 model.find_first_of(" \t") == std::string::npos;
            if (!trimmed || model.find('*') != std::string::npos) {
                continue;
            }
            const detail::Identity id = detail::identity(model);
            auto group = std::find_if(groups.begin(), groups.end(),
                                      [&id](const Group &candidate) {
                                          return candidate.key == id.key;
                                      });
            if (group == groups.end()) {
                groups.push_back({id.key, {}, {}});
                group = std::prev(groups.end());
            }
            group->names.push_back(id);
            const bool known = std::ranges::any_of(group->targets, [&](const MappingTarget &target) {
                return target.provider == provider->id && target.model == model;
            });
            if (!known) {
                group->targets.push_back({provider->id, model, false});
            }
        }
    }

    std::vector<std::string> existing;
    for (const auto &route : routes) {
        if (route.model.find('*') == std::string::npos) {
            existing.push_back(detail::identity(route.model).key);
        }
    }

    MappingPreview preview;
    for (auto &group : groups) {
        std::ranges::stable_sort(group.names, [](const detail::Identity &a, const detail::Identity &b) {
            if (a.prefixed != b.prefixed) {
                return !a.prefixed;
            }
            const bool a_dotted = a.name.find('.') != std::string::npos;
            const bool b_dotted = b.name.find('.') != std::string::npos;
            if (a_dotted != b_dotted) {
                return a_dotted;
            }
            return a.name < b.name;
        });
        const std::string model = group.names.front().name;
        const bool taken = std::ranges::find(existing, group.key) != existing.end() ||
                           std::ranges::any_of(routes, [&](const Route &route) {
                               if (detail::matchPattern(route.model, model)) {
                                   return true;
                               }
                               return std::ranges::any_of(group.targets, [&](const MappingTarget &target) {
                                   return detail::matchPattern(route.model, target.model);
                               });
                           });
        if (taken) {
            ++preview.skipped;
            continue;
        }
        // One spelling per provider by default: a relay that advertises both
        // `openai/gpt-4o` and `gpt-4o` gets one target, not two fallbacks that
        // reach the same upstream.
        std::vector<std::string> exact;
        for (const auto &target : group.targets) {
            if (target.model == model) {
                exact.push_back(target.provider);
            }
        }
        std::vector<std::string> chosen;
        for (auto &target : group.targets) {
            if (std::ranges::find(chosen, target.provider) != chosen.end()) {
                continue;
            }
            const bool same_provider_exact = std::ranges::find(exact, target.provider) != exact.end();
            if (same_provider_exact && target.model != model) {
                continue;
            }
            target.selected = true;
            chosen.push_back(target.provider);
        }
        preview.proposals.push_back({group.key, model, true, std::move(group.targets)});
    }
    std::ranges::stable_sort(preview.proposals, [](const MappingProposal &a, const MappingProposal &b) {
        return a.model < b.model;
    });
    return preview;
}

// The mapping dialog's search box. A proposal matches when its own route name
// or any of its targets mentions the query: "which relay carries claude" is
// asked with the relay's name as often as with the model's.
inline bool mappingMatches(const MappingProposal &proposal, std::string_view query) {
    if (query.empty()) {
        return true;
    }
    const std::string needle = lower(query);
    if (lower(proposal.model).find(needle) != std::string::npos) {
        return true;
    }
    return std::ranges::any_of(proposal.targets, [&](const MappingTarget &target) {
        return lower(target.provider).find(needle) != std::string::npos ||
               lower(target.model).find(needle) != std::string::npos;
    });
}

inline void selectMappingResults(MappingPreview &preview, std::string_view query, bool selected) {
    for (auto &proposal : preview.proposals) {
        if (mappingMatches(proposal, query)) proposal.selected = selected;
    }
}

// Use the same selected order as mappingRoutes. Several upstream spellings
// from the same relay do not count as redundancy across relays.
struct MappingChain {
    std::string relays;
    bool multiple_relays = false;
};

inline MappingChain mappingChain(const MappingProposal &proposal, bool priority) {
    MappingChain chain;
    std::string_view first;
    for (const auto &hop : proposal.targets) {
        if (!hop.selected) continue;
        if (first.empty()) first = hop.provider;
        else chain.relays += priority ? "  →  " : "  ·  ";
        if (hop.provider != first) chain.multiple_relays = true;
        chain.relays += hop.provider;
    }
    return chain;
}

inline std::vector<Route> mappingRoutes(const std::vector<MappingProposal> &proposals) {
    std::vector<Route> routes;
    for (const auto &proposal : proposals) {
        if (!proposal.selected) {
            continue;
        }
        std::string model = proposal.model;
        while (!model.empty() && std::isspace(static_cast<unsigned char>(model.front())) != 0) {
            model.erase(model.begin());
        }
        while (!model.empty() && std::isspace(static_cast<unsigned char>(model.back())) != 0) {
            model.pop_back();
        }
        Route route;
        route.model = std::move(model);
        route.enabled = true;
        for (const auto &target : proposal.targets) {
            if (target.selected) {
                route.targets.push_back({target.provider, target.model});
            }
        }
        routes.push_back(std::move(route));
    }
    return routes;
}

// Validated before anything is written, including edited names: a half-applied
// mapping is worse than a refused one.
inline std::string mappingIssue(const std::vector<MappingProposal> &proposals,
                                const std::vector<Route> &existing) {
    std::vector<std::string> names;
    for (const auto &route : mappingRoutes(proposals)) {
        if (route.model.empty() || route.model.find('*') != std::string::npos) {
            return tr({"A route name is invalid", "路由名称无效"});
        }
        if (route.targets.empty()) {
            return std::format("{}: {}", tr({"No target selected", "未选择目标"}), route.model);
        }
        const bool duplicate = std::ranges::find(names, route.model) != names.end() ||
                               std::ranges::any_of(existing, [&](const Route &item) {
                                   return detail::matchPattern(item.model, route.model);
                               });
        if (duplicate) {
            return std::format("{}: {}", tr({"Route already exists", "路由已存在"}), route.model);
        }
        names.push_back(route.model);
    }
    return {};
}

inline MappingPreview routesForNewProvider(std::string_view json, const ProviderDraft &draft) {
    Provider provider;
    provider.id = draft.id;
    provider.enabled = draft.enabled;
    provider.models = parseStringList(draft.models);
    const Json parsed = Json::parse(json, nullptr, false);
    const Json *doc = detail::document(parsed);
    return buildMappingPreview({provider},
                               doc != nullptr ? detail::readRoutes(*doc) : std::vector<Route>{});
}

inline std::string applyMapping(std::string_view json, const MappingPreview &preview,
                                std::string &error) {
    error.clear();
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object() || detail::document(root) == nullptr) {
        error = tr({"Not a config document", "不是配置文档"});
        return std::string{json};
    }
    Json out = root;
    Json &target = out.contains("config") ? out["config"] : out;
    Json &routes = target["routes"];
    if (!routes.is_array()) {
        routes = Json::array();
    }
    for (const auto &route : mappingRoutes(preview.proposals)) {
        Json entry = Json::object();
        entry["model"] = route.model;
        entry["enabled"] = route.enabled;
        if (!route.policy.empty()) {
            entry["policy"] = route.policy;
        }
        entry["targets"] = Json::array();
        for (const auto &target_entry : route.targets) {
            Json one = Json::object();
            one["provider"] = target_entry.provider;
            if (!target_entry.model.empty()) {
                one["model"] = target_entry.model;
            }
            entry["targets"].push_back(std::move(one));
        }
        routes.push_back(std::move(entry));
    }
    return out.dump(2);
}

inline std::string addProviderWithRoutes(std::string_view json, const ProviderDraft &draft,
                                         bool create_routes, std::string &error) {
    std::string document = addProvider(json, draft, error);
    if (!error.empty() || !create_routes) {
        return document;
    }
    return applyMapping(document, routesForNewProvider(json, draft), error);
}

// A provider as the editor's initial draft: multi-value fields joined by
// newlines, headers as `Name: value` lines. Round-tripping this back through
// `addProvider`/`editProvider` reproduces the same document.
inline ProviderDraft draftOf(const Provider &provider) {
    ProviderDraft draft;
    draft.id = provider.id;
    draft.name = provider.name;
    draft.base_url = provider.base_url;
    draft.enabled = provider.enabled;
    draft.priority = std::to_string(provider.priority);
    draft.weight = std::to_string(provider.weight);
    draft.protocol = provider.protocol;
    draft.chat_path = provider.chat_path;
    draft.embeddings_path = provider.embeddings_path;
    draft.strip_responses_state = provider.strip_responses_state;
    draft.api_version = provider.api_version;
    draft.region = provider.region;
    draft.project = provider.project;
    draft.credentials_file = provider.credentials_file;
    draft.note = provider.note;
    draft.timeout_sec = std::to_string(provider.timeout_sec);
    draft.connect_timeout_sec = std::to_string(provider.connect_timeout_sec);
    draft.max_concurrent = std::to_string(provider.max_concurrent);
    draft.requests_per_minute = std::to_string(provider.requests_per_minute);
    draft.price_in = std::format("{}", provider.price_in);
    draft.price_out = std::format("{}", provider.price_out);
    draft.supports_stream = provider.supports_stream;
    for (const auto &model : provider.models) {
        draft.models += (draft.models.empty() ? "" : "\n") + model;
    }
    for (const auto &group : provider.groups) {
        draft.groups += (draft.groups.empty() ? "" : "\n") + group;
    }
    for (const auto &header : provider.headers) {
        draft.headers += (draft.headers.empty() ? "" : "\n") + header.name + ": " + header.value;
    }
    for (const auto &price : provider.model_prices) {
        draft.model_prices += (draft.model_prices.empty() ? "" : "\n") +
                              std::format("{}, {}, {}", price.model, price.price_in, price.price_out);
    }
    return draft;
}

// The provider object a draft describes, for probing a relay that has not been
// saved. It goes through the same writer the save path uses, so a probe cannot
// test a field a save would not send.
inline Json providerEntryFromDraft(const ProviderDraft &draft, bool creating, const Json &existing,
                                   std::string &error) {
    Json entry = existing.is_object() ? existing : Json::object();
    if (!detail::applyProviderEdit(entry, draft, creating, error)) {
        return Json{};
    }
    return entry;
}


} // namespace lrdesktop
