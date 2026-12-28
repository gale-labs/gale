export module gale.desktop.page_loader;
import std;
import huxerui;
import gale.desktop.logic;
import gale.desktop.runtime;

using namespace huxerui;
using namespace lrdesktop;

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
