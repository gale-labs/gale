module;

#include "lr_http.h"
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

module gale.core;
import std;
import nlohmann.json;

#include "lr_plugin_login.h"

namespace gale::detail {
namespace {
using json = nlohmann::json;
using namespace std::chrono_literals;
constexpr std::string_view kClientId = "app_EMoamEEZ73f0CkXaXp7hrann";
constexpr auto kInvalidToken = "Codex returned an invalid token response";
constexpr auto kMissingSession = "Unknown plugin login session";
const PluginOAuth kCodexOAuth{"https://auth.openai.com/oauth/authorize", "https://auth.openai.com/oauth/token",
    std::string{kClientId}, std::string{kCodexRedirect}, "openid profile email offline_access", std::string{kCodexBase}, "/responses"};

std::string base64Url(std::span<const unsigned char> bytes) {
    std::string out(4 * ((bytes.size() + 2) / 3) + 1, '\0');
    const int size = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(out.data()), bytes.data(), static_cast<int>(bytes.size()));
    out.resize(static_cast<std::size_t>(size));
    std::ranges::replace(out, '+', '-');
    std::ranges::replace(out, '/', '_');
    while (out.ends_with('=')) out.pop_back();
    return out;
}

std::string randomToken() {
    std::array<unsigned char, 32> bytes{};
    return RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) == 1 ? base64Url(bytes) : std::string{};
}

std::string form(const httplib::Params &params) {
    std::string out;
    for (const auto &[name, value] : params) {
        if (!out.empty()) out += '&';
        out += httplib::encode_uri_component(name) + '=' + httplib::encode_uri_component(value);
    }
    return out;
}

std::string field(const json &node, std::string_view name) {
    const auto it = node.find(name);
    return it != node.end() && it->is_string() ? it->get<std::string>() : std::string{};
}

bool visible(std::string_view value, std::size_t limit) {
    return !value.empty() && value.size() <= limit &&
           std::ranges::all_of(value, [](unsigned char c) { return c > 0x20 && c < 0x7f; });
}

std::string accountClaim(std::string_view access) {
    // This JWT is obtained from the pinned HTTPS token endpoint. Its claim is
    // only a routing hint for the upstream, not local proof of identity.
    const auto first = access.find('.');
    if (first == std::string_view::npos) return {};
    const auto last = access.find('.', first + 1);
    if (last == std::string_view::npos || last <= first + 1 || access.find('.', last + 1) != std::string_view::npos) return {};
    std::string payload{access.substr(first + 1, last - first - 1)};
    std::ranges::replace(payload, '-', '+');
    std::ranges::replace(payload, '_', '/');
    const auto padding = (4 - payload.size() % 4) % 4;
    if (padding == 3) return {};
    payload.append(padding, '=');
    std::string decoded(payload.size(), '\0');
    const int size = EVP_DecodeBlock(reinterpret_cast<unsigned char *>(decoded.data()),
                                     reinterpret_cast<const unsigned char *>(payload.data()), static_cast<int>(payload.size()));
    if (size < 0 || static_cast<std::size_t>(size) < padding) return {};
    decoded.resize(static_cast<std::size_t>(size) - padding);
    const auto claims = json::parse(decoded, nullptr, false);
    const auto auth = claims.find("https://api.openai.com/auth");
    return auth != claims.end() && auth->is_object() ? field(*auth, "chatgpt_account_id") : std::string{};
}
} // namespace

bool fixedPluginPath(std::string_view path) {
    if (path.empty() || path.front() != '/' || path.size() > 1024 || path.contains("//")) return false;
    if (!std::ranges::all_of(path, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '/' || c == '_' || c == '-' || c == '.' || c == '~';
    })) return false;
    return std::ranges::none_of(path | std::views::split('/'), [](const auto &segment) {
        const std::string_view value{segment.begin(), segment.end()};
        return value == "." || value == "..";
    });
}

std::expected<std::optional<PluginOAuth>, std::string> pluginOAuth(const json &settings, std::string_view id) {
    constexpr auto invalid = "Invalid plugin OAuth manifest";
    const auto node = settings.find("login");
    if (node == settings.end() || (id == kCodexPlugin && *node == "codex")) return std::optional<PluginOAuth>{};
    if (id == kCodexPlugin || id == "codex" || !node->is_object() || node->value("type", json{}) != "oauth2_pkce") return std::unexpected(invalid);
    std::vector<std::pair<std::string, std::string>> refresh_extra, auth_extra;
    for (auto it = node->begin(); it != node->end(); ++it) {
        const auto &key = it.key();
        if (key == "refresh_extra") {
            // Fixed non-credential body fields a provider's refresh endpoint
            // demands. Strings only: a plugin manifest is not a code channel.
            if (!it->is_object() || it->size() > 16) return std::unexpected(invalid);
            for (auto extra = it->begin(); extra != it->end(); ++extra) {
                if (extra.key().empty() || extra.key().size() > 64 || !extra->is_string() ||
                    extra->get_ref<const std::string &>().size() > 256) return std::unexpected(invalid);
                refresh_extra.emplace_back(extra.key(), extra->get<std::string>());
            }
            continue;
        }
        if (key == "auth_extra") {
            // Constant query parameters the provider's own app puts on its
            // sign-in page. Strings only, bounded like refresh_extra.
            if (!it->is_object() || it->size() > 8) return std::unexpected(invalid);
            for (auto extra = it->begin(); extra != it->end(); ++extra) {
                const auto &value = extra.value();
                if (extra.key().empty() || extra.key().size() > 64 || !value.is_string() ||
                    value.get_ref<const std::string &>().size() > 128) return std::unexpected(invalid);
                auth_extra.emplace_back(extra.key(), value.get<std::string>());
            }
            continue;
        }
        if (!it->is_string() || (key != "type" && key != "authorize_url" && key != "token_url" && key != "client_id" &&
            key != "redirect_uri" && key != "scope" && key != "base_url" && key != "chat_path" &&
            key != "refresh_mode" && key != "refresh_header" &&
            key != "mode" && key != "state_url" && key != "account_url" && key != "auth_session_id")) return std::unexpected(invalid);
    }
    PluginOAuth oauth{field(*node, "authorize_url"), field(*node, "token_url"), field(*node, "client_id"),
        field(*node, "redirect_uri"), field(*node, "scope"), field(*node, "base_url"), field(*node, "chat_path")};
    oauth.refresh_mode = field(*node, "refresh_mode");
    oauth.refresh_header = field(*node, "refresh_header");
    oauth.refresh_extra = std::move(refresh_extra);
    oauth.mode = field(*node, "mode");
    oauth.state_url = field(*node, "state_url");
    oauth.account_url = field(*node, "account_url");
    oauth.auth_extra = std::move(auth_extra);
    oauth.auth_session_id = field(*node, "auth_session_id");
    if (!oauth.auth_session_id.empty() && (oauth.auth_session_id.size() > 64 ||
        !std::ranges::all_of(oauth.auth_session_id, [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        }))) return std::unexpected(invalid);
    if (!oauth.mode.empty() && oauth.mode != "poll") return std::unexpected(invalid);
    if (!oauth.refresh_mode.empty() && oauth.refresh_mode != "header" && oauth.refresh_mode != "none") {
        return std::unexpected(invalid);
    }
    if (oauth.refresh_mode == "header" &&
        (oauth.refresh_header.empty() || oauth.refresh_header.size() > 64 ||
         !std::ranges::all_of(oauth.refresh_header, [](unsigned char c) {
             return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
         }))) return std::unexpected(invalid);
    if (oauth.refresh_mode != "header" && !oauth.refresh_header.empty()) return std::unexpected(invalid);
    const auto valid_url = [](std::string_view value, bool redirect, bool require_path) {
        std::string root, path, scheme;
        if (!visible(value, 2048) || !value.starts_with(redirect ? "http://" : "https://") ||
            !splitBaseUrl(value, root, path, scheme)) return false;
        const auto slash = value.find('/', root.size());
        const auto authority = std::string_view{root}.substr(scheme.size() + 3);
        if (redirect) {
            if (!(authority.starts_with("127.0.0.1:") || authority.starts_with("localhost:") || authority.starts_with("[::1]:"))) return false;
        } else {
            // splitBaseUrl already validated the optional port; keep the host
            // syntax identical for the browser and the native HTTPS client.
            const auto host = authority.substr(0, authority.find(':'));
            if (host.empty() || !std::ranges::all_of(host, [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
            })) return false;
        }
        return slash == std::string_view::npos ? !require_path :
            fixedPluginPath(value.substr(slash)) && (!require_path || !path.empty());
    };
    // A poll endpoint may carry one fixed query (`?platform=CLI`) that the
    // service needs. It is a constant in a validated manifest, never caller
    // input, and the `state` the host adds cannot be injected through it.
    const auto validPollUrl = [&](std::string_view value) {
        const auto query = value.find('?');
        if (query == std::string_view::npos) return valid_url(value, false, true);
        auto path = value.substr(0, query);
        if (!valid_url(path, false, true)) return false;
        const auto fragment = value.find('#', query);
        const auto params = value.substr(query + 1, fragment == std::string_view::npos
            ? std::string_view::npos : fragment - query - 1);
        if (params.empty() || params.size() > 128 || params.contains('?')) return false;
        return std::ranges::all_of(params | std::views::split('&'), [](const auto &part) {
            const std::string_view pair{part.begin(), part.end()};
            const auto eq = pair.find('=');
            const auto allow = [](std::string_view v) {
                return !v.empty() && std::ranges::all_of(v, [](unsigned char c) {
                    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                           (c >= '0' && c <= '9') || c == '_' || c == '-';
                });
            };
            return eq != std::string_view::npos && allow(pair.substr(0, eq)) && allow(pair.substr(eq + 1));
        });
    };
    if (!valid_url(oauth.token_url, false, true) || !valid_url(oauth.base_url, false, false) ||
        (oauth.mode != "poll" && (!valid_url(oauth.authorize_url, false, true) ||
         !valid_url(oauth.redirect_uri, true, true) || !visible(oauth.client_id, 256))) || !fixedPluginPath(oauth.chat_path) || oauth.scope.size() > 1024 ||
        !std::ranges::all_of(oauth.scope, [](unsigned char c) { return c >= 0x20 && c < 0x7f; })) return std::unexpected(invalid);
    // A poll flow has no redirect to paste, so `redirect_uri` and `client_id`
    // carry nothing; what it does need is the endpoint that mints the sign-in
    // page and the one that answers with a token.
    if (oauth.mode == "poll") {
        if (!oauth.authorize_url.empty() || !oauth.redirect_uri.empty() ||
            !validPollUrl(oauth.state_url)) return std::unexpected(invalid);
        if (!oauth.account_url.empty() && !validPollUrl(oauth.account_url)) return std::unexpected(invalid);
    } else if (!oauth.state_url.empty() || !oauth.account_url.empty()) {
        return std::unexpected(invalid);
    }
    const auto presets = settings.find("providers");
    if (presets == settings.end() || !presets->is_array() || presets->empty() ||
        !std::ranges::all_of(*presets, [&](const json &p) { return p.is_object() && field(p, "base_url") == oauth.base_url; })) {
        return std::unexpected(invalid);
    }
    if (const auto models = settings.find("models_path"); models != settings.end() &&
        (!models->is_string() || !fixedPluginPath(models->get_ref<const std::string &>()))) return std::unexpected(invalid);
    return std::optional{std::move(oauth)};
}

bool validPluginTransport(const ProviderConfig &provider, const PluginOAuth &oauth) {
    return provider.base_url == oauth.base_url && provider.api_key.empty() && provider.headers.empty();
}

PluginLogins::PluginLogins(Exchange exchange, OAuthExchange oauth_exchange, OAuthHeaderExchange oauth_header_exchange, OAuthExchange poll)
    : exchange_(exchange), oauth_exchange_(oauth_exchange), poll_(poll),
      oauth_exchange_header_(oauth_header_exchange ? oauth_header_exchange : exchangePluginTokenHeader) {}

std::expected<json, std::string> PluginLogins::start(std::string_view provider) {
    if (provider != "codex") return std::unexpected("Unknown login provider");
    return begin({}, kCodexOAuth, {});
}

std::expected<json, std::string> PluginLogins::start(std::string_view id, const PluginOAuth &oauth,
                                                    std::string_view account) {
    return begin(id, oauth, account);
}

std::expected<json, std::string> PluginLogins::begin(std::string_view plugin, const PluginOAuth &oauth,
                                                    std::string_view account) {
    std::unique_lock lock{mutex_, std::try_to_lock};
    const auto now = std::chrono::steady_clock::now();
    if (!lock || (session_ && session_->deadline > now)) return std::unexpected("A plugin login is already in progress");
    if (oauth.mode == "poll") return beginPoll(plugin, oauth, account, now);
    auto id = randomToken(), state = randomToken(), verifier = randomToken();
    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
    if (id.empty() || state.empty() || verifier.empty() ||
        !SHA256(reinterpret_cast<const unsigned char *>(verifier.data()), verifier.size(), digest.data())) {
        return std::unexpected("Cannot create plugin login session");
    }
    httplib::Params params{
        {"client_id", oauth.client_id}, {"response_type", "code"}, {"redirect_uri", oauth.redirect_uri},
        {"state", state},
        {"code_challenge", base64Url(digest)}, {"code_challenge_method", "S256"},
    };
    if (!oauth.scope.empty()) params.emplace("scope", oauth.scope);
    if (plugin.empty()) {
        params.emplace("id_token_add_organizations", "true");
        params.emplace("codex_cli_simplified_flow", "true");
        params.emplace("originator", "gale");
    }
    session_ = Session{id, std::move(state), std::move(verifier), now + 5min, std::string{plugin},
                       std::string{account}, oauth};
    return json{{"status", "pending"}, {"id", std::move(id)}, {"url", oauth.authorize_url + '?' + form(params)}, {"redirect_uri", oauth.redirect_uri}};
}

// A poll login asks the provider for a sign-in page, then waits for the browser
// to finish it. There is no redirect to paste: the provider answers the token
// endpoint once the user is done, after browser approval.
std::expected<json, std::string> PluginLogins::beginPoll(std::string_view plugin, const PluginOAuth &oauth,
                                                        std::string_view account,
                                                        std::chrono::steady_clock::time_point now) {
    constexpr auto unreachable = "Cannot start the provider sign-in";
    auto id = randomToken();
    if (id.empty()) return std::unexpected("Cannot create plugin login session");
    auto started = poll_(oauth.state_url, {});
    if (!started) return std::unexpected(unreachable);
    const auto state = field(*started, "state"), url = field(*started, "authUrl");
    if (!visible(state, 2048) || !visible(url, 2048) || !url.starts_with("https://")) return std::unexpected(unreachable);
    // A provider may require the sign-in page to be opened the way its own
    // desktop app opens it. `auth_extra` names constant parameters to append;
    // `auth_session_id` asks for a fresh random one under that name, because
    // the page uses it to tie the browser tab to this attempt.
    auto page = url;
    const auto append = [&page](std::string_view name, std::string_view value) {
        page += page.find('?') == std::string::npos ? '?' : '&';
        page += httplib::encode_uri_component(std::string{name});
        page += '=';
        page += httplib::encode_uri_component(std::string{value});
    };
    for (const auto &[name, value] : oauth.auth_extra) append(name, value);
    if (!oauth.auth_session_id.empty()) {
        const auto nonce = hexId(16);
        if (nonce.empty()) return std::unexpected(unreachable);
        append(oauth.auth_session_id, nonce);
    }
    if (!visible(page, 4096)) return std::unexpected(unreachable);
    // A poll session outlives the browser handoff: the operator may take
    // minutes to sign in on the provider's page, and the token endpoint only
    // answers once the browser finishes.
    session_ = Session{id, state, {}, now + 15min, std::string{plugin}, std::string{account}, oauth};
    return json{{"status", "pending"}, {"id", std::move(id)}, {"url", page}, {"mode", "poll"}};
}

// One poll of a pending poll-login. Returns a credential once the provider
// answers with a token, and nullopt while the browser is still open.
std::expected<std::optional<PluginLogins::Credential>, std::string>
PluginLogins::pollCredential(const PluginOAuth &oauth, std::string_view state) {
    auto reply = poll_(oauth.token_url, state);
    if (!reply) return std::unexpected(reply.error());
    // WorkBuddy wraps the token in a `data` envelope alongside a business
    // code; the flat shape is kept for providers that answer bare.
    const json *node = &*reply;
    const auto data = reply->find("data");
    if (data != reply->end() && data->is_object()) node = &*data;
    const auto access = field(*node, "accessToken"), refresh = field(*node, "refreshToken");
    if (access.empty()) return std::optional<Credential>{};
    if (!visible(access, 16384) || access.front() == '$' || (!refresh.empty() && !visible(refresh, 16384))) {
        return std::unexpected("Invalid plugin OAuth token response");
    }
    // WorkBuddy may supply an absolute Unix timestamp in milliseconds.
    const auto integer = [&](const char *key) -> std::int64_t {
        const auto it = node->find(key);
        return it != node->end() && it->is_number_integer() ? it->get<std::int64_t>() : 0;
    };
    const auto expires = integer("expiresAt");
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto ttl = expires > 0 ? (expires - now) / 1000 : integer("expiresIn");
    if (ttl <= 0 || ttl > 400 * 86400) return std::unexpected("Invalid plugin OAuth token response");
    // The account endpoint answers with the uid request headers need. It is
    // declared by the manifest and called with the fresh token as a bearer.
    std::string account;
    if (!oauth.account_url.empty()) {
        auto named = requestLoginAccount(oauth.account_url, access, state);
        if (named) account = field(*named, "uid");
    }
    return std::optional<Credential>{Credential{access, refresh, std::move(account),
        std::chrono::steady_clock::now() + std::chrono::seconds(ttl)}};
}

std::expected<PluginLogins::Credential, std::string> PluginLogins::exchange(const PluginOAuth &oauth, bool codex,
    std::string data, std::string_view fallback_refresh) {
    // A manifest that renews with its own spelling gets that shape; everything
    // else keeps the standard form. `none` never renews at all.
    auto reply = codex ? exchange_(data)
        : !fallback_refresh.empty() && oauth.refresh_mode == "header"
            ? oauth_exchange_header_(oauth.token_url, data,
                  std::vector<std::pair<std::string, std::string>>{{oauth.refresh_header, std::string{fallback_refresh}}})
            : oauth_exchange_(oauth.token_url, data);
    if (!reply) return std::unexpected(reply.error());
    const auto invalid = codex ? kInvalidToken : "Invalid plugin OAuth token response";
    if (!reply->is_object()) return std::unexpected(invalid);
    auto access = field(*reply, "access_token"), refresh = field(*reply, "refresh_token");
    if (refresh.empty() && !reply->contains("refresh_token")) refresh = fallback_refresh;
    auto account = codex ? accountClaim(access) : std::string{};
    const auto expiry = reply->find("expires_in");
    if (!visible(access, 16384) || access.front() == '$' || (!refresh.empty() && !visible(refresh, 16384)) ||
        (reply->contains("refresh_token") && refresh.empty()) || (codex && (refresh.empty() || !visible(account, 128))) ||
        (!codex && toLower(field(*reply, "token_type")) != "bearer") ||
        expiry == reply->end() || !expiry->is_number_integer()) return std::unexpected(invalid);
    const auto ttl = expiry->get<std::int64_t>();
    if (ttl <= 0 || ttl > 30 * 86400) return std::unexpected(invalid);
    return Credential{std::move(access), std::move(refresh), std::move(account),
        std::chrono::steady_clock::now() + std::chrono::seconds(ttl)};
}

std::expected<json, std::string> PluginLogins::complete(std::string_view id, std::string_view callback) {
    std::unique_lock lock{mutex_, std::try_to_lock};
    if (!lock) return std::unexpected("Plugin login is busy");
    if (!session_ || !secureEquals(id, session_->id)) return std::unexpected(kMissingSession);
    if (session_->deadline <= std::chrono::steady_clock::now()) {
        session_.reset();
        return json{{"status", "expired"}};
    }
    if (session_->oauth.mode == "poll") {
        // The browser finishes on its own; the caller passes an empty string
        // because there is no redirect to paste. One poll per call keeps the
        // admin request short, and the client decides how long to keep asking.
        const auto session = *session_;
        auto credential = pollCredential(session.oauth, session.state);
        if (!credential) return std::unexpected(credential.error());
        if (!*credential) return json{{"status", "pending"}};
        session_.reset();
        credentials_.insert_or_assign(session.account.empty() ? session.plugin : session.account,
                                      std::pair{session.oauth, std::move(**credential)});
        return json{{"status", "connected"}};
    }
    const auto &redirect = session_->oauth.redirect_uri;
    constexpr auto invalid = kInvalidPluginCallback;
    if (!visible(callback, 8192) || !callback.starts_with(redirect) || callback.size() <= redirect.size() ||
        callback[redirect.size()] != '?' || callback.contains('#') || callback.contains('\\')) return std::unexpected(invalid);
    httplib::Params query;
    const auto args = callback.substr(redirect.size() + 1);
    httplib::detail::parse_query_text(args.data(), args.size(), query);
    if (query.count("state") != 1 || !secureEquals(query.find("state")->second, session_->state)) return std::unexpected(invalid);
    if (query.count("error") != 0) {
        session_.reset();
        return json{{"status", "failed"}};
    }
    if (query.count("code") != 1 || !visible(query.find("code")->second, 4096)) return std::unexpected(invalid);
    const auto session = std::move(*session_);
    session_.reset(); // A code is single-use, including after an exchange error.
    const bool codex = session.plugin.empty();
    auto token = exchange(session.oauth, codex, form({{"grant_type", "authorization_code"}, {"client_id", session.oauth.client_id},
        {"code", query.find("code")->second}, {"code_verifier", session.verifier}, {"redirect_uri", session.oauth.redirect_uri}}));
    if (!token) return std::unexpected(token.error());
    if (codex) credential_ = std::move(*token);
    else credentials_.insert_or_assign(session.account.empty() ? session.plugin : session.account,
                                       std::pair{session.oauth, std::move(*token)});
    return json{{"status", "connected"}};
}

std::expected<json, std::string> PluginLogins::cancel(std::string_view id) {
    std::unique_lock lock{mutex_, std::try_to_lock};
    if (!lock) return std::unexpected("Plugin login is busy");
    if (!session_ || !secureEquals(id, session_->id)) return std::unexpected(kMissingSession);
    session_.reset();
    return json{{"status", "cancelled"}};
}

std::expected<ProviderConfig, std::string> PluginLogins::transport(const ProviderConfig &provider) {
    // Keep both URLs and all credential-bearing headers out of plugin control,
    // including configured / client-supplied header overrides.
    if (!validCodexTransport(provider)) return std::unexpected(std::string{kCodexTransportError});
    std::unique_lock lock{mutex_, std::try_to_lock};
    if (!lock) return std::unexpected("Plugin login is busy");
    if (!credential_) return std::unexpected("Sign in to the Codex subscription first");
    if (credential_->expires <= std::chrono::steady_clock::now() + 30s) {
        auto token = exchange(kCodexOAuth, true, form({{"grant_type", "refresh_token"}, {"client_id", std::string{kClientId}},
                                    {"refresh_token", credential_->refresh}}), credential_->refresh);
        if (!token) return std::unexpected(token.error());
        if (token->account != credential_->account) {
            credential_.reset();
            return std::unexpected(kInvalidToken);
        }
        credential_ = std::move(*token);
    }
    auto out = provider;
    out.protocol = "openai_responses";
    out.api_key = credential_->access;
    out.headers = {{"chatgpt-account-id", credential_->account}, {"openai-beta", "responses=experimental"},
                   {"originator", "gale"}};
    return out;
}

std::expected<ProviderConfig, std::string> PluginLogins::transport(const ProviderConfig &provider, std::string_view id,
                                                                  const PluginOAuth &oauth) {
    if (!validPluginTransport(provider, oauth)) return std::unexpected(kPluginTransportError);
    std::unique_lock lock{mutex_, std::try_to_lock};
    if (!lock) return std::unexpected("Plugin login is busy");
    // A credential belongs to a relay, not to a plugin: the same plugin can
    // hold one token per relay. Fall back to the plugin id for the manifests
    // that never named one.
    constexpr auto missing = "Sign in to the provider plugin first";
    auto it = credentials_.find(provider.id);
    if (it == credentials_.end()) it = credentials_.find(id);
    if (it == credentials_.end() || it->second.first != oauth) return std::unexpected(missing);
    auto &credential = it->second.second;
    const auto now = std::chrono::steady_clock::now();
    if (oauth.refresh_mode == "none") {
        // The provider offers no renewal; use the token until it expires.
        if (credential.expires <= std::chrono::steady_clock::now()) return std::unexpected(missing);
        auto out = provider;
        out.protocol = "openai";
        out.api_key = credential.access;
        return out;
    }
    if (credential.expires <= now + 30s && !credential.refresh.empty()) {
        auto fields = oauth.refresh_extra;
        if (oauth.refresh_mode != "header") {
            fields.insert(fields.begin(), {{"grant_type", "refresh_token"}, {"client_id", oauth.client_id},
                                          {"refresh_token", credential.refresh}});
        }
        auto token = exchange(oauth, false, form(httplib::Params{fields.begin(), fields.end()}), credential.refresh);
        if (token) credential = std::move(*token);
        else if (credential.expires <= std::chrono::steady_clock::now()) return std::unexpected(token.error());
    }
    if (credential.expires <= std::chrono::steady_clock::now()) return std::unexpected(missing);
    auto out = provider;
    out.protocol = "openai";
    out.api_key = credential.access;
    // The account endpoint named the uid. Pass it on as a normal request
    // header so the operator does not have to copy an id out of the browser.
    if (!credential.account.empty()) out.headers["X-User-Id"] = credential.account;
    return out;
}

void PluginLogins::retain(const std::map<std::string, PluginOAuth, std::less<>> &active) {
    std::scoped_lock lock{mutex_};
    // A credential is keyed by relay id or, for a single-account manifest, by
    // plugin id. Either way it survives as long as some enabled plugin still
    // declares exactly the same sign-in spec; a changed manifest or a removed
    // plugin drops it.
    const auto retained = [&](const PluginOAuth &spec) {
        return std::ranges::any_of(active, [&](const auto &entry) { return entry.second == spec; });
    };
    std::erase_if(credentials_, [&](const auto &entry) { return !retained(entry.second.first); });
    if (session_ && !session_->plugin.empty() && !retained(session_->oauth)) session_.reset();
}

void PluginLogins::clear() {
    std::scoped_lock lock{mutex_};
    session_.reset();
    credential_.reset();
    credentials_.clear();
}

std::string PluginLogins::status(std::string_view plugin) {
    std::unique_lock lock{mutex_, std::try_to_lock};
    if (!lock) return "busy";
    const auto now = std::chrono::steady_clock::now();
    if (session_ && session_->plugin == plugin && session_->deadline > now) return "pending";
    const Credential *credential = nullptr;
    if (plugin.empty() && credential_) credential = &*credential_;
    else if (auto it = credentials_.find(plugin); it != credentials_.end()) credential = &it->second.second;
    if (!credential) return "signed_out";
    if (credential->expires > now) return "connected";
    return credential->refresh.empty() ? "reauthorize" : "refresh_due";
}

std::string PluginLogins::relayStatus(const ProviderConfig &provider, std::string_view plugin,
                                      const PluginOAuth &oauth) {
    if (!validPluginTransport(provider, oauth)) return "invalid_config";
    std::unique_lock lock{mutex_, std::try_to_lock};
    if (!lock) return "busy";
    const auto now = std::chrono::steady_clock::now();
    if (session_ && session_->plugin == plugin && session_->oauth == oauth &&
        (session_->account.empty() || session_->account == provider.id) && session_->deadline > now) return "pending";
    // Match transport's credential precedence without refreshing or using it.
    auto it = credentials_.find(provider.id);
    if (it == credentials_.end()) it = credentials_.find(plugin);
    if (it == credentials_.end() || it->second.first != oauth) return "signed_out";
    const auto &credential = it->second.second;
    if (credential.expires > now) return "connected";
    return credential.refresh.empty() || oauth.refresh_mode == "none" ? "reauthorize" : "refresh_due";
}

void PluginLogins::clearCodex() {
    std::scoped_lock lock{mutex_};
    if (session_ && session_->plugin.empty()) session_.reset();
    credential_.reset();
}

bool CodexEvents::feed(std::string_view bytes) {
    for (const char c : bytes) {
        if (std::exchange(after_cr_, c == '\r') && c == '\n') continue;
        if (c != '\r' && c != '\n') {
            if (pending_.size() >= 4 * 1024 * 1024) return false;
            pending_.push_back(c);
            continue;
        }
        // Codex emits one JSON object on a data line per event.
        if (pending_.starts_with("data:")) {
            const auto event = json::parse(std::string_view{pending_}.substr(5), nullptr, false);
            const auto type = field(event, "type");
            if (type == "response.failed" || type == "error") return false;
            if (type == "response.completed" || type == "response.done" || type == "response.incomplete") {
                const auto response = event.find("response");
                if (response == event.end() || !response->is_object() || field(*response, "status") == "failed") return false;
                response_ = *response;
            }
        }
        pending_.clear();
    }
    return true;
}

const json &CodexEvents::response() const { return response_; }
} // namespace gale::detail
