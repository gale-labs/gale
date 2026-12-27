#include <CLI/CLI.hpp>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include "cli_context.hpp"
#include "cli_ui.hpp"

import gale.core;
import nlohmann.json;
import tomlplusplus;

#include "cli_core.hpp"
#include "cli_json.hpp"

namespace lrcli {
namespace {

namespace fs = std::filesystem;
using gale::i18n::tr;
using json = nlohmann::json;

std::optional<fs::path> envPath(const char *name) {
    const char *value = std::getenv(name);
    if (value && *value) return gale::pathFromUtf8(value);
    return std::nullopt;
}

fs::path defaultHarnessPath(std::string_view client) {
    const auto home = envPath("HOME").or_else([] { return envPath("USERPROFILE"); });
    if (client == "pi") {
        if (const auto agent = envPath("PI_CODING_AGENT_DIR")) return *agent / "models.json";
        if (home) return *home / ".pi" / "agent" / "models.json";
    } else if (client == "codex") {
        if (const auto dir = envPath("CODEX_HOME")) return *dir / "config.toml";
        if (home) return *home / ".codex" / "config.toml";
    } else if (client == "claude") {
        if (const auto dir = envPath("CLAUDE_CONFIG_DIR")) return *dir / "settings.json";
        if (home) return *home / ".claude" / "settings.json";
    } else {
        if (const auto path = envPath("OPENCODE_CONFIG")) return *path;
        auto config = envPath("XDG_CONFIG_HOME");
        if (!config && home) config = *home / ".config";
        if (config) {
            const auto base = *config / "opencode";
            std::error_code error;
            if (fs::exists(base / "opencode.jsonc", error)) return base / "opencode.jsonc";
            return base / "opencode.json";
        }
    }
    return {};
}

json &objectField(json &parent, const char *key) {
    if (!parent.contains(key)) parent[key] = json::object();
    auto &value = parent.at(key);
    if (!value.is_object()) throw std::runtime_error("shape");
    return value;
}

// The JSON parser supports comments but not JSONC's trailing commas.
// Ignore strings and comments when identifying commas before a closing token.
std::string normalizeJsonc(std::string_view source) {
    std::string result{source};
    std::size_t previous = std::string::npos;
    bool trailing_comma_candidate = false;
    for (std::size_t i = 0; i < source.size(); ++i) {
        const char ch = source[i];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') continue;
        if (ch == '/' && i + 1 < source.size()) {
            if (source[i + 1] == '/') {
                i = source.find_first_of("\r\n", i + 2);
                if (i == std::string::npos) break;
                continue;
            }
            if (source[i + 1] == '*') {
                i = source.find("*/", i + 2);
                if (i == std::string::npos) break;
                ++i;
                continue;
            }
        }
        if (ch == '"') {
            while (++i < source.size()) {
                if (source[i] == '"') break;
                if (source[i] == '\\') ++i;
            }
            if (i >= source.size()) break;
        } else if ((ch == ']' || ch == '}') && trailing_comma_candidate) {
            result[previous] = ' ';
        }
        trailing_comma_candidate = ch == ',' && previous != std::string::npos &&
            std::string_view{"{[,:"}.find(source[previous]) == std::string_view::npos;
        previous = i;
    }
    return result;
}

std::string mergeJson(std::string_view client, std::string_view original, const std::string &url,
                      const std::string &model, bool authenticated, bool legacy_opencode) {
    auto doc = original.empty() ? json::object() : client == "opencode"
        ? json::parse(normalizeJsonc(original), nullptr, false, true)
        : json::parse(original, nullptr, false);
    if (!doc.is_object()) throw std::runtime_error("shape");
    const auto existing = doc;
    if (client == "claude") {
        auto &env = objectField(doc, "env");
        env["ANTHROPIC_BASE_URL"] = url;
        env["ANTHROPIC_MODEL"] = model;
        env["ANTHROPIC_DEFAULT_HAIKU_MODEL"] = model;
        env["ANTHROPIC_DEFAULT_SONNET_MODEL"] = model;
        env["ANTHROPIC_DEFAULT_OPUS_MODEL"] = model;
        env["CLAUDE_CODE_ENABLE_GATEWAY_MODEL_DISCOVERY"] = "1";
        if (!authenticated && !env.contains("ANTHROPIC_AUTH_TOKEN") && !env.contains("ANTHROPIC_API_KEY"))
            env["ANTHROPIC_AUTH_TOKEN"] = "gale-local";
        else if (authenticated && env.contains("ANTHROPIC_AUTH_TOKEN") &&
                 env["ANTHROPIC_AUTH_TOKEN"] == "gale-local")
            env.erase("ANTHROPIC_AUTH_TOKEN");
    } else if (client == "pi") {
        auto &provider = objectField(objectField(doc, "providers"), "gale");
        provider["baseUrl"] = url + "/v1";
        provider["api"] = "openai-completions";
        provider["apiKey"] = authenticated ? "$GALE_API_KEY" : "gale-local";
        if (!provider.contains("models")) provider["models"] = json::array();
        auto &models = provider.at("models");
        if (!models.is_array()) throw std::runtime_error("shape");
        if (std::ranges::none_of(models, [&](const json &entry) {
            return entry.is_object() && entry.contains("id") && entry["id"] == model;
        })) {
            models.push_back({{"type", "chat"}, {"id", model}, {"name", model},
                {"reasoning", false}, {"input", {"text"}}, {"contextWindow", 32000}, {"maxTokens", 4096},
                {"cost", {{"input", 0}, {"output", 0}, {"cacheRead", 0}, {"cacheWrite", 0}}}});
        }
    } else {
        const bool legacy = legacy_opencode || (doc.contains("provider") && !doc.contains("providers"));
        auto &provider = objectField(objectField(doc, legacy ? "provider" : "providers"), "gale");
        if (!provider.contains("name")) provider["name"] = "Gale";
        auto &model_config = objectField(objectField(provider, "models"), model.c_str());
        if (!model_config.contains("name")) model_config["name"] = model;
        if (legacy) {
            provider["npm"] = "@ai-sdk/openai-compatible";
            auto &options = objectField(provider, "options");
            options["baseURL"] = url + "/v1";
            options["apiKey"] = authenticated ? "{env:GALE_API_KEY}" : "gale-local";
        } else {
            provider["package"] = "@opencode/ai/providers/openai-compatible";
            auto &settings = objectField(provider, "settings");
            settings["baseURL"] = url + "/v1";
            if (authenticated) {
                provider["env"] = {"GALE_API_KEY"};
                settings.erase("apiKey");
            } else {
                provider.erase("env");
                settings["apiKey"] = "gale-local";
            }
        }
    }
    if (existing == doc) return std::string{original};
    return dumpJson(doc, 2) + '\n';
}

std::string mergeCodex(std::string_view original, const std::string &url,
                       const std::string &model, bool authenticated) {
    auto doc = toml::parse(original);
    if (!doc.contains("model_providers")) doc.insert("model_providers", toml::table{});
    auto *providers = doc["model_providers"].as_table();
    if (!providers) throw std::runtime_error("shape");
    if (!providers->contains("gale")) providers->insert("gale", toml::table{});
    auto *provider = (*providers)["gale"].as_table();
    if (!provider) throw std::runtime_error("shape");
    provider->insert_or_assign("name", "Gale");
    provider->insert_or_assign("base_url", url + "/v1");
    provider->insert_or_assign("wire_api", "responses");
    provider->insert_or_assign("requires_openai_auth", false);
    if (authenticated) provider->insert_or_assign("env_key", "GALE_API_KEY");
    else provider->erase("env_key");
    doc.insert_or_assign("model_provider", "gale");
    doc.insert_or_assign("model", model);
    std::ostringstream out;
    out << doc << '\n';
    return out.str();
}

struct HarnessOptions {
    std::string model;
    std::string file;
    bool dry_run = false;
    bool legacy_opencode = false;
};

struct SavedConfig {
    bool changed = false;
    fs::path backup;
};

std::expected<SavedConfig, std::string_view> saveHarnessFile(
    const fs::path &path, const std::string &before, const std::string &after, bool exists) {
    if (exists && before == after) return SavedConfig{};
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    if (error) return std::unexpected("Could not write the harness configuration");
    auto stage = path;
    stage += ".gale-tmp-" + gale::hexId(8);
    if (!fs::create_directory(stage, error))
        return std::unexpected("Could not write the harness configuration");
    struct Cleanup {
        fs::path path;
        ~Cleanup() {
            std::error_code error;
            fs::remove_all(path, error);
        }
    } cleanup{stage};
#ifndef _WIN32
    fs::permissions(stage, fs::perms::owner_all, error);
    if (error) return std::unexpected("Could not write the harness configuration");
#endif
    const auto pending = stage / "config";
    std::ofstream out{pending, std::ios::binary};
    out.write(after.data(), static_cast<std::streamsize>(after.size()));
    out.close();
    if (!out) return std::unexpected("Could not write the harness configuration");
#ifndef _WIN32
    fs::permissions(pending, fs::perms::owner_read | fs::perms::owner_write, error);
    if (error) return std::unexpected("Could not write the harness configuration");
#endif
    fs::path backup;
    if (exists) {
        std::ifstream current{path, std::ios::binary};
        const std::string actual{std::istreambuf_iterator<char>{current}, {}};
        if (!current || actual != before)
            return std::unexpected("The harness configuration changed while it was being read");
        backup = path;
        backup += ".gale-backup-" + gale::hexId(6);
        const auto snapshot = stage / "backup";
        std::ofstream copy{snapshot, std::ios::binary};
        copy.write(before.data(), static_cast<std::streamsize>(before.size()));
        copy.close();
        if (!copy) return std::unexpected("Could not back up the harness configuration");
#ifndef _WIN32
        fs::permissions(snapshot, fs::perms::owner_read | fs::perms::owner_write, error);
        if (error) return std::unexpected("Could not back up the harness configuration");
#endif
        fs::rename(snapshot, backup, error);
        if (error) return std::unexpected("Could not back up the harness configuration");
    } else {
        // A hard link publishes a new file atomically without replacing a file
        // created by the harness since our initial existence check.
        fs::create_hard_link(pending, path, error);
        if (error) return std::unexpected("Could not write the harness configuration");
        return SavedConfig{.changed = true};
    }
    fs::rename(pending, path, error);
    if (error) return std::unexpected("Could not replace the harness configuration");
    return SavedConfig{.changed = true, .backup = std::move(backup)};
}

void configureHarness(Context &ctx, std::string_view client, const HarnessOptions &options) {
    const auto fail = [&](std::string_view message) {
        printError(std::string{tr(message)});
        ctx.exitCode = kExitConfig;
    };
    if (gale::trim(options.model).empty() || options.model.contains('*') ||
        std::ranges::any_of(options.model, [](unsigned char ch) { return ch < 0x20 || ch == 0x7f; })) {
        fail("Choose a concrete Gale model ID");
        return;
    }
    const auto store = loadStore(ctx);
    if (!store) {
        ctx.exitCode = kExitConfig;
        return;
    }
    const auto url = gale::runningServerBaseUrl(store->config().server, store->path());
    if (!url) {
        fail("Could not find the Gale endpoint. Start Gale first.");
        return;
    }
    auto path = options.file.empty() ? defaultHarnessPath(client) : gale::pathFromUtf8(options.file);
    std::error_code error;
    if (!path.empty()) {
        path = fs::absolute(path, error);
        if (!error) path = fs::weakly_canonical(path, error);
    }
    if (path.empty() || error) {
        fail("Could not determine the harness configuration path");
        return;
    }
    const auto gale_path = fs::weakly_canonical(store->path(), error);
    if (error || path == gale_path) {
        fail("Choose a harness file separate from the Gale configuration");
        return;
    }
    const bool exists = fs::exists(path, error);
    if (error || (exists && !fs::is_regular_file(path, error))) {
        fail("Could not read the harness configuration");
        return;
    }
    std::string original;
    if (exists) {
        constexpr auto max_size = 4 * 1024 * 1024;
        const auto size = fs::file_size(path, error);
        std::ifstream input{path, std::ios::binary};
        if (error || size > max_size || !input) {
            fail("Could not read the harness configuration");
            return;
        }
        original.resize(static_cast<std::size_t>(size));
        input.read(original.data(), static_cast<std::streamsize>(size));
        if (!input || input.peek() != std::char_traits<char>::eof()) {
            fail("Could not read the harness configuration");
            return;
        }
    }
    const bool authenticated = !store->config().server.api_key.empty();
    std::string updated;
    try {
        updated = client == "codex" ? mergeCodex(original, *url, options.model, authenticated)
            : mergeJson(client, original, *url, options.model, authenticated, options.legacy_opencode);
    } catch (const std::exception &) {
        fail("Invalid harness configuration. The file was left untouched.");
        return;
    }
    SavedConfig result;
    if (!options.dry_run) {
        const auto saved = saveHarnessFile(path, original, updated, exists);
        if (!saved) {
            fail(saved.error());
            return;
        }
        result = *saved;
    }
    const auto name = gale::pathToUtf8(path);
    const auto backup = gale::pathToUtf8(result.backup);
    if (ctx.json) {
        std::println("{}", dumpJson(json{{"file", name}, {"model", options.model}, {"backup", backup},
            {"changed", result.changed}, {"dry_run", options.dry_run},
            {"would_change", !exists || original != updated}}));
        return;
    }
    std::println("{} {}", tr(options.dry_run ? "Harness file to configure" :
        result.changed ? "Updated harness file" : "Harness file is already configured"), name);
    if (!backup.empty()) std::println("{} {}", tr("Backup saved to"), backup);
    if (authenticated && !ctx.quiet) {
        std::println("{}", tr(client == "claude"
            ? "Set ANTHROPIC_AUTH_TOKEN to the Gale gateway key before using Claude Code"
            : "Set GALE_API_KEY to the Gale gateway key in the harness environment"));
    }
}

} // namespace

void register_harness(CLI::App &root, Context &ctx) {
    auto *harness = root.add_subcommand("harness", std::string{tr("Configure coding harnesses to use Gale")});
    harness->require_subcommand(1);
    for (const auto *name : {"pi", "codex", "claude", "opencode"}) {
        auto *command = harness->add_subcommand(name, std::string{tr("Add a Gale model to the harness configuration")});
        auto options = std::make_shared<HarnessOptions>();
        command->add_option("--model", options->model, std::string{tr("Model ID exposed by Gale")})->required();
        command->add_option("--file", options->file, std::string{tr("Override the harness configuration path")});
        command->add_flag("--dry-run", options->dry_run, std::string{tr("Check the merge without writing files")});
        if (std::string_view{name} == "opencode")
            command->add_flag("--legacy", options->legacy_opencode, std::string{tr("Use OpenCode v1 provider format")});
        command->callback([&, name, options] { configureHarness(ctx, name, *options); });
    }
}

} // namespace lrcli
