#pragma once
// Shared by the CLI and desktop. Include after importing gale.core and
// tomlplusplus, with nlohmann::json available to the consumer.

namespace gale_harness {

namespace fs = std::filesystem;
using json = nlohmann::json;

inline std::optional<fs::path> envPath(const char *name) {
    const char *value = std::getenv(name);
    if (value && *value) return gale::pathFromUtf8(value);
    return std::nullopt;
}

inline fs::path defaultHarnessPath(std::string_view client) {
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

inline json &objectField(json &parent, const char *key) {
    if (!parent.contains(key)) parent[key] = json::object();
    auto &value = parent.at(key);
    if (!value.is_object()) throw std::runtime_error("shape");
    return value;
}

// The JSON parser supports comments but not JSONC's trailing commas.
// Ignore strings and comments when identifying commas before a closing token.
inline std::string normalizeJsonc(std::string_view source) {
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

inline std::string mergeJson(std::string_view client, std::string_view original, const std::string &url,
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
    return doc.dump(2, ' ', false, json::error_handler_t::replace) + '\n';
}

inline std::string mergeCodex(std::string_view original, const std::string &url,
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

struct SettingSummary {
    std::string scope;
    std::string key;
    std::string value;
    bool operator==(const SettingSummary &) const = default;
};

inline std::vector<SettingSummary> summarizeHarnessChanges(
    std::string_view client, std::string_view original, const std::string &url,
    const std::string &model, bool authenticated, bool legacy_opencode) {
    std::vector<SettingSummary> entries;
    const auto parseDoc = [&](std::string_view raw) {
        if (raw.empty()) return json::object();
        const auto text = client == "opencode" ? normalizeJsonc(raw) : std::string{raw};
        auto parsed = json::parse(text, nullptr, false, client == "opencode");
        return parsed.is_object() ? std::move(parsed) : json::object();
    };
    if (client == "claude") {
        const auto prev = parseDoc(original);
        const auto prev_env = prev.contains("env") && prev["env"].is_object() ? prev["env"] : json::object();
        entries.push_back({"env", "ANTHROPIC_BASE_URL", url});
        entries.push_back({"env", "ANTHROPIC_MODEL", model});
        entries.push_back({"env", "ANTHROPIC_DEFAULT_HAIKU_MODEL", model});
        entries.push_back({"env", "ANTHROPIC_DEFAULT_SONNET_MODEL", model});
        entries.push_back({"env", "ANTHROPIC_DEFAULT_OPUS_MODEL", model});
        entries.push_back({"env", "CLAUDE_CODE_ENABLE_GATEWAY_MODEL_DISCOVERY", "1"});
        const bool had_token = prev_env.contains("ANTHROPIC_AUTH_TOKEN");
        const bool had_api_key = prev_env.contains("ANTHROPIC_API_KEY");
        if (!authenticated && !had_token && !had_api_key) {
            entries.push_back({"env", "ANTHROPIC_AUTH_TOKEN", "gale-local"});
        } else if (authenticated && had_token && prev_env["ANTHROPIC_AUTH_TOKEN"] == "gale-local") {
            entries.push_back({"env", "ANTHROPIC_AUTH_TOKEN", "<removed>"});
        } else if (had_token || had_api_key) {
            entries.push_back({"env", had_token ? "ANTHROPIC_AUTH_TOKEN" : "ANTHROPIC_API_KEY", "<preserved>"});
        }
    } else if (client == "pi") {
        const auto prev = parseDoc(original);
        bool had_model = false;
        if (prev.contains("providers") && prev["providers"].is_object() &&
            prev["providers"].contains("gale") && prev["providers"]["gale"].is_object() &&
            prev["providers"]["gale"].contains("models") && prev["providers"]["gale"]["models"].is_array()) {
            had_model = std::ranges::any_of(prev["providers"]["gale"]["models"], [&](const json &item) {
                return item.is_object() && item.contains("id") && item["id"] == model;
            });
        }
        entries.push_back({"providers.gale", "baseUrl", url + "/v1"});
        entries.push_back({"providers.gale", "api", "openai-completions"});
        entries.push_back({"providers.gale", "apiKey", authenticated ? "$GALE_API_KEY" : "gale-local"});
        entries.push_back({"providers.gale", "models", had_model ? model + " (<preserved>)" : model + " (<added>)"});
    } else if (client == "codex") {
        entries.push_back({"root", "model_provider", "gale"});
        entries.push_back({"root", "model", model});
        entries.push_back({"model_providers.gale", "name", "Gale"});
        entries.push_back({"model_providers.gale", "base_url", url + "/v1"});
        entries.push_back({"model_providers.gale", "wire_api", "responses"});
        entries.push_back({"model_providers.gale", "requires_openai_auth", "false"});
        entries.push_back({"model_providers.gale", "env_key", authenticated ? "GALE_API_KEY" : "<removed>"});
    } else {
        const auto prev = parseDoc(original);
        const bool legacy = legacy_opencode || (prev.contains("provider") && !prev.contains("providers"));
        const std::string prefix = legacy ? "provider.gale" : "providers.gale";
        bool had_model = false;
        const std::string root_key = legacy ? "provider" : "providers";
        if (prev.contains(root_key) && prev[root_key].is_object() &&
            prev[root_key].contains("gale") && prev[root_key]["gale"].is_object() &&
            prev[root_key]["gale"].contains("models") && prev[root_key]["gale"]["models"].is_object()) {
            had_model = prev[root_key]["gale"]["models"].contains(model);
        }
        if (legacy) {
            entries.push_back({prefix, "npm", "@ai-sdk/openai-compatible"});
            entries.push_back({prefix + ".options", "baseURL", url + "/v1"});
            entries.push_back({prefix + ".options", "apiKey", authenticated ? "{env:GALE_API_KEY}" : "gale-local"});
        } else {
            entries.push_back({prefix, "package", "@opencode/ai/providers/openai-compatible"});
            entries.push_back({prefix + ".settings", "baseURL", url + "/v1"});
            if (authenticated) {
                entries.push_back({prefix, "env", "[\"GALE_API_KEY\"]"});
            } else {
                entries.push_back({prefix + ".settings", "apiKey", "gale-local"});
            }
        }
        entries.push_back({prefix + ".models", model, had_model ? "<preserved>" : "<added>"});
    }
    return entries;
}

struct SavedConfig {
    bool changed = false;
    fs::path backup;
};

enum class ExclusiveCreateResult { Created, AlreadyExists, Failed };

inline ExclusiveCreateResult writeExclusiveNewFile(const fs::path &path, std::string_view contents) {
    std::error_code status_ec;
    if (fs::exists(fs::symlink_status(path, status_ec))) {
        return ExclusiveCreateResult::AlreadyExists;
    }
#if defined(__cpp_lib_ios_noreplace) && __cpp_lib_ios_noreplace >= 202207L
    std::ofstream out{path, std::ios::binary | std::ios::noreplace};
    if (!out) {
        status_ec.clear();
        return fs::exists(fs::symlink_status(path, status_ec))
            ? ExclusiveCreateResult::AlreadyExists
            : ExclusiveCreateResult::Failed;
    }
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    out.flush();
    const bool ok = static_cast<bool>(out);
    out.close();
    if (!ok || !out) {
        std::error_code rm_ec;
        fs::remove(path, rm_ec);
        return ExclusiveCreateResult::Failed;
    }
    return ExclusiveCreateResult::Created;
#else
    std::FILE *fp = std::fopen(gale::pathToUtf8(path).c_str(), "wbx");
    if (!fp) {
        status_ec.clear();
        return fs::exists(fs::symlink_status(path, status_ec))
            ? ExclusiveCreateResult::AlreadyExists
            : ExclusiveCreateResult::Failed;
    }
    const std::size_t written = std::fwrite(contents.data(), 1, contents.size(), fp);
    const bool flushed = (std::fflush(fp) == 0);
    const bool closed = (std::fclose(fp) == 0);
    if (written != contents.size() || !flushed || !closed) {
        std::error_code rm_ec;
        fs::remove(path, rm_ec);
        return ExclusiveCreateResult::Failed;
    }
    return ExclusiveCreateResult::Created;
#endif
}

inline std::expected<SavedConfig, std::string_view> saveHarnessFile(
    const fs::path &path, const std::string &before, const std::string &after, bool exists) {
    if (exists && before == after) return SavedConfig{};
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    if (error) return std::unexpected("Could not write the harness configuration");

    // Serialize writers across threads/processes using atomic mkdir lock; reclaim
    // clearly abandoned locks (>30s) left behind by a killed process.
    auto lock_dir = path;
    lock_dir += ".gale-lock";
    error.clear();
    if (!fs::create_directory(lock_dir, error)) {
        bool recovered = false;
        if (!error || error == std::errc::file_exists) {
            std::error_code age_ec;
            const auto mtime = fs::last_write_time(lock_dir, age_ec);
            if (!age_ec && (fs::file_time_type::clock::now() - mtime) > std::chrono::seconds{30}) {
                std::error_code rm_ec;
                fs::remove_all(lock_dir, rm_ec);
                error.clear();
                recovered = fs::create_directory(lock_dir, error);
            }
        }
        if (!recovered) {
            if (!error || error == std::errc::file_exists)
                return std::unexpected("The harness configuration is being written by another Gale process");
            return std::unexpected("Could not write the harness configuration");
        }
    }
    struct LockCleanup {
        fs::path path;
        ~LockCleanup() {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    } lock_guard{lock_dir};

    // Re-verify target under lock before staging or replacing.
    const auto target_status = fs::symlink_status(path, error);
    if (exists) {
        if (error || !fs::is_regular_file(target_status))
            return std::unexpected("The harness configuration changed while it was being read");
        std::ifstream current{path, std::ios::binary};
        const std::string actual{std::istreambuf_iterator<char>{current}, {}};
        if (!current || actual != before)
            return std::unexpected("The harness configuration changed while it was being read");
    } else if (error != std::errc::no_such_file_or_directory || fs::exists(target_status)) {
        return std::unexpected("The harness configuration changed while it was being read");
    }

    auto stage = path;
    stage += ".gale-tmp-" + gale::hexId(8);
    if (!fs::create_directory(stage, error))
        return std::unexpected("Could not write the harness configuration");
    struct Cleanup {
        fs::path path;
        ~Cleanup() {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    } cleanup{stage};
#ifndef _WIN32
    fs::permissions(stage, fs::perms::owner_all, error);
    if (error) return std::unexpected("Could not write the harness configuration");
#endif
    const auto pending = stage / "config";
    std::ofstream out{pending, std::ios::binary};
    out.write(after.data(), static_cast<std::streamsize>(after.size()));
    out.flush();
    out.close();
    if (!out) return std::unexpected("Could not write the harness configuration");
#ifndef _WIN32
    fs::permissions(pending, fs::perms::owner_read | fs::perms::owner_write, error);
    if (error) return std::unexpected("Could not write the harness configuration");
#endif
    fs::path backup;
    if (exists) {
        backup = path;
        backup += ".gale-backup-" + gale::hexId(6);
        const auto snapshot = stage / "backup";
        std::ofstream copy{snapshot, std::ios::binary};
        copy.write(before.data(), static_cast<std::streamsize>(before.size()));
        copy.flush();
        copy.close();
        if (!copy) return std::unexpected("Could not back up the harness configuration");
#ifndef _WIN32
        fs::permissions(snapshot, fs::perms::owner_read | fs::perms::owner_write, error);
        if (error) return std::unexpected("Could not back up the harness configuration");
#endif
        fs::rename(snapshot, backup, error);
        if (error) return std::unexpected("Could not back up the harness configuration");
    } else {
        // Hard-link publishes a new file atomically without overwriting; fall back
        // to exclusive create under lock on filesystems without hard links.
        fs::create_hard_link(pending, path, error);
        if (!error) return SavedConfig{.changed = true};
        if (error == std::errc::file_exists)
            return std::unexpected("The harness configuration changed while it was being read");
        if (error != std::errc::operation_not_supported &&
            error != std::errc::not_supported &&
            error != std::errc::cross_device_link &&
            error != std::errc::permission_denied &&
            error != std::errc::function_not_supported) {
            return std::unexpected("Could not write the harness configuration");
        }
        const auto created = writeExclusiveNewFile(path, after);
        if (created == ExclusiveCreateResult::AlreadyExists) {
            return std::unexpected("The harness configuration changed while it was being read");
        }
        if (created != ExclusiveCreateResult::Created) {
            return std::unexpected("Could not write the harness configuration");
        }
#ifndef _WIN32
        fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write, error);
#endif
        return SavedConfig{.changed = true};
    }
    fs::rename(pending, path, error);
    if (error) {
        std::error_code rollback_ec;
        const auto now_status = fs::symlink_status(path, rollback_ec);
        if (!rollback_ec && fs::is_regular_file(now_status)) {
            fs::remove(backup, rollback_ec);
        } else {
            fs::rename(backup, path, rollback_ec);
        }
        return std::unexpected("Could not replace the harness configuration");
    }
    return SavedConfig{.changed = true, .backup = std::move(backup)};
}

struct Plan {
    fs::path path;
    std::string original;
    std::string updated;
    bool exists = false;
    std::vector<SettingSummary> summary;

    bool wouldChange() const { return !exists || original != updated; }
    bool operator==(const Plan &) const = default;
};

inline std::expected<Plan, std::string_view> prepare(
    std::string_view client, const std::string &file, const std::string &url,
    const std::string &model, bool authenticated, const fs::path &protected_path,
    bool legacy_opencode = false) {
    if (gale::trim(model).empty() || model.contains('*') ||
        std::ranges::any_of(model, [](unsigned char ch) { return ch < 0x20 || ch == 0x7f; })) {
        return std::unexpected("Choose a concrete Gale model ID");
    }
    auto path = file.empty() ? defaultHarnessPath(client) : gale::pathFromUtf8(file);
    std::error_code error;
    if (!path.empty()) {
        path = fs::absolute(path, error);
        if (!error) path = fs::weakly_canonical(path, error);
    }
    if (path.empty() || error) {
        return std::unexpected("Could not determine the harness configuration path");
    }
    const auto gale_path = protected_path.empty() ? fs::path{} : fs::weakly_canonical(protected_path, error);
    if (error || path == gale_path) {
        return std::unexpected("Choose a harness file separate from the Gale configuration");
    }
    const bool exists = fs::exists(path, error);
    if (error || (exists && !fs::is_regular_file(path, error))) {
        return std::unexpected("Could not read the harness configuration");
    }
    std::string original;
    if (exists) {
        constexpr auto max_size = 4 * 1024 * 1024;
        const auto size = fs::file_size(path, error);
        std::ifstream input{path, std::ios::binary};
        if (error || size > max_size || !input) {
            return std::unexpected("Could not read the harness configuration");
        }
        original.resize(static_cast<std::size_t>(size));
        input.read(original.data(), static_cast<std::streamsize>(size));
        if (!input || input.peek() != std::char_traits<char>::eof()) {
            return std::unexpected("Could not read the harness configuration");
        }
    }
    std::string updated;
    try {
        updated = client == "codex" ? mergeCodex(original, url, model, authenticated)
            : mergeJson(client, original, url, model, authenticated, legacy_opencode);
    } catch (const std::exception &) {
        return std::unexpected("Invalid harness configuration. The file was left untouched.");
    }
    auto summary = summarizeHarnessChanges(client, original, url, model, authenticated, legacy_opencode);
    return Plan{std::move(path), std::move(original), std::move(updated), exists, std::move(summary)};
}

inline std::expected<SavedConfig, std::string_view> apply(const Plan &plan) {
    return saveHarnessFile(plan.path, plan.original, plan.updated, plan.exists);
}

} // namespace gale_harness
