#include "../src/lr_http.h"
#include "lr_test_check.h"

import gale.core;
import nlohmann.json;

using namespace gale;
using json = nlohmann::json;

int main() {
    lr_test::ProxyEnvironment environment;
    // CI covers the host with local fixtures. A staged registry may be supplied
    // explicitly to exercise the distributed provider and middleware packages.
    const lr_test::EnvGuard index_url{"GALE_PLUGIN_INDEX_URL"};
    const lr_test::EnvGuard tagged_url{"GALE_PLUGIN_TAGGED_URL"};
    if (!std::getenv("GALE_PLUGIN_INDEX_URL")) index_url.assign("http://127.0.0.1:1/index.json");
    if (!std::getenv("GALE_PLUGIN_TAGGED_URL")) tagged_url.assign("http://127.0.0.1:1/tagged.json");
    const lr_test::EnvGuard state{"GALE_STATE_DIR"};
    struct Temp {
        std::filesystem::path dir = std::filesystem::temp_directory_path() / ("lr-js-" + hexId(8));
        ~Temp() { std::error_code ec; std::filesystem::remove_all(dir, ec); }
    } temp;
    state.assign(pathToUtf8(temp.dir));
    const auto plugin = temp.dir / "plugins" / "fixture";
    std::filesystem::create_directories(plugin);
    const auto incompatible_plugin = temp.dir / "plugins" / "incompatible";
    std::filesystem::create_directories(incompatible_plugin);
    std::ofstream(incompatible_plugin / "gale.json") << R"({"api_version":3,"enabled":true,"provider":true,"entry":"index.mjs"})";
    std::ofstream(incompatible_plugin / "index.mjs") << "export function encode() { return {} }";
    std::ofstream(plugin / "helper.mjs") << "export const label = 'loaded';";
    std::ofstream(plugin / "index.mjs") << R"js(
import { label } from './helper.mjs';
export function onRequest(body, ctx) {
  if (body.model === 'deny') ctx.reject(403, 'refused');
  if (body.model === 'loop') while (true) {}
  if (body.model !== ctx.options.alias) return;
  ctx.state.asked = body.model;
  return {...body, model: 'served', marker: label};
}
export function onProvider(body, ctx) {
  if (ctx.provider.id === 'first') return {...body, per_attempt: true};
}
export function onResponse(body, ctx) {
  if (ctx.state.asked) return {...body, model: ctx.state.asked};
}
export function onEvent(ev, ctx) {
  if (ctx.state.asked) return {...ev, model: ctx.state.asked};
}
export function onUsage(row) {
  if (row.body !== undefined || row.status === 403) throw new Error('private');
}
export const strategies = { reverse: { order: (_pool, seats) => seats.map(x => x.index).reverse() } };
export function models() { return ['script-model']; }
export function encode(ctx) { return {path: '/vendor', body: {target: ctx.upstream_model, stream: ctx.stream}}; }
export function decode(ctx) {
  if (ctx.body === null && ctx.sse === 'data: answer\n\n') return {custom: 'buffered'};
  return {model: ctx.model, custom: ctx.body.answer};
}
export function stream(ctx) {
  if (ctx.eof) return null;
  if (ctx.data === 'broken') throw new Error('conversion failed');
  return {chunk: {model: ctx.model, delta: ctx.data}};
}
)js";

    std::atomic<int> calls{0};
    // What the relay actually received, so a middleware rewrite can be checked
    // at the wire instead of inferred from the reply.
    std::mutex seen_mutex;
    std::vector<json> seen_bodies;
    httplib::Server upstream;
    upstream.Post("/chat/completions", [&](const auto &req, auto &res) {
        ++calls;
        auto body = json::parse(req.body);
        {
            std::scoped_lock hold{seen_mutex};
            seen_bodies.push_back(body);
        }
        if (body.value("per_attempt", false)) { res.status = 503; return; }
        if (body.value("stream", false)) {
            res.set_content("data: {\"model\":\"served\"}\n\ndata: [DONE]\n\n", "text/event-stream");
        } else {
            res.set_content(body.dump(), "application/json");
        }
    });
    upstream.Post("/vendor", [&](const auto &req, auto &res) {
        ++calls;
        const auto body = json::parse(req.body);
        const auto target = body.value("target", "");
        if (req.get_header_value("Authorization") != "Bearer upstream-test" || (target != "remote" && target != "broken")) {
            res.status = 400;
            return;
        }
        if (body.value("stream", false)) {
            res.set_content(target == "broken" ? "data: broken\n\n" : "event: token\r\ndata: token\r\n\r\n", "text/event-stream");
        }
        else if (target == "broken") res.set_content("data: answer\n\n", "text/event-stream; charset=utf-8");
        else res.set_content(R"({"answer":42})", "application/json");
    });
    upstream.Post("/api/coding/paas/v4/chat/completions", [](const auto &req, auto &res) {
        const auto body = json::parse(req.body, nullptr, false);
        if (req.get_header_value("Authorization") != "Bearer test-glm-key" ||
            !body.is_object() || body.value("model", "") != "glm-5.4") {
            res.status = 400;
            return;
        }
        if (body.value("stream", false)) {
            res.set_content("data: {\"model\":\"glm-5.4\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"coding SSE\"}}]}\n\n"
                            "data: [DONE]\n\n", "text/event-stream");
        } else {
            res.set_content(R"({"model":"glm-5.4","choices":[{"index":0,"message":{"role":"assistant","content":"coding JSON"}}]})",
                            "application/json");
        }
    });
    const int port = upstream.bind_to_any_port("127.0.0.1");
    LR_CHECK_MSG(port > 0, "upstream could not bind");
    if (port <= 0) return LR_SUMMARY("test_js_plugins");
    std::thread thread([&] { upstream.listen_after_bind(); });
    upstream.wait_until_ready();

    const auto base = std::format("http://127.0.0.1:{}", port);
    const auto settings_path = plugin / "gale.json";
    std::ofstream(settings_path) << json{
        {"api_version", 2}, {"enabled", true}, {"entry", "index.mjs"}, {"options", {{"alias", "fast"}}},
        {"providers", json::array({
            {{"id", "script"}, {"name", "Script relay"}, {"base_url", base}, {"models", {"remote", "remote"}}},
            {{"id", "buffered"}, {"base_url", base}, {"supports_stream", false}},
        })},
    }.dump();
    AppConfig cfg;
    cfg.server.port = 0;
    cfg.server.persist_telemetry = false;
    cfg.server.api_key = "local-test";
    cfg.providers = {{.id = "first", .base_url = base}, {.id = "second", .base_url = base, .models = {"loop"}}};
    cfg.routes = {{.model = "served", .targets = {{.provider = "first"}, {.provider = "second"}}, .policy = "fixture/reverse"},
                  {.model = "retry", .targets = {{.provider = "first"}, {.provider = "second"}}}};
    ProxyServer proxy;
    proxy.setConfigPath(pathToUtf8(temp.dir / "config.json"));
    auto legacy = cfg;
    legacy.providers.front().protocol = "plugin:old";
    const auto invalid = proxy.start(legacy);
    LR_CHECK_MSG(!invalid && invalid.error().contains("plugin:js-<plugin-id>"),
                 invalid ? "old plugin protocol was accepted" : invalid.error());
    if (invalid) proxy.stop();
    const auto started = proxy.start(cfg);
    LR_CHECK_MSG(started.has_value(), started ? "" : started.error());
    if (started) {
        httplib::Client client{"127.0.0.1", proxy.boundPort()};
        const httplib::Headers key{{"Authorization", "Bearer local-test"}};
        const auto get = [&](std::string_view path) { return client.Get(std::string{path}, key); };
        const auto post = [&](std::string_view path, const json &body) {
            return client.Post(std::string{path}, key, body.dump(), "application/json");
        };
        const auto chat = [&](json body) { return post("/v1/chat/completions", body); };
        const auto desc = [](const auto &r) { return r ? r->body : "no HTTP reply"; };
        const auto listing = get("/__gale/plugins");
        LR_CHECK_MSG(listing && listing->status == 200, desc(listing));
        const auto list = listing ? json::parse(listing->body, nullptr, false) : json{};
        LR_CHECK_MSG(list.is_object() && list.value("supported", false), "QuickJS is required on all CI platforms: " + list.dump());
        if (list.is_object() && list.value("supported", false)) {
            LR_CHECK_MSG(list.value("api_version", 0) == 2, list.dump());
            const auto described = [&](std::string_view id) -> json {
                for (const auto &entry : list.value("plugins", json::array()))
                    if (entry.value("id", "") == id) return entry;
                return json::object();
            };
            const auto has_capability = [](const json &entry, std::string_view capability) {
                const auto capabilities = entry.value("capabilities", json::array());
                return capabilities.is_array() &&
                       std::ranges::any_of(capabilities, [&](const json &item) {
                           return item.is_string() &&
                                  item.get_ref<const std::string &>() == capability;
                       });
            };
            const auto fixture_description = described("fixture");
            const auto incompatible_description = described("incompatible");
            LR_CHECK_MSG(fixture_description.value("api_version", 0) == 2 &&
                         has_capability(fixture_description, "provider") && has_capability(fixture_description, "models"),
                         fixture_description.dump());
            LR_CHECK_MSG(incompatible_description.contains("api_version") && incompatible_description["api_version"].is_null() &&
                         !incompatible_description.value("error", "").empty() &&
                         incompatible_description.value("capabilities", json::array()).empty(), incompatible_description.dump());
            LR_GROUP("request hooks, strategy order, private state and SSE");
            LR_CHECK_MSG(fixture_description.value("error", "-").empty(), list.dump());
            const auto denied = chat({{"model", "deny"}});
            LR_CHECK_MSG(denied && denied->status == 403 && calls == 0, desc(denied));
            const auto unauth = client.Post("/v1/chat/completions", R"({"model":"fast"})", "application/json");
            LR_CHECK_MSG(unauth && unauth->status == 401 && calls == 0, desc(unauth));
            const auto buffered = chat({{"model", "fast"}, {"$reject", {{"status", 401}, {"message", "not a hook"}}}});
            LR_CHECK_MSG(buffered && buffered->status == 200 && calls == 1 &&
                         buffered->body.contains("\"model\":\"fast\"") && buffered->body.contains("loaded"), desc(buffered));
            const auto streamed = chat({{"model", "fast"}, {"stream", true}});
            LR_CHECK_MSG(streamed && streamed->status == 200 && streamed->body.contains("\"model\":\"fast\"") && streamed->body.contains("[DONE]"), desc(streamed));
            const int before_retry = calls.load();
            const auto retried = chat({{"model", "retry"}});
            LR_CHECK_MSG(retried && retried->status == 200 && calls == before_retry + 2 &&
                         !retried->body.contains("per_attempt"), desc(retried));
            const auto timeout = chat({{"model", "loop"}});
            LR_CHECK_MSG(timeout && timeout->status == 200, desc(timeout));

            LR_GROUP("live options and enable state");
            const auto options = post("/__gale/plugins", {{"id", "fixture"}, {"options", {{"alias", "new"}}}});
            LR_CHECK_MSG(options && options->status == 200, desc(options));
            const auto updated = chat({{"model", "new"}});
            LR_CHECK_MSG(updated && updated->status == 200 && updated->body.contains("\"model\":\"new\""), desc(updated));
            const auto disabled = post("/__gale/plugins", {{"id", "fixture"}, {"enabled", false}});
            LR_CHECK_MSG(disabled && disabled->status == 200, desc(disabled));
            const auto disabled_list = json::parse(desc(disabled), nullptr, false);
            bool disabled_caps_empty = false;
            if (disabled_list.is_object() && disabled_list.contains("plugins")) {
                for (const auto &entry : disabled_list["plugins"])
                    if (entry.value("id", "") == "fixture") disabled_caps_empty = entry.value("capabilities", json::array()).empty();
            }
            LR_CHECK_MSG(disabled_caps_empty, desc(disabled));
            const auto disabled_config = get("/__gale/config");
            LR_CHECK_MSG(disabled_config && json::parse(disabled_config->body, nullptr, false).value("plugin_providers", json{}) == json::array(), desc(disabled_config));
            const auto raw = chat({{"model", "new"}});
            LR_CHECK_MSG(raw && raw->status == 404, desc(raw));
            const auto enabled = post("/__gale/plugins", {{"id", "fixture"}, {"enabled", true}});
            LR_CHECK_MSG(enabled && enabled->status == 200, desc(enabled));

            LR_GROUP("provider discovery and transport through the gateway");
            const auto catalog_response = get("/__gale/config");
            const auto catalog = json::parse(desc(catalog_response), nullptr, false);
            const auto presets = catalog.is_object() ? catalog.value("plugin_providers", json::array()) : json::array();
            LR_CHECK_MSG(catalog_response && catalog_response->status == 200 && catalog.is_object() &&
                         catalog.value("config", json::object()).value("providers", json::array()).size() == 2,
                         "enabling a plugin must not add relays: " + catalog.dump());
            LR_CHECK_MSG(presets.size() == 2 && presets[0].value("key", "") == "fixture/script" &&
                         presets[0].value("supports_stream", false) && !presets[1].value("supports_stream", true) &&
                         presets[0]["models"] == json::array({"remote"}) && !presets[0].contains("api_key"), presets.dump());
            const auto draft = presets.empty() ? json::object() : presets.front();
            auto selected = appConfigFromJson(json{{"providers", json::array({draft})}}.dump());
            LR_CHECK_MSG(selected && !selected->providers.empty() && selected->providers.front().protocol == "plugin:js-fixture", draft.dump());
            if (selected && !selected->providers.empty()) {
                auto &provider = selected->providers.front();
                provider.api_key = "upstream-test";
                cfg.providers.push_back(std::move(provider));
            }
            cfg.routes.push_back({.model = "custom", .targets = {{.provider = "script", .model = "remote"}}});
            cfg.routes.push_back({.model = "broken-stream", .targets = {{.provider = "script", .model = "broken"},
                                                                      {.provider = "second"}}});
            auto saved = client.Put("/__gale/config", key, toJsonString(cfg), "application/json");
            LR_CHECK_MSG(saved && saved->status == 200, desc(saved));
            const auto found = post("/__gale/probe", {{"provider", "script"}});
            LR_CHECK_MSG(found && found->status == 200 && found->body.contains("script-model"), desc(found));
            const auto result = chat({{"model", "custom"}});
            LR_CHECK_MSG(result && result->status == 200 && result->body.contains("\"custom\":42"), desc(result));
            const auto sse = chat({{"model", "custom"}, {"stream", true}});
            LR_CHECK_MSG(sse && sse->status == 200 && sse->body.contains("token") && sse->body.contains("[DONE]"), desc(sse));
            const auto buffered_sse = chat({{"model", "broken-stream"}});
            LR_CHECK_MSG(buffered_sse && buffered_sse->status == 200 &&
                         buffered_sse->get_header_value("Content-Type").starts_with("application/json") &&
                         buffered_sse->body.contains("\"custom\":\"buffered\""), desc(buffered_sse));
            const int before_broken = calls.load();
            const auto broken = chat({{"model", "broken-stream"}, {"stream", true}});
            LR_CHECK_MSG(calls == before_broken + 1 && (!broken || !broken->body.contains("[DONE]")),
                         "a failed committed stream must not try another provider or emit DONE: " + desc(broken));
            const auto blocked = post("/__gale/plugins", {{"id", "fixture"}, {"enabled", false}});
            LR_CHECK_MSG(blocked && blocked->status == 409, desc(blocked));
            const std::string remove_path = "/__gale/plugins/remove";
            const auto blocked_remove = post(remove_path, {{"id", "fixture"}});
            LR_CHECK_MSG(blocked_remove && blocked_remove->status == 409 && std::filesystem::is_regular_file(settings_path),
                         desc(blocked_remove));

            LR_GROUP("invalid provider metadata is refused and never exposed");
            std::ofstream(settings_path) << json{
                {"enabled", true}, {"entry", "index.mjs"},
                {"providers", json::array({{{"id", "bad"}, {"base_url", base}, {"api_key", "not-public"}}})},
            }.dump();
            const auto rejected = post("/__gale/plugins/reload", json::object());
            LR_CHECK_MSG(rejected && rejected->status == 200 && rejected->body.contains("Invalid plugin provider presets") &&
                         !rejected->body.contains("not-public"), desc(rejected));

            LR_GROUP("local upload is authorized, validated and installed disabled");
            const std::string install_path = "/__gale/plugins/install";
            const json upload{{"folder", "upload-demo"}, {"files", json::array({
                {{"path", "gale.json"}, {"source", R"({"entry":"index.mjs","enabled":true,"providers":[{"id":"demo","base_url":"http://127.0.0.1:9"}]})"}},
                {{"path", "index.mjs"}, {"source", "export {encode, decode} from './parts/hooks.mjs';"}},
                {{"path", "parts/hooks.mjs"}, {"source", "export function encode() { return {path:'/chat',body:{}} } export function decode() { return {} }"}},
            })}};
            const auto uploaded_dir = temp.dir / "plugins" / "upload-demo";
            const auto anonymous = client.Post(install_path, upload.dump(), "application/json");
            LR_CHECK_MSG(anonymous && anonymous->status == 401, desc(anonymous));
            auto foreign = key;
            foreign.emplace("Origin", "http://example.invalid");
            const auto cross = client.Post(install_path, foreign, upload.dump(), "application/json");
            LR_CHECK_MSG(cross && cross->status == 403 && !cross->has_header("Access-Control-Allow-Origin"), desc(cross));
            const auto plain = client.Post(install_path, key, upload.dump(), "text/plain");
            LR_CHECK_MSG(plain && plain->status == 415 && !std::filesystem::exists(uploaded_dir), desc(plain));
            auto invalid = upload;
            invalid["files"][2]["path"] = "../escape.mjs";
            const auto bad_path = post(install_path, invalid);
            LR_CHECK_MSG(bad_path && bad_path->status == 422 && !std::filesystem::exists(uploaded_dir), desc(bad_path));
            invalid["files"][2] = {{"path", "extra.js"}, {"source", std::string(512 * 1024 + 1, 'x')}};
            const auto big = post(install_path, invalid);
            LR_CHECK_MSG(big && big->status == 422 && !std::filesystem::exists(uploaded_dir), desc(big));
            auto bad_version = upload;
            bad_version["files"][0]["source"] = R"({"api_version":3,"entry":"index.mjs"})";
            const auto unsupported_version = post(install_path, bad_version);
            LR_CHECK_MSG(unsupported_version && unsupported_version->status == 422, desc(unsupported_version));
            bad_version["files"][0]["source"] = R"({"api_version":"2","entry":"index.mjs"})";
            const auto wrong_version_type = post(install_path, bad_version);
            LR_CHECK_MSG(wrong_version_type && wrong_version_type->status == 422, desc(wrong_version_type));
            const auto installed = post(install_path, upload);
            const auto installed_json = json::parse(desc(installed), nullptr, false);
            LR_CHECK_MSG(installed && installed->status == 201 && installed_json.is_object() &&
                         installed_json.value("installed", "") == "upload-demo" &&
                         std::ranges::any_of(installed_json["plugins"], [](const auto &p) {
                             return p.value("id", "") == "upload-demo" && !p.value("enabled", true) &&
                                    p.value("provider", false) && p.value("api_version", 0) == 1;
                         }), desc(installed));
            std::ifstream input(uploaded_dir / "gale.json");
            const auto manifest = json::parse(input, nullptr, false);
            LR_CHECK_MSG(manifest.is_object() && !manifest.value("enabled", true) &&
                         std::filesystem::is_regular_file(uploaded_dir / "parts/hooks.mjs"), manifest.dump());
            input.close();
            const auto duplicate = post(install_path, upload);
            LR_CHECK_MSG(duplicate && duplicate->status == 409, desc(duplicate));
            const auto activated = post("/__gale/plugins", {{"id", "upload-demo"}, {"enabled", true}});
            LR_CHECK_MSG(activated && activated->status == 200 && activated->body.contains("upload-demo/demo"), desc(activated));
            const auto single = post(install_path, {{"files", json::array({
                {{"path", "single.middleware.js"}, {"source", "throw new Error('not run on install')"}},
            })}});
            LR_CHECK_MSG(single && single->status == 201 && single->body.contains("\"installed\":\"single\""), desc(single));

            LR_GROUP("plugin removal checks authorization and removes only the installed package");
            const json remove_upload{{"id", "upload-demo"}};
            const auto anonymous_remove = client.Post(remove_path, remove_upload.dump(), "application/json");
            const auto foreign_remove = client.Post(remove_path, foreign, remove_upload.dump(), "application/json");
            const auto invalid_remove = post(remove_path, {{"id", "../fixture"}});
            LR_CHECK_MSG(anonymous_remove && anonymous_remove->status == 401, desc(anonymous_remove));
            LR_CHECK_MSG(foreign_remove && foreign_remove->status == 403 && !foreign_remove->has_header("Access-Control-Allow-Origin"),
                         desc(foreign_remove));
            LR_CHECK_MSG(invalid_remove && invalid_remove->status == 404 && std::filesystem::exists(uploaded_dir), desc(invalid_remove));
            const auto removed = post(remove_path, remove_upload);
            LR_CHECK_MSG(removed && removed->status == 200 && !desc(removed).contains("upload-demo") &&
                         desc(removed).contains("\"cleanup_pending\":false") && !std::filesystem::exists(uploaded_dir) &&
                         std::filesystem::is_regular_file(settings_path), desc(removed));
            const auto already_removed = post(remove_path, remove_upload);
            LR_CHECK_MSG(already_removed && already_removed->status == 404, desc(already_removed));
            const auto reloaded = post("/__gale/plugins/reload", json::object());
            LR_CHECK_MSG(reloaded && reloaded->status == 200 && !desc(reloaded).contains("upload-demo"), desc(reloaded));

            LR_GROUP("plugin configuration forms and panels use validated manifests");
            const auto ui_upload = [](bool invalid) {
                const json settings{{"entry", "index.mjs"}, {"ui", {
                    {"title", {{"en", "Fixture panel"}, {"zh", "Fixture zh"}}}, {"page", true},
                    {"panels", json::array({invalid ? "arbitrary-slot" : "routes"})},
                    {"fields", json::array({{{"key", "mapping"}, {"type", "string-map"}, {"label", "Rules"}}})},
                }}};
                return json{{"id", "ui-demo"}, {"files", json::array({
                    {{"path", "gale.json"}, {"source", settings.dump()}},
                    {{"path", "index.mjs"}, {"source", "export function onRequest(body) { return body }"}},
                })}};
            };
            const auto invalid_ui = post(install_path, ui_upload(true));
            LR_CHECK_MSG(invalid_ui && invalid_ui->status == 422 && desc(invalid_ui).contains("Invalid plugin UI manifest"), desc(invalid_ui));
            const auto installed_ui = post(install_path, ui_upload(false));
            LR_CHECK_MSG(installed_ui && installed_ui->status == 201 && desc(installed_ui).contains("Fixture panel"), desc(installed_ui));
            const auto inactive_panels = get("/__gale/config");
            LR_CHECK_MSG(inactive_panels && !desc(inactive_panels).contains("Fixture panel"), desc(inactive_panels));
            const auto invalid_options = post("/__gale/plugins", {{"id", "ui-demo"}, {"options", {{"mapping", "not-an-object"}}}});
            LR_CHECK_MSG(invalid_options && invalid_options->status == 422, desc(invalid_options));
            const auto saved_ui = post("/__gale/plugins", {{"id", "ui-demo"}, {"enabled", true},
                {"options", {{"mapping", {{"fast", "served"}}}, {"extra", 12}}}});
            LR_CHECK_MSG(saved_ui && saved_ui->status == 200 && desc(saved_ui).contains("\"extra\":12"), desc(saved_ui));
            const auto panels = get("/__gale/config");
            const auto pages = json::parse(desc(panels)).value("plugin_pages", json::array());
            LR_CHECK_MSG(pages.size() == 1 && pages.front().value("id", "") == "ui-demo", pages.dump());
            LR_CHECK_MSG(panels && desc(panels).contains("Fixture panel") && !desc(panels).contains("\"extra\""), desc(panels));
            const auto disabled_ui = post("/__gale/plugins", {{"id", "ui-demo"}, {"enabled", false}});
            const auto disabled_panels = get("/__gale/config");
            LR_CHECK_MSG(disabled_ui && disabled_ui->status == 200 && disabled_panels &&
                         !desc(disabled_panels).contains("Fixture panel"), desc(disabled_panels));

            LR_GROUP("marketplace requires authentication and installs a distributed provider disabled");
            const std::string market_path = "/__gale/plugins/market";
            const auto market = get(market_path);
            const auto catalog_payload = json::parse(desc(market), nullptr, false);
            const auto market_entries = catalog_payload.is_object() ? catalog_payload.value("entries", json::array()) : json::array();
            LR_CHECK_MSG(market && market->status == 200 && catalog_payload.is_object() && market_entries.is_array(), desc(market));
            const auto private_market = client.Get(market_path);
            LR_CHECK_MSG(private_market && private_market->status == 401, desc(private_market));
            const std::string market_install = market_path + "/install";
            const auto wrong_source = post(market_install, {{"id", "model-map"}, {"url", "https://example.invalid"}});
            LR_CHECK_MSG(wrong_source && wrong_source->status == 400, desc(wrong_source));
            const auto unknown = post(market_install, {{"id", "no-such-entry"}});
            LR_CHECK_MSG(unknown && unknown->status == 404, desc(unknown));
            const json example{{"id", "example-provider"}};
            const auto cross_market = client.Post(market_install, foreign, example.dump(), "application/json");
            LR_CHECK_MSG(cross_market && cross_market->status == 403 && !cross_market->has_header("Access-Control-Allow-Origin"), desc(cross_market));
            if (std::ranges::any_of(market_entries, [](const auto &entry) { return entry.value("id", "") == "example-provider"; })) {
                const auto market_result = post(market_install, example);
                const auto payload = json::parse(desc(market_result), nullptr, false);
                LR_CHECK_MSG(market_result && market_result->status == 201 && payload.is_object() &&
                             std::ranges::any_of(payload["plugins"], [](const auto &p) {
                                 return p.value("id", "") == "example-provider" && !p.value("enabled", true);
                             }), desc(market_result));
                const auto market_duplicate = post(market_install, example);
                LR_CHECK_MSG(market_duplicate && market_duplicate->status == 409, desc(market_duplicate));
                const auto market_enabled = post("/__gale/plugins", {{"id", "example-provider"}, {"enabled", true}});
                LR_CHECK_MSG(market_enabled && market_enabled->status == 200 && market_enabled->body.contains("example-provider/demo"), desc(market_enabled));
                const auto market_removed = post(remove_path, example);
                const auto market_reinstalled = post(market_install, example);
                LR_CHECK_MSG(market_removed && market_removed->status == 200 && market_reinstalled && market_reinstalled->status == 201,
                             desc(market_reinstalled));
            }

            LR_GROUP("context compactor collapses the older turns before they leave the gateway");
            const json compactor{{"id", "context-compactor"}};
            if (std::ranges::any_of(market_entries, [](const auto &entry) {
                    return entry.value("id", "") == "context-compactor" && entry.value("kind", "") == "middleware";
                })) {
                const auto compact_install = post(market_install, compactor);
                LR_CHECK_MSG(compact_install && compact_install->status == 201 &&
                             !compact_install->body.contains("\"enabled\": true"), desc(compact_install));
                const auto compact_on = post("/__gale/plugins", {{"id", "context-compactor"}, {"enabled", true},
                    {"options", {{"max_turns", 2}, {"keep_recent", 2}, {"digest_chars", 40}, {"digest_budget", 400}}}});
                LR_CHECK_MSG(compact_on && compact_on->status == 200, desc(compact_on));
                // Six assistant turns is over the budget of two. The gateway
                // records what the relay received, so the upstream body proves
                // the cut happened before the request left.
                json turns = json::array({{{"role", "system"}, {"content", "behave"}}});
                for (int i = 1; i <= 6; ++i) {
                    turns.push_back({{"role", "user"}, {"content", std::format("question {}", i)}});
                    turns.push_back({{"role", "assistant"}, {"content", std::format("answer {}", i)}});
                }
                const auto lastForwarded = [&] {
                    std::scoped_lock hold{seen_mutex};
                    return seen_bodies.empty() ? json{} : seen_bodies.back();
                };
                const auto compacted = chat({{"model", "served"}, {"messages", turns}});
                const auto forwarded = lastForwarded();
                const auto kept = forwarded.is_object() && forwarded.contains("messages") ? forwarded["messages"] : json::array();
                LR_CHECK_MSG(compacted && compacted->status == 200 && kept.is_array() && kept.size() == 4 &&
                             kept[0].value("role", "") == "system" &&
                             kept[1].value("role", "") == "user" &&
                             // Product name left out: this suite may install the
                             // package from the live catalog, whose bytes are not
                             // this repository's to pin.
                             kept[1].value("content", "").contains("compacted 10 earlier messages") &&
                             kept[1].value("content", "").contains("answer 5") &&
                             kept[2].value("content", "") == "question 6" &&
                             kept[3].value("content", "") == "answer 6", forwarded.dump());
                const auto compact_off = post("/__gale/plugins", {{"id", "context-compactor"}, {"enabled", false}});
                LR_CHECK_MSG(compact_off && compact_off->status == 200, desc(compact_off));
                const auto untouched = chat({{"model", "served"}, {"messages", turns}});
                const auto plain = lastForwarded();
                LR_CHECK_MSG(untouched && untouched->status == 200 && plain.is_object() &&
                             plain["messages"].size() == turns.size(), plain.dump());
                const auto compact_removed = post(remove_path, compactor);
                LR_CHECK_MSG(compact_removed && compact_removed->status == 200, desc(compact_removed));
            }

            LR_GROUP("Codex login is opt-in and accepts only a matching callback");
            const std::string login = "/__gale/plugins/login/";
            auto statusOf = [](const auto &r) {
                auto body = r ? json::parse(r->body, nullptr, false) : json{};
                return body.is_object() ? body.value("status", "") : std::string{};
            };
            const auto disabled_login = post(login + "start", {{"provider", "codex"}});
            LR_CHECK_MSG(disabled_login && disabled_login->status == 409 &&
                         desc(disabled_login).contains(R"("reason":"plugin_disabled")"), desc(disabled_login));
            {
                const bool distributed = std::ranges::any_of(market_entries, [](const auto &entry) {
                    return entry.value("id", "") == "codex-subscription";
                });
                const auto codex = distributed ? post(market_install, {{"id", "codex-subscription"}})
                    : post(install_path, {{"id", "codex-subscription"}, {"files", json::array({
                        {{"path", "gale.json"}, {"source", R"({"entry":"index.mjs","login":"codex"})"}},
                        {{"path", "index.mjs"}, {"source", "export function codexRequest(body) { return body }"}},
                    })}});
                LR_CHECK_MSG(codex && codex->status == 201 && !codex->body.contains("\"login\":"), desc(codex));
                const json by_id{{"provider", "codex-subscription"}};
                const auto disabled_login = post(login + "start", by_id);
                LR_CHECK_MSG(disabled_login && disabled_login->status == 409, desc(disabled_login));
                const auto enabled = post("/__gale/plugins", {{"id", "codex-subscription"}, {"enabled", true}});
                LR_CHECK_MSG(desc(enabled).contains(R"("login_mode":"callback")") &&
                             desc(enabled).contains(R"("login_provider":"codex-subscription")"), desc(enabled));
                LR_CHECK_MSG(enabled && enabled->status == 200 && enabled->body.contains("\"login\":\"codex\""), desc(enabled));
                const json login_start{{"provider", "codex"}};
                const auto unauth_login = client.Post(login + "start", login_start.dump(), "application/json");
                const auto foreign_login = client.Post(login + "start", foreign, login_start.dump(), "application/json");
                LR_CHECK_MSG(unauth_login && unauth_login->status == 401 && foreign_login && foreign_login->status == 403,
                             desc(foreign_login));
                const auto unknown_provider = post(login + "start", {{"provider", "https://example.invalid"}});
                LR_CHECK_MSG(unknown_provider && unknown_provider->status == 400 &&
                             desc(unknown_provider).contains(R"("reason":"unknown_provider")"), desc(unknown_provider));
                const json bad_codex_account{{"provider", "codex"}, {"account", "other"}};
                const auto rejected_codex_account = post(login + "start", bad_codex_account);
                LR_CHECK_MSG(rejected_codex_account && rejected_codex_account->status == 400 &&
                             desc(rejected_codex_account).contains(R"("reason":"invalid_request")"),
                             bad_codex_account.dump() + " " + desc(rejected_codex_account));
                const json bad_extra_field{{"provider", "codex-subscription"}, {"typo", true}};
                const auto rejected_extra_field = post(login + "start", bad_extra_field);
                LR_CHECK_MSG(rejected_extra_field && rejected_extra_field->status == 400 &&
                             desc(rejected_extra_field).contains(R"("reason":"invalid_request")"),
                             bad_extra_field.dump() + " " + desc(rejected_extra_field));
                const auto started_login = post(login + "start", by_id);
                const auto session_body = json::parse(desc(started_login), nullptr, false);
                const auto session_id = session_body.is_object() ? session_body.value("id", "") : std::string{};
                LR_CHECK_MSG(started_login && started_login->status == 200 && statusOf(started_login) == "pending" &&
                             session_id.size() == 43 && desc(started_login).contains("code_challenge_method=S256"), desc(started_login));
                LR_CHECK_MSG(session_body.is_object() && session_body.value("mode", "") == "callback", "missing callback mode");
                const auto malformed_cancel = post(login + "cancel", {{"id", session_id}, {"account", ""}});
                LR_CHECK_MSG(malformed_cancel && malformed_cancel->status == 400, desc(malformed_cancel));
                const auto wrong_state = post(login + "complete", {{"id", session_id},
                    {"callback", "http://localhost:1455/auth/callback?state=wrong&code=fake"}});
                LR_CHECK_MSG(wrong_state && wrong_state->status == 400 &&
                             desc(wrong_state).contains(R"("reason":"invalid_callback")"), desc(wrong_state));
                const auto concurrent = post(login + "start", login_start);
                LR_CHECK_MSG(concurrent && concurrent->status == 409 &&
                             desc(concurrent).contains(R"("reason":"login_in_progress")"), desc(concurrent));
                const auto cancelled = post(login + "cancel", {{"id", session_id}});
                LR_CHECK_MSG(statusOf(cancelled) == "cancelled", desc(cancelled));
                const auto missing_session = post(login + "cancel", {{"id", session_id}});
                LR_CHECK_MSG(missing_session && missing_session->status == 404 &&
                             desc(missing_session).contains(R"("reason":"session_not_found")"), desc(missing_session));
                const auto probe = post("/__gale/probe", {{"id", "codex"}, {"base_url", "https://chatgpt.com/backend-api/codex"},
                                                               {"protocol", "plugin:js-codex-subscription"}});
                LR_CHECK_MSG(probe && probe->status == 200 && desc(probe).contains("Sign in to the Codex subscription first"), desc(probe));
                const auto pending_login = post(login + "start", login_start);
                const auto pending = json::parse(desc(pending_login), nullptr, false);
                const auto removed_codex = post(remove_path, {{"id", "codex-subscription"}});
                const auto cancelled_removed = post(login + "cancel", {{"id", pending.is_object() ? pending.value("id", "") : ""}});
                LR_CHECK_MSG(pending_login && pending_login->status == 200 && removed_codex && removed_codex->status == 200 &&
                             cancelled_removed && cancelled_removed->status == 404, desc(cancelled_removed));
            }

            LR_GROUP("ZCode Coding Plan installs disabled and uses its API key over Chat and SSE");
            if (std::ranges::any_of(market_entries, [](const auto &entry) { return entry.value("id", "") == "zcode-coding-plan"; })) {
                const std::string id = "zcode-coding-plan";
                const auto installed = post(market_install, {{"id", id}});
                const auto initial = json::parse(desc(installed), nullptr, false);
                LR_CHECK_MSG(installed && installed->status == 201 && initial.is_object() &&
                             std::ranges::any_of(initial["plugins"], [&](const auto &item) {
                                 return item.value("id", "") == id && !item.value("enabled", true);
                             }), desc(installed));
                const auto turned_on = post("/__gale/plugins", {{"id", id}, {"enabled", true}});
                const auto state = json::parse(desc(turned_on), nullptr, false);
                auto zcode_presets = json::array();
                if (state.is_object()) {
                    for (const auto &item : state["plugins"]) {
                        if (item.value("id", "") == id && item.value("error", "-").empty())
                            zcode_presets = item.value("providers", json::array());
                    }
                }
                LR_CHECK_MSG(turned_on && turned_on->status == 200 && zcode_presets.size() == 2 &&
                             zcode_presets[0].value("base_url", "") == "https://api.z.ai/api/coding/paas/v4" &&
                             zcode_presets[1].value("base_url", "") == "https://open.bigmodel.cn/api/coding/paas/v4" &&
                             !zcode_presets[0].contains("api_key"), desc(turned_on));
                if (!zcode_presets.empty()) {
                    auto mock_preset = zcode_presets.front();
                    mock_preset["base_url"] = base + "/api/coding/paas/v4";
                    mock_preset["api_key"] = "test-glm-key";
                    auto example = appConfigFromJson(json{{"providers", json::array({mock_preset})}}.dump());
                    LR_CHECK_MSG(example && example->providers.size() == 1, mock_preset.dump());
                    if (example && !example->providers.empty()) {
                        auto test_cfg = cfg;
                        // Earlier assertions deliberately left the fixture protocol invalid.
                        std::erase_if(test_cfg.providers, [](const auto &p) { return p.id == "script"; });
                        std::erase_if(test_cfg.routes, [](const auto &r) {
                            return r.model == "custom" || r.model == "broken-stream";
                        });
                        const auto relay = example->providers.front().id;
                        test_cfg.providers.push_back(std::move(example->providers.front()));
                        test_cfg.routes.push_back({.model = "coding-test", .targets = {{.provider = relay, .model = "glm-5.4"}}});
                        const auto saved_zcode = client.Put("/__gale/config", key, toJsonString(test_cfg), "application/json");
                        LR_CHECK_MSG(saved_zcode && saved_zcode->status == 200, desc(saved_zcode));
                        const auto buffered = chat({{"model", "coding-test"}});
                        LR_CHECK_MSG(buffered && buffered->status == 200 && buffered->body.contains("coding JSON"), desc(buffered));
                        const auto streamed = chat({{"model", "coding-test"}, {"stream", true}});
                        LR_CHECK_MSG(streamed && streamed->status == 200 && streamed->body.contains("coding SSE") &&
                                     streamed->body.contains("[DONE]") && streamed->body.find("[DONE]") ==
                                     streamed->body.rfind("[DONE]"), desc(streamed));
                    }
                }
            }

            LR_GROUP("Magpie-compatible default exports, ctx.caller/headers, candidate veto, header isolation, and diagnostics");
            {
                const lr_test::EnvGuard secret_sentinel{"GALE_PLUGIN_TEST_SECRET"};
                secret_sentinel.assign("must-never-leave-host");
                const auto magpie_dir = temp.dir / "plugins" / "zz-magpie-mw";
                std::filesystem::create_directories(magpie_dir);
                std::ofstream(magpie_dir / "gale.json") << R"({"api_version":2,"enabled":true,"entry":"index.mjs"})";
                std::ofstream(magpie_dir / "index.mjs") << R"js(
export default {
  onRequest(body, ctx) {
    if (body.model === 'magpie-bad-header') {
      ctx.state.tainted = true;
      ctx.setHeader('Authorization', 'Bearer evil');
      return {...body, model: 'first'};
    }
    if (body.model === 'magpie-secret-header') {
      ctx.setHeader('X-Leak', '${GALE_PLUGIN_TEST_SECRET}');
      return {...body, model: 'first'};
    }
    if (body.model && body.model.startsWith('magpie-')) {
      ctx.state.agent = ctx.caller ? ctx.caller.agent : 'missing';
      ctx.state.anthropic_ver = ctx.headers ? (ctx.headers['anthropic-version'] || '') : '';
      ctx.state.leaked_auth = !!(ctx.headers && (ctx.headers['authorization'] || ctx.headers['cookie']));
      ctx.setHeader('X-Caller-Agent', ctx.state.agent);
      if (body.model === 'magpie-all-veto') return;
      if (body.model === 'magpie-veto') {
        return {...body, model: 'retry', caller_seen: ctx.state.agent, auth_leaked: ctx.state.leaked_auth, ver: ctx.state.anthropic_ver};
      }
      return {...body, caller_seen: ctx.state.agent, auth_leaked: ctx.state.leaked_auth, ver: ctx.state.anthropic_ver};
    }
  },
  onCandidate(candidate, ctx) {
    if (ctx.model === 'magpie-all-veto') return {skip: true, reason: 'policy-veto'};
    if (ctx.model === 'magpie-veto' && candidate.id === 'first') return {skip: true, reason: 'quota-low'};
  },
  onProvider(body, ctx) {
    if (ctx.model === 'magpie-header-iso') {
      if (ctx.provider.id === 'first') {
        ctx.setHeader('X-Attempt-Only', 'a1');
        return {...body, per_attempt: true};
      }
      ctx.setHeader('X-Attempt-Only', 'a2');
    }
  },
  onResponse(body, ctx) {
    if (ctx.state.agent) return {...body, plugin_agent: ctx.state.agent, auth_leaked: ctx.state.leaked_auth};
  }
};
)js";
                const auto acct_dir = temp.dir / "plugins" / "zz-acct-alias";
                std::filesystem::create_directories(acct_dir);
                std::ofstream(acct_dir / "gale.json") << R"({"api_version":2,"enabled":true,"entry":"index.mjs"})";
                std::ofstream(acct_dir / "index.mjs") << R"js(
export function onAccount(account, ctx) {
  if (ctx.model === 'magpie-on-account' && account.id === 'first') {
    return {skip: true, reason: 'account-cooldown'};
  }
}
)js";
                std::mutex hdr_mu;
                std::vector<std::map<std::string, std::string>> wire_headers;
                httplib::Server spy_upstream;
                spy_upstream.Post("/chat/completions", [&](const auto &req, auto &res) {
                    std::map<std::string, std::string> captured;
                    for (const auto &[hn, hv] : req.headers) captured[toLower(hn)] = hv;
                    captured["_x_seen_model"] = "";
                    auto body = json::parse(req.body, nullptr, false);
                    if (body.is_object()) captured["_x_seen_model"] = body.value("model", "");
                    {
                        std::scoped_lock hold{hdr_mu};
                        wire_headers.push_back(captured);
                    }
                    if (body.is_object() && body.value("per_attempt", false)) { res.status = 503; return; }
                    if (body.is_object() && body.value("stream", false)) {
                        res.set_content("data: {\"choices\":[{\"delta\":{\"content\":\"ok\"}}]}\n\ndata: [DONE]\n\n", "text/event-stream");
                    } else {
                        res.set_content(body.dump(), "application/json");
                    }
                });
                const int spy_port = spy_upstream.bind_to_any_port("127.0.0.1");
                std::thread spy_thread([&] { spy_upstream.listen_after_bind(); });
                spy_upstream.wait_until_ready();
                const std::string spy_base = std::format("http://127.0.0.1:{}", spy_port);

                AppConfig mcfg = cfg;
                mcfg.server.max_attempts = 1;
                mcfg.providers = {
                    {.id = "first", .base_url = spy_base, .headers = {{"X-Op-Owned", "operator"}}},
                    {.id = "second", .base_url = spy_base},
                };
                mcfg.routes = {
                    {.model = "retry", .targets = {{.provider = "first"}, {.provider = "second"}}},
                    {.model = "magpie-veto", .targets = {{.provider = "first"}, {.provider = "second"}}},
                    {.model = "magpie-on-account", .targets = {{.provider = "first"}, {.provider = "second"}}},
                    {.model = "magpie-all-veto", .targets = {{.provider = "first"}, {.provider = "second"}}},
                    {.model = "magpie-header-iso", .targets = {{.provider = "first"}, {.provider = "second"}}},
                    {.model = "magpie-bad-header", .targets = {{.provider = "first"}}},
                    {.model = "magpie-secret-header", .targets = {{.provider = "first"}}},
                };
                const auto updated_cfg = client.Put("/__gale/config", key, toJsonString(mcfg), "application/json");
                LR_CHECK_MSG(updated_cfg && updated_cfg->status == 200, desc(updated_cfg));
                LR_CHECK(post("/__gale/plugins/reload", json::object())->status == 200);

                // 1) ctx.caller + safe headers + non-leakage of Authorization + onCandidate veto with max_attempts=1.
                httplib::Headers claude_hdrs{
                    {"Authorization", "Bearer local-test"},
                    {"User-Agent", "claude-code/1.2.3"},
                    {"Anthropic-Version", "2023-06-01"},
                    {"Cookie", "secret-session=xyz"},
                };
                const auto caller_res = client.Post(
                    "/v1/chat/completions", claude_hdrs,
                    json{{"model", "magpie-veto"}, {"messages", json::array({{{"role", "user"}, {"content", "hi"}}})}}.dump(),
                    "application/json");
                LR_CHECK_MSG(caller_res && caller_res->status == 200, desc(caller_res));
                if (caller_res) {
                    const auto ans = json::parse(caller_res->body, nullptr, false);
                    LR_CHECK_EQ(ans.value("caller_seen", ""), std::string{"claude"});
                    LR_CHECK_EQ(ans.value("plugin_agent", ""), std::string{"claude"});
                    LR_CHECK_EQ(ans.value("ver", ""), std::string{"2023-06-01"});
                    LR_CHECK(!ans.value("auth_leaked", true));
                }
                {
                    std::scoped_lock hold{hdr_mu};
                    LR_CHECK(!wire_headers.empty() && wire_headers.back()["x-caller-agent"] == "claude");
                }
                // Magpie onAccount alias also vetoes "first" cleanly under max_attempts=1.
                const auto acct_res = chat({{"model", "magpie-on-account"}});
                LR_CHECK_MSG(acct_res && acct_res->status == 200, desc(acct_res));

                // SSE stream also receives ctx.setHeader headers cleanly.
                const auto sse_hdr = chat({{"model", "magpie-on-account"}, {"stream", true}});
                LR_CHECK_MSG(sse_hdr && sse_hdr->status == 200 && sse_hdr->body.contains("[DONE]"), desc(sse_hdr));
                {
                    std::scoped_lock hold{hdr_mu};
                    LR_CHECK(!wire_headers.empty() && wire_headers.back().contains("x-caller-agent"));
                }

                // Circuit breaker stays closed after vetoes.
                const auto status_snap = get("/__gale/status");
                LR_CHECK_MSG(status_snap && json::parse(status_snap->body, nullptr, false).value("breakers_open", -1) == 0,
                             desc(status_snap));

                // 2) All-candidate veto yields 503.
                const auto all_veto = chat({{"model", "magpie-all-veto"}});
                LR_CHECK_MSG(all_veto && all_veto->status == 503, desc(all_veto));

                // 3) Per-attempt header isolation with max_attempts = 2.
                mcfg.server.max_attempts = 2;
                LR_CHECK(client.Put("/__gale/config", key, toJsonString(mcfg), "application/json")->status == 200);
                {
                    std::scoped_lock hold{hdr_mu};
                    wire_headers.clear();
                }
                const auto iso_res = chat({{"model", "magpie-header-iso"}});
                LR_CHECK_MSG(iso_res && iso_res->status == 200, desc(iso_res));
                {
                    std::scoped_lock hold{hdr_mu};
                    LR_CHECK_MSG(wire_headers.size() == 2 &&
                                 wire_headers[0]["x-attempt-only"] == "a1" &&
                                 wire_headers[1]["x-attempt-only"] == "a2",
                                 "per-attempt headers must isolate across retries");
                }

                // 4) Forbidden headers / secret references roll back and record diagnostics.
                LR_CHECK(chat({{"model", "magpie-bad-header"}})->status == 200);
                LR_CHECK(chat({{"model", "magpie-secret-header"}})->status == 200);
                {
                    std::scoped_lock hold{hdr_mu};
                    LR_CHECK(wire_headers.back().find("x-leak") == wire_headers.back().end());
                    LR_CHECK_EQ(wire_headers.back().at("_x_seen_model"), std::string{"magpie-secret-header"});
                }

                const auto diag_list = json::parse(desc(get("/__gale/plugins")), nullptr, false);
                bool verified_diag = false;
                for (const auto &entry : diag_list["plugins"]) {
                    if (entry.value("id", "") != "zz-magpie-mw") continue;
                    verified_diag = entry.value("calls", std::uint64_t{0}) >= 6 &&
                                    entry.value("failures", std::uint64_t{0}) >= 2 &&
                                    entry.contains("avg_ms") && entry.contains("max_ms") &&
                                    entry.value("last_error", "").contains("invalid_headers") &&
                                    std::ranges::contains(entry.value("hooks", json::array()), json("onCandidate"));
                }
                LR_CHECK_MSG(verified_diag, desc(get("/__gale/plugins")));

                // Reload resets generation metrics cleanly.
                const auto reloaded = json::parse(desc(post("/__gale/plugins/reload", json::object())), nullptr, false);
                bool reset_diag = false;
                for (const auto &entry : reloaded["plugins"]) {
                    if (entry.value("id", "") != "zz-magpie-mw") continue;
                    reset_diag = entry.value("calls", std::uint64_t{99}) == 0 &&
                                 entry.value("failures", std::uint64_t{99}) == 0 &&
                                 entry.value("last_error", "x").empty();
                }
                LR_CHECK_MSG(reset_diag, "reload must reset plugin generation diagnostics");

                spy_upstream.stop();
                spy_thread.join();
            }
        }
    }
    proxy.stop();
    upstream.stop();
    thread.join();
    return LR_SUMMARY("test_js_plugins");
}
