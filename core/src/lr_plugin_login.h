#pragma once

namespace gale::detail {

inline constexpr std::string_view kWorkBuddy = "workbuddy-provider";
inline constexpr std::string_view kWorkBuddyProtocol = "plugin:js-workbuddy-provider";
ProviderProbe workBuddyModels(const ProviderConfig &transport, std::string_view path);
inline constexpr std::string_view kCodexPlugin = "codex-subscription";
inline constexpr std::string_view kCompactorPlugin = "context-compactor";
inline constexpr std::string_view kCodexBase = "https://chatgpt.com/backend-api/codex";
inline constexpr std::string_view kCodexRedirect = "http://localhost:1455/auth/callback";
inline constexpr std::string_view kCodexTransportError =
    "Codex subscription requires its fixed endpoint and no custom credentials or headers";
inline bool validCodexTransport(const ProviderConfig &provider) {
    return provider.base_url == kCodexBase && provider.api_key.empty() && provider.headers.empty();
}

// Sends only to the fixed OpenAI token endpoint. Public client metadata is
// not a credential; the returned tokens never cross into the JS runtime.
std::expected<nlohmann::json, std::string> exchangeCodexToken(std::string_view form);
std::expected<nlohmann::json, std::string> exchangePluginToken(std::string_view url, std::string_view form);
// Same exchange, plus headers a provider's refresh endpoint reads instead of
// form fields. Names come from a validated manifest.
std::expected<nlohmann::json, std::string> exchangePluginTokenHeader(std::string_view url, std::string_view form,
    const std::vector<std::pair<std::string, std::string>> &headers);
inline constexpr auto kInvalidPluginCallback = "Invalid plugin callback URL or state";
inline constexpr auto kPluginTransportError = "OAuth provider requires its declared endpoint and no custom credentials or headers";

struct PluginOAuth {
    std::string authorize_url, token_url, client_id, redirect_uri, scope, base_url, chat_path;
    // How the refresh grant is spelled. Empty keeps the standard form
    // (`grant_type=refresh_token&client_id=…&refresh_token=…`). A provider that
    // renews on its own endpoint sets `refresh_mode` in the manifest:
    //   "header"  sends the refresh token in `refresh_header` instead of the body
    //   "none"    never renews; the token is used until it expires
    // `refresh_extra` adds fixed body fields the provider requires.
    std::string refresh_mode, refresh_header;
    std::vector<std::pair<std::string, std::string>> refresh_extra;
    // `login.mode = "poll"`: the browser flow returns no redirect. The host asks
    // `state_url` for a sign-in page, opens it, then polls `token_url` until the
    // provider answers with a token. `account_url` is reserved for account metadata. Empty `mode` keeps the standard
    // authorization-code flow that expects a pasted callback.
    std::string mode, state_url, account_url;
    // A provider whose sign-in page must be opened the way its own app opens it:
    // constant query parameters to append (`auth_extra`), and the name of one
    // parameter that needs a fresh random value per attempt (`auth_session_id`).
    std::vector<std::pair<std::string, std::string>> auth_extra;
    std::string auth_session_id;
    bool operator==(const PluginOAuth &) const = default;
};

std::expected<std::optional<PluginOAuth>, std::string> pluginOAuth(const nlohmann::json &settings, std::string_view id);
bool validPluginTransport(const ProviderConfig &provider, const PluginOAuth &oauth);
bool fixedPluginPath(std::string_view path);
std::expected<nlohmann::json, std::string> requestPluginAction(const ProviderConfig &transport, std::string_view path,
                                                            bool post, const nlohmann::json &fields);
ProviderProbe probeCodexModels(const ProviderConfig &transport, int timeout_sec);
UpstreamResult postCodexBuffered(const ProviderConfig &transport, std::string_view body);

std::expected<nlohmann::json, std::string> unwrapLoginPoll(nlohmann::json result, bool start);
std::expected<nlohmann::json, std::string> requestLoginPoll(std::string_view url, std::string_view state);
// A follow-up call after a poll login: the account endpoint needs the fresh
// access token as a bearer header instead of the state query.
std::expected<nlohmann::json, std::string> requestLoginAccount(std::string_view url, std::string_view token,
                                                               std::string_view state);

class PluginLogins {
public:
    using Exchange = std::expected<nlohmann::json, std::string> (*)(std::string_view);
    using OAuthExchange = std::expected<nlohmann::json, std::string> (*)(std::string_view, std::string_view);
    // A refresh a provider spells with headers instead of form fields.
    using OAuthHeaderExchange = std::expected<nlohmann::json, std::string> (*)(std::string_view,
        std::string_view, const std::vector<std::pair<std::string, std::string>> &);
    explicit PluginLogins(Exchange exchange = exchangeCodexToken, OAuthExchange oauth_exchange = exchangePluginToken,
                          OAuthHeaderExchange oauth_header_exchange = nullptr,
                          OAuthExchange poll = requestLoginPoll);
    std::expected<nlohmann::json, std::string> start(std::string_view provider);
    // `account` names the relay the credential belongs to; empty stores it
    // under the plugin id, which is one account per plugin.
    std::expected<nlohmann::json, std::string> start(std::string_view id, const PluginOAuth &oauth,
                                                    std::string_view account = {});
    using Provision = std::function<std::expected<std::string, std::string>(
        const PluginOAuth &, const ProviderConfig &)>;
    std::expected<nlohmann::json, std::string> complete(std::string_view id, std::string_view callback,
                                                       const Provision &provision = {});
    std::expected<nlohmann::json, std::string> cancel(std::string_view id);
    std::expected<ProviderConfig, std::string> transport(const ProviderConfig &provider);
    std::expected<ProviderConfig, std::string> transport(const ProviderConfig &provider, std::string_view id, const PluginOAuth &oauth);
    void clear();
    void clearCodex();
    void setStoragePath(const std::string &path);
    void restoreWorkBuddy(const AppConfig &config, const PluginOAuth &oauth);
    bool forgetRelay(std::string_view plugin, std::string_view account);
    std::string status(std::string_view plugin);
    std::string relayStatus(const ProviderConfig &provider, std::string_view plugin, const PluginOAuth &oauth);
    void retain(const std::map<std::string, PluginOAuth, std::less<>> &active);

private:
    struct Session {
        std::string id, state, verifier;
        std::chrono::steady_clock::time_point deadline;
        std::string plugin;
        // The relay the credential is stored for. Empty falls back to the
        // plugin id, which is the single-account shape every existing manifest
        // uses; a plugin with several relays names each one, so one sign-in per
        // relay keeps its own token.
        std::string account;
        PluginOAuth oauth;
    };
    struct Credential {
        std::string access, refresh, account;
        std::chrono::steady_clock::time_point expires;
    };
    std::expected<nlohmann::json, std::string> begin(std::string_view plugin, const PluginOAuth &oauth,
                                                    std::string_view account);
    // Poll-mode sign-in: mint the page, then read the token when the browser
    // finishes. Kept separate from `complete()` because there is no callback.
    std::expected<nlohmann::json, std::string> beginPoll(std::string_view plugin, const PluginOAuth &oauth,
                                                         std::string_view account,
                                                         std::chrono::steady_clock::time_point now);
    std::expected<std::optional<Credential>, std::string> pollCredential(const PluginOAuth &oauth,
                                                                        std::string_view state);
    std::expected<Credential, std::string> exchange(const PluginOAuth &oauth, bool codex, std::string form,
                                                    std::string_view fallback_refresh = {});
    bool persist(std::string_view account, const PluginOAuth &oauth, const Credential &token);
    std::string storage_path_;
    Exchange exchange_;
    OAuthExchange oauth_exchange_;
    OAuthExchange poll_;
    OAuthHeaderExchange oauth_exchange_header_;
    std::mutex mutex_;
    std::optional<Session> session_;
    std::optional<Credential> credential_;
    std::map<std::string, std::pair<PluginOAuth, Credential>, std::less<>> credentials_;
};

// Incrementally recognizes terminal Responses events without buffering a
// whole stream. Buffered callers use the final snapshot, streaming callers
// use it to detect a truncated or failed stream.
class CodexEvents {
public:
    bool feed(std::string_view bytes);
    const nlohmann::json &response() const;

private:
    std::string pending_;
    nlohmann::json response_;
    bool after_cr_ = false;
};

} // namespace gale::detail
