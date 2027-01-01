export module gale.desktop.pages;
import std;
import huxerui;
import gale.core;
import gale.desktop.logic;
import gale.desktop.kit;
import gale.desktop.runtime;
import gale.desktop.page_loader;
import gale.desktop.update_runtime;
import gale.desktop.overview;
import gale.desktop.logs;
import gale.desktop.providers;
import gale.desktop.routes;
import gale.desktop.plugins;
import gale.desktop.settings;

using namespace huxerui;
using namespace lrdesktop;

namespace {
// The key is asked for once, in place, rather than behind a dialog: the page
// underneath is already drawn and only its data is missing.
[[huxerui::composable]]
View KeyPrompt(State<std::string> key, std::function<void()> on_connected, std::string message) {
    const ThemeSpec &theme = UseTheme();
    auto input = UseState(TextEditingValue::FromText(""));
    auto reveal = UseState(false);
    return Column {
        Spacer(),
        Row {
            Spacer(),
            Card(Column {
                SectionTitle(tr({"Connect to Gale gateway", "连接到 Gale 网关"}),
                             std::string{message}),
                TextField(input)
                    .Secure(!reveal.Get())
                    .Label(tr({"Gateway API key", "网关密钥"}))
                    .TrailingIcon(ImageVariant{icon(reveal.Get() ? Ico::EyeOff : Ico::Eye)},
                                  reveal.Get() ? tr({"Hide key", "隐藏密钥"})
                                               : tr({"Show key", "显示密钥"}))
                    .OnTrailingIconClick([reveal] { reveal = !reveal.Get(); })
                    .OnChanged([input](const TextEditingValue &value) { input = value; }),
                Button(tr({"Connect gateway", "连接网关"}))
                    .With(Enabled(!input->text.empty()), Align(HorizontalAlignment::Stretch))
                    .OnClick([=] {
                        key = input->text;
                        input = TextEditingValue::FromText("");
                        on_connected();
                    }),
                Caption(tr({"Set or check server.api_key in config.json.",
                            "可在配置文件 server.api_key 中查看或修改密钥。"})),
            }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)))
                .With(Frame{.width = 440.0F, .max_width = 440.0F}),
            Spacer(),
        }.With(CrossAlign(CrossAxisAlignment::Center)),
        Spacer(),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
}
} // namespace

export [[huxerui::composable]]
View FirstKey(std::function<void(std::string)> start, std::string error) {
    auto input = UseState(TextEditingValue::FromText(""));
    auto reveal = UseState(false);
    const auto clipboard = UseApplication().Clipboard();
    auto toast = UseToast();
    const std::string &text = input->text;
    const bool valid = !text.empty() && text.front() != '$' &&
        std::all_of(text.begin(), text.end(),
                    [](unsigned char c) { return c > 0x20 && c < 0x7f; });
    const std::string hint = tr({"Protect the model and admin APIs with a local key, not your provider key. Saved in plain text in config.json.",
                                 "本地模型与管理接口使用此密钥，不是上游中转站凭据。密钥以明文保存在本地配置文件。"});
    return Column {
        Spacer(),
        Row {
            Spacer(),
            Card(Column {
                SectionTitle(tr({"Set local gateway key", "设置本地网关密钥"}), hint),
                TextField(input)
                    .Secure(!reveal.Get())
                    .Label(tr({"Gateway API key", "网关密钥"}))
                    .TrailingIcon(ImageVariant{icon(reveal.Get() ? Ico::EyeOff : Ico::Eye)},
                                  reveal.Get() ? tr({"Hide key", "隐藏密钥"})
                                               : tr({"Show key", "显示密钥"}))
                    .OnTrailingIconClick([reveal] { reveal = !reveal.Get(); })
                    .OnChanged([input](const TextEditingValue &value) { input = value; }),
                Row {
                    OutlinedBtn(Button(tr({"Generate key", "生成密钥"}))
                                    .OnClick([input] { input = TextEditingValue::FromText(generateAdminKey()); }),
                                true),
                    OutlinedBtn(Button(tr({"Copy key", "复制密钥"}))
                                    .With(Enabled(valid && clipboard->SupportsSynchronousText()))
                                    .OnClick([clipboard, toast, input] {
                                        if (clipboard->WriteText(input->text)) {
                                            toast.Show(tr({"Key copied", "已复制密钥"}));
                                        }
                                    }),
                                true),
                }.With(Spacing(8.0F)),
                Caption(tr({"Printable ASCII only, no spaces, must not start with '$'.",
                            "仅允许可打印 ASCII 字符，不能含空格，且不能以 '$' 开头。"})),
                error.empty() ? View{} : Caption(error),
                Button(tr({"Save and start", "保存并启动"}))
                    .With(Enabled(valid), Align(HorizontalAlignment::Stretch))
                    .OnClick([start, input] { start(input->text); }),
                TextBtn(Button(tr({"Skip: allow access without a key", "跳过，允许无密钥访问"}))
                            .OnClick([start] { start(std::string{}); })),
            }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)))
                .With(Frame{.width = 440.0F, .max_width = 440.0F}),
            Spacer(),
        }.With(CrossAlign(CrossAxisAlignment::Center)),
        Spacer(),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
}

export [[huxerui::composable]]
View PageView(std::size_t index, State<std::string> key, State<std::array<std::size_t, 3>> counts,
              State<int> warnings, State<std::vector<PluginPage>> plugin_page_list,
              State<GatewayState> gateway,
              State<std::size_t> settings_section, State<UpdateSnapshot> update_state,
              std::function<void(std::size_t)> on_navigate,
              std::function<void()> on_check_update,
              std::function<void()> on_install_update) {
    auto data = UseState(PageData{});
    auto busy = UseState(true);
    auto revision = UseState(0);
    auto edit = UseState(ProviderEditor{});
    auto route_edit = UseState(RouteEditor{});
    auto harness_open = UseState(false);
    auto route_removal = UseState(RouteRemoval{});
    auto route_query = UseState(std::string{});
    auto route_status = UseState(std::string{});
    auto route_search = UseState(TextEditingValue{});
    auto cache_report = UseState(std::string{});
    auto config_open = UseState(false);
    auto logs_paused = UseState(false);
    auto install = UseState(PluginInstall{});
    auto options_edit = UseState(PluginOptions{});
    auto plugin_removal = UseState(PluginRemoval{});
    auto plugin_tab = UseState<std::size_t>(0);
    auto plugin_query = UseState(std::string{});
    auto plugin_search = UseState(TextEditingValue{});
    auto market_query = UseState(std::string{});
    auto market_search = UseState(TextEditingValue{});
    auto market_kind = UseState(std::string{"all"});
    auto market = UseState(MarketCatalog{});
    auto market_busy = UseState(true);
    auto mapping = UseState(MappingPreview{});
    auto mapping_open = UseState(false);
    auto flow = UseState(LoginFlow{});
    auto query = UseState(std::string{});
    auto outcome = UseState(std::string{"all"});
    auto level = UseState(std::string{"all"});
    auto kind = UseState(std::string{"all"});
    auto provider_filter = UseState(std::string{});
    auto provider_status = UseState(std::string{});
    auto provider_group = UseState(std::string{});
    auto provider_removal = UseState(ProviderRemoval{});
    auto token_open = UseState(false);
    auto uptime_boost = UseState(0.0);
    auto selected_log = UseState<std::size_t>(std::numeric_limits<std::size_t>::max());
    auto log_detail = UseState(LogDetail{});
    auto log_seq = UseState<std::uint64_t>(0);
    auto log_generation = UseState(std::string{});
    auto drafts = UseState(SettingDrafts{});
    auto saving = UseState(false);
    auto cache_confirm = UseState(false);
    auto show_key = UseState(false);
    auto toast = UseToast();
    auto tasks = UseTaskScope();
    // Resolved during composition, not inside the coroutine: UseService reads the
    // composition context, which a resumed Task no longer has.
    const auto http = UseService<HttpClient>();
    // Subscribed during composition so a background/foreground switch restarts
    // the timers below. Inactive windows keep polling: they are still visible.
    const bool background = UseWindow().LifecycleState() == WindowLifecycleState::Background;
    const auto picker = UseService<FilePicker>();
    const auto clipboard = UseApplication().Clipboard();
    const std::string credential = key;
    const File export_directory = UseApplication().Directories().temporary_directory;

    // The sidebar counts and its warning row are derived from whatever page is
    // loaded, not from the page itself: Providers, Routes and Plugins each read
    // the same config, so one snapshot feeds all three badges.
    const auto publish = [=](const PageData &page) {
        counts = std::array<std::size_t, 3>{page.providers.size(), page.routes.size(),
                                            page.plugins.size()};
        warnings = static_cast<int>(page.issues.size()) +
                   (page.overview.breakers_open > 0 ? 1 : 0);
        gateway = gatewayState(page);
        // The sidebar draws one destination per plugin page. Publishing here
        // keeps the list and the page bodies from disagreeing after a reload.
        if (!page.config_json.empty() && page.plugin_pages != plugin_page_list.Get()) {
            plugin_page_list = page.plugin_pages;
        }
    };

    Lifecycle(
        [=] {
            busy = true;
            auto job = tasks.Launch([=]() -> Task<void> {
                PageData loaded = co_await loadPage(*http, credential, index);
                if (loaded.valid && index >= 6 && index - 6 < plugin_page_list->size()) {
                    const std::string owner = plugin_page_list.Get()[index - 6].id;
                    for (auto &plugin : loaded.plugins) {
                        if (plugin.id != owner || !plugin.management) continue;
                        Reply accounts = co_await send(*http, credential, HttpMethod::Get,
                                                       "/plugins/" + owner + "/accounts");
                        if (!accounts.ok() || !readAccounts(plugin, accounts.body)) {
                            loaded.valid = false;
                            loaded.error = tr({"Cannot load plugin accounts", "无法加载插件账号"});
                        }
                    }
                }
                if (loaded.valid && loaded.config_json.empty() && (index == 0 || index == 4)) {
                    Reply config = co_await send(*http, credential, HttpMethod::Get, "/config");
                    if (config.status == 200) plugin_page_list = parsePage(1, config.status, config.body).plugin_pages;
                }
                publish(loaded);
                if (index == 3 && loaded.valid) {
                    log_generation = loaded.log_generation;
                    log_seq = nextLogCursor(0, loaded);
                }
                data = std::move(loaded);
                busy = false;
            });
            return [job] { job.Cancel(); };
        },
        index, revision, credential);

    const bool market_open = index == 4 && plugin_tab.Get() == 1 && data->valid;
    Lifecycle([=]() -> std::function<void()> {
        if (!market_open) return [] {};
        market_busy = true;
        auto job = tasks.Launch([=]() -> Task<void> {
            const Reply reply = co_await send(*http, credential, HttpMethod::Get, "/plugins/market");
            market = parseMarket(reply.status, reply.body, {});
            market_busy = false;
        });
        return [job] { job.Cancel(); };
    }, market_open, revision, credential);

    // The overview reads like a live dashboard, so it refreshes on its own. It
    // polls `loadPage(0)`, which is the same snapshot the initial load takes —
    // status plus `/v1/models` — so a model that was just routed appears without
    // a manual refresh. Stopped while another page is open: nothing on screen
    // would change, and the gateway is not asked for numbers nobody reads.
    Lifecycle(
        [=]() -> std::function<void()> {
            if (background) return [] {};
            auto job = tasks.Launch([=]() -> Task<void> {
                if (index != 0) co_return;
                while (true) {
                    co_await Delay(std::chrono::milliseconds(2500));
                    if (busy.Get() || shouldPauseOverviewPoll(data.Get())) continue;
                    PageData fresh = co_await loadPage(*http, credential, 0);
                    if (!fresh.error.empty()) {
                        if (data->valid) {
                            gateway = GatewayState::Offline;
                            data.Update([&fresh](PageData &state) { state.stale_error = fresh.error; });
                        } else {
                            publish(fresh);
                            data = std::move(fresh);
                        }
                        continue;
                    }
                    if (!fresh.valid) {
                        publish(fresh);
                        data = std::move(fresh);
                        continue;
                    }
                    fresh.stale_error.clear();
                    publish(fresh);
                    data = std::move(fresh);
                    uptime_boost = 0.0;
                }
            });
            return [job] { job.Cancel(); };
        },
        index, credential, background);

    // Uptime between polls. `uptime_sec` arrives once every 2.5 s, which makes
    // the runtime card look frozen; this ticks it forward each second locally so
    // the number moves without asking the gateway anything.
    Lifecycle(
        [=]() -> std::function<void()> {
            if (background) return [] {};
            auto job = tasks.Launch([=]() -> Task<void> {
                if (index != 0) co_return;
                while (true) {
                    co_await Delay(std::chrono::seconds(1));
                    if (!data->overview.running || !data->error.empty() || !data->stale_error.empty()) {
                        continue;
                    }
                    uptime_boost = uptime_boost.Get() + 1.0;
                }
            });
            return [job] { job.Cancel(); };
        },
        index, background);

    // Cancel the timer and any in-flight read on pause, navigation or key change.
    // Poll in place so a refresh does not unmount the filter input or list.
    //
    // The poll is incremental: it asks for what arrived after the newest entry
    // this window holds, and merges the answer into that ring. Re-reading
    // `since=0` every three seconds would re-send the whole buffer and, worse,
    // replace the list under a reader who is scrolling it.
    Lifecycle([=]() -> std::function<void()> {
        if (background) return [] {};
        auto job = tasks.Launch([=]() -> Task<void> {
            if (index != 3 || logs_paused.Get()) co_return;
            while (true) {
                co_await Delay(std::chrono::seconds(3));
                if (busy.Get()) continue;
                const std::uint64_t since = std::max(log_seq.Get(), lastLogSeq(data->logs));
                Reply reply = co_await send(*http, credential, HttpMethod::Get,
                                            logsPath(since));
                if (!reply.reachable() || reply.status != 200) continue;
                PageData fresh = parsePage(3, reply.status, reply.body);
                if (!fresh.valid) continue;
                if (shouldResetLogsPoll(log_generation.Get(), since, fresh)) {
                    const bool gen_changed = !log_generation->empty() && !fresh.log_generation.empty() &&
                                             fresh.log_generation != log_generation.Get();
                    if (gen_changed || fresh.logs.empty()) {
                        Reply tail_reply = co_await send(*http, credential, HttpMethod::Get, logsPath(0));
                        if (!tail_reply.reachable() || tail_reply.status != 200) continue;
                        PageData tail = parsePage(3, tail_reply.status, tail_reply.body);
                        if (!tail.valid) continue;
                        data.Update([&tail](PageData &state) { state.logs = std::move(tail.logs); });
                        log_generation = tail.log_generation;
                        log_seq = nextLogCursor(0, tail);
                        continue;
                    }
                }
                if (log_generation->empty() && !fresh.log_generation.empty()) {
                    log_generation = fresh.log_generation;
                }
                // A page whose seqs are all behind what is held means the
                // gateway restarted and began numbering again; `appendLogs`
                // replaces the ring in that case instead of appending.
                data.Update([&fresh](PageData &state) {
                    state.logs = appendLogs(std::move(state.logs), fresh.logs, 200);
                });
                log_seq = nextLogCursor(since, fresh);
            }
        });
        return [job] { job.Cancel(); };
    }, index, credential, logs_paused.Get(), background);

    const auto refresh = [revision] { ++revision; };
    const auto saved = [=] {
        toast.Show(tr({"Saved", "已保存"}));
        ++revision;
    };

    // Every edited row is written by one document, so the gateway sees a single
    // consistent config instead of a sequence of half-applied ones.
    const auto saveDrafts = [=] {
        if (saving || drafts->empty()) {
            return;
        }
        saving = true;
        const std::string document = data->config_json;
        const SettingDrafts pending = drafts.Get();
        tasks.Launch([=]() -> Task<void> {
            std::string body = document;
            for (const auto &[field, value] : pending) {
                std::string error;
                body = setSetting(body, field, value, error);
                if (!error.empty()) {
                    saving = false;
                    toast.Show(error);
                    co_return;
                }
            }
            Reply reply = co_await saveConfig(*http, credential, body);
            saving = false;
            if (reply.ok()) {
                drafts = SettingDrafts{};
                toast.Show(tr({"Saved", "已保存"}));
                ++revision;
            } else {
                toast.Show(reply.reachable() ? formatSaveReply(reply.status, reply.body)
                                             : reply.transport_error);
                if (reply.status == 409) {
                    ++revision;
                }
            }
        });
    };

    const bool initial_loading = busy.Get() && !data->valid && data->error.empty() && data->status == 0;
    View body = StyledScroll(
                    PageSkeleton(index).With(Padding(EdgeInsets{.right = 10.0F})))
                    .With(Grow());
    if (!initial_loading && !data->error.empty()) {
        body = ErrorText(std::format("{} · {}", tr({"Gateway unavailable", "无法连接网关"}),
                                     data->error));
    } else if (!initial_loading && (data->status == 401 || data->status == 403)) {
        body = KeyPrompt(key, refresh, tr({"The gateway asks for the key configured in server.api_key.",
                                           "网关要求 server.api_key 中配置的密钥。"}));
    } else if (!initial_loading && !data->valid) {
        body = ErrorText(std::format("{} (HTTP {})", tr({"Unexpected gateway response", "网关响应异常"}),
                                     data->status));
    } else if (!initial_loading) {
        if (index == 0) {
            // Clicking a relay's log button jumps to the log page already
            // filtered to it, so the operator lands on the answer instead of
            // repeating the search by hand.
            body = OverviewPage(data.Get(), key, token_open, harness_open, uptime_boost.Get(), on_navigate,
                                [=](std::string provider) {
                provider_filter = std::move(provider);
                query = provider_filter.Get();
                on_navigate(3);
            });
        } else if (index == 1) {
            const std::string needle = provider_filter.Get();
            const std::string wanted_status = provider_status.Get();
            const std::string wanted_group = provider_group.Get();
            // Indexes, not copies: the card writes back by position in the
            // document, and a copied vector's addresses do not point into it.
            std::vector<std::size_t> visible_providers;
            for (std::size_t i = 0; i < data->providers.size(); ++i) {
                if (filterProviders(data->providers[i], needle, wanted_status, wanted_group)) {
                    visible_providers.push_back(i);
                }
            }
            // Two columns. A card carries a name, a URL, a switch and four
            // actions; at half width each of those still fits on one line.
            Views wall;
            for (std::size_t start = 0; start < visible_providers.size(); start += 2) {
                Views pair;
                for (std::size_t k = start;
                     k < std::min(start + 2, visible_providers.size()); ++k) {
                    const std::size_t position = visible_providers[k];
                    const Provider &provider = data->providers[position];
                    pair.Add(ProviderCard(provider, position, data.Get(), key, edit,
                                          provider_removal, saved,
                                          [=](std::string plugin_id, std::string relay_id) {
                                              flow = LoginFlow{.open = true,
                                                               .provider = plugin_id,
                                                               .account = relay_id,
                                                               .id = "starting-" + relay_id};
                                          },
                                          refresh)
                                 .Key(provider.id)
                                 .With(Grow()));
                }
                if (pair.Size() == 1) {
                    // An odd last card keeps half width instead of stretching
                    // across the page and reading as a different kind of row.
                    pair.Add(Spacer().With(Grow()));
                }
                // Start alignment avoids measuring Grow cards at full row width to
                // lock a stretch height before Flow chips wrap at half width.
                wall.Add(Row { std::move(pair) }.With(Spacing(14.0F),
                                                     CrossAlign(CrossAxisAlignment::Start)));
            }
            body = Column {
                ProviderToolbar(provider_filter, provider_status, provider_group, data->providers,
                                visible_providers.size(), data->presets, edit),
                PluginPanelRows("providers", data.Get(), key, options_edit),
                visible_providers.empty()
                    ? View{EmptyState(
                          Ico::Providers,
                          data->providers.empty() ? std::string{tr({"No relays yet", "还没有中转站"})}
                                                  : std::string{tr({"Nothing matches", "没有匹配项"})},
                          data->providers.empty()
                              ? std::string{tr({"Add the first relay to start routing.",
                                                "添加第一个中转站才能开始路由。"})}
                              : std::string{tr({"Clear the search or pick another group.",
                                                "清空搜索或换一个分组。"})})}
                    : StyledScroll(
                          Column { std::move(wall) }.With(
                              Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch),
                              Padding(EdgeInsets{.right = 10.0F}))).With(Grow()),
            }.With(Spacing(12.0F), Grow(), CrossAlign(CrossAxisAlignment::Stretch));
        } else if (index == 2) {
            const std::string needle = route_query.Get();
            const std::string wanted = route_status.Get();
            std::vector<std::size_t> visible_routes;
            for (std::size_t i = 0; i < data->routes.size(); ++i) {
                if (filterRoutes(data->routes[i], needle, wanted)) {
                    visible_routes.push_back(i);
                }
            }
            const std::string policy = routingPolicyOf(data->config_json);
            Views wall;
            for (const std::size_t position : visible_routes) {
                const Route &route = data->routes[position];
                wall.Add(RouteCard(route, position, data.Get(), key, route_edit, route_removal,
                                   saved, refresh)
                             .Key(route.model));
            }
            body = Column {
                Row {
                    SearchField(route_search,
                                tr({"Search routes, relays or models...",
                                    "搜索路由、中转站或模型…"}),
                                [=](const TextEditingValue &value) {
                                    route_search = value;
                                    route_query = value.text;
                                })
                        .With(Grow()),
                    SegmentedButton({tr({"All", "全部"}), tr({"Enabled", "已启用"}),
                                     tr({"Disabled", "已停用"})},
                                    wanted == "enabled" ? 1 : wanted == "disabled" ? 2 : 0)
                        .OnChanged([=](std::size_t choice) {
                            route_status = choice == 1 ? "enabled"
                                           : choice == 2 ? "disabled"
                                                         : std::string{};
                        }),
                    TonalBtn(
                        Button(tr({"Auto-map models", "自动映射模型"}))
                            .With(Enabled(!data->providers.empty()))
                            .OnClick([=] {
                                mapping = buildMappingPreview(data->providers, data->routes);
                                mapping_open = true;
                            })),
                    Button(tr({"Add route", "新增路由"}))
                        .With(Enabled(!data->providers.empty()))
                        .OnClick([=] { route_edit = RouteEditor{.open = true, .creating = true}; }),
                }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
                Row {
                    Caption(std::format("{}  {}", tr({"Default policy", "默认策略"}), policy)),
                    TextBtn(Button(tr({"Change policy", "调整策略"}))
                                .OnClick([=] {
                                    settings_section =
                                        static_cast<std::size_t>(SettingsSection::Routing);
                                    on_navigate(5);
                                })),
                    Spacer().With(Grow()),
                    Caption(std::format("{} / {} {}", visible_routes.size(), data->routes.size(),
                                        tr({"routes", "条路由"}))),
                    data->routes.size() == visible_routes.size()
                        ? View{}
                        : View{TextBtn(Button(tr({"Clear filter", "清除筛选"})).OnClick([=] {
                              route_search = TextEditingValue{};
                              route_query = std::string{};
                              route_status = std::string{};
                          }))},
                }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
                PluginPanelRows("routes", data.Get(), key, options_edit),
                visible_routes.empty()
                    ? View{EmptyState(
                          Ico::Routes,
                          data->routes.empty() ? std::string{tr({"No routes", "暂无路由"})}
                                               : std::string{tr({"No matching routes", "没有匹配的路由"})},
                          data->routes.empty()
                              ? std::string{tr({"Map a model name to one or more relays.",
                                                "将模型名指向一个或多个中转站。"})}
                              : std::string{tr({"Clear search or status filter.",
                                                "清空搜索或切换状态筛选。"})})}
                    : View{StyledScroll(
                          Column { std::move(wall) }.With(
                              Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch),
                              Padding(EdgeInsets{.right = 10.0F}))).With(Grow())},
            }.With(Spacing(12.0F), Grow(), CrossAlign(CrossAxisAlignment::Stretch));
        } else if (index == 3) {
            const std::vector<LogLine> visible =
                filterLogs(data->logs, query.Get(), level.Get(), kind.Get(), outcome.Get());
            const bool filtered = !query->empty() || level.Get() != "all" ||
                                  kind.Get() != "all" || outcome.Get() != "all";
            body = Column {
                Card(Column {
                    LogFilters(query, level, kind, outcome, !logs_paused.Get(),
                               !data->error.empty(), logTotals(visible)),
                    Divider(),
                    Row {
                        TonalBtn(
                            Button(tr({"Export CSV", "导出 CSV"}))
                                .With(Enabled(!visible.empty() && picker->CanSaveFiles()))
                                .OnClick([=] {
                                    tasks.Launch([=]() -> Task<void> {
                                        co_await exportLogs(picker, export_directory.Child("gale-logs.csv"),
                                                            logsCsv(visible), "gale-logs.csv", "CSV",
                                                            "csv", "text/csv");
                                    });
                                }),
                            true),
                        TonalBtn(
                            Button(tr({"Export JSON", "导出 JSON"}))
                                .With(Enabled(!visible.empty() && picker->CanSaveFiles()))
                                .OnClick([=] {
                                    tasks.Launch([=]() -> Task<void> {
                                        co_await exportLogs(picker, export_directory.Child("gale-logs.json"),
                                                            logsJson(visible), "gale-logs.json", "JSON",
                                                            "json", "application/json");
                                    });
                                }),
                            true),
                        OutlinedBtn(
                            Button(tr({"Clear view", "清空视图"})).OnClick([=] {
                                logs_paused = true;
                                data.Update([](PageData &state) { state.logs.clear(); });
                            }),
                            true),
                        OutlinedBtn(
                            Button(logs_paused.Get() ? tr({"Resume refresh", "继续刷新"})
                                                     : tr({"Pause refresh", "暂停刷新"}))
                                .OnClick([=] { logs_paused = !logs_paused.Get(); }),
                            true),
                        Spacer().With(Grow()),
                        filtered ? View{TextBtn(Button(tr({"Reset filters", "重置筛选"})).OnClick([=] {
                                       query = std::string{};
                                       level = std::string{"all"};
                                       kind = std::string{"all"};
                                       outcome = std::string{"all"};
                                   }))}
                                 : View{},
                    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
                }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch))),
                visible.empty()
                    ? View{EmptyState(
                          Ico::Logs,
                          data->logs.empty() ? std::string{tr({"No requests yet", "暂无请求"})}
                                             : std::string{tr({"No matching logs", "没有匹配的日志"})},
                          data->logs.empty()
                              ? std::string{tr({"Traffic appears here once a client calls the gateway.",
                                                "客户端向网关发请求后，记录会显示在这里。"})}
                              : std::string{tr({"Clear search or status filters.",
                                                "清空搜索或切换筛选条件。"})})}
                    : View{StyledScroll(
                          Column {
                              ForEach(visible, [=](const LogLine &line) {
                                  const bool selected = log_detail->open &&
                                                        log_detail->seq == line.seq;
                                  return LogRow(line, selected, [=] {
                                      log_detail = LogDetail{.open = true, .seq = line.seq};
                                  });
                              }),
                          }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch),
                                 Padding(EdgeInsets{.right = 10.0F}))).With(Grow())},
            }.With(Spacing(12.0F), Grow(), CrossAlign(CrossAxisAlignment::Stretch));
        } else if (index == 4) {
            const std::size_t active_tab = plugin_tab.Get();
            std::vector<StringVariant> tab_labels = {
                std::format("{} ({})", tr({"Installed", "已安装"}), data->plugins.size()),
                tr({"Discover Market", "发现市场"}),
            };
            View tab_body;
            if (active_tab == 0) {
                const std::string needle = lower(plugin_query.Get());
                std::vector<std::size_t> visible;
                for (std::size_t i = 0; i < data->plugins.size(); ++i) {
                    const Plugin &plugin = data->plugins[i];
                    const std::string haystack = lower(plugin.id + " " + plugin.title + " " +
                                                       plugin.login_status + " " + plugin.error);
                    if (needle.empty() || haystack.find(needle) != std::string::npos) {
                        visible.push_back(i);
                    }
                }
                tab_body = Column {
                    SearchField(plugin_search,
                                tr({"Search plugins by id, title or login status...",
                                    "按 id、名称或登录状态搜索插件…"}),
                                [=](const TextEditingValue &value) {
                                    plugin_search = value;
                                    plugin_query = value.text;
                                }),
                    visible.empty()
                        ? View{EmptyState(
                              Ico::Plugins,
                              data->plugins.empty()
                                  ? std::string{tr({"No plugins", "没有插件"})}
                                  : std::string{tr({"Nothing matches", "没有匹配项"})},
                              data->plugins.empty()
                                  ? std::string{tr({"Install one from disk or the market.",
                                                    "可以从本地或市场安装插件。"})}
                                  : std::string{tr({"Clear the search to see every plugin.",
                                                    "清空搜索即可看到所有插件。"})})}
                        : Column {
                              ForEach(visible, [=](std::size_t i) {
                                  return PluginRow(data->plugins[i], key, flow, options_edit,
                                                   plugin_removal, saved)
                                      .Key(data->plugins[i].id);
                              }),
                          }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch));
            } else if (market_busy.Get()) {
                tab_body = Busy(tr({"Loading plugin market…", "正在加载插件市场…"}));
            } else {
                const std::vector<std::string> kinds{"all", "middleware", "provider"};
                std::vector<StringVariant> labels;
                for (const auto &item : kinds) {
                    labels.push_back(tr(marketKindLabel(item)));
                }
                std::size_t selected = 0;
                for (std::size_t i = 0; i < kinds.size(); ++i) {
                    if (kinds[i] == market_kind.Get()) {
                        selected = i;
                    }
                }
                const std::vector<std::string> active_kinds = kinds;
                std::vector<std::size_t> visible;
                for (std::size_t i = 0; i < market->entries.size(); ++i) {
                    if (marketMatches(market->entries[i], market_query.Get(), market_kind.Get())) {
                        visible.push_back(i);
                    }
                }
                tab_body = Column {
                    market->unavailable
                        ? View{ErrorText(tr({"Plugin market unavailable", "无法加载插件市场"}))}
                        : View{},
                    SearchField(market_search,
                                tr({"Search market by name, kind or source...",
                                    "按名称、类型或来源搜索插件市场…"}),
                                [=](const TextEditingValue &value) {
                                    market_search = value;
                                    market_query = value.text;
                                }),
                    SegmentedButton(std::move(labels), selected).OnChanged(
                        [=](std::size_t position) {
                            if (position < active_kinds.size()) {
                                market_kind = active_kinds[position];
                            }
                        }),
                    visible.empty() && market->unavailable
                        ? View{}
                        : visible.empty()
                        ? View{EmptyState(
                              Ico::Search,
                              tr({"Nothing matches", "没有匹配项"}),
                              tr({"Clear the search or pick another type.",
                                  "清空搜索或换一个类型。"}))}
                        : Column {
                              ForEach(visible, [=](std::size_t i) {
                                  MarketEntry entry = market->entries[i];
                                  entry.installed = std::ranges::any_of(data->plugins,
                                      [&entry](const Plugin &plugin) { return plugin.id == entry.id; });
                                  return MarketRow(entry, key, saved).Key(entry.id);
                              }),
                          }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch));
            }
            body = Column {
                Row {
                    Caption(std::format("{} {}", data->plugins.size(),
                                        tr({"installed", "个已安装"})))
                        .With(Grow()),
                    OutlinedBtn(Button(tr({"Check plugin updates", "检查插件更新"})).OnClick([=] {
                        if (busy) {
                            return;
                        }
                        busy = true;
                        tasks.Launch([=]() -> Task<void> {
                            Reply reply = co_await send(*http, credential, HttpMethod::Post,
                                                        "/plugins/check-updates",
                                                        pluginCheckUpdatesRequest(false));
                            busy = false;
                            toast.Show(reply.reachable() && reply.ok()
                                           ? tr({"Plugin updates checked", "插件更新检查完成"})
                                           : tr({"Plugin update check failed", "检查插件更新失败"}));
                            saved();
                        });
                    })),
                    OutlinedBtn(Button(tr({"Reload plugins", "重载插件"})).OnClick([=] {
                        if (busy) {
                            return;
                        }
                        busy = true;
                        tasks.Launch([=]() -> Task<void> {
                            co_await send(*http, credential, HttpMethod::Post,
                                          "/plugins/reload");
                            busy = false;
                            saved();
                        });
                    })),
                    Button(tr({"Install plugin", "安装插件"})).OnClick([=] {
                        install = PluginInstall{.open = true};
                    }),
                }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
                Tabs(std::move(tab_labels), plugin_tab)
                    .OnChanged([=](std::size_t position) { plugin_tab = position; }),
                StyledScroll(
                    Column { std::move(tab_body) }.With(Padding(EdgeInsets{.right = 10.0F}),
                                                       CrossAlign(CrossAxisAlignment::Stretch)))
                    .With(Grow()),
            }.With(Spacing(12.0F), Grow(), CrossAlign(CrossAxisAlignment::Stretch));
        } else if (index >= 6) {
            // Everything past the fixed six is a plugin's own page. Managed
            // pages share the options editor with the ordinary plugin forms.
            const auto &list = plugin_page_list.Get();
            const std::size_t slot = index - 6;
            if (slot >= list.size()) {
                body = ErrorText(tr({"This page is no longer available", "该页面已不存在"}));
            } else {
                const PluginPage owner = list[slot];
                const auto found = std::ranges::find_if(data->plugins,
                    [&owner](const Plugin &plugin) { return plugin.id == owner.id; });
                if (found == data->plugins.end() || !found->enabled || !found->error.empty()) {
                    body = ErrorText(tr({"This plugin is not available", "该插件当前不可用"}));
                } else {
                    body = PluginPageEditor(*found, key, flow, saved).Key(found->id + ":" + found->options);
                }
            }
        } else {
            // Six sections live behind a left rail. The rail is inside the page
            // so the main sidebar keeps the six top-level destinations fixed.
            const std::array<Label, 6> section_labels{
                settingsSectionLabel(SettingsSection::Connection),
                settingsSectionLabel(SettingsSection::Routing),
                settingsSectionLabel(SettingsSection::Cache),
                settingsSectionLabel(SettingsSection::Telemetry),
                settingsSectionLabel(SettingsSection::Configuration),
                settingsSectionLabel(SettingsSection::Updates),
            };
            std::vector<NavigationItem> section_items;
            for (const Label &label : section_labels) {
                section_items.emplace_back(tr(label));
            }
            if (settings_section.Get() >= section_labels.size()) {
                settings_section = std::size_t{0};
            }
            const auto current_section =
                static_cast<SettingsSection>(settings_section.Get());

            Views banner;
            if (!data->issues.empty()) {
                banner.Add(Row {
                    StatusTag(std::format("{} {}", data->issues.size(),
                                          tr({"validation issues", "项配置问题"})),
                              ToneRole::Warn),
                });
                for (const auto &issue : data->issues) {
                    const SettingsSection section = settingsSectionForIssue(issue.path);
                    const std::size_t index = static_cast<std::size_t>(section);
                    const std::string text =
                        std::format("{}: {}", issue.path, issue.message);
                    banner.Add(TextBtn(Button(text).OnClick([=] { settings_section = index; })));
                }
            }
            if (data->config_read_only) {
                banner.Add(Row {
                    StatusTag(tr({"Read-only config", "配置文件只读"}), ToneRole::Warn),
                });
            }

            const auto find_setting = [&](std::string_view key) -> const Setting * {
                for (const auto &setting : data->settings) {
                    if (setting.key == key) return &setting;
                }
                return nullptr;
            };

            View section_body;
            if (current_section == SettingsSection::Connection) {
                const std::string address = consoleUrl(options.https, options.port);
                Views connection;
                for (const std::string_view field_key : {"host", "port", "reload_on_change"}) {
                    if (const Setting *setting = find_setting(field_key)) {
                        connection.Add(SettingRow(*setting, data, drafts, key, saved, refresh)
                                           .Key(std::string{field_key}));
                    }
                }
                for (const std::string_view field_key : {"tls_cert_file", "tls_key_file"}) {
                    if (const Setting *setting = find_setting(field_key)) {
                        connection.Add(SettingFileRow(*setting, drafts).Key(std::string{field_key}));
                    }
                }
                Views conn_cards;
                conn_cards.Add(
                    InsetSurface(Row {
                        Caption(tr({"Listen address", "监听地址"})).With(Frame{.width = 132.0F}),
                        Mono(address, kFontSmall).With(Grow()),
                        CompactIconBtn(
                            IconButton(ImageVariant{icon(Ico::Copy)},
                                       tr({"Copy address", "复制地址"}))
                                .OnClick([=] {
                                    if (clipboard->WriteText(address)) {
                                        toast.Show(tr({"Address copied", "已复制地址"}));
                                    }
                                })),
                    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)))
                        .Key("conn-listen"));
                if (const Setting *admin_key = find_setting("api_key")) {
                    conn_cards.Add(AdminKeyCard(*admin_key, drafts, show_key, key).Key("conn-key"));
                }
                conn_cards.Add(
                    Card(Column {
                        SectionTitle(tr({"Network & TLS", "网络与证书"})),
                        std::move(connection),
                    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)))
                        .Key("conn-network"));
                section_body = Column { std::move(conn_cards) }
                                   .With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch));
            } else if (current_section == SettingsSection::Routing) {
                section_body = Column {
                    SettingCard(SettingsSection::Routing, data, drafts, key, saved, false, {}, refresh),
                    SettingCard(SettingsSection::Routing, data, drafts, key, saved, true,
                                {"Circuit breaker", "熔断器"}, refresh),
                }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch));
            } else if (current_section == SettingsSection::Cache) {
                section_body = Column {
                    SettingCard(SettingsSection::Cache, data, drafts, key, saved, false, {}, refresh),
                    Card(Column {
                        SectionTitle(tr({"Cache action", "缓存操作"}),
                                     std::format("{} {}",
                                                 tr({"Live entries", "实时条目"}),
                                                 data->overview.cache_entries)),
                        Text(tr({"Clearing drops every cached answer. The next request "
                                 "for the same prompt reaches the relay again.",
                                 "清空会丢弃所有已缓存的回答，下一次相同提示词会重新请求中转站。"}),
                             TextRole::Label),
                        cache_confirm.Get()
                            ? View{Row {
                                  Caption(tr({"Clear all cached responses?", "确认清空所有缓存响应？"})),
                                  DangerBtn(
                                      Button(tr({"Clear cache", "清空缓存"})).With(Enabled(!busy)).OnClick([=] {
                                          cache_confirm = false;
                                          busy = true;
                                          cache_report = std::string{};
                                          tasks.Launch([=]() -> Task<void> {
                                              Reply reply = co_await send(*http, credential,
                                                                          HttpMethod::Post,
                                                                          "/cache/clear");
                                              busy = false;
                                              const CacheReply parsed =
                                                  parseCacheReply(reply.status, reply.body);
                                              cache_report =
                                                  parsed.error.empty()
                                                      ? std::format("{} {}",
                                                                    tr({"cleared", "已清空"}),
                                                                    parsed.cleared)
                                                      : parsed.error;
                                          });
                                      }),
                                      true),
                                  OutlinedBtn(
                                      Button(tr({"Cancel", "取消"})).OnClick([=] {
                                          cache_confirm = false;
                                      }),
                                      true),
                              }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center))}
                            : View{Row {
                                  DangerBtn(
                                      Button(tr({"Clear response cache", "清空响应缓存"})).OnClick([=] {
                                          cache_confirm = true;
                                      }),
                                      true),
                              }},
                        cache_report->empty() ? View{}
                                              : Caption(cache_report.Get()),
                    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch))),
                }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch));
            } else if (current_section == SettingsSection::Telemetry) {
                section_body = SettingCard(SettingsSection::Telemetry, data, drafts,
                                           key, saved, false, {}, refresh);
            } else if (current_section == SettingsSection::Updates) {
                section_body = Column {
                    UpdatesPanel(update_state.Get(), nullptr, data, drafts, key, saved,
                                 on_check_update, on_install_update),
                    SettingCard(SettingsSection::Updates, data, drafts, key, saved, false, {}, refresh),
                }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch));
            } else {
                section_body = Column {
                    Card(Column {
                        SectionTitle(tr({"Configuration file", "配置文件"})),
                        FactRow(tr({"Path", "路径"}), data->config_path),
                        data->config_read_only
                            ? View{Row { StatusTag(tr({"Read-only deployment", "只读部署"}),
                                                   ToneRole::Warn) }}
                            : View{FactRow(tr({"Status", "状态"}), tr({"Writable", "可写"}))},
                    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch))),
                    PluginPanelRows("settings", data.Get(), key, options_edit),
                    ConfigDocumentCard(data->config_json, key, config_open, saved, false, refresh),
                }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch));
            }

            const ThemeSpec &settings_theme = UseTheme();
            NavigationPaneStyle rail_style = NavigationPaneStyle::Default();
            rail_style.surface = {.background = Color::Transparent()};
            rail_style.label_style = TextStyle{
                Font::FromFamily(settings_theme.typography.family, kFontBody),
                settings_theme.colors.on_surface_variant};
            rail_style.selected_content = settings_theme.colors.on_surface;
            rail_style.disabled_content = withAlpha(settings_theme.colors.on_surface, 0.38F);
            rail_style.indicator = withAlpha(settings_theme.colors.on_surface,
                                             settings_theme.brightness == ThemeBrightness::Dark
                                                 ? 0.08F
                                                 : 0.06F);
            rail_style.expanded_min_width = 168.0F;
            rail_style.item_height = 36.0F;
            rail_style.icon_size = 18.0F;
            rail_style.item_margin = EdgeInsets::Symmetric(0.0F, 1.5F);
            rail_style.item_padding = EdgeInsets::Symmetric(10.0F, 0.0F);
            rail_style.indicator_corner_radius = settings_theme.shapes.medium;
            rail_style.indication = md3Indication(settings_theme.colors.on_surface, settings_theme);

            const std::size_t pending = drafts->size();
            Views settings_rows;
            if (banner.Size() > 0) {
                settings_rows.Add(
                    Column { InsetSurface(Column { std::move(banner) }
                                              .With(Spacing(6.0F),
                                                    CrossAlign(CrossAxisAlignment::Stretch))) }
                        .With(Padding(EdgeInsets{.right = 10.0F}),
                              CrossAlign(CrossAxisAlignment::Stretch))
                        .Key("settings-banner"));
            }
            settings_rows.Add(
                Row {
                    Column {
                        ProvideEnvironment(
                            std::move(rail_style),
                            NavigationPane(std::move(section_items), settings_section, true)
                                .OnChanged([=](std::size_t index) { settings_section = index; })),
                    }.With(Frame{.width = 172.0F}),
                    StyledScroll(
                        Column {
                            SectionTitle(tr(section_labels[settings_section.Get()])),
                            std::move(section_body),
                        }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch),
                               Padding(EdgeInsets{.right = 10.0F})))
                        .With(Grow())
                        .Key("settings-scroll"),
                }
                    .With(Spacing(16.0F), Grow(), CrossAlign(CrossAxisAlignment::Stretch))
                    .Key("settings-split"));
            settings_rows.Add(
                Column {
                    InsetSurface(
                        Row {
                            pending > 0
                                ? View{StatusTag(std::format("{} {}", pending,
                                                             tr({"unsaved changes", "项未保存"})),
                                                 ToneRole::Warn)}
                                : View{Caption(tr({"No pending changes", "暂无未保存修改"}))},
                            Spacer().With(Grow()),
                            OutlinedBtn(
                                Button(tr({"Discard changes", "放弃修改"}))
                                    .With(Enabled(!saving && pending > 0))
                                    .OnClick([=] {
                                        drafts = SettingDrafts{};
                                        ++revision;
                                    })),
                            Button(saving ? tr({"Saving...", "保存中…"})
                                          : tr({"Save settings", "保存设置"}))
                                .With(Enabled(!saving && pending > 0))
                                .OnClick(saveDrafts),
                        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)))
                }
                    .With(Padding(EdgeInsets{.right = 10.0F}),
                          CrossAlign(CrossAxisAlignment::Stretch))
                    .Key("settings-draft-bar"));
            body = Column { std::move(settings_rows) }
                       .With(Spacing(12.0F), Grow(), CrossAlign(CrossAxisAlignment::Stretch));
        }
    }

    const std::string title = index < pages.size()
        ? tr(pages[index])
        : (index - pages.size() < plugin_page_list->size()
               ? plugin_page_list->at(index - pages.size()).title
               : std::string{"—"});
    Views header_row;
    header_row.Add(PageHeadline(title, {}).With(Grow()));
    if (index == 5) {
        header_row.Add(TonalBtn(Button(tr({"Configuration JSON", "配置 JSON"}))
                                    .With(Enabled(!busy && drafts->empty()))
                                    .OnClick([=] { config_open = true; })));
    }
    header_row.Add(OutlinedBtn(Button(tr({"Refresh", "刷新"})).With(Enabled(!busy)).OnClick(refresh)));

    const float avail_w = std::max(360.0F, UseWindow().ClientSize().width - 229.0F - 48.0F);
    const float page_w = std::min(kPageMaxWidth, avail_w);

    return Column {
        Column {
            Row { std::move(header_row) }
                .With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center),
                      Padding(EdgeInsets{.right = 10.0F})),
            Column { Hairline() }.With(Padding(EdgeInsets{.right = 10.0F}),
                                       CrossAlign(CrossAxisAlignment::Stretch)),
            body,
        }.With(Frame{.width = page_w, .max_width = kPageMaxWidth}, Spacing(14.0F), Grow(),
               CrossAlign(CrossAxisAlignment::Stretch)),
    }
        .With(Padding(EdgeInsets{24.0F, 20.0F, 14.0F, 20.0F}), Grow(),
              CrossAlign(CrossAxisAlignment::Center))
        .With(Dialog{
            .visible = harness_open.Get(),
            .content = [=]() -> View { return HarnessConfigCard(data->overview, key, harness_open); },
            .on_dismiss_request = [=] { harness_open = false; },
        })
        .With(Dialog{
            .visible = provider_removal.Get().open &&
                       !data->providers.empty(),
            .content = [=]() -> View {
                if (!provider_removal->open) {
                    return View{};
                }
                return RemoveProviderCard(provider_removal.Get(), data.Get(), key, provider_removal,
                                          saved, refresh);
            },
            .on_dismiss_request = [=] { provider_removal = ProviderRemoval{}; },
        })
        .With(Dialog{
            .visible = route_removal.Get().open && !data->routes.empty(),
            .content = [=]() -> View {
                if (!route_removal->open) {
                    return View{};
                }
                return RemoveRouteCard(route_removal.Get(), data.Get(), key, route_removal, saved,
                                       refresh);
            },
            .on_dismiss_request = [=] { route_removal = RouteRemoval{}; },
        })
        .With(Dialog{
            .visible = log_detail.Get().open,
            .content = [=]() -> View {
                if (!log_detail->open) {
                    return View{};
                }
                // The entry is looked up by `seq` on every paint: a poll can
                // insert rows above it while the dialog is open, and an index
                // would then describe a different request.
                const auto found = std::ranges::find_if(
                    data->logs, [&](const LogLine &line) { return line.seq == log_detail->seq; });
                if (found == data->logs.end()) {
                    return View{};
                }
                return LogDetailCard(*found, [=] { log_detail = LogDetail{}; }, [=] {
                    // "Turn on body logging" is a settings change, so it goes
                    // there; resetting the log filters left the user looking at
                    // the same page with the same entry.
                    log_detail = LogDetail{};
                    settings_section = static_cast<std::size_t>(SettingsSection::Telemetry);
                    on_navigate(5);
                });
            },
            .on_dismiss_request = [=] { log_detail = LogDetail{}; },
        })
        .With(Dialog{
            .visible = config_open.Get(),
            .content = [=]() -> View {
                return ConfigDocumentCard(data->config_json, key, config_open, saved, true, refresh);
            },
            .on_dismiss_request = [=] { config_open = false; },
        })
        .With(Dialog{
            .visible = edit.Get().open,
            .content = [=]() -> View {
                if (!edit->open) {
                    return View{};
                }
                return EditProviderCard(edit->creating, data.Get(), key, edit, saved, refresh);
            },
            .on_dismiss_request = [=] {
                edit.Update([](ProviderEditor &state) { state.open = false; });
            },
        })
        .With(Dialog{
            .visible = route_edit.Get().open,
            .content = [=]() -> View {
                if (!route_edit->open) {
                    return View{};
                }
                const std::size_t live_index = route_edit->creating
                    ? data->routes.size()
                    : routeIndexByModel(data->config_json, route_edit->model);
                return EditRouteCard(live_index, route_edit->creating, data.Get(), key,
                                     route_edit, saved, refresh);
            },
            .on_dismiss_request = [=] {
                route_edit.Update([](RouteEditor &state) { state.open = false; });
            },
        })
        .With(Dialog{
            .visible = plugin_removal.Get().open,
            .content = [=]() -> View {
                return RemovePluginCard(plugin_removal.Get(), data.Get(), key, plugin_removal,
                                        saved);
            },
            .on_dismiss_request = [=] { plugin_removal = PluginRemoval{}; },
        })
        .With(Dialog{
            .visible = install.Get().open,
            .content = [=]() -> View { return PluginInstallCard(install, key, saved); },
            .on_dismiss_request = [=] {
                install.Update([](PluginInstall &state) { state.open = false; });
            },
        })
        .With(Dialog{
            .visible = options_edit.Get().open,
            .content = [=]() -> View { return PluginOptionsCard(options_edit, key, saved); },
            .on_dismiss_request = [=] {
                options_edit.Update([](PluginOptions &state) { state.open = false; });
            },
        })
        .With(Dialog{
            .visible = mapping_open.Get(),
            .content = [=]() -> View { return MappingCard(data.Get(), key, mapping, mapping_open, saved, refresh); },
            .on_dismiss_request = [=] { mapping_open = false; },
        })
        .With(Dialog{
            .visible = token_open.Get(),
            .content = [=]() -> View {
                const Overview &live = data->overview;
                return ExactTokenCard(exactTokenString(live.tokens_prompt +
                                                       live.tokens_completion),
                                      exactTokenString(live.tokens_prompt),
                                      exactTokenString(live.tokens_completion),
                                      [=] { token_open = false; });
            },
            .on_dismiss_request = [=] { token_open = false; },
        })
        .With(Dialog{
            .visible = flow.Get().open,
            .content = [=]() -> View {
                // Keyed by plugin and login id: a new flow mounts a fresh card,
                // so a callback URL pasted for another plugin cannot leak into
                // this one's login.
                return LoginCard(flow, key, refresh).Key(flow->provider + ":" + flow->id);
            },
            .on_dismiss_request = [=] {
                if (!flow->managed || flow->id.empty() || !flow->error.empty())
                    flow.Update([](LoginFlow &state) { state.open = false; });
            },
        });
}
