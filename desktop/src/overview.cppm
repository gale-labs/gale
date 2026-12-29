export module gale.desktop.overview;
import std;
import huxerui;
import gale.core;
import gale.desktop.kit;
import gale.desktop.logic_harness;
import gale.desktop.logic_overview;
import gale.desktop.runtime;

using namespace huxerui;
using namespace lrdesktop;

namespace {
// ── overview ───────────────────────────────────────────────────────────────
//
// The old console's overview had four tiles, a traffic trend, a runtime card, a
// relay-health table and a per-model usage table. This is that page, drawn from
// one `GET /status`: the gateway already computes every number here, so a panel
// that is missing is a panel this window chose not to draw, not a number it
// could not obtain.

// A drawn trend. Canvas rather than a bar of text characters: the question the
// panel answers is shape over time, and a grid with bars over it is read in one
// glance where a column of `####` has to be counted.
//
// Bars are requests and the error tone on top is failures, so a window with a
// bad hour is visible without reading a number.
//
// Hover targets share the canvas plot's column widths and exclude its axis gutters.
[[huxerui::composable]]
View TrafficPanel(const Overview &overview, std::function<void()> on_details = {}) {
    const ThemeSpec &theme = UseTheme();
    const Color grid = theme.colors.outline;
    const Color fill = theme.colors.primary;
    const Color mark = toneOf(theme, ToneRole::Warn).fg;
    const Color label = theme.colors.on_surface_variant;
    auto hovered = UseState<std::size_t>(std::numeric_limits<std::size_t>::max());

    std::uint64_t requests = 0;
    std::uint64_t failures = 0;
    for (const auto &bucket : overview.hourly) {
        requests += bucket.requests;
        failures += bucket.failures;
    }

    // Only the two ends are labelled: a label under every column is unreadable
    // at 40 buckets and unhelpful at 6. The Y axis carries the peak at the top
    // and zero at the baseline, which is what makes a bar's height readable as
    // a number rather than only as a comparison.
    View chart = Canvas([buckets = overview.hourly, peak = trendPeak(overview.hourly), grid,
                         fill, mark, label, selected = hovered.Get()](PaintContext &paint, Size size) {
        if (size.width < 60.0F || size.height < 40.0F) {
            return;
        }
        constexpr float kFoot = 18.0F;
        constexpr float kGutter = 34.0F;
        const float plot_w = std::max(20.0F, size.width - kGutter);
        const float plot_h = size.height - kFoot;
        for (int i = 0; i <= 4; ++i) {
            const float y = plot_h * static_cast<float>(i) / 4.0F;
            paint.DrawLine({0.0F, y}, {plot_w, y}, grid,
                           StrokeStyle{.width = 1.0F, .dash_pattern = {3.0F, 4.0F}});
        }
        if (peak == 0 || buckets.empty()) {
            return;
        }
        // Y scale: the peak at the top gridline, zero at the baseline. Only two
        // labels, for the same reason the time axis carries only two.
        const auto axis = [&](float y, std::uint64_t value) {
            paint.DrawText({plot_w + 4.0F, y - 7.0F, kGutter - 4.0F, 14.0F},
                           humanCount(value),
                           TextStyle{.font = Font::System(10.0F), .foreground = label});
        };
        axis(0.0F, peak);
        axis(plot_h, 0);

        const auto count = static_cast<float>(buckets.size());
        const float slot = plot_w / count;
        const float bar_w = std::max(2.0F, slot * 0.62F);
        const auto height_of = [plot_h, peak](std::uint64_t value) {
            return plot_h * static_cast<float>(value) / static_cast<float>(peak);
        };
        std::size_t tallest = 0;
        for (std::size_t i = 1; i < buckets.size(); ++i) {
            if (buckets[i].requests > buckets[tallest].requests) {
                tallest = i;
            }
        }
        const bool any_hover = selected < buckets.size();
        for (std::size_t i = 0; i < buckets.size(); ++i) {
            const float x = slot * static_cast<float>(i) + (slot - bar_w) / 2.0F;
            const float h = std::max(1.0F, height_of(buckets[i].requests));
            const Color bar_fill = !any_hover || i == selected ? fill : withAlpha(fill, 0.38F);
            paint.DrawRect({x, plot_h - h, bar_w, h}, bar_fill,
                           CornerRadii{2.0F, 2.0F, 0.0F, 0.0F});
            if (i == selected) {
                // Crisp top highlight bar marks the hovered column without
                // covering the chart with a tooltip box.
                paint.DrawRect({x, plot_h - h, bar_w, 3.0F}, mark,
                               CornerRadii{2.0F, 2.0F, 0.0F, 0.0F});
            }
        }
        // Failures are drawn as a line, not stacked on top of the bar: a
        // failure is a different quantity from a request, and stacking made a
        // 3-failure bucket read as a slightly taller bar. The amber line is
        // continuous so it can be followed across buckets, with a dot on every
        // bucket that actually failed.
        const auto fail_y = [&](std::size_t i) {
            return plot_h - height_of(buckets[i].failures);
        };
        const auto fail_x = [&](std::size_t i) {
            return slot * static_cast<float>(i) + slot / 2.0F;
        };
        for (std::size_t i = 1; i < buckets.size(); ++i) {
            paint.DrawLine({fail_x(i - 1), fail_y(i - 1)}, {fail_x(i), fail_y(i)}, mark,
                           StrokeStyle{.width = 1.5F});
        }
        for (std::size_t i = 0; i < buckets.size(); ++i) {
            if (buckets[i].failures > 0) {
                paint.DrawCircle({fail_x(i), fail_y(i)}, 1.8F, mark);
            }
        }
        // The peak is marked, not just tallest: "when was it busiest" is the
        // question this chart is opened to answer.
        const float peak_x = slot * static_cast<float>(tallest) + slot / 2.0F;
        paint.DrawCircle({peak_x, std::max(3.0F, plot_h - height_of(peak) - 6.0F)}, 3.0F, mark);
        const auto tick = [&](std::size_t index, bool right_aligned) {
            const std::string text = clockLabel(buckets[index].hour_unix);
            constexpr float kWidth = 56.0F;
            const float x = right_aligned
                                ? plot_w - kWidth
                                : std::min(slot * static_cast<float>(index), plot_w - kWidth);
            paint.DrawText({x, plot_h + 3.0F, kWidth, kFoot}, text,
                           TextStyle{.font = Font::System(11.0F), .foreground = label});
        };
        tick(0, false);
        tick(buckets.size() - 1, true);
    }).With(Frame{.height = 150.0F}, Grow());

    View interactive_chart = Stack {
        std::move(chart),
        Row {
            ForEach(overview.hourly, [&](const TrafficBucket &bucket) {
                const auto index = static_cast<std::size_t>(&bucket - overview.hourly.data());
                return Canvas([](PaintContext &, Size) {})
                    .On<ViewEvents::Hover>([hovered, index](const HoverEvent &event) {
                        if (event.type == HoverEventType::Enter) {
                            hovered = index;
                        } else if (event.type == HoverEventType::Leave && hovered.Get() == index) {
                            hovered = std::numeric_limits<std::size_t>::max();
                        }
                    })
                    .With(Grow())
                    .Key(static_cast<std::uint64_t>(bucket.hour_unix));
            }),
        }.With(Spacing(0.0F), CrossAlign(CrossAxisAlignment::Stretch),
               Padding(EdgeInsets{.right = 34.0F, .bottom = 18.0F})),
    }.With(Frame{.height = 150.0F},
           Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch));

    View readout = TonalCard(Row {
        hovered.Get() < overview.hourly.size()
            ? View{Mono(bucketDetail(overview.hourly[hovered.Get()]), 12.0F,
                        theme.colors.on_surface)}
            : View{Caption(tr({"Hover over bars to inspect requests, latency, and cost.",
                               "悬停柱条查看该时段的请求量、延迟与花费。"}))},
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));

    return Card(Column {
        Row {
            SectionTitle(tr({"Traffic", "流量趋势"}),
                         std::format("{} {}", tr({"Per interval", "每组"}),
                                     trendWindow(1, overview.traffic_bucket_sec)))
                .With(Grow()),
            BadgePill(std::format("{} {}", humanCount(requests), tr({"requests", "请求"})),
                      ToneRole::Neutral),
            BadgePill(std::format("{} {}", humanCount(failures), tr({"failed", "失败"})),
                      failures > 0 ? ToneRole::Warn : ToneRole::Ok, failures > 0),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        overview.hourly.empty()
            ? EmptyState(Ico::Activity, tr({"Ready for the first request", "等待第一个请求"}),
                         tr({"Send one request and this chart starts recording.",
                             "发送一个请求，这张图就开始记录。"}))
                  .With(Frame{.height = 160.0F}, Grow())
            : std::move(interactive_chart),
        readout,
        on_details
            ? View{Row {
                  TextBtn(Button(std::format("{} ›", tr({"Monitoring", "运行详情"})))
                              .OnClick(on_details)),
              }.With(MainAlign(MainAxisAlignment::End))}
            : View{},
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

// The numbers that only matter once a row looks wrong: tail latency, the byte
// volumes behind a slow request, and what the relay has billed. Folded away by
// default so the health list stays one line per relay.
[[huxerui::composable]]
View RelayMetricsDrawer(const RelayStat &stat) {
    const ThemeSpec &theme = UseTheme();
    const auto cell = [&](std::string label, std::string value) {
        return Column {
            Caption(std::move(label)),
            Text(std::move(value), TextRole::Label)
                .Style(TextStyle{.font = Font::Monospace(12.5F),
                                 .foreground = theme.colors.on_surface}),
        }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch), Grow());
    };
    return Column {
        Row {
            cell(tr({"P95 latency", "P95 延迟"}),
                 stat.latency_ms_p95 > 0.0 ? humanMillis(stat.latency_ms_p95)
                                           : std::string{"—"}),
            cell(tr({"Tokens", "令牌"}),
                 humanTokens(stat.tokens_prompt + stat.tokens_completion)),
            cell(tr({"Bytes in", "入站字节"}), humanBytes(stat.bytes_in)),
            cell(tr({"Bytes out", "出站字节"}), humanBytes(stat.bytes_out)),
            cell(tr({"Cost", "花费"}), usd(stat.cost_usd)),
            cell(tr({"Retries in", "入站重试"}), humanCount(stat.retries_in)),
            cell(tr({"Failed", "失败"}), humanCount(stat.failures)),
        }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch), Padding(10.0F),
           Background(theme.colors.surface_container_high),
           CornerRadius(theme.shapes.small));
}

// One relay's breaker state and counters, with the two things an operator
// reaches for when a row looks wrong: probe it now, or go read its log.
//
// A relay that has never been asked anything has not been shown healthy, so its
// verdict reads `unknown`.
[[huxerui::composable]]
View RelayHealthPanel(const Overview &overview, State<std::string> key,
                      std::function<void(std::string)> on_logs) {
    const ThemeSpec &theme = UseTheme();
    auto http = UseService<HttpClient>();
    auto tasks = UseTaskScope();
    auto probing = UseState(std::string{});
    auto report = UseState(std::string{});
    // Which row has its detail drawer open. Empty means none, so one relay's
    // numbers never sit open under another's name.
    auto expanded = UseState(std::string{});
    const std::string credential = key;

    const auto healthOf = [&overview](std::string_view id) -> const RelayHealth * {
        for (const auto &entry : overview.health) {
            if (entry.provider == id) {
                return &entry;
            }
        }
        return nullptr;
    };

    if (overview.relays.empty()) {
        return Card(Column {
            SectionTitle(tr({"Relay health", "中转站健康"}), {}),
            EmptyState(Ico::Shield, tr({"Nothing to watch yet", "暂无可监控对象"}),
                       tr({"Add a relay on the Providers page. Its breaker shows up here after "
                           "the first request.",
                           "在「中转站」页添加一个中转站，它的熔断状态会在第一次请求后出现在这里。"})),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)));
    }
    return Card(Column {
        SectionTitle(tr({"Relay health", "中转站健康"}),
                     std::format("{} {}", overview.relays.size(),
                                 tr({"relays", "个中转站"}))),
        Column {
            ForEach(overview.relays, [&](const RelayStat &stat) {
                const RelayHealth *health = healthOf(stat.provider);
                const std::string state = health != nullptr ? health->state : "unknown";
                const ToneRole role = state == "open"       ? ToneRole::Error
                                      : state == "degraded" ? ToneRole::Warn
                                      : state == "healthy" && stat.requests > 0 ? ToneRole::Ok
                                                                                : ToneRole::Neutral;
                const bool busy = probing.Get() == stat.provider;
                return Column {
                    Row {
                        Row {
                            Text(stat.provider, TextRole::Body)
                                .Style(TextStyle{.font = Font::Monospace(13.0F),
                                                 .foreground = theme.colors.on_surface})
                                .LineLimit(1)
                                .Overflow(TextOverflow::Ellipsis),
                            health != nullptr && health->cooldown_remaining > 0.0
                                ? Caption(std::format("{} {}", tr({"cooldown", "冷却"}),
                                                      humanUptime(health->cooldown_remaining)))
                                : View{},
                        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center), Grow()),
                        BadgePill(std::string{healthLabel(state, stat.requests)}, role,
                                  state == "open" || state == "degraded"),
                        Mono(humanCount(stat.requests), 12.0F, theme.colors.on_surface_variant)
                            .With(Frame{.width = 70.0F}),
                        Column {
                            Mono(percentOf(stat.successes, stat.requests), 12.0F,
                                 theme.colors.on_surface_variant),
                            // A bar reads faster than the percentage it encodes:
                            // one glance shows which relay is slipping.
                            ProgressBar(stat.requests == 0
                                            ? 0.0F
                                            : static_cast<float>(
                                                  static_cast<double>(stat.successes) /
                                                  static_cast<double>(stat.requests)))
                                .With(Frame{.width = 56.0F, .height = 4.0F}),
                        }.With(Frame{.width = 56.0F}, Spacing(3.0F),
                               CrossAlign(CrossAxisAlignment::Stretch)),
                        Mono(stat.requests == 0 ? std::string{"—"}
                                                : humanMillis(stat.latency_ms_avg),
                             12.0F, theme.colors.on_surface_variant)
                            .With(Frame{.width = 72.0F}),
                        TonalBtn(
                            Button(busy ? tr({"Probing...", "探测中…"}) : tr({"Probe", "探测"}))
                                .With(Enabled(!busy))
                                .OnClick([=] {
                                    if (busy) {
                                        return;
                                    }
                                    probing = stat.provider;
                                    report = std::string{};
                                    const std::string id = stat.provider;
                                    tasks.Launch([=]() -> Task<void> {
                                        Reply reply = co_await probeProvider(*http, credential, id);
                                        probing = std::string{};
                                        report = reply.reachable()
                                                     ? std::format("{} · {}", id,
                                                                   formatProbe(reply.status,
                                                                               reply.body))
                                                     : std::format("{} · {}", id,
                                                                   reply.transport_error);
                                    });
                                }),
                            true),
                        IconButton(ImageVariant{icon(Ico::Logs)},
                                   tr({"Open the log for this relay", "查看此中转站的日志"}))
                            .OnClick([=] { on_logs(stat.provider); }),
                        IconButton(ImageVariant{icon(expanded.Get() == stat.provider
                                                         ? Ico::ChevronDown
                                                         : Ico::ChevronRight)},
                                   tr({"More metrics for this relay", "展开此中转站的更多指标"}))
                            .OnClick([=] {
                                expanded = expanded.Get() == stat.provider ? std::string{}
                                                                           : stat.provider;
                            }),
                    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
                    health != nullptr && !health->last_error.empty()
                        ? Caption(health->last_error).With(Foreground(theme.colors.error))
                        : View{},
                    expanded.Get() == stat.provider ? RelayMetricsDrawer(stat) : View{},
                }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch), Padding(10.0F),
                       Background(theme.colors.surface_container),
                       CornerRadius(theme.shapes.medium));
            }),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        report->empty() ? View{} : Caption(report.Get()),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

// Per-model usage, busiest first.
[[huxerui::composable]]
View ModelUsagePanel(const Overview &overview) {
    const ThemeSpec &theme = UseTheme();
    if (overview.models.empty()) {
        return Card(Column {
            SectionTitle(tr({"Model usage", "模型用量"}),
                         tr({"No model has been used yet", "还没有模型被使用"})),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)));
    }
    const double now = static_cast<double>(std::time(nullptr));
    const auto ageOf = [now](double last_used) -> std::string {
        if (last_used <= 0.0 || now < last_used) {
            return "—";
        }
        const double delta = now - last_used;
        if (delta > 365.0 * 86400.0) {
            return "—";
        }
        return humanUptime(delta);
    };
    return Card(Column {
        SectionTitle(tr({"Model usage", "模型用量"}),
                     std::format("{} {}", overview.models.size(), tr({"models", "个模型"}))),
        Divider(),
        Row {
            Text(tr({"Model", "模型"}), TextRole::Label)
                .With(Foreground(theme.colors.on_surface_variant),
                      Frame{.min_width = 140.0F}, Grow()),
            Text(tr({"Req", "请求"}), TextRole::Label)
                .With(Foreground(theme.colors.on_surface_variant), Frame{.width = 54.0F}),
            Text(tr({"OK / fail", "成功 / 失败"}), TextRole::Label)
                .With(Foreground(theme.colors.on_surface_variant), Frame{.width = 72.0F}),
            Text(tr({"Tokens", "令牌 (入/出)"}), TextRole::Label)
                .With(Foreground(theme.colors.on_surface_variant), Frame{.width = 96.0F}),
            Text(tr({"Cost", "花费"}), TextRole::Label)
                .With(Foreground(theme.colors.on_surface_variant), Frame{.width = 70.0F}),
            Text(tr({"Avg latency", "平均延迟"}), TextRole::Label)
                .With(Foreground(theme.colors.on_surface_variant), Frame{.width = 74.0F}),
            Text(tr({"Last used", "最近使用"}), TextRole::Label)
                .With(Foreground(theme.colors.on_surface_variant), Frame{.width = 68.0F}),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        Column {
            ForEach(overview.models, [&](const ModelStat &stat) {
                return Row {
                    Text(stat.model, TextRole::Body)
                        .Style(TextStyle{.font = Font::Monospace(12.5F),
                                         .foreground = theme.colors.on_surface})
                        .LineLimit(1)
                        .Overflow(TextOverflow::Ellipsis)
                        .With(Frame{.min_width = 140.0F}, Grow()),
                    Mono(humanCount(stat.requests), 12.5F).With(Frame{.width = 54.0F}),
                    Text(std::format("{} / {}", humanCount(stat.successes),
                                     humanCount(stat.failures)),
                         TextRole::Label)
                        .With(Frame{.width = 72.0F},
                              Foreground(stat.failures > 0 ? theme.colors.error
                                                           : theme.colors.on_surface_variant)),
                    Mono(std::format("{} / {}", humanTokens(stat.tokens_prompt),
                                     humanTokens(stat.tokens_completion)),
                         12.0F, theme.colors.on_surface_variant)
                        .With(Frame{.width = 96.0F}),
                    Mono(usd(stat.cost_usd), 12.0F).With(Frame{.width = 70.0F}),
                    Mono(stat.latency_ms_avg > 0.0 ? humanMillis(stat.latency_ms_avg)
                                                   : std::string{"—"},
                         12.0F, theme.colors.on_surface_variant)
                        .With(Frame{.width = 74.0F}),
                    Mono(ageOf(stat.last_used_unix), 12.0F, theme.colors.on_surface_variant)
                        .With(Frame{.width = 68.0F}),
                }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center),
                       Padding(EdgeInsets::Symmetric(0.0F, 4.0F)));
            }),
        }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}
} // namespace

// The exact counts behind a rounded tile.
export [[huxerui::composable]]
View ExactTokenCard(std::string total, std::string prompt, std::string completion,
                     std::function<void()> on_close) {
    const auto clipboard = UseApplication().Clipboard();
    return DialogCard(Column {
        SectionTitle(tr({"Token counts", "令牌计数"}),
                     tr({"Exact values behind the rounded tile",
                         "圆整磁贴背后的精确数值"})),
        Divider(),
        FactRow(tr({"Total", "合计"}), total),
        FactRow(tr({"Prompt", "提示"}), prompt),
        FactRow(tr({"Completion", "补全"}), completion),
        Row {
            TonalBtn(Button(tr({"Copy", "复制"}))
                         .With(Enabled(clipboard->SupportsSynchronousText()))
                         .OnClick([clipboard, total] { clipboard->WriteText(total); })),
            Spacer().With(Grow()),
            OutlinedBtn(Button(tr({"Close", "关闭"})).OnClick(std::move(on_close))),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

namespace {
// What `/v1/models` advertises, with the chain the gateway would walk. This is
// the answer to "can my client ask for this name", which the usage table does
// not give: a model can be routed and never have been called yet.
[[huxerui::composable]]
View AvailableModelsPanel(const Overview &overview, std::function<void()> on_routes = {},
                          bool side_by_side = false) {
    const ThemeSpec &theme = UseTheme();
    const auto clipboard = UseApplication().Clipboard();
    auto toast = UseToast();
    auto expanded = UseState(false);
    const float win_w = UseWindow().ClientSize().width;
    View header = Row {
        SectionTitle(tr({"Available models", "可用模型"}),
                     overview.models_available.empty()
                         ? std::string{}
                         : std::format("{} {} · {}", overview.models_available.size(),
                                       tr({"names", "个名称"}), "/v1/models"))
            .With(Grow()),
        on_routes ? View{OutlinedBtn(Button(tr({"Manage routes", "管理路由"}))
                                         .OnClick(on_routes),
                                     true)}
                  : View{},
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center));
    if (overview.models_unavailable) {
        return Card(Column {
            std::move(header),
            ErrorText(tr({"Could not load the model list. Try refreshing.",
                          "无法读取模型列表，请尝试刷新。"})),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)));
    }
    if (overview.models_available.empty()) {
        return Card(Column {
            std::move(header),
            EmptyState(Ico::Sparkles, tr({"No model is routed yet", "还没有路由任何模型"}),
                       tr({"Add a route on the Routes page; its model name appears here and "
                           "at /v1/models.",
                           "在「路由」页添加一条规则，它的模型名会出现在这里和 /v1/models。"})),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)));
    }

    const ModelGridPlan plan =
        planAvailableModelGrid(overview.models_available.size(), win_w, expanded.Get(), side_by_side);
    const ModelGridPlan collapsed_plan =
        planAvailableModelGrid(overview.models_available.size(), win_w, false, side_by_side);
    const bool collapsible = overview.models_available.size() > collapsed_plan.visible_count;

    const auto modelTile = [&](const AvailableModel &model) -> View {
        std::string chain;
        for (const auto &hop : model.targets) {
            chain += chain.empty() ? hop : " → " + hop;
        }
        const std::string id = model.id;
        const Color dot_color =
            model.enabled ? toneOf(theme, ToneRole::Ok).fg : theme.colors.on_surface_variant;
        std::string tag;
        if (!model.enabled) {
            tag = tr({"disabled", "停用"});
        } else if (!model.policy.empty()) {
            tag = model.policy;
        }
        return Column {
            Row {
                Canvas([dot_color](PaintContext &paint, Size size) {
                    paint.DrawCircle({size.width / 2.0F, size.height / 2.0F}, size.width / 2.0F,
                                     dot_color);
                }).With(Frame{.width = 7.0F, .height = 7.0F}),
                Text(model.id, TextRole::Body)
                    .Style(TextStyle{.font = Font::Monospace(13.0F).WithWeight(FontWeight::Medium),
                                     .foreground = theme.colors.on_surface})
                    .LineLimit(1)
                    .Overflow(TextOverflow::Ellipsis)
                    .With(Grow()),
                tag.empty()
                    ? View{}
                    : Row {
                          Text(tag, TextRole::Label)
                              .Style(TextStyle{.font = Font::System(11.0F),
                                               .foreground = theme.colors.on_surface_variant}),
                      }.With(Padding(EdgeInsets::Symmetric(7.0F, 1.5F)),
                             Background(theme.colors.surface_container_high),
                             CornerRadius(theme.shapes.full)),
                CompactIconBtn(
                    IconButton(ImageVariant{icon(Ico::Copy)}, tr({"Copy model name", "复制模型名"}))
                        .With(Tooltip(tr({"Copy model name", "复制模型名"})))
                        .OnClick([clipboard, toast, id] {
                            clipboard->WriteText(id);
                            toast.Show(tr({"Model name copied", "已复制模型名"}));
                        })),
            }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
            Text(chain.empty() ? std::string{tr({"Default route", "默认路由"})} : chain,
                 TextRole::Label)
                .Style(TextStyle{.font = chain.empty() ? Font::System(11.5F) : Font::Monospace(11.5F),
                                 .foreground = theme.colors.on_surface_variant})
                .LineLimit(1)
                .Overflow(TextOverflow::Ellipsis),
        }
            .Key(model.id)
            .With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch),
                  Padding(EdgeInsets::Symmetric(12.0F, 9.0F)),
                  Background(theme.colors.surface_container), CornerRadius(theme.shapes.medium),
                  Border{.color = outlineSubtle(theme), .width = 1.0F}, Grow());
    };

    Views rows;
    for (std::size_t start = 0; start < plan.visible_count; start += plan.columns) {
        Views row_cells;
        const std::size_t row_end = std::min(start + plan.columns, plan.visible_count);
        for (std::size_t i = start; i < row_end; ++i) {
            row_cells.Add(modelTile(overview.models_available[i]));
        }
        for (std::size_t pad = row_end - start; pad < plan.columns; ++pad) {
            row_cells.Add(Spacer().With(Grow()));
        }
        rows.Add(Row { std::move(row_cells) }.With(Spacing(10.0F),
                                                     CrossAlign(CrossAxisAlignment::Stretch)));
    }

    View footer = !collapsible
        ? View{}
        : View{Row {
              Caption(plan.truncated
                          ? std::format("{} {} / {} {}", tr({"Showing", "已显示"}),
                                        plan.visible_count, overview.models_available.size(),
                                        tr({"models", "个模型"}))
                          : std::format("{} {} {}", tr({"Showing all", "已显示全部"}),
                                        overview.models_available.size(), tr({"models", "个模型"})))
                  .With(Grow()),
              TextBtn(Button(plan.truncated
                                 ? std::format("{} ({}) ▾", tr({"Show all", "展开全部"}),
                                               overview.models_available.size())
                                 : std::format("{} ▴", tr({"Collapse", "收起"})))
                          .OnClick([expanded] { expanded = !expanded.Get(); })),
          }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center))};

    return Card(Column {
        std::move(header),
        Column { std::move(rows) }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        std::move(footer),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

// The one card an operator copies out of this window. It shows the bound
// address rather than the configured port, so `--port 0` reports the kernel's
// choice, and the config path because "which file am I editing" is the next
// question after "where do I point my client".
[[huxerui::composable]]
View EndpointCard(std::string config_path) {
    const ThemeSpec &theme = UseTheme();
    const auto clipboard = UseApplication().Clipboard();
    auto toast = UseToast();
    const std::string url = consoleUrl(options.https, options.port, "/v1");
    const std::string models = consoleUrl(options.https, options.port, "/v1/models");
    return Card(Column {
        Row {
            SectionTitle(tr({"Client endpoint", "客户端端点"}),
                         tr({"Point any OpenAI-compatible client here",
                             "把任何兼容 OpenAI 的客户端指向这里"}))
                .With(Grow()),
            IconButton(ImageVariant{icon(Ico::Copy)}, tr({"Copy the base URL", "复制基础地址"}))
                .With(Tooltip(tr({"Copy the base URL", "复制基础地址"})))
                .OnClick([clipboard, toast, url] {
                    clipboard->WriteText(url);
                    toast.Show(tr({"Endpoint copied", "已复制本地接口地址"}));
                }),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        Row {
            glyph(Ico::ExternalLink, 15.0F, theme.colors.on_primary_container),
            Mono(url, 13.0F, theme.colors.on_primary_container).With(Grow()),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center), Padding(12.0F),
               Background(theme.colors.primary_container),
               CornerRadius(theme.shapes.medium)),
        Column {
            Caption(tr({"Models endpoint", "模型列表"})),
            Mono(models, 12.0F, theme.colors.on_surface),
        }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        config_path.empty()
            ? View{}
            : Column {
                  Caption(tr({"Config file", "配置文件"})),
                  Mono(std::move(config_path), 12.0F, theme.colors.on_surface),
              }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

// Quick-start card: the local URL plus a ready-to-paste snippet for the client
// the user picked. Copy actions report through a toast.
Label harnessConfigError(std::string_view error) {
    if (error == "Choose a concrete Gale model ID")
        return {"Choose a concrete Gale model ID", "请选择具体的 Gale 模型 ID"};
    if (error == "Could not determine the harness configuration path")
        return {"Could not determine the client file path", "无法确定客户端配置文件路径"};
    if (error == "Choose a harness file separate from the Gale configuration")
        return {"Choose a file separate from the Gale configuration", "请选择不同于 Gale 配置的文件"};
    if (error == "Could not read the harness configuration")
        return {"Could not read the client file", "无法读取客户端配置文件"};
    if (error == "Invalid harness configuration. The file was left untouched.")
        return {"Invalid client configuration. The file is unchanged.", "客户端配置无效，文件未修改。"};
    if (error == "Could not back up the harness configuration")
        return {"Could not back up the client file", "无法备份客户端配置文件"};
    if (error == "The harness configuration changed while it was being read")
        return {"The file changed. Check the changes again before applying.", "文件已变更，请重新检查后再应用。"};
    if (error == "The harness configuration is being written by another Gale process")
        return {"Another Gale instance is updating this file right now. Try again.", "另一个 Gale 进程正在更新此文件，请稍后重试。"};
    return {"Could not save the client file", "无法保存客户端配置文件"};
}
} // namespace

export [[huxerui::composable]]
View HarnessConfigCard(const Overview &overview, State<std::string> key, State<bool> open) {
    constexpr std::array<std::string_view, 4> ids{"pi", "codex", "claude", "opencode"};
    auto client = UseState<std::size_t>(0);
    auto model = UseState(TextEditingValue::FromText(
        overview.models_available.empty() ? "" : overview.models_available.front().id));
    auto file = UseState(TextEditingValue::FromText(gale::pathToUtf8(
        defaultHarnessPath(ids.front()))));
    auto legacy = UseState(false);
    auto plan = UseState(std::optional<HarnessPlan>{});
    auto report = UseState(std::string{});
    auto error = UseState(std::string{});
    auto busy = UseState(false);
    auto http = UseService<HttpClient>();
    auto tasks = UseTaskScope();
    const std::string credential = key;
    const std::string url = consoleUrl(options.https, options.port);
    const auto clear = [=] {
        plan = std::nullopt;
        report = std::string{};
        error = std::string{};
    };
    const auto prepared = plan.Get();
    const auto client_id = std::string{ids[client.Get()]};
    const auto description = client_id == "codex" || client_id == "claude"
        ? tr({"Sets Gale and this model as the current default.", "将 Gale 和此模型设为当前默认选项。"})
        : tr({"Adds the model to your picker and preserves the current default.",
              "将模型加入选择列表，保留当前默认选项。"});
    const auto verify = [=] {
        if (busy.Get()) return;
        clear();
        const std::string requested = gale::trim(model->text);
        const std::string destination = gale::trim(file->text);
        const bool legacy_format = client_id == "opencode" && legacy.Get();
        busy = true;
        tasks.Launch([=]() -> Task<void> {
            const auto reply = co_await send(*http, credential, HttpMethod::Get, "/config");
            busy = false;
            const std::string config_path = parseConfigPath(reply.status, reply.body);
            if (!reply.ok() || config_path.empty()) {
                error = std::string{tr({"Could not confirm the gateway configuration path.",
                                       "无法确认网关配置文件路径。"})};
                co_return;
            }
            const auto next = prepareHarness(client_id, destination, url, requested,
                !credential.empty(), gale::pathFromUtf8(config_path), legacy_format);
            if (!next) {
                error = std::string{tr(harnessConfigError(next.error()))};
                co_return;
            }
            plan = *next;
        });
    };

    return DialogCard(Column {
        SectionTitle(tr({"Configure coding clients", "配置编程客户端"}),
                     tr({"Check the file before applying. Existing files are backed up.",
                         "先检查文件再应用。覆盖前会备份已有文件。"})),
        SegmentedButton({"Pi", "Codex", "Claude Code", "OpenCode"}, client.Get()).With(Enabled(!busy.Get())).OnChanged([=](std::size_t choice) {
            if (choice >= ids.size() || choice == client.Get()) return;
            client = choice;
            file = TextEditingValue::FromText(gale::pathToUtf8(defaultHarnessPath(ids[choice])));
            legacy = false;
            clear();
        }),
        Caption(description),
        TextField(model).Label(tr({"Model ID", "模型 ID"})).With(Enabled(!busy.Get()))
            .OnChanged([=](const TextEditingValue &value) { model = value; clear(); }),
        TextField(file).Label(tr({"Client configuration file", "客户端配置文件"})).With(Enabled(!busy.Get()))
            .OnChanged([=](const TextEditingValue &value) { file = value; clear(); }),
        client_id == "opencode"
            ? View{Switch(tr({"Use OpenCode v1 format", "使用 OpenCode v1 格式"}), legacy.Get())
                .With(Enabled(!busy.Get())).OnChanged([=](bool on) { legacy = on; clear(); })}
            : View{},
    prepared ? [&] {
        const ThemeSpec &theme = UseTheme();
        Views summary_rows;
        const auto localizeValue = [](std::string value) {
            if (value == "<added>") return std::string{tr({"added", "新增"})};
            if (value == "<preserved>") return std::string{tr({"preserved", "保留"})};
            if (value == "<removed>") return std::string{tr({"removed", "移除"})};
            if (const auto at = value.find(" (<added>)"); at != std::string::npos) {
                value.replace(at, std::string_view{" (<added>)"}.size(),
                              std::format(" ({})", tr({"added", "新增"})));
            } else if (const auto pt = value.find(" (<preserved>)"); pt != std::string::npos) {
                value.replace(pt, std::string_view{" (<preserved>)"}.size(),
                              std::format(" ({})", tr({"preserved", "保留"})));
            }
            return value;
        };
        for (const auto &entry : prepared->summary) {
            const std::string key_label =
                entry.scope == "root" ? entry.key : std::format("{}.{}", entry.scope, entry.key);
            summary_rows.Add(Row {
                Mono(key_label, 11.5F, theme.colors.on_surface_variant).With(Grow()),
                Mono(localizeValue(entry.value), 11.5F, theme.colors.on_surface),
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));
        }
        return View{Column {
            FactRow(tr({"File", "文件"}), gale::pathToUtf8(prepared->path)),
            FactRow(tr({"Endpoint", "端点"}), client_id == "claude" ? url : url + "/v1"),
            summary_rows.Size() == 0
                ? View{}
                : View{Column {
                      Caption(tr({"Planned settings (secrets redacted)", "预计写入的设置（敏感字段已脱敏）"})),
                      ScrollView {
                          Column { std::move(summary_rows) }
                              .With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                      }.With(Frame{.height = 88.0F}, ScrollBar()),
                  }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch))},
            Caption(prepared->wouldChange()
                ? prepared->exists ? tr({"Merge into the existing file", "合并到已有文件"})
                                   : tr({"Create a new configuration file", "创建新的配置文件"})
                : tr({"This file is up to date.", "此文件已是最新配置。"})),
            prepared->exists && prepared->wouldChange()
                ? Caption(tr({"Writing may reformat the file or remove comments. The backup keeps the original.",
                              "写入可能重新排版或移除注释，备份保留原文。"})) : View{},
        }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch))};
    }() : View{},
        credential.empty() ? View{} : Caption(client_id == "claude"
            ? tr({"Set ANTHROPIC_AUTH_TOKEN in the client environment.", "请在客户端环境中设置 ANTHROPIC_AUTH_TOKEN。"})
            : tr({"Set GALE_API_KEY in the client environment.", "请在客户端环境中设置 GALE_API_KEY。"})),
        error->empty() ? View{} : ErrorText(error.Get()),
        report->empty() ? View{} : Caption(report.Get()),
        Row {
            OutlinedBtn(Button(tr({"Close", "关闭"})).OnClick([=] { open = false; })),
            Spacer().With(Grow()),
            OutlinedBtn(Button(busy.Get() ? tr({"Checking…", "检查中…"}) : tr({"Check file", "检查文件"}))
                .With(Enabled(!busy.Get() && !gale::trim(model->text).empty())).OnClick(verify)),
            TonalBtn(Button(tr({"Apply to file", "写入文件"}))
                .With(Enabled(!busy.Get() && prepared && prepared->wouldChange()))
                .OnClick([=] {
                    const auto ready = plan.Get();
                    if (!ready || !ready->wouldChange() || busy.Get()) return;
                    const auto saved = applyHarness(*ready);
                    clear();
                    if (!saved) {
                        error = std::string{tr(harnessConfigError(saved.error()))};
                        return;
                    }
                    report = saved->backup.empty()
                        ? std::string{tr({"Client file saved.", "客户端配置已保存。"})}
                        : std::format("{} {}", tr({"Backup saved to", "备份已保存至"}),
                                      gale::pathToUtf8(saved->backup));
                }), true),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

namespace {
[[huxerui::composable]]
View QuickConnectCard(const Overview &overview, State<bool> harness_open) {
    const ThemeSpec &theme = UseTheme();
    const auto clipboard = UseApplication().Clipboard();
    auto toast = UseToast();
    auto client_kind = UseState<std::size_t>(0);
    const std::string url = consoleUrl(options.https, options.port, "/v1");
    const std::string model = overview.models_available.empty()
                                  ? std::string{"gpt-4o"}
                                  : overview.models_available.front().id;
    const std::string kind = client_kind.Get() == 1 ? "claude"
                             : client_kind.Get() == 2 ? "curl"
                                                      : "openai";
    const std::string snippet = clientConnectSnippet(kind, url, model);
    return Card(Column {
        Row {
            SectionTitle(tr({"Quick connect", "快速接入"}),
                         tr({"Use this local URL in any OpenAI-compatible or Anthropic client",
                             "在任意 OpenAI 兼容或 Anthropic 客户端中填入下方本地地址"})).With(Grow()),
            OutlinedBtn(Button(tr({"Configure clients", "配置客户端"}))
                .OnClick([=] { harness_open = true; })),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Start)),
        Row {
            Row {
                glyph(Ico::ExternalLink, 15.0F, theme.colors.on_primary_container),
                Text(url, TextRole::Body)
                    .Style(TextStyle{.font = Font::Monospace(12.0F),
                                     .foreground = theme.colors.on_primary_container})
                    .LineLimit(1)
                    .Overflow(TextOverflow::Ellipsis)
                    .With(Grow()),
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center), Padding(11.0F),
                   Background(theme.colors.primary_container), CornerRadius(theme.shapes.medium))
                .With(Grow()),
            TonalBtn(Button(tr({"Copy URL", "复制地址"})).OnClick([clipboard, toast, url] {
                clipboard->WriteText(url);
                toast.Show(tr({"Endpoint copied", "已复制本地接口地址"}));
            }), true),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        SegmentedButton({"OpenAI", "Claude Code", "cURL"}, client_kind.Get())
            .OnChanged([client_kind](std::size_t choice) { client_kind = choice; }),
        Row {
            Caption(tr({"Configuration / command example", "配置与调用示例"})).With(Grow()),
            OutlinedBtn(Button(tr({"Copy snippet", "复制示例"})).OnClick([clipboard, toast, snippet] {
                clipboard->WriteText(snippet);
                toast.Show(tr({"Snippet copied", "已复制示例代码"}));
            }), true),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        SelectionArea { Mono(snippet, 11.5F, theme.colors.on_surface) }
            .With(Padding(12.0F), Background(theme.colors.surface_container),
                  CornerRadius(theme.shapes.medium)),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

// Compact runtime pulse card beside the quick-connect card in simple overview.
[[huxerui::composable]]
View GatewayPulseCard(const Overview &overview, double uptime_boost) {
    const ThemeSpec &theme = UseTheme();
    return Card(Column {
        Row {
            SectionTitle(tr({"Gateway pulse", "网关脉搏"})).With(Grow()),
            BadgePill(overview.running ? std::string{tr({"Running", "运行中"})}
                                       : std::string{tr({"Stopped", "已停止"})},
                      overview.running ? ToneRole::Ok : ToneRole::Error, true),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        FactRow(tr({"Uptime", "运行时长"}),
                overview.running ? humanUptime(overview.uptime_sec + uptime_boost)
                                 : std::string{tr({"stopped", "已停止"})}),
        FactRow(tr({"Avg latency", "平均延迟"}),
                overview.total_requests == 0 ? std::string{"—"}
                                             : humanMillis(overview.latency_ms_avg)),
        FactRow(tr({"Open breakers", "已熔断"}),
                std::format("{} / {}", overview.breakers_open, overview.relays.size()),
                overview.breakers_open > 0),
        FactRow(tr({"Total requests", "总请求数"}), humanCount(overview.total_requests)),
    }.With(Spacing(9.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

// Three-step onboarding checklist derived from `/status` and `/v1/models`.
[[huxerui::composable]]
View OnboardingCard(const Overview &overview, std::function<void(std::size_t)> navigate) {
    const ThemeSpec &theme = UseTheme();
    const auto clipboard = UseApplication().Clipboard();
    auto toast = UseToast();
    const OnboardingStatus status = computeOnboarding(overview);
    auto collapsed = UseState(status.all_done);
    const std::string endpoint = consoleUrl(options.https, options.port, "/v1");

    const auto stepsView = [&]() -> View {
        Views rows;
        for (std::size_t i = 0; i < status.steps.size(); ++i) {
            const OnboardingStep &step = status.steps[i];
            const bool copy_step = step.id == "request";
            rows.Add(Row {
                step.done ? View{BadgePill("✓", ToneRole::Ok)}
                          : View{BadgePill(std::to_string(i + 1), ToneRole::Neutral)},
                Column {
                    Text(tr(step.title), TextRole::Body)
                        .Style(TextStyle{.font = Font::System(13.5F).WithWeight(FontWeight::Medium),
                                         .foreground = theme.colors.on_surface}),
                    Caption(tr(step.description)),
                }.With(Grow(), Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                step.done
                    ? View{BadgePill(std::string{tr({"Done", "已完成"})}, ToneRole::Ok)}
                    : View{TonalBtn(Button(tr(step.action)).OnClick([=] {
                          if (copy_step) {
                              clipboard->WriteText(endpoint);
                              toast.Show(tr({"Endpoint copied", "已复制本地接口地址"}));
                          } else {
                              navigate(step.target_page);
                          }
                      }), true)},
            }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)));
        }
        return Column { std::move(rows) }
            .With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
    };

    if (status.all_done) {
        View strip = Row {
            BadgePill(std::format("{} · {}/{} {}", std::string{tr({"Ready", "已就绪"})},
                                  status.completed, status.total,
                                  std::string{tr({"steps completed", "步已完成"})}),
                      ToneRole::Ok, true),
            Spacer().With(Grow()),
            TextBtn(Button(collapsed.Get() ? tr({"View guide", "查看向导"})
                                           : tr({"Hide guide", "收起向导"}))
                        .OnClick([collapsed] { collapsed = !collapsed.Get(); })),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center));
        if (collapsed.Get()) {
            return strip;
        }
        return Column {
            std::move(strip),
            AccentCard(stepsView()),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch));
    }
    return AccentCard(Column {
        Row {
            SectionTitle(tr({"3-step quick start", "3 步快速上手"}),
                         tr({"Get from zero to your first relayed request",
                             "从零开始完成首次中转请求"}))
                .With(Grow()),
            BadgePill(std::format("{}/{}", status.completed, status.total), ToneRole::Neutral),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        ProgressBar(static_cast<float>(status.completed) /
                    static_cast<float>(status.total)),
        stepsView(),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}
} // namespace

// Keep the monitoring dashboard available behind a single action.
export [[huxerui::composable]]
View OverviewPage(const PageData &data, State<std::string> key, State<bool> token_open,
                  State<bool> harness_open,
                  double uptime_boost, std::function<void(std::size_t)> navigate,
                  std::function<void(std::string)> on_logs) {
    const ThemeSpec &theme = UseTheme();
    const Overview &overview = data.overview;
    auto details = UseState(false);
    const std::string tokens = humanTokens(overview.tokens_prompt + overview.tokens_completion);
    View stale_banner = data.stale_error.empty()
                            ? View{}
                            : View{TonalCard(
                                  Row {
                                      BadgePill(tr({"Connection lost — reconnecting...",
                                                    "与网关连接断开，正在重连…"}),
                                                ToneRole::Error, true),
                                      Caption(std::string{data.stale_error}).With(Grow()),
                                  }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
                                  false)};
    View header = Row {
        SectionTitle(details.Get() ? tr({"Live telemetry", "实时遥测"})
                                   : tr({"Quick start", "快捷工作台"}),
                     details.Get() ? tr({"Traffic, relay health, and token breakdown",
                                         "请求趋势、节点健康与令牌开销"})
                                   : tr({"Connect any AI client or switch to monitoring",
                                         "接入任意 AI 客户端或切换完整运行监控"}))
            .With(Grow()),
        SegmentedButton({tr({"Simple overview", "简洁概览"}),
                         tr({"Full monitoring", "运行监控"})},
                        details.Get() ? 1 : 0)
            .OnChanged([details](std::size_t choice) { details = (choice == 1); }),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center));
    if (!details.Get()) {
        return ScrollView {
            Column {
                stale_banner,
                std::move(header),
                OnboardingCard(overview, navigate),
                Row {
                    QuickConnectCard(overview, harness_open).With(Grow(3)),
                    GatewayPulseCard(overview, uptime_boost)
                        .With(Frame{.width = 268.0F}),
                }.With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Start)),
                TrafficPanel(overview, [details] { details = true; }),
                AvailableModelsPanel(overview, [navigate] { navigate(2); }),
            }.With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Stretch),
                   Padding(EdgeInsets{.right = 14.0F})),
        }.With(ScrollBar(), Grow());
    }
    const double share = overview.total_requests == 0
                             ? 1.0
                             : static_cast<double>(overview.total_success) /
                                   static_cast<double>(overview.total_requests);
    return ScrollView {
        Column {
            stale_banner,
            std::move(header),
            Row {
                StatTile(tr({"Total requests", "总请求数"}),
                         humanCount(overview.total_requests),
                         std::format("{} {}", overview.active_requests,
                                     tr({"in flight", "进行中"})),
                         Ico::Activity)
                    .With(Grow()),
                StatTile(tr({"Success rate", "成功率"}),
                         percentOf(overview.total_success, overview.total_requests),
                         std::format("{} {} · {} {}", humanCount(overview.total_success),
                                     tr({"ok", "成功"}), humanCount(overview.total_failure),
                                     tr({"failed", "失败"})),
                         Ico::Check, overview.total_requests > 0 && share < 0.9,
                         ProgressBar(static_cast<float>(share)))
                    .With(Grow()),
                StatTile(tr({"Total tokens", "总令牌数"}), tokens,
                         std::format("{} / {}", humanTokens(overview.tokens_prompt),
                                     humanTokens(overview.tokens_completion)),
                         Ico::Database, false, View{})
                    .With(Grow())
                    .OnClick([=] { token_open = true; }),
                StatTile(tr({"Total cost", "总花费"}), usd(overview.cost_usd),
                         tr({"priced relays only", "仅计价中转站"}), Ico::Sparkles)
                    .With(Grow()),
            }.With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            // The chart takes what is left; the runtime column is a fixed 320 so
            // the numbers line up the same at every window width.
            Row {
                TrafficPanel(overview).With(Grow()),
                Column {
                    Card(Column {
                        Row {
                            BadgePill(overview.running ? std::string{tr({"Running", "运行中"})}
                                                       : std::string{tr({"Stopped", "已停止"})},
                                      overview.running ? ToneRole::Ok : ToneRole::Error, true),
                            Spacer().With(Grow()),
                            glyph(Ico::Power, 16.0F, theme.colors.on_surface_variant),
                        }.With(CrossAlign(CrossAxisAlignment::Center)),
                        FactRow(tr({"Uptime", "运行时长"}),
                                overview.running
                                    ? humanUptime(overview.uptime_sec + uptime_boost)
                                    : std::string{tr({"stopped", "已停止"})}),
                        FactRow(tr({"Avg latency", "平均延迟"}),
                                overview.total_requests == 0
                                    ? std::string{"—"}
                                    : humanMillis(overview.latency_ms_avg)),
                        FactRow(tr({"Bytes sent", "已发送字节"}),
                                humanBytes(overview.bytes_out)),
                        FactRow(tr({"Open breakers", "已熔断"}),
                                std::format("{} / {}", overview.breakers_open,
                                            overview.relays.size()),
                                overview.breakers_open > 0),
                    }.With(Spacing(9.0F), CrossAlign(CrossAxisAlignment::Stretch))),
                    TonalCard(Column {
                        Row {
                            glyph(Ico::Database, 15.0F, theme.colors.on_surface_variant),
                            Caption(tr({"Response cache", "响应缓存"})).With(Grow()),
                            BadgePill(overview.cache_enabled ? std::string{tr({"on", "开启"})}
                                                             : std::string{tr({"off", "关闭"})},
                                      overview.cache_enabled ? ToneRole::Ok : ToneRole::Neutral),
                        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
                        Row {
                            Column {
                                Caption(tr({"hits", "命中"})),
                                Text(humanCount(overview.cache_hits), TextRole::Title),
                            }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
                            Column {
                                Caption(tr({"misses", "未命中"})),
                                Text(humanCount(overview.cache_misses), TextRole::Title),
                            }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
                            Column {
                                Caption(tr({"entries", "条目"})),
                                Text(humanCount(overview.cache_entries), TextRole::Title),
                            }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
                        }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                           overview.cache_enabled),
                }.With(Frame{.width = 320.0F}, Spacing(16.0F),
                       CrossAlign(CrossAxisAlignment::Stretch)),
            }.With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            RelayHealthPanel(overview, key, std::move(on_logs)),
            ModelUsagePanel(overview),
            UseWindow().ClientSize().width >= 1140.0F
                ? View{Row {
                      AvailableModelsPanel(overview, {}, true).With(Grow()),
                      Column {
                          EndpointCard(data.config_path),
                      }.With(Frame{.width = 320.0F}, CrossAlign(CrossAxisAlignment::Stretch)),
                  }.With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Start))}
                : View{Column {
                      AvailableModelsPanel(overview),
                      EndpointCard(data.config_path),
                  }.With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Stretch))},
        }.With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Stretch),
               Padding(EdgeInsets{.right = 14.0F})),
    }.With(ScrollBar(), Grow());
}
