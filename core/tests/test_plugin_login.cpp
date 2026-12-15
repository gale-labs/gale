module;

#include "../src/lr_http.h"
#include "lr_test_check.h"
#include <openssl/sha.h>

module gale.core;
import std;
import nlohmann.json;

#include "../src/lr_plugin_login.h"

using namespace gale;
using namespace gale::detail;
using json = nlohmann::json;

namespace {
int exchanges = 0;
httplib::Params last_form;
std::string exchange_url;
int oauth_exchanges = 0;
std::string jwt(std::string_view account) {
    auto payload = httplib::detail::base64_encode(json{{"https://api.openai.com/auth", {{"chatgpt_account_id", account}}}}.dump());
    std::ranges::replace(payload, '+', '-');
    std::ranges::replace(payload, '/', '_');
    while (payload.ends_with('=')) payload.pop_back();
    return "e30." + payload + ".fixture";
}

std::expected<json, std::string> mockExchange(std::string_view form) {
    ++exchanges;
    last_form.clear();
    httplib::detail::parse_query_text(form.data(), form.size(), last_form);
    if (exchanges == 1) return json{{"access_token", jwt("test-account")}, {"refresh_token", "test-refresh"}, {"expires_in", 1}};
    return json{{"access_token", jwt("test-account")}, {"refresh_token", "rotated-refresh"}, {"expires_in", 3600}};
}

std::string param(const httplib::Params &params, std::string_view key) {
    const auto it = params.find(std::string{key});
    return it == params.end() ? std::string{} : it->second;
}

std::expected<json, std::string> mockOAuth(std::string_view url, std::string_view form) {
    exchange_url = url;
    last_form.clear();
    httplib::detail::parse_query_text(form.data(), form.size(), last_form);
    if (++oauth_exchanges == 1) return json{{"token_type", "Bearer"}, {"access_token", "first"},
        {"refresh_token", "refresh"}, {"expires_in", 1}};
    return json{{"token_type", "bearer"}, {"access_token", "second"}, {"expires_in", 3600}};
}
} // namespace

namespace {
int multi_tokens = 0;
std::expected<json, std::string> multiPoll(std::string_view url, std::string_view state) {
    if (url == "https://auth.example.test/start" && state.empty())
        return json{{"state", "multi-state"}, {"authUrl", "https://auth.example.test/signin"}};
    if (url != "https://auth.example.test/token" || state != "multi-state")
        return std::unexpected("wrong poll request");
    return json{{"accessToken", "token-" + std::to_string(++multi_tokens)},
                {"refreshToken", "refresh-" + std::to_string(multi_tokens)}, {"expiresIn", 3600}};
}
std::expected<json, std::string> noHeaderRefresh(std::string_view, std::string_view,
    const std::vector<std::pair<std::string, std::string>> &) {
    return std::unexpected("no header refresh in this fixture");
}
} // namespace

int main() {
    LR_GROUP("authorization code, state, PKCE, refresh and origin restrictions");
    PluginLogins login(mockExchange);
    LR_CHECK_EQ(login.status(""), "signed_out");
    ProviderConfig configured{.base_url = std::string{kCodexBase}, .protocol = "plugin:js-codex-subscription"};
    LR_CHECK_MSG(!login.transport(configured), "transport before login");
    const auto start = login.start("codex");
    LR_CHECK_MSG(start.has_value(), start ? start->dump() : start.error());
    if (!start) return LR_SUMMARY("test_plugin_login");
    const auto id = start->value("id", ""), url = start->value("url", "");
    LR_CHECK_EQ(login.status(""), "pending");
    LR_CHECK_EQ(login.status("other"), "signed_out");
    httplib::Params authorization;
    if (const auto q = url.find('?'); q != std::string::npos) {
        httplib::detail::parse_query_text(url.data() + q + 1, url.size() - q - 1, authorization);
    }
    const auto state = param(authorization, "state");
    LR_CHECK_MSG(url.starts_with("https://auth.openai.com/oauth/authorize?") && state.size() == 43 && state != id &&
                 param(authorization, "redirect_uri") == kCodexRedirect && param(authorization, "code_challenge_method") == "S256", url);
    LR_CHECK_MSG(!login.start("codex"), "second simultaneous login accepted");
    const auto callback = std::string{kCodexRedirect} + "?state=" + state + "&code=test%2Bcode";
    LR_CHECK_MSG(!login.complete(id, "https://example.invalid/" + callback), "wrong callback origin accepted");
    LR_CHECK_MSG(!login.complete(id, callback + "&state=duplicate"), "duplicate state accepted");
    LR_CHECK_MSG(!login.complete("wrong", callback) && exchanges == 0, "unrecognized session reached exchange");
    const auto completed = login.complete(id, callback);
    LR_CHECK_EQ(login.status(""), "connected");
    LR_CHECK_MSG(completed && *completed == json({{"status", "connected"}}), completed ? completed->dump() : completed.error());
    const auto verifier = param(last_form, "code_verifier");
    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
    SHA256(reinterpret_cast<const unsigned char *>(verifier.data()), verifier.size(), digest.data());
    auto challenge = httplib::detail::base64_encode(std::string{reinterpret_cast<const char *>(digest.data()), digest.size()});
    std::ranges::replace(challenge, '+', '-');
    std::ranges::replace(challenge, '/', '_');
    challenge.pop_back();
    LR_CHECK_MSG(verifier.size() == 43 && challenge == param(authorization, "code_challenge") &&
                 param(last_form, "code") == "test+code" && param(last_form, "grant_type") == "authorization_code",
                 "authorization form does not match PKCE challenge");
    LR_CHECK_MSG(!login.complete(id, callback) && exchanges == 1, "authorization code replayed");
    auto invalid = configured;
    invalid.base_url = "https://example.invalid";
    LR_CHECK_MSG(!login.transport(invalid) && exchanges == 1, "credential can leave the fixed origin");
    invalid = configured;
    invalid.headers["Authorization"] = "arbitrary";
    LR_CHECK_MSG(!login.transport(invalid) && exchanges == 1, "configured header can override authorization");
    const auto transport = login.transport(configured);
    LR_CHECK_MSG(transport && transport->api_key == jwt("test-account") && transport->protocol == "openai_responses" &&
                 transport->headers.at("chatgpt-account-id") == "test-account" && configured.api_key.empty(), "invalid ephemeral transport");
    LR_CHECK_MSG(exchanges == 2 && param(last_form, "grant_type") == "refresh_token" && param(last_form, "refresh_token") == "test-refresh",
                 "expiring token was not refreshed");
    const auto next = login.start("codex");
    if (next) LR_CHECK_MSG(login.cancel(next->value("id", "")).has_value(), "cannot cancel login");
    login.clear();
    LR_CHECK_EQ(login.status(""), "signed_out");
    LR_CHECK_MSG(!login.transport(configured), "credential survives clear");

    LR_GROUP("community OAuth binds redirect, endpoint, and plugin identity");
    json manifest{{"login", {{"type", "oauth2_pkce"}, {"authorize_url", "https://auth.example.test/authorize"},
        {"token_url", "https://auth.example.test/token"}, {"client_id", "fixture-client"},
        {"redirect_uri", "http://127.0.0.1:4890/callback"}, {"base_url", "https://api.example.test/v1"},
        {"chat_path", "/chat/completions"}}}, {"providers", json::array({{{"base_url", "https://api.example.test/v1"}}})}};
    const auto spec = pluginOAuth(manifest, "fixture");
    LR_CHECK_MSG(spec && spec->has_value(), manifest.dump());
    if (!spec || !*spec) return LR_SUMMARY("test_plugin_login");
    for (const auto *bad : {"http://auth.example.test/token", "https://other@auth.example.test/token",
                             "https://auth.example.test/%2e%2e/token", "https://auth.example.test/token?extra=true"}) {
        auto broken = manifest;
        broken["login"]["token_url"] = bad;
        LR_CHECK_MSG(!pluginOAuth(broken, "fixture"), bad);
    }
    LR_CHECK_MSG(!fixedPluginPath("/models/../secrets") && !fixedPluginPath("//example.test") &&
                 !fixedPluginPath("/models?next=http://example.test"), "path escapes accepted");
    PluginLogins generic(mockExchange, mockOAuth);
    const auto &oauth = **spec;
    const auto begin = generic.start("fixture", oauth);
    LR_CHECK_EQ(generic.status("fixture"), "pending");
    LR_CHECK_EQ(generic.status(""), "signed_out");
    LR_CHECK_MSG(begin && begin->value("redirect_uri", "") == oauth.redirect_uri, "missing callback hint");
    if (!begin) return LR_SUMMARY("test_plugin_login");
    const auto generic_url = begin->value("url", "");
    const auto generic_id = begin->value("id", "");
    const auto sep = generic_url.find('?');
    httplib::Params generic_params;
    if (sep != std::string::npos) httplib::detail::parse_query_text(generic_url.data() + sep + 1, generic_url.size() - sep - 1, generic_params);
    const auto suffix = "?state=" + param(generic_params, "state") + "&code=demo";
    LR_CHECK_MSG(!generic.complete(generic_id, std::string{kCodexRedirect} + suffix) && oauth_exchanges == 0, "wrong endpoint accepted");
    const auto connected = generic.complete(generic_id, oauth.redirect_uri + suffix);
    LR_CHECK_EQ(generic.status("fixture"), "connected");
    LR_CHECK_EQ(oauth_exchanges, 1);
    LR_CHECK_MSG(connected && connected->size() == 1 && connected->value("status", "") == "connected" &&
                 exchange_url == oauth.token_url && param(last_form, "client_id") == oauth.client_id, "unexpected exchange result");
    ProviderConfig relay{.base_url = oauth.base_url};
    auto changed = oauth;
    changed.chat_path = "/different";
    LR_CHECK_MSG(!generic.transport(relay, "other", oauth) && !generic.transport(relay, "fixture", changed), "credential crossed identity");
    auto wrong = relay;
    wrong.base_url = "https://api.example.test/v2";
    LR_CHECK_MSG(!generic.transport(wrong, "fixture", oauth), "credential crossed declared base path");
    wrong = relay;
    wrong.headers["Authorization"] = "custom";
    LR_CHECK_MSG(!generic.transport(wrong, "fixture", oauth) && oauth_exchanges == 1, "custom authorization accepted");
    const auto live = generic.transport(relay, "fixture", oauth);
    LR_CHECK_MSG(live && live->api_key == "second" && relay.api_key.empty() && param(last_form, "refresh_token") == "refresh", "refresh failed");
    generic.retain({{"fixture", changed}});
    LR_CHECK_EQ(generic.status("fixture"), "signed_out");
    LR_CHECK_MSG(!generic.transport(relay, "fixture", oauth), "changed manifest did not clear credential");

    LR_GROUP("a manifest may spell its own refresh grant");
    {
        // A provider that renews with a header instead of the form body, plus
        // fixed non-credential body fields. The plugin still cannot name a
        // credential: everything here is either the token the host holds or a
        // constant the manifest wrote down.
        auto headed = manifest;
        headed["login"]["refresh_mode"] = "header";
        headed["login"]["refresh_header"] = "X-Refresh-Token";
        headed["login"]["refresh_extra"] = {{"client", "fixture"}};
        const auto header_spec = pluginOAuth(headed, "fixture");
        LR_CHECK_MSG(header_spec && *header_spec, headed.dump());
        if (header_spec && *header_spec) {
            LR_CHECK_EQ((*header_spec)->refresh_mode, std::string{"header"});
            LR_CHECK_EQ((*header_spec)->refresh_header, std::string{"X-Refresh-Token"});
            LR_CHECK_MSG((*header_spec)->refresh_extra.size() == 1, "refresh_extra was not read");
        }
        const auto waiting = unwrapLoginPoll({{"code", 11217}, {"msg", "login ing..."}}, false);
        LR_CHECK_MSG(waiting && waiting->empty(), "pending without data rejected");
        LR_CHECK_MSG(!unwrapLoginPoll({{"code", 11217}}, true), "pending accepted during start");
        LR_CHECK_MSG(!unwrapLoginPoll({{"code", 403}, {"accessToken", "invalid"}}, false), "refusal accepted");
        LR_CHECK_MSG(!unwrapLoginPoll({{"code", 403}, {"data", json::object()}}, false), "refusal treated as pending");
        auto polling = headed;
        auto &login_node = polling["login"];
        login_node["mode"] = "poll";
        login_node["state_url"] = "https://auth.example.test/start";
        for (const auto *key : {"authorize_url", "redirect_uri", "client_id"}) login_node.erase(key);
        const auto poll_spec = pluginOAuth(polling, "fixture");
        LR_CHECK_MSG(poll_spec && *poll_spec, polling.dump());
        if (poll_spec && *poll_spec) {
            PluginLogins manager(mockExchange, mockOAuth,
                [](std::string_view url, std::string_view body,
                   const std::vector<std::pair<std::string, std::string>> &headers) -> std::expected<json, std::string> {
                    if (url != "https://auth.example.test/token" || body != "client=fixture" ||
                        headers.size() != 1 || headers.front().first != "X-Refresh-Token" ||
                        headers.front().second != "fixture-refresh") return std::unexpected("wrong refresh request");
                    return json{{"token_type", "bearer"}, {"access_token", "renewed"}, {"expires_in", 3600}};
                },
                [](std::string_view url, std::string_view state) -> std::expected<json, std::string> {
                    static int checks = 0;
                    if (url == "https://auth.example.test/start" && state.empty())
                        return json{{"state", "test-state"}, {"authUrl", "https://auth.example.test/signin"}};
                    if (url != "https://auth.example.test/token" || state != "test-state")
                        return std::unexpected("wrong poll request");
                    if (++checks == 1) return json::object();
                    const auto expiry = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count() + 20000;
                    return unwrapLoginPoll({{"code", 0}, {"data", {{"accessToken", "initial"},
                        {"refreshToken", "fixture-refresh"}, {"expiresAt", expiry}}}}, false);
                });
            const auto started = manager.start("fixture", **poll_spec);
            LR_CHECK_MSG(started && started->value("mode", "") == "poll", started ? started->dump() : started.error());
            if (started) {
                const auto id = started->value("id", "");
                const auto pending = manager.complete(id, "");
                LR_CHECK_MSG(pending && pending->value("status", "") == "pending", manager.status("fixture"));
                const auto done = manager.complete(id, "");
                LR_CHECK_MSG(done && done->size() == 1 && done->value("status", "") == "connected", manager.status("fixture"));
                const auto refreshed = manager.transport(relay, "fixture", **poll_spec);
                LR_CHECK_MSG(refreshed && refreshed->api_key == "renewed", "header refresh failed");
            }
        }
        // One plugin, two relays, one token each: the second sign-in must not
        // overwrite the first, and each relay reads back its own credential.
        {
            // The hook types are plain function pointers, so the counter lives
            // in a file-static rather than in a capture.
            multi_tokens = 0;
            PluginLogins multi(mockExchange, mockOAuth, noHeaderRefresh, multiPoll);
            ProviderConfig relay_a{.base_url = oauth.base_url, .id = "relay-a"};
            ProviderConfig relay_b{.base_url = oauth.base_url, .id = "relay-b"};
            LR_CHECK_EQ(multi.relayStatus(relay_a, "fixture", **poll_spec), "signed_out");
            const auto first = multi.start("fixture", **poll_spec, "relay-a");
            LR_CHECK_MSG(first && first->value("mode", "") == "poll", first ? first->dump() : first.error());
            if (first) {
                LR_CHECK_EQ(multi.relayStatus(relay_a, "fixture", **poll_spec), "pending");
                LR_CHECK_EQ(multi.relayStatus(relay_b, "fixture", **poll_spec), "signed_out");
                const auto done = multi.complete(first->value("id", ""), "");
                LR_CHECK_MSG(done && done->value("status", "") == "connected", multi.status("relay-a"));
            }
            LR_CHECK_EQ(multi.relayStatus(relay_a, "fixture", **poll_spec), "connected");
            LR_CHECK_EQ(multi.relayStatus(relay_b, "fixture", **poll_spec), "signed_out");
            const auto second = multi.start("fixture", **poll_spec, "relay-b");
            LR_CHECK_MSG(second && second->value("mode", "") == "poll", second ? second->dump() : second.error());
            if (second) {
                const auto done = multi.complete(second->value("id", ""), "");
                LR_CHECK_MSG(done && done->value("status", "") == "connected", multi.status("relay-b"));
            }
            LR_CHECK_EQ(multi.relayStatus(relay_b, "fixture", **poll_spec), "connected");
            auto wrong_relay = relay_b;
            wrong_relay.base_url = "https://wrong.example.test";
            LR_CHECK_EQ(multi.relayStatus(wrong_relay, "fixture", **poll_spec), "invalid_config");
            const auto a = multi.transport(relay_a, "fixture", **poll_spec);
            const auto b = multi.transport(relay_b, "fixture", **poll_spec);
            LR_CHECK_MSG(a && b && a->api_key != b->api_key, "the two relays share one credential");
            if (a && b) LR_CHECK_MSG(a->api_key == "token-1" && b->api_key == "token-2",
                                     a->api_key + " / " + b->api_key);
            LR_CHECK_EQ(multi.relayStatus(relay_a, "other", **poll_spec), "signed_out");
            multi.forgetRelay("fixture", "relay-a");
            LR_CHECK_EQ(multi.relayStatus(relay_a, "fixture", **poll_spec), "signed_out");
            LR_CHECK_EQ(multi.relayStatus(relay_b, "fixture", **poll_spec), "connected");
        }

#ifdef __linux__
        // Run under scripts/test_workbuddy_keyring.sh, never the user's bus.
        if (const char *root = std::getenv("GALE_TEST_KEYRING"); root && poll_spec && *poll_spec) {
            LR_GROUP("WorkBuddy survives a restart only for the same configuration, account and OAuth spec");
            const auto path = std::string{root} + "/config.json";
            constexpr auto owner = "workbuddy-provider";
            const auto &spec = **poll_spec;
            AppConfig cfg;
            for (const auto *id : {"a", "b"}) {
                auto &p = cfg.providers.emplace_back();
                p.id = id;
                p.protocol = "plugin:js-workbuddy-provider";
                p.base_url = spec.base_url;
            }
            const auto &a = cfg.providers.front();
            const auto &b = cfg.providers.back();
            const auto start = [&](PluginLogins &logins, std::string id) {
                auto session = logins.start(owner, spec, id);
                if (!session) return false;
                auto result = logins.complete(session->value("id", ""), "");
                LR_CHECK_MSG(result && result->value("status", "") == "connected" &&
                             !result->dump().contains("token-"), "unsafe or failed completion");
                return result && result->value("persisted", false);
            };
            multi_tokens = 0;
            {
                PluginLogins first(mockExchange, mockOAuth, noHeaderRefresh, multiPoll);
                first.setStoragePath(path);
                LR_CHECK_MSG(start(first, "a") && start(first, "b"), "keyring write failed");
                first.clear();
            }
            PluginLogins next(mockExchange, mockOAuth, noHeaderRefresh, multiPoll);
            next.setStoragePath(path + ".other");
            next.restoreWorkBuddy(cfg, spec);
            LR_CHECK_EQ(next.relayStatus(a, owner, spec), "signed_out");
            next.setStoragePath(path);
            auto different = spec;
            different.token_url += "/changed";
            next.restoreWorkBuddy(cfg, different);
            LR_CHECK_EQ(next.relayStatus(a, owner, different), "signed_out");
            next.restoreWorkBuddy(cfg, spec);
            const auto one = next.transport(a, owner, spec);
            const auto two = next.transport(b, owner, spec);
            LR_CHECK_MSG(one && two && one->api_key == "token-1" && two->api_key == "token-2",
                         "keyring restored the wrong account");
            LR_CHECK_MSG(next.forgetRelay(owner, "a"), "cannot clear login");
            {
                lr_test::EnvGuard bus("DBUS_SESSION_BUS_ADDRESS");
                bus.clear();
                LR_CHECK_MSG(!next.forgetRelay(owner, "b"), "offline deletion should report the unavailable keyring");
                LR_CHECK_MSG(!start(next, "a"), "offline login must not claim persistence");
                LR_CHECK_EQ(next.relayStatus(a, owner, spec), "connected");
            }
            next.clear();
            next.restoreWorkBuddy(cfg, spec);
            LR_CHECK_EQ(next.relayStatus(a, owner, spec), "signed_out");
            LR_CHECK_EQ(next.relayStatus(b, owner, spec), "signed_out");

            LR_GROUP("a refresh rotates the keyring entry");
            PluginLogins short_lived(mockExchange, mockOAuth, noHeaderRefresh,
                [](std::string_view, std::string_view state) -> std::expected<json, std::string> {
                    if (state.empty()) return json{{"state", "test-state"}, {"authUrl", "https://auth.example.test/signin"}};
                    return json{{"accessToken", "short"}, {"refreshToken", "refresh"}, {"expiresIn", 10}};
                });
            short_lived.setStoragePath(path);
            LR_CHECK_MSG(start(short_lived, "a"), "short login failed");
            PluginLogins renewed(mockExchange, mockOAuth,
                [](std::string_view, std::string_view,
                   const std::vector<std::pair<std::string, std::string>> &headers) -> std::expected<json, std::string> {
                    if (headers.size() != 1 || headers.front().second != "refresh") return std::unexpected("missing refresh");
                    return json{{"code", 0}, {"data", {{"accessToken", "renewed"},
                                                       {"refreshToken", "rotated"}, {"expiresIn", 3600}}}};
                }, multiPoll);
            renewed.setStoragePath(path);
            renewed.restoreWorkBuddy(cfg, spec);
            auto fresh = renewed.transport(a, owner, spec);
            LR_CHECK_MSG(fresh && fresh->api_key == "renewed", "refresh failed after restart");
            next.restoreWorkBuddy(cfg, spec);
            auto restored = next.transport(a, owner, spec);
            LR_CHECK_MSG(restored && restored->api_key == "renewed", "refresh not saved");
            LR_CHECK_MSG(next.forgetRelay(owner, "a"), "cleanup failed");
        }
#endif

        login_node.erase("state_url");
        LR_CHECK_MSG(!pluginOAuth(polling, "fixture"), "missing state URL accepted");
        // Renewal off: the token is used until it expires, never exchanged.
        auto never = manifest;
        never["login"]["refresh_mode"] = "none";
        LR_CHECK_MSG(pluginOAuth(never, "fixture"), "refresh_mode none was refused");
        // Anything else, or a header name that is not a token, is refused.
        for (const auto &bad : {std::string{"body"}, std::string{"poll"}, std::string{""}}) {
            auto broken = manifest;
            broken["login"]["refresh_mode"] = bad;
            if (bad.empty()) continue; // empty is the standard form, which is valid
            LR_CHECK_MSG(!pluginOAuth(broken, "fixture"), "unknown refresh_mode accepted: " + bad);
        }
        auto headerless = manifest;
        headerless["login"]["refresh_mode"] = "header";
        LR_CHECK_MSG(!pluginOAuth(headerless, "fixture"), "refresh_mode header without a name accepted");
        auto stray = manifest;
        stray["login"]["refresh_header"] = "X-Refresh-Token";
        LR_CHECK_MSG(!pluginOAuth(stray, "fixture"), "refresh_header without refresh_mode accepted");
        auto badname = manifest;
        badname["login"]["refresh_mode"] = "header";
        badname["login"]["refresh_header"] = "X Refresh\r\nInjected";
        LR_CHECK_MSG(!pluginOAuth(badname, "fixture"), "header injection accepted");
        auto huge = manifest;
        huge["login"]["refresh_extra"] = json::object();
        for (int i = 0; i < 20; ++i) huge["login"]["refresh_extra"]["k" + std::to_string(i)] = "v";
        LR_CHECK_MSG(!pluginOAuth(huge, "fixture"), "oversized refresh_extra accepted");
    }

    LR_GROUP("fragmented Responses SSE and terminal snapshots");
    CodexEvents events;
    LR_CHECK_MSG(events.feed("data: {\"type\":\"response.output_text.delta\",\"delta\":\"hello\"}\r") &&
                 !events.response().is_object(), "nonterminal delta completed a response");
    LR_CHECK_MSG(events.feed("\n\r\ndata: {\"type\":\"response.completed\",\"res") &&
                 events.feed("ponse\":{\"status\":\"completed\",\"output\":[]}}\n\n") &&
                 events.response().is_object(), "fragmented terminal event lost");
    CodexEvents failed;
    LR_CHECK_MSG(!failed.feed("data: {\"type\":\"response.failed\"}\n\n"), "failure event accepted");
    return LR_SUMMARY("test_plugin_login");
}
