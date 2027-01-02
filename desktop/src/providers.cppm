export module gale.desktop.providers;
import std;
import huxerui;
import gale.core;
import gale.desktop.logic_providers;
import gale.desktop.kit;
import gale.desktop.runtime;

using namespace huxerui;
using namespace lrdesktop;

// ── providers: full field editing, add, remove, probe ──────────────────────

// The relay being edited is identified by `id`, not by its position in
// `providers[]`: a malformed entry in that array must never make an edit land
// on a different relay. `index` is only a paint-time hint for the card.
export struct ProviderEditor {
    bool open = false;
    bool creating = false;
    std::size_t index = 0;
    std::string id;
    // Set when the dialog was opened from a plugin preset rather than from an
    // empty form. The preset is already a complete relay minus credentials, so
    // seeding it here is what makes "add from plugin" one click instead of
    // retyping a base URL.
    Provider seed;
};

// ── providers: the card wall ────────────────────────────────────────────────
//
// A relay is something an operator recognises by name and base URL, and the
// question about it is always one of "keep it, fix it, or drop it". So each one
// is a card carrying exactly the facts that answer that, with the actions that
// follow from the answer next to them.

// Which relay the confirmation dialog is about. The dialog is owned by the page
// rather than the card so it survives the card's own re-render.
export struct ProviderRemoval {
    bool open = false;
    std::string id;
    std::string name;
};

namespace {
std::string summaryLine(const Provider &provider) {
    std::string out = std::format("{}  P{}  W{}", provider.protocol, provider.priority,
                                  provider.weight);
    for (const auto &group : provider.groups) {
        out += "  @" + group;
    }
    return out;
}

std::string modelSummary(const std::vector<std::string> &models) {
    if (models.empty()) {
        return std::string{tr({"No models listed", "未配置模型列表"})};
    }
    constexpr std::size_t kShown = 4;
    std::string out;
    const std::size_t limit = std::min(models.size(), kShown);
    for (std::size_t i = 0; i < limit; ++i) {
        if (i > 0) {
            out += ", ";
        }
        out += models[i];
    }
    if (models.size() > limit) {
        out += std::format(" (+{})", models.size() - limit);
    }
    return out;
}
} // namespace

export [[huxerui::composable]]
View ProviderCard(const Provider &provider, std::size_t index, PageData data,
                  State<std::string> key, State<ProviderEditor> editor,
                  State<ProviderRemoval> removal, std::function<void()> on_changed,
                  std::function<void(std::string, std::string)> on_login = {},
                  std::function<void()> on_conflict = {}) {
    const ThemeSpec &theme = UseTheme();
    auto http = UseService<HttpClient>();
    const auto clipboard = UseApplication().Clipboard();
    auto toast = UseToast();
    auto busy = UseState(false);
    auto probe = UseState(std::string{});
    auto tasks = UseTaskScope();
    const std::string credential = key;
    const std::string id = provider.id;

    const bool managed = provider.protocol == "plugin:js-workbuddy-provider";
    const bool has_login_status = !provider.relay_login_status.empty();
    const bool signed_in = provider.relay_login_status == "connected";
    const bool credential_warning = has_login_status ? !signed_in : provider.api_key_source.empty();
    const std::string secret =
        has_login_status ? std::string{tr(relayLoginLabel(provider.relay_login_status))} :
        provider.api_key_source == "env"
            ? std::string{tr({"Key from environment", "密钥来自环境变量"})}
            : provider.api_key_source == "literal"
                  ? std::string{tr({"Key stored", "已保存密钥"})}
                  : std::string{tr({"No key", "无密钥"})};

    // One writer for the whole card: the switch and the duplicate button both
    // send a document, and both need the same failure text.
    const auto write = [=](std::string document, std::string problem) {
        if (!problem.empty()) {
            probe = problem;
            return;
        }
        busy = true;
        probe = std::string{};
        tasks.Launch([=]() -> Task<void> {
            Reply reply = co_await saveConfig(*http, credential, document);
            busy = false;
            if (!reply.ok()) {
                probe = reply.reachable() ? formatSaveReply(reply.status, reply.body)
                                          : reply.transport_error;
                if (reply.status == 409 && on_conflict) {
                    on_conflict();
                }
                co_return;
            }
            on_changed();
        });
    };

    const auto toggle = [=](bool wanted) {
        if (busy) {
            return;
        }
        std::string problem;
        const std::string document = setProviderEnabled(data.config_json, id, wanted, problem);
        write(document, problem);
    };

    const auto duplicate = [=] {
        if (busy) {
            return;
        }
        ProviderDraft draft = draftOf(provider);
        draft.id = uniqueProviderId(data.providers, provider.id);
        draft.name = std::format("{} copy", provider.name);
        std::string problem;
        const std::string document = addProvider(data.config_json, draft, problem);
        write(document, problem);
    };

    const auto open_edit = [=] {
        if (!managed) {
            editor = ProviderEditor{.open = true, .creating = false, .index = index, .id = id};
        }
    };

    View header_left = Column {
        BodyStrongLine(provider.name),
        CaptionLine(std::format("{}  {}", provider.id, summaryLine(provider))),
    }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch));

    return Card(Column {
        Row {
            (managed ? std::move(header_left)
                     : InteractiveRow(std::move(header_left)
                                          .With(Padding(EdgeInsets::Symmetric(6.0F, 4.0F))),
                                      open_edit))
                .With(Grow()),
            managed ? View{Caption(tr({"Managed", "托管中"}))}
                    : View{Switch(provider.enabled)
                               .With(Semantics{.label = tr({"Enabled", "启用"})})
                               .OnChanged(toggle)},
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        InsetSurface(Row {
            Mono(provider.base_url, kFontSmall, theme.colors.on_surface).With(Grow()),
            CompactIconBtn(
                IconButton(ImageVariant{icon(Ico::Copy)}, tr({"Copy base URL", "复制基础地址"}))
                    .With(Tooltip(tr({"Copy base URL", "复制基础地址"})))
                    .OnClick([clipboard, toast, url = provider.base_url] {
                        clipboard->WriteText(url);
                        toast.Show(tr({"Base URL copied", "已复制中转站地址"}));
                    })),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center))),
        Row {
            credential_warning
                ? View{StatusTag(secret, ToneRole::Warn)}
                : Row {
                      glyph(Ico::Key, 13.0F, theme.colors.on_surface_variant),
                      Caption(secret),
                  }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center)),
            provider.note.empty()
                ? View{}
                : CaptionLine(provider.note).With(Grow()),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        MonoLine(modelSummary(provider.models), kFontSmall, theme.colors.on_surface_variant),
        Hairline(),
        Row {
            !managed && !provider.managed_login && provider.protocol.starts_with("plugin:js-") && on_login
                ? TonalBtn(Button(signed_in ? tr({"Reconnect relay", "重新登录"})
                                            : tr({"Sign in relay", "登录站点"}))
                               .OnClick([=] { on_login(provider.protocol.substr(10), id); }),
                           true)
                : View{},
            TonalBtn(
                Button(busy ? tr({"Probing...", "探测中…"}) : tr({"Probe relay", "探测"}))
                    .With(Enabled(!busy))
                    .OnClick([=] {
                        if (busy) {
                            return;
                        }
                        busy = true;
                        probe = std::string{};
                        tasks.Launch([=]() -> Task<void> {
                            Reply reply = co_await probeProvider(*http, credential, id);
                            busy = false;
                            probe = reply.reachable() ? formatProbe(reply.status, reply.body)
                                                      : reply.transport_error;
                        });
                    }),
                true),
            managed ? View{}
                    : TextBtn(Button(tr({"Duplicate relay", "复制"}))
                                  .With(Enabled(!busy))
                                  .OnClick(duplicate),
                              true),
            managed ? View{}
                    : OutlinedBtn(
                          Button(tr({"Edit relay", "编辑"})).OnClick(open_edit), true),
            Spacer().With(Grow()),
            managed ? View{}
                    : DangerBtn(
                          Button(tr({"Remove", "删除"}))
                              .With(Enabled(!busy))
                              .OnClick([=] {
                                  removal = ProviderRemoval{.open = true,
                                                            .id = id,
                                                            .name = provider.name};
                              }),
                          false),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
        probe->empty() ? View{} : Caption(probe.Get()),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

export [[huxerui::composable]]
View RemoveProviderCard(ProviderRemoval target, PageData data, State<std::string> key,
                        State<ProviderRemoval> removal, std::function<void()> on_removed,
                        std::function<void()> on_conflict = {}) {
    auto http = UseService<HttpClient>();
    auto busy = UseState(false);
    auto error = UseState(std::string{});
    auto tasks = UseTaskScope();
    const std::string credential = key;
    const ProviderImpact impact = providerRemovalImpact(data.config_json, target.id);

    return DialogCard(Column {
        SectionTitle(std::format("{} {}", tr({"Remove relay", "删除中转站"}), target.name), target.id),
        impact.targets == 0
            ? View{Caption(tr({"No route references this relay.", "没有路由引用这个中转站。"}))}
            : Column {
                  Caption(tr({"Affected routes losing a target:", "将失去目标的路由："})),
                  Flow {
                      ForEach(impact.routes, [](const std::string &route) {
                          return StatusTag(route, ToneRole::Warn);
                      }),
                  }.With(Spacing(6.0F)),
              }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        error->empty() ? View{} : ErrorText(error.Get()),
        Row {
            OutlinedBtn(Button(tr({"Cancel", "取消"})).OnClick([=] {
                removal = ProviderRemoval{};
            })),
            DangerBtn(
                Button(busy ? tr({"Removing...", "删除中…"}) : tr({"Remove relay", "删除中转站"}))
                    .With(Enabled(!busy))
                    .OnClick([=] {
                        if (busy) {
                            return;
                        }
                        busy = true;
                        error = std::string{};
                        tasks.Launch([=]() -> Task<void> {
                            std::string problem;
                            const std::string document = removeProvider(data.config_json, target.id, problem);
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
                            removal = ProviderRemoval{};
                            on_removed();
                        });
                    }),
                true),
        }.With(Spacing(8.0F), MainAlign(MainAxisAlignment::End)),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

namespace {
// ── providers: the four-tab editor ──────────────────────────────────────────
//
// Twenty-two fields in one column is a form nobody finishes. They are split by
// the question they answer — who is this, what can it serve, how fast may it
// be, and the rest — so each tab is short enough to read at once.

using ModelPriceRows = std::vector<detail::ModelPriceRow>;

// One per-model price. Three fields and a delete, so a wrong price is fixed
// where it is shown instead of in a `model, in, out` line the operator has to
// re-read to find the field they mistyped.
[[huxerui::composable]]
View ModelPriceRowWidget(std::size_t index, State<ModelPriceRows> rows, std::function<void()> on_change) {
    auto model = UseState(TextEditingValue::FromText(
        index < rows->size() ? rows->at(index).fields[0] : std::string{}));
    auto price_in = UseState(TextEditingValue::FromText(
        index < rows->size() ? rows->at(index).fields[1] : std::string{}));
    auto price_out = UseState(TextEditingValue::FromText(
        index < rows->size() ? rows->at(index).fields[2] : std::string{}));
    const auto commit = [=] {
        rows.Update([=](ModelPriceRows &state) {
            if (index < state.size()) {
                state[index].fields = {model->text, price_in->text, price_out->text};
            }
        });
        on_change();
    };
    return Row {
        TextField(model)
            .Label(tr({"Model", "模型"}))
            .With(Grow())
            .OnChanged([=](const TextEditingValue &next) {
                model = next;
                commit();
            }),
        TextField(price_in)
            .Label(tr({"Price in $/1M", "输入价 $/百万"}))
            .With(Frame{.width = 132.0F})
            .OnChanged([=](const TextEditingValue &next) {
                price_in = next;
                commit();
            }),
        TextField(price_out)
            .Label(tr({"Price out $/1M", "输出价 $/百万"}))
            .With(Frame{.width = 132.0F})
            .OnChanged([=](const TextEditingValue &next) {
                price_out = next;
                commit();
            }),
        IconButton(ImageVariant{icon(Ico::Trash)}, tr({"Delete row", "删除这一行"}))
            .OnClick([=] {
                rows.Update([=](ModelPriceRows &state) {
                    if (index < state.size()) {
                        state.erase(state.begin() + static_cast<std::ptrdiff_t>(index));
                    }
                });
                on_change();
            }),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::End));
}

struct ProviderDiscovery {
    bool busy = false;
    std::string error;
    std::string summary;
    std::vector<std::string> models;
};

struct PriceLookup {
    bool busy = false;
    std::string summary;
    std::string error;
};

std::string priceSummary(std::size_t added, std::size_t existing, std::size_t unavailable) {
    return std::format("{} {}  ·  {} {}  ·  {} {}",
                       tr({"Added to draft:", "草稿新增："}), added,
                       tr({"Existing rows kept:", "保留已有行："}), existing,
                       tr({"No complete price:", "未找到完整价格："}), unavailable);
}
} // namespace

export [[huxerui::composable]]
View EditProviderCard(bool creating, PageData data, State<std::string> key,
                      State<ProviderEditor> editor, std::function<void()> on_saved,
                      std::function<void()> on_conflict = {}) {
    auto http = UseService<HttpClient>();
    auto picker = UseService<FilePicker>();
    auto busy = UseState(false);
    auto error = UseState(std::string{});
    auto tab = UseState<std::size_t>(0);
    auto discovery = UseState(ProviderDiscovery{});
    auto price_lookup = UseState(PriceLookup{});
    const auto locked = [=] { return busy.Get() || discovery->busy || price_lookup->busy; };
    auto picked = UseState(std::vector<std::string>{});
    auto create_routes = UseState(true);
    auto reveal_key = UseState(false);
    auto tasks = UseTaskScope();
    const std::string credential = key;
    auto base_revision = UseState(configRevisionOf(data.config_json));
    const std::optional<std::uint64_t> server_revision = configRevisionOf(data.config_json);
    const bool stale_revision =
        server_revision.has_value() && base_revision.Get().has_value() &&
        *server_revision != *base_revision.Get();

    // The draft is seeded once from the row being edited. A new relay starts
    // from the values the server would default to, so an untouched save still
    // produces a valid document — except for `enabled`: the parsed default is
    // false because a row the server never sent cannot be serving, but a relay
    // somebody is adding right now is meant to start serving. Seeding it off
    // would let the operator add a relay, save, and watch it never be tried.
    const std::size_t seed_index =
        creating ? data.providers.size() : providerIndexById(data.config_json, editor->id);
    const bool target_missing = !creating && seed_index >= data.providers.size();
    Provider seed = creating || target_missing ? Provider{} : data.providers[seed_index];
    if (creating || seed_index >= data.providers.size()) {
        seed.enabled = true;
        // A preset carries an id the gateway already knows how to route; a
        // duplicate is renamed on the way in, so the dialog opens on a usable
        // value rather than one a save would refuse.
        if (!editor->seed.id.empty()) {
            seed = editor->seed;
            seed.enabled = true;
        }
    }
    const ProviderDraft initial = draftOf(seed);
    const std::string editing_id = creating ? std::string{} : editor->id;
    const Json existing =
        creating ? Json::object()
                 : providerEntryAt(data.config_json, providerIndexById(data.config_json, editing_id));

    auto id = UseState(TextEditingValue::FromText(initial.id));
    auto name = UseState(TextEditingValue::FromText(initial.name));
    auto base_url = UseState(TextEditingValue::FromText(initial.base_url));
    auto api_key = UseState(TextEditingValue::FromText(""));
    auto clear_key = UseState(false);
    auto enabled = UseState(initial.enabled);
    auto stream = UseState(initial.supports_stream);
    auto strip_state = UseState(initial.strip_responses_state);
    auto clear_aws = UseState(false);
    auto aws_key = UseState(TextEditingValue::FromText(""));
    auto aws_secret = UseState(TextEditingValue::FromText(""));
    auto aws_token = UseState(TextEditingValue::FromText(""));
    auto priority = UseState(TextEditingValue::FromText(initial.priority));
    auto weight = UseState(TextEditingValue::FromText(initial.weight));
    auto protocol = UseState(TextEditingValue::FromText(initial.protocol));
    auto chat_path = UseState(TextEditingValue::FromText(initial.chat_path));
    auto embeddings_path = UseState(TextEditingValue::FromText(initial.embeddings_path));
    auto api_version = UseState(TextEditingValue::FromText(initial.api_version));
    auto region = UseState(TextEditingValue::FromText(initial.region));
    auto project = UseState(TextEditingValue::FromText(initial.project));
    auto credentials_file = UseState(TextEditingValue::FromText(initial.credentials_file));
    auto note = UseState(TextEditingValue::FromText(initial.note));
    auto models = UseState(TextEditingValue::FromText(initial.models));
    auto groups = UseState(TextEditingValue::FromText(initial.groups));
    auto headers = UseState(TextEditingValue::FromText(initial.headers));
    auto price_rows = UseState(detail::modelPriceRows(initial.model_prices));
    auto timeout = UseState(TextEditingValue::FromText(initial.timeout_sec));
    auto connect_timeout = UseState(TextEditingValue::FromText(initial.connect_timeout_sec));
    auto concurrent = UseState(TextEditingValue::FromText(initial.max_concurrent));
    auto rpm = UseState(TextEditingValue::FromText(initial.requests_per_minute));
    auto price_in = UseState(TextEditingValue::FromText(initial.price_in));
    auto price_out = UseState(TextEditingValue::FromText(initial.price_out));

    // Read once per composition. The Select is controlled by an index, so a
    // protocol the list does not know (a plugin's, or a value typed by hand) is
    // prepended rather than silently shown as the first built-in one.
    std::vector<std::string> choices = providerProtocolChoices(data.config_json);
    const bool fresh = creating && seed.id.empty();
    auto show_advanced = UseState(false);
    const bool compact = creating && !show_advanced.Get();
    auto manual_protocol = UseState(false);
    const auto normalized_url = creating ? normalizeRelayUrl(base_url->text) : base_url->text;
    const auto suggestion = fresh ? suggestRelay(normalized_url, data.providers) : RelaySuggestion{};
    const std::string current_protocol =
        creating && !manual_protocol.Get()
            ? (fresh ? suggestion.protocol : initial.protocol)
            : protocol->text;
    if (std::ranges::find(choices, current_protocol) == choices.end() && !current_protocol.empty()) {
        choices.insert(choices.begin(), current_protocol);
    }
    const auto selected_protocol = static_cast<std::size_t>(
        std::ranges::find(choices, current_protocol) - choices.begin());
    const std::string active_protocol = choices.empty() ? std::string{} : choices[selected_protocol];

    const auto clear_lookup = [price_lookup] {
        if (!price_lookup->summary.empty() || !price_lookup->error.empty()) {
            price_lookup = PriceLookup{};
        }
    };
    const auto set_models = [=](const TextEditingValue &value) {
        models = value;
        clear_lookup();
    };
    const auto close = [=] {
        if (!locked()) {
            editor.Update([](ProviderEditor &state) { state.open = false; });
        }
    };

    // The draft as the form currently stands. Built synchronously — a Task has
    // no composition context, so every State is read here and captured by value.
    const auto draft = [=] {
        ProviderDraft out;
        out.id = fresh && id->text.empty() ? suggestion.id : id->text;
        out.name = fresh && name->text.empty() ? out.id : name->text;
        out.base_url = normalized_url;
        out.api_key = api_key->text;
        out.clear_key = clear_key.Get();
        out.clear_aws = clear_aws.Get();
        out.aws_access_key = aws_key->text;
        out.aws_secret_key = aws_secret->text;
        out.aws_session_token = aws_token->text;
        out.enabled = enabled.Get();
        out.supports_stream = stream.Get();
        out.strip_responses_state = strip_state.Get();
        out.priority = priority->text;
        out.weight = weight->text;
        out.protocol = active_protocol;
        out.chat_path = chat_path->text;
        out.embeddings_path = embeddings_path->text;
        out.api_version = api_version->text;
        out.region = region->text;
        out.project = project->text;
        out.credentials_file = credentials_file->text;
        out.note = note->text;
        out.models = models->text;
        out.groups = groups->text;
        out.headers = headers->text;
        out.model_prices = detail::joinModelPriceRows(price_rows.Get());
        out.timeout_sec = timeout->text;
        out.connect_timeout_sec = connect_timeout->text;
        out.max_concurrent = concurrent->text;
        out.requests_per_minute = rpm->text;
        out.price_in = price_in->text;
        out.price_out = price_out->text;
        return out;
    };

    const auto toggle_group = [=](const std::string &group) {
        std::vector<std::string> current = parseStringList(groups->text);
        const auto found = std::ranges::find(current, group);
        if (found == current.end()) {
            current.push_back(group);
        } else {
            current.erase(found);
        }
        groups = TextEditingValue::FromText(joinStringList(current));
    };

    // ── tab 1: connection ──────────────────────────────────────────────────
    Views connection;
    Views advanced;
    if (creating) {
        if (fresh) {
            Views preset_buttons;
            for (const auto &preset : builtinProviderPresets()) {
                const ProviderPreset choice = preset;
                preset_buttons.Add(OutlinedBtn(
                    Button(choice.name).OnClick([=] {
                        name = TextEditingValue::FromText(choice.name);
                        id = TextEditingValue::FromText(
                            presetProvider(choice, data.providers).id);
                        base_url = TextEditingValue::FromText(choice.base_url);
                        protocol = TextEditingValue::FromText(choice.protocol);
                        manual_protocol = true;
                        stream = choice.supports_stream;
                        if (!choice.models.empty()) {
                            set_models(TextEditingValue::FromText(joinStringList(choice.models)));
                        }
                        discovery = ProviderDiscovery{};
                        picked = std::vector<std::string>{};
                    }),
                    true));
            }
            connection.Add(InsetSurface(Column {
                Caption(tr({"Preset (optional)", "快速模板（可选）"})),
                Flow { std::move(preset_buttons) }.With(Spacing(6.0F)),
            }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch))));
        }
        connection.Add(Row {
            TextField(name)
                .Label(tr({"Name", "名称"}))
                .Placeholder(tr({"My relay", "我的中转站"}))
                .OnChanged([name](const TextEditingValue &value) { name = value; })
                .With(Grow()),
            TextField(id)
                .Label(tr({"ID (blank = automatic)", "ID（留空自动生成）"}))
                .Placeholder(suggestion.id)
                .OnChanged([id](const TextEditingValue &value) { id = value; })
                .With(Grow()),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)));
    } else {
        connection.Add(Column {
            Caption(tr({"id (fixed once saved)", "id（保存后不可改）"})),
            Mono(seed.id, 13.0F),
        }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)));
        connection.Add(TextField(name).Label(tr({"Name", "名称"})).OnChanged(
            [name](const TextEditingValue &value) { name = value; }));
    }
    connection.Add(TextField(base_url)
                       .Label(tr({"Relay URL", "中转站地址"}))
                       .Placeholder(tr({"https://relay.example.com/v1", "https://relay.example.com/v1"}))
                       .OnChanged([=](const TextEditingValue &value) {
                           base_url = value;
                           if (!discovery->models.empty()) set_models(TextEditingValue::FromText(initial.models));
                           discovery = ProviderDiscovery{};
                           picked = std::vector<std::string>{};
                       }));
    connection.Add(TextField(api_key)
                       .Label(creating ? tr({"API key", "API 密钥"})
                                       : tr({"API key (blank keeps current)", "API 密钥（留空保留原值）"}))
                       .Secure(!reveal_key.Get())
                       .TrailingIcon(ImageVariant{icon(reveal_key.Get() ? Ico::EyeOff : Ico::Eye)},
                                     reveal_key.Get() ? tr({"Hide key", "隐藏密钥"})
                                                      : tr({"Show key", "显示密钥"}))
                       .OnTrailingIconClick([reveal_key] { reveal_key = !reveal_key.Get(); })
                       .Placeholder(creating ? tr({"sk-... or ${ENV_VAR}", "sk-... 或 ${ENV_VAR}"})
                                             : tr({"unchanged", "保持不变"}))
                       .OnChanged([=](const TextEditingValue &value) {
                           api_key = value;
                           if (!discovery->models.empty()) set_models(TextEditingValue::FromText(initial.models));
                           discovery = ProviderDiscovery{};
                           picked = std::vector<std::string>{};
                       }));
    connection.Add(creating ? View{}
                            : View{Row {
                                  Switch(tr({"Clear the stored key", "清除已保存的密钥"}), clear_key)
                                      .OnChanged([clear_key](bool value) { clear_key = value; }),
                              }});
    auto display_choices = choices;
    if (creating) {
        display_choices.insert(display_choices.begin(),
                               std::format("{} · {}", tr({"Automatic", "自动识别"}), active_protocol));
    }
    const auto display_protocol = creating ? (manual_protocol.Get() ? selected_protocol + 1 : 0)
                                          : selected_protocol;
    connection.Add(LabeledSelect(
        tr({"Protocol", "协议"}),
        Select(display_choices, display_protocol, [](const std::string &item) {
            return Text(item);
        }).OnChanged([=](std::size_t position) {
            if (creating && position == 0) {
                manual_protocol = false;
            } else if ((creating ? position - 1 : position) < choices.size()) {
                manual_protocol = true;
                protocol = TextEditingValue::FromText(choices[creating ? position - 1 : position]);
            }
            if (!discovery->models.empty()) set_models(TextEditingValue::FromText(initial.models));
            discovery = ProviderDiscovery{};
            picked = std::vector<std::string>{};
        })));
    advanced.Add(Row {
        Switch(tr({"Enabled", "启用"}), enabled).OnChanged(
            [enabled](bool value) { enabled = value; }),
        Switch(tr({"Supports streaming", "支持流式"}), stream).OnChanged(
            [stream](bool value) { stream = value; }),
    }.With(Spacing(18.0F)));

    Views group_chips;
    const std::vector<std::string> known_groups = allGroupNames(data.providers);
    const std::vector<std::string> current_groups = parseStringList(groups->text);
    for (const auto &group : known_groups) {
        const bool on = std::ranges::find(current_groups, group) != current_groups.end();
        group_chips.Add(Chip("@" + group, on).OnChanged([=](bool) { toggle_group(group); }));
    }
    advanced.Add(Column {
        TextField(groups)
            .Label(tr({"Groups, one per line", "分组，每行一个"}))
            .LineLimits(TextFieldLineLimits::MultiLine(1, 3))
            .OnChanged([groups](const TextEditingValue &value) { groups = value; }),
        known_groups.empty() ? View{}
                             : Row {
                                   Caption(tr({"Existing:", "已有："})),
                                   Flow { std::move(group_chips) }.With(Spacing(6.0F)),
                               }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)));

    // Cloud fields follow the dropdown only, never the text: a dialog that
    // rebuilds itself on a keystroke loses the caret position.
    const bool azure = active_protocol == "azure";
    const bool vertex = active_protocol == "vertex";
    const bool bedrock = active_protocol == "bedrock";
    if (azure || vertex || bedrock) {
        Views cloud;
        if (azure || vertex) {
            cloud.Add(TextField(api_version)
                          .Label(tr({"API version", "API 版本"}))
                          .With(Grow())
                          .OnChanged([api_version](const TextEditingValue &value) {
                              api_version = value;
                          }));
        }
        if (vertex || bedrock) {
            cloud.Add(TextField(region)
                          .Label(tr({"Region", "区域"}))
                          .With(Grow())
                          .OnChanged([region](const TextEditingValue &value) { region = value; }));
        }
        connection.Add(Row { std::move(cloud) }.With(Spacing(10.0F)));
    }
    if (vertex) {
        connection.Add(TextField(project)
                           .Label(tr({"Project", "项目"}))
                           .OnChanged([project](const TextEditingValue &value) { project = value; }));
        connection.Add(Row {
            TextField(credentials_file)
                .Label(tr({"Credentials file", "凭据文件"}))
                .With(Grow())
                .OnChanged([credentials_file](const TextEditingValue &value) {
                    credentials_file = value;
                }),
            OutlinedBtn(
                Button(tr({"Choose...", "选择…"}))
                    .With(Enabled(picker->CanOpenFiles()))
                    .OnClick([=] {
                        busy = true;
                        tasks.Launch([=]() -> Task<void> {
                            auto chosen = co_await picker->OpenFileAsync(
                                FilePickerFilter{.name = "JSON", .extensions = {"json"},
                                                 .content_types = {"application/json"}});
                            if (chosen) {
                                credentials_file = TextEditingValue::FromText(chosen->Name());
                            }
                            busy = false;
                        });
                    }),
                true),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::End)));
    }
    if (bedrock) {
        connection.Add(TextField(aws_key)
                           .Label(tr({"AWS access key (empty keeps the stored one",
                                      "AWS access key（留空则保留已存的）"}))
                           .Secure(true)
                           .OnChanged([aws_key](const TextEditingValue &value) { aws_key = value; }));
        connection.Add(TextField(aws_secret)
                           .Label(tr({"AWS secret key (empty keeps the stored one",
                                      "AWS secret key（留空则保留已存的）"}))
                           .Secure(true)
                           .OnChanged([aws_secret](const TextEditingValue &value) {
                               aws_secret = value;
                           }));
        connection.Add(TextField(aws_token)
                           .Label(tr({"AWS session token (optional)", "AWS session token（可选）"}))
                           .Secure(true)
                           .OnChanged([aws_token](const TextEditingValue &value) {
                               aws_token = value;
                           }));
        connection.Add(Row {
            Switch(tr({"Clear the stored AWS credentials", "清除已保存的 AWS 凭据"}), clear_aws)
                .OnChanged([clear_aws](bool value) { clear_aws = value; }),
        });
    }
    if (active_protocol == "openai_responses") {
        connection.Add(Row {
            Switch(tr({"Strip encrypted reasoning state", "丢弃加密的推理状态"}), strip_state)
                .OnChanged([strip_state](bool value) { strip_state = value; }),
        });
    }

    // ── tab 2: models and pricing ──────────────────────────────────────────
    Views pricing;
    pricing.Add(TextField(models)
                    .Label(tr({"Models, one per line", "模型，每行一个"}))
                    .LineLimits(TextFieldLineLimits::MultiLine(3, 8))
                    .OnChanged(set_models));
    auto &discovery_section = compact ? connection : pricing;
    discovery_section.Add(Column {
        TonalBtn(
            Button(discovery->busy ? tr({"Discovering...", "发现中…"})
                                   : tr({"Detect connection & models", "检测连接与模型"}))
                .With(Enabled(!locked() && !normalized_url.empty()))
                .OnClick([=] {
                    if (locked()) {
                        return;
                    }
                    discovery = ProviderDiscovery{.busy = true};
                    picked = std::vector<std::string>{};
                    const ProviderDraft pending = draft();
                    const Json base = existing;
                    tasks.Launch([=]() -> Task<void> {
                        std::string problem;
                        const Json entry = providerEntryFromDraft(pending, creating, base, problem);
                        if (!problem.empty()) {
                            discovery = ProviderDiscovery{.error = problem};
                            co_return;
                        }
                        Reply reply = co_await probeDraft(*http, credential, inlineProbeRequest(entry));
                        if (!reply.reachable()) {
                            discovery = ProviderDiscovery{.error = reply.transport_error};
                            co_return;
                        }
                        if (!reply.ok()) {
                            discovery = ProviderDiscovery{.error = formatProbe(reply.status, reply.body)};
                            co_return;
                        }
                        ProviderDiscovery found;
                        found.models = probeModels(reply.body);
                        found.summary = formatProbe(reply.status, reply.body);
                        if (found.models.empty()) {
                            found.error = tr({"The relay listed no models", "该中转站没有返回模型"});
                        }
                        if (compact && !found.models.empty()) {
                            picked = found.models;
                            set_models(TextEditingValue::FromText(joinStringList(found.models)));
                        }
                        discovery = std::move(found);
                    });
                }),
            true),
        discovery->summary.empty() || compact ? View{} : Caption(discovery->summary),
        discovery->error.empty() ? View{} : ErrorText(discovery->error),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)));
    if (!discovery->models.empty()) {
        Views options;
        for (const auto &model : discovery->models) {
            const bool on = std::ranges::find(picked.Get(), model) != picked.Get().end();
            options.Add(Checkbox(model, on).OnChanged([=](bool checked) {
                std::vector<std::string> next = picked.Get();
                const auto found = std::ranges::find(next, model);
                if (checked && found == next.end()) {
                    next.push_back(model);
                } else if (!checked && found != next.end()) {
                    next.erase(found);
                }
                picked = std::move(next);
                if (compact) set_models(TextEditingValue::FromText(joinStringList(picked.Get())));
            }));
        }
        discovery_section.Add(InsetSurface(Column {
            Row {
                Caption(std::format("{} {}", discovery->models.size(),
                                    tr({"models found", "个模型"})))
                    .With(Grow()),
                TextBtn(Button(tr({"Select all", "全选"})).OnClick([=] {
                    picked = discovery->models;
                    if (compact) set_models(TextEditingValue::FromText(joinStringList(picked.Get())));
                })),
                TextBtn(Button(tr({"Clear selection", "清空选择"})).OnClick([=] {
                    picked = std::vector<std::string>{};
                    if (compact) set_models(TextEditingValue::FromText(""));
                }), true),
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
            StyledScroll(
                Column { std::move(options) }.With(Spacing(2.0F),
                                                   CrossAlign(CrossAxisAlignment::Stretch)))
                .With(Frame{.max_height = 160.0F}),
            compact ? View{} : View{TonalBtn(
                Button(picked->empty()
                           ? tr({"Import models", "导入所选"})
                           : StringVariant(std::format("{} ({})", tr({"Import models", "导入所选"}),
                                                       picked->size())))
                    .With(Enabled(!picked->empty()))
                    .OnClick([=] {
                        const std::vector<std::string> merged = mergeDiscoveredModels(
                            parseStringList(models->text), picked.Get());
                        set_models(TextEditingValue::FromText(joinStringList(merged)));
                        discovery.Update([](ProviderDiscovery &state) { state.models.clear(); });
                        picked = std::vector<std::string>{};
                    }),
                true)},
        }));
    }
    if (compact) {
        connection.Add(TextBtn(Button(tr({"Enter models manually", "手动填写模型"})).OnClick([=] {
            tab = 1;
            show_advanced = true;
        }), true));
    }
    pricing.Add(Row {
        TextField(price_in).Label(tr({"Price in $/1M", "输入价 $/百万"}))
            .With(Grow())
            .OnChanged([price_in](const TextEditingValue &value) { price_in = value; }),
        TextField(price_out).Label(tr({"Price out $/1M", "输出价 $/百万"}))
            .With(Grow())
            .OnChanged([price_out](const TextEditingValue &value) { price_out = value; }),
    }.With(Spacing(10.0F)));
    const auto fill_prices = [=] {
        if (locked()) return;
        const std::string model_text = models->text;
        const auto request = detail::missingModelPrices(model_text, price_rows.Get());
        if (request.ids.empty()) {
            price_lookup = PriceLookup{.summary = request.existing
                ? priceSummary(0, request.existing, 0)
                : tr({"Enter concrete model IDs above, one per line.", "请在上方填写具体模型 ID，每行一个。"})};
            return;
        }
        const auto original = price_rows.Get();
        price_lookup = PriceLookup{.busy = true};
        tasks.Launch([=]() -> Task<void> {
            const auto result = co_await lookupModelsDevAsync(request.ids);
            // A late reply must never apply to a reopened editor, a different
            // model list or a price the operator has started entering.
            if (!editor->open || editor->creating != creating || editor->id != editing_id ||
                models->text != model_text || price_rows.Get() != original) {
                price_lookup = PriceLookup{.error = tr({"Draft changed. Retry to fill missing prices.",
                                                        "草稿已更改，请重新补全价格。"})};
                co_return;
            }
            if (!result) {
                price_lookup = PriceLookup{.error = tr({"Could not load models.dev. Prices unchanged. Try again.",
                                                        "无法加载 models.dev。价格未变，请重试。"})};
                co_return;
            }
            const auto additions = detail::modelPriceAdditions(request.ids, *result);
            if (!additions.empty()) {
                price_rows.Update([&](ModelPriceRows &rows) {
                    rows.insert(rows.end(), additions.begin(), additions.end());
                });
            }
            price_lookup = PriceLookup{
                .summary = priceSummary(additions.size(), request.existing, request.ids.size() - additions.size())};
        });
    };
    pricing.Add(Column {
        Row {
            SectionTitle(tr({"Per-model prices", "按模型定价"}),
                         tr({"Reference prices in USD per 1M tokens. Review before saving.",
                             "参考价为每百万 token 的美元价格，请核对后保存。"})).With(Grow()),
            TonalBtn(Button(price_lookup->busy ? tr({"Loading prices…", "加载价格中…"})
                                              : tr({"Fill missing from models.dev", "从 models.dev 补全价格"}))
                         .With(Enabled(!locked() && !target_missing))
                         .OnClick(fill_prices), true),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        price_lookup->error.empty() ? View{} : ErrorText(price_lookup->error),
        price_lookup->summary.empty() ? View{} : Caption(price_lookup->summary),
        ForEach(std::views::iota(std::size_t{0}, price_rows->size()), [=](std::size_t row) {
            return ModelPriceRowWidget(row, price_rows, clear_lookup).Key(price_rows->at(row).id);
        }),
        Row {
            TonalBtn(Button(tr({"Add model price", "新增模型价格"})).OnClick([=] {
                clear_lookup();
                price_rows.Update([](ModelPriceRows &state) {
                    state.push_back({.id = detail::nextRowId(), .fields = {}});
                });
            }), true),
        }.With(MainAlign(MainAxisAlignment::Start)),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)));

    // ── tab 3: traffic ─────────────────────────────────────────────────────
    Views traffic;
    traffic.Add(Row {
        TextField(priority).Label(tr({"Priority (lower wins)", "优先级（越小越优先）"}))
            .With(Grow())
            .OnChanged([priority](const TextEditingValue &value) { priority = value; }),
        TextField(weight).Label(tr({"Weight (share of traffic)", "权重（分流占比）"}))
            .With(Grow())
            .OnChanged([weight](const TextEditingValue &value) { weight = value; }),
    }.With(Spacing(10.0F)));
    traffic.Add(Row {
        TextField(timeout).Label(tr({"Request timeout (s)", "请求超时（秒）"}))
            .With(Grow())
            .OnChanged([timeout](const TextEditingValue &value) { timeout = value; }),
        TextField(connect_timeout).Label(tr({"Connect timeout (s)", "连接超时（秒）"}))
            .With(Grow())
            .OnChanged([connect_timeout](const TextEditingValue &value) { connect_timeout = value; }),
    }.With(Spacing(10.0F)));
    traffic.Add(Row {
        TextField(concurrent).Label(tr({"Max concurrent (0 = off)", "最大并发（0 = 不限）"}))
            .With(Grow())
            .OnChanged([concurrent](const TextEditingValue &value) { concurrent = value; }),
        TextField(rpm).Label(tr({"Requests per minute (0 = off)", "每分钟请求（0 = 不限）"}))
            .With(Grow())
            .OnChanged([rpm](const TextEditingValue &value) { rpm = value; }),
    }.With(Spacing(10.0F)));

    // ── tab 4: advanced ────────────────────────────────────────────────────
    advanced.Add(TextField(headers)
                     .Label(tr({"Extra headers, `Name: value` per line",
                                "额外请求头，每行 `名称: 值`"}))
                     .LineLimits(TextFieldLineLimits::MultiLine(2, 6))
                     .OnChanged([headers](const TextEditingValue &value) { headers = value; }));
    if (seed.headers_source == "env") {
        advanced.Add(Caption(tr({"Some headers are references and stay as written.",
                                 "部分请求头是环境变量引用，会原样保留。"})));
    }
    advanced.Add(TextField(chat_path)
                     .Label(tr({"Chat path (blank = /chat/completions)",
                                "对话路径（空 = /chat/completions）"}))
                     .OnChanged([chat_path](const TextEditingValue &value) { chat_path = value; }));
    advanced.Add(TextField(embeddings_path)
                     .Label(tr({"Embeddings path (blank = /embeddings)",
                                "向量路径（空 = /embeddings）"}))
                     .OnChanged([embeddings_path](const TextEditingValue &value) {
                         embeddings_path = value;
                     }));
    advanced.Add(TextField(note)
                     .Label(tr({"Note", "备注"}))
                     .LineLimits(TextFieldLineLimits::MultiLine(1, 3))
                     .OnChanged([note](const TextEditingValue &value) { note = value; }));

    const ProviderDraft pending_draft = draft();
    const auto route_preview = routesForNewProvider(data.config_json, pending_draft);
    View route_controls;
    if (creating && !pending_draft.models.empty()) {
        std::vector<std::string> names;
        for (const auto &proposal : route_preview.proposals) names.push_back(proposal.model);
        route_controls = Column {
            Row {
                Checkbox(tr({"Create routes on save", "保存时自动创建路由"}), create_routes)
                    .OnChanged([create_routes](bool value) { create_routes = value; }),
                Caption(std::format("{} {}  ·  {} {}", create_routes.Get() ? names.size() : 0,
                                    tr({"new routes", "条新路由"}), route_preview.skipped,
                                    tr({"already routed", "个已有路由，跳过"}))),
            }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Center)),
            CaptionLine(!create_routes.Get() ? std::string{tr({"Save the relay only. No routes will be added.",
                                                                 "仅保存中转站，不添加路由。"})}
                : names.empty() ? std::string{tr({"No new routes to add.", "没有可新增的路由。"})}
                                : std::format("{} {}", tr({"Client model IDs:", "客户端可用模型："}), modelSummary(names))),
        }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch),
               Enabled(!locked()));
    }

    Views body;
    if (tab.Get() == 0) {
        body = std::move(connection);
    } else if (tab.Get() == 1) {
        body = std::move(pricing);
    } else if (tab.Get() == 2) {
        body = std::move(traffic);
    } else {
        body = std::move(advanced);
    }

    return DialogCard(Column {
        Row {
            Column {
                SectionTitle(creating ? tr({"Add relay", "新增中转站"}) : tr({"Edit relay", "编辑中转站"}),
                             creating ? tr({"Enter the URL and key, then detect available models.",
                                            "填写地址和密钥，检测后选择要使用的模型。"})
                                      : std::format("id: {}", seed.id)),
            }.With(Grow()),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        compact ? View{} : View{
            Tabs({tr({"Connection", "连接"}), tr({"Models & pricing", "模型与价格"}),
                  tr({"Traffic", "流量"}), tr({"Advanced", "高级"})},
                 tab)
                .With(Enabled(!locked()))
                .OnChanged([tab](std::size_t position) { tab = position; })
        },
        compact ? View{StyledScroll(Column { std::move(body) }.With(Spacing(10.0F),
                                                                  CrossAlign(CrossAxisAlignment::Stretch)))
                         .With(Frame{.max_height = 420.0F}, Enabled(!locked()))}
                : View{StyledScroll(
                           Column { std::move(body) }.With(Spacing(10.0F),
                                                           CrossAlign(CrossAxisAlignment::Stretch)))
                           .With(Frame{.height = 420.0F}, Enabled(!locked()))},
        std::move(route_controls),
        target_missing
            ? View{ErrorText(tr({"This relay was deleted elsewhere; cancel or reload.",
                                 "该中转站已在别处删除；请取消或重新加载。"}))}
            : stale_revision
                  ? View{Caption(tr({"Gateway config changed elsewhere. Reload latest or cancel before overwriting.",
                                     "网关配置已在别处更新。请先重新加载最新配置再保存，或取消编辑。"}))}
                  : View{},
        error->empty() ? View{} : ErrorText(error.Get()),
        Row {
            compact ? View{TextBtn(Button(tr({"More options", "更多选项"})).OnClick([=] {
                tab = 3;
                show_advanced = true;
            }).With(Enabled(!locked())), true)}
                    : creating ? View{TextBtn(Button(tr({"Simple view", "简洁模式"})).OnClick([=] {
                          tab = 0;
                          show_advanced = false;
                      }).With(Enabled(!locked())), true)} : View{},
            stale_revision
                ? View{OutlinedBtn(Button(tr({"Reload latest", "重新加载最新配置"}))
                                       .With(Enabled(!locked()))
                                       .OnClick([=] {
                                           if (!creating && seed_index < data.providers.size()) {
                                               const ProviderDraft next = draftOf(data.providers[seed_index]);
                                               id = TextEditingValue::FromText(next.id);
                                               name = TextEditingValue::FromText(next.name);
                                               base_url = TextEditingValue::FromText(next.base_url);
                                               api_key = TextEditingValue{};
                                               clear_key = false;
                                               enabled = next.enabled;
                                               stream = next.supports_stream;
                                               strip_state = next.strip_responses_state;
                                               clear_aws = false;
                                               aws_key = TextEditingValue{};
                                               aws_secret = TextEditingValue{};
                                               aws_token = TextEditingValue{};
                                               priority = TextEditingValue::FromText(next.priority);
                                               weight = TextEditingValue::FromText(next.weight);
                                               protocol = TextEditingValue::FromText(next.protocol);
                                               manual_protocol = false;
                                               chat_path = TextEditingValue::FromText(next.chat_path);
                                               embeddings_path = TextEditingValue::FromText(next.embeddings_path);
                                               api_version = TextEditingValue::FromText(next.api_version);
                                               region = TextEditingValue::FromText(next.region);
                                               project = TextEditingValue::FromText(next.project);
                                               credentials_file = TextEditingValue::FromText(next.credentials_file);
                                               note = TextEditingValue::FromText(next.note);
                                               set_models(TextEditingValue::FromText(next.models));
                                               groups = TextEditingValue::FromText(next.groups);
                                               headers = TextEditingValue::FromText(next.headers);
                                               price_rows = detail::modelPriceRows(next.model_prices);
                                               timeout = TextEditingValue::FromText(next.timeout_sec);
                                               connect_timeout = TextEditingValue::FromText(next.connect_timeout_sec);
                                               concurrent = TextEditingValue::FromText(next.max_concurrent);
                                               rpm = TextEditingValue::FromText(next.requests_per_minute);
                                               price_in = TextEditingValue::FromText(next.price_in);
                                               price_out = TextEditingValue::FromText(next.price_out);
                                               discovery = ProviderDiscovery{};
                                               picked = std::vector<std::string>{};
                                               error = std::string{};
                                           } else if (!creating) {
                                               error = std::string{tr({"This relay was deleted elsewhere; cancel or reload.",
                                                                       "该中转站已在别处删除；请取消或重新加载。"})};
                                           } else {
                                               error = std::string{};
                                           }
                                           base_revision = server_revision;
                                       }))}
                : View{},
            OutlinedBtn(Button(tr({"Cancel", "取消"})).With(Enabled(!locked())).OnClick(close)),
            Button(busy ? tr({"Saving...", "保存中…"})
                        : creating ? tr({"Add relay", "添加中转站"}) : tr({"Save relay", "保存中转站"}))
                .With(Enabled(!locked() && !normalized_url.empty() && !target_missing))
                .OnClick([=] {
                    if (locked()) {
                        return;
                    }
                    const ProviderDraft pending = draft();
                    const bool add_routes = create_routes.Get();
                    busy = true;
                    error = std::string{};
                    tasks.Launch([=]() -> Task<void> {
                        std::string problem;
                        const std::string raw =
                            creating ? addProviderWithRoutes(data.config_json, pending, add_routes, problem)
                                     : editProvider(data.config_json, editing_id, pending, problem);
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
                        editor.Update([](ProviderEditor &state) { state.open = false; });
                        on_saved();
                    });
                }),
        }.With(Spacing(8.0F), MainAlign(MainAxisAlignment::End)),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

// The page's toolbar: one search box, one status segment, and the groups the
// relays actually declare. A filter that offers a group nothing belongs to is a
// filter that always returns nothing, so the chips come from the data.
export [[huxerui::composable]]
View ProviderToolbar(State<std::string> query, State<std::string> status,
                     State<std::string> group, const std::vector<Provider> &providers,
                     std::size_t visible, const std::vector<ProviderPreset> &presets,
                     State<ProviderEditor> editor) {
    auto text = UseState(TextEditingValue::FromText(query.Get()));
    const std::vector<std::string> groups = allGroupNames(providers);
    const std::size_t enabled =
        static_cast<std::size_t>(std::ranges::count_if(providers, [](const Provider &provider) {
            return provider.enabled;
        }));
    std::vector<std::string> seen_protocols;
    for (const auto &provider : providers) {
        if (std::ranges::find(seen_protocols, provider.protocol) == seen_protocols.end()) {
            seen_protocols.push_back(provider.protocol);
        }
    }
    const std::size_t protocols = seen_protocols.size();
    Views chips;
    chips.Add(Chip(tr({"All groups", "全部分组"}), group->empty()).OnChanged([=](bool) {
        group = std::string{};
    }));
    for (const auto &name : groups) {
        chips.Add(Chip("@" + name, group.Get() == name).OnChanged([=](bool) {
            group = group.Get() == name ? std::string{} : name;
        }));
    }

    return Column {
        Row {
            SearchField(text,
                        tr({"Search relays, URL or models...",
                            "搜索中转站、URL 或模型…"}),
                        [=](const TextEditingValue &value) {
                            text = value;
                            query = value.text;
                        })
                .With(Grow()),
            SegmentedButton({tr({"All", "全部"}), tr({"Enabled", "已启用"}),
                             tr({"Disabled", "已停用"})},
                            status.Get() == "enabled"   ? 1
                            : status.Get() == "disabled" ? 2
                                                         : 0)
                .OnChanged([=](std::size_t position) {
                    status = position == 1 ? "enabled" : position == 2 ? "disabled" : std::string{};
                }),
            Button(tr({"Add relay", "新增中转站"})).OnClick([=] {
                editor = ProviderEditor{.open = true, .creating = true};
            }),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        Row {
            Caption(visible == providers.size()
                        ? std::format("{} {} ({} {}, {} {})", providers.size(),
                                      tr({"relays", "个中转站"}), enabled,
                                      tr({"enabled", "已启用"}), protocols,
                                      tr({"protocols", "种协议"}))
                        : std::format("{} / {} {} ({} {}, {} {})", visible, providers.size(),
                                      tr({"relays", "个中转站"}), enabled,
                                      tr({"enabled", "已启用"}), protocols,
                                      tr({"protocols", "种协议"})))
                .With(Grow()),
            Flow { std::move(chips) }.With(Spacing(6.0F)),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        presets.empty()
            ? View{}
            : Row {
                  Caption(tr({"From a plugin:", "从插件添加："})),
                  Flow {
                      ForEach(presets, [=](const ProviderPreset &preset) {
                          return TonalBtn(
                              Button(preset.name).OnClick([=] {
                                  editor = ProviderEditor{.open = true,
                                                          .creating = true,
                                                          .seed = presetProvider(preset, providers)};
                              }),
                              true);
                      }),
                  }.With(Spacing(6.0F)),
              }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

namespace {
// ── routes: preview and apply an automatic mapping ──────────────────────────

// One proposed route. The name is editable because the grouping is a guess:
// the relay's own spelling is not always the name a client should ask for. The
// targets are individually tickable because a proposal is a fallback chain, and
// an operator may want the primary without the standby.
[[huxerui::composable]]
View MappingProposalRow(const MappingProposal &proposal, State<MappingPreview> mapping,
                        State<std::string> expanded, bool priority) {
    const std::string key = proposal.key;
    const auto &theme = UseTheme();
    const bool editing = expanded.Get() == key;
    const auto chain = mappingChain(proposal, priority);
    const auto label = proposal.model.empty() ? std::string{tr({"Unnamed model", "未命名模型"})} : proposal.model;
    auto name = UseState(TextEditingValue::FromText(proposal.model));

    Views targets;
    std::size_t rank = 0;
    for (const auto &target : proposal.targets) {
        if (!editing) break;
        if (target.selected) ++rank;
        const std::string role = !target.selected ? tr({"Excluded", "未选"})
            : !priority ? std::format("{} {}", tr({"Target", "候选"}), rank)
            : rank == 1 ? tr({"Primary", "首选"}) : std::format("{} {}", tr({"Fallback", "备用"}), rank - 1);
        targets.Add(Row {
            Checkbox(role, target.selected).With(Frame{.width = 132.0F}).OnChanged([=](bool value) {
                mapping.Update([&](MappingPreview &state) {
                    for (auto &entry : state.proposals) {
                        if (entry.key != key) continue;
                        for (auto &hop : entry.targets) {
                            if (hop.provider == target.provider && hop.model == target.model)
                                hop.selected = value;
                        }
                    }
                });
            }),
            BodyStrongLine(target.provider).With(Grow()),
            MonoLine(target.model).With(Grow(2)),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)));
    }

    return InsetSurface(
        Column {
            Row {
                Checkbox(label, proposal.selected).With(Grow(3)).OnChanged([=](bool value) {
                    mapping.Update([&](MappingPreview &state) {
                        for (auto &entry : state.proposals) {
                            if (entry.key == key) {
                                entry.selected = value;
                            }
                        }
                    });
                }),
                glyph(Ico::ArrowRight, 16.0F, theme.colors.primary),
                chain.relays.empty() ? ErrorText(tr({"Choose a relay", "请选择中转站"})).With(Grow(4))
                    : BodyStrongLine(chain.relays, proposal.selected ? theme.colors.on_surface
                                                                    : theme.colors.on_surface_variant).With(Grow(4)),
                CaptionLine(!proposal.selected ? tr({"Skipped", "不创建"})
                    : chain.relays.empty() ? tr({"Incomplete", "待补充"})
                    : chain.multiple_relays ? tr({"Multi-relay", "多站"}) : tr({"Single relay", "单站"}))
                    .With(Frame{.width = 88.0F}),
                TextBtn(Button(editing ? tr({"Collapse", "收起"}) : tr({"Edit", "调整"})).OnClick([=] {
                    name = TextEditingValue::FromText(proposal.model);
                    expanded = editing ? std::string{} : key;
                })),
            }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
            editing ? View{Column {
                TextField(name)
                    .Label(tr({"Model ID used by clients", "客户端请求的模型名"}))
                    .OnChanged([=](const TextEditingValue &next) {
                        name = next;
                        mapping.Update([&](MappingPreview &state) {
                            for (auto &entry : state.proposals) {
                                if (entry.key == key) {
                                    entry.model = next.text;
                                }
                            }
                        });
                    }),
                Row {
                    Caption(tr({"Use", "参与路由"})).With(Frame{.width = 132.0F}),
                    Caption(tr({"Relay", "中转站"})).With(Grow()),
                    Caption(tr({"Upstream model ID", "实际发给上游的模型名"})).With(Grow(2)),
                }.With(Spacing(10.0F)),
                Column { std::move(targets) }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch))} : View{},
        }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}
} // namespace

export [[huxerui::composable]]
View MappingCard(PageData data, State<std::string> key, State<MappingPreview> mapping,
                 State<bool> mapping_open, std::function<void()> on_saved,
                 std::function<void()> on_conflict = {}) {
    auto http = UseService<HttpClient>();
    auto busy = UseState(false);
    auto error = UseState(std::string{});
    auto tasks = UseTaskScope();
    auto probing = UseState(false);
    auto probe_note = UseState(std::string{});
    auto expanded = UseState(std::string{});
    auto query = UseState(std::string{});
    auto search = UseState(TextEditingValue::FromText(std::string{}));
    const std::string credential = key;
    const ThemeSpec &theme = UseTheme();
    // Re-derived every frame rather than stored: renaming a route changes what
    // the check says, and the check is the only thing that can be wrong here.
    const std::string issue = mappingIssue(mapping->proposals, data.routes);
    const auto &policy = data.routing_policy;
    const bool priority = policy == "priority";
    const auto selected = std::ranges::count_if(mapping->proposals, &MappingProposal::selected);
    const bool locked = busy.Get() || probing.Get();
    std::vector<MappingProposal> visible;
    for (const auto &proposal : mapping->proposals) {
        if (mappingMatches(proposal, query.Get())) {
            visible.push_back(proposal);
        }
    }
    const auto select_visible = [=](bool value) {
        mapping.Update([&](MappingPreview &state) { selectMappingResults(state, query.Get(), value); });
    };

    // One probe per enabled relay, all in flight at once; a relay that refuses
    // contributes nothing instead of blocking the rest. The batch rebuilds the
    // preview from what the relays actually advertise, so "discover" and "use
    // the configured models" are the same preview built from two sources.
    const auto discover = [=] {
        if (probing.Get() || busy.Get()) {
            return;
        }
        auto collected = std::make_shared<std::vector<Provider>>(data.providers);
        auto remaining = std::make_shared<std::size_t>(0);
        for (const auto &provider : *collected) {
            if (provider.enabled && !provider.id.empty()) {
                ++*remaining;
            }
        }
        if (*remaining == 0) {
            probe_note = tr({"No enabled relay to probe", "没有可探测的已启用中转站"});
            return;
        }
        const std::size_t total = *remaining;
        auto empty = std::make_shared<std::size_t>(0);
        probing = true;
        probe_note = std::string{};
        error = std::string{};
        expanded = std::string{};
        for (std::size_t i = 0; i < collected->size(); ++i) {
            if (!(*collected)[i].enabled || (*collected)[i].id.empty()) {
                continue;
            }
            const std::string id = (*collected)[i].id;
            tasks.Launch([=]() -> Task<void> {
                Reply reply = co_await probeProvider(*http, credential, id);
                const std::vector<std::string> found =
                    reply.reachable() && reply.status == 200 ? probeModels(reply.body)
                                                             : std::vector<std::string>{};
                if (found.empty()) ++*empty;
                for (auto &provider : *collected) {
                    if (provider.id == id) {
                        provider.models = mergeDiscoveredModels(provider.models, found);
                    }
                }
                --*remaining;
                if (*remaining > 0) {
                    co_return;
                }
                mapping = buildMappingPreview(*collected, data.routes);
                probing = false;
                probe_note = std::format("{} {}/{}", tr({"Relays returning models:", "已返回模型的中转站："}),
                                         total - *empty, total);
                if (*empty) probe_note = probe_note.Get() + tr({" · Others kept their configured models.",
                                                               " · 其余站点保留已配置的模型。"});
            });
        }
    };

    return DialogCard(Column {
        Row {
            SectionTitle(tr({"Create routes from models", "自动创建路由"}),
                         priority ? tr({"Client model → first relay → fallbacks. Edit to see upstream IDs.",
                                        "客户端模型 → 首选中转站 → 备用中转站。点「调整」查看实际模型名。"})
                                  : std::format("{} {}", tr({"Client model → candidate relays. Policy:",
                                                             "客户端模型 → 候选中转站。实际选站策略："}), policy))
                .With(Grow()),
            TonalBtn(
                Button(probing.Get() ? tr({"Discovering...", "探测中…"})
                                     : tr({"Fetch models", "从中转站获取模型"}))
                    .With(Enabled(!probing.Get() && !busy.Get()))
                    .OnClick(discover),
                true),
            TextBtn(
                Button(tr({"Reset", "重置"}))
                    .With(Enabled(!probing.Get() && !busy.Get()))
                    .OnClick([=] {
                        mapping = buildMappingPreview(data.providers, data.routes);
                        probe_note = std::string{};
                        expanded = std::string{};
                        error = std::string{};
                        search = TextEditingValue::FromText("");
                        query = std::string{};
                    }),
                true),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        Row {
            SearchField(search,
                    tr({"Search client models, relays or upstream IDs…", "搜索客户端模型、中转站或上游模型…"}),
                    [=](const TextEditingValue &value) {
                        search = value;
                        query = value.text;
                    }).With(Grow()),
            TextBtn(Button(query->empty() ? tr({"Select all", "全选"}) : tr({"Select results", "全选结果"}))
                .With(Enabled(!locked && !visible.empty())).OnClick([=] { select_visible(true); })),
            TextBtn(Button(query->empty() ? tr({"Deselect all", "全不选"}) : tr({"Deselect results", "取消选中结果"}))
                .With(Enabled(!locked && !visible.empty())).OnClick([=] { select_visible(false); }), true),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        probe_note->empty() ? View{} : Caption(probe_note.Get()),
        visible.empty() ? InsetSurface(Caption(!query->empty() ? tr({"No matches. Try another search.", "没有匹配项，请更换关键词。"})
            : mapping->skipped ? tr({"All listed models already have routes. Existing routes will not change.",
                                     "这些模型已有路由，无需新建。已有路由不会被修改。"})
                                : tr({"No models yet. Fetch models or configure an enabled relay.",
                                      "暂无模型。请从中转站获取模型，或先配置并启用中转站。"}))) : StyledScroll(
            Column {
                ForEach(visible, [=](const MappingProposal &proposal) {
                    return MappingProposalRow(proposal, mapping, expanded, priority).Key(proposal.key);
                }),
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)))
            .With(Frame{.height = 320.0F}, Enabled(!locked)),
        Row {
            Caption(std::format("{} {}/{}   ·   {}", tr({"Selected", "共选中"}), selected, mapping->proposals.size(),
                mapping->skipped ? std::format("{} {}", mapping->skipped, tr({"already routed, skipped", "个模型已有路由，已跳过"}))
                                 : tr({"Existing routes stay unchanged", "不修改已有路由"}))).With(Grow()),
            OutlinedBtn(Button(tr({"Cancel", "取消"})).OnClick([=] { mapping_open = false; })),
            Button(busy.Get() ? std::string{tr({"Applying...", "应用中…"})}
                              : std::format("{} {} {}", tr({"Create", "创建"}), selected, tr({"routes", "条路由"})))
                .With(Enabled(!locked && selected > 0 && issue.empty()))
                .OnClick([=] {
                    if (busy.Get() || probing.Get() || selected == 0 || !issue.empty()) {
                        return;
                    }
                    busy = true;
                    error = std::string{};
                    tasks.Launch([=]() -> Task<void> {
                        std::string problem;
                        const std::string document =
                            applyMapping(data.config_json, mapping.Get(), problem);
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
                        mapping_open = false;
                        on_saved();
                    });
                }),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        issue.empty() ? View{} : Caption(issue, toneOf(theme, ToneRole::Warn).fg),
        error->empty() ? View{} : ErrorText(error.Get()),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}
