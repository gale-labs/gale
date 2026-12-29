#include <archive.h>
#include <archive_entry.h>

#include "lr_test_check.h"

import gale.core;
import nlohmann.json;


namespace {
using Files = std::initializer_list<std::pair<const char *, std::string_view>>;
using Bytes = std::vector<std::byte>;

Bytes zip(Files files, const char *link = nullptr) {
    const std::unique_ptr<archive, decltype(&archive_write_free)> writer{archive_write_new(), archive_write_free};
    auto *a = writer.get();
    Bytes bytes(1024 * 1024);
    std::size_t used = 0;
    if (!a || archive_write_set_format_zip(a) != ARCHIVE_OK ||
        archive_write_open_memory(a, bytes.data(), bytes.size(), &used) != ARCHIVE_OK) return {};
    for (const auto &[path, content] : files) {
        const std::unique_ptr<archive_entry, decltype(&archive_entry_free)> entry{archive_entry_new(), archive_entry_free};
        archive_entry_set_pathname(entry.get(), path);
        archive_entry_set_filetype(entry.get(), link ? AE_IFLNK : AE_IFREG);
        archive_entry_set_perm(entry.get(), 0644);
        archive_entry_set_size(entry.get(), link ? 0 : content.size());
        if (link) archive_entry_set_symlink(entry.get(), link);
        if (archive_write_header(a, entry.get()) != ARCHIVE_OK ||
            (!link && archive_write_data(a, content.data(), content.size()) != static_cast<long long>(content.size()))) {
            return {};
        }
    }
    if (archive_write_close(a) != ARCHIVE_OK) return {};
    bytes.resize(used);
    return bytes;
}
} // namespace

int main() {
    namespace fs = std::filesystem;
    LR_GROUP("ZIP installs a wrapped package without executing or enabling it");
    struct Temp {
        fs::path dir = fs::temp_directory_path() / ("gale-plugin-source-" + gale::hexId(8));
        ~Temp() { std::error_code ec; fs::remove_all(dir, ec); }
    } temp;
    fs::create_directory(temp.dir);
    const auto config = temp.dir / "config.json";
    const auto source = temp.dir / "plugin.zip";
    const auto archive = zip({
        {"fixture/gale.json", R"({"entry":"src/index.mjs","enabled":true})"},
        {"fixture/src/index.mjs", "throw 'must not run during install';"},
        {"fixture/README.md", "not installed"},
    });
    LR_CHECK_MSG(!archive.empty(), "built a ZIP fixture");
    std::ofstream(source, std::ios::binary).write(reinterpret_cast<const char *>(archive.data()), archive.size());
    const auto installed = gale::installLocalPlugin(config, source, "zip-demo");
    LR_CHECK_MSG(installed && *installed == "zip-demo", installed ? *installed : installed.error());
    const auto root = temp.dir / "plugins" / "zip-demo";
    std::ifstream settings(root / "gale.json");
    const auto manifest = nlohmann::json::parse(settings, nullptr, false);
    LR_CHECK_MSG(manifest.is_object() && manifest.value("enabled", true) == false, manifest.dump());
    LR_CHECK_MSG(fs::is_regular_file(root / "src/index.mjs"), "nested entry is kept");
    LR_CHECK_MSG(!fs::exists(root / "README.md"), "only plugin files are installed");
    LR_CHECK_MSG(!gale::installLocalPlugin(config, source, "zip-demo"), "duplicate ID is rejected");

    LR_GROUP("an encode result may add headers, but never a credential");
    {
        const auto headers = [](const nlohmann::json &doc) { return gale::pluginRequestHeaders(doc.dump()); };
        const auto ok = headers({{"path", "/x"},
            {"headers", {{"Accept", "application/json, text/event-stream"},
                          {"X-Session-ID", "deadbeef"}, {"X-Conversation-Request-ID", "a1b2"}}}});
        LR_CHECK_MSG(ok && ok->size() == 3, ok ? "size " + std::to_string(ok->size()) : ok.error());
        if (ok) LR_CHECK_MSG((*ok).at("X-Session-ID") == "deadbeef", "header value lost");
        const auto absent = headers({{"path", "/x"}});
        LR_CHECK_MSG(absent && absent->empty(), "a missing headers key is not empty");
        const auto empty = headers({{"headers", nlohmann::json::object()}});
        LR_CHECK_MSG(empty && empty->empty(), "an empty headers object is not empty");
        // Credentials and transport framing belong to the operator's config.
        for (const auto *name : {"Authorization", "authorization", "X-Api-Key", "api-key", "Cookie",
                                 "X-Goog-Api-Key", "X-Amz-Security-Token", "X-Forwarded-For",
                                 "Host", "Content-Length", "Transfer-Encoding", "X-Refresh-Token"}) {
            LR_CHECK_MSG(!headers({{"headers", {{name, "x"}}}}), std::string{"credential header accepted: "} + name);
        }
        // Secret references cannot sneak across JS headers.
        LR_CHECK_MSG(!headers({{"headers", {{"X-Session-ID", "${OPENAI_API_KEY}"}}}}),
                     "secret reference accepted in plugin headers");
        LR_CHECK_MSG(!headers({{"headers", {{"X-Session-ID", "$OPENAI_API_KEY"}}}}),
                     "bare env secret reference accepted in plugin headers");
        // A newline would smuggle a second header past the transport.
        LR_CHECK_MSG(!headers({{"headers", {{"X-Ok", "a\r\nX-Evil: 1"}}}}), "header injection accepted");
        LR_CHECK_MSG(!headers({{"headers", {{"Bad Name", "x"}}}}), "invalid header name accepted");
        LR_CHECK_MSG(!headers({{"headers", {{"X-Ok", 1}}}}), "non-string header value accepted");
        LR_CHECK_MSG(!headers({{"headers", nlohmann::json::array()}}), "array headers accepted");
        auto many = nlohmann::json::object();
        for (int i = 0; i < 40; ++i) many["X-H" + std::to_string(i)] = "v";
        LR_CHECK_MSG(!headers({{"headers", many}}), "unbounded header count accepted");
        LR_CHECK_MSG(!gale::pluginRequestHeaders("not json"), "a non-JSON encode result was accepted");
    }

    LR_GROUP("unsafe archives and non-registry URLs are refused");
    for (const auto &bad : {zip({{"../outside.mjs", "export default {}"}}),
                           zip({{"index.mjs", {}}}, "../outside.mjs"),
                           zip({{"index.mjs", std::string(512 * 1024 + 1, 'a')}})}) {
        LR_CHECK_MSG(!bad.empty(), "built a ZIP rejection fixture");
        LR_CHECK_MSG(!gale::readPluginZip(bad), "unsafe ZIP was not accepted");
    }
    LR_CHECK_MSG(!gale::readPluginZip(std::span{archive}.first(archive.size() / 2)), "truncated ZIP was not accepted");
    for (const auto source_name : {"https://github.com.evil.invalid/a/b", "http://github.com/a/b",
                                   "https://github.com/a/b#../private", "npm:@scope/%2fprivate",
                                   "https://github.com/a/b/tree/main/../secret", "/etc/passwd"}) {
        const auto denied = gale::installRemotePlugin(config, source_name);
        LR_CHECK_MSG(!denied && denied.error().starts_with("Use a public"), source_name);
    }
    return LR_SUMMARY("test_plugin_sources");
}
