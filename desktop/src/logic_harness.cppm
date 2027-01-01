module;

#include <nlohmann/json.hpp>
#if defined(_MSC_VER)
// Avoid clang-cl duplicate static-inline SSE2 intrinsic mangling across modules.
#define TOML_ENABLE_SIMD 0
#endif
#include <toml++/toml.hpp>

// Keep TOML + JSON module imports out of HuxerUI composable UI modules: Clang
// 22 `-O2` miscompiles `std::vector<View>::emplace_back`'s captured `__end`
// inside `overview.cppm` when `huxerui`, `tomlplusplus`, and `nlohmann.json`
// merge `<vector>` GMFs in the same C++23 module unit.
export module gale.desktop.logic_harness;

import std;
import gale.core;

#include "../../shared/harness_config.hpp"

export namespace lrdesktop {

/// Redacted preview entry describing one configuration key modified by a harness plan.
struct HarnessSettingSummary {
    std::string scope;
    std::string key;
    std::string value;

    bool operator==(const HarnessSettingSummary &) const = default;
};

/// Result metadata returned after applying a coding-client configuration plan.
struct HarnessSavedConfig {
    bool changed = false;
    std::filesystem::path backup;
};

/// Staged file merge preview produced before modifying a client config file.
struct HarnessPlan {
    std::filesystem::path path;
    std::string original;
    std::string updated;
    bool exists = false;
    std::vector<HarnessSettingSummary> summary;

    bool wouldChange() const { return !exists || original != updated; }
    bool operator==(const HarnessPlan &) const = default;
};

/// Returns the default configuration file path for the given coding client id.
std::filesystem::path defaultHarnessPath(std::string_view client) {
    return gale_harness::defaultHarnessPath(client);
}

std::vector<std::string> harnessModelChoices(const std::vector<std::string> &advertised) {
    return gale_harness::modelChoices(advertised);
}

/// Computes a non-destructive configuration merge plan for a coding client.
std::expected<HarnessPlan, std::string_view> prepareHarness(
    std::string_view client, const std::string &file, const std::string &url,
    const std::vector<std::string> &models, bool authenticated, const std::filesystem::path &protected_path,
    bool legacy_opencode = false) {
    auto res = gale_harness::prepare(client, file, url, models, authenticated, protected_path,
                                     legacy_opencode);
    if (!res) return std::unexpected(res.error());
    std::vector<HarnessSettingSummary> summary;
    summary.reserve(res->summary.size());
    for (const auto &entry : res->summary) {
        summary.push_back(HarnessSettingSummary{entry.scope, entry.key, entry.value});
    }
    return HarnessPlan{.path = std::move(res->path),
                       .original = std::move(res->original),
                       .updated = std::move(res->updated),
                       .exists = res->exists,
                       .summary = std::move(summary)};
}

/// Atomically writes a prepared harness configuration plan and optional backup.
std::expected<HarnessSavedConfig, std::string_view> applyHarness(const HarnessPlan &plan) {
    gale_harness::Plan prepared{.path = plan.path,
                                .original = plan.original,
                                .updated = plan.updated,
                                .exists = plan.exists};
    auto res = gale_harness::apply(prepared);
    if (!res) return std::unexpected(res.error());
    return HarnessSavedConfig{.changed = res->changed, .backup = std::move(res->backup)};
}

} // namespace lrdesktop
