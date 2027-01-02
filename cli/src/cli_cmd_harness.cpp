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
#include "../../shared/harness_config.hpp"

namespace lrcli {
namespace {

using gale::i18n::tr;
using json = nlohmann::json;

struct HarnessOptions {
    std::string model;
    std::string file;
    bool restore = false;
    std::string from;
    bool all_models = false;
    bool models_dev = false;
    bool dry_run = false;
    bool legacy_opencode = false;
};

void configureHarness(Context &ctx, std::string_view client, const HarnessOptions &options) {
    const auto fail = [&](std::string_view message) {
        printError(std::string{tr(message)});
        ctx.exitCode = kExitConfig;
    };
    bool authenticated = false;
    std::vector<std::string> models;
    std::optional<gale::ModelCatalog> catalog;
    const auto plan = [&]() -> std::expected<gale_harness::Plan, std::string_view> {
        if (options.restore) {
            return gale_harness::prepareRestore(client, options.file, configPathFor(ctx),
                                                 gale::pathFromUtf8(options.from));
        }
        const auto store = loadStore(ctx);
        if (!store) return std::unexpected(""); // loadStore already printed the error.
        const auto url = gale::runningServerBaseUrl(store->config().server, store->path());
        if (!url) return std::unexpected("Could not find the Gale endpoint. Start Gale first.");
        authenticated = !store->config().server.api_key.empty();
        models = options.all_models ? gale_harness::modelChoices(store->config().logicalModels())
                                    : std::vector<std::string>{options.model};
        if (models.empty()) return std::unexpected("No concrete models to import. Add a route or use --model.");
        if (options.models_dev) {
            if (!std::ranges::all_of(models, gale_harness::concreteModel))
                return std::unexpected("Choose a concrete Gale model ID");
            auto loaded = gale::lookupModelsDev(models);
            if (!loaded) return std::unexpected(loaded.error());
            catalog = std::move(*loaded);
        }
        return gale_harness::prepare(client, options.file, *url, models, authenticated,
                                     store->path(), options.legacy_opencode, catalog ? &*catalog : nullptr);
    }();
    if (!plan) {
        if (plan.error().empty()) ctx.exitCode = kExitConfig;
        else fail(plan.error());
        return;
    }
    gale_harness::SavedConfig result;
    if (!options.dry_run) {
        const auto saved = gale_harness::apply(*plan);
        if (!saved) {
            fail(saved.error());
            return;
        }
        result = *saved;
    }
    const auto name = gale::pathToUtf8(plan->path);
    const auto backup = gale::pathToUtf8(result.backup);
    const auto source = gale::pathToUtf8(plan->restore_source);
    if (ctx.json) {
        json settings = json::array();
        for (const auto &item : plan->summary) {
            settings.push_back({{"scope", item.scope}, {"key", item.key}, {"value", item.value}});
        }
        json result_json{{"file", name}, {"model", options.model}, {"models", models}, {"backup", backup},
            {"changed", result.changed}, {"dry_run", options.dry_run}, {"restore_source", source},
            {"would_change", plan->wouldChange()}, {"settings", std::move(settings)}};
        if (catalog) result_json["models_dev_matches"] = catalog->size();
        std::println("{}", dumpJson(result_json));
        return;
    }
    if (options.restore) std::println("{} {}", tr("Restore from:"), source);
    std::println("{} {}", tr(options.restore && options.dry_run ? "Client file to restore:" :
        options.restore && result.changed ? "Restored client file:" : options.dry_run ? "Harness file to configure" :
        result.changed ? "Updated harness file" : "Harness file is already configured"), name);
    if (options.all_models) std::println("{} {}", tr("Selected models:"), models.size());
    if (catalog) std::println("{} {}/{}", tr("models.dev matches:"), catalog->size(), models.size());
    if (options.dry_run && !plan->summary.empty()) {
        const auto localizeValue = [](std::string value) {
            if (value == "<added>") return std::string{tr("added")};
            if (value == "<preserved>") return std::string{tr("preserved")};
            if (value == "<removed>") return std::string{tr("removed")};
            if (const auto at = value.find(" (<added>)"); at != std::string::npos) {
                value.replace(at, std::string_view{" (<added>)"}.size(),
                              std::format(" ({})", tr("added")));
            } else if (const auto pt = value.find(" (<preserved>)"); pt != std::string::npos) {
                value.replace(pt, std::string_view{" (<preserved>)"}.size(),
                              std::format(" ({})", tr("preserved")));
            }
            return value;
        };
        Table summary;
        summary.column(std::string{tr("SETTING")});
        summary.column(std::string{tr("VALUE")});
        for (const auto &item : plan->summary) {
            const std::string key =
                item.scope == "root" ? item.key : std::format("{}.{}", item.scope, item.key);
            summary.row({key, localizeValue(item.value)});
        }
        summary.print();
    }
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
        auto *selection = command->add_option_group(std::string{tr("Configure or restore")});
        selection->require_option(1);
        selection->add_option("--model", options->model, std::string{tr("Model ID exposed by Gale")});
        auto *restore = selection->add_flag("--restore", options->restore, std::string{tr("Restore the latest client backup")});
        command->add_option("--from", options->from, std::string{tr("Choose an older backup for --restore")})->needs(restore);
        if (std::string_view{name} == "pi" || std::string_view{name} == "opencode") {
            command->add_flag("--models-dev", options->models_dev,
                              std::string{tr("Fill missing model details from models.dev")})->excludes(restore);
            selection->add_flag("--all-models", options->all_models,
                                std::string{tr("Add all enabled Gale models except wildcard routes")});
        }
        command->add_option("--file", options->file, std::string{tr("Override the harness configuration path")});
        command->add_flag("--dry-run", options->dry_run, std::string{tr("Check the merge without writing files")});
        if (std::string_view{name} == "opencode")
            command->add_flag("--legacy", options->legacy_opencode, std::string{tr("Use OpenCode v1 provider format")})->excludes(restore);
        command->callback([&, name, options] { configureHarness(ctx, name, *options); });
    }
}

} // namespace lrcli
