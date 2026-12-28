export module gale.desktop.routes;
import std;
import huxerui;
import gale.core;
import gale.desktop.logic_routes;
import gale.desktop.kit;
import gale.desktop.runtime;

using namespace huxerui;
using namespace lrdesktop;

export struct RouteEditor {
    bool open = false;
    bool creating = false;
    std::size_t index = 0;
    std::string model;
};

export struct RouteRemoval {
    bool open = false;
    std::string model;
};

export [[huxerui::composable]]
View EditRouteCard(std::size_t index, bool creating, PageData data, State<std::string> key,
                   State<RouteEditor> editor, std::function<void()> on_saved,
                   std::function<void()> on_conflict = {}) {
    auto http = UseService<HttpClient>();
    auto busy = UseState(false);
    auto error = UseState(std::string{});
    auto tasks = UseTaskScope();
    const std::string credential = key;

    // Same asymmetry as the relay editor: the parsed default is `false`
    // because a route the server never sent is not serving, but a route being
    // created now is. Seeding it off would add a route that never matches.
    auto editing_model = UseState(creating ? std::string{} : editor->model);
    auto base_revision = UseState(configRevisionOf(data.config_json));
    const std::size_t live_index =
        creating ? data.routes.size() : routeIndexByModel(data.config_json, editing_model.Get());
    const bool target_missing = !creating && live_index >= data.routes.size();
    Route seed = creating || target_missing ? Route{} : data.routes[live_index];
    if (creating) {
        seed.enabled = true;
    }
    const std::optional<std::uint64_t> server_revision = configRevisionOf(data.config_json);
    const bool stale_revision =
        server_revision.has_value() && base_revision.Get().has_value() &&
        *server_revision != *base_revision.Get();
    const RouteDraft initial = draftOf(seed);
    auto model = UseState(TextEditingValue::FromText(initial.model));
    auto enabled = UseState(initial.enabled);
    auto policy = UseState(initial.policy);
    // The chain is edited as a list, never as text: the previous editor asked
    // the operator to type `relay · model` with a Unicode middle dot, which no
    // keyboard has, and a typo there silently pointed the route at nothing.
    auto chain = UseStateList(initial.targets);
    std::vector<std::string> initial_kinds;
    initial_kinds.reserve(initial.targets.size());
    for (const auto &t : initial.targets) {
        const std::string k = targetKind(t);
        initial_kinds.push_back(k.empty() ? "provider" : k);
    }
    auto hop_kinds = UseStateList(std::move(initial_kinds));

    const std::vector<std::string> policies = routePolicyChoices(data.config_json);
    const std::string server_policy = routingPolicyOf(data.config_json);
    const std::vector<std::string> groups = allGroupNames(data.providers);
    std::vector<std::string> provider_ids;
    for (const auto &provider : data.providers) {
        provider_ids.push_back(provider.id);
    }
    std::vector<std::string> route_names;
    for (const auto &route : data.routes) {
        if (creating || route.model != seed.model) {
            route_names.push_back(route.model);
        }
    }

    const auto close = [=] {
        if (!busy) {
            editor.Update([](RouteEditor &state) { state.open = false; });
        }
    };

    Views hops;
    for (std::size_t i = 0; i < chain.Size(); ++i) {
        const RouteTarget target = chain.At(i);
        const std::string inferred_kind = targetKind(target);
        const std::string kind =
            !inferred_kind.empty()
                ? inferred_kind
                : (i < hop_kinds.Size() && !hop_kinds.At(i).empty() ? hop_kinds.At(i)
                                                                    : std::string{"provider"});
        std::vector<std::string> names =
            kind == "group" ? groups : kind == "route" ? route_names : provider_ids;
        // A hop pointing at something that no longer exists keeps its name in
        // the list, so opening the editor does not silently retarget it.
        const std::string current = targetName(target);
        if (!current.empty() && std::ranges::find(names, current) == names.end()) {
            names.insert(names.begin(), current);
        }
        if (names.empty()) {
            names.emplace_back();
        }
        std::vector<std::string> models{"", target.model};
        if (target.model.empty()) {
            models.pop_back();
        }
        for (const auto &one : targetModels(target, data.providers)) {
            if (std::ranges::find(models, one) == models.end()) {
                models.push_back(one);
            }
        }
        const auto found_name = std::ranges::find(names, current);
        const std::size_t selected_name =
            found_name != names.end() ? static_cast<std::size_t>(found_name - names.begin()) : 0;
        const auto selected_model =
            static_cast<std::size_t>(std::ranges::find(models, target.model) - models.begin());
        const auto selected_policy =
            static_cast<std::size_t>(std::ranges::find(policies, target.policy) - policies.begin());
        const std::string problem = targetProblem(target, data.providers, data.routes);
        const std::size_t members = enabledGroupMembers(target, data.providers);

        Views steps;
        steps.Add(Caption(std::format("{}", i + 1)).With(Frame{.width = 18.0F}));
        const std::vector<std::string> kinds{"provider", "group", "route"};
        steps.Add(LabeledSelect(
            tr({"Kind", "类型"}),
            Select(kinds, kind == "group" ? 1 : kind == "route" ? 2 : 0,
                   [](const std::string &item) { return Text(item); })
                .With(Frame{.width = 132.0F})
                .OnChanged([=](std::size_t position) {
                    RouteTarget next = chain.At(i);
                    const std::string wanted =
                        position == 1 ? "group" : position == 2 ? "route" : "provider";
                    switchTargetKind(next, wanted, provider_ids, groups, route_names);
                    if (i < hop_kinds.Size()) {
                        hop_kinds.Set(i, wanted);
                    }
                    chain.Set(i, std::move(next));
                })));
        steps.Add(LabeledSelect(
            kind == "group" ? tr({"Group", "分组"})
            : kind == "route" ? tr({"Route", "路由"})
                               : tr({"Relay", "中转站"}),
            Select(names, selected_name, [](const std::string &item) {
                return Text(item.empty() ? std::string{tr({"(none)", "（未选）"})} : item);
            }).OnChanged([=](std::size_t position) {
                if (position >= names.size()) {
                    return;
                }
                RouteTarget next = chain.At(i);
                setTargetName(next, kind, names[position]);
                chain.Set(i, std::move(next));
            }))
                .With(Grow()));
        steps.Add(LabeledSelect(
            tr({"Upstream model", "上游模型"}),
            Select(models, selected_model, [](const std::string &item) {
                return Text(item.empty() ? std::string{tr({"route's own model", "路由自身模型"})}
                                         : item);
            }).With(Frame{.width = 200.0F}).OnChanged([=](std::size_t position) {
                if (position >= models.size()) {
                    return;
                }
                RouteTarget next = chain.At(i);
                next.model = models[position];
                chain.Set(i, std::move(next));
            })));
        steps.Add(LabeledSelect(
            tr({"Policy", "策略"}),
            Select(policies, selected_policy, [=](const std::string &item) {
                return Text(item.empty()
                                ? std::format("{} ({})", tr({"inherit", "继承"}), server_policy)
                                : item);
            }).With(Frame{.width = 150.0F}).OnChanged([=](std::size_t position) {
                if (position >= policies.size()) {
                    return;
                }
                RouteTarget next = chain.At(i);
                next.policy = policies[position];
                chain.Set(i, std::move(next));
            })));
        steps.Add(IconButton(ImageVariant{icon(Ico::ArrowUp)}, tr({"Move up", "上移"}))
                      .With(Enabled(i > 0))
                      .OnClick([=] {
                          if (i > 0) {
                              chain.Move(i, i - 1);
                              if (i < hop_kinds.Size()) {
                                  hop_kinds.Move(i, i - 1);
                              }
                          }
                      }));
        steps.Add(IconButton(ImageVariant{icon(Ico::ArrowDown)}, tr({"Move down", "下移"}))
                      .With(Enabled(i + 1 < chain.Size()))
                      .OnClick([=] {
                          if (i + 1 < chain.Size()) {
                              chain.Move(i, i + 1);
                              if (i + 1 < hop_kinds.Size()) {
                                  hop_kinds.Move(i, i + 1);
                              }
                          }
                      }));
        steps.Add(IconButton(ImageVariant{icon(Ico::Trash)}, tr({"Delete this hop", "删除这一跳"}))
                      .OnClick([=] {
                          chain.Erase(i);
                          if (i < hop_kinds.Size()) {
                              hop_kinds.Erase(i);
                          }
                      }));

        hops.Add(TonalCard(Column {
            Row { std::move(steps) }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::End)),
            problem.empty()
                ? (members > 0 ? View{Caption(std::format("{} {}", members,
                                                          tr({"enabled relays in this group",
                                                              "个已启用中转站在此分组"})))}
                               : View{})
                : View{Row {
                      glyph(Ico::Alert, 13.0F, toneOf(UseTheme(), ToneRole::Warn).fg),
                      Caption(problem),
                  }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center))},
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)))
                      .Key(static_cast<std::uint64_t>(i)));
    }

    return DialogCard(Column {
        SectionTitle(creating ? tr({"Add route", "新增路由"}) : tr({"Edit route", "编辑路由"}),
                     tr({"The chain is tried top to bottom; the first hop that answers wins.",
                         "目标链自上而下尝试，第一个应答的跳生效。"})),
        TextField(model).Label(tr({"Model name or wildcard", "模型名或通配符"})).OnChanged(
            [model](const TextEditingValue &value) { model = value; }),
        Row {
            LabeledSelect(
                tr({"Policy", "策略"}),
                Select(policies,
                       static_cast<std::size_t>(std::ranges::find(policies, policy.Get()) -
                                                policies.begin()),
                       [=](const std::string &item) {
                           return Text(item.empty()
                                           ? std::format("{} ({})", tr({"inherit", "继承"}),
                                                         server_policy)
                                           : item);
                       })
                    .OnChanged([=](std::size_t position) {
                        if (position < policies.size()) {
                            policy = policies[position];
                        }
                    }))
                .With(Grow()),
            Switch(tr({"Enabled", "启用"}), enabled).OnChanged(
                [enabled](bool value) { enabled = value; }),
        }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Center)),
        Divider(),
        Row {
            SectionTitle(tr({"Targets", "目标"})).With(Grow()),
            TonalBtn(Button(tr({"Add target", "新增目标"})).OnClick([=] {
                RouteTarget blank;
                if (!data.providers.empty()) {
                    blank.provider = data.providers.front().id;
                }
                chain.PushBack(std::move(blank));
                hop_kinds.PushBack("provider");
            }), true),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        ScrollView {
            Column {
                chain.Empty()
                    ? View{Caption(tr({"A route needs at least one target.",
                                       "路由至少需要一个目标。"}))}
                    : View{Column { std::move(hops) }.With(
                          Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch))},
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch),
                   Padding(EdgeInsets{.right = 12.0F})),
        }.With(Frame{.height = 300.0F}, ScrollBar()),
        target_missing
            ? View{ErrorText(tr({"This route was deleted elsewhere; cancel or save as new.",
                                 "该路由已在别处删除；请取消或另存为新路由。"}))}
            : stale_revision
                  ? View{Caption(tr({"Gateway config changed elsewhere. Reload latest or cancel before overwriting.",
                                     "网关配置已在别处更新。请先重新加载最新配置再保存，或取消编辑。"}))}
                  : View{},
        error->empty() ? View{} : ErrorText(error.Get()),
        Row {
            stale_revision
                ? View{OutlinedBtn(Button(tr({"Reload latest", "重新加载最新配置"}))
                                       .With(Enabled(!busy))
                                       .OnClick([=] {
                                           if (!creating && live_index < data.routes.size()) {
                                               const RouteDraft next_draft = draftOf(data.routes[live_index]);
                                               editing_model = data.routes[live_index].model;
                                               model = TextEditingValue::FromText(next_draft.model);
                                               enabled = next_draft.enabled;
                                               policy = next_draft.policy;
                                               chain.Clear();
                                               hop_kinds.Clear();
                                               for (const auto &t : next_draft.targets) {
                                                   chain.PushBack(t);
                                                   const std::string k = targetKind(t);
                                                   hop_kinds.PushBack(k.empty() ? "provider" : k);
                                               }
                                               error = std::string{};
                                           } else if (!creating) {
                                               error = std::string{tr({"This route was deleted elsewhere; cancel or save as new.",
                                                                       "该路由已在别处删除；请取消或另存为新路由。"})};
                                           } else {
                                               error = std::string{};
                                           }
                                           base_revision = server_revision;
                                       }))}
                : View{},
            OutlinedBtn(Button(tr({"Cancel", "取消"})).OnClick(close)),
            Button(busy ? tr({"Saving...", "保存中…"}) : tr({"Save", "保存"}))
                .With(Enabled(!busy && !target_missing))
                .OnClick([=] {
                    if (busy) {
                        return;
                    }
                    RouteDraft draft;
                    draft.model = model->text;
                    draft.policy = policy.Get();
                    draft.enabled = enabled.Get();
                    draft.targets.assign(chain.begin(), chain.end());
                    busy = true;
                    error = std::string{};
                    tasks.Launch([=]() -> Task<void> {
                        std::string problem;
                        const std::string raw =
                            creating ? addRoute(data.config_json, draft, problem)
                                     : editRouteByModel(data.config_json, editing_model.Get(), draft,
                                                        problem);
                        if (!problem.empty()) {
                            busy = false;
                            error = problem;
                            co_return;
                        }
                        const std::string document =
                            withConfigRevision(raw, base_revision.Get());
                        Reply reply = co_await saveConfig(*http, credential, document);
                        busy = false;
                        if (!reply.ok()) {
                            error = reply.reachable() ? formatSaveReply(reply.status, reply.body)
                                                      : reply.transport_error;
                            if (reply.status == 409 && on_conflict) {
                                on_conflict();
                            }
                            co_return;
                        }
                        editor.Update([](RouteEditor &state) { state.open = false; });
                        on_saved();
                    });
                }),
        }.With(Spacing(10.0F), MainAlign(MainAxisAlignment::End)),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

namespace {
[[huxerui::composable]]
// One hop, drawn as a numbered step. The chain is the answer to "what happens
// to my request", so it is shown as the request's path, not as a comma list:
// `1 Primary ──▶ 2 @fallbacks`. A hop that cannot serve says so on the hop.
View HopStep(const RouteTarget &hop, std::size_t number, PageData data) {
    const ThemeSpec &theme = UseTheme();
    const std::string problem = targetProblem(hop, data.providers, data.routes);
    const bool group = !hop.group.empty();
    const bool forward = !hop.route.empty();
    const std::string name = targetName(hop);
    const std::size_t members = enabledGroupMembers(hop, data.providers);

    Views caption;
    if (!hop.model.empty()) {
        caption.Add(Mono(hop.model, 11.5F, theme.colors.on_surface_variant));
    }
    if (group) {
        caption.Add(Caption(std::format("{} {}", members,
                                        tr({"enabled relays", "个已启用中转站"}))));
    }
    if (forward) {
        caption.Add(Caption(tr({"forwards to another route", "转发到另一条路由"})));
    }
    if (!hop.policy.empty()) {
        caption.Add(BadgePill(hop.policy, ToneRole::Info));
    }

    Views header;
    header.Add(Row {
                   Text(std::format("{}", number), TextRole::Label)
                       .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::SemiBold),
                                        .foreground = theme.colors.on_primary_container}),
               }
                   .With(Frame{.width = 22.0F, .height = 22.0F},
                         MainAlign(MainAxisAlignment::Center),
                         CrossAlign(CrossAxisAlignment::Center),
                         Background(theme.colors.primary_container),
                         CornerRadius(theme.shapes.full)));
    header.Add(glyph(group ? Ico::Providers : forward ? Ico::Routes : Ico::Activity, 13.0F,
                     theme.colors.on_surface_variant));
    header.Add(Mono(name.empty() ? std::string{tr({"(empty)", "（空）"})} : name, 13.0F,
                    problem.empty() ? theme.colors.on_surface : toneOf(theme, ToneRole::Warn).fg)
                   .With(Grow()));

    View body = Column {
        Row { std::move(header) }.With(Spacing(7.0F), CrossAlign(CrossAxisAlignment::Center)),
        caption.Size() == 0
            ? View{}
            : View{Row { std::move(caption) }.With(Spacing(8.0F),
                                                   CrossAlign(CrossAxisAlignment::Center))},
        problem.empty()
            ? View{}
            : View{Row {
                  glyph(Ico::Alert, 12.0F, toneOf(theme, ToneRole::Warn).fg),
                  Caption(problem),
              }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center))},
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));

    // Stacked, not side by side: the chain is read top to bottom, and a hop
    // that carries a problem needs the width to say what it is.
    return TonalCard(std::move(body), !problem.empty());
}
} // namespace

export [[huxerui::composable]]
View RouteCard(const Route &route, std::size_t index, PageData data, State<std::string> key,
               State<RouteEditor> editor, State<RouteRemoval> removal,
               std::function<void()> on_changed, std::function<void()> on_conflict = {}) {
    const ThemeSpec &theme = UseTheme();
    auto http = UseService<HttpClient>();
    auto busy = UseState(false);
    auto report = UseState(std::string{});
    auto tasks = UseTaskScope();
    const std::string credential = key;
    const std::string model = route.model;

    const bool wildcard = model.contains('*');
    auto preview_input = UseState(TextEditingValue::FromText(""));
    auto preview_open = UseState(false);
    auto preview_busy = UseState(false);
    auto preview_error = UseState(std::string{});
    auto preview_rows = UseState(std::optional<std::vector<RoutePreviewCandidate>>{});
    auto preview_model = UseState(std::string{});
    const auto preview = [=] {
        const std::string requested = wildcard ? gale::trim(preview_input->text) : model;
        if (preview_busy || requested.empty() || requested.contains('*')) return;
        preview_busy = true;
        preview_rows = std::nullopt;
        preview_error = std::string{};
        preview_model = requested;
        tasks.Launch([=]() -> Task<void> {
            const auto reply = co_await send(*http, credential, HttpMethod::Get, routePreviewPath(requested));
            preview_busy = false;
            if (!reply.ok()) {
                preview_error = reply.reachable() ? formatSaveReply(reply.status, reply.body)
                                                  : reply.transport_error;
                co_return;
            }
            const auto parsed = parseRoutePreview(reply.body);
            if (parsed) preview_rows = parsed;
            else preview_error = std::string{tr({"Invalid route preview response", "路由预览响应无效"})};
        });
    };

    // One writer for the switch and for nothing else: the card's other actions
    // open dialogs, and a failure there belongs to the dialog, not here.
    const auto toggle = [=](bool wanted) {
        if (busy) {
            return;
        }
        busy = true;
        report = std::string{};
        std::string problem;
        const std::string document = setRouteEnabled(data.config_json, model, wanted, problem);
        if (!problem.empty()) {
            busy = false;
            report = problem;
            return;
        }
        tasks.Launch([=]() -> Task<void> {
            Reply reply = co_await saveConfig(*http, credential, document);
            busy = false;
            if (!reply.ok()) {
                report = reply.reachable() ? formatSaveReply(reply.status, reply.body)
                                           : reply.transport_error;
                if (reply.status == 409 && on_conflict) {
                    on_conflict();
                }
                co_return;
            }
            on_changed();
        });
    };

    // The connector between hops is what makes the list read as one path
    // rather than as N unrelated cards: `1 Primary` then an arrow then
    // `2 Fallback`. Stacked vertically (a hop needs the width to name itself),
    // so the arrow points down the page, not across it.
    Views hops;
    for (std::size_t i = 0; i < route.targets.size(); ++i) {
        if (i > 0) {
            hops.Add(Row {
                glyph(Ico::ArrowDown, 13.0F, theme.colors.on_surface_variant),
                Caption(tr({"then", "然后"})),
            }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center),
                   Padding(EdgeInsets{.left = 14.0F})));
        }
        hops.Add(HopStep(route.targets[i], i + 1, data));
    }

    Views head;
    head.Add(Row { glyph(Ico::Routes, 15.0F, theme.colors.on_primary_container) }
                 .With(Frame{.width = 30.0F, .height = 30.0F},
                       MainAlign(MainAxisAlignment::Center),
                       CrossAlign(CrossAxisAlignment::Center),
                       Background(theme.colors.primary_container),
                       CornerRadius(theme.shapes.small)));
    head.Add(Mono(model, 13.5F).With(Grow()));
    head.Add(Switch(route.enabled)
                 .With(Semantics{.label = tr({"Enabled", "启用"})})
                 .OnChanged(toggle));

    Views preview_candidates;
    const auto rows = preview_rows.Get();
    if (rows) {
        std::size_t rank = 0;
        for (const auto &candidate : *rows) {
            preview_candidates.Add(Column {
                Text(std::format("{}. {} · {}", ++rank, candidate.provider, candidate.model), TextRole::Label),
                Caption(std::format("{} · {}",
                    candidate.skipped ? tr({"Skipped", "已跳过"})
                        : candidate.selected ? tr({"First choice", "首选"}) : tr({"Fallback", "候补"}),
                    tr(routePreviewReason(candidate.reason)))),
            }.With(Spacing(3.0F)));
        }
    }
    return Card(Column {
        Row { std::move(head) }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        Row {
            route.policy.empty()
                ? BadgePill(std::format("{} · {}", tr({"policy", "策略"}),
                                        routingPolicyOf(data.config_json)),
                            ToneRole::Neutral)
                : BadgePill(route.policy, ToneRole::Info),
            model.find('*') != std::string::npos
                ? BadgePill(tr({"wildcard", "通配"}), ToneRole::Warn)
                : View{},
            Caption(std::format("{} {}", route.targets.size(),
                                tr({"targets", "个目标"}))),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
        route.targets.empty()
            ? View{Row {
                  glyph(Ico::Alert, 13.0F, toneOf(theme, ToneRole::Error).fg),
                  Caption(tr({"This route has no targets and will not be saved.",
                              "该路由没有目标，保存会被拒绝。"})),
              }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center))}
            : View{Column { std::move(hops) }.With(Spacing(6.0F),
                                                  CrossAlign(CrossAxisAlignment::Stretch))},
        Divider(),
        Row {
            TonalBtn(
                Button(tr({"Edit", "编辑"})).OnClick([=] {
                    editor = RouteEditor{.open = true, .creating = false, .index = index, .model = model};
                }),
                true),
            OutlinedBtn(
                Button(tr({"Duplicate", "复制"})).With(Enabled(!busy)).OnClick([=] {
                    if (busy) {
                        return;
                    }
                    busy = true;
                    report = std::string{};
                    RouteDraft draft = draftOf(route);
                    std::vector<std::string> taken;
                    for (const auto &item : data.routes) {
                        taken.push_back(item.model);
                    }
                    std::string candidate = std::format("{}-copy", model);
                    for (int suffix = 2; std::ranges::find(taken, candidate) != taken.end(); ++suffix) {
                        candidate = std::format("{}-copy-{}", model, suffix);
                    }
                    draft.model = candidate;
                    std::string problem;
                    const std::string document = addRoute(data.config_json, draft, problem);
                    if (!problem.empty()) {
                        busy = false;
                        report = problem;
                        return;
                    }
                    tasks.Launch([=]() -> Task<void> {
                        Reply reply = co_await saveConfig(*http, credential, document);
                        busy = false;
                        if (!reply.ok()) {
                            report = reply.reachable() ? formatSaveReply(reply.status, reply.body)
                                                       : reply.transport_error;
                            if (reply.status == 409 && on_conflict) {
                                on_conflict();
                            }
                            co_return;
                        }
                        on_changed();
                    });
                }),
                true),
            OutlinedBtn(Button(tr({"Preview", "预览"})).OnClick([=] {
                const bool opening = !preview_open.Get();
                preview_open = opening;
                if (opening && !wildcard) preview();
            })),
            Spacer().With(Grow()),
            DangerBtn(
                Button(tr({"Remove", "删除"})).With(Enabled(!busy)).OnClick([=] {
                    removal = RouteRemoval{.open = true, .model = model};
                }),
                false),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
        preview_open.Get() ? View{Column {
            Caption(tr({"Preview excludes session affinity and plugin ordering.",
                        "预览不考虑会话亲和或插件排序。"})),
            wildcard ? View{TextField(preview_input).Label(tr({"Concrete model ID", "具体模型 ID"}))
                .OnChanged([=](const TextEditingValue &value) { preview_input = value; })} : View{},
            OutlinedBtn(Button(preview_busy ? tr({"Loading…", "加载中…"}) : tr({"Refresh preview", "刷新预览"}))
                .With(Enabled(!preview_busy.Get() && (!wildcard ||
                    (!gale::trim(preview_input->text).empty() && !preview_input->text.contains('*')))))
                .OnClick(preview)),
            preview_model->empty() ? View{} : Caption(preview_model.Get()),
            preview_error->empty() ? View{} : ErrorText(preview_error.Get()),
            rows && rows->empty()
                ? Caption(tr({"No candidates for this model.", "该模型没有候选目标。"})) : View{},
            Column { std::move(preview_candidates) }.With(Spacing(6.0F)),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch))} : View{},
        report->empty() ? View{} : Caption(report.Get()),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

export [[huxerui::composable]]
View RemoveRouteCard(RouteRemoval target, PageData data, State<std::string> key,
                     State<RouteRemoval> removal, std::function<void()> on_removed,
                     std::function<void()> on_conflict = {}) {
    auto http = UseService<HttpClient>();
    auto busy = UseState(false);
    auto error = UseState(std::string{});
    auto tasks = UseTaskScope();
    const std::string credential = key;

    std::vector<std::string> dependents;
    for (const auto &route : data.routes) {
        for (const auto &hop : route.targets) {
            if (hop.route == target.model) {
                dependents.push_back(route.model);
                break;
            }
        }
    }

    return DialogCard(Column {
        SectionTitle(std::format("{} {}", tr({"Remove route", "删除路由"}), target.model)),
        dependents.empty()
            ? View{Caption(tr({"No other route forwards to this one.",
                               "没有其他路由转发到它。"}))}
            : Column {
                  Caption(tr({"These routes forward to it and will stop resolving:",
                              "这些路由转发到它，删除后将无法解析："})),
                  Flow {
                      ForEach(dependents, [](const std::string &name) {
                          return BadgePill(name, ToneRole::Warn);
                      }),
                  }.With(Spacing(6.0F)),
              }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        error->empty() ? View{} : ErrorText(error.Get()),
        Row {
            OutlinedBtn(Button(tr({"Cancel", "取消"})).OnClick([=] { removal = RouteRemoval{}; })),
            DangerBtn(
                Button(busy ? tr({"Removing...", "删除中…"}) : tr({"Remove", "删除"}))
                    .With(Enabled(!busy))
                    .OnClick([=] {
                        if (busy) {
                            return;
                        }
                        busy = true;
                        error = std::string{};
                        tasks.Launch([=]() -> Task<void> {
                            std::string problem;
                            const std::string document =
                                removeRoute(data.config_json, target.model, problem);
                            if (!problem.empty()) {
                                busy = false;
                                error = problem;
                                co_return;
                            }
                            Reply reply = co_await saveConfig(*http, credential, document);
                            busy = false;
                            if (!reply.ok()) {
                                error = reply.reachable() ? formatSaveReply(reply.status, reply.body)
                                                          : reply.transport_error;
                                if (reply.status == 409 && on_conflict) {
                                    on_conflict();
                                }
                                co_return;
                            }
                            removal = RouteRemoval{};
                            on_removed();
                        });
                    }),
                true),
        }.With(Spacing(8.0F), MainAlign(MainAxisAlignment::End)),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}
