#pragma once

#ifndef GALE_DESKTOP_MODULE_BUILD
#include "autostart.hpp"
#include "logic_base.hpp"

#include <filesystem>
#include <system_error>
#endif

#ifndef LRDESKTOP_EXPORT
#define LRDESKTOP_EXPORT
#endif

LRDESKTOP_EXPORT namespace lrdesktop {

// ── command line ────────────────────────────────────────────────────────────
//
// Parsed here rather than in the module so the rules are testable without a
// window: which spellings are accepted, and — the part that has bitten before —
// that `--port 0` means "let the kernel choose" only in the one mode that can
// ask the kernel anything.
struct DesktopArgs {
    int port = 8787;
    bool port_given = false;
    bool https = false;
    // Host the gateway in this process instead of attaching to one that is
    // already listening. Only this mode can stop the listener, and only this
    // mode can report a kernel-assigned port.
    bool serve = false;
    bool quiet = false;
    bool autostart = false;
    bool no_autostart = false;
    bool autostart_status = false;
    bool help = false;
    std::string config_path;
    std::string state_dir;
    // Non-empty when the arguments do not parse; the text is the usage block.
    std::string error;
};

inline constexpr std::string_view kUsage =
    "gale-desktop [--port N] [--https] [--serve] [--quiet]\n"
    "                  [--config PATH] [--state-dir PATH]\n"
    "                  [--autostart|--no-autostart|--autostart-status] [--help]\n"
    "  --port N      loopback port of the gateway. With --serve, 0 lets the kernel\n"
    "                choose and the chosen port is printed.\n"
    "  --https       the gateway serves TLS; only changes the scheme this window uses.\n"
    "  --serve       start the gateway in this process. Without it the window attaches\n"
    "                to whatever is already listening and never stops it.\n"
    "  --quiet       do not open anything on launch (what a login entry passes).\n";

// `argv` excludes the program name.
inline DesktopArgs parseDesktopArgs(const std::vector<std::string> &argv) {
    DesktopArgs args;
    const auto number = [](std::string_view text, int &out) {
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
        return error == std::errc{} && end == text.data() + text.size();
    };
    for (std::size_t i = 0; i < argv.size(); ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--https") {
            args.https = true;
        } else if (arg == "--serve") {
            args.serve = true;
        } else if (arg == "--quiet") {
            args.quiet = true;
        } else if (arg == "--autostart") {
            args.autostart = true;
        } else if (arg == "--no-autostart") {
            args.no_autostart = true;
        } else if (arg == "--autostart-status") {
            args.autostart_status = true;
        } else if (arg == "--help" || arg == "-h") {
            args.help = true;
        } else if (arg == "--port" || arg == "--config" || arg == "--state-dir") {
            if (i + 1 >= argv.size()) {
                args.error = std::format("{} needs a value\n", arg);
                return args;
            }
            const std::string &value = argv[++i];
            if (arg == "--config") {
                args.config_path = value;
            } else if (arg == "--state-dir") {
                args.state_dir = value;
            } else {
                int port = 0;
                if (!number(value, port)) {
                    args.error = std::format("--port takes a number, not '{}'\n", value);
                    return args;
                }
                args.port = port;
                args.port_given = true;
            }
        } else {
            args.error = std::format("unknown argument '{}'\n", arg);
            return args;
        }
    }
    // 0 is a request the kernel can only answer, so it is refused where nothing
    // will ask: an attaching window that reported port 0 would build URLs for a
    // port that does not exist.
    if (args.port < 0 || args.port > 65535) {
        args.error = std::format("--port takes 0-65535, not {}\n", args.port);
        return args;
    }
    if (args.port == 0 && !args.serve) {
        args.error = "--port 0 needs --serve; nothing else can ask the kernel for one\n";
        return args;
    }
    if (args.autostart && args.no_autostart) {
        args.error = "--autostart and --no-autostart contradict each other\n";
        return args;
    }
    return args;
}

inline Label autostartLabel(AutostartState state) {
    switch (state) {
        case AutostartState::Enabled:
            return Label{"starts at sign-in", "已设置开机启动"};
        case AutostartState::Disabled:
            return Label{"does not start at sign-in", "未设置开机启动"};
        case AutostartState::Unsupported:
        default:
            return Label{"this platform has no autostart entry", "此平台没有开机启动入口"};
    }
}

// `mcpp run` / xlings subos prepends `${subosdir}/share` to `XDG_DATA_DIRS`.
// When `XDG_DATA_DIRS` was unset beforehand, GLib sees a non-empty list
// without `/usr/local/share:/usr/share`, stops using its built-in fallback,
// finds zero compiled GSettings schemas, and aborts `RunApplication()`.
// Preserve every caller-supplied entry and append existing standard data dirs
// that provide `glib-2.0/schemas/gschemas.compiled`.
inline std::optional<std::string> resolveLinuxSchemaDataDirs(
    const char *current_schema_dir,
    const char *current_data_dirs,
    const std::vector<std::string> &fallback_data_dirs = {"/usr/local/share", "/usr/share"}) {
#if defined(_WIN32)
    (void)current_schema_dir;
    (void)current_data_dirs;
    (void)fallback_data_dirs;
    return std::nullopt;
#else
    if (current_schema_dir != nullptr && *current_schema_dir != '\0') {
        return std::nullopt;
    }
    if (current_data_dirs == nullptr || *current_data_dirs == '\0') {
        return std::nullopt;
    }

    auto has_compiled_schema = [](const std::filesystem::path &data_dir) {
        std::error_code ec;
        return std::filesystem::is_regular_file(
            data_dir / "glib-2.0" / "schemas" / "gschemas.compiled", ec);
    };

    std::vector<std::string> entries;
    bool already_has_schemas = false;
    std::string_view remaining(current_data_dirs);
    while (!remaining.empty()) {
        const std::size_t colon = remaining.find(':');
        const std::string_view part = colon == std::string_view::npos
                                          ? remaining
                                          : remaining.substr(0, colon);
        if (!part.empty()) {
            entries.emplace_back(part);
            if (has_compiled_schema(std::filesystem::path(part))) {
                already_has_schemas = true;
            }
        }
        if (colon == std::string_view::npos) break;
        remaining.remove_prefix(colon + 1);
    }
    if (already_has_schemas) {
        return std::nullopt;
    }

    bool added = false;
    for (const std::string &candidate : fallback_data_dirs) {
        if (candidate.empty() || !has_compiled_schema(std::filesystem::path(candidate))) {
            continue;
        }
        if (std::ranges::find(entries, candidate) == entries.end()) {
            entries.push_back(candidate);
            added = true;
        }
    }
    if (!added) {
        return std::nullopt;
    }

    std::string joined;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (i > 0) joined.push_back(':');
        joined += entries[i];
    }
    return joined;
#endif
}

inline bool shouldAutoCheckUpdates(const char *no_update_env, bool config_check_updates) {
    if (no_update_env != nullptr && *no_update_env != '\0') {
        const std::string val = lower(no_update_env);
        if (val == "1" || val == "true" || val == "yes") {
            return false;
        }
    }
    return config_check_updates;
}


} // namespace lrdesktop
