export module gale.desktop.runtime;
import std;
import huxerui;
import gale.core;
import gale.desktop.logic;

using namespace huxerui;
using namespace lrdesktop;

export struct Options {
    int port = 8787;
    bool https = false;
    // True when this process started the gateway, which is the only case in
    // which exiting may stop it. An attached window leaves the listener alone.
    bool serving = false;
    bool auto_check_updates = true;
};

export Options options;

namespace {
std::string utf8(const Bytes &bytes) {
    return bytes.empty() ? std::string{}
                         : std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size());
}
} // namespace

export Bytes bytes(std::string_view text) {
    Bytes out;
    out.reserve(text.size());
    for (const char c : text) {
        out.push_back(static_cast<std::byte>(c));
    }
    return out;
}


// One transport failure or one HTTP answer, flattened. Every caller has to tell
// "the gateway said no" from "the gateway was not there", so the distinction
// survives the flattening.
export struct Reply {
    int status = 0;
    std::string body;
    std::string transport_error;

    bool reachable() const { return transport_error.empty(); }
    bool ok() const { return reachable() && status >= 200 && status < 300; }
    bool unauthorized() const { return reachable() && (status == 401 || status == 403); }
};

export Task<Reply> sendRequest(HttpClient &http, std::string key, HttpMethod method, std::string path,
                        std::string body) {
    HttpRequest request{.url = consoleUrl(options.https, options.port, path), .method = method};
    request.headers.push_back({"Accept", "application/json"});
    // Loopback admin replies need no gzip, and HuxerUI's libsoup3 transport passes
    // compressed bytes straight to ReadStringAsync's UTF-8 check when zlib symbols
    // collide or decoding is skipped. Ask for identity encoding explicitly.
    request.headers.push_back({"Accept-Encoding", "identity"});
    if (!key.empty()) {
        request.headers.push_back({"Authorization", "Bearer " + key});
    }
    if (!body.empty()) {
        request.headers.push_back({"Content-Type", "application/json"});
        request.body = bytes(body);
    }
    // A save writes a file and re-validates the whole config; a read is a
    // snapshot. The deadline is per operation, so they are not the same number.
    request.timeout = std::chrono::milliseconds{method == HttpMethod::Get ? 8000 : 30000};
    HttpResult<HttpResponse> result = co_await http.SendAsync(std::move(request));
    Reply reply;
    if (!result.Succeeded()) {
        reply.transport_error = result.Error().message;
        co_return reply;
    }
    HttpResponse response = std::move(result.Value());
    reply.status = response.StatusCode();
    auto text = co_await response.ReadStringAsync();
    if (!text.Succeeded()) {
        reply.transport_error = text.Error().message;
        co_return reply;
    }
    reply.body = std::move(text.Value());
    co_return reply;
}

export Task<Reply> send(HttpClient &http, std::string key, HttpMethod method, std::string path,
                 std::string body = {}) {
    return sendRequest(http, std::move(key), method, "/__gale" + path, std::move(body));
}

export Task<Reply> probe(HttpClient &http, std::string key, std::string id) {
    return send(http, std::move(key), HttpMethod::Post, "/probe", probeRequest(id));
}

// Named for the caller, not for the endpoint: `/probe` takes a whole provider
// config, so a relay that has never been saved can be probed from the editor.
export Task<Reply> probeProvider(HttpClient &http, std::string key, std::string id) {
    return probe(http, std::move(key), std::move(id));
}

// A draft that is not in the config yet. `/probe` accepts the provider object
// itself, which is what lets the editor check credentials before writing a
// config file.
export Task<Reply> probeDraft(HttpClient &http, std::string key, std::string body) {
    return send(http, std::move(key), HttpMethod::Post, "/probe", std::move(body));
}

export Task<PageData> loadPage(HttpClient &http, std::string key, std::size_t page) {
    const std::string credential = key;
    Reply reply = co_await send(http, std::move(key), HttpMethod::Get,
                                std::string{pagePath(page)});
    if (!reply.reachable()) {
        PageData out;
        out.error = reply.transport_error;
        co_return out;
    }
    PageData out = parsePage(page >= 6 ? 4 : page, reply.status, reply.body);
    // The plugin page shows the market beside the installed list. Both are read
    // in one load so the "installed" marker is decided from the same snapshot;
    // the market itself is read-only and never installs on its own.
    if (page == 0 && out.status == 200) {
        // The overview names the models a client can ask for, which only
        // `/v1/models` knows. `/status` is telemetry; merging the two here keeps
        // the page on one paint and one snapshot per read.
        Reply models = co_await sendRequest(http, credential, HttpMethod::Get, "/v1/models", {});
        out.overview.models_unavailable = !models.reachable() || models.status != 200;
        if (models.reachable() && models.status == 200) {
            out.overview.models_available = detail::parseModels(models.status, models.body);
            out.overview.available_models.clear();
            for (const auto &row : out.overview.models_available) {
                out.overview.available_models.push_back(row.id);
            }
        }
    }
    if (page == 4 && out.status == 200) {
        Reply market = co_await send(http, credential, HttpMethod::Get, "/plugins/market");
        if (market.reachable()) {
            out.market = parseMarket(market.status, market.body, out.plugins);
        }
    }
    if (page == 5 && out.status == 200) {
        // The settings cache card needs the live entry count. `/status` is the
        // existing telemetry endpoint; no admin API is added for one number.
        Reply live = co_await send(http, credential, HttpMethod::Get, "/status");
        if (live.reachable()) {
            out.overview = parsePage(0, live.status, live.body).overview;
        }
    }
    co_return out;
}

export Task<Reply> saveConfig(HttpClient &http, std::string key, std::string document) {
    return send(http, std::move(key), HttpMethod::Put, "/config", putBody(document));
}
