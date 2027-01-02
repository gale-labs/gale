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
        constexpr float kFoot = 20.0F;
        constexpr float kGutter = 42.0F;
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
            paint.DrawText({plot_w + 4.0F, y - 8.0F, kGutter - 4.0F, 16.0F},
                           humanCount(value),
                           TextStyle{.font = Font::System(kFontSmall), .foreground = label});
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
            paint.DrawText({x, plot_h + 2.0F, kWidth, kFoot}, text,
                           TextStyle{.font = Font::System(kFontSmall), .foreground = label});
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
               Padding(EdgeInsets{.right = 42.0F, .bottom = 20.0F})),
    }.With(Frame{.height = 150.0F},
           Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch));

    View readout = InsetSurface(Row {
        hovered.Get() < overview.hourly.size()
            ? View{Mono(bucketDetail(overview.hourly[hovered.Get()]), kFontSmall,
                        theme.colors.on_surface)}
            : View{Caption(tr({"Hover over a bar to see requests, latency, and cost.",
                               "将鼠标移到柱条上查看该时段请求量、延迟与花费。"}))},
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));

    return Card(Column {
        Row {
            SectionTitle(tr({"Traffic", "流量趋势"}),
                         std::format("{} {}", tr({"Interval", "每格"}),
                                     trendWindow(1, overview.traffic_bucket_sec)))
                .With(Grow()),
            Caption(std::format("{} {}", humanCount(requests), tr({"requests", "请求"}))),
            failures > 0
                ? View{StatusTag(std::format("{} {}", humanCount(failures), tr({"failed", "失败"})),
                                 ToneRole::Warn)}
                : View{Caption(std::format("{} {}", humanCount(failures), tr({"failed", "失败"})))},
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        overview.hourly.empty()
            ? EmptyState(Ico::Activity, tr({"No traffic yet", "暂无流量"}),
                         tr({"Requests appear here once a client calls the gateway.",
                             "客户端发起请求后会在这里记录。"}))
                  .With(Frame{.height = 156.0F}, Grow())
            : std::move(interactive_chart),
        readout,
        on_details
            ? View{Row {
                  TextBtn(Button(tr({"Open monitoring", "查看运行监控"}))
                              .OnClick(on_details)),
              }.With(MainAlign(MainAxisAlignment::End))}
            : View{},
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

[[huxerui::composable]]
View RelayMetricsDrawer(const RelayStat &stat) {
    const auto cell = [&](std::string label, std::string value) {
        return Column {
            Caption(std::move(label)),
            Mono(std::move(value), kFontSmall),
        }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch), Grow());
    };
    return InsetSurface(Row {
        cell(tr({"P95 latency", "P95 延迟"}),
             stat.latency_ms_p95 > 0.0 ? humanMillis(stat.latency_ms_p95) : std::string{"—"}),
        cell(tr({"Tokens", "令牌"}),
             humanTokens(stat.tokens_prompt + stat.tokens_completion)),
        cell(tr({"Bytes in", "入站字节"}), humanBytes(stat.bytes_in)),
        cell(tr({"Bytes out", "出站字节"}), humanBytes(stat.bytes_out)),
        cell(tr({"Cost", "花费"}), usd(stat.cost_usd)),
        cell(tr({"Retries in", "入站重试"}), humanCount(stat.retries_in)),
        cell(tr({"Failed", "失败"}), humanCount(stat.failures)),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));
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
            EmptyState(Ico::Shield, tr({"No relays configured", "暂无中转站"}),
                       tr({"Add a relay on the Providers page.",
                           "请在「中转站」页添加上游中转站。"})),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)));
    }
    return Card(Column {
        SectionTitle(tr({"Relay health", "中转站健康"}),
                     std::format("{} {}", overview.relays.size(),
                                 tr({"relays", "个中转站"}))),
        Hairline(),
        Row {
            Caption(tr({"Relay", "中转站"})).With(Grow()),
            Caption(tr({"Breaker", "熔断"})).With(Frame{.width = 84.0F}),
            Caption(tr({"Req", "请求"})).With(Frame{.width = 64.0F}),
            Caption(tr({"Success", "成功率"})).With(Frame{.width = 64.0F}),
            Caption(tr({"Avg", "平均延迟"})).With(Frame{.width = 72.0F}),
            Spacer().With(Frame{.width = 148.0F}),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center),
               Padding(EdgeInsets::Symmetric(8.0F, 2.0F))),
        Column {
            ForEach(overview.relays, [&](const RelayStat &stat) {
                const RelayHealth *health = healthOf(stat.provider);
                const std::string state = health != nullptr ? health->state : "unknown";
                const bool abnormal = (state == "open" || state == "degraded");
                const ToneRole role = state == "open" ? ToneRole::Error : ToneRole::Warn;
                const bool busy = probing.Get() == stat.provider;
                const bool is_expanded = expanded.Get() == stat.provider;
                return Column {
                    InteractiveRow(
                        Column {
                            Row {
                                Row {
                                    MonoLine(stat.provider, kFontBody, theme.colors.on_surface),
                                    health != nullptr && health->cooldown_remaining > 0.0
                                        ? Caption(std::format("{} {}", tr({"cooldown", "冷却"}),
                                                              humanUptime(health->cooldown_remaining)))
                                        : View{},
                                }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center), Grow()),
                                Row {
                                    abnormal ? View{StatusTag(std::string{healthLabel(state, stat.requests)},
                                                              role)}
                                             : View{Caption(std::string{healthLabel(state, stat.requests)})},
                                }.With(Frame{.width = 84.0F}),
                                Mono(humanCount(stat.requests), kFontSmall,
                                     theme.colors.on_surface_variant)
                                    .With(Frame{.width = 64.0F}),
                                Column {
                                    Mono(percentOf(stat.successes, stat.requests), kFontSmall,
                                         theme.colors.on_surface_variant),
                                    ProgressBar(stat.requests == 0
                                                    ? 0.0F
                                                    : static_cast<float>(
                                                          static_cast<double>(stat.successes) /
                                                          static_cast<double>(stat.requests)))
                                        .With(Frame{.width = 56.0F, .height = 3.0F}),
                                }.With(Frame{.width = 64.0F}, Spacing(3.0F),
                                       CrossAlign(CrossAxisAlignment::Start)),
                                Mono(stat.requests == 0 ? std::string{"—"}
                                                        : humanMillis(stat.latency_ms_avg),
                                     kFontSmall, theme.colors.on_surface_variant)
                                    .With(Frame{.width = 72.0F}),
                                Row {
                                    OutlinedBtn(
                                        Button(busy ? tr({"Probing...", "探测中…"})
                                                    : tr({"Probe relay", "探测"}))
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
                                    CompactIconBtn(
                                        IconButton(ImageVariant{icon(Ico::Logs)},
                                                   tr({"Open relay logs", "查看此中转站日志"}))
                                            .With(Tooltip(tr({"Open relay logs", "查看此中转站日志"})))
                                            .OnClick([=] { on_logs(stat.provider); })),
                                    glyph(is_expanded ? Ico::ChevronDown : Ico::ChevronRight,
                                          14.0F, theme.colors.on_surface_variant),
                                }.With(Frame{.width = 148.0F}, Spacing(8.0F),
                                       MainAlign(MainAxisAlignment::End),
                                       CrossAlign(CrossAxisAlignment::Center)),
                            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
                            health != nullptr && !health->last_error.empty()
                                ? ErrorText(health->last_error)
                                : View{},
                        }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch),
                               Padding(EdgeInsets::Symmetric(8.0F, 8.0F))),
                        [=] {
                            expanded = expanded.Get() == stat.provider ? std::string{} : stat.provider;
                        },
                        is_expanded),
                    is_expanded ? RelayMetricsDrawer(stat) : View{},
                }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
            }),
        }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        report->empty() ? View{} : Caption(report.Get()),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

// Per-model usage, busiest first.
[[huxerui::composable]]
View ModelUsagePanel(const Overview &overview) {
    const ThemeSpec &theme = UseTheme();
    if (overview.models.empty()) {
        return Card(Column {
            SectionTitle(tr({"Model usage", "模型用量"}),
                         tr({"No model requests recorded yet", "暂无模型调用记录"})),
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
        Hairline(),
        Row {
            Caption(tr({"Model", "模型"})).With(Frame{.min_width = 140.0F}, Grow()),
            Caption(tr({"Req", "请求"})).With(Frame{.width = 56.0F}),
            Caption(tr({"OK / fail", "成功 / 失败"})).With(Frame{.width = 76.0F}),
            Caption(tr({"Tokens", "令牌 (入/出)"})).With(Frame{.width = 96.0F}),
            Caption(tr({"Cost", "花费"})).With(Frame{.width = 70.0F}),
            Caption(tr({"Avg", "平均延迟"})).With(Frame{.width = 74.0F}),
            Caption(tr({"Last", "最近使用"})).With(Frame{.width = 68.0F}),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center),
               Padding(EdgeInsets::Symmetric(8.0F, 2.0F))),
        Column {
            ForEach(overview.models, [&](const ModelStat &stat) {
                return InteractiveRow(
                    Row {
                        MonoLine(stat.model, kFontSmall, theme.colors.on_surface)
                            .With(Frame{.min_width = 140.0F}, Grow()),
                        Mono(humanCount(stat.requests), kFontSmall).With(Frame{.width = 56.0F}),
                        Mono(std::format("{} / {}", humanCount(stat.successes),
                                         humanCount(stat.failures)),
                             kFontSmall,
                             stat.failures > 0 ? theme.colors.error
                                               : theme.colors.on_surface_variant)
                            .With(Frame{.width = 76.0F}),
                        Mono(std::format("{} / {}", humanTokens(stat.tokens_prompt),
                                         humanTokens(stat.tokens_completion)),
                             kFontSmall, theme.colors.on_surface_variant)
                            .With(Frame{.width = 96.0F}),
                        Mono(usd(stat.cost_usd), kFontSmall).With(Frame{.width = 70.0F}),
                        Mono(stat.latency_ms_avg > 0.0 ? humanMillis(stat.latency_ms_avg)
                                                       : std::string{"—"},
                             kFontSmall, theme.colors.on_surface_variant)
                            .With(Frame{.width = 74.0F}),
                        Mono(ageOf(stat.last_used_unix), kFontSmall,
                             theme.colors.on_surface_variant)
                            .With(Frame{.width = 68.0F}),
                    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center),
                           Padding(EdgeInsets::Symmetric(8.0F, 6.0F))),
                    {});
            }),
        }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)));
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
            EmptyState(Ico::Layers, tr({"No routed models", "暂无可用模型"}),
                       tr({"Add a route on the Routes page to expose models at /v1/models.",
                           "在「路由」页配置规则后，模型会出现在这里和 /v1/models。"})),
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
            chain += chain.empty() ? hop : ", " + hop;
        }
        const std::string id = model.id;
        return Column {
            Row {
                MonoLine(model.id, kFontBody, theme.colors.on_surface)
                    .With(Grow()),
                !model.enabled
                    ? View{StatusTag(tr({"disabled", "停用"}), ToneRole::Warn)}
                    : (!model.policy.empty() ? View{Caption(model.policy)} : View{}),
                CompactIconBtn(
                    IconButton(ImageVariant{icon(Ico::Copy)}, tr({"Copy model name", "复制模型名"}))
                        .With(Tooltip(tr({"Copy model name", "复制模型名"})))
                        .OnClick([clipboard, toast, id] {
                            clipboard->WriteText(id);
                            toast.Show(tr({"Model name copied", "已复制模型名"}));
                        })),
            }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
            CaptionLine(chain.empty() ? std::string{tr({"Default route", "默认路由"})} : chain),
        }
            .Key(model.id)
            .With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch),
                  Padding(EdgeInsets::Symmetric(12.0F, 9.0F)),
                  Background(theme.colors.surface_container), CornerRadius(theme.shapes.medium),
                  Grow());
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
        rows.Add(Row { std::move(row_cells) }.With(Spacing(8.0F),
                                                     CrossAlign(CrossAxisAlignment::Stretch)));
    }

    View footer = !collapsible
        ? View{}
        : View{Row {
              Caption(plan.truncated
                          ? std::format("{} {} / {} {}", tr({"Showing", "已显示"}),
                                        plan.visible_count, overview.models_available.size(),
                                        tr({"models", "个模型"}))
                          : std::format("{} {} {}", tr({"All", "全部"}),
                                        overview.models_available.size(), tr({"models", "个模型"})))
                  .With(Grow()),
              TextBtn(Button(plan.truncated
                                 ? std::format("{} ({})", tr({"Show all models", "展开全部"}),
                                               overview.models_available.size())
                                 : std::string{tr({"Collapse list", "收起列表"})})
                          .OnClick([expanded] { expanded = !expanded.Get(); })),
              glyph(plan.truncated ? Ico::ChevronDown : Ico::ChevronUp,
                    14.0F, theme.colors.primary),
          }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center))};

    return Card(Column {
        std::move(header),
        Column { std::move(rows) }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        std::move(footer),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

[[huxerui::composable]]
View EndpointCard(std::string config_path) {
    const auto clipboard = UseApplication().Clipboard();
    auto toast = UseToast();
    const std::string url = consoleUrl(options.https, options.port, "/v1");
    const std::string models = consoleUrl(options.https, options.port, "/v1/models");
    return Card(Column {
        Row {
            SectionTitle(tr({"Local endpoint", "本地端点"})).With(Grow()),
            OutlinedBtn(Button(tr({"Copy URL", "复制地址"}))
                            .OnClick([clipboard, toast, url] {
                                clipboard->WriteText(url);
                                toast.Show(tr({"Endpoint copied", "已复制本地接口地址"}));
                            }),
                        true),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        InsetSurface(Mono(url, kFontBody)),
        FactRow(tr({"Models", "模型列表"}), models),
        config_path.empty() ? View{} : FactRow(tr({"Config file", "配置文件"}), std::move(config_path)),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

// Quick-start card: the local URL plus a ready-to-paste snippet for the client
// the user picked. Copy actions report through a toast.
Label harnessConfigError(std::string_view error) {
    if (error == "No Gale backups found for this client file")
        return {"No Gale backups found for this client file", "未找到此客户端文件的 Gale 备份"};
    if (error == "Choose a valid Gale backup for this client file")
        return {"Choose a valid Gale backup for this client file", "请选择此客户端文件对应的有效 Gale 备份"};
    if (error == "The backup changed. Preview it again before restoring.")
        return {"The backup changed. Preview it again before restoring.", "备份已变更，请重新预览后再恢复。"};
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
    // Pin the advertised list for the dialog lifetime: a background overview
    // refresh must not change the selection or the batch after preview.
    auto choices = UseState(harnessModelChoices(overview.available_models));
    auto selected = UseState<std::size_t>(0);
    auto model = UseState(TextEditingValue::FromText(""));
    auto all_models = UseState(false);
    auto use_catalog = UseState(false);
    auto matched = UseState<std::size_t>(0);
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
    const bool restoring = prepared && !prepared->restore_source.empty();
    const auto client_id = std::string{ids[client.Get()]};
    const bool multi = client_id == "pi" || client_id == "opencode";
    const bool batch = multi && all_models.Get();
    const bool enrich = multi && use_catalog.Get();
    const bool manual = selected.Get() >= choices->size();
    const auto current = manual ? gale::trim(model->text) : choices.Get()[selected.Get()];
    auto labels = choices.Get();
    labels.push_back(tr({"Enter a model ID…", "手动输入模型 ID…"}));
    const auto description = multi
        ? tr({"Adds models to your picker without changing the default.", "添加到模型列表，保留当前默认模型。"})
        : tr({"Sets Gale and this model as the current default.", "将 Gale 和此模型设为当前默认选项。"});
    const auto verify = [=](bool restore, std::filesystem::path source) {
        if (busy.Get()) return;
        clear();
        const auto requested = batch ? choices.Get() : std::vector<std::string>{current};
        const std::string destination = gale::trim(file->text);
        const bool legacy_format = client_id == "opencode" && legacy.Get();
        busy = true;
        tasks.Launch([=]() -> Task<void> {
            const auto reply = co_await send(*http, credential, HttpMethod::Get, "/config");
            const std::string config_path = parseConfigPath(reply.status, reply.body);
            if (!reply.ok() || config_path.empty()) {
                busy = false;
                error = std::string{tr({"Could not confirm the gateway configuration path.",
                                       "无法确认网关配置文件路径。"})};
                co_return;
            }
            std::optional<gale::ModelCatalog> catalog;
            if (enrich && !restore) {
                catalog = co_await lookupModelsDevAsync(requested);
                if (!catalog) {
                    busy = false;
                    error = std::string{tr({"Cannot load models.dev. Retry or turn off autofill.",
                                            "无法加载 models.dev，请重试或关闭自动填充。"})};
                    co_return;
                }
                matched = catalog->size();
            }
            const auto next = prepareHarness(client_id, destination, url, requested,
                !credential.empty(), gale::pathFromUtf8(config_path), legacy_format, restore, source,
                catalog ? &*catalog : nullptr);
            busy = false;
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
            all_models = false;
            clear();
        }),
        restoring ? View{} : !multi ? Caption(description) : View{Row {
            Caption(!enrich ? description : prepared
                ? std::format("{} {}/{} · {}", tr({"Matched", "已匹配"}), matched.Get(), batch ? choices->size() : 1,
                              tr({"Unmatched IDs use defaults.", "未匹配的模型沿用默认值。"}))
                : tr({"Download the public catalog and match IDs locally.", "下载公开目录，在本机匹配模型 ID。"})).With(Grow()),
            Switch(tr({"Autofill from models.dev", "从 models.dev 自动填充"}), enrich)
                .With(Enabled(!busy.Get())).OnChanged([=](bool on) { use_catalog = on; clear(); }),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center))},
        restoring || choices->empty() ? View{} : View{Row {
            batch ? Caption(tr({"All listed models, excluding wildcard routes", "导入全部具体模型，跳过通配路由"})).With(Grow())
                  : LabeledSelect(tr({"Gale model", "Gale 模型"}),
                        Select(labels, selected.Get(), [](const std::string &item) { return Text(item); })
                            .With(Enabled(!busy.Get())).OnChanged([=](std::size_t index) {
                                selected = index;
                                clear();
                            })).With(Grow()),
            multi && choices->size() > 1
                ? View{Switch(std::format("{} ({})", tr({"All models", "全部模型"}), choices->size()), batch)
                    .With(Enabled(!busy.Get())).OnChanged([=](bool on) { all_models = on; clear(); })}
                : View{},
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center))},
        !restoring && manual && !batch ? View{TextField(model).Label(tr({"Model ID", "模型 ID"})).With(Enabled(!busy.Get()))
            .OnChanged([=](const TextEditingValue &value) { model = value; clear(); })} : View{},
        TextField(file).Label(tr({"Client configuration file", "客户端配置文件"})).With(Enabled(!busy.Get()))
            .OnChanged([=](const TextEditingValue &value) { file = value; clear(); }),
        !restoring && client_id == "opencode"
            ? View{Switch(tr({"Use OpenCode v1 format", "使用 OpenCode v1 格式"}), legacy.Get())
                .With(Enabled(!busy.Get())).OnChanged([=](bool on) { legacy = on; clear(); })}
            : View{},
    prepared ? [&] {
        if (restoring) {
            const auto backups = prepared->backups;
            const auto index = std::ranges::find(backups, prepared->restore_source) - backups.begin();
            return View{Column {
                LabeledSelect(tr({"Restore from (newest first)", "恢复来源（最新在前）"}),
                    Select(prepared->backup_labels, static_cast<std::size_t>(index), [](const std::string &label) {
                        return Text(label);
                    }).OnChanged([backups, verify](std::size_t pos) {
                        if (pos < backups.size()) verify(true, backups[pos]);
                    })),
                FactRow(tr({"Destination", "恢复到"}), gale::pathToUtf8(prepared->path)),
                Caption(!prepared->wouldChange() ? tr({"Already identical to this backup.", "当前文件与此备份一致。"})
                    : prepared->exists ? tr({"This replaces the entire file. Gale will back up the current version first.",
                                             "将替换整个文件，恢复前会先备份当前版本。"})
                                       : tr({"This recreates the missing client file.", "将从备份重新创建客户端文件。"})),
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch))};
        }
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
        restoring || credential.empty() ? View{} : Caption(client_id == "claude"
            ? tr({"Set ANTHROPIC_AUTH_TOKEN in the client environment.", "请在客户端环境中设置 ANTHROPIC_AUTH_TOKEN。"})
            : tr({"Set GALE_API_KEY in the client environment.", "请在客户端环境中设置 GALE_API_KEY。"})),
        error->empty() ? View{} : ErrorText(error.Get()),
        report->empty() ? View{} : Caption(report.Get()),
        Row {
            OutlinedBtn(Button(tr({"Close", "关闭"})).OnClick([=] { open = false; })),
            TextBtn(Button(restoring ? tr({"Cancel restore", "取消恢复"}) : tr({"Restore backup…", "恢复备份…"}))
                .With(Enabled(!busy.Get())).OnClick([=] {
                    if (restoring) clear();
                    else verify(true, {});
                })),
            Spacer().With(Grow()),
            restoring ? View{} : OutlinedBtn(Button(busy.Get() ? tr({"Checking…", "检查中…"}) : tr({"Check file", "检查文件"}))
                .With(Enabled(!busy.Get() && (batch || !current.empty()))).OnClick([=] { verify(false, {}); })),
            TonalBtn(Button(restoring ? tr({"Confirm restore", "确认恢复"}) : tr({"Apply to file", "写入文件"}))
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
                    std::string message = restoring ? tr({"Restored. Restart the client to load the settings.",
                                                          "已恢复，重启客户端后生效。"})
                                                    : tr({"Saved. Restart the client to load the settings.",
                                                          "已保存，重启客户端后生效。"});
                    if (!saved->backup.empty())
                        message += std::format("\n{} {}", tr({"Backup saved to", "备份已保存至"}),
                                               gale::pathToUtf8(saved->backup));
                    report = std::move(message);
                }), true),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

namespace {
[[huxerui::composable]]
View QuickConnectCard(const Overview &overview, State<bool> harness_open, bool authenticated) {
    const ThemeSpec &theme = UseTheme();
    const auto clipboard = UseApplication().Clipboard();
    auto toast = UseToast();
    auto client_kind = UseState<std::size_t>(0);
    const auto models = harnessModelChoices(overview.available_models);
    const std::string kind = client_kind.Get() == 1 ? "claude"
                             : client_kind.Get() == 2 ? "curl"
                                                      : "openai";
    const std::string url = clientConnectBase(kind, consoleUrl(options.https, options.port));
    const std::string snippet = clientConnectSnippet(kind, url, models.empty() ? "MODEL_ID" : models.front(),
                                                     authenticated);
    return Card(Column {
        Row {
            SectionTitle(tr({"Client setup", "客户端接入"}),
                         tr({"Local OpenAI and Anthropic compatible base URL",
                             "本地 OpenAI 与 Anthropic 兼容接口地址"}))
                .With(Grow()),
            OutlinedBtn(Button(tr({"Configure CLI clients", "配置编程客户端"}))
                            .OnClick([=] { harness_open = true; })),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        Row {
            InsetSurface(Row {
                Mono(url, kFontBody, theme.colors.on_surface).With(Grow()),
            }.With(CrossAlign(CrossAxisAlignment::Center)))
                .With(Grow()),
            OutlinedBtn(Button(tr({"Copy address", "复制地址"})).OnClick([clipboard, toast, url] {
                clipboard->WriteText(url);
                toast.Show(tr({"Endpoint copied", "已复制本地接口地址"}));
            }), true),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        SegmentedButton({"OpenAI", "Claude Code", "cURL"}, client_kind.Get())
            .OnChanged([client_kind](std::size_t choice) { client_kind = choice; }),
        Row {
            Caption(tr({"Snippet", "调用示例"})).With(Grow()),
            OutlinedBtn(Button(tr({"Copy snippet", "复制示例"})).OnClick([clipboard, toast, snippet] {
                clipboard->WriteText(snippet);
                toast.Show(tr({"Snippet copied", "已复制示例代码"}));
            }), true),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        InsetSurface(SelectionArea { Mono(snippet, kFontSmall, theme.colors.on_surface) }),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

[[huxerui::composable]]
View GatewayStatusCard(const Overview &overview, double uptime_boost) {
    return Card(Column {
        Row {
            SectionTitle(tr({"Gateway status", "运行状态"})).With(Grow()),
            overview.running
                ? View{Caption(tr({"Running", "运行中"}))}
                : View{StatusTag(tr({"Stopped", "已停止"}), ToneRole::Error)},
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
                step.done ? glyph(Ico::Check, 14.0F, theme.colors.primary)
                          : Caption(std::format("{}.", i + 1)).With(Frame{.width = 16.0F}),
                Column {
                    BodyStrong(tr(step.title)),
                    Caption(tr(step.description)),
                }.With(Grow(), Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                step.done
                    ? View{Caption(tr({"Done", "已完成"}))}
                    : View{TonalBtn(Button(tr(step.action)).OnClick([=] {
                          if (copy_step) {
                              clipboard->WriteText(endpoint);
                              toast.Show(tr({"Endpoint copied", "已复制本地接口地址"}));
                          } else {
                              navigate(step.target_page);
                          }
                      }), true)},
            }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center),
                   Padding(EdgeInsets::Symmetric(0.0F, 3.0F))));
        }
        return Column { std::move(rows) }
            .With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
    };

    if (status.all_done) {
        View strip = Row {
            Caption(std::format("{} ({}/{})", tr({"Setup checklist", "配置步骤"}),
                                status.completed, status.total))
                .With(Grow()),
            TextBtn(Button(collapsed.Get() ? tr({"Show checklist", "展开步骤"})
                                           : tr({"Hide checklist", "收起步骤"}))
                        .OnClick([collapsed] { collapsed = !collapsed.Get(); })),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center));
        if (collapsed.Get()) {
            return strip;
        }
        return Column {
            std::move(strip),
            Card(stepsView()),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
    }
    return Card(Column {
        Row {
            SectionTitle(tr({"Setup checklist", "配置步骤"})).With(Grow()),
            Caption(std::format("{}/{}", status.completed, status.total)),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        ProgressBar(static_cast<float>(status.completed) /
                    static_cast<float>(status.total)),
        stepsView(),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}
} // namespace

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
                            : View{InsetSurface(
                                  Row {
                                      StatusTag(tr({"Gateway unreachable", "网关连接断开"}),
                                                ToneRole::Error),
                                      Caption(std::string{data.stale_error}).With(Grow()),
                                  }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)))};
    View header = Row {
        SectionTitle(details.Get() ? tr({"Monitoring", "运行监控"})
                                   : tr({"Overview", "工作台概览"}),
                     details.Get() ? tr({"Traffic, relay health, and token breakdown",
                                         "流量趋势、节点健康与令牌明细"})
                                   : tr({"Local endpoints, models, and traffic summary",
                                         "本地接口、可用模型与流量摘要"}))
            .With(Grow()),
        SegmentedButton({tr({"Simple overview", "简洁概览"}),
                         tr({"Full monitoring", "运行监控"})},
                        details.Get() ? 1 : 0)
            .OnChanged([details](std::size_t choice) { details = (choice == 1); }),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center));
    if (!details.Get()) {
        return StyledScroll(
            Column {
                stale_banner,
                std::move(header),
                OnboardingCard(overview, navigate),
                Row {
                    QuickConnectCard(overview, harness_open, !key->empty()).With(Grow(3)),
                    GatewayStatusCard(overview, uptime_boost)
                        .With(Frame{.width = 268.0F}),
                }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Start)),
                TrafficPanel(overview, [details] { details = true; }),
                AvailableModelsPanel(overview, [navigate] { navigate(2); }),
            }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch),
                   Padding(EdgeInsets{.right = 10.0F})))
            .With(Grow());
    }
    const double share = overview.total_requests == 0
                             ? 1.0
                             : static_cast<double>(overview.total_success) /
                                   static_cast<double>(overview.total_requests);
    return StyledScroll(
        Column {
            stale_banner,
            std::move(header),
            Row {
                StatTile(tr({"Total requests", "总请求数"}),
                         humanCount(overview.total_requests),
                         std::format("{} {}", overview.active_requests,
                                     tr({"in flight", "进行中"})))
                    .With(Grow()),
                StatTile(tr({"Success rate", "成功率"}),
                         percentOf(overview.total_success, overview.total_requests),
                         std::format("{} {} / {} {}", humanCount(overview.total_success),
                                     tr({"ok", "成功"}), humanCount(overview.total_failure),
                                     tr({"failed", "失败"})),
                         overview.total_requests > 0 && share < 0.9,
                         ProgressBar(static_cast<float>(share)))
                    .With(Grow()),
                StatTile(tr({"Total tokens", "总令牌数"}), tokens,
                         std::format("{} / {}", humanTokens(overview.tokens_prompt),
                                     humanTokens(overview.tokens_completion)))
                    .With(Grow())
                    .OnClick([=] { token_open = true; }),
                StatTile(tr({"Total cost", "总花费"}), usd(overview.cost_usd),
                         tr({"priced relays only", "仅计价中转站"}))
                    .With(Grow()),
            }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            Row {
                TrafficPanel(overview).With(Grow()),
                Column {
                    Card(Column {
                        Row {
                            SectionTitle(tr({"Gateway", "网关"})).With(Grow()),
                            overview.running
                                ? View{Caption(tr({"Running", "运行中"}))}
                                : View{StatusTag(tr({"Stopped", "已停止"}), ToneRole::Error)},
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
                    Card(Column {
                        Row {
                            Caption(tr({"Response cache", "响应缓存"})).With(Grow()),
                            Caption(overview.cache_enabled ? tr({"Enabled", "已开启"})
                                                           : tr({"Disabled", "已关闭"})),
                        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
                        Row {
                            Column {
                                Caption(tr({"Hits", "命中"})),
                                BodyStrong(humanCount(overview.cache_hits)),
                            }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
                            Column {
                                Caption(tr({"Misses", "未命中"})),
                                BodyStrong(humanCount(overview.cache_misses)),
                            }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
                            Column {
                                Caption(tr({"Entries", "条目"})),
                                BodyStrong(humanCount(overview.cache_entries)),
                            }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
                        }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch))),
                }.With(Frame{.width = 304.0F}, Spacing(12.0F),
                       CrossAlign(CrossAxisAlignment::Stretch)),
            }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            RelayHealthPanel(overview, key, std::move(on_logs)),
            ModelUsagePanel(overview),
            UseWindow().ClientSize().width >= 1140.0F
                ? View{Row {
                      AvailableModelsPanel(overview, {}, true).With(Grow()),
                      Column {
                          EndpointCard(data.config_path),
                      }.With(Frame{.width = 304.0F}, CrossAlign(CrossAxisAlignment::Stretch)),
                  }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Start))}
                : View{Column {
                    AvailableModelsPanel(overview),
                    EndpointCard(data.config_path),
                }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch))},
        }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch),
               Padding(EdgeInsets{.right = 10.0F})))
        .With(Grow());
}
