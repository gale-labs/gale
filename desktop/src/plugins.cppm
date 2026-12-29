export module gale.desktop.plugins;
import std;
import huxerui;
import gale.core;
import gale.desktop.logic_plugins;
import gale.desktop.kit;
import gale.desktop.runtime;

using namespace huxerui;
using namespace lrdesktop;

// ── plugins: install from disk, options ────────────────────────────────────

export struct PluginInstall {
    bool open = false;
    std::string folder;
    std::string id;
    std::string error;
    bool directory = true;
    std::optional<FileReference> source;
};

namespace {
template <typename Source>
Task<std::expected<std::vector<std::pair<std::string, std::string>>, std::string>> readPluginZipFile(Source file) {
    auto opened = co_await file.OpenReadAsync();
    if (!opened.Succeeded()) co_return std::unexpected(opened.Error().message);
    auto stream = std::move(opened).Value();
    Bytes bytes;
    for (;;) {
        auto chunk = co_await stream.ReadAsync(64 * 1024);
        if (!chunk.Succeeded()) co_return std::unexpected(chunk.Error().message);
        const auto &part = chunk.Value();
        if (part.empty()) break;
        if (part.size() > gale::kMaxPluginArchive - bytes.size()) {
            co_return std::unexpected("Invalid or oversized plugin archive");
        }
        bytes.insert(bytes.end(), part.begin(), part.end());
    }
    co_return gale::readPluginZip(bytes);
}
} // namespace

export [[huxerui::composable]]
View PluginInstallCard(State<PluginInstall> install, State<std::string> key,
                       std::function<void()> on_changed) {
    auto http = UseService<HttpClient>();
    auto picker = UseService<FilePicker>();
    auto busy = UseState(false);
    auto tasks = UseTaskScope();
    const std::string credential = key;
    auto folder = UseState(TextEditingValue::FromText(install->folder));
    auto id = UseState(TextEditingValue::FromText(install->id));

    return DialogCard(Column {
        SectionTitle(tr({"Install a plugin", "安装插件"}),
                     tr({"Enter an npm package name or a public GitHub repository URL, or choose a ZIP, "
                         "JavaScript file, or unpacked directory. Plugins are installed disabled.",
                         "输入 npm 包名或公开的 GitHub 仓库地址，或选择 ZIP、JavaScript 文件或解包目录。"
                         "插件安装后默认禁用。"})),
        Row {
            TextField(folder).Label(tr({"Plugin source", "插件来源"})).With(Grow())
                .OnChanged([folder, install](const TextEditingValue &value) {
                    folder = value;
                    if (value.text != install->folder) {
                        install.Update([](PluginInstall &state) { state.source.reset(); });
                    }
                }),
            OutlinedBtn(
                Button(tr({"Choose file...", "选择文件…"}))
                    .With(Enabled(picker->CanOpenFiles()))
                    .OnClick([=] {
                        tasks.Launch([=]() -> Task<void> {
                            std::optional<FileReference> chosen = co_await picker->OpenFileAsync(
                                FilePickerFilter{.name = tr({"Plugin file", "插件文件"}),
                                                 .extensions = {"js", "mjs", "zip"},
                                                 .content_types = {"text/javascript", "application/javascript", "application/zip"}});
                            if (!chosen) {
                                co_return;
                            }
                            std::string label = chosen->Name();
                            if (label.empty()) {
                                if (std::optional<File> file = chosen->AsFile(); file) {
                                    label = file->Path();
                                }
                            }
                            folder = TextEditingValue::FromText(label);
                            install.Update([&](PluginInstall &state) {
                                state.directory = false;
                                state.folder = label;
                                state.source = chosen;
                                state.error.clear();
                            });
                        });
                    }),
                true),
            OutlinedBtn(
                Button(tr({"Choose folder...", "选择目录…"}))
                    .With(Enabled(picker->CanOpenDirectories(false)))
                    .OnClick([=] {
                        tasks.Launch([=]() -> Task<void> {
                            std::optional<FileReference> chosen = co_await picker->OpenDirectoryAsync();
                            if (!chosen) {
                                co_return;
                            }
                            std::string label = chosen->Name();
                            if (label.empty()) {
                                if (std::optional<File> directory = chosen->AsFile(); directory) {
                                    label = directory->Path();
                                }
                            }
                            folder = TextEditingValue::FromText(label);
                            install.Update([&](PluginInstall &state) {
                                state.directory = true;
                                state.folder = label;
                                state.source = chosen;
                                state.error.clear();
                            });
                        });
                    }),
                true),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        TextField(id).Label(tr({"Plugin id (optional)", "插件 id（可选）"})).OnChanged(
            [id](const TextEditingValue &value) { id = value; }),
        install->error.empty() ? View{} : ErrorText(install->error),
        Row {
            OutlinedBtn(Button(tr({"Cancel", "取消"})).OnClick([=] {
                if (!busy) {
                    install.Update([](PluginInstall &state) { state.open = false; });
                }
            })),
            Spacer().With(Grow()),
            Button(busy ? tr({"Installing...", "安装中…"}) : tr({"Install", "安装"}))
                .With(Enabled(!busy && !folder->text.empty()))
                .OnClick([=] {
                    if (busy) {
                        return;
                    }
                    const std::string wanted = id->text;
                    if (!wanted.empty() && !validPluginId(wanted)) {
                        install.Update([](PluginInstall &state) {
                            state.error = tr({"Use lowercase letters, digits, underscores and hyphens for the plugin id.",
                                              "插件 ID 只能用小写字母、数字、下划线和连字符。"});
                        });
                        return;
                    }
                    busy = true;
                    const std::optional<FileReference> source = install->source;
                    const std::string path = gale::trim(folder->text);
                    const bool remote = !source && gale::isRemotePluginSource(path) &&
                        (path.contains("://") || !File{path}.Exists());
                    const bool is_directory = !remote && (source ? install->directory : File{path}.IsDirectory());
                    install.Update([](PluginInstall &state) { state.error.clear(); });
                    tasks.Launch([=]() -> Task<void> {
                        // Reading is local; the request carries file contents so the
                        // gateway never resolves a path on its own.
                        std::vector<std::pair<std::string, std::string>> files;
                        std::string problem, zip_folder;
                        const auto pluginFile = [](const std::string &name) {
                            return name.ends_with(".js") || name.ends_with(".mjs") ||
                                   name == "package.json" || name == "gale.json";
                        };
                        const auto lang = languageFlag() ? gale::i18n::Lang::Zh : gale::i18n::Lang::En;
                        const auto filename = remote ? std::string{} : source ? source->Name() : File{path}.Name();
                        if (remote) {
                            // The gateway resolves only public npm and GitHub references.
                        } else if (!is_directory && gale::toLower(filename).ends_with(".zip")) {
                            zip_folder = filename.substr(0, filename.size() - 4);
                            auto contents = source ? co_await readPluginZipFile(*source)
                                                   : co_await readPluginZipFile(File{path});
                            if (contents) files = std::move(*contents);
                            else problem = gale::i18n::tr(contents.error(), lang);
                        } else if (source) {
                            if (!is_directory) {
                                const std::string name = source->Name();
                                if (!name.ends_with(".js") && !name.ends_with(".mjs")) {
                                    problem = tr({"Choose a `.js` or `.mjs` file", "请选择 `.js` 或 `.mjs` 文件"});
                                } else {
                                    IoResult<std::string> content = co_await source->ReadStringAsync();
                                    if (!content.Succeeded()) {
                                        problem = content.Error().message;
                                    } else {
                                        files.emplace_back(name, std::move(content).Value());
                                    }
                                }
                            } else {
                                IoResult<std::vector<FileReference>> children = co_await source->ListChildrenAsync();
                                if (!children.Succeeded()) {
                                    problem = children.Error().message;
                                } else {
                                    for (const FileReference &child : children.Value()) {
                                        const std::string name = child.Name();
                                        if (!pluginFile(name)) {
                                            continue;
                                        }
                                        IoResult<std::string> content = co_await child.ReadStringAsync();
                                        if (!content.Succeeded()) {
                                            problem = content.Error().message;
                                            break;
                                        }
                                        files.emplace_back(name, std::move(content).Value());
                                    }
                                }
                            }
                        } else if (!is_directory) {
                            const File script{path};
                            const std::string name = script.Name();
                            if (!name.ends_with(".js") && !name.ends_with(".mjs")) {
                                problem = tr({"Choose a `.js` or `.mjs` file", "请选择 `.js` 或 `.mjs` 文件"});
                            } else {
                                IoResult<std::string> content = co_await script.ReadStringAsync();
                                if (!content.Succeeded()) {
                                    problem = content.Error().message;
                                } else {
                                    files.emplace_back(name, std::move(content).Value());
                                }
                            }
                        } else {
                            const File root{path};
                            IoResult<std::vector<File>> children = root.ListChildren();
                            if (!children.Succeeded()) {
                                problem = children.Error().message;
                            } else {
                                for (const File &child : children.Value()) {
                                    const std::string name = child.Name();
                                    if (!pluginFile(name)) {
                                        continue;
                                    }
                                    IoResult<std::string> content = co_await child.ReadStringAsync();
                                    if (!content.Succeeded()) {
                                        problem = content.Error().message;
                                        break;
                                    }
                                    files.emplace_back(name, std::move(content).Value());
                                }
                            }
                        }
                        if (!remote && problem.empty() && files.empty()) {
                            problem = tr({"That path has no plugin files", "该路径下没有插件文件"});
                        }
                        if (!problem.empty()) {
                            busy = false;
                            install.Update([&](PluginInstall &state) { state.error = problem; });
                            co_return;
                        }
                        const std::string body = remote ? Json{{"id", wanted}, {"source", path}}.dump()
                                                        : pluginInstallRequest(wanted, zip_folder, files);
                        Reply reply = co_await send(*http, credential, HttpMethod::Post, "/plugins/install", body);
                        busy = false;
                        if (!reply.ok()) {
                            const auto error = Json::parse(reply.body, nullptr, false);
                            const auto message = detail::text(detail::child(error, "error"), "message");
                            install.Update([&](PluginInstall &state) {
                                state.error = !reply.reachable() ? reply.transport_error :
                                    message.empty() ? formatSaveReply(reply.status, reply.body) :
                                    std::string{gale::i18n::tr(message, lang)};
                            });
                            co_return;
                        }
                        install.Update([](PluginInstall &state) { state.open = false; });
                        on_changed();
                    });
                }),
        }.With(Spacing(10.0F)),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

export struct PluginOptions {
    bool open = false;
    std::string id;
    std::string options = "{}";
    std::vector<PluginField> fields;
    std::vector<PluginAction> actions;
    bool form = false;
    bool action_confirm = false;
    std::string action_key;
    std::vector<Metric> action_values;
    std::string action_error;
};

// A row a plugin asked to have drawn on somebody else's page (`ui.panels`).
// Clicking it opens the same dialog the plugins page opens, so a panel is a
// shortcut into one plugin's controls and never a second, divergent UI.
//
// The plugin list is not loaded on this page — only `/config` is — so the row
// reads `/plugins` when it is opened rather than holding a copy that could be
// stale against the page it sits on.
export [[huxerui::composable]]
View PluginPanelRows(std::string slot, const PageData &data, State<std::string> key,
                     State<PluginOptions> options) {
    auto http = UseService<HttpClient>();
    auto busy = UseState(false);
    auto error = UseState(std::string{});
    auto tasks = UseTaskScope();
    const std::string credential = key;

    Views rows;
    for (const auto &panel : data.panels) {
        if (panel.slot != slot) {
            continue;
        }
        rows.Add(Row {
            Text(panel.title).With(Grow()),
            TonalBtn(
                Button(tr({"Open", "打开"}))
                    .With(Enabled(!busy))
                    .OnClick([=] {
                        if (busy) {
                            return;
                        }
                        busy = true;
                        error = std::string{};
                        const std::string id = panel.id;
                        tasks.Launch([=]() -> Task<void> {
                            Reply reply = co_await send(*http, credential, HttpMethod::Get,
                                                        "/plugins");
                            busy = false;
                            if (!reply.reachable()) {
                                error = reply.transport_error;
                                co_return;
                            }
                            const PageData page = parsePluginsPage(reply.status, reply.body);
                            const auto found = std::ranges::find_if(
                                page.plugins, [&id](const Plugin &plugin) { return plugin.id == id; });
                            if (found == page.plugins.end() || !found->enabled ||
                                !found->error.empty()) {
                                error = tr({"This plugin is not available", "该插件当前不可用"});
                                co_return;
                            }
                            options = PluginOptions{.open = true, .id = found->id,
                                                    .options = found->options,
                                                    .fields = found->fields,
                                                    .actions = found->actions,
                                                    .form = !found->fields.empty()};
                        });
                    }),
                true),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)));
    }
    if (rows.Size() == 0) {
        return View{};
    }
    return Column {
        SectionTitle(tr({"From installed plugins", "来自已安装插件"}), {}),
        std::move(rows),
        error->empty() ? View{} : ErrorText(error.Get()),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

namespace {
// "What would this model name become?" — evaluated against the options text as
// it currently stands, including unsaved edits. Nothing here reaches the
// gateway: the rules are pure string rewrites.
[[huxerui::composable]]
View MappingPreviewRow(State<TextEditingValue> options) {
    auto probe = UseState(TextEditingValue::FromText(""));
    auto result = UseState(std::string{});
    auto failed = UseState(false);
    const auto evaluate = [=](const TextEditingValue &value) {
        std::string problem;
        const std::string mapped = previewMapping(value.text, options->text, problem);
        if (!problem.empty()) {
            failed = true;
            result = problem;
            return;
        }
        failed = false;
        result = mapped;
    };
    return Column {
        Row {
            TextField(probe)
                .Label(tr({"Preview a model name", "预览模型名"}))
                .Placeholder("gpt-4o")
                .With(Grow())
                .OnChanged([=](const TextEditingValue &value) {
                    probe = value;
                    if (!value.text.empty()) {
                        evaluate(value);
                    } else {
                        result = std::string{};
                    }
                }),
            OutlinedBtn(
                Button(tr({"Preview", "预览"}))
                    .With(Enabled(!probe->text.empty()))
                    .OnClick([=] { evaluate(probe.Get()); }),
                true),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        result->empty() ? View{}
                        : failed.Get()
                              ? ErrorText(result.Get())
                              : Text(std::format("{} → {}", probe->text, result.Get())),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

using PluginMapRows = std::vector<PluginMapRowData>;

[[huxerui::composable]]
View PluginMapRowWidget(std::size_t index, State<PluginMapRows> rows,
                        std::function<void()> on_change) {
    auto key = UseState(TextEditingValue::FromText(
        index < rows->size() ? rows->at(index).fields.first : std::string{}));
    auto value = UseState(TextEditingValue::FromText(
        index < rows->size() ? rows->at(index).fields.second : std::string{}));
    return Row {
        TextField(key)
            .Label(tr({"Key", "键"}))
            .With(Frame{.width = 220.0F})
            .OnChanged([=](const TextEditingValue &next) {
                key = next;
                rows.Update([=](PluginMapRows &state) {
                    if (index < state.size()) state[index].fields.first = next.text;
                });
                on_change();
            }),
        TextField(value)
            .Label(tr({"Value", "值"}))
            .With(Grow())
            .OnChanged([=](const TextEditingValue &next) {
                value = next;
                rows.Update([=](PluginMapRows &state) {
                    if (index < state.size()) state[index].fields.second = next.text;
                });
                on_change();
            }),
        IconButton(ImageVariant{icon(Ico::Trash)}, tr({"Delete row", "删除这一行"}))
            .OnClick([=] {
                rows.Update([=](PluginMapRows &state) {
                    if (index < state.size()) {
                        state.erase(state.begin() + static_cast<std::ptrdiff_t>(index));
                    }
                });
                on_change();
            }),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
}

[[huxerui::composable]]
View PluginMapField(const PluginField &field, std::string value,
                    State<std::vector<std::string>> values, std::size_t index) {
    auto rows = UseState(pluginMapRows(value));
    const auto commit = [=] {
        values.Update([=](std::vector<std::string> &state) {
            if (index < state.size()) state[index] = joinPluginMapRows(rows.Get());
        });
    };
    return Column {
        SectionTitle(field.label.empty() ? field.key : field.label),
        ForEach(std::views::iota(std::size_t{0}, rows->size()), [=](std::size_t row) {
            return PluginMapRowWidget(row, rows, commit).Key(rows->at(row).id);
        }),
        TonalBtn(
            Button(tr({"Add row", "添加一行"})).OnClick([=] {
                rows.Update([](PluginMapRows &state) {
                    state.push_back({.id = detail::nextRowId(), .fields = {}});
                });
                commit();
            }),
            true),
        field.hint.empty() ? View{} : Caption(field.hint),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View PluginFieldControl(const PluginField &field, std::string value,
                        State<std::vector<std::string>> values, std::size_t index) {
    const std::string label = field.label.empty() ? field.key : field.label;
    if (field.kind == "string-map") {
        return PluginMapField(field, std::move(value), values, index);
    }
    if (field.kind == "boolean") {
        return Switch(label, value == "true").OnChanged([=](bool on) {
            values.Update([=](std::vector<std::string> &state) {
                if (index < state.size()) state[index] = on ? "true" : "false";
            });
        });
    }
    auto text = UseState(TextEditingValue::FromText(value));
    return Column {
        TextField(text)
            .Label(label)
            .With(Frame{.height = field.kind == "string-list" ? 96.0F : 46.0F})
            .OnChanged([=](const TextEditingValue &next) {
                text = next;
                values.Update([=](std::vector<std::string> &state) {
                    if (index < state.size()) state[index] = next.text;
                });
            }),
        field.hint.empty() ? View{} : Caption(field.hint),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View PluginFieldsForm(const std::vector<PluginField> &fields, State<std::vector<std::string>> values) {
    Views controls;
    for (std::size_t i = 0; i < fields.size(); ++i) {
        const std::string value = i < values->size() ? values->at(i) : std::string{};
        controls.Add(PluginFieldControl(fields[i], value, values, i).Key(fields[i].key));
    }
    return Column { std::move(controls) }
        .With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
}
} // namespace

export [[huxerui::composable]]
View PluginOptionsCard(State<PluginOptions> editor, State<std::string> key,
                       std::function<void()> on_changed, bool standalone = false) {
    auto http = UseService<HttpClient>();
    auto busy = UseState(false);
    auto error = UseState(std::string{});
    auto tasks = UseTaskScope();
    const std::string credential = key;
    auto text = UseState(TextEditingValue::FromText(editor->options));
    const bool use_form = !editor->fields.empty() && editor->form;
    std::vector<PluginField> active_fields =
        use_form ? editor->fields : std::vector<PluginField>{};
    std::vector<std::string> initial_values;
    Json previous = Json::object();
    if (use_form) {
        previous = Json::parse(editor->options, nullptr, false);
        for (const auto &field : active_fields) {
            std::string value;
            if (previous.is_object()) {
                const auto it = previous.find(field.key);
                if (it != previous.end()) {
                    if (it->is_string()) value = it->get<std::string>();
                    else if (it->is_boolean()) value = it->get<bool>() ? "true" : "false";
                    else if (it->is_number()) value = it->dump();
                    else value = it->dump(2);
                }
            }
            if (value.empty() && field.kind == "string-map") {
                if (field.key == "mapping" && previous.is_object()) {
                    const auto nested = previous.find("mapping");
                    if (nested != previous.end() && nested->is_object()) {
                        for (auto entry = nested->begin(); entry != nested->end(); ++entry) {
                            if (!value.empty()) value += "\n";
                            value += entry.key() + "=" +
                                     (entry.value().is_string() ? entry.value().get<std::string>()
                                                                : entry.value().dump());
                        }
                    }
                } else if (previous.is_object()) {
                    const auto nested = previous.find(field.key);
                    if (nested != previous.end() && nested->is_object()) {
                        for (auto entry = nested->begin(); entry != nested->end(); ++entry) {
                            if (!value.empty()) value += "\n";
                            value += entry.key() + "=" +
                                     (entry.value().is_string() ? entry.value().get<std::string>()
                                                                : entry.value().dump());
                        }
                    }
                }
            }
            if (value.empty() && field.kind == "string-list" && previous.is_object()) {
                const auto nested = previous.find(field.key);
                if (nested != previous.end() && nested->is_array()) {
                    for (const auto &item : *nested) {
                        if (!value.empty()) value += "\n";
                        value += item.is_string() ? item.get<std::string>() : item.dump();
                    }
                }
            }
            initial_values.push_back(std::move(value));
        }
    }
    auto form_values = UseState(std::move(initial_values));
    const auto sync_form_text = [=] {
        std::vector<PluginField> fields = active_fields;
        for (std::size_t i = 0; i < fields.size() && i < form_values->size(); ++i) {
            fields[i].value = form_values->at(i);
        }
        std::string problem;
        const std::string built = buildPluginOptionsFromForm(fields, previous);
        text = TextEditingValue::FromText(validatePluginOptions(fields, Json::parse(built, nullptr, false), problem));
        if (!problem.empty()) error = problem;
    };

    return DialogCard(Column {
        Row {
            SectionTitle(std::format("{} · {}", tr({"Plugin options", "插件选项"}), editor->id))
                .With(Grow()),
            editor->fields.empty() ? View{}
                                   : SegmentedButton({tr({"Form", "表单"}), tr({"JSON", "JSON"})},
                                                     editor->form ? 0 : 1)
                                         .OnChanged([editor, text](std::size_t index) {
                                             editor.Update([=](PluginOptions &state) {
                                                 state.form = index == 0;
                                             });
                                         }),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        Text(use_form ? tr({"Declared by the plugin. Switch to JSON for the raw document.",
                            "来自插件声明。切换到 JSON 可编辑原始文档。"})
                      : tr({"The plugin's own settings, as JSON. An invalid object stays in the field.",
                            "插件自己的设置，JSON 形式。格式不合法时内容会留在输入框里。"}),
             TextRole::Label),
        use_form ? View{ScrollView {
                       Column { PluginFieldsForm(active_fields, form_values) }
                           .With(Padding(EdgeInsets{.right = 10.0F}),
                                 CrossAlign(CrossAxisAlignment::Stretch)),
                   }.With(Frame{.height = 240.0F}, ScrollBar())}
                 : View{TextField(text)
                            .Label(tr({"Options", "选项"}))
                            .LineLimits(TextFieldLineLimits::MultiLine(6, 14))
                            .OnChanged([text](const TextEditingValue &value) { text = value; })},
        use_form ? View{TonalBtn(Button(tr({"Apply form", "应用表单"})).OnClick([=] {
            error = std::string{};
            sync_form_text();
        }), true)} : View{},
        editor->id == "model-map" ? View{MappingPreviewRow(text)} : View{},
        error->empty() ? View{} : ErrorText(error.Get()),
        Row {
            standalone ? View{} : OutlinedBtn(Button(tr({"Cancel", "取消"})).OnClick([=] {
                if (!busy) {
                    editor.Update([](PluginOptions &state) { state.open = false; });
                }
            })),
            Spacer().With(Grow()),
            Button(busy ? tr({"Saving...", "保存中…"}) : tr({"Save", "保存"}))
                .With(Enabled(!busy))
                .OnClick([=] {
                    if (busy) return;
                    if (use_form) sync_form_text();
                    std::string problem;
                    const std::string body =
                        pluginOptionsRequest(editor->id, text->text, problem);
                    if (!problem.empty()) {
                        error = problem;
                        return;
                    }
                    busy = true;
                    error = std::string{};
                    tasks.Launch([=]() -> Task<void> {
                        Reply reply =
                            co_await send(*http, credential, HttpMethod::Post, "/plugins", body);
                        busy = false;
                        if (!reply.ok()) {
                            error = reply.reachable() ? formatSaveReply(reply.status, reply.body)
                                                      : reply.transport_error;
                            co_return;
                        }
                        editor.Update([](PluginOptions &state) { state.open = false; });
                        on_changed();
                    });
                }),
        }.With(Spacing(10.0F)),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

// ── plugins: login, cancel, status ──────────────────────────────────────────

export struct LoginFlow {
    bool poll = false;
    bool open = false;
    bool managed = false;
    std::string provider;
    // The relay this sign-in belongs to, when the plugin serves several. The
    // credential is stored for that relay, not for the plugin as a whole.
    std::string account;
    std::string id;
    std::string url;
    std::string status;
    std::string error;
    std::vector<LoginEndpoint> endpoints;
};

namespace {
[[huxerui::composable]]
View AccountPanel(Plugin plugin, State<std::string> key, State<LoginFlow> flow,
                  std::function<void()> saved) {
    auto http = UseService<HttpClient>();
    auto tasks = UseTaskScope();
    auto removing = UseState(std::string{});
    auto busy = UseState(false);
    auto error = UseState(std::string{});
    const std::string credential = key;
    const auto owner = plugin.id;
    const auto endpoints = plugin.login_endpoints;
    const auto login = [=](std::string account) {
        flow = LoginFlow{.open = true, .managed = true, .provider = owner, .account = account,
                         .id = "starting-" + account, .endpoints = endpoints};
    };
    const auto write = [=](std::string action, std::string account, std::string model) {
        if (busy) return;
        busy = true;
        error = std::string{};
        const auto body = accountRequest(action, account, model);
        tasks.Launch([=]() -> Task<void> {
            Reply reply = co_await send(*http, credential, HttpMethod::Post,
                                        "/plugins/" + owner + "/accounts", body);
            busy = false;
            if (!reply.ok()) {
                error = !reply.reachable() ? reply.transport_error :
                    action == "refresh" ? tr({"Cannot load models. Check your sign-in and try again.",
                                              "无法拉取模型，请检查登录状态后重试。"}) :
                    action == "unlink" ? tr({"Cannot unlink. Check whether a route still uses this relay.",
                                             "无法移除账号，请检查是否仍有路由引用该中转站。"}) :
                    formatSaveReply(reply.status, reply.body);
                co_return;
            }
            removing = std::string{};
            saved();
        });
    };
    const bool idle = !busy;
    Views rows;
    Views usage;
    const auto usageRow = [](std::string label, const AccountUsage &s) {
        return Row {
            Text(label, TextRole::Label).LineLimit(1).With(Grow()),
            Caption(std::to_string(s.requests)).With(Grow()),
            Caption(std::format("{} / {} / {}", s.successes, s.failures, s.aborted)).With(Grow()),
            Caption(std::format("{} / {}", s.prompt, s.completion)).With(Grow()),
            Caption(std::format("{:.1f}", s.elapsed)).With(Grow()),
            Caption(std::format("${:.6f}", s.cost)).With(Grow()),
        }.With(Spacing(8.0F));
    };
    for (const auto &entry : plugin.accounts) {
        const auto relay = entry.relay;
        const bool connected = relay.relay_login_status == "connected";
        const bool confirm = removing.Get() == relay.id;
        Views choices;
        const auto accountId = relay.id;
        const auto modelButton = [&](std::string model, bool selected) {
            const auto label = (selected ? "− " : "+ ") + model;
            auto button = Button(label).With(Enabled(idle)).OnClick([=] {
                write(selected ? "remove_model" : "add_model", accountId, model);
            });
            choices.Add(selected ? TonalBtn(button, true) : OutlinedBtn(button, true));
        };
        for (const auto &model : relay.models) modelButton(model, true);
        for (const auto &model : entry.available)
            if (!std::ranges::contains(relay.models, model)) modelButton(model, false);
        rows.Add(Column {
            Row {
                Column {
                    Text(relay.name, TextRole::Body).LineLimit(1),
                    relay.name == relay.id ? View{} : Caption(relay.id),
                }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
                BadgePill(tr(relayLoginLabel(relay.relay_login_status)), connected ? ToneRole::Ok : ToneRole::Info),
                TonalBtn(Button(connected ? tr({"Reconnect", "重新登录"}) : tr({"Sign in", "登录"}))
                    .With(Enabled(idle)).OnClick([=] { login(relay.id); }), true),
                OutlinedBtn(Button(confirm ? tr({"Cancel", "取消"}) : tr({"Refresh models", "刷新模型"}))
                    .With(Enabled(idle)).OnClick([=] {
                        if (confirm) removing = std::string{};
                        else write("refresh", relay.id, "");
                    }), true),
                DangerBtn(Button(confirm ? tr({"Confirm unlink", "确认移除"}) : tr({"Unlink", "移除账号"}))
                    .With(Enabled(idle)).OnClick([=] {
                        if (confirm) write("unlink", relay.id, "");
                        else removing = relay.id;
                    }), true),
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
            confirm ? Caption(tr({"Unlinking removes this relay and its saved login.",
                                  "移除账号会同时删除对应中转站和登录凭据。"})) : View{},
            entry.available.empty() && !relay.models.empty() ?
                Caption(tr({"Showing saved models. Refresh to see all available models.",
                            "当前显示已保存的模型，刷新可查看全部可用模型。"})) : View{},
            choices.Size() == 0 ? Caption(tr({"No models loaded. Sign in or refresh models to retry.",
                                               "尚未拉取到模型，请登录或点击「刷新模型」重试。"}))
                : View{Flow { std::move(choices) }.With(Spacing(6.0F))},
            Divider(),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)).Key(relay.id));
        usage.Add(usageRow(relay.id, entry.usage));
    }
    return Column {
        Card(Column {
            Row {
                SectionTitle(tr({"Accounts", "账号管理"})).With(Grow()),
                TonalBtn(Button(tr({"Sign in to add account", "登录新账号"}))
                    .With(Enabled(idle && !plugin.login.empty())).OnClick([=] { login(""); }), true),
            }.With(CrossAlign(CrossAxisAlignment::Center)),
            Caption(tr({"Sign in to create a relay and load its models. Use − to remove a model and + to add it back.",
                        "登录后自动创建中转站并拉取模型。点击 − 移除模型，点击 + 重新添加。"})),
            error->empty() ? View{} : ErrorText(error.Get()),
            Column { std::move(rows) }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch))),
        Card(Column {
            SectionTitle(tr({"Usage by account", "账号用量"})),
            Row {
                Caption(tr({"Account", "账号"})).With(Grow()),
                Caption(tr({"Requests", "请求数"})).With(Grow()),
                Caption(tr({"OK / Fail / Abort", "成功 / 失败 / 中止"})).With(Grow()),
                Caption(tr({"Tokens in / out", "输入 / 输出 Token"})).With(Grow()),
                Caption(tr({"Total ms", "累计耗时 ms"})).With(Grow()),
                Caption(tr({"Cost (USD)", "成本（美元）"})).With(Grow()),
            }.With(Spacing(8.0F)),
            Column { std::move(usage) }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            Divider(),
            usageRow(tr({"Total", "插件合计"}), plugin.total),
        }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch))),
    }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch));
}
} // namespace

export [[huxerui::composable]]
View PluginPageEditor(Plugin plugin, State<std::string> key, State<LoginFlow> flow, std::function<void()> saved) {
    auto editor = UseState(PluginOptions{.id = plugin.id, .options = plugin.options,
        .fields = plugin.fields, .actions = plugin.actions, .form = !plugin.fields.empty()});
    return ScrollView {
        Column {
            plugin.management ? AccountPanel(plugin, key, flow, saved) : View{},
            PluginOptionsCard(editor, key, saved, true),
        }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    }.With(ScrollBar(), Grow());
}

export [[huxerui::composable]]
View LoginCard(State<LoginFlow> flow, State<std::string> key, std::function<void()> on_changed) {
    auto http = UseService<HttpClient>();
    auto callback = UseState(TextEditingValue::FromText(""));
    auto busy = UseState(false);
    auto tasks = UseTaskScope();
    const auto clipboard = UseApplication().Clipboard();
    const std::string credential = key;

    // A relay's Sign in button opens this card with a placeholder id; the
    // request that mints the real session is sent here, so every entry point
    // goes through one start path.
    Lifecycle([=] {
        std::function<void()> nothing = [] {};
        if (!flow->open || flow->id.empty() || !flow->id.starts_with("starting-") ||
            flow->provider.empty()) {
            return nothing;
        }
        const std::string plugin = flow->provider;
        const std::string account = flow->account;
        auto job = tasks.Launch([=]() -> Task<void> {
            Reply reply = co_await send(*http, credential, HttpMethod::Post,
                                        "/plugins/login/start",
                                        loginStartRequest(plugin, account));
            const auto parsed = parseLoginReply(reply.status, reply.body);
            flow.Update([&](LoginFlow &state) {
                state.poll = parsed.poll;
                state.id = parsed.id;
                state.url = parsed.url;
                state.status = parsed.status;
                state.error = parsed.error;
                state.open = true;
            });
        });
        std::function<void()> cancel = [job] { job.Cancel(); };
        return cancel;
    }, flow->open, flow->id, flow->provider);

    Lifecycle([=] {
        auto job = tasks.Launch([=]() -> Task<void> {
            if (!flow->poll || flow->id.empty() || flow->id.starts_with("starting-")) co_return;
            const std::string id = flow->id;
            while (flow->open && flow->id == id) {
                co_await Delay(std::chrono::seconds(3));
                if (!flow->open || flow->id != id || busy.Get()) continue;
                Reply reply = co_await send(*http, credential, HttpMethod::Post,
                                            "/plugins/login/complete", loginCompleteRequest(id, ""));
                if (!flow->open || flow->id != id || busy.Get()) co_return;
                const auto parsed = parseLoginReply(reply.status, reply.body);
                if (parsed.error.empty() && parsed.status == "pending") continue;
                flow.Update([&](LoginFlow &state) {
                    state.error = parsed.error;
                    state.status = parsed.status;
                    state.open = parsed.status != "connected";
                });
                on_changed();
                co_return;
            }
        });
        return [job] { job.Cancel(); };
    }, flow->poll, flow->id, flow->open);

    return DialogCard(Column {
        SectionTitle(std::format("{} · {}", tr({"Plugin login", "插件登录"}),
                                 flow->managed && !flow->account.empty() ? flow->account : flow->provider),
                     flow->poll ? tr({"Open the address below and approve access. Gale checks every three seconds.",
                                      "打开下面的地址并授权，Gale 每三秒检查一次登录状态。"})
                                : tr({"Open the address below, approve access, then paste the callback URL "
                         "the browser was sent to. Nothing is read from the gateway until then.",
                         "打开下面的地址并授权，然后粘贴浏览器跳转到的回调地址。在此之前不会向网关读取任何内容。"})),
        flow->url.empty() && !flow->error.empty() ? ErrorText(flow->error) : SelectionArea {
            Text(flow->url.empty() ? std::string{tr({"Requesting login address...", "正在获取登录地址…"})}
                                   : flow->url, TextRole::Label),
        }.With(Padding(10.0F), Background(UseTheme().colors.surface_container),
               CornerRadius(UseTheme().shapes.small)),
        Row {
            TonalBtn(
                Button(tr({"Copy address", "复制地址"}))
                    .With(Enabled(!flow->url.empty()))
                    .OnClick([=] { clipboard->WriteText(flow->url); }),
                true),
        },
        flow->endpoints.empty()
            ? View{}
            : Column {
                  SectionTitle(tr({"Login endpoints", "登录端点"})),
                  ForEach(flow->endpoints, [=](const LoginEndpoint &endpoint) {
                      return Row {
                          SelectionArea {
                              Text(endpoint.url.empty() ? endpoint.name
                                                        : std::format("{} · {}", endpoint.name,
                                                                      endpoint.url),
                                   TextRole::Label)
                          }
                              .With(Grow(), Padding(8.0F),
                                    Background(UseTheme().colors.surface_container_low),
                                    CornerRadius(6.0F)),
                          IconButton(ImageVariant{icon(Ico::Copy)}, tr({"Copy", "复制"}))
                              .OnClick([=] { clipboard->WriteText(endpoint.url); }),
                      }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
                  }),
              }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        !flow->url.empty() && !flow->error.empty() ? ErrorText(flow->error) : View{},
        flow->poll ? View{} : TextField(callback).Label(tr({"Callback URL", "回调地址"})).OnChanged(
            [callback](const TextEditingValue &value) { callback = value; }).Key("login-callback"),
        Row {
            flow->managed && !flow->id.empty() && flow->error.empty() ? View{} :
            OutlinedBtn(Button(tr({"Close", "关闭"})).OnClick([=] {
                flow.Update([](LoginFlow &state) { state.open = false; });
            })),
            flow->poll ? View{} : Button(busy ? tr({"Finishing...", "处理中…"}) : tr({"Complete", "完成"}))
                .With(Enabled(!busy && !flow->id.empty() && !callback->text.empty()))
                .OnClick([=] {
                    if (busy) {
                        return;
                    }
                    busy = true;
                    const std::string id = flow->id;
                    const std::string address = callback->text;
                    tasks.Launch([=]() -> Task<void> {
                        Reply reply = co_await send(*http, credential, HttpMethod::Post,
                                                    "/plugins/login/complete",
                                                    loginCompleteRequest(id, address));
                        busy = false;
                        const LoginReply parsed = parseLoginReply(reply.status, reply.body);
                        flow.Update([&](LoginFlow &state) {
                            state.status = parsed.status;
                            state.error = parsed.error;
                            if (parsed.error.empty()) {
                                state.open = false;
                            }
                        });
                        on_changed();
                    });
                }),
            Spacer().With(Grow()),
            DangerBtn(
                Button(tr({"Cancel login", "取消登录"}))
                    .With(Enabled(!busy && !flow->id.empty() && !flow->id.starts_with("starting-")))
                    .OnClick([=] {
                        if (busy) {
                            return;
                        }
                        busy = true;
                        const std::string id = flow->id;
                        tasks.Launch([=]() -> Task<void> {
                            Reply reply = co_await send(*http, credential, HttpMethod::Post,
                                                        "/plugins/login/cancel",
                                                        loginCancelRequest(id));
                            busy = false;
                            const LoginReply parsed = parseLoginReply(reply.status, reply.body);
                            flow.Update([&](LoginFlow &state) {
                                state.status = parsed.status;
                                state.error = parsed.error;
                                if (parsed.error.empty()) {
                                    state.open = false;
                                }
                            });
                            on_changed();
                        });
                    }),
                false),
        }.With(Spacing(10.0F)),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

namespace {
// What one plugin action produced, kept beside the row so the result stays on
// screen after the request returns. `confirm` is set for an action the plugin
// marked POST: those change something upstream, and a read button that quietly
// spent a credit would be a surprise.
struct PluginActionRun {
    bool confirm = false;
    std::string key;
    std::string label;
    std::vector<Metric> values;
    std::string error;
};
} // namespace

export struct PluginRemoval {
    bool open = false;
    std::string id;
};

export [[huxerui::composable]]
View RemovePluginCard(PluginRemoval target, PageData data, State<std::string> key,
                      State<PluginRemoval> removal, std::function<void()> on_removed) {
    auto http = UseService<HttpClient>();
    auto busy = UseState(false);
    auto error = UseState(std::string{});
    auto tasks = UseTaskScope();
    const std::string credential = key;
    const auto found = std::ranges::find_if(
        data.plugins, [&target](const Plugin &plugin) { return plugin.id == target.id; });
    const std::string name = found == data.plugins.end() ? target.id : found->id;

    return DialogCard(Column {
        SectionTitle(std::format("{} {}", tr({"Remove plugin", "卸载插件"}), name),
                     tr({"Removal can set cleanup_pending when some files could not be deleted.",
                         "卸载后若仍有文件无法删除，网关会标记 cleanup_pending。"})),
        error->empty() ? View{} : ErrorText(error.Get()),
        Row {
            OutlinedBtn(Button(tr({"Cancel", "取消"})).OnClick([=] { removal = PluginRemoval{}; })),
            DangerBtn(
                Button(busy ? tr({"Removing...", "卸载中…"}) : tr({"Remove", "卸载"}))
                    .With(Enabled(!busy))
                    .OnClick([=] {
                        if (busy) {
                            return;
                        }
                        busy = true;
                        error = std::string{};
                        tasks.Launch([=]() -> Task<void> {
                            Reply reply = co_await send(*http, credential, HttpMethod::Post,
                                                        "/plugins/remove",
                                                        pluginRemoveRequest(target.id));
                            busy = false;
                            if (!reply.ok()) {
                                error = reply.reachable() ? formatSaveReply(reply.status, reply.body)
                                                          : reply.transport_error;
                                co_return;
                            }
                            removal = PluginRemoval{};
                            on_removed();
                        });
                    }),
                true),
        }.With(Spacing(8.0F), MainAlign(MainAxisAlignment::End)),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

export [[huxerui::composable]]
View PluginRow(const Plugin &plugin, State<std::string> key, State<LoginFlow> flow,
               State<PluginOptions> options, State<PluginRemoval> removal,
               std::function<void()> on_changed) {
    auto http = UseService<HttpClient>();
    auto busy = UseState(false);
    auto run = UseState(PluginActionRun{});
    auto tasks = UseTaskScope();
    const std::string credential = key;
    const bool can_login = !plugin.login.empty();

    std::string state = plugin.enabled ? tr({"enabled", "已启用"}) : tr({"disabled", "已停用"});

    // One write at a time per row: a toggle and a remove fired together would
    // race on the same settings file, and the gateway serialises them anyway.
    const auto post = [=](std::string path, std::string body) {
        busy = true;
        run.Update([](PluginActionRun &state) { state.error.clear(); });
        tasks.Launch([=]() -> Task<void> {
            Reply reply = co_await send(*http, credential, HttpMethod::Post, std::move(path),
                                        std::move(body));
            busy = false;
            if (!reply.ok()) {
                // A failed toggle used to leave the switch where it was with no
                // explanation; show what the gateway said instead.
                const std::string problem =
                    reply.reachable() ? formatSaveReply(reply.status, reply.body)
                                      : reply.transport_error;
                run.Update([&](PluginActionRun &state) { state.error = problem; });
                co_return;
            }
            on_changed();
        });
    };

    const auto act = [=](PluginAction action) {
        if (busy) {
            return;
        }
        busy = true;
        run = PluginActionRun{.key = action.key, .label = action.label};
        tasks.Launch([=]() -> Task<void> {
            Reply reply = co_await send(*http, credential, HttpMethod::Post, "/plugins/action",
                                        pluginActionRequest(plugin.id, action.key));
            busy = false;
            std::string problem;
            std::vector<Metric> values =
                parsePluginActionReply(reply.status, reply.body, action, problem);
            run.Update([&](PluginActionRun &state) {
                state.values = std::move(values);
                state.error = reply.reachable() ? problem : reply.transport_error;
            });
        });
    };

    Views badges;
    if (!plugin.title.empty()) {
        badges.Add(BadgePill(plugin.title, ToneRole::Neutral));
    }
    if (!plugin.management && !plugin.login_status.empty()) {
        const ToneRole login_tone =
            plugin.login_status == "connected" ? ToneRole::Ok
            : plugin.login_status == "signed_out" ? ToneRole::Info
                                                  : ToneRole::Warn;
        badges.Add(BadgePill(plugin.login_status, login_tone, true));
    }
    if (plugin.failures > 0) {
        badges.Add(BadgePill(std::format("{} {}", plugin.failures,
                                         tr({"failures", "次失败"})), ToneRole::Error));
    }
    if (!plugin.version.empty()) {
        badges.Add(BadgePill(std::format("v{}", plugin.version), ToneRole::Neutral));
    }
    if (plugin.official) {
        badges.Add(BadgePill(tr({"official", "官方"}), ToneRole::Ok));
    }
    if (plugin.update_available && !plugin.latest_version.empty()) {
        badges.Add(BadgePill(std::format("{} {}", tr({"update", "可更新"}),
                                         plugin.latest_version),
                             ToneRole::Warn, true));
    }

    return Card(Column {
        Row {
            Column {
                Text(plugin.id, TextRole::Body)
                    .Style(TextStyle{.font = Font::Monospace(14.0F),
                                     .foreground = UseTheme().colors.on_surface})
                    .LineLimit(1),
                Caption(state),
                badges.Size() == 0 ? View{} : Flow { std::move(badges) }.With(Spacing(6.0F)),
                plugin.error.empty() ? View{} : ErrorText(plugin.error),
            }.With(Grow(), Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            Switch(plugin.enabled)
                .With(Enabled(!busy), Semantics{.label = tr({"Enabled", "启用"})})
                .OnChanged([=](bool value) {
                    if (!busy && value != plugin.enabled) {
                        post("/plugins", pluginToggleRequest(plugin.id, value));
                    }
                }),
            plugin.management ? View{} : OutlinedBtn(
                Button(plugin.login_status == "connected" ? tr({"Reconnect", "重新登录"})
                                                          : tr({"Log in", "登录"}))
                    .With(Enabled(!busy && can_login))
                    .OnClick([=] {
                        if (busy || !can_login) {
                            return;
                        }
                        // LoginCard owns the single start request for every entry point.
                        flow = LoginFlow{.open = true,
                                         .provider = pluginLoginProvider(plugin),
                                         .id = "starting-" + plugin.id,
                                         .endpoints = plugin.login_endpoints};
                    }),
                true),
            plugin.update_available
                ? TonalBtn(Button(tr({"Update", "更新"})).With(Enabled(!busy)).OnClick([=] {
                      post("/plugins/update", pluginUpdateRequest(plugin.id));
                  }), true)
                : View{},
            TonalBtn(
                Button(tr({"Options", "选项"})).OnClick([=] {
                    options = PluginOptions{.open = true, .id = plugin.id, .options = plugin.options,
                                            .fields = plugin.fields, .actions = plugin.actions,
                                            .form = !plugin.fields.empty()};
                }),
                true),
            DangerBtn(
                Button(tr({"Remove", "卸载"}))
                    .With(Enabled(!busy))
                    .OnClick([=] { removal = PluginRemoval{.open = true, .id = plugin.id}; }),
                false),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        // Provenance and the per-plugin update policy. The switch writes the
        // explicit "on"/"off" choice; the effective flag below it is what the
        // gateway's hourly pass actually obeys, and pinning turns it off.
        Row {
            Caption(tr({"Auto-update", "自动更新"})),
            Switch(plugin.auto_update == "on")
                .With(Enabled(!busy && !plugin.pinned),
                      Semantics{.label = tr({"Auto-update", "自动更新"})})
                .OnChanged([=](bool value) {
                    if (!busy && !plugin.pinned && value != (plugin.auto_update == "on")) {
                        post("/plugins",
                             pluginAutoUpdateRequest(plugin.id, value ? "on" : "off"));
                    }
                }),
            BadgePill(plugin.auto_update_effective
                          ? tr({"Automatic", "自动更新"})
                          : tr({"Manual", "手动更新"}),
                      plugin.auto_update_effective ? ToneRole::Ok : ToneRole::Neutral),
            Spacer().With(Grow()),
            plugin.source.empty() ? View{} : Caption(plugin.source),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        plugin.actions.empty()
            ? View{}
            : Row {
                  ForEach(plugin.actions, [=](const PluginAction &action) {
                      const bool armed = run->confirm && run->key == action.key;
                      return armed
                                 ? DangerBtn(Button(tr({"Confirm", "确认"}))
                                                 .With(Enabled(!busy))
                                                 .OnClick([=] {
                                                     run.Update([](PluginActionRun &state) {
                                                         state.confirm = false;
                                                     });
                                                     act(action);
                                                 }),
                                             true)
                                 : TonalBtn(Button(action.label).With(Enabled(!busy)).OnClick([=] {
                                       if (busy) {
                                           return;
                                       }
                                       if (action.method == "POST") {
                                           run = PluginActionRun{.confirm = true,
                                                                 .key = action.key,
                                                                 .label = action.label};
                                           return;
                                       }
                                       act(action);
                                   }), true);
                  }),
              }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        (plugin.hooks.empty() && plugin.calls == 0 && plugin.last_error.empty())
            ? View{}
            : Column {
                  Row {
                      plugin.hooks.empty()
                          ? View{}
                          : Caption(std::format("{}: {}", tr({"Hooks", "钩子"}), [&] {
                                std::string out;
                                for (const auto &h : plugin.hooks) {
                                    if (!out.empty()) out += ", ";
                                    out += h;
                                }
                                return out;
                            }())),
                      Spacer().With(Grow()),
                      plugin.calls == 0
                          ? View{}
                          : Caption(std::format("{} {} · {} {} · {} {}",
                                                plugin.calls, tr({"calls", "次调用"}),
                                                humanMillis(plugin.avg_ms), tr({"avg", "平均"}),
                                                tr({"max", "峰值"}), humanMillis(plugin.max_ms))),
                  }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
                  plugin.last_error.empty()
                      ? View{}
                      : ErrorText(std::format("{}: {}", tr({"Last runtime error", "最近运行时错误"}),
                                              plugin.last_error)),
              }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        run->values.empty()
            ? View{}
            : Column {
                  ForEach(run->values, [](const Metric &value) {
                      return FactRow(value.label, value.value, false);
                  }),
              }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        run->error.empty() ? View{} : ErrorText(run->error),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

// ── plugins: installed list, market, enable toggle, remove ─────────────────

export [[huxerui::composable]]
View MarketRow(const MarketEntry &entry, State<std::string> key, std::function<void()> on_changed) {
    auto http = UseService<HttpClient>();
    auto clipboard = UseApplication().Clipboard();
    auto toast = UseToast();
    auto busy = UseState(false);
    auto error = UseState(std::string{});
    auto tasks = UseTaskScope();
    const std::string credential = key;
    const Label description = marketSummary(entry);

    return Card(Column {
        Row {
            Column {
                Row {
                    Text(entry.name.empty() ? entry.id : entry.name)
                        .LineLimit(1)
                        .With(Grow()),
                    BadgePill(tr(marketKindLabel(entry.kind)), ToneRole::Neutral),
                    entry.official ? View{BadgePill(tr({"official", "官方"}), ToneRole::Ok)}
                                   : View{},
                }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
                description.en == nullptr || *description.en == '\0'
                    ? View{}
                    : Text(tr(description), TextRole::Label),
                Text(std::format("{} · {}", entry.version, entry.source), TextRole::Label),
            }.With(Grow(), Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            entry.installed
                ? View{BadgePill(tr({"installed", "已安装"}), ToneRole::Ok, true)}
                : View{TonalBtn(
                      Button(busy ? tr({"Installing...", "安装中…"}) : tr({"Install", "安装"}))
                          .With(Enabled(!busy))
                          .OnClick([=] {
                              if (busy) {
                                  return;
                              }
                              busy = true;
                              error = std::string{};
                              tasks.Launch([=]() -> Task<void> {
                                  Reply reply = co_await send(*http, credential, HttpMethod::Post,
                                                              "/plugins/market/install",
                                                              marketInstallRequest(entry.id));
                                  busy = false;
                                  if (!reply.ok()) {
                                      error = reply.reachable()
                                                  ? formatSaveReply(reply.status, reply.body)
                                                  : reply.transport_error;
                                      co_return;
                                  }
                                  on_changed();
                              });
                          }),
                      true)},
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        error->empty() ? View{} : ErrorText(error.Get()),
        entry.url.empty()
            ? View{}
            : Row {
                  Caption(tr({"Source", "源码"})),
                  SelectionArea { Mono(entry.url, 11.5F) }.With(Grow()),
                  IconButton(ImageVariant{icon(Ico::Copy)}, tr({"Copy", "复制"}))
                      .OnClick([=] {
                          if (clipboard->WriteText(entry.url)) {
                              toast.Show(tr({"Source URL copied", "已复制来源链接"}));
                          }
                      }),
              }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}
