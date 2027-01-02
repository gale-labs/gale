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

inline bool concreteModel(std::string_view model) {
    return !gale::trim(model).empty() && !model.contains('*') &&
        std::ranges::none_of(model, [](unsigned char ch) { return ch < 0x20 || ch == 0x7f; });
}

// A wildcard can be routed, but cannot be offered as a selectable model.
inline std::vector<std::string> modelChoices(const std::vector<std::string> &advertised) {
    std::vector<std::string> choices;
    std::unordered_set<std::string_view> seen;
    for (const auto &id : advertised) {
        if (concreteModel(id) && seen.insert(id).second) choices.push_back(id);
    }
    return choices;
}

struct SettingSummary {
    std::string scope;
    std::string key;
    std::string value;
    bool operator==(const SettingSummary &) const = default;
};

inline json piDefaults(const std::string &model) {
    return {{"type", "chat"}, {"id", model}, {"name", model}, {"reasoning", false},
            {"input", {"text"}}, {"contextWindow", 32000}, {"maxTokens", 4096},
            {"cost", {{"input", 0}, {"output", 0}, {"cacheRead", 0}, {"cacheWrite", 0}}}};
}

// Project only supported fields. OpenCode's current schema and its legacy
// provider schema use different shapes for capabilities and cache pricing.
inline json catalogFields(const gale::CatalogModel &info, bool pi, bool legacy) {
    json fields = json::object();
    if (!info.name.empty()) fields["name"] = info.name;
    if (pi) {
        if (info.context) fields["contextWindow"] = *info.context;
        if (info.output) fields["maxTokens"] = *info.output;
        if (info.reasoning) fields["reasoning"] = *info.reasoning;
        for (const auto &input : info.inputs) {
            if (input == "text" || input == "image") fields["input"].push_back(input);
        }
    } else {
        if (info.context && info.output) fields["limit"] = {{"context", *info.context}, {"output", *info.output}};
        const auto capabilities = legacy ? "modalities" : "capabilities";
        if (!info.inputs.empty()) fields[capabilities]["input"] = info.inputs;
        if (!info.outputs.empty()) fields[capabilities]["output"] = info.outputs;
        if (legacy) {
            if (info.reasoning) fields["reasoning"] = *info.reasoning;
            if (info.tool_call) fields["tool_call"] = *info.tool_call;
        } else {
            if (info.reasoning) fields["capabilities"]["reasoning"]["supported"] = *info.reasoning;
            if (info.tool_call) fields["capabilities"]["tools"] = *info.tool_call;
        }
    }
    if (info.price_in && info.price_out) {
        auto &cost = fields["cost"];
        cost = {{"input", *info.price_in}, {"output", *info.price_out}};
        if (pi || legacy) {
            if (info.cache_read) cost[pi ? "cacheRead" : "cache_read"] = *info.cache_read;
            if (info.cache_write) cost[pi ? "cacheWrite" : "cache_write"] = *info.cache_write;
        } else {
            if (info.cache_read) cost["cache"]["read"] = *info.cache_read;
            if (info.cache_write) cost["cache"]["write"] = *info.cache_write;
        }
    }
    return fields;
}

// Only values from the public catalog enter the preview, never the contents
// of an existing client file (which may include secrets and custom headers).
inline void fillMissing(json &target, const json &fields, const std::string &scope,
                        std::vector<SettingSummary> &entries) {
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        if (it->is_object()) {
            if (!target.contains(it.key())) target[it.key()] = json::object();
            if (target[it.key()].is_object())
                fillMissing(target[it.key()], *it, scope + "." + it.key(), entries);
        } else if (!target.contains(it.key())) {
            target[it.key()] = *it;
            entries.push_back({scope, it.key(), it->dump()});
        }
    }
}

// Build the redacted preview alongside the merge. A batch parses and serializes
// the file only once, and never includes client-owned values in the preview.
inline std::string mergeJson(std::string_view client, std::string_view original, const std::string &url,
                             const std::vector<std::string> &requested, bool authenticated,
                             bool legacy_opencode, std::vector<SettingSummary> &entries,
                             const gale::ModelCatalog *catalog) {
    auto doc = original.empty() ? json::object() : client == "opencode"
        ? json::parse(normalizeJsonc(original), nullptr, false, true)
        : json::parse(original, nullptr, false);
    if (!doc.is_object()) throw std::runtime_error("shape");
    const auto existing = doc;
    if (client == "claude") {
        auto &env = objectField(doc, "env");
        const auto set = [&](const char *key, const std::string &value) {
            env[key] = value;
            entries.push_back({"env", key, value});
        };
        set("ANTHROPIC_BASE_URL", url);
        for (const auto *key : {"ANTHROPIC_MODEL", "ANTHROPIC_DEFAULT_HAIKU_MODEL",
                                "ANTHROPIC_DEFAULT_SONNET_MODEL", "ANTHROPIC_DEFAULT_OPUS_MODEL"})
            set(key, requested.front());
        set("CLAUDE_CODE_ENABLE_GATEWAY_MODEL_DISCOVERY", "1");
        const bool had_token = env.contains("ANTHROPIC_AUTH_TOKEN");
        const bool had_api_key = env.contains("ANTHROPIC_API_KEY");
        if (!authenticated && !had_token && !had_api_key) {
            set("ANTHROPIC_AUTH_TOKEN", "gale-local");
        } else if (authenticated && had_token && env["ANTHROPIC_AUTH_TOKEN"] == "gale-local") {
            env.erase("ANTHROPIC_AUTH_TOKEN");
            entries.push_back({"env", "ANTHROPIC_AUTH_TOKEN", "<removed>"});
        } else if (had_token) {
            entries.push_back({"env", "ANTHROPIC_AUTH_TOKEN", "<preserved>"});
        }
        if (had_api_key) entries.push_back({"env", "ANTHROPIC_API_KEY", "<preserved>"});
    } else if (client == "pi") {
        auto &provider = objectField(objectField(doc, "providers"), "gale");
        provider["baseUrl"] = url + "/v1";
        provider["api"] = "openai-completions";
        provider["apiKey"] = authenticated ? "$GALE_API_KEY" : "gale-local";
        if (!provider.contains("models")) provider["models"] = json::array();
        auto &models = provider.at("models");
        if (!models.is_array()) throw std::runtime_error("shape");
        entries.push_back({"providers.gale", "baseUrl", url + "/v1"});
        entries.push_back({"providers.gale", "api", "openai-completions"});
        entries.push_back({"providers.gale", "apiKey", authenticated ? "$GALE_API_KEY" : "gale-local"});
        std::unordered_map<std::string, std::size_t> ids;
        for (std::size_t i = 0; i < models.size(); ++i) {
            const auto &entry = models.at(i);
            if (entry.contains("id") && entry["id"].is_string()) ids.emplace(entry["id"].get<std::string>(), i);
        }
        for (const auto &model : requested) {
            const auto [pos, added] = ids.emplace(model, models.size());
            entries.push_back({"providers.gale", "models", model + (added ? " (<added>)" : " (<preserved>)")});
            if (added) models.push_back(piDefaults(model));
            if (!catalog || !catalog->contains(model)) continue;
            auto &entry = models.at(pos->second);
            const auto fields = catalogFields(catalog->at(model), true, false);
            // An unmodified Gale template can be upgraded on a second import.
            // For edited entries, retain every supplied field, even zero prices.
            if (added || entry == piDefaults(model)) {
                json enriched = json::object();
                fillMissing(enriched, fields, "models.dev." + model, entries);
                entry.update(enriched, true);
            } else {
                fillMissing(entry, fields, "models.dev." + model, entries);
            }
        }
    } else {
        const bool legacy = legacy_opencode || (doc.contains("provider") && !doc.contains("providers"));
        const std::string prefix = legacy ? "provider.gale" : "providers.gale";
        auto &provider = objectField(objectField(doc, legacy ? "provider" : "providers"), "gale");
        if (!provider.contains("name")) provider["name"] = "Gale";
        if (legacy) {
            provider["npm"] = "@ai-sdk/openai-compatible";
            auto &options = objectField(provider, "options");
            options["baseURL"] = url + "/v1";
            options["apiKey"] = authenticated ? "{env:GALE_API_KEY}" : "gale-local";
            entries.push_back({prefix, "npm", "@ai-sdk/openai-compatible"});
            entries.push_back({prefix + ".options", "baseURL", url + "/v1"});
            entries.push_back({prefix + ".options", "apiKey", authenticated ? "{env:GALE_API_KEY}" : "gale-local"});
        } else {
            provider["package"] = "@opencode/ai/providers/openai-compatible";
            auto &settings = objectField(provider, "settings");
            settings["baseURL"] = url + "/v1";
            entries.push_back({prefix, "package", "@opencode/ai/providers/openai-compatible"});
            entries.push_back({prefix + ".settings", "baseURL", url + "/v1"});
            if (authenticated) {
                provider["env"] = {"GALE_API_KEY"};
                settings.erase("apiKey");
                entries.push_back({prefix, "env", "[\"GALE_API_KEY\"]"});
            } else {
                provider.erase("env");
                settings["apiKey"] = "gale-local";
                entries.push_back({prefix + ".settings", "apiKey", "gale-local"});
            }
        }
        auto &models = objectField(provider, "models");
        for (const auto &model : requested) {
            entries.push_back({prefix + ".models", model, models.contains(model) ? "<preserved>" : "<added>"});
            auto &model_config = objectField(models, model.c_str());
            if (catalog && catalog->contains(model)) {
                if (model_config.size() == 1 && model_config.contains("name") && model_config["name"] == model)
                    model_config.erase("name");
                fillMissing(model_config, catalogFields(catalog->at(model), false, legacy),
                            "models.dev." + model, entries);
            }
            if (!model_config.contains("name")) model_config["name"] = model;
        }
    }
    if (existing == doc) return std::string{original};
    return doc.dump(2, ' ', false, json::error_handler_t::replace) + '\n';
}

inline std::string mergeCodex(std::string_view original, const std::string &url,
                              const std::string &model, bool authenticated,
                              std::vector<SettingSummary> &entries) {
    auto doc = toml::parse(original);
    const auto existing = doc;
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
    entries = {{"root", "model_provider", "gale"}, {"root", "model", model},
               {"model_providers.gale", "name", "Gale"}, {"model_providers.gale", "base_url", url + "/v1"},
               {"model_providers.gale", "wire_api", "responses"},
               {"model_providers.gale", "requires_openai_auth", "false"},
               {"model_providers.gale", "env_key", authenticated ? "GALE_API_KEY" : "<removed>"}};
    if (existing == doc) return std::string{original};
    std::ostringstream out;
    out << doc << '\n';
    return out.str();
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

inline std::optional<std::string> readRegularFile(const fs::path &path) {
    std::error_code error;
    if (!fs::is_regular_file(fs::symlink_status(path, error))) return std::nullopt;
    const auto size = fs::file_size(path, error);
    if (error || size > 4 * 1024 * 1024) return std::nullopt;
    std::ifstream input{path, std::ios::binary};
    std::string bytes(static_cast<std::size_t>(size), '\0');
    input.read(bytes.data(), static_cast<std::streamsize>(size));
    if (!input || input.peek() != std::char_traits<char>::eof()) return std::nullopt;
    return bytes;
}

inline std::expected<SavedConfig, std::string_view> saveHarnessFile(
    const fs::path &path, const std::string &before, const std::string &after, bool exists,
    const fs::path &restore_source = {}) {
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
    if (!restore_source.empty() && readRegularFile(restore_source) != after)
        return std::unexpected("The backup changed. Preview it again before restoring.");
    const auto target_status = fs::symlink_status(path, error);
    if (exists) {
        if (error || !fs::is_regular_file(target_status))
            return std::unexpected("The harness configuration changed while it was being read");
        if (readRegularFile(path) != before)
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
    fs::path restore_source;
    std::vector<fs::path> backups;

    bool wouldChange() const { return !exists || original != updated; }
    bool operator==(const Plan &) const = default;
};

inline std::expected<Plan, std::string_view> readTarget(
    std::string_view client, const std::string &file, const fs::path &protected_path) {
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
    if (error || path == gale_path || (!gale_path.empty() && fs::equivalent(path, gale_path, error))) {
        return std::unexpected("Choose a harness file separate from the Gale configuration");
    }
    const bool exists = fs::exists(path, error);
    if (error || (exists && !fs::is_regular_file(path, error))) {
        return std::unexpected("Could not read the harness configuration");
    }
    Plan plan{.path = path, .exists = exists};
    if (exists) {
        auto bytes = readRegularFile(path);
        if (!bytes) return std::unexpected("Could not read the harness configuration");
        plan.original = std::move(*bytes);
    }
    return plan;
}

inline std::expected<Plan, std::string_view> prepare(
    std::string_view client, const std::string &file, const std::string &url,
    const std::vector<std::string> &models, bool authenticated, const fs::path &protected_path,
    bool legacy_opencode = false, const gale::ModelCatalog *catalog = nullptr) {
    if (models.empty() || !std::ranges::all_of(models, concreteModel) ||
        (models.size() > 1 && client != "pi" && client != "opencode")) {
        return std::unexpected("Choose a concrete Gale model ID");
    }
    auto plan = readTarget(client, file, protected_path);
    if (!plan) return plan;
    try {
        plan->updated = client == "codex" ? mergeCodex(plan->original, url, models.front(), authenticated, plan->summary)
            : mergeJson(client, plan->original, url, models, authenticated, legacy_opencode, plan->summary, catalog);
    } catch (const std::exception &) {
        return std::unexpected("Invalid harness configuration. The file was left untouched.");
    }
    return plan;
}

// Only consider sibling snapshots named by saveHarnessFile. Never follow a
// backup symlink, or accept an arbitrary source passed through the CLI.
inline std::expected<Plan, std::string_view> prepareRestore(
    std::string_view client, const std::string &file, const fs::path &protected_path,
    const fs::path &source = {}) {
    auto plan = readTarget(client, file, protected_path);
    if (!plan) return plan;
    const auto prefix = gale::pathToUtf8(plan->path.filename()) + ".gale-backup-";
    std::error_code error;
    std::vector<std::pair<fs::file_time_type, fs::path>> found;
    fs::directory_iterator it{plan->path.parent_path(), error};
    if (error == std::errc::no_such_file_or_directory)
        return std::unexpected("No Gale backups found for this client file");
    for (; !error && it != fs::directory_iterator{}; it.increment(error)) {
        const auto name = gale::pathToUtf8(it->path().filename());
        if (!name.starts_with(prefix) || name.size() != prefix.size() + 12 ||
            name.find_first_not_of("0123456789abcdef", prefix.size()) != std::string::npos) continue;
        if (!fs::is_regular_file(it->symlink_status(error))) continue;
        const auto modified = it->last_write_time(error);
        if (error) break;
        if (!protected_path.empty() && fs::equivalent(it->path(), protected_path, error)) continue;
        error.clear(); // A missing gateway config is allowed for offline restore.
        found.emplace_back(modified, it->path());
    }
    if (error) return std::unexpected("Could not read the harness configuration");
    if (found.empty()) return std::unexpected("No Gale backups found for this client file");
    std::ranges::sort(found, std::greater<>{});
    for (const auto &item : found) plan->backups.push_back(item.second);
    plan->restore_source = source.empty() ? plan->backups.front() : fs::absolute(source, error).lexically_normal();
    if (error || std::ranges::find(plan->backups, plan->restore_source) == plan->backups.end())
        return std::unexpected("Choose a valid Gale backup for this client file");
    auto bytes = readRegularFile(plan->restore_source);
    if (!bytes) return std::unexpected("Choose a valid Gale backup for this client file");
    // Validate without reserializing: restore original comments, CRLFs and spacing.
    try {
        if (client == "codex") {
            (void)toml::parse(*bytes);
        } else if (!bytes->empty()) {
            const bool jsonc = client == "opencode";
            if (!json::parse(jsonc ? normalizeJsonc(*bytes) : *bytes, nullptr, false, jsonc).is_object())
                return std::unexpected("Choose a valid Gale backup for this client file");
        }
    } catch (const std::exception &) {
        return std::unexpected("Choose a valid Gale backup for this client file");
    }
    plan->updated = std::move(*bytes);
    return plan;
}

inline std::expected<SavedConfig, std::string_view> apply(const Plan &plan) {
    return saveHarnessFile(plan.path, plan.original, plan.updated, plan.exists, plan.restore_source);
}

} // namespace gale_harness
