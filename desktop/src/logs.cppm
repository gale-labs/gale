export module gale.desktop.logs;
import std;
import huxerui;
import gale.core;
import gale.desktop.logic_logs;
import gale.desktop.kit;
import gale.desktop.runtime;

using namespace huxerui;
using namespace lrdesktop;

// Which entry the detail dialog is about. Keyed by `seq`, not by list index: a
// poll inserts rows at the top, so an index would point at a different entry by
// the time the dialog paints.
export struct LogDetail {
    bool open = false;
    std::uint64_t seq = 0;
};

export [[huxerui::composable]]
View LogRow(const LogLine &line, bool selected, std::function<void()> on_open) {
    const ThemeSpec &theme = UseTheme();
    const bool is_error = line.level == "error";
    const bool is_warn = line.level == "warn";
    const bool failed = !line.status.empty() && line.status.front() != '2';

    std::string flow = line.ingress_protocol;
    if (!line.upstream_protocol.empty() && line.upstream_protocol != line.ingress_protocol) {
        flow = std::format("{} / {}", line.ingress_protocol, line.upstream_protocol);
    }

    Views meta;
    if (!line.path.empty()) {
        meta.Add(Mono(line.path, kFontSmall, theme.colors.on_surface_variant));
    }
    if (!flow.empty()) {
        meta.Add(Caption(flow));
    }
    if (!line.provider.empty()) {
        meta.Add(Caption(line.provider));
    }
    if (line.stream) {
        meta.Add(Caption("SSE"));
    }
    if (line.cache_status == "hit") {
        meta.Add(Caption(tr({"Cache hit", "缓存命中"})));
    }
    if (line.prompt_tokens + line.completion_tokens > 0) {
        meta.Add(Mono(std::format("{} tok", humanTokens(line.prompt_tokens +
                                                          line.completion_tokens)),
                      kFontSmall, theme.colors.on_surface_variant));
    }
    if (line.cost_usd > 0.0) {
        meta.Add(Mono(usd(line.cost_usd), kFontSmall, theme.colors.on_surface_variant));
    }

    const std::string time_text = formatLogTimestamp(line.time, line.datetime, false);
    const std::string headline = !line.model.empty()
                                     ? line.model
                                     : (!line.message.empty() ? line.message : std::string{"—"});

    Views main_row;
    main_row.Add(Mono(time_text, kFontSmall, theme.colors.on_surface_variant)
                     .With(Frame{.width = 68.0F}));
    main_row.Add(MonoLine(headline, kFontBody, theme.colors.on_surface).With(Grow()));
    if (is_error || is_warn) {
        main_row.Add(StatusTag(is_error ? std::string{tr({"error", "错误"})}
                                        : std::string{tr({"warn", "警告"})},
                               is_error ? ToneRole::Error : ToneRole::Warn));
    }
    if (line.failover) {
        main_row.Add(StatusTag(tr({"Failover", "故障转移"}), ToneRole::Warn));
    }
    main_row.Add(Mono(line.status.empty() ? std::string{"—"} : line.status, kFontSmall,
                      failed ? theme.colors.error : theme.colors.on_surface_variant)
                     .With(Frame{.width = 44.0F}));
    main_row.Add(Mono(humanMillis(line.latency_ms), kFontSmall,
                      theme.colors.on_surface_variant)
                     .With(Frame{.width = 68.0F}));

    return Column {
        InteractiveRow(
            Column {
                Row { std::move(main_row) }
                    .With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
                meta.Size() == 0
                    ? View{}
                    : View{Row { std::move(meta) }
                               .With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center),
                                     Padding(EdgeInsets{.left = 76.0F}))},
            }.With(Padding(EdgeInsets::Symmetric(10.0F, 8.0F)), Spacing(3.0F),
                   CrossAlign(CrossAxisAlignment::Stretch)),
            std::move(on_open),
            selected),
        Hairline(),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
}

namespace {
// One horizontal bar split into the three phases a request spends time in.
// Stacked rather than three separate numbers because the question is "where did
// the second go", and that is a proportion, not a value.
View TimingBar(const LogLine &line, const ThemeSpec &theme) {
    const double wait = std::max(0.0, line.wait_ms);
    const double ttfb = std::max(0.0, line.ttfb_ms);
    const double stream = std::max(0.0, line.stream_ms);
    const double total = wait + ttfb + stream;
    if (total <= 0.0) {
        return Caption(tr({"The gateway recorded no phase breakdown for this request.",
                           "网关没有记录这次请求的耗时拆解。"}));
    }
    const auto share = [total](double value) {
        // A phase that took a sliver still gets a visible sliver: a zero-width
        // segment would read as "this phase did not happen".
        return std::max(static_cast<float>(value / total), 0.03F);
    };
    const auto segment = [&theme](double value, Color color) {
        // A Spacer, not `View{}`: this toolkit refuses to modify an empty view
        // ("Cannot modify an empty HuxerUI view"), so the coloured block has to
        // start from something that exists.
        return View{Spacer()}.With(Grow(std::max(static_cast<float>(value), 0.03F)),
                                   Frame{.height = 10.0F}, Background(color),
                                   CornerRadius(5.0F));
    };
    (void)share;
    return Column {
        Row {
            segment(wait / total, theme.colors.surface_container_highest),
            segment(ttfb / total, theme.colors.primary),
            segment(stream / total, withAlpha(theme.colors.primary, 0.45F)),
        }.With(Spacing(2.0F)),
        Row {
            Caption(std::format("{} {}", tr({"wait", "等待"}), humanMillis(wait))),
            Caption(std::format("{} {}", tr({"first byte", "首包"}), humanMillis(ttfb))),
            Caption(std::format("{} {}", tr({"stream", "流式"}), humanMillis(stream))),
        }.With(Spacing(14.0F)),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
}
} // namespace

export [[huxerui::composable]]
View LogDetailCard(const LogLine &line, std::function<void()> on_close,
                   std::function<void()> on_settings) {
    const ThemeSpec &theme = UseTheme();
    const auto clipboard = UseApplication().Clipboard();
    auto toast = UseToast();
    const bool is_error = line.level == "error";
    const bool is_warn = line.level == "warn";
    const bool http_bad = !line.status.empty() && line.status.front() != '2';

    Views flags;
    if (is_error || is_warn) {
        flags.Add(StatusTag(is_error ? tr({"Error", "错误"}) : tr({"Warning", "警告"}),
                            is_error ? ToneRole::Error : ToneRole::Warn));
    }
    if (http_bad) {
        flags.Add(StatusTag(std::format("HTTP {}", line.status), ToneRole::Error));
    }
    if (line.failover) {
        flags.Add(StatusTag(tr({"Failover", "故障转移"}), ToneRole::Warn));
    }

    const auto orDash = [](const std::string &value) {
        return value.empty() ? std::string{"—"} : value;
    };
    const std::string model_line = line.upstream_model.empty()
                                       ? orDash(line.model)
                                       : std::format("{} / {}", orDash(line.model),
                                                     line.upstream_model);
    const std::string protocol_line =
        line.ingress_protocol.empty() && line.upstream_protocol.empty()
            ? std::string{"—"}
            : std::format("{} / {}", orDash(line.ingress_protocol),
                          orDash(line.upstream_protocol));
    const std::string attempt_line = line.attempts_total > 0
                                         ? std::format("{}/{}", line.attempt,
                                                       line.attempts_total)
                                         : std::string{"—"};
    const bool bodies_missing = line.request_body.empty() && line.response_body.empty();

    std::string mode_line = orDash(line.kind);
    if (line.stream) {
        mode_line += "  SSE";
    }
    if (line.cache_status == "hit") {
        mode_line += std::format("  {}", tr({"Cache hit", "缓存命中"}));
    }

    Views facts;
    facts.Add(FactRow(tr({"Time", "时间"}),
                      formatLogTimestamp(line.time, line.datetime, true)));
    facts.Add(FactRow(tr({"Status", "HTTP 状态"}),
                      line.status.empty() ? std::string{"—"} : std::format("HTTP {}", line.status),
                      http_bad));
    facts.Add(FactRow(tr({"Mode", "请求类型"}), mode_line));
    facts.Add(FactRow(tr({"Request ID", "请求 ID"}), orDash(line.request_id)));
    facts.Add(FactRow(tr({"Protocol", "协议"}), protocol_line));
    facts.Add(FactRow(tr({"Model", "模型"}), model_line));
    facts.Add(FactRow(tr({"Relay", "中转站"}), orDash(line.provider)));
    facts.Add(FactRow(tr({"Client", "客户端"}), orDash(line.client_ip)));
    facts.Add(FactRow(tr({"Attempt", "尝试"}), attempt_line));
    facts.Add(FactRow(tr({"Bytes in / out", "字节 入 / 出"}),
                      std::format("{} / {}", humanBytes(line.bytes_in),
                                  humanBytes(line.bytes_out))));

    return DialogCard(Column {
        Row {
            SectionTitle(tr({"Request detail", "请求详情"})).With(Grow()),
            CompactIconBtn(
                IconButton(ImageVariant{icon(Ico::X)}, tr({"Close", "关闭"}))
                    .OnClick(on_close)),
        }.With(CrossAlign(CrossAxisAlignment::Center)),
        flags.Size() == 0 ? View{} : View{Flow { std::move(flags) }.With(Spacing(6.0F))},
        SectionTitle(tr({"Request & routing", "请求与路由"})),
        Column { std::move(facts) }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        SectionTitle(tr({"Latency breakdown", "耗时分布"}),
                     humanMillis(line.latency_ms)),
        TimingBar(line, theme),
        SectionTitle(tr({"Tokens & cost", "令牌与花费"})),
        Row {
            FactRow(tr({"Prompt", "输入"}), humanTokens(line.prompt_tokens)),
            FactRow(tr({"Completion", "输出"}), humanTokens(line.completion_tokens)),
            FactRow(tr({"Cost", "花费"}), usd(line.cost_usd)),
        }.With(Spacing(20.0F)),
        SectionTitle(tr({"Message", "消息"})),
        InsetSurface(SelectionArea { Body(orDash(line.message)) }),
        line.error.empty() ? View{} : ErrorText(line.error),
        bodies_missing
            ? View{Row {
                  Caption(tr({"Request and response bodies were not logged.",
                              "未保存此次请求的输入与响应正文。"})).With(Grow()),
                  OutlinedBtn(Button(tr({"Enable body logging", "开启正文日志"})).OnClick(on_settings),
                              true),
              }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center))}
            : Column {
                  Row {
                      SectionTitle(tr({"Request body", "请求正文"})).With(Grow()),
                      CompactIconBtn(
                          IconButton(ImageVariant{icon(Ico::Copy)},
                                     tr({"Copy request body", "复制请求正文"}))
                              .OnClick([=] {
                                  if (clipboard->WriteText(line.request_body)) {
                                      toast.Show(tr({"Request body copied", "已复制请求正文"}));
                                  }
                              })),
                  }.With(CrossAlign(CrossAxisAlignment::Center)),
                  InsetSurface(SelectionArea { Mono(line.request_body, kFontSmall) }),
                  Row {
                      SectionTitle(tr({"Response body", "响应正文"})).With(Grow()),
                      CompactIconBtn(
                          IconButton(ImageVariant{icon(Ico::Copy)},
                                     tr({"Copy response body", "复制响应正文"}))
                              .OnClick([=] {
                                  if (clipboard->WriteText(line.response_body)) {
                                      toast.Show(tr({"Response body copied", "已复制响应正文"}));
                                  }
                              })),
                  }.With(CrossAlign(CrossAxisAlignment::Center)),
                  InsetSurface(SelectionArea { Mono(line.response_body, kFontSmall) }),
              }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        Row {
            OutlinedBtn(Button(tr({"Close", "关闭"})).OnClick(on_close)),
        }.With(MainAlign(MainAxisAlignment::End)),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

namespace {
// ── logs: filter bar + totals ──────────────────────────────────────────────

// What a filter id is called. The ids come from `levelIds()` / `kindIds()` in
// the logic layer, which is also what `filterLogs` compares against; only the
// wording lives here, in both languages.
Label levelLabel(std::string_view id) {
    if (id == "info") return {"Info", "信息"};
    if (id == "warn") return {"Warn", "警告"};
    if (id == "error") return {"Error", "错误"};
    return {"All levels", "全部级别"};
}

Label kindLabel(std::string_view id) {
    if (id == "chat") return {"Chat", "对话"};
    if (id == "responses") return {"Responses", "Responses"};
    if (id == "anthropic") return {"Anthropic", "Anthropic"};
    if (id == "gemini") return {"Gemini", "Gemini"};
    if (id == "embeddings") return {"Embeddings", "向量"};
    if (id == "other") return {"Other", "其他"};
    return {"All kinds", "全部类型"};
}
} // namespace

export [[huxerui::composable]]
View LogFilters(State<std::string> query, State<std::string> level, State<std::string> kind,
                State<std::string> outcome, bool live, bool offline, LogTotals totals) {
    const ThemeSpec &theme = UseTheme();
    auto input = UseState(TextEditingValue::FromText(query.Get()));
    // The page can clear the query from outside ("Reset filters"), so the box
    // follows it; without this the filters reset while the old text stays put.
    auto synced = UseState(query.Get());
    if (synced.Get() != query.Get()) {
        synced = query.Get();
        if (input->text != query.Get()) {
            input = TextEditingValue::FromText(query.Get());
        }
    }

    // Three states, because "nothing new for a while" and "the gateway stopped
    // answering" are different problems and only one of them is the operator's.
    const ToneRole pulse = offline ? ToneRole::Error : live ? ToneRole::Ok : ToneRole::Warn;
    const Label pulse_text = offline ? Label{"Offline", "离线"}
                              : live  ? Label{"Live updates", "实时更新"}
                                      : Label{"Paused", "已暂停"};

    const auto pick = [](const std::vector<std::string> &ids, std::string_view current,
                         Label (*name)(std::string_view)) {
        std::vector<std::string> labels;
        labels.reserve(ids.size());
        for (const auto &id : ids) {
            labels.push_back(tr(name(id)));
        }
        return Select(labels,
                      static_cast<std::size_t>(std::ranges::find(ids, current) - ids.begin()),
                      [](const std::string &item) { return Text(item); });
    };

    return Column {
        Row {
            SearchField(input,
                        tr({"Search model, relay or id...",
                            "按模型、中转站或 ID 搜索…"}),
                        [=](const TextEditingValue &value) {
                            input = value;
                            query = value.text;
                        })
                .With(Grow()),
            LabeledSelect(tr({"Level", "级别"}),
                          pick(levelIds(), level.Get(), levelLabel)
                              .OnChanged([=](std::size_t position) {
                                  if (position < levelIds().size()) {
                                      level = levelIds()[position];
                                  }
                              }))
                .With(Frame{.width = 126.0F}),
            LabeledSelect(tr({"Kind", "类型"}),
                          pick(kindIds(), kind.Get(), kindLabel)
                              .OnChanged([=](std::size_t position) {
                                  if (position < kindIds().size()) {
                                      kind = kindIds()[position];
                                  }
                              }))
                .With(Frame{.width = 132.0F}),
            offline
                ? View{StatusTag(tr({"Offline", "离线"}), ToneRole::Error)}
                : (!live ? View{Caption(tr({"Paused", "已暂停"}))}
                         : View{Caption(tr({"Live", "实时"}))}),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::End)),
        Row {
            ForEach(std::vector<std::string>{"all", "cache", "failover", "errors"},
                    [=](const std::string &id) {
                        std::size_t position = 0;
                        for (std::size_t i = 0; i < outcomeIds.size(); ++i) {
                            if (outcomeIds[i] == id) {
                                position = i;
                            }
                        }
                        return Chip(tr(outcomes[position]), outcome.Get() == id)
                            .OnChanged([=](bool selected) {
                                if (selected) {
                                    outcome = id;
                                }
                            });
                    }),
        }.With(Spacing(8.0F)),
        InsetSurface(Row {
            Caption(tr({"Matched", "匹配"})),
            Mono(std::format("{} {}", humanCount(totals.requests), tr({"requests", "请求"})),
                 kFontSmall),
            Mono(std::format("{} {}", humanTokens(totals.tokens), tr({"tokens", "令牌"})),
                 kFontSmall),
            Mono(std::format("{} {}", humanCount(totals.cache_hits), tr({"cache", "缓存"})),
                 kFontSmall),
            totals.failed > 0
                ? View{StatusTag(std::format("{} {}", humanCount(totals.failed),
                                             tr({"failed", "失败"})),
                                 ToneRole::Error)}
                : View{Mono(std::format("{} {}", humanCount(totals.failed),
                                        tr({"failed", "失败"})),
                            kFontSmall)},
            totals.cost_usd > 0.0 ? View{Mono(usd(totals.cost_usd), kFontSmall)} : View{},
        }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Center))),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

// Export writes the text to a scratch file first, because the save picker takes
// an existing local file rather than bytes. The scratch copy is what makes a
// cancel a no-op: nothing was ever written where the user pointed.
export Task<void> exportLogs(std::shared_ptr<FilePicker> picker, File scratch,
                      std::string text, std::string name, std::string kind,
                      std::string extension, std::string content_type) {
    if (!co_await scratch.WriteStringAsync(std::move(text))) {
        co_return;
    }
    co_await picker->SaveFileAsync(
        scratch, SaveFileOptions{.suggested_name = name,
                                 .filter = {.name = kind,
                                            .extensions = {extension},
                                            .content_types = {content_type}}});
}
