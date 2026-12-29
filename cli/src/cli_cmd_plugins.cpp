#include <CLI/CLI.hpp>

#include "cli_context.hpp"
#include "cli_ui.hpp"

import gale.core;
import nlohmann.json;

#include "cli_core.hpp"
#include "cli_json.hpp"

namespace lrcli {
namespace {
using json = nlohmann::json;

void running(Context &ctx, std::string_view path, std::optional<json> body = {}) {
    auto store = loadStore(ctx);
    if (!store) { ctx.exitCode = kExitConfig; return; }
    const auto address = adminBaseUrlOf(*store);
    if (address.empty()) { ctx.exitCode = kExitUnreachable; return; }
    const auto &key = store->config().server.api_key;
    const auto reply = body ? gale::adminPost(address, path, dumpJson(*body), key)
                            : gale::adminGet(address, path, key);
    auto data = json::parse(reply.body, nullptr, false);
    if (!reply.reachable) { printError(reply.error); ctx.exitCode = kExitUnreachable; return; }
    if (reply.status < 200 || reply.status >= 300) {
        printError(tr(data.is_object() && data.contains("error") && data["error"].is_object() ?
            data["error"].value("message", "Plugin operation failed") : "Plugin operation failed"));
        ctx.exitCode = kExitFail;
        return;
    }
    if (!ctx.json && data.is_object() && data.contains("cleanup_pending") && data["cleanup_pending"] == true) {
        printNote(tr("Plugin removed, but some files could not be cleaned up"), false);
    }
    if (data.is_object() && data.contains("entries") && data["entries"].is_array() && !ctx.json) {
        Table table;
        table.column(tr("PLUGIN"));
        table.column(tr("TYPE"));
        table.column(tr("VERSION"));
        table.column(tr("SOURCE"));
        for (const auto &p : data["entries"]) {
            table.row({p.value("id", ""), tr(p.value("kind", "")), p.value("version", ""), p.value("source", "")});
        }
        table.print();
        return;
    }
    if (ctx.json || !data.is_object() || !data.contains("plugins") || !data["plugins"].is_array()) {
        std::println("{}", data.is_discarded() ? reply.body : dumpJson(data, 2));
        return;
    }
    if (data.contains("supported") && data["supported"] == false) printNote(tr("This build does not include JavaScript plugins"), ctx.quiet);
    Table table;
    table.column(tr("PLUGIN"));
    table.column(tr("STATE"));
    table.column(tr("HOOKS"));
    table.column(tr("CALLS"), Align::Right);
    table.column(tr("AVG LATENCY"), Align::Right);
    table.column(tr("HOOK FAILURES"), Align::Right);
    table.column(tr("DETAIL"));
    for (const auto &p : data["plugins"]) {
        const auto error = p.value("error", "");
        const auto last_error = p.value("last_error", "");
        const auto calls = p.value("calls", std::uint64_t{0});
        const auto avg_ms = p.value("avg_ms", 0.0);
        std::string hooks_text;
        if (const auto it = p.find("hooks"); it != p.end() && it->is_array()) {
            for (const auto &h : *it) {
                if (!h.is_string()) continue;
                if (!hooks_text.empty()) hooks_text += ", ";
                hooks_text += h.get_ref<const std::string &>();
            }
        }
        const std::string detail = !error.empty() ? std::string{tr(error)} : last_error;
        table.row({p.value("id", ""),
                   tr(!error.empty() ? "load error" : p.value("enabled", false) ? "enabled" : "disabled"),
                   hooks_text.empty() ? "-" : hooks_text,
                   std::to_string(calls),
                   calls > 0 ? gale::humanMillis(avg_ms) : "-",
                   std::to_string(p.value("failures", std::uint64_t{0})),
                   detail});
    }
    table.print();
}
} // namespace

void register_plugins(CLI::App &root, Context &ctx) {
    auto *plugins = root.add_subcommand("plugin", tr("Manage JavaScript plugins"));
    plugins->require_subcommand(1);
    struct Args { std::string source, id, options; };
    auto args = std::make_shared<Args>();
    auto *add = plugins->add_subcommand("add", tr("Install from npm, GitHub, or a local file or directory (disabled)"));
    add->add_option("source", args->source, tr("npm package name, GitHub repository URL, or local ZIP, JavaScript file or directory"))->required();
    add->add_option("--id", args->id, tr("Plugin id"));
    add->callback([&, args] {
        const auto source = gale::trim(args->source);
        const auto path = gale::pathFromUtf8(source);
        std::error_code ec;
        const bool remote = gale::isRemotePluginSource(source) &&
            (source.contains("://") || !std::filesystem::exists(std::filesystem::symlink_status(path, ec)));
        auto result = remote ? gale::installRemotePlugin(configPathFor(ctx), source, args->id)
                             : gale::installLocalPlugin(configPathFor(ctx), path, args->id);
        if (!result) { printError(tr(result.error())); ctx.exitCode = kExitFail; }
        else printNote(tr("Plugin installed disabled; reload plugins and enable it after reviewing its code"), ctx.quiet);
    });
    plugins->add_subcommand("list", tr("List installed plugins"))->callback([&] { running(ctx, "/plugins"); });
    plugins->add_subcommand("market", tr("Browse the plugin marketplace"))->callback([&] { running(ctx, "/plugins/market"); });
    auto *marketInstall = plugins->add_subcommand("install", tr("Install a marketplace plugin (disabled)"));
    marketInstall->add_option("id", args->id, tr("Plugin id"))->required();
    marketInstall->callback([&, args] { running(ctx, "/plugins/market/install", json{{"id", args->id}}); });
    auto *remove = plugins->add_subcommand("remove", tr("Remove an installed plugin"));
    remove->add_option("id", args->id, tr("Plugin id"))->required();
    remove->callback([&, args] { running(ctx, "/plugins/remove", json{{"id", args->id}}); });
    plugins->add_subcommand("reload", tr("Reload local plugins"))->callback([&] { running(ctx, "/plugins/reload", json::object()); });
    for (bool enable : {true, false}) {
        auto *toggle = plugins->add_subcommand(enable ? "on" : "off", tr(enable ? "Enable a plugin" : "Disable a plugin"));
        toggle->add_option("id", args->id, tr("Plugin id"))->required();
        toggle->callback([&, args, enable] { running(ctx, "/plugins", json{{"id", args->id}, {"enabled", enable}}); });
    }
    auto *options = plugins->add_subcommand("options", tr("Set a plugin's JSON options"));
    options->add_option("id", args->id, tr("Plugin id"))->required();
    options->add_option("json", args->options, tr("JSON object"))->required();
    options->callback([&, args] {
        auto value = json::parse(args->options, nullptr, false);
        if (!value.is_object()) { printError(tr("Plugin options must be a JSON object")); ctx.exitCode = kExitConfig; return; }
        running(ctx, "/plugins", json{{"id", args->id}, {"options", std::move(value)}});
    });
}
} // namespace lrcli
