#include <CLI/CLI.hpp>
#include <csignal>
#include <cstdio>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <io.h>
#else
#  include <termios.h>
#  include <unistd.h>
#endif

#include "cli_context.hpp"
#include "cli_ui.hpp"

import gale.core;

#include "cli_core.hpp"

namespace lrcli {
namespace {

std::atomic<bool> g_stop_requested{false};

extern "C" void handleSignal(int) { g_stop_requested.store(true); }

bool streamIsTty(FILE *stream) {
#if defined(_WIN32)
    return _isatty(_fileno(stream)) != 0;
#else
    return isatty(fileno(stream)) != 0;
#endif
}

#if !defined(_WIN32)
// Ctrl-C must still cancel the key prompt immediately while echo is off.
// SIGINT without SA_RESTART makes read() fail with EINTR; the handler only
// records the request so the default terminate still happens on restore.
volatile std::sig_atomic_t g_key_prompt_interrupted = 0;

extern "C" void handleKeyPromptInterrupt(int) { g_key_prompt_interrupted = 1; }
#endif

// Disables terminal echo for the lifetime of the guard and restores the saved
// mode unconditionally, including on early returns and read failures.
class EchoGuard {
public:
    EchoGuard() { disable(); }
    ~EchoGuard() { restore(); }
    EchoGuard(const EchoGuard &) = delete;
    EchoGuard &operator=(const EchoGuard &) = delete;

    bool disabled() const { return active_; }

#if !defined(_WIN32)
    bool interrupted() const { return g_key_prompt_interrupted != 0; }
#endif

private:
    void disable() {
#if defined(_WIN32)
        handle_ = GetStdHandle(STD_INPUT_HANDLE);
        if (handle_ == INVALID_HANDLE_VALUE || handle_ == nullptr) {
            return;
        }
        if (!GetConsoleMode(handle_, &saved_)) {
            return;
        }
        DWORD mode = saved_ & ~static_cast<DWORD>(ENABLE_ECHO_INPUT);
        if (SetConsoleMode(handle_, mode)) {
            active_ = true;
        }
#else
        if (tcgetattr(STDIN_FILENO, &saved_) != 0) {
            return;
        }
        termios mode = saved_;
        mode.c_lflag &= ~static_cast<tcflag_t>(ECHO);
        g_key_prompt_interrupted = 0;
        struct sigaction action {};
        action.sa_handler = handleKeyPromptInterrupt;
        sigemptyset(&action.sa_mask);
        action.sa_flags = 0;
        if (sigaction(SIGINT, &action, &saved_sigint_) != 0) return;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &mode) != 0) {
            sigaction(SIGINT, &saved_sigint_, nullptr);
            return;
        }
        active_ = true;
#endif
    }

    void restore() {
        if (!active_) {
            return;
        }
        active_ = false;
#if defined(_WIN32)
        SetConsoleMode(handle_, saved_);
#else
        tcsetattr(STDIN_FILENO, TCSANOW, &saved_);
        sigaction(SIGINT, &saved_sigint_, nullptr);
#endif
    }

#if defined(_WIN32)
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    DWORD saved_ = 0;
#else
    termios saved_{};
    struct sigaction saved_sigint_ {};
#endif
    bool active_ = false;
};

// The key is a literal local gateway secret: printable ASCII, no whitespace,
// and not starting with '$' so it can never be mistaken for an env reference.
bool isValidLocalKey(const std::string &key) {
    if (key.empty() || key.front() == '$') {
        return false;
    }
    for (const unsigned char c : key) {
        if (c < 0x21 || c > 0x7e) {
            return false;
        }
    }
    return true;
}

struct ServeOptions {
    std::string host;
    int port = -1;
    std::string tlsCertFile;
    std::string tlsKeyFile;
    // Same for server.persist_telemetry: --no-persist is the one that matters,
    // a one-off run that must leave nothing on disk.
    bool persistOn = false;
    bool persistOff = false;
    bool force = false;
    bool printConfig = false;
    bool check = false;
};

int enabledRelays(const gale::AppConfig &config) {
    return static_cast<int>(
        std::ranges::count_if(config.providers, [](const auto &p) { return p.enabled; }));
}

void runServe(Context &ctx, const ServeOptions &opts) {
    configureColor(ctx.noColor);
    const std::filesystem::path path = configPathFor(ctx);

    auto storeOpt = loadStoreAt(path);
    if (!storeOpt) {
        ctx.exitCode = kExitConfig;
        return;
    }
    gale::ConfigStore &store = *storeOpt;

    gale::AppConfig config = store.config();
    if (opts.persistOn) {
        config.server.persist_telemetry = true;
    }
    if (opts.persistOff) {
        config.server.persist_telemetry = false;
    }
    if (!opts.host.empty()) {
        config.server.host = opts.host;
    }
    if (!opts.tlsCertFile.empty()) config.server.tls_cert_file = opts.tlsCertFile;
    if (!opts.tlsKeyFile.empty()) config.server.tls_key_file = opts.tlsKeyFile;
    if (opts.port >= 0) {
        config.server.port = opts.port;
    }

    const gale::ValidationReport report = gale::validate(config);
    if (!report.issues.empty()) {
        printIssues(report, std::cerr);
    }
    if (!report.ok() && !opts.force) {
        printError(std::format("config `{}` did not pass validation ({}); refusing to serve",
                               gale::pathToUtf8(path), report.summary()));
        printHint("fix the issues above, or run `gale serve --force` to start anyway");
        ctx.exitCode = kExitConfig;
        return;
    }

    if (opts.printConfig) {
        std::println("{}", gale::toJsonString(config));
        return;
    }

    if (opts.check) {
        printInfo(std::format("{}: {} — {}", gale::pathToUtf8(path), report.summary(),
                              report.ok() ? paint("ok", "32") : paint("errors", "31")));
        std::println("listen would be {}", baseUrlOf(config));
        return;
    }

    if (!store.existsOnDisk()) {
        // Real first run only: --check / --print-config have already returned.
        // The key is written into the stored model and the live config, never
        // into a command-line override.
        const bool interactive =
            !ctx.quiet && streamIsTty(stdin) && streamIsTty(stderr);
        bool keyChosen = false;
        if (interactive) {
            std::string line;
            bool read_ok = false;
            bool interrupted = false;
            {
                EchoGuard guard;
                if (!guard.disabled()) {
                    printError(tr("cannot disable terminal echo; refusing to read the API key "
                                  "in the open"));
                    ctx.exitCode = kExitFail;
                    return;
                }
                std::cerr << '\n' << tr("first run: choose a local gateway API key") << '\n'
                          << tr("this key is for gale's own model and admin endpoints, not an upstream provider key") << '\n'
                          << tr("it is saved in plain text in the local config file") << '\n'
                          << tr("enter a key (printable ASCII, no spaces, must not start with '$'), or press Enter to skip: ")
                          << std::flush;
                read_ok = std::getline(std::cin, line) && !std::cin.eof();
#if !defined(_WIN32)
                interrupted = guard.interrupted();
#endif
            }
            std::cerr << "\n";
            if (interrupted) {
                // Terminal mode is restored; re-raise so Ctrl-C still ends the
                // process with the default SIGINT behaviour.
                std::raise(SIGINT);
            }
            if (!read_ok || interrupted) {
                printError(tr("cannot read the API key from standard input; aborting without "
                              "creating the configuration"));
                ctx.exitCode = kExitFail;
                return;
            }
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.empty()) {
                std::cerr << tr("skipped: local programs can access this gateway without a key")
                          << "\n";
            } else if (!isValidLocalKey(line)) {
                printError(tr("invalid API key: use printable ASCII without spaces and do not "
                              "start with '$'"));
                ctx.exitCode = kExitConfig;
                return;
            } else {
                store.config().server.api_key = line;
                config.server.api_key = line;
                keyChosen = true;
            }
        } else if (!ctx.quiet) {
            std::cerr << tr("no interactive terminal: the initial configuration has no "
                            "server.api_key, so local programs can access this gateway without "
                            "a key")
                      << "\n";
        }
        // A real first run creates the editable seed. Check/print above stay
        // read-only; command-line listener overrides are never saved here.
        const auto saved = store.save();
        if (!saved) {
            printError(saved.error());
            ctx.exitCode = kExitConfig;
            return;
        }
        store.setExistsOnDisk(true);
        if (keyChosen) {
            std::cerr << tr("API key saved to the local configuration") << "\n";
        }
        printNote(std::string{gale::i18n::tr("created the initial configuration")}, ctx.quiet);
    }

    gale::ProxyServer server;
    server.setConfigPath(gale::pathToUtf8(path));
    if (auto started = server.start(config); !started) {
        printError(std::format("cannot start the proxy on {}: {}", baseUrlOf(config),
                               gale::i18n::tr(started.error())));
        printHint(std::format("check for another process on that port, or change `server.port` "
                              "in {}",
                              gale::pathToUtf8(path)));
        ctx.exitCode = kExitFail;
        return;
    }

    // The port may have been kernel-assigned when the config said 0, so report
    // the address actually bound rather than the requested one.
    const std::string address = server.snapshot().base_url;

    KeyValues info;
    info.add("listen", address);
    info.add("client base", std::format("{}/v1", address));
    info.add("config", gale::pathToUtf8(path));
    info.add("relays", std::format("{} enabled of {}", enabledRelays(config),
                                   config.providers.size()));
    info.print();
    std::println("");
    printInfo(paint(std::format("point your OpenAI-compatible client at {}/v1", address), "32"));
    printNote("serving in the foreground; press Ctrl-C to stop.", ctx.quiet);
    // stdout is block-buffered when redirected to a file; without this the
    // startup block would only appear when the process exits.
    std::cout.flush();

    g_stop_requested.store(false);
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);
    // Closing the console window is not a signal on Windows; without this the
    // process is killed with the telemetry of the last interval unwritten.
    installConsoleStopHandler(&g_stop_requested);

    // Two ways to stop, and both have to end the loop. `g_stop_requested` is
    // Ctrl-C and, on Windows, a console close. `server.running()` going false is
    // the other one: `POST /__gale/shutdown` — the console's own button —
    // stops the listener from a handler thread, and with only the flag here the
    // process kept waiting on a signal that was never coming. The port was
    // closed, the health endpoint gone, and the pid file still there, which is
    // exactly what a hung proxy looks like; the documented "gracefully … and
    // terminates the proxy process" did not happen.
    while (!g_stop_requested.load() && server.running()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    if (!ctx.quiet) {
        std::println("");
    }
    printInfo("stopping…");
    server.stop();
    printInfo(paint("stopped cleanly", "32"));
}

} // namespace

void register_serve(CLI::App &root, Context &ctx) {
    auto opts = std::make_shared<ServeOptions>();
    CLI::App *sub = root.add_subcommand(
        "serve", std::string(gale::i18n::tr("Run the proxy in the foreground")));
    sub->add_option("--host", opts->host, lrcli::tr("Override server.host for this run only"));
    sub->add_option("--port", opts->port, lrcli::tr("Override server.port for this run only"));
    sub->add_option("--tls-cert", opts->tlsCertFile,
        std::string(gale::i18n::tr("PEM certificate chain absolute path for HTTPS")));
    sub->add_option("--tls-key", opts->tlsKeyFile,
        std::string(gale::i18n::tr("Unencrypted PEM private key absolute path for HTTPS")));
    CLI::Option *no_persist =
        sub->add_flag("--no-persist", opts->persistOff,
                      lrcli::tr("Do not persist counters and the request log for this run only"));
    sub->add_flag("--persist", opts->persistOn,
                  lrcli::tr("Persist counters and the request log for this run only"))
        ->excludes(no_persist);
    sub->add_flag("--force", opts->force, lrcli::tr("Run even when validate() reports errors"));
    sub->add_flag("--print-config", opts->printConfig,
                  lrcli::tr("Dump the effective config JSON and exit"));
    sub->add_flag("--check", opts->check,
                  lrcli::tr("Load and validate, then exit without binding"));
    sub->fallthrough();
    sub->callback([&ctx, opts] { runServe(ctx, *opts); });
}

} // namespace lrcli
