module;

#include <archive.h>
#include <archive_entry.h>
#include <openssl/evp.h>
#include <openssl/sha.h>

module gale.core;
import std;
import nlohmann.json;

#include "lr_dump.h"
#include "lr_js_plugins.h"

namespace gale {
namespace {
namespace fs = std::filesystem;
using json = nlohmann::json;

constexpr std::size_t kMaxFile = 512 * 1024;
constexpr std::size_t kMaxPackage = 4 * 1024 * 1024;
constexpr std::size_t kMaxFiles = 128;
constexpr std::string_view kInvalidFiles = "Invalid plugin package files or size";
using Sources = std::map<std::string, std::string, std::less<>>;
struct Installed {
    std::string id;
    json settings;
};

bool scriptPath(std::string_view path) { return path.ends_with(".js") || path.ends_with(".mjs"); }

bool packageFile(std::string_view path) {
    return scriptPath(path) || path == "package.json" || path == detail::kPluginManifestFile;
}

bool portablePath(std::string_view path) {
    if (path.empty() || path.size() > 512 || !isValidUtf8(path)) return false;
    int depth = 0;
    for (const auto &part : path | std::views::split('/')) {
        const std::string_view name{part.begin(), part.end()};
        if (++depth > 9 || name.empty() || name.size() > 128 || name.ends_with('.') || name.ends_with(' ') ||
            name.find_first_of("\\:<>\"|?*") != std::string_view::npos ||
            std::ranges::any_of(name, [](unsigned char c) { return c < 0x20 || c == 0x7f; })) return false;
        const auto stem = toLower(name.substr(0, name.find('.')));
        if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" ||
            (stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) &&
             stem.back() >= '0' && stem.back() <= '9')) return false;
    }
    return true;
}

constexpr auto kBadArchive = "Invalid or oversized plugin archive";
constexpr auto kBadSource = "Use a public npm package name or an HTTPS GitHub repository URL";
constexpr auto kDownloadFailed = "Cannot download plugin from the selected source";
constexpr std::string_view kGitHub = "https://github.com/";
constexpr std::string_view kNpm = "registry.npmjs.org";
constexpr std::size_t kMaxGitHubArchive = 32 * 1024 * 1024;

std::expected<Sources, std::string> archiveSources(std::string_view bytes, bool tar,
                                                   std::string_view subdir = {},
                                                   std::size_t max_bytes = kMaxPluginArchive) {
    if (bytes.empty() || bytes.size() > max_bytes ||
        (tar && !bytes.starts_with("\x1f\x8b"))) return std::unexpected(kBadArchive);
    const std::unique_ptr<archive, decltype(&archive_read_free)> reader{archive_read_new(), archive_read_free};
    auto *a = reader.get();
    if (!a || (tar ? archive_read_support_filter_gzip(a) : archive_read_support_filter_none(a)) != ARCHIVE_OK ||
        (tar ? archive_read_support_format_tar(a) : archive_read_support_format_zip_seekable(a)) != ARCHIVE_OK ||
        archive_read_open_memory(a, bytes.data(), bytes.size()) != ARCHIVE_OK) return std::unexpected(kBadArchive);

    // Never extract to disk. Only permitted UTF-8 plugin files reach installPackage.
    constexpr std::size_t kMaxExpanded = 64 * 1024 * 1024;
    std::size_t expanded = 0, entries = 0;
    Sources candidates;
    std::string prefix;
    bool single_root = subdir.empty();
    archive_entry *entry = nullptr;
    int status;
    while ((status = archive_read_next_header(a, &entry)) == ARCHIVE_OK) {
        const auto type = archive_entry_filetype(entry);
        const auto *name = archive_entry_pathname_utf8(entry);
        if (!name) name = archive_entry_pathname(entry);
        if (!name || ++entries > 4096) return std::unexpected(kBadArchive);
        std::string_view path{name};
        if (type == AE_IFDIR && path.ends_with('/')) path.remove_suffix(1);
        if (!subdir.empty()) {
            const auto slash = path.find('/');
            if (slash != std::string_view::npos) path.remove_prefix(slash + 1);
            if (slash == std::string_view::npos || !path.starts_with(subdir) ||
                path.size() == subdir.size() || path[subdir.size()] != '/') {
                // A GitHub ZIP is seekable. Ignore sibling packages without inflating them.
                if (archive_read_data_skip(a) != ARCHIVE_OK) return std::unexpected(kBadArchive);
                continue;
            }
            path.remove_prefix(subdir.size() + 1);
        }
        if (!portablePath(path) || archive_entry_is_encrypted(entry) ||
            archive_entry_symlink(entry) || archive_entry_hardlink(entry)) return std::unexpected(kBadArchive);
        if (type == AE_IFDIR) continue;
        if (type != AE_IFREG) return std::unexpected(kBadArchive);

        const auto slash = path.rfind('/');
        const auto base = slash == std::string_view::npos ? path : path.substr(slash + 1);
        const bool keep = packageFile(base) && !path.starts_with("__MACOSX/") &&
            !path.starts_with("node_modules/") && path.find("/node_modules/") == std::string_view::npos;
        std::string content;
        std::array<char, 8192> buffer;
        for (;;) {
            const auto n = archive_read_data(a, buffer.data(), buffer.size());
            if (n == 0) break;
            if (n < 0 || static_cast<std::size_t>(n) > kMaxExpanded - expanded) return std::unexpected(kBadArchive);
            expanded += static_cast<std::size_t>(n);
            if (keep) content.append(buffer.data(), static_cast<std::size_t>(n));
        }
        if (!keep) continue;
        const auto first = path.find('/');
        const auto top = path.substr(0, first);
        if (candidates.empty()) prefix = top;
        if (first == std::string_view::npos || top != prefix) single_root = false;
        if (!candidates.emplace(path, std::move(content)).second) return std::unexpected(kBadArchive);
    }
    if (status != ARCHIVE_EOF || candidates.empty()) return std::unexpected(kBadArchive);
    Sources files;
    std::size_t bytes_kept = 0;
    for (auto &[path, content] : candidates) {
        const auto relative = std::string_view{path}.substr(single_root ? prefix.size() + 1 : 0);
        if (!packageFile(relative)) continue;
        if (content.size() > kMaxFile || !isValidUtf8(content) || files.size() >= kMaxFiles ||
            (bytes_kept += content.size()) > kMaxPackage) return std::unexpected(std::string{kInvalidFiles});
        files.emplace(relative, std::move(content));
    }
    return files;
}

bool sourceToken(std::string_view text, bool uppercase = false, bool plus = false) {
    return !text.empty() && text.front() != '.' && text.size() <= 214 &&
           std::ranges::all_of(text, [=](unsigned char c) {
               return (c >= 'a' && c <= 'z') || (uppercase && c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || (plus && c == '+');
           });
}

struct RemoteSource {
    bool github;
    std::string name, selector, basename, subdir;
};

std::optional<RemoteSource> parseRemote(std::string_view source) {
    if (source.starts_with(kGitHub)) {
        source.remove_prefix(kGitHub.size());
        const auto hash = source.find('#');
        auto repo = source.substr(0, hash);
        auto ref = hash == std::string_view::npos ? "HEAD" : source.substr(hash + 1);
        if (repo.ends_with('/')) repo.remove_suffix(1);
        const auto slash = repo.find('/');
        if (slash == std::string_view::npos || !sourceToken(repo.substr(0, slash), true)) return std::nullopt;
        std::string_view subdir;
        if (const auto tree = repo.find("/tree/", slash + 1); tree != std::string_view::npos) {
            const auto tail = repo.substr(tree + 6);
            const auto sep = tail.find('/');
            if (hash != std::string_view::npos || sep == std::string_view::npos) return std::nullopt;
            ref = tail.substr(0, sep);
            subdir = tail.substr(sep + 1);
            if (!portablePath(subdir) || subdir.find_first_of("%?#") != std::string_view::npos) return std::nullopt;
            repo = repo.substr(0, tree);
        }
        if (repo.ends_with(".git")) repo.remove_suffix(4);
        const auto basename = subdir.empty() ? repo.substr(slash + 1) : subdir.substr(subdir.rfind('/') + 1);
        if (!sourceToken(repo.substr(slash + 1), true) || !sourceToken(ref, true)) return std::nullopt;
        return RemoteSource{true, std::string{repo}, std::string{ref}, std::string{basename}, std::string{subdir}};
    }
    if (source.starts_with("npm:")) source.remove_prefix(4);
    const auto at = source.find('@', 1);
    const auto name = source.substr(0, at);
    const auto version = at == std::string_view::npos ? "latest" : source.substr(at + 1);
    auto basename = name;
    if (name.starts_with('@')) {
        const auto slash = name.find('/');
        if (slash == std::string_view::npos || !sourceToken(name.substr(1, slash - 1))) return std::nullopt;
        basename = name.substr(slash + 1);
    }
    if (name.size() > 214 || !sourceToken(basename) || !sourceToken(version, true, true)) return std::nullopt;
    return RemoteSource{false, std::string{name}, std::string{version}, std::string{basename}, {}};
}

bool checkNpmDigest(const json &dist, std::string_view bytes) {
    if (const auto digest = dist.find("integrity"); digest != dist.end()) {
        std::array<unsigned char, SHA512_DIGEST_LENGTH> hash{};
        std::array<unsigned char, 89> base64{};
        SHA512(reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size(), hash.data());
        const auto size = EVP_EncodeBlock(base64.data(), hash.data(), hash.size());
        return *digest == "sha512-" + std::string{reinterpret_cast<const char *>(base64.data()), static_cast<std::size_t>(size)};
    }
    std::array<unsigned char, SHA_DIGEST_LENGTH> hash{};
    SHA1(reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size(), hash.data());
    constexpr std::string_view hex = "0123456789abcdef";
    std::string digest;
    for (const auto b : hash) {
        digest += hex[b >> 4];
        digest += hex[b & 15];
    }
    return dist.contains("shasum") && dist["shasum"] == digest;
}

struct RemotePackage {
    Sources files;
    std::string id;
};

std::expected<RemotePackage, std::string> remotePackage(std::string_view input) {
    if (input.size() > 512) return std::unexpected(kBadSource);
    const auto source = parseRemote(trim(input));
    if (!source) return std::unexpected(kBadSource);
    std::optional<std::string> bytes;
    if (source->github) {
        bytes = detail::downloadPluginArchive("codeload.github.com", "/" + source->name + "/zip/" + source->selector,
                                              kMaxGitHubArchive);
    } else {
        auto escaped = source->name;
        if (const auto slash = escaped.find('/'); slash != std::string::npos) escaped.replace(slash, 1, "%2F");
        const auto metadata = detail::downloadPluginArchive(kNpm, "/" + escaped + "/" + source->selector, 2 * 1024 * 1024);
        if (!metadata) return std::unexpected(kDownloadFailed);
        const auto doc = json::parse(*metadata, nullptr, false);
        if (!doc.is_object() || !doc.contains("name") || doc["name"] != source->name ||
            !doc.contains("version") || !doc["version"].is_string() ||
            !doc.contains("dist") || !doc["dist"].is_object()) return std::unexpected(kDownloadFailed);
        const auto &version = doc["version"].get_ref<const std::string &>();
        const auto &dist = doc["dist"];
        if (!sourceToken(version, true, true)) return std::unexpected(kDownloadFailed);
        const auto path = "/" + source->name + "/-/" + source->basename + "-" + version + ".tgz";
        if (!dist.contains("tarball") || dist["tarball"] != "https://" + std::string{kNpm} + path) {
            return std::unexpected(kDownloadFailed);
        }
        bytes = detail::downloadPluginArchive(kNpm, path, kMaxPluginArchive);
        if (bytes && !checkNpmDigest(dist, *bytes)) return std::unexpected("Plugin package integrity check failed");
    }
    if (!bytes) return std::unexpected(kDownloadFailed);
    auto files = archiveSources(*bytes, !source->github, source->subdir,
                                source->github ? kMaxGitHubArchive : kMaxPluginArchive);
    if (!files) return std::unexpected(files.error());
    auto id = toLower(source->basename);
    std::ranges::replace(id, '.', '-');
    return RemotePackage{std::move(*files), std::move(id)};
}

std::expected<Installed, std::string> installPackage(const fs::path &directory, const Sources &files,
                                                     std::string id, std::string_view folder) {
    if (directory.empty()) return std::unexpected("Plugin installation requires a config path");
    std::size_t bytes = 0;
    std::set<std::string, std::less<>> paths;
    if (files.empty() || files.size() > kMaxFiles) return std::unexpected(std::string{kInvalidFiles});
    for (const auto &[path, source] : files) {
        if (!portablePath(path) || !packageFile(path) || source.size() > kMaxFile || !isValidUtf8(source) ||
            (bytes += source.size()) > kMaxPackage || !paths.insert(toLower(path)).second) {
            return std::unexpected(std::string{kInvalidFiles});
        }
    }

    json doc = json::object();
    std::string entry;
    // The manifest the package ships as `gale.json`.
    auto local = files.find(detail::kPluginManifestFile);
    if (local != files.end()) {
        doc = json::parse(local->second, nullptr, false);
        if (!doc.is_object()) return std::unexpected("Invalid plugin settings");
        const auto api = detail::pluginApiVersion(doc);
        if (!api) return std::unexpected(api.error());
        if (auto value = doc.find("entry"); value != doc.end() && value->is_string()) entry = value->get<std::string>();
    } else if (const auto pkg = files.find("package.json"); pkg != files.end()) {
        const auto manifest = json::parse(pkg->second, nullptr, false);
        if (!manifest.is_object()) return std::unexpected("Invalid plugin settings");
        if (const auto magpie = manifest.find("magpie"); magpie != manifest.end() && magpie->is_object()) {
            for (const auto *key : {"middleware", "gateway"}) {
                if (auto value = magpie->find(key); value != magpie->end() && value->is_string()) {
                    entry = value->get<std::string>();
                    break;
                }
            }
        }
    } else if (files.size() == 1 && scriptPath(files.begin()->first)) {
        entry = files.begin()->first;
    }
    if (entry.empty()) return std::unexpected("Plugin package has no JavaScript entry");
    while (entry.starts_with("./")) entry.erase(0, 2);
    const auto script = files.find(entry);
    if (!scriptPath(entry) || !portablePath(entry) || script == files.end() || script->second.empty()) {
        return std::unexpected("Invalid plugin entry point");
    }
    if (id.empty()) {
        id = doc.contains("providers") && !folder.empty() ? std::string{folder} : pathToUtf8(pathFromUtf8(entry).stem());
        for (const std::string_view suffix : {".middleware", ".gateway"}) {
            if (id.ends_with(suffix)) id.resize(id.size() - suffix.size());
        }
    }
    if (!detail::isPluginProtocolName(id) || id.size() > 45 || !portablePath(id)) {
        return std::unexpected("Invalid plugin id; use lowercase letters, digits, underscores and hyphens");
    }
    const auto ui = detail::pluginUi(doc, id);
    if (!ui) return std::unexpected(ui.error());
    const auto oauth = detail::pluginOAuth(doc, id);
    if (!oauth) return std::unexpected(oauth.error());
    if (ui->contains("actions") && !oauth->has_value()) return std::unexpected("Plugin actions require OAuth");
    if (const auto options = doc.find("options"); options != doc.end() &&
        (!options->is_object() || !detail::validPluginOptions(*ui, *options))) {
        return std::unexpected("Plugin options do not match the declared fields");
    }
    doc["entry"] = entry;
    doc["enabled"] = false;
    const auto manifest = dumpJson(doc, 2) + '\n';
    if (manifest.size() > kMaxFile) return std::unexpected("Plugin settings are too large");

    std::error_code ec;
    fs::create_directories(directory, ec);
    if (ec) return std::unexpected("Cannot create plugin directory");
    // Publish only a complete package, with its disabled manifest in place.
    const auto staging = directory / (".install-" + hexId(8));
    if (!fs::create_directory(staging, ec)) return std::unexpected("Cannot reserve plugin installation directory");
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code error; fs::remove_all(path, error); }
    } cleanup{staging};
    const auto target = directory / pathFromUtf8(id);
    if (fs::exists(fs::symlink_status(target, ec))) return std::unexpected("Plugin is already installed");
    if (ec && ec != std::errc::no_such_file_or_directory) return std::unexpected("Cannot read plugin directory");
    std::size_t count = 0;
    for (fs::directory_iterator it{directory, ec}, end; !ec && it != end; it.increment(ec)) {
        const auto name = pathToUtf8(it->path().filename());
        if (detail::isPluginProtocolName(name) && name.size() <= 45 &&
            fs::is_directory(it->symlink_status(ec)) &&
            fs::is_regular_file(detail::pluginManifestPath(it->path()), ec)) ++count;
        if (ec == std::errc::no_such_file_or_directory) ec.clear();
    }
    if (ec) return std::unexpected("Cannot read plugin directory");
    if (count >= 16) return std::unexpected("Plugin install limit reached");
    const auto write = [&](const fs::path &path, std::string_view contents) {
        fs::create_directories(path.parent_path(), ec);
        if (ec || fs::exists(path, ec) || ec) return false;
        std::ofstream file(path, std::ios::binary);
        file.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        file.close();
        return static_cast<bool>(file);
    };
    for (const auto &[path, source] : files) {
        if (scriptPath(path) && !write(staging / pathFromUtf8(path), source)) return std::unexpected("Cannot copy plugin package");
    }
    if (!write(staging / detail::kPluginManifestFile, manifest)) return std::unexpected("Cannot save plugin settings");
    fs::rename(staging, target, ec);
    if (ec) {
        if (fs::exists(fs::symlink_status(target, ec))) return std::unexpected("Plugin is already installed");
        return std::unexpected("Cannot install plugin");
    }
    cleanup.path.clear();
    return Installed{std::move(id), std::move(doc)};
}
} // namespace

bool isRemotePluginSource(std::string_view source) {
    return source.contains("://") || source.starts_with("npm:") ||
           (!scriptPath(source) && !toLower(source).ends_with(".zip") && parseRemote(source).has_value());
}

std::expected<std::vector<std::pair<std::string, std::string>>, std::string>
readPluginZip(std::span<const std::byte> zip) {
    if (zip.empty()) return std::unexpected(kBadArchive);
    auto files = archiveSources({reinterpret_cast<const char *>(zip.data()), zip.size()}, false);
    if (!files) return std::unexpected(files.error());
    std::vector<std::pair<std::string, std::string>> out;
    for (auto &[path, contents] : *files) out.emplace_back(path, std::move(contents));
    return out;
}

std::expected<std::string, std::string> installRemotePlugin(const fs::path &config_path,
                                                           std::string_view source, std::string id) {
    if (config_path.empty()) return std::unexpected("Plugin installation requires a config path");
    auto package = remotePackage(source);
    if (!package) return std::unexpected(package.error());
    if (id.empty()) id = std::move(package->id);
    auto installed = installPackage(config_path.parent_path() / "plugins", package->files, std::move(id), {});
    if (!installed) return std::unexpected(installed.error());
    return std::move(installed->id);
}

std::expected<std::string, std::string> installLocalPlugin(const fs::path &config_path,
                                                          const fs::path &source, std::string id) {
    std::error_code ec;
    const auto status = fs::symlink_status(source, ec);
    if (config_path.empty() || ec) return std::unexpected("Cannot read plugin package");
    Sources files;
    std::size_t bytes = 0;
    const auto read = [&](const fs::path &path, std::string name) {
        if (files.size() >= kMaxFiles) return false;
        const auto size = fs::file_size(path, ec);
        if (ec || size > kMaxFile || (bytes += size) > kMaxPackage) return false;
        std::ifstream in(path, std::ios::binary);
        std::string text(static_cast<std::size_t>(size), '\0');
        if (!in.read(text.data(), static_cast<std::streamsize>(text.size())) || in.peek() != std::char_traits<char>::eof()) return false;
        return files.emplace(std::move(name), std::move(text)).second;
    };
    auto folder = pathToUtf8(source.filename());
    if (fs::is_regular_file(status) && toLower(folder).ends_with(".zip")) {
        const auto size = fs::file_size(source, ec);
        if (ec || size > kMaxPluginArchive) return std::unexpected(kBadArchive);
        std::ifstream in(source, std::ios::binary);
        std::string data(static_cast<std::size_t>(size), '\0');
        if (!in.read(data.data(), static_cast<std::streamsize>(data.size())) ||
            in.peek() != std::char_traits<char>::eof()) return std::unexpected(kBadArchive);
        auto archived = archiveSources(data, false);
        if (!archived) return std::unexpected(archived.error());
        files = std::move(*archived);
        folder.resize(folder.size() - 4);
    } else if (fs::is_directory(status)) {
        for (fs::recursive_directory_iterator it{source, ec}, end; !ec && it != end; it.increment(ec)) {
            const auto &path = it->path();
            const auto entry = it->symlink_status(ec);
            if (ec) break;
            if (fs::is_directory(entry)) {
                if (path.filename() == "node_modules" || path.filename() == ".git" || it.depth() >= 8) it.disable_recursion_pending();
            } else if (fs::is_regular_file(entry)) {
                auto name = pathToUtf8(path.lexically_relative(source));
                std::ranges::replace(name, '\\', '/');
                if (packageFile(name) && !read(path, std::move(name))) return std::unexpected(std::string{kInvalidFiles});
            }
        }
        if (ec) return std::unexpected("Cannot read plugin package");
    } else if (!fs::is_regular_file(status) || !read(source, pathToUtf8(source.filename()))) {
        return std::unexpected(std::string{kInvalidFiles});
    }
    auto installed = installPackage(config_path.parent_path() / "plugins", files, std::move(id), folder);
    if (!installed) return std::unexpected(installed.error());
    return std::move(installed->id);
}

std::expected<std::string, std::string> detail::JsPlugins::install(const json &upload) {
    const auto files = upload.find("files");
    const auto id = upload.find("id");
    const auto folder = upload.find("folder");
    const auto source = upload.find("source");
    if ((id != upload.end() && !id->is_string()) || (folder != upload.end() && !folder->is_string())) {
        return std::unexpected(std::string{kInvalidFiles});
    }
    auto wanted = upload.value("id", "");
    Sources sources;
    if (source != upload.end()) {
        if (files != upload.end() || folder != upload.end() || !source->is_string() ||
            source->get_ref<const std::string &>().size() > 512) return std::unexpected(kBadSource);
        auto package = remotePackage(source->get_ref<const std::string &>());
        if (!package) return std::unexpected(package.error());
        if (wanted.empty()) wanted = std::move(package->id);
        sources = std::move(package->files);
    } else {
        if (files == upload.end() || !files->is_array() || files->size() > kMaxFiles) {
            return std::unexpected(std::string{kInvalidFiles});
        }
        for (const auto &file : *files) {
            const auto path = file.find("path");
            const auto contents = file.find("source");
            if (path == file.end() || contents == file.end() || !path->is_string() || !contents->is_string() ||
                !sources.emplace(path->get<std::string>(), contents->get<std::string>()).second) {
                return std::unexpected(std::string{kInvalidFiles});
            }
        }
    }
    std::scoped_lock lock{reload_mutex_};
    auto installed = installPackage(directory_, sources, std::move(wanted), upload.value("folder", ""));
    if (!installed) return std::unexpected(installed.error());
    const auto &settings = installed->settings;
    const auto options = settings.find("options");
    auto plugin = std::make_shared<JsPlugin>(installed->id, options != settings.end() && options->is_object() ? *options : json::object());
    if (auto api = pluginApiVersion(settings)) plugin->api_version = *api;
    if (auto ui = pluginUi(settings, installed->id)) plugin->ui = std::move(*ui);
    plugin->declares_provider = (settings.contains("provider") && settings["provider"] == true) || settings.contains("providers");
    {
        std::scoped_lock publish{mutex_};
        std::erase_if(plugins_, [&](const auto &p) { return p->id == installed->id; });
        plugins_.push_back(std::move(plugin));
        std::ranges::sort(plugins_, {}, [](const auto &p) { return p->id; });
    }
    return std::move(installed->id);
}
} // namespace gale
