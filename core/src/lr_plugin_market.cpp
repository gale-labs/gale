module;

#include <openssl/sha.h>

module gale.core;

import std;
import nlohmann.json;

#include "lr_dump.h"
#include "lr_js_plugins.h"
#include "lr_plugin_login.h"

namespace gale::detail {
namespace {
using json = nlohmann::json;
namespace fs = std::filesystem;

constexpr std::string_view kDefaultIndexUrl =
    "https://raw.githubusercontent.com/gale-labs/gale-plugins/dist/index.json";
constexpr std::string_view kDefaultTaggedUrl =
    "https://raw.githubusercontent.com/gale-labs/gale-plugins/dist/tagged.json";
constexpr std::string_view kDefaultDistBase =
    "https://raw.githubusercontent.com/gale-labs/gale-plugins/dist/";
constexpr auto kCatalogTtl = std::chrono::minutes(10);
constexpr std::size_t kMaxIndexBytes = 2 * 1024 * 1024;
constexpr std::size_t kMaxPluginFileBytes = 512 * 1024;

std::string sha256(std::string_view text) {
    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
    if (!SHA256(reinterpret_cast<const unsigned char *>(text.data()), text.size(), digest.data())) return {};
    constexpr std::string_view hex = "0123456789abcdef";
    std::string result;
    result.reserve(digest.size() * 2);
    for (const auto byte : digest) {
        result += hex[byte >> 4];
        result += hex[byte & 0xf];
    }
    return result;
}

bool hex64(std::string_view text) {
    return text.size() == 64 && std::ranges::all_of(text, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

std::string envOr(std::string_view name, std::string_view fallback) {
    const char *raw = std::getenv(std::string{name}.c_str());
    return raw != nullptr ? trim(raw) : std::string{fallback};
}

std::string distBase() {
    std::string base = envOr("GALE_PLUGIN_DIST_BASE", kDefaultDistBase);
    if (!base.ends_with('/')) base.push_back('/');
    return base;
}

// One `packages.<id>` object, normalized. Unknown fields are ignored so a newer
// index does not become an outage; anything that would be unsafe to install
// (a traversing dist_path, a missing digest) drops the entry instead.
std::optional<json> normalizeEntry(std::string_view key, const json &raw) {
    if (!raw.is_object()) return std::nullopt;
    const auto id = raw.find("id");
    if (id == raw.end() || !id->is_string() || id->get_ref<const std::string &>() != key ||
        !isPluginProtocolName(key)) return std::nullopt;
    const auto kind = raw.find("kind");
    if (kind == raw.end() || !kind->is_string() ||
        (kind->get_ref<const std::string &>() != "provider" &&
         kind->get_ref<const std::string &>() != "middleware")) return std::nullopt;
    const auto version = raw.find("version");
    if (version == raw.end() || !version->is_string()) return std::nullopt;
    const auto files = raw.find("files");
    if (files == raw.end() || !files->is_array() || files->empty() || files->size() > 32) return std::nullopt;
    auto normalizedFiles = json::array();
    for (const auto &file : *files) {
        if (!file.is_object()) return std::nullopt;
        const auto path = file.find("path");
        const auto digest = file.find("sha256");
        if (path == file.end() || !path->is_string() || digest == file.end() || !digest->is_string() ||
            !hex64(digest->get_ref<const std::string &>())) return std::nullopt;
        const auto &relative = path->get_ref<const std::string &>();
        if (relative.empty() || relative.size() > 512 || relative.starts_with('/') ||
            relative.find("..") != std::string::npos || relative.find('\\') != std::string::npos) {
            return std::nullopt;
        }
        json item{{"path", relative}, {"sha256", digest->get<std::string>()}};
        if (const auto dist = file.find("dist_path"); dist != file.end()) {
            if (!dist->is_string() || !validMarketDistPath(dist->get_ref<const std::string &>())) {
                return std::nullopt;
            }
            item["url"] = distBase() + dist->get<std::string>();
        } else if (const auto url = file.find("url"); url != file.end()) {
            if (!url->is_string()) return std::nullopt;
            item["url"] = *url;
        } else {
            return std::nullopt;
        }
        normalizedFiles.push_back(std::move(item));
    }
    auto summary = json::object();
    if (const auto value = raw.find("summary"); value != raw.end() && value->is_object()) {
        for (const auto *key : {"en", "zh"}) {
            if (const auto text = value->find(key); text != value->end() && text->is_string()) {
                summary[key] = *text;
            }
        }
    }
    return json{{"id", key},
                {"name", raw.value("name", key)},
                {"kind", *kind},
                {"version", *version},
                {"source", raw.value("source", "gale-plugins")},
                {"official", raw.value("official", false)},
                {"url", raw.value("url", "")},
                {"summary", std::move(summary)},
                {"files", std::move(normalizedFiles)}};
}

// Parses index.json (`{version:1, packages:{...}}`) or tagged.json
// (`{version:1, plugins:[...]}`). A wrong version is a hard failure: silently
// reading a future schema is how a field gets misinterpreted.
std::expected<json, std::string> parseCatalogDocument(std::string_view body, bool tagged) {
    const json doc = json::parse(body, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) return std::unexpected("Invalid plugin index");
    if (doc.value("version", 0) != 1) return std::unexpected("Unsupported plugin index version");
    auto entries = json::array();
    const auto append = [&entries](std::string_view key, const json &raw) {
        if (auto entry = normalizeEntry(key, raw)) entries.push_back(std::move(*entry));
    };
    if (tagged) {
        const auto list = doc.find("plugins");
        if (list == doc.end() || !list->is_array()) return std::unexpected("Invalid plugin index");
        for (const auto &raw : *list) {
            const auto id = raw.is_object() ? raw.find("id") : raw.end();
            if (id != raw.end() && id->is_string()) append(id->get_ref<const std::string &>(), raw);
        }
    } else {
        const auto packages = doc.find("packages");
        if (packages == doc.end() || !packages->is_object()) return std::unexpected("Invalid plugin index");
        for (auto it = packages->begin(); it != packages->end(); ++it) append(it.key(), it.value());
    }
    return entries;
}

struct CatalogCache {
    std::mutex mutex;
    json entries = json::array();
    bool offline = true;
    std::chrono::steady_clock::time_point checked{};
};

CatalogCache &catalogCache() {
    static CatalogCache cache;
    return cache;
}

std::optional<json> fetchCatalog(bool china_mirror) {
    const auto index = envOr("GALE_PLUGIN_INDEX_URL", kDefaultIndexUrl);
    const auto body = downloadMarketUrl(index, china_mirror, kMaxIndexBytes);
    if (!body) return std::nullopt;
    auto entries = parseCatalogDocument(*body, false);
    if (!entries) return std::nullopt;

    std::set<std::string, std::less<>> seen;
    for (const auto &entry : *entries) seen.insert(entry["id"].get<std::string>());
    const auto tagged = envOr("GALE_PLUGIN_TAGGED_URL", kDefaultTaggedUrl);
    if (auto tagged_body = downloadMarketUrl(tagged, china_mirror, kMaxIndexBytes)) {
        if (auto parsed = parseCatalogDocument(*tagged_body, true)) {
            for (auto &entry : *parsed) {
                if (seen.insert(entry["id"].get<std::string>()).second) entries->push_back(std::move(entry));
            }
        }
    }
    return std::move(*entries);
}

// Stages `files` ({path, url, sha256}) inside `parent` and returns the staging
// directory. Every byte is hashed before it is written, so a tampered mirror
// leaves nothing behind.
std::expected<fs::path, std::string> stageFiles(const fs::path &parent, const json &files,
                                                bool china_mirror) {
    std::error_code ec;
    fs::create_directories(parent, ec);
    if (ec) return std::unexpected("Cannot create plugin directory");
    const auto staging = parent / (".stage-" + hexId(8));
    if (!fs::create_directory(staging, ec)) return std::unexpected("Cannot create plugin directory");
    const auto cleanup = [&staging] {
        std::error_code ignored;
        fs::remove_all(staging, ignored);
    };
    for (const auto &file : files) {
        const auto url = file.find("url");
        const auto path = file.find("path");
        const auto digest = file.find("sha256");
        if (url == file.end() || path == file.end() || digest == file.end()) {
            cleanup();
            return std::unexpected("Marketplace plugin integrity check failed");
        }
        auto body = downloadMarketUrl(url->get_ref<const std::string &>(), china_mirror, kMaxPluginFileBytes);
        if (!body) {
            cleanup();
            return std::unexpected(body.error());
        }
        if (sha256(*body) != digest->get<std::string>()) {
            cleanup();
            return std::unexpected("Marketplace plugin integrity check failed");
        }
        auto target = staging / pathFromUtf8(path->get<std::string>());
        fs::create_directories(target.parent_path(), ec);
        std::ofstream out(target, std::ios::binary);
        out.write(body->data(), static_cast<std::streamsize>(body->size()));
        out.close();
        if (ec || !out) {
            cleanup();
            return std::unexpected("Cannot copy plugin package");
        }
    }
    return staging;
}

} // namespace

bool validMarketDistPath(std::string_view path) {
    // ^files/[A-Za-z0-9._-]+/[A-Za-z0-9._-]+$ — and no component that is a
    // directory alias, which the character class alone would let through.
    auto parts = path | std::views::split('/');
    std::vector<std::string_view> segments;
    for (const auto &part : parts) segments.emplace_back(part.begin(), part.end());
    if (segments.size() != 3 || segments[0] != "files") return false;
    for (const auto segment : std::span{segments}.subspan(1)) {
        if (segment.empty() || segment == "." || segment == "..") return false;
        for (const char c : segment) {
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '.' || c == '_' || c == '-')) return false;
        }
    }
    return true;
}

std::filesystem::path pluginManifestPath(const std::filesystem::path &dir) {
    return dir.empty() ? std::filesystem::path{} : dir / kPluginManifestFile;
}

namespace {
json readPluginManifest(const fs::path &dir) {
    std::error_code ec;
    const auto path = pluginManifestPath(dir);
    if (dir.empty() || !fs::is_regular_file(path, ec) || ec) return json::object();
    std::ifstream in(path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (text.size() > 512 * 1024) return json::object();
    auto doc = json::parse(text, nullptr, false);
    return doc.is_object() ? doc : json::object();
}
} // namespace

json readPluginMeta(const fs::path &dir) {
    std::error_code ec;
    if (dir.empty()) return json::object();
    const auto path = dir / kPluginMetaFile;
    if (!fs::is_regular_file(path, ec) || ec) return json::object();
    const auto size = fs::file_size(path, ec);
    if (ec || size > 64 * 1024) return json::object();
    std::ifstream in(path, std::ios::binary);
    std::string text(static_cast<std::size_t>(size), '\0');
    if (!in.read(text.data(), static_cast<std::streamsize>(text.size()))) return json::object();
    auto doc = json::parse(text, nullptr, false);
    return doc.is_object() ? doc : json::object();
}

bool writePluginMeta(const fs::path &dir, const json &meta) {
    if (dir.empty()) return false;
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) return false;
    const auto path = dir / kPluginMetaFile;
    const auto text = dumpJson(meta, 2);
    if (text.size() > 64 * 1024) return false;
    auto temp = path;
    temp += ".tmp-" + hexId(6);
    {
        std::ofstream file(temp, std::ios::binary);
        file << text << '\n';
        file.close();
        if (!file) return false;
    }
    fs::rename(temp, path, ec);
    if (ec) {
        fs::remove(temp, ec);
        return false;
    }
    return true;
}

bool pluginAutoUpdateEffective(const json &meta) {
    if (meta.value("pinned", false) || meta.value("enabled", true) == false) return false;
    const auto mode = meta.value("auto_update", "");
    if (mode == "off") return false;
    if (mode == "on") return true;
    return meta.value("official", false) || meta.value("source", "") == "gale";
}

json pluginMarketCatalog(bool china_mirror, bool force_refresh) {
    auto &cache = catalogCache();
    const auto started = std::chrono::steady_clock::now();
    {
        std::scoped_lock lock{cache.mutex};
        if (!force_refresh && cache.checked != std::chrono::steady_clock::time_point{} &&
            started - cache.checked < kCatalogTtl) {
            return {{"entries", cache.entries}, {"offline", cache.offline}};
        }
    }
    // Do not block readers behind a network fetch or overwrite a newer result.
    auto entries = fetchCatalog(china_mirror);
    std::scoped_lock lock{cache.mutex};
    if (started >= cache.checked) {
        cache.checked = started;
        cache.offline = !entries.has_value();
        if (entries) cache.entries = std::move(*entries);
    }
    return {{"entries", cache.entries}, {"offline", cache.offline}};
}

json pluginMarketEntry(std::string_view id, bool china_mirror, bool force_refresh) {
    const auto catalog = pluginMarketCatalog(china_mirror, force_refresh);
    for (const auto &entry : catalog["entries"]) {
        if (entry.value("id", "") == id) return entry;
    }
    return json{};
}

std::expected<std::string, std::string> JsPlugins::installFromMarket(std::string_view id, bool china_mirror) {
    if (std::ranges::any_of(snapshot(), [id](const auto &p) { return p->id == id; })) {
        return std::unexpected("Plugin is already installed");
    }
    const auto entry = pluginMarketEntry(id, china_mirror);
    if (!entry.is_object()) return std::unexpected("Unknown marketplace plugin");
    // Verify the registry's advertised bytes before installing disabled.
    auto files = json::array();
    for (const auto &file : entry["files"]) {
        const auto &relative = file["path"].get_ref<const std::string &>();
        if (!validMarketDistPath("files/" + entry["id"].get<std::string>() + "/" + relative)) {
            return std::unexpected("Invalid marketplace plugin path");
        }
        auto body = downloadMarketUrl(file["url"].get_ref<const std::string &>(), china_mirror, kMaxPluginFileBytes);
        if (!body) return std::unexpected(body.error());
        if (sha256(*body) != file["sha256"].get<std::string>()) {
            return std::unexpected("Marketplace plugin integrity check failed");
        }
        files.push_back({{"path", relative}, {"source", std::move(*body)}});
    }
    auto installed = install({{"id", id}, {"files", std::move(files)}});
    if (!installed) return installed;
    writePluginMeta(pluginDirectory(directory_, *installed),
                    {{"source", entry.value("source", "")},
                     {"official", entry.value("official", false)},
                     {"version", entry.value("version", "")},
                     {"auto_update", ""},
                     {"pinned", false},
                     {"latest_version", entry.value("version", "")},
                     {"update_available", false}});
    return installed;
}

std::expected<void, std::string> JsPlugins::updatePlugin(std::string_view id, bool china_mirror) {
    std::scoped_lock lock{reload_mutex_};
    const auto installed_now = snapshot();
    if (std::ranges::none_of(installed_now, [id](const auto &p) { return p->id == id; })) {
        return std::unexpected("Unknown plugin");
    }
    const auto dir = pluginDirectory(directory_, id);
    std::error_code ec;
    if (dir.empty() || !fs::is_directory(fs::symlink_status(dir, ec)) || ec) {
        return std::unexpected("Unknown plugin");
    }
    const auto entry = pluginMarketEntry(id, china_mirror);
    if (!entry.is_object() || !entry.contains("files") || !entry["files"].is_array() || entry["files"].empty()) {
        return std::unexpected("No downloadable update for this plugin");
    }
    auto staged = stageFiles(directory_, entry["files"], china_mirror);
    if (!staged) return std::unexpected(staged.error());
    struct Cleanup {
        fs::path path;
        ~Cleanup() { if (!path.empty()) { std::error_code ignored; fs::remove_all(path, ignored); } }
    } cleanup{*staged};

    // The new manifest decides the files; the operator's settings survive it.
    const auto fresh = [&]() -> json {
        const auto path = pluginManifestPath(*staged);
        if (!fs::is_regular_file(path, ec) || ec) return json::object();
        std::ifstream in(path, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        auto doc = json::parse(text, nullptr, false);
        return doc.is_object() ? doc : json::object();
    }();
    if (!fresh.empty() && !fresh.contains("entry")) return std::unexpected("Invalid plugin package");
    const auto previous = readPluginManifest(dir);
    auto merged = fresh.empty() ? previous : fresh;
    if (!merged.is_object()) return std::unexpected("Cannot read plugin settings");
    if (const auto api = pluginApiVersion(merged); !api) return std::unexpected(api.error());
    for (const auto *key : {"enabled", "options", "login", "ui", "providers"}) {
        if (previous.contains(key)) merged[key] = previous[key];
    }
    if (!fresh.empty() && !merged.contains("entry") && previous.contains("entry")) {
        merged["entry"] = previous["entry"];
    }
    const auto manifest = dumpJson(merged, 2) + '\n';
    {
        std::ofstream out(*staged / kPluginManifestFile, std::ios::binary);
        out << manifest;
        out.close();
        if (!out) return std::unexpected("Cannot save plugin settings");
    }
    // The meta file lives beside the manifest and would go with the old
    // directory, so it is carried across explicitly.
    auto meta = readPluginMeta(dir);
    // Swap whole directories so a reload never sees a half-written plugin.
    const auto trash = directory_ / (".old-" + hexId(8));
    fs::rename(dir, trash, ec);
    if (ec) return std::unexpected("Cannot update plugin");
    fs::rename(*staged, dir, ec);
    if (ec) {
        std::error_code ignored;
        fs::rename(trash, dir, ignored);
        return std::unexpected("Cannot update plugin");
    }
    cleanup.path.clear();
    fs::remove_all(trash, ec);
    meta["source"] = entry.value("source", meta.value("source", ""));
    meta["official"] = entry.value("official", false);
    meta["version"] = entry.value("version", "");
    meta["latest_version"] = entry.value("version", "");
    meta["update_available"] = false;
    if (!meta.contains("auto_update")) meta["auto_update"] = "";
    if (!meta.contains("pinned")) meta["pinned"] = false;
    if (!writePluginMeta(dir, meta)) {
        return std::unexpected("Cannot save plugin metadata");
    }
    reloadLocked();
    return {};
}

json JsPlugins::checkPluginUpdates(bool china_mirror, bool apply_auto_updates) {
    auto checked = json::array();
    auto updated = json::array();
    auto errors = json::array();
    for (const auto &plugin : snapshot()) {
        const auto dir = pluginDirectory(directory_, plugin->id);
        auto meta = readPluginMeta(dir);
        const auto entry = pluginMarketEntry(plugin->id, china_mirror);
        if (!entry.is_object()) continue;
        const auto latest = entry.value("version", "");
        const auto current = meta.value("version", "");
        const bool available = !latest.empty() && (current.empty() || compareVersions(latest, current) > 0);
        meta["latest_version"] = latest;
        meta["update_available"] = available;
        if (!meta.contains("source")) meta["source"] = entry.value("source", "");
        if (!meta.contains("official")) meta["official"] = entry.value("official", false);
        meta["enabled"] = plugin->enabled;
        writePluginMeta(dir, meta);
        checked.push_back({{"id", plugin->id}, {"version", current}, {"latest_version", latest},
                           {"update_available", available}});
        if (available && apply_auto_updates && pluginAutoUpdateEffective(meta)) {
            if (auto done = updatePlugin(plugin->id, china_mirror)) {
                updated.push_back(plugin->id);
            } else {
                errors.push_back({{"id", plugin->id}, {"error", done.error()}});
            }
        }
    }
    return {{"checked", std::move(checked)}, {"updated", std::move(updated)},
            {"errors", std::move(errors)}};
}
} // namespace gale::detail
