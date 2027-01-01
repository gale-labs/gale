// The native console's window: composition, transport, and the four actions
// that write to the gateway.
//
// The rules live in `console_logic.hpp` and are tested there; this file is only
// wiring. Two conventions it keeps:
//
//   * A read is a GET and nothing else. Opening the plugin page never starts a
//     login, and reading a login status never refreshes a token.
//   * A write sends the document the gateway last returned, with one field
//     changed. Secrets are never in that document — an empty `api_key` means
//     "keep the stored one", which is what makes a rename safe.
module;
#include "tray_icon.hpp"
#include <cstdio>
#include <cstdlib>

export module gale.desktop;
import std;
import huxerui;
import gale.core;
import gale.desktop.kit;
import gale.desktop.logic_runtime;
import gale.desktop.runtime;
import gale.desktop.update_runtime;
import gale.desktop.pages;

using namespace huxerui;
using namespace lrdesktop;

namespace {

// The gateway this process hosts, or nothing when the window attached to one
// somebody else started. Held in a unique_ptr so a failed start leaves no
// half-constructed server behind, and released after RunApplication returns so
// the listener outlives every window.
struct Gateway {
    std::unique_ptr<gale::ProxyServer> server;
    std::string url;

    ~Gateway() {
        if (server) server->stop();
    }
};

std::unique_ptr<Gateway> gateway;

// Read once at startup and updated by the sidebar toggle. Kept out of the
// window's own state because it is a property of the machine, not of a page.
AutostartState autostart_state = AutostartState::Disabled;

// The arguments this process was launched with, kept so the autostart button
// writes an entry that reproduces this launch instead of a bare default one.
DesktopArgs last_args;
bool needs_gateway_key = false;

// First-run setup and normal startup share the same listener path. In
// particular, --port 0 is never copied back into the saved configuration.
std::expected<void, std::string> startGateway(const gale::ConfigStore &store) {
    auto config = store.config();
    if (last_args.port_given) config.server.port = last_args.port;
    if (const auto report = gale::validate(config); !report.ok()) {
        return std::unexpected(report.summary());
    }
    auto hosted = std::make_unique<Gateway>();
    hosted->server = std::make_unique<gale::ProxyServer>();
    hosted->server->setConfigPath(gale::pathToUtf8(gale::defaultConfigPath()));
    if (auto started = hosted->server->start(config); !started) {
        return std::unexpected(started.error());
    }
    if (!store.existsOnDisk()) {
        if (auto saved = store.save(); !saved) return std::unexpected(saved.error());
    }
    options.port = hosted->server->boundPort();
    options.serving = true;
    gateway = std::move(hosted);
    return {};
}

// Core resolves the config and state paths from the environment, which is what
// makes `--config` behave exactly like the CLI's flag instead of growing a
// second resolution rule here.
void setPathEnvironment(const char *name, const std::string &value) {
    if (value.empty()) return;
#if defined(_WIN32)
    _putenv_s(name, value.c_str());
#else
    ::setenv(name, value.c_str(), 1);
#endif
}

// What a login entry has to pass to reproduce this launch: the same config and
// state directory, and --serve so the entry actually starts a gateway rather
// than opening a window onto nothing.
//
// `--quiet` is deliberately absent: every platform's writer already emits it
// (it is what makes a login launch invisible), and adding it here produced
// `--quiet --quiet` in the entry. `--port` is carried only when the user gave
// one, so an entry written from a default launch keeps following the config.
std::vector<std::string> autostartArguments(const DesktopArgs &args) {
    std::vector<std::string> out{"--serve"};
    if (args.port_given) {
        out.push_back("--port");
        out.push_back(std::to_string(args.port));
    }
    if (args.https) out.push_back("--https");
    if (!args.config_path.empty()) {
        out.push_back("--config");
        out.push_back(args.config_path);
    }
    if (!args.state_dir.empty()) {
        out.push_back("--state-dir");
        out.push_back(args.state_dir);
    }
    return out;
}

// 0 enabled, 1 disabled, 2 unsupported — a number rather than the enum because
// State compares what it holds and an int is what a button row wants anyway.
int autostartIndex(AutostartState state) {
    switch (state) {
        case AutostartState::Enabled:
            return 0;
        case AutostartState::Unsupported:
            return 2;
        case AutostartState::Disabled:
        default:
            return 1;
    }
}

bool darkMode = false;

// ── application shell: tray, window lifetime, exit ──────────────────────────
//
// Three behaviours, and the reason each one is not the obvious default:
//
//   * Closing the window hides it when a tray icon exists. The window is a view
//     of a gateway that keeps serving; making the close button stop the
//     listener would turn a UI gesture into a network outage for every client
//     already pointed at it.
//   * Without a tray there is nowhere to hide to, so closing closes. A window
//     that vanished with no icon and no process would look like a crash.
//   * Quitting stops only a gateway this process started. Attaching to one
//     somebody else started and then killing it on exit is how a desktop app
//     takes down a service it does not own.
struct ShellModel {
    std::optional<WindowHandle> window;
    // Set by Console once the window exists: reveals a deferred console so the
    // first tray activation can materialize it.
    std::function<void()> revealConsole;

    void ShowWindow() const {
        if (revealConsole) revealConsole();
        if (!window) return;
        window->Show();
        window->Activate();
    }
};

void InstallShell(ApplicationContext &context) {
    auto model = std::make_shared<ShellModel>();
    context.Provide(model);
    const ApplicationHandle application = UseApplication();
    const SystemTrayHandle tray = application.SystemTray();
    tray.OnActivate([model] { model->ShowWindow(); });
    // The icon is embedded rather than read from disk: a tray icon is the one
    // thing that has to work on a fresh checkout, where no resource step has run
    // and no file sits beside the binary. An invalid payload is caught rather
    // than thrown because a bad icon must not abort startup — the window still
    // works, and the close button falls back to closing.
    try {
        Bytes icon;
        icon.reserve(kTrayIconPng.size());
        for (const unsigned char value : kTrayIconPng) {
            icon.push_back(static_cast<std::byte>(value));
        }
        tray.Show(ImageAsset::FromEncoded(std::move(icon)),
                  {.tooltip = "gale",
                   .menu =
                       {
                           MenuItem(tr({"Show window", "显示窗口"}), [model] { model->ShowWindow(); }),
                           MenuSection{},
                           MenuItem(tr({"Quit", "退出"}),
                                    [application] { application.Quit(); }),
                       }});
    } catch (const std::exception &error) {
        std::fprintf(stderr, "gale-desktop: no tray icon: %s\n", error.what());
    }
}

// The sidebar. Fixed width, brand header, one gateway status card, the six
// destinations, and a dock of window-level controls at the bottom.
//
// The status card is the answer to "is this thing running and where", which is
// the first question anybody opening the window has. It is a card rather than a
// line of text because it is also the copy target for the base URL.
[[huxerui::composable]]
View Sidebar(State<std::size_t> selected, State<bool> dark, State<bool> chinese,
             State<std::array<std::size_t, 3>> counts, State<int> warnings,
             State<GatewayState> gateway, State<std::string> key,
             State<UpdateSnapshot> update_state, std::vector<PluginPage> plugin_pages,
             std::function<void()> on_service,
             std::function<void()> on_open_updates) {
    const ThemeSpec &theme = UseTheme();
    const ApplicationHandle application = UseApplication();
    const auto clipboard = application.Clipboard();
    auto toast = UseToast();

    std::vector<NavigationItem> items;
    const std::array<Ico, 6> icons{Ico::Overview, Ico::Providers, Ico::Routes, Ico::Logs,
                                   Ico::Plugins, Ico::Settings};
    for (std::size_t i = 0; i < pages.size(); ++i) {
        std::string label = tr(pages[i]);
        const int slot = i == 1 ? 0 : i == 2 ? 1 : i == 4 ? 2 : -1;
        if (slot >= 0 && counts->at(static_cast<std::size_t>(slot)) > 0) {
            label += std::format("  {}", counts->at(static_cast<std::size_t>(slot)));
        } else if (i == 5 && warnings.Get() > 0) {
            label += std::format("  ({})", warnings.Get());
        }
        items.emplace_back(ImageVariant{icon(icons[i])}, label);
    }
    // One destination per plugin that declared `ui.page`, after the fixed six.
    // The icon is generic: a plugin cannot ship artwork.
    for (const auto &page : plugin_pages) {
        items.emplace_back(ImageVariant{icon(Ico::Plugins)}, page.title);
    }

    const std::string endpoint = consoleUrl(options.https, options.port, "/v1");

    View brand = Row {
        glyph(Ico::Logo, 18.0F, theme.colors.on_surface),
        BodyStrong("gale").With(Grow()),
        Caption(std::format("v{}", gale::kVersion)),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center),
           Padding(EdgeInsets::Symmetric(4.0F, 2.0F)));

    // Keep sidebar status height identical across Online / AuthRequired / Offline
    // so NavigationPane destinations never shift downward while connecting.
    const GatewayState reach = gateway.Get();
    const ToneRole reach_role =
        reach == GatewayState::Offline ? ToneRole::Error : ToneRole::Warn;

    View status = InsetSurface(
        Column {
            Row {
                reach != GatewayState::Online
                    ? View{StatusTag(std::string{tr(gatewayLabel(reach))}, reach_role)}
                    : View{Caption(options.serving ? tr({"Local endpoint", "本地接口"})
                                                   : tr({"Attached endpoint", "外部接口"}))},
                Spacer().With(Grow(1.0F)),
                CompactIconBtn(
                    IconButton(ImageVariant{icon(Ico::Copy)},
                               tr({"Copy endpoint URL", "复制本地接口地址"}))
                        .With(Tooltip(tr({"Copy endpoint URL", "复制本地接口地址"})))
                        .OnClick([=] {
                            clipboard->WriteText(endpoint);
                            toast.Show(tr({"Endpoint copied", "已复制本地接口地址"}));
                        })),
            }.With(Frame{.min_height = 24.0F}, Spacing(6.0F),
                   CrossAlign(CrossAxisAlignment::Center)),
            MonoLine(endpoint, kFontSmall, theme.colors.on_surface),
        }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)));

    View dock = Row {
        IconButton(ImageVariant{icon(dark.Get() ? Ico::Sun : Ico::Moon)},
                   dark.Get() ? tr({"Light mode", "浅色模式"}) : tr({"Dark mode", "深色模式"}))
            .With(Tooltip(dark.Get() ? tr({"Switch to light mode", "切换到浅色模式"})
                                     : tr({"Switch to dark mode", "切换到深色模式"})))
            .OnClick([dark] { dark = !dark.Get(); }),
        IconButton(ImageVariant{icon(Ico::Globe)},
                   chinese.Get() ? std::string{"Switch to English"} : std::string{"切换到中文"})
            .With(Tooltip(chinese.Get() ? std::string{"Switch to English"}
                                        : std::string{"切换到中文"}))
            .OnClick([chinese] {
                setLanguage(!chinese.Get());
                chinese = !chinese.Get();
            }),
        IconButton(ImageVariant{icon(Ico::Sliders)}, tr({"Service control", "服务控制"}))
            .With(Tooltip(tr({"Reload, reset, or shut down the gateway",
                              "重新加载、重置统计或关闭网关"})))
            .OnClick(on_service),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center));

    Views sidebar;
    sidebar.Add(brand);
    sidebar.Add(status);
    sidebar.Add(NavigationPane(std::move(items), selected, true)
                    .OnChanged([selected](std::size_t index) { selected = index; }));
    sidebar.Add(Spacer().With(Grow(1.0F)));
    if (const UpdateSnapshot &up = update_state.Get(); up.checked && up.info.update_available) {
        sidebar.Add(
            InsetSurface(
                Row {
                    glyph(Ico::Download, 14.0F, theme.colors.primary),
                    Caption(std::format("{} {}", tr({"Update", "新版"}), up.info.tag))
                        .With(Grow()),
                    TextBtn(Button(tr({"Inspect", "查看"})).OnClick(on_open_updates)),
                }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)))
                .Key("sidebar-update-banner"));
    }
    sidebar.Add(Hairline());
    sidebar.Add(Row {
        Caption(tr({"Start at login", "开机自启"})).With(Grow()),
        Switch(autostart_state == AutostartState::Enabled)
            .With(Enabled(autostart_state != AutostartState::Unsupported),
                  Semantics{.label = tr({"Start at login", "开机自启"})})
            .OnChanged([](bool value) {
                autostart_state = value
                                      ? enableAutostart(autostartArguments(last_args)).state
                                      : disableAutostart().state;
            }),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center),
           Padding(EdgeInsets::Symmetric(2.0F, 0.0F))));
    sidebar.Add(dock);

    return Column { std::move(sidebar) }.With(Frame{.width = 228.0F}, Padding(12.0F), Spacing(10.0F),
           Background(theme.colors.surface_container_low));
}

// Reload, reset, shutdown and the admin key. Every one of these is a button that
// changes the running gateway rather than the file, so each says what it does
// and the two that destroy state ask first.
[[huxerui::composable]]
View ServiceCard(State<bool> open, State<std::string> key, std::function<void()> on_changed) {
    auto http = UseService<HttpClient>();
    auto busy = UseState(false);
    auto report = UseState(std::string{});
    auto confirm = UseState(std::string{});
    auto draft = UseState(TextEditingValue::FromText(""));
    auto tasks = UseTaskScope();
    const std::string credential = key;

    const auto post = [=](std::string path, std::string label) {
        if (busy) {
            return;
        }
        busy = true;
        report = std::string{};
        confirm = std::string{};
        tasks.Launch([=]() -> Task<void> {
            Reply reply = co_await send(*http, credential, HttpMethod::Post, std::move(path));
            busy = false;
            report = reply.ok() ? std::format("{} · {}", label, tr({"done", "已完成"}))
                                : reply.reachable() ? formatSaveReply(reply.status, reply.body)
                                                    : reply.transport_error;
            if (reply.ok()) {
                on_changed();
            }
        });
    };

    const auto armed = [=](std::string id, std::string label, std::string path) -> View {
        if (confirm.Get() != id) {
            return DangerBtn(
                Button(std::move(label)).With(Enabled(!busy)).OnClick([=] { confirm = id; }),
                true);
        }
        return Row {
            Caption(tr({"This cannot be undone.", "此操作无法撤销。"})),
            DangerBtn(
                Button(tr({"Confirm", "确认"})).With(Enabled(!busy)).OnClick([=] {
                    post(std::move(path), label);
                }),
                true),
            OutlinedBtn(Button(tr({"Cancel", "取消"})).OnClick([confirm] {
                confirm = std::string{};
            }), true),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
    };

    return DialogCard(Column {
        SectionTitle(tr({"Service control", "服务控制"}),
                     tr({"Applies to the running gateway without editing config.json",
                         "作用于运行中的网关，不修改配置文件"})),
        Row {
            OutlinedBtn(Button(tr({"Reload config", "重新加载配置"})).With(Enabled(!busy)).OnClick([=] {
                post("/reload", tr({"Reload config", "重新加载配置"}));
            })),
            armed("reset", tr({"Reset statistics", "重置统计"}), "/reset-stats"),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        options.serving ? armed("stop", tr({"Shut down gateway", "关闭网关"}), "/shutdown")
                        : View{Caption(tr({"Attached to an external gateway; shutdown is disabled here.",
                                           "当前连接的是外部网关，不在此处关闭。"}))},
        Hairline(),
        TextField(draft)
            .Secure(true)
            .Label(tr({"Gateway API key", "网关密钥"}))
            .OnChanged([draft](const TextEditingValue &value) { draft = value; }),
        Row {
            Button(tr({"Save key", "保存密钥"}))
                .With(Enabled(!busy && !draft->text.empty()))
                .OnClick([=] {
                    key = draft->text;
                    draft = TextEditingValue::FromText("");
                }),
            DangerBtn(Button(tr({"Clear key", "清除密钥"})).With(Enabled(!key->empty())).OnClick([key] {
                key = std::string{};
            }), false),
            Spacer().With(Grow(1.0F)),
            OutlinedBtn(Button(tr({"Close", "关闭"})).OnClick([open] { open = false; })),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        report->empty() ? View{} : Caption(report.Get()),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

[[huxerui::composable]]
View Console(State<bool> dark, State<bool> chinese) {
    auto setup = UseState(needs_gateway_key);
    auto setup_error = UseState(std::string{});
    auto selected = UseState<std::size_t>(0);
    auto settings_section = UseState<std::size_t>(
        static_cast<std::size_t>(SettingsSection::Connection));
    auto key = UseState(std::string{});
    auto counts = UseState(std::array<std::size_t, 3>{});
    auto warnings = UseState(0);
    auto plugin_pages = UseState(std::vector<PluginPage>{});
    auto gateway = UseState(GatewayState::Online);
    auto service = UseState(false);
    auto update_state = UseState(UpdateSnapshot{});
    auto update_runtime = UseState(std::make_shared<UpdateRuntime>());
    auto update_tasks = UseTaskScope();
    auto toast = UseToast();
    const ThemeSpec &theme = UseTheme();
    const ApplicationHandle application = UseApplication();
    const WindowHandle window = UseWindow();
    const auto model = UseService<ShellModel>();
    const bool tray_available = application.SystemTray().IsAvailable();
    // `--quiet` with a tray starts hidden; defer building the sidebar and pages
    // until the first reveal so the native initial hide is not fighting heavy
    // composition. Once true it stays true, so drafts survive hide/show.
    auto ready = UseState(!last_args.quiet || !tray_available);

    const auto watchUpdate = [=]() {
        const auto runtime = update_runtime.Get();
        update_tasks.Launch([=]() -> Task<void> {
            std::uint64_t seen = update_state->generation;
            while (true) {
                const UpdateSnapshot snap = runtime->snapshot();
                if (snap.generation != seen) {
                    seen = snap.generation;
                    update_state = snap;
                    if (snap.restart_required) {
                        toast.Show(tr({"Update ready; restarting...", "更新已就绪，正在重启…"}));
                        co_await Delay(std::chrono::milliseconds(400));
                        application.Quit();
                        co_return;
                    }
                }
                if (!snap.checking && !snap.installing) {
                    co_return;
                }
                co_await Delay(std::chrono::milliseconds(120));
            }
        });
    };

    const auto currentUpdatePrefs = [=]() -> UpdatePreferences {
        UpdatePreferences prefs;
        if (auto store = gale::ConfigStore::load(gale::defaultConfigPath())) {
            const auto &s = store->config().server;
            prefs.china_mirror = s.china_mirror;
            prefs.channel = s.update_channel;
            prefs.source = s.update_source;
            prefs.mirror = s.update_mirror;
        }
        return prefs;
    };

    const auto triggerCheck = [=](bool silent) {
        launchUpdateCheck(update_runtime.Get(), silent, currentUpdatePrefs());
        watchUpdate();
    };

    const auto triggerInstall = [=]() {
        const UpdateSnapshot snap = update_state.Get();
        if (!snap.checked || !snap.info.update_available || !snap.info.asset_available) {
            return;
        }
        launchUpdateInstall(update_runtime.Get(), snap.info, appExecutablePath(),
                            autostartArguments(last_args), currentUpdatePrefs().mirror);
        watchUpdate();
    };

    // Silent background update check once on startup when enabled.
    Lifecycle([=] {
        const char *no_check = std::getenv("GALE_NO_UPDATE_CHECK");
        if (shouldAutoCheckUpdates(no_check, options.auto_check_updates)) {
            triggerCheck(true);
        }
    });

    // The tray handler has no composition context, so the handle it needs is
    // published here for the lifetime of this window and cleared on unmount.
    Lifecycle([model, window, ready] {
        model->window = window;
        model->revealConsole = [ready] { ready = true; };
        return [model] {
            model->window.reset();
            model->revealConsole = nullptr;
        };
    });

    // Close hides instead of quitting, but only while there is an icon to come
    // back from. Without one, hiding would leave a running process with no
    // window, no icon and no way to reach either — indistinguishable from a
    // crash. Returning false lets the platform close for real, which stops the
    // gateway this process started.
    window.OnCloseRequest(
        [window, tray_available, setup] {
            if (!tray_available || setup.Get()) {
                return false;
            }
            window.Hide();
            return true;
        },
        tray_available);

    // `--quiet` is what a login entry passes: start in the tray without
    // stealing focus from whatever the user is doing. It is ignored when there
    // is no tray, because the window is then the only thing to show.
    Lifecycle(
        [window, tray_available] {
            if (tray_available && last_args.quiet) {
                window.Hide();
            }
        },
        tray_available);

    if (setup.Get()) {
        return FirstKey([=](std::string chosen) {
            if (!setup.Get()) return;
            // The prompt may have been open while another instance started.
            auto store = gale::ConfigStore::load(gale::defaultConfigPath());
            if (!store || store->existsOnDisk()) {
                setup_error = tr({"Configuration changed. Restart Gale to reload it.",
                                  "配置已变更，请重启 Gale 重新加载。"});
                return;
            }
            store->config().server.api_key = chosen;
            if (auto result = startGateway(*store); !result) {
                setup_error = tr({"Could not start the gateway: ", "网关启动失败："}) + result.error();
                return;
            }
            key = std::move(chosen);
            needs_gateway_key = false;
            setup = false;
        }, setup_error.Get());
    }

    // Deferred while hidden behind a tray; without a tray the window is the
    // only surface, so never return blank in that case.
    if (!ready.Get() && tray_available) {
        return View{};
    }

    // Reading `chinese` is what subscribes this scope to the language toggle:
    // every page below is re-invoked with fresh `tr()` results when it changes.
    (void)chinese.Get();

    return Row {
        Sidebar(selected, dark, chinese, counts, warnings, gateway, key, update_state,
                plugin_pages.Get(),
                [service] { service = true; },
                [selected, settings_section] {
                    settings_section = static_cast<std::size_t>(SettingsSection::Updates);
                    selected = std::size_t{5};
                }),
        Divider(Axis::Vertical),
        PageView(selected, key, counts, warnings, plugin_pages, gateway, settings_section, update_state,
                 [selected](std::size_t page) { selected = page; },
                 [triggerCheck] { triggerCheck(false); },
                 triggerInstall)
            .Key(selected.Get()),
    }
        .With(CrossAlign(CrossAxisAlignment::Stretch), Background(theme.colors.surface))
        .With(Dialog{
            .visible = service.Get(),
            .content = [=]() -> View {
                return ServiceCard(service, key, [counts, warnings] {
                    counts = std::array<std::size_t, 3>{};
                    warnings = 0;
                });
            },
            .on_dismiss_request = [=] { service = false; },
        });
}

View App() {
    auto dark = UseState(darkMode);
    auto chinese = UseState(languageFlag());
    darkMode = dark.Get();
    return Theme {md3Definition(dark.Get()), Console(dark, chinese)};
}

const Application application{
    App,
    {.window = {.title = "gale", .initial_size = {1140.0F, 740.0F},
                .minimum_size = Size{760.0F, 480.0F}},
     .show_debug_overlay = false,
     .application_hooks = {InstallShell}}};

} // namespace

// Returns an exit code, or -1 to mean "now run the window". Actions that must
// work on a machine with no display — --help, --autostart-status, a listener
// that cannot bind — finish here instead of opening a window nobody can see.
export int configureDesktop(int argc, char **argv) {
    std::vector<std::string> rest;
    rest.reserve(static_cast<std::size_t>(argc > 0 ? argc - 1 : 0));
    for (int i = 1; i < argc; ++i) rest.emplace_back(argv[i]);
    const DesktopArgs args = parseDesktopArgs(rest);
    last_args = args;

    if (!args.error.empty()) {
        std::fprintf(stderr, "gale-desktop: %s", args.error.c_str());
        std::fputs(kUsage.data(), stderr);
        return 2;
    }
    if (args.help) {
        std::fputs(kUsage.data(), stdout);
        return 0;
    }

    setExecutablePath(gale::pathFromUtf8(argv[0]));
    // Set before the defaults are resolved, so `--config` and `--state-dir`
    // reach the same resolution the CLI uses and a login entry reproduces the
    // paths it was created with.
    if (!args.config_path.empty()) setPathEnvironment("GALE_CONFIG", args.config_path);
    if (!args.state_dir.empty()) setPathEnvironment("GALE_STATE_DIR", args.state_dir);
    const std::filesystem::path config_path = gale::defaultConfigPath();
    const std::filesystem::path state_dir = gale::defaultStateDir();

    // Decided before a port is bound: asking "is autostart on?" must work while
    // another instance holds the port.
    if (args.autostart_status) {
        const AutostartStatus status = queryAutostart();
        std::printf("%s\n", tr(autostartLabel(status.state)));
        if (!status.path.empty()) std::printf("%s\n", status.path.c_str());
        if (!status.message.empty()) std::fprintf(stderr, "gale: %s\n", status.message.c_str());
        return status.state == AutostartState::Unsupported ? 1 : 0;
    }
    if (args.autostart || args.no_autostart) {
        const AutostartStatus status =
            args.autostart ? enableAutostart(autostartArguments(args)) : disableAutostart();
        std::printf("%s: %s\n", tr(autostartLabel(status.state)), status.path.c_str());
        if (!status.message.empty()) std::fprintf(stderr, "gale: %s\n", status.message.c_str());
        if (status.state == AutostartState::Unsupported) return 1;
        // Falls through: setting autostart is a one-time action, and the user who
        // typed it expects the application to come up afterwards.
    }
    autostart_state = queryAutostart().state;
#if defined(__linux__)
    if (const auto updated = resolveLinuxSchemaDataDirs(
            std::getenv("GSETTINGS_SCHEMA_DIR"), std::getenv("XDG_DATA_DIRS"))) {
        setPathEnvironment("XDG_DATA_DIRS", *updated);
    }
#endif

    options.https = args.https;
    options.port = args.port;
    if (!args.serve) {
        return -1;
    }

    // ── host the gateway ──────────────────────────────────────────────────
    auto store = gale::ConfigStore::load(config_path);
    if (!store) {
        std::fprintf(stderr, "gale: %s\n", store.error().c_str());
        return 1;
    }
    options.auto_check_updates = store->config().server.check_updates;
    if (!store->existsOnDisk()) {
        needs_gateway_key = true;
        last_args.quiet = false;
        return -1;
    }
    if (const auto started = startGateway(*store); !started) {
        std::fprintf(stderr, "gale: %s\n", started.error().c_str());
        return 1;
    }
    return -1;
}

export void shutdownDesktop() {
    // Runs after RunApplication returns, so the listener outlives every window
    // and a reload of the window never sees a closed port.
    gateway.reset();
}

