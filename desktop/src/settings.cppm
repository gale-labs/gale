export module gale.desktop.settings;
import std;
import huxerui;
import gale.core;
import gale.desktop.logic_settings;
import gale.desktop.kit;
import gale.desktop.runtime;
import gale.desktop.update_runtime;

using namespace huxerui;
using namespace lrdesktop;

// ── settings: draft rows, one save ────────────────────────────────────────
//
// A text row does not save on Enter. The key event reaches the field's own
// editor but not the `OnSubmitted` binding under this toolkit's X11 input
// path, so a submit-to-save row would silently drop the edit. The draft is held
// here instead and written by one explicit save, which is also what the web
// console does: nothing reaches the gateway until the operator asks.

export using SettingDrafts = std::map<std::string, std::string>;

export [[huxerui::composable]]
View ConfigDocumentCard(std::string document, State<std::string> key, State<bool> open,
                        std::function<void()> on_saved, bool modal = true,
                        std::function<void()> on_conflict = {}) {
    std::string initial_error;
    auto text = UseState(TextEditingValue::FromText(configImport(document, initial_error)));
    auto base_revision = UseState(configRevisionOf(document));
    auto error = UseState(std::move(initial_error));
    auto busy = UseState(false);
    auto tasks = UseTaskScope();
    auto http = UseService<HttpClient>();
    const auto picker = UseService<FilePicker>();
    const auto clipboard = UseApplication().Clipboard();
    const File scratch = UseApplication().Directories().temporary_directory.Child("gale-config.json");
    const std::string credential = key;
    const std::optional<std::uint64_t> server_revision = configRevisionOf(document);
    const bool stale_revision =
        server_revision.has_value() && base_revision.Get().has_value() &&
        *server_revision != *base_revision.Get();
    View inner = Column {
        SectionTitle(tr({"Configuration JSON", "配置 JSON"}),
                     tr({"Import replaces this draft. Save replaces the gateway configuration. "
                         "Blank keys keep stored secrets.",
                         "导入只替换草稿；保存才替换网关配置。空密钥保留服务端原值。"})),
        TextField(text).LineLimits(TextFieldLineLimits::MultiLine(10, 16))
            .OnChanged([=](const TextEditingValue &value) { text = value; }),
        stale_revision
            ? View{Caption(tr({"Gateway config changed elsewhere. Reload latest or cancel before overwriting.",
                               "网关配置已在别处更新。请先重新加载最新配置再保存，或取消编辑。"}))}
            : View{},
        error->empty() ? View{} : ErrorText(error.Get()),
        Row {
            OutlinedBtn(
                Button(tr({"Import file", "导入文件"})).With(Enabled(!busy && picker->CanOpenFiles()))
                    .OnClick([=] {
                        busy = true;
                        tasks.Launch([=]() -> Task<void> {
                            auto selected = co_await picker->OpenFileAsync(
                                FilePickerFilter{.name = "JSON", .extensions = {"json"},
                                                 .content_types = {"application/json"}});
                            if (selected) {
                                auto content = co_await selected->ReadStringAsync();
                                if (content.Succeeded()) {
                                    std::string problem;
                                    const auto imported = configImport(content.Value(), problem);
                                    error = problem;
                                    if (problem.empty()) text = TextEditingValue::FromText(imported);
                                } else {
                                    error = tr({"Could not read the file", "无法读取文件"});
                                }
                            }
                            busy = false;
                        });
                    }),
                true),
            OutlinedBtn(
                Button(tr({"Export file", "导出文件"})).With(Enabled(!busy && picker->CanSaveFiles()))
                    .OnClick([=] {
                        busy = true;
                        const std::string content = text->text;
                        tasks.Launch([=]() -> Task<void> {
                            if (co_await scratch.WriteStringAsync(content)) {
                                co_await picker->SaveFileAsync(scratch,
                                    SaveFileOptions{.suggested_name = "gale-config.json",
                                        .filter = {.name = "JSON", .extensions = {"json"},
                                                   .content_types = {"application/json"}}});
                            } else {
                                error = tr({"Could not write the file", "无法写入文件"});
                            }
                            busy = false;
                        });
                    }),
                true),
            TextBtn(
                Button(tr({"Copy", "复制"}))
                    .With(Enabled(!busy && clipboard->SupportsSynchronousText()))
                    .OnClick([=] {
                        error = clipboard->WriteText(text->text) ? std::string{}
                            : std::string{tr({"Copy failed", "复制失败"})};
                    })),
            Spacer().With(Grow()),
            stale_revision
                ? View{OutlinedBtn(Button(tr({"Reload latest", "重新加载最新配置"}))
                                       .With(Enabled(!busy))
                                       .OnClick([=] {
                                           std::string problem;
                                           const std::string reloaded = configImport(document, problem);
                                           if (problem.empty()) {
                                               text = TextEditingValue::FromText(reloaded);
                                               base_revision = server_revision;
                                           }
                                           error = problem;
                                       }),
                                   true)}
                : View{},
            modal ? OutlinedBtn(Button(tr({"Cancel", "取消"})).With(Enabled(!busy)).OnClick([=] {
                        open = false;
                    }))
                  : View{},
            Button(tr({"Save", "保存"})).With(Enabled(!busy)).OnClick([=] {
                std::string problem;
                const std::string content = configImport(text->text, problem);
                error = problem;
                if (!problem.empty()) return;
                const std::string payload = withConfigRevision(content, base_revision.Get());
                busy = true;
                tasks.Launch([=]() -> Task<void> {
                    Reply reply = co_await saveConfig(*http, credential, payload);
                    busy = false;
                    if (!reply.ok()) {
                        error = reply.reachable() ? formatSaveReply(reply.status, reply.body)
                                                  : reply.transport_error;
                        if (reply.status == 409 && on_conflict) {
                            on_conflict();
                        }
                        co_return;
                    }
                    open = false;
                    on_saved();
                });
            }),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch));
    return modal ? DialogCard(std::move(inner)) : Card(std::move(inner));
}

export [[huxerui::composable]]
View SettingRow(const Setting &setting, State<PageData> data, State<SettingDrafts> drafts,
                State<std::string> key, std::function<void()> on_committed,
                std::function<void()> on_conflict = {}) {
    auto http = UseService<HttpClient>();
    auto busy = UseState(false);
    auto error = UseState(std::string{});
    auto tasks = UseTaskScope();
    const std::string credential = key;

    // A switch and a segmented choice have no partial state to type into, so
    // they save at once. Only the text kinds accumulate a draft.
    const auto commitNow = [=](const std::string &value) {
        if (busy || value == setting.value) {
            return;
        }
        busy = true;
        error = std::string{};
        const std::string field = setting.key;
        const std::string document = data->config_json;
        tasks.Launch([=]() -> Task<void> {
            std::string problem;
            const std::string body = setSetting(document, field, value, problem);
            if (!problem.empty()) {
                busy = false;
                error = problem;
                co_return;
            }
            Reply reply = co_await saveConfig(*http, credential, body);
            busy = false;
            if (!reply.ok()) {
                error = reply.reachable() ? formatSaveReply(reply.status, reply.body)
                                          : reply.transport_error;
                if (reply.status == 409 && on_conflict) {
                    on_conflict();
                }
                co_return;
            }
            on_committed();
        });
    };

    if (setting.kind == "switch") {
        return Column {
            SettingToggleRow(setting.label, setting.hint, setting.value == "true", !busy,
                             [=](bool value) { commitNow(value ? "true" : "false"); }),
            error->empty() ? View{} : ErrorText(error.Get()),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
    }

    const std::string target = [&] {
        const auto found = drafts->find(setting.key);
        return found != drafts->end() ? found->second : setting.value;
    }();
    auto field = UseState(TextEditingValue::FromText(target));
    auto synced = UseState(target);
    if (synced.Get() != target) {
        synced = target;
        if (field->text != target) {
            field = TextEditingValue::FromText(target);
        }
    }

    const bool edited = drafts->contains(setting.key);
    View control;
    if (setting.kind == "number" || setting.kind == "secret" || setting.kind == "text") {
        control = TextField(field)
                      .Label(setting.label)
                      .Secure(setting.kind == "secret")
                      .OnChanged([=](const TextEditingValue &value) {
                          field = value;
                          drafts.Update([&](SettingDrafts &state) {
                              if (value.text == setting.value) {
                                  state.erase(setting.key);
                              } else {
                                  state[setting.key] = value.text;
                              }
                          });
                      });
    } else {
        std::size_t selected = 0;
        std::vector<StringVariant> labels;
        for (std::size_t i = 0; i < setting.choices.size(); ++i) {
            labels.emplace_back(setting.choices[i]);
            if (setting.choices[i] == setting.value) {
                selected = i;
            }
        }
        const std::vector<std::string> choices = setting.choices;
        control = SegmentedButton(std::move(labels), selected).OnChanged([=](std::size_t index) {
            if (index < choices.size()) {
                commitNow(choices[index]);
            }
        });
    }

    // A TextField draws its own label; adding one above it prints the same word
    // twice. A SegmentedButton carries no visible label of its own, so it keeps
    // the outer label and hint.
    if (setting.kind == "choice") {
        return Column {
            Text(setting.label, TextRole::Body)
                .Style(TextStyle{.font = Font::System(13.5F).WithWeight(FontWeight::Medium),
                                 .foreground = UseTheme().colors.on_surface}),
            setting.hint.empty() ? View{} : Caption(setting.hint),
            std::move(control),
            error->empty() ? View{} : ErrorText(error.Get()),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
    }

    Views rows;
    rows.Add(std::move(control));
    if (!setting.hint.empty() || edited) {
        Views hint_row;
        if (!setting.hint.empty()) {
            hint_row.Add(Caption(setting.hint).With(Grow()));
        }
        if (edited) {
            hint_row.Add(BadgePill(tr({"Unsaved", "未保存"}), ToneRole::Warn));
        }
        rows.Add(Row { std::move(hint_row) }
                      .With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));
    }
    if (!error->empty()) {
        rows.Add(ErrorText(error.Get()));
    }
    return Column { std::move(rows) }
        .With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

// The administrator key is write-only in the gateway's document. These rows
// keep a draft locally until the bottom bar saves it, so generating or clearing
// a key never writes by accident.
export [[huxerui::composable]]
View AdminKeyCard(const Setting &setting, State<SettingDrafts> drafts, State<bool> show_key,
                  State<std::string> key) {
    const Setting row = setting;
    const auto clipboard = UseApplication().Clipboard();
    auto toast = UseToast();
    const std::string target = [&] {
        const auto found = drafts->find("api_key");
        return found != drafts->end() ? found->second : row.value;
    }();
    auto text = UseState(TextEditingValue::FromText(target));
    auto synced = UseState(target);
    if (synced.Get() != target) {
        synced = target;
        if (text->text != target) {
            text = TextEditingValue::FromText(target);
        }
    }
    auto confirm_clear = UseState(false);
    const auto putDraft = [=](std::string value, bool clear) {
        text = TextEditingValue::FromText(value);
        drafts.Update([=](SettingDrafts &state) {
            state["api_key"] = std::move(value);
            if (clear) {
                state["api_key_clear"] = "true";
            } else {
                state.erase("api_key_clear");
            }
        });
    };
    const bool hidden = row.kind == "secret" && !show_key.Get();
    return Card(Column {
        SectionTitle(row.label, row.hint),
        TextField(text).Secure(hidden).With(Grow()).OnChanged([=](const TextEditingValue &value) {
            text = value;
            drafts.Update([=](SettingDrafts &state) {
                if (value.text == row.value) {
                    state.erase("api_key");
                    state.erase("api_key_clear");
                } else {
                    state["api_key"] = value.text;
                }
            });
        }),
        Row {
            TonalBtn(
                Button(tr({"Generate", "生成"})).OnClick([=] {
                    putDraft(generateAdminKey(), false);
                }),
                true),
            OutlinedBtn(
                Button(show_key.Get() ? tr({"Hide", "隐藏"}) : tr({"Show", "显示"}))
                    .OnClick([show_key] { show_key = !show_key.Get(); }),
                true),
            TextBtn(
                Button(tr({"Copy", "复制"}))
                    .With(Enabled(clipboard->SupportsSynchronousText()))
                    .OnClick([clipboard, toast, text] {
                        if (clipboard->WriteText(text->text)) {
                            toast.Show(tr({"Key copied", "已复制密钥"}));
                        }
                    })),
            Spacer().With(Grow()),
            confirm_clear.Get()
                ? View{Row {
                      Caption(tr({"Remove on Save?", "保存后清除？"})),
                      DangerBtn(
                          Button(tr({"Confirm clear", "确认清空"})).OnClick([=] {
                              putDraft(std::string{}, true);
                              confirm_clear = false;
                          }),
                          true),
                      OutlinedBtn(
                          Button(tr({"Cancel", "取消"})).OnClick([confirm_clear] {
                              confirm_clear = false;
                          }),
                          true),
                  }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center))}
                : View{DangerBtn(
                      Button(tr({"Clear key", "清空密钥"})).OnClick([confirm_clear] {
                          confirm_clear = true;
                      }),
                      false)},
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

// TLS paths are picked from the local file system, not typed from memory. The
// picker returns a capability, and `AsFile()` gives the path the gateway needs.
export [[huxerui::composable]]
View SettingFileRow(const Setting &setting, State<SettingDrafts> drafts) {
    const Setting row = setting;
    auto picker = UseService<FilePicker>();
    const std::string target = [&] {
        const auto found = drafts->find(row.key);
        return found != drafts->end() ? found->second : row.value;
    }();
    auto text = UseState(TextEditingValue::FromText(target));
    auto synced = UseState(target);
    if (synced.Get() != target) {
        synced = target;
        if (text->text != target) {
            text = TextEditingValue::FromText(target);
        }
    }
    auto tasks = UseTaskScope();
    return Row {
        TextField(text).Label(row.label).With(Grow()).OnChanged([=](const TextEditingValue &value) {
            text = value;
            drafts.Update([=](SettingDrafts &state) {
                if (value.text == row.value) {
                    state.erase(row.key);
                } else {
                    state[row.key] = value.text;
                }
            });
        }),
        OutlinedBtn(
            Button(tr({"Browse...", "浏览…"}))
                .With(Enabled(picker->CanOpenFiles()))
                .OnClick([=] {
                    tasks.Launch([=]() -> Task<void> {
                        auto chosen = co_await picker->OpenFileAsync(
                            FilePickerFilter{.name = "PEM", .extensions = {"pem", "crt", "key"}});
                        if (!chosen) co_return;
                        const auto path = chosen->AsFile();
                        if (!path) co_return;
                        std::string value = path->Path();
                        text = TextEditingValue::FromText(value);
                        drafts.Update([=](SettingDrafts &state) {
                            if (value == row.value) {
                                state.erase(row.key);
                            } else {
                                state[row.key] = std::move(value);
                            }
                        });
                    });
                }),
            true),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
}

export [[huxerui::composable]]
View SettingCard(SettingsSection section, State<PageData> data, State<SettingDrafts> drafts,
                 State<std::string> key, std::function<void()> on_committed,
                 bool include_circuit = false, Label title = {},
                 std::function<void()> on_conflict = {}) {
    Views rows;
    for (const auto &setting : data->settings) {
        if (setting.key == "api_key" || setting.key == "tls_cert_file" ||
            setting.key == "tls_key_file") {
            continue;
        }
        const bool circuit = setting.key == "circuit_failure_threshold" ||
                             setting.key == "circuit_cooldown_sec" ||
                             setting.key == "skip_open_circuits";
        if (circuit != include_circuit || settingsSectionOfKey(setting.key) != section) {
            continue;
        }
        Setting copy = setting;
        if (copy.key == "routing_policy") {
            std::vector<std::string> choices = copy.choices;
            for (const auto &strategy : pluginStrategies(data->config_json)) {
                if (std::ranges::find(choices, strategy) == choices.end()) {
                    choices.push_back(strategy);
                }
            }
            copy.choices = std::move(choices);
        }
        rows.Add(SettingRow(copy, data, drafts, key, on_committed, on_conflict).Key(copy.key));
    }
    const Label heading = title.en == nullptr ? settingsSectionLabel(section) : title;
    return Card(Column {
        SectionTitle(tr(heading)),
        std::move(rows),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

export [[huxerui::composable]]
View UpdatesPanel(const UpdateSnapshot &update, const Setting *auto_check_setting,
                  State<PageData> data, State<SettingDrafts> drafts, State<std::string> key,
                  std::function<void()> on_saved, std::function<void()> on_check,
                  std::function<void()> on_install) {
    const ThemeSpec &theme = UseTheme();
    const auto clipboard = UseApplication().Clipboard();
    const std::string current_ver = std::format("v{}", gale::kVersion);
    const std::string platform = gale::currentUpdatePlatform();

    Views overview_rows;
    overview_rows.Add(
        SectionTitle(tr({"Application version", "应用版本"}),
                     tr({"Checks GitHub Releases and verifies SHA-256 before installing",
                         "从 GitHub Releases 检查更新，并在安装前严格校验 SHA-256"})));
    overview_rows.Add(FactRow(tr({"Current version", "当前版本"}), current_ver));
    overview_rows.Add(FactRow(tr({"Platform", "当前平台"}), platform));
    if (auto_check_setting != nullptr) {
        overview_rows.Add(SettingRow(*auto_check_setting, data, drafts, key, on_saved)
                              .Key("check_updates"));
    }
    overview_rows.Add(Row {
        Button(update.checking ? tr({"Checking...", "检查中…"})
                               : tr({"Check for updates", "检查更新"}))
            .With(Enabled(!update.checking && !update.installing))
            .OnClick(std::move(on_check)),
        update.checked && !update.info.update_available
            ? View{BadgePill(tr({"Up to date", "已是最新版本"}), ToneRole::Ok, true)}
            : View{},
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)));

    Views cards;
    cards.Add(Card(Column { std::move(overview_rows) }
                       .With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)))
                  .Key("updates-overview"));

    if (update.checking) {
        cards.Add(TonalCard(Busy(tr({"Checking GitHub Releases...", "正在检查 GitHub Releases…"})))
                      .Key("updates-checking"));
    } else if (update.checked && update.info.update_available) {
        Views avail;
        avail.Add(Row {
            SectionTitle(std::format("{} {} → {}", tr({"Update available", "发现新版本"}),
                                     current_ver, update.info.tag),
                         update.info.published_at)
                .With(Grow()),
            BadgePill(update.info.tag, ToneRole::Info, true),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));
        if (update.info.asset_available) {
            avail.Add(FactRow(tr({"Package", "安装包"}),
                              update.info.asset.size > 0
                                  ? std::format("{} ({})", update.info.asset.name,
                                                humanBytes(update.info.asset.size))
                                  : update.info.asset.name));
        } else {
            avail.Add(Caption(tr({"No prebuilt desktop package is published for this platform.",
                                  "当前平台没有可用的预编译桌面安装包。"})));
        }
        if (update.installing) {
            avail.Add(TonalCard(Row {
                Busy(std::format("{} {}",
                                 tr({"Downloading & verifying SHA-256...", "正在下载并校验 SHA-256…"}),
                                 formatUpdateProgress(update.downloaded, update.total))),
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center))));
        }
        if (!update.info.release_notes.empty()) {
            const std::string preview =
                update.info.release_notes.size() > 1600
                    ? update.info.release_notes.substr(0, 1600) + "\n…"
                    : update.info.release_notes;
            avail.Add(Column {
                Caption(tr({"Release notes", "更新说明"})),
                Text(preview, TextRole::Body)
                    .Style(TextStyle{.font = Font::System(12.5F),
                                     .foreground = theme.colors.on_surface}),
            }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch), Padding(10.0F),
                   Background(theme.colors.surface_container),
                   CornerRadius(theme.shapes.small)));
        }
        Views actions;
        if (update.info.asset_available) {
            actions.Add(
                Button(update.installing ? tr({"Installing...", "正在更新…"})
                                         : tr({"Download & install", "下载并更新"}))
                    .With(Enabled(!update.checking && !update.installing))
                    .OnClick(std::move(on_install)));
        }
        if (!update.info.release_url.empty()) {
            const std::string release_url = update.info.release_url;
            actions.Add(OutlinedBtn(
                Button(tr({"Copy release URL", "复制发布页链接"}))
                    .OnClick([clipboard, release_url] { clipboard->WriteText(release_url); })));
        }
        avail.Add(Row { std::move(actions) }.With(Spacing(10.0F),
                                                  CrossAlign(CrossAxisAlignment::Center)));
        cards.Add(TonalCard(Column { std::move(avail) }
                                .With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                            true)
                      .Key("updates-available"));
    }

    if (!update.status_message.empty() || !update.error.empty()) {
        Views result_rows;
        if (!update.error.empty()) {
            result_rows.Add(BadgePill(tr({"Update failed", "更新失败"}), ToneRole::Error, true));
            result_rows.Add(ErrorText(update.error));
        } else {
            result_rows.Add(BadgePill(
                update.applied ? tr({"Update ready", "更新已就绪"})
                               : tr({"Verified package ready", "安装包已校验"}),
                update.applied ? ToneRole::Ok : ToneRole::Warn, true));
            result_rows.Add(Body(update.status_message));
        }
        if (!update.staged_path.empty()) {
            const std::string staged = update.staged_path;
            result_rows.Add(Row {
                Mono(staged, 12.0F, theme.colors.on_surface_variant).With(Grow()),
                OutlinedBtn(Button(tr({"Copy path", "复制路径"}))
                                .OnClick([clipboard, staged] { clipboard->WriteText(staged); })),
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));
        }
        cards.Add(Card(Column { std::move(result_rows) }
                           .With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)))
                      .Key("updates-result"));
    }

    return Column { std::move(cards) }.With(Spacing(14.0F),
                                            CrossAlign(CrossAxisAlignment::Stretch));
}
