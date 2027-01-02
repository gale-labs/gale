// Public model metadata only. Fetch the same document for every lookup and
// resolve the caller's model IDs locally, never against a search endpoint.
module;

#include "lr_http.h"
#include <openssl/pem.h>
#include <openssl/err.h>

module gale.core;

import std;
import nlohmann.json;

#include "lr_tls.h"
#include "lr_http_tls.h"

namespace gale {
namespace {
using json = nlohmann::json;
constexpr std::string_view kCatalogError = "Could not load the models.dev catalog";
constexpr std::size_t kMaxCatalogBytes = 16 * 1024 * 1024;

std::string readCatalog(const std::filesystem::path &path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return {};
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || !size || size > kMaxCatalogBytes) return {};
    std::ifstream file{path, std::ios::binary};
    std::string body(static_cast<std::size_t>(size), '\0');
    if (!file.read(body.data(), static_cast<std::streamsize>(size)) ||
        file.peek() != std::char_traits<char>::eof() || file.bad()) return {};
    return body;
}

std::string downloadCatalog() {
    httplib::Client client{"https://models.dev"};
    if (!client.is_valid()) return {};
    client.set_follow_location(false);
    client.set_connection_timeout(5, 0);
    client.set_read_timeout(10, 0);
    client.set_write_timeout(5, 0);
    client.set_max_timeout(std::chrono::seconds(15));
    client.set_payload_max_length(kMaxCatalogBytes);
    if (const auto bundle = resolveCaBundle(); !bundle.empty()) detail::applyCaBundle(client, bundle);
    client.enable_server_certificate_verification(true);
    client.enable_server_hostname_verification(true);
    const auto proxy = resolveUpstreamProxy();
    if (!proxy.warning.empty()) return {};
    if (proxy.enabled) {
        client.set_proxy(proxy.host, proxy.port);
        if (!proxy.username.empty()) client.set_proxy_basic_auth(proxy.username, proxy.password);
        client.set_no_proxy(resolveNoProxyList());
    }

    // Bound the decoded bytes too, including chunked or compressed responses.
    std::string body;
    const httplib::Headers headers{{"Accept", "application/json"}, {"User-Agent", std::string{kUserAgent}}};
    const auto result = client.Get("/api.json", headers,
        [](const httplib::Response &res) { return res.status == 200; },
        [&](const char *data, std::size_t length) {
            if (length > kMaxCatalogBytes - body.size()) return false;
            body.append(data, length);
            return true;
        });
    if (!result || result->status != 200) return {};
    return body;
}

const json &field(const json &object, const char *key) {
    static const json missing = nullptr;
    const auto it = object.find(key);
    return it == object.end() ? missing : *it;
}

std::optional<int> tokenLimit(const json &value) {
    // Positive JSON integers are unsigned. Check before narrowing: a large
    // unsigned integer must not wrap into a plausible token count.
    if (!value.is_number_unsigned()) return std::nullopt;
    const auto count = value.get<std::uint64_t>();
    if (!count || count > 100'000'000) return std::nullopt;
    return static_cast<int>(count);
}

std::optional<double> price(const json &value) {
    if (!value.is_number()) return std::nullopt;
    const auto amount = value.get<double>();
    if (!std::isfinite(amount) || amount < 0 || amount > 1'000'000) return std::nullopt;
    return amount;
}

std::vector<std::string> modalities(const json &values) {
    std::vector<std::string> out;
    if (!values.is_array() || values.size() > 32) return out;
    for (const auto &value : values) {
        if (!value.is_string()) continue;
        const auto &s = value.get_ref<const std::string &>();
        if (s != "text" && s != "image" && s != "audio" && s != "video" && s != "pdf") continue;
        if (std::ranges::find(out, s) == out.end()) out.push_back(s);
    }
    return out;
}

bool plainText(std::string_view text, std::string_view punctuation) {
    bool has_alnum = false;
    for (const char c : text) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            has_alnum = true;
        } else if (!punctuation.contains(c)) {
            return false;
        }
    }
    return has_alnum;
}

bool validEntry(const std::string &key, const json &entry) {
    if (!entry.is_object() || key.size() > 256 || !plainText(key, "-._/:@~+")) return false;
    const auto id = entry.find("id");
    return id == entry.end() || (id->is_string() && *id == key);
}

std::optional<CatalogModel> metadata(const json &entry) {
    CatalogModel model;
    // Client configuration readers can interpolate strings like {env:...}
    // and {file:...}. Only copy plain display labels, never arbitrary config.
    if (const auto &name = field(entry, "name"); name.is_string()) {
        const auto &text = name.get_ref<const std::string &>();
        if (text.size() <= 128 && plainText(text, " -._/:@+()[],")) model.name = text;
    }
    const auto &limit = field(entry, "limit");
    model.context = tokenLimit(field(limit, "context"));
    model.output = tokenLimit(field(limit, "output"));
    if (model.context && model.output && *model.output > *model.context) model.output.reset();
    if (const auto &v = field(entry, "reasoning"); v.is_boolean()) model.reasoning = v.get<bool>();
    if (const auto &v = field(entry, "tool_call"); v.is_boolean()) model.tool_call = v.get<bool>();
    const auto &modes = field(entry, "modalities");
    model.inputs = modalities(field(modes, "input"));
    model.outputs = modalities(field(modes, "output"));
    const auto &cost = field(entry, "cost");
    model.price_in = price(field(cost, "input"));
    model.price_out = price(field(cost, "output"));
    model.cache_read = price(field(cost, "cache_read"));
    model.cache_write = price(field(cost, "cache_write"));
    if (model.name.empty() && !model.context && !model.output && !model.reasoning && !model.tool_call &&
        model.inputs.empty() && model.outputs.empty() && !model.price_in && !model.price_out &&
        !model.cache_read && !model.cache_write) return std::nullopt;
    return model;
}

// Family selects a provider, not a model. In particular a dated ID must
// still exist there verbatim; never remove suffixes, fold case or match globs.
std::string_view nativeProvider(std::string_view id) {
    if (id.contains('/')) return {};
    static constexpr std::pair<std::string_view, std::string_view> families[] = {
        {"gpt-", "openai"}, {"chatgpt-", "openai"}, {"text-embedding-", "openai"},
        {"o1", "openai"}, {"o3", "openai"}, {"o4", "openai"}, {"codex-", "openai"},
        {"claude-", "anthropic"}, {"gemini-", "google"}, {"gemma-", "google"},
        {"deepseek-", "deepseek"}, {"grok-", "xai"}, {"qwen", "alibaba"},
        {"kimi-", "moonshotai"}, {"moonshot-", "moonshotai"}, {"glm-", "zhipuai"},
        {"minimax-", "minimax"}, {"mimo-", "xiaomi"}, {"step-", "stepfun"},
        {"mistral-", "mistral"}, {"codestral-", "mistral"}, {"devstral-", "mistral"},
        {"command-", "cohere"}, {"sonar", "perplexity"}, {"llama-", "meta"},
    };
    const auto lower = toLower(id);
    for (auto [prefix, provider] : families) {
        if (lower.starts_with(prefix)) return provider;
    }
    return {};
}

struct CatalogIndex {
    ModelCatalog qualified;
    // Plain model key -> provider/model, or empty if several providers list
    // that exact key. A model key can itself include slashes (OpenRouter).
    std::unordered_map<std::string, std::string> unique;

    ModelCatalog match(const std::vector<std::string> &ids) const {
        ModelCatalog result;
        for (const auto &id : ids) {
            auto found = qualified.find(id);
            if (found == qualified.end()) {
                const auto key = unique.find(id);
                if (key == unique.end()) continue;
                if (!key->second.empty()) found = qualified.find(key->second);
                else if (const auto provider = nativeProvider(id); !provider.empty()) {
                    found = qualified.find(std::format("{}/{}", provider, id));
                }
            }
            if (found != qualified.end()) result.try_emplace(id, found->second);
        }
        return result;
    }
};

CatalogIndex parseCatalog(std::string_view body) {
    if (body.empty() || body.contains('\0')) return {};
    const auto root = json::parse(body, nullptr, false);
    if (!root.is_object()) return {};
    CatalogIndex index;
    for (auto provider = root.begin(); provider != root.end(); ++provider) {
        if (!validEntry(provider.key(), *provider) || provider.key().contains('/')) continue;
        const auto &models = field(*provider, "models");
        if (!models.is_object()) continue;
        for (auto model = models.begin(); model != models.end(); ++model) {
            if (!validEntry(model.key(), *model)) continue;
            auto info = metadata(*model);
            if (!info) continue;
            if (index.qualified.size() >= 50'000) return {};
            auto key = provider.key() + '/' + model.key();
            const auto [it, inserted] = index.unique.try_emplace(model.key(), key);
            if (!inserted) it->second.clear();
            index.qualified.emplace(std::move(key), std::move(*info));
        }
    }
    return index;
}
} // namespace

std::expected<ModelCatalog, std::string_view> lookupModelsDev(const std::vector<std::string> &ids) {
    if (ids.empty()) return ModelCatalog{};
    try {
        // A file override is authoritative even on failure. Never use cached
        // live metadata here, or retain a file's contents for future lookups.
        if (const char *path = std::getenv("GALE_MODELS_DEV_FILE"); path && *path) {
            const auto index = parseCatalog(readCatalog(pathFromUtf8(path)));
            if (index.qualified.empty()) return std::unexpected(kCatalogError);
            return index.match(ids);
        }

        using Clock = std::chrono::steady_clock;
        static std::mutex mutex;
        static Clock::time_point expires;
        static CatalogIndex cached;
        std::scoped_lock lock{mutex};
        if (cached.qualified.empty() || Clock::now() >= expires) {
            auto index = parseCatalog(downloadCatalog());
            if (index.qualified.empty()) return std::unexpected(kCatalogError);
            cached = std::move(index);
            expires = Clock::now() + std::chrono::hours(1);
        }
        return cached.match(ids);
    } catch (const std::exception &) {
        return std::unexpected(kCatalogError);
    }
}
} // namespace gale
