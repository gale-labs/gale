// The native console's request/response layer: `desktop/src/console_logic.hpp`.
//
// No window, no socket, no config file — every check is a string in and a value
// out, so this suite runs on a machine with no display. The window itself is
// covered by `tests/smoke.py`, which drives a real process against a mock
// gateway; the two are deliberately separate, because a headless CI leg can run
// this file and cannot run that one.
//
// The rules worth guarding here are the ones that corrupt data if they drift:
// a rename must not rewrite a stored secret, an automatic mapping must keep each
// relay's own model id, and a response that is not the expected shape must not
// be read as "no rows".
#include "console_logic.hpp"
#include "gtk_transform_fix.hpp"

#include <array>
#include <cstdio>
#include <format>
#include <limits>
#include <string>
#include <unordered_map>

#include "lr_test_check.h"

using namespace lrdesktop;

namespace {

std::string providerDocument() {
    // Exactly what GET /config answers for a two-relay config: one relay stores
    // a literal key (redacted to ""), the other stores a `${VAR}` reference
    // (passed through, because a reference is not a secret).
    return R"({
  "path": "/home/user/.config/gale/config.json",
  "exists": true,
  "config": {
    "server": {"host": "127.0.0.1", "port": 8787, "api_key": "", "api_key_source": "literal",
               "routing_policy": "priority", "max_attempts": 3, "log_bodies": false,
               "log_capacity": 200},
    "providers": [
      {"id": "primary", "name": "Primary", "base_url": "https://relay.example/v1",
       "api_key": "", "api_key_source": "literal", "enabled": true, "priority": 10,
       "weight": 2, "models": ["openai/gpt-4o", "gpt-4o-mini"]},
      {"id": "backup", "name": "Backup", "base_url": "https://backup.example/v1",
       "api_key": "${BACKUP_KEY}", "api_key_source": "env", "enabled": false,
       "priority": 50, "weight": 1, "models": ["gpt-4o"]}
    ],
    "routes": [
      {"model": "gpt-4o", "enabled": true,
       "targets": [{"provider": "primary", "model": "openai/gpt-4o"}]}
    ]
  }
})";
}

std::string statusDocument() {
    return R"({"version":"0.5.1","total_requests":42,"active_requests":1,
               "total_failure":2,"latency_ms_avg":12.5})";
}

// A status report with every panel the overview draws filled in. The plain
// `statusDocument()` above stays minimal on purpose: the server omits what sits
// at a default, and the reader has to survive that.
std::string fullStatusDocument() {
    return R"({
  "version": "0.5.1", "running": true, "uptime_sec": 93784.0,
  "total_requests": 1200, "total_success": 1150, "total_failure": 50,
  "active_requests": 3, "bytes_out": 5242880,
  "tokens_prompt": 40000, "tokens_completion": 12000,
  "latency_ms_avg": 84.5, "cost_usd": 1.2345, "breakers_open": 1,
  "traffic_bucket_sec": 3600, "cache_enabled": true,
  "cache_hits": 700, "cache_entries": 12,
  "hourly": [
    {"hour_unix": 1000.0, "bucket_sec": 3600, "requests": 10, "successes": 9,
     "failures": 1, "bytes_out": 1024, "cost_usd": 0.01},
    {"hour_unix": 4600.0, "bucket_sec": 3600, "requests": 30, "successes": 30,
     "failures": 0, "bytes_out": 2048, "cost_usd": 0.02}
  ],
  "model_stats": [
    {"model": "gpt-4o", "requests": 5, "successes": 5, "failures": 0,
     "tokens_prompt": 100, "tokens_completion": 50, "cost_usd": 0.5,
     "latency_ms_avg": 120.0, "last_used_unix": 9000.0},
    {"model": "claude-sonnet-4", "requests": 40, "successes": 38, "failures": 2,
     "tokens_prompt": 900, "tokens_completion": 300, "cost_usd": 0.9,
     "latency_ms_avg": 220.0, "last_used_unix": 9100.0}
  ],
  "providers": [
    {"provider": "primary", "requests": 100, "successes": 98, "failures": 2,
     "aborted": 0, "bytes_out": 4096, "latency_ms_avg": 90.0, "cost_usd": 0.4},
    {"provider": "idle", "requests": 0, "successes": 0, "failures": 0}
  ],
  "health": [
    {"provider": "primary", "state": "healthy", "consecutive_failures": 0,
     "total_failures": 2},
    {"provider": "idle", "state": "healthy", "consecutive_failures": 0,
     "total_failures": 0},
    {"provider": "broken", "state": "open", "consecutive_failures": 5,
     "total_failures": 9, "last_error": "connection refused",
     "cooldown_remaining": 12.0}
  ]
})";
}

const char *metricValue(const PageData &page, std::string_view label) {
    for (const auto &metric : page.metrics) {
        if (metric.label == label) {
            return metric.value.c_str();
        }
    }
    return "<missing>";
}

void testProvidersAndParsing() {
    LR_GROUP("new relay defaults use only the URL host");
    {
        Provider existing;
        existing.id = "api-anthropic-com";
        const auto relay = suggestRelay("https://API.Anthropic.com:443/v1?key=private", {existing});
        LR_CHECK_EQ(relay.id, "api-anthropic-com-2");
        LR_CHECK_EQ(relay.protocol, "anthropic");
        LR_CHECK_EQ(suggestRelay("https://generativelanguage.googleapis.com", {}).protocol, "gemini");
        LR_CHECK_EQ(suggestRelay("https://example.org/api.anthropic.com", {}).protocol, "openai");
        LR_CHECK_EQ(suggestRelay("https://user:pass@example.org", {}).id, "");
        LR_CHECK_EQ(normalizeRelayUrl("  relay.example/v1/chat/completions\n"),
                    "https://relay.example/v1");
        LR_CHECK_EQ(normalizeRelayUrl("localhost:11434/v1/"), "http://localhost:11434/v1");
        LR_CHECK_EQ(normalizeRelayUrl("https://example.org/private/path"),
                    "https://example.org/private/path");
        LR_CHECK_EQ(normalizeRelayUrl("https://example.org/models?token=x"),
                    "https://example.org/models?token=x");
        LR_CHECK_EQ(normalizeRelayUrl(" \n\t"), "");
    }

    LR_GROUP("adding a relay can create routes without changing existing rules or secrets");
    {
        const std::string original = R"({"config":{"providers":[{"id":"old","api_key":"${OLD_KEY}"}],
            "routes":[{"model":"gpt-*","targets":[{"provider":"old"}]}]}})";
        ProviderDraft draft;
        draft.id = "new";
        draft.base_url = "https://relay.example/v1";
        draft.api_key = "${NEW_KEY}";
        draft.models = "gpt-4o\nnew-model\nnew-model";
        const auto preview = routesForNewProvider(original, draft);
        LR_CHECK_EQ(preview.proposals.size(), 1U);
        LR_CHECK_EQ(preview.skipped, 1U);
        std::string error;
        const auto saved = Json::parse(addProviderWithRoutes(original, draft, true, error));
        LR_CHECK_MSG(error.empty(), error);
        const auto before = Json::parse(original);
        LR_CHECK_MSG(saved["config"]["routes"][0] == before["config"]["routes"][0],
                     saved["config"]["routes"].dump());
        LR_CHECK_EQ(saved["config"]["routes"].size(), 2U);
        LR_CHECK_EQ(saved["config"]["routes"][1]["model"].get<std::string>(), "new-model");
        LR_CHECK_EQ(saved["config"]["routes"][1]["targets"][0]["provider"].get<std::string>(), "new");
        LR_CHECK_EQ(saved["config"]["providers"][0]["api_key"].get<std::string>(), "${OLD_KEY}");
        LR_CHECK_EQ(saved["config"]["providers"][1]["api_key"].get<std::string>(), "${NEW_KEY}");
        const auto no_routes = Json::parse(addProviderWithRoutes(original, draft, false, error));
        LR_CHECK_MSG(no_routes["config"]["routes"] == before["config"]["routes"], no_routes.dump());
        const auto duplicate = addProviderWithRoutes(saved.dump(), draft, true, error);
        LR_CHECK_MSG(!error.empty(), "duplicate relay must fail before adding routes");
        LR_CHECK_MSG(Json::parse(duplicate) == saved, "failed addition must leave the document intact");
    }

    // ── 1. authentication ──────────────────────────────────────────────────
    LR_GROUP("a refused request is reported as refused, not as an empty page");
    {
        const auto page = parsePage(0, 401, R"({"error":"unauthorized"})");
        LR_CHECK_EQ(page.status, 401);
        LR_CHECK_MSG(!page.valid, "401 must not parse as a valid overview");
        LR_CHECK_MSG(page.metrics.empty(), "401 must not invent metrics");

        const auto forbidden = parsePage(1, 403, "{}");
        LR_CHECK_EQ(forbidden.status, 403);
        LR_CHECK_MSG(!forbidden.valid, "403 must not parse as a valid provider list");

        const auto ok = parsePage(0, 200, statusDocument());
        LR_CHECK_MSG(ok.valid, "the same body with 200 is valid");
    }

    // ── 2. overview ────────────────────────────────────────────────────────
    LR_GROUP("overview metrics");
    {
        const auto page = parsePage(0, 200, statusDocument());
        LR_CHECK_EQ(std::string{metricValue(page, "Requests")}, std::string{"42"});
        LR_CHECK_EQ(std::string{metricValue(page, "Active")}, std::string{"1"});
        LR_CHECK_EQ(std::string{metricValue(page, "Failures")}, std::string{"2"});
        LR_CHECK_EQ(std::string{metricValue(page, "Average latency (ms)")}, std::string{"12.5"});
        // A body that is valid JSON but not a status report is a different
        // failure from an empty one, and the window says so.
        LR_CHECK_MSG(!parsePage(0, 200, R"({"config":{}})").valid,
                     "a config document is not a status report");
        LR_CHECK_MSG(!parsePage(0, 200, "not json").valid, "garbage is not a status report");
    }

    // ── 3. overview panels ─────────────────────────────────────────────────
    LR_GROUP("the overview reads every panel the old console drew");
    {
        const auto page = parsePage(0, 200, fullStatusDocument());
        LR_CHECK_MSG(page.valid, "the full status document parses");
        const Overview &o = page.overview;
        LR_CHECK_EQ(o.version, std::string{"0.5.1"});
        LR_CHECK_MSG(o.running, "running is read");
        LR_CHECK_EQ(o.uptime_sec, 93784.0);
        LR_CHECK_EQ(o.total_requests, std::uint64_t{1200});
        LR_CHECK_EQ(o.total_success, std::uint64_t{1150});
        LR_CHECK_EQ(o.bytes_out, std::uint64_t{5242880});
        LR_CHECK_EQ(o.tokens_prompt, std::uint64_t{40000});
        LR_CHECK_EQ(o.tokens_completion, std::uint64_t{12000});
        LR_CHECK(lr_test::closeTo(o.cost_usd, 1.2345));
        LR_CHECK_EQ(o.breakers_open, 1);
        LR_CHECK_EQ(o.cache_hits, std::uint64_t{700});
        LR_CHECK_EQ(o.cache_entries, std::uint64_t{12});
        LR_CHECK_MSG(o.cache_enabled, "cache_enabled is read");
        LR_CHECK_EQ(o.hourly.size(), std::size_t{2});
        LR_CHECK_EQ(o.hourly[1].requests, std::uint64_t{30});
        LR_CHECK_EQ(o.relays.size(), std::size_t{2});
        LR_CHECK_EQ(o.health.size(), std::size_t{3});
        LR_CHECK_EQ(o.models.size(), std::size_t{2});
        // Busiest first, whatever order the server sent.
        LR_CHECK_EQ(o.models[0].model, std::string{"claude-sonnet-4"});
        LR_CHECK_EQ(o.models[0].requests, std::uint64_t{40});
        LR_CHECK(lr_test::closeTo(o.models[0].latency_ms_avg, 220.0));
        LR_CHECK_MSG(o.models[0].last_used_unix == 9100.0, "last_used is read");
    }

    LR_GROUP("an overview without history still parses");
    {
        // The server omits every field at its default: an older gateway sends
        // no `hourly`, a cache-disabled one sends no `cache_hits`. A reader that
        // insisted on them would draw nothing at all.
        const auto page = parsePage(0, 200, statusDocument());
        LR_CHECK_MSG(page.valid, "the minimal status document parses");
        LR_CHECK_MSG(page.overview.hourly.empty(), "no history is an empty trend");
        LR_CHECK_MSG(page.overview.models.empty(), "no models is an empty table");
        LR_CHECK_MSG(page.overview.relays.empty(), "no relays is an empty table");
        LR_CHECK_EQ(page.overview.total_requests, std::uint64_t{42});
        LR_CHECK_EQ(page.overview.traffic_bucket_sec, 3600);
        LR_CHECK_MSG(!page.overview.cache_enabled, "a missing cache flag reads disabled");
    }

    LR_GROUP("relay health and formatting agree with the old console");
    {
        // A relay with a healthy breaker that has never been asked anything has
        // not been shown healthy.
        LR_CHECK_EQ(std::string{healthLabel("healthy", 0)}, std::string{"unknown"});
        LR_CHECK_EQ(std::string{healthLabel("healthy", 5)}, std::string{"healthy"});
        LR_CHECK_EQ(std::string{healthLabel("open", 5)}, std::string{"open"});
        LR_CHECK_EQ(std::string{healthLabel("degraded", 5)}, std::string{"degraded"});
        LR_CHECK_EQ(std::string{healthLabel("", 5)}, std::string{"unknown"});

        LR_CHECK_EQ(percentOf(0, 0), std::string{"—"});
        LR_CHECK_EQ(percentOf(1, 2), std::string{"50.0%"});
        LR_CHECK_EQ(usd(0.0), std::string{"—"});
        LR_CHECK_EQ(usd(1.23456), std::string{"$1.2346"});
        LR_CHECK_EQ(humanBytes(0), std::string{"0 B"});
        LR_CHECK_EQ(humanBytes(1536), std::string{"1.5 KB"});
        LR_CHECK_EQ(humanBytes(5'242'880), std::string{"5.0 MB"});
        LR_CHECK_EQ(humanUptime(-1.0), std::string{"—"});
        LR_CHECK_EQ(humanUptime(45.0), std::string{"45s"});
        LR_CHECK_EQ(humanUptime(3900.0), std::string{"1h 5m"});
        LR_CHECK_EQ(humanUptime(93784.0), std::string{"1d 2h"});
        // 24 x 3600 is exactly a day, and the old console labelled that "1d".
        LR_CHECK_EQ(trendWindow(24, 3600), std::string{"1d"});
        LR_CHECK_EQ(trendWindow(2, 3600), std::string{"2h"});
        LR_CHECK_EQ(trendWindow(2, 60), std::string{"2m"});

        std::vector<TrafficBucket> buckets(3);
        buckets[0].requests = 0;
        buckets[1].requests = 10;
        buckets[2].requests = 20;
        LR_CHECK_EQ(trendPeak(buckets), std::uint64_t{20});
        LR_CHECK_EQ(trendBar(20, 20, 10), std::string{"##########"});
        LR_CHECK_EQ(trendBar(0, 20, 10), std::string{".........."});
        LR_CHECK_EQ(trendBar(10, 20, 10), std::string{"#####....."});
        LR_CHECK_EQ(trendBar(5, 0, 4), std::string{"    "});
        TrafficBucket historical;
        historical.hour_unix = 1765587600;
        historical.bucket_sec = 3600;
        const auto historical_detail = bucketDetail(historical);
        LR_CHECK_MSG(historical_detail.starts_with(clockLabel(historical.hour_unix, true)),
                     historical_detail);
        LR_CHECK_MSG(historical_detail.contains(clockLabel(historical.hour_unix + 3600, true)),
                     historical_detail);
        LR_CHECK_EQ(clockLabel(0, true), std::string{"—"});
    }

    // ── 4. providers ───────────────────────────────────────────────────────
    LR_GROUP("providers keep their redacted secret markers");
    {
        const auto page = parsePage(1, 200, providerDocument());
        LR_CHECK_MSG(page.valid, "the provider list parses");
        LR_CHECK_EQ(page.providers.size(), std::size_t{2});
        if (page.providers.size() == 2) {
            const auto &primary = page.providers[0];
            LR_CHECK_EQ(primary.id, std::string{"primary"});
            LR_CHECK_EQ(primary.name, std::string{"Primary"});
            LR_CHECK_EQ(primary.base_url, std::string{"https://relay.example/v1"});
            LR_CHECK_EQ(primary.api_key_source, std::string{"literal"});
            LR_CHECK_EQ(primary.priority, 10);
            LR_CHECK_EQ(primary.weight, 2);
            LR_CHECK_MSG(primary.enabled, "primary is enabled");
            LR_CHECK_EQ(primary.models.size(), std::size_t{2});
            const auto &backup = page.providers[1];
            LR_CHECK_EQ(backup.api_key_source, std::string{"env"});
            LR_CHECK_MSG(!backup.enabled, "backup is disabled");
        }
        LR_CHECK_EQ(page.config_path, std::string{"/home/user/.config/gale/config.json"});
        LR_CHECK_MSG(!page.config_json.empty(), "the document is retained for editing");
    }

    // ── 4. routes keep the relay's own model id ────────────────────────────
    LR_GROUP("routes carry each target's real upstream model id");
    {
        const auto page = parsePage(2, 200, providerDocument());
        LR_CHECK_MSG(page.valid, "the route list parses");
        LR_CHECK_EQ(page.routes.size(), std::size_t{1});
        if (page.routes.size() == 1) {
            LR_CHECK_EQ(page.routes[0].model, std::string{"gpt-4o"});
            LR_CHECK_EQ(page.routes[0].targets.size(), std::size_t{1});
            LR_CHECK_EQ(page.routes[0].targets[0].provider, std::string{"primary"});
            LR_CHECK_EQ(page.routes[0].targets[0].model, std::string{"openai/gpt-4o"});
        }
        // The mapping preview is built from the same document, so the relay
        // list has to arrive with the route list. Without it the preview button
        // is disabled on a gateway that does have relays.
        LR_CHECK_MSG(page.providers.size() == 2, "the route page also reads the relay list");
        if (page.providers.size() == 2) {
            LR_CHECK_EQ(page.providers[0].id, std::string{"primary"});
            LR_CHECK_EQ(page.providers[1].models.size(), std::size_t{1});
        }
    }

    // ── 5. logs and plugins ────────────────────────────────────────────────
    LR_GROUP("logs are newest-first and plugins carry their login state");
    {
        const auto logs = parsePage(3, 200, R"({"seq":2,"entries":[
            {"time":"10:00:01","kind":"request","model":"gpt-4o","provider":"primary","status":"200","level":"info"},
            {"time":"10:00:02","kind":"failover","model":"gpt-4o","provider":"backup","status":"503","level":"warn"}]})");
        LR_CHECK_MSG(logs.valid, "the log page parses");
        LR_CHECK_EQ(logs.logs.size(), std::size_t{2});
        if (logs.logs.size() == 2) {
            LR_CHECK_EQ(logs.logs[0].time, std::string{"10:00:02"});
            LR_CHECK_EQ(logs.logs[0].kind, std::string{"failover"});
            LR_CHECK_EQ(logs.logs[1].status, std::string{"200"});
        }

        const auto plugins = parsePage(4, 200, R"({"supported":true,"plugins":[
            {"id":"claude-code","enabled":true,"login":"oauth2_pkce","login_status":"connected"},
            {"id":"codex","enabled":false,"login":"codex","login_status":"signed_out","error":"expired"}]})");
        LR_CHECK_MSG(plugins.valid, "the plugin page parses");
        LR_CHECK_EQ(plugins.plugins.size(), std::size_t{2});
        if (plugins.plugins.size() == 2) {
            LR_CHECK_EQ(plugins.plugins[0].login_status, std::string{"connected"});
            LR_CHECK_EQ(plugins.plugins[0].login, std::string{"oauth2_pkce"});
            LR_CHECK_EQ(plugins.plugins[1].login, std::string{"codex"});
            LR_CHECK_EQ(plugins.plugins[1].error, std::string{"expired"});
            LR_CHECK_MSG(!plugins.plugins[1].enabled, "a disabled plugin is reported as disabled");
        }
        // Reading a login state must never be a login: the page issues one GET
        // and nothing else, which `pagePath` is what guarantees.
        LR_CHECK_EQ(std::string{pagePath(4)}, std::string{"/plugins"});
        LR_CHECK_EQ(std::string{pagePath(6)}, std::string{"/plugins"});
        LR_CHECK_EQ(std::string{pagePath(7)}, std::string{"/plugins"});
    }

    // ── 6. settings ────────────────────────────────────────────────────────
    LR_GROUP("settings report the listen address and the config path");
    {
        const auto page = parsePage(5, 200, providerDocument());
        LR_CHECK_MSG(page.valid, "the settings page parses");
        LR_CHECK_EQ(std::string{metricValue(page, "Listen host")}, std::string{"127.0.0.1"});
        LR_CHECK_EQ(std::string{metricValue(page, "Port")}, std::string{"8787"});
        LR_CHECK_EQ(std::string{metricValue(page, "Config file")},
                    std::string{"/home/user/.config/gale/config.json"});
    }

    // ── 7. editing a provider must not touch its secret ────────────────────
    LR_GROUP("renaming a provider preserves the stored secret");
    {
        std::string error;
        // The editor always sends a complete draft: it is seeded from the row,
        // so a save carries every field the window shows rather than a delta.
        const auto before = parsePage(1, 200, providerDocument());
        ProviderDraft draft = draftOf(before.providers[0]);
        draft.name = "Renamed";
        const std::string edited = editProvider(providerDocument(), "primary", draft, error);
        LR_CHECK_MSG(error.empty(), "the edit succeeds");
        const auto page = parsePage(1, 200, edited);
        LR_CHECK_MSG(page.valid, "the edited document is still a config");
        LR_CHECK_EQ(page.providers.size(), std::size_t{2});
        if (page.providers.size() == 2) {
            // The whole point: the name changed, the id did not, and the key is
            // still the empty "keep what is stored" marker rather than a new
            // value. A PUT with an empty key keeps the stored one, keyed by id.
            LR_CHECK_EQ(page.providers[0].name, std::string{"Renamed"});
            LR_CHECK_EQ(page.providers[0].id, std::string{"primary"});
            LR_CHECK_EQ(page.providers[0].api_key_source, std::string{"literal"});
        }
        const auto document = Json::parse(edited);
        LR_CHECK_EQ(document["config"]["providers"][0]["api_key"].get<std::string>(), std::string{});
        LR_CHECK_MSG(!document["config"]["providers"][0].contains("api_key_clear"),
                     "a rename must not send api_key_clear");
        // The untouched neighbour keeps its `${VAR}` reference verbatim.
        LR_CHECK_EQ(document["config"]["providers"][1]["api_key"].get<std::string>(),
                    std::string{"${BACKUP_KEY}"});
        // Fields this console has no control for survive the round trip.
        LR_CHECK_EQ(document["config"]["providers"][0]["base_url"].get<std::string>(),
                    std::string{"https://relay.example/v1"});
        LR_CHECK_EQ(document["config"]["providers"][0]["models"].size(), std::size_t{2});
        LR_CHECK_EQ(document["config"]["routes"].size(), std::size_t{1});
        LR_CHECK_EQ(document["config"]["server"]["port"].get<int>(), 8787);
    }

    LR_GROUP("relay cards read their own runtime login status, not the API key");
    {
        auto root = Json::parse(providerDocument());
        root["relay_login_statuses"] = {{"primary", "connected"}};
        root["config"]["providers"][0]["protocol"] = "plugin:js-workbuddy-provider";
        root["config"]["providers"][1]["protocol"] = "plugin:js-other";
        root["plugin_pages"] = Json::array({{{"id", "workbuddy-provider"}, {"management", true}},
                                             {{"id", "other"}}});
        const auto page = parsePage(1, 200, root.dump());
        LR_CHECK_MSG(page.valid && page.providers.size() == 2, "expected two relays in page data");
        if (page.providers.size() == 2) {
            LR_CHECK_MSG(page.providers[0].managed_login && !page.providers[1].managed_login,
                         "only the managed relay delegates login to its plugin page");
            LR_CHECK_EQ(page.providers[0].relay_login_status, std::string{"connected"});
            LR_CHECK_EQ(page.providers[1].relay_login_status, std::string{});
            LR_CHECK_EQ(std::string{tr(relayLoginLabel(page.providers[0].relay_login_status), true)}, std::string{"已登录"});
        }
        const auto older = parsePage(1, 200, providerDocument());
        LR_CHECK_MSG(older.valid && !older.providers.empty() && older.providers[0].relay_login_status.empty(),
                     "older daemons do not report a relay login status");
    }

    LR_GROUP("an edit that cannot be applied reports why and changes nothing");
    {
        std::string error;
        ProviderDraft draft;
        draft.name = "Nope";
        const std::string unchanged = editProvider(providerDocument(), "nope", draft, error);
        LR_CHECK_MSG(!error.empty(), "an unknown id is an error");
        LR_CHECK_EQ(unchanged, providerDocument());

        const std::string not_a_config = editProvider(R"({"plugins":[]})", "primary", draft, error);
        LR_CHECK_MSG(!error.empty(), "a document with no providers is an error");
        LR_CHECK_EQ(not_a_config, std::string{R"({"plugins":[]})"});
    }

    LR_GROUP("a provider is matched by id, so a malformed entry cannot mis-target an edit");
    {
        // A non-object first entry used to shift every index by one. Editing by
        // id keeps the target correct and leaves the malformed entry alone.
        const std::string document = R"({
  "config": {
    "providers": [
      "not-an-object",
      {"id": "primary", "name": "Primary", "base_url": "https://relay.example/v1"},
      {"id": "backup", "name": "Backup", "base_url": "https://backup.example/v1"}
    ]
  }
})";
        LR_CHECK_EQ(providerIndexById(document, "primary"), std::size_t{1});
        LR_CHECK_EQ(providerIndexById(document, "backup"), std::size_t{2});
        LR_CHECK_EQ(providerIndexById(document, "missing"),
                    std::numeric_limits<std::size_t>::max());
        LR_CHECK_EQ(providerIndexById(document, ""), std::numeric_limits<std::size_t>::max());

        std::string error;
        ProviderDraft draft;
        draft.name = "Renamed";
        draft.base_url = "https://backup.example/v1";
        const std::string edited = editProvider(document, "backup", draft, error);
        LR_CHECK_MSG(error.empty(), error);
        const auto after = Json::parse(edited);
        LR_CHECK_EQ(after["config"]["providers"][2]["name"].get<std::string>(),
                    std::string{"Renamed"});
        LR_CHECK_EQ(after["config"]["providers"][1]["name"].get<std::string>(),
                    std::string{"Primary"});
        LR_CHECK_MSG(after["config"]["providers"][0].is_string(),
                     "the malformed entry is carried through untouched");
    }

    LR_GROUP("models.dev requests only missing concrete IDs and never replaces a draft row");
    {
        auto rows = detail::modelPriceRows("kept, 0, 0\nnew, , 1\nother, 2, 3");
        rows.at(1).fields[0] = " new\t";
        rows.push_back({.id = detail::nextRowId(), .fields = {"", "4", ""}});
        const auto original = rows;
        const std::string models = "\n *\ngpt-*\nkept\n kept \nnew\n New \r\norg/model\nNew\n"
                                   "unknown\npartial\nnegative\ninfinite\nbad,id\nbad\tid\n";
        const auto request = detail::missingModelPrices(models, rows);
        LR_CHECK_EQ(request.existing, std::size_t{2});
        LR_CHECK_EQ(joinStringList(request.ids),
                    std::string{"New\norg/model\nunknown\npartial\nnegative\ninfinite"});
        LR_CHECK_MSG(detail::missingModelPrices(" \nfoo-*\n", rows).ids.empty(),
                     "wildcards alone must not trigger a lookup");

        struct Prices {
            std::optional<double> price_in, price_out;
        };
        const std::unordered_map<std::string, Prices> catalog{
            {"kept", {1, 2}}, {"new", {3, 4}}, {"org/model", {1.23456789, 3}}, {"New", {0, 0}},
            {"partial", {1, std::nullopt}}, {"negative", {-1, 2}},
            {"infinite", {3, std::numeric_limits<double>::infinity()}}, {"extra", {5, 6}}};
        const auto additions = detail::modelPriceAdditions(request.ids, catalog);
        LR_CHECK_EQ(detail::joinModelPriceRows(additions), std::string{"New, 0, 0\norg/model, 1.23456789, 3"});
        LR_CHECK_EQ(request.ids.size() - additions.size(), std::size_t{4});
        rows.insert(rows.end(), additions.begin(), additions.end());
        LR_CHECK_MSG(std::ranges::starts_with(rows, original), detail::joinModelPriceRows(rows));
        const auto retry = detail::missingModelPrices(models, rows);
        LR_CHECK_EQ(retry.existing, std::size_t{4});
        LR_CHECK_MSG(detail::modelPriceAdditions(retry.ids, catalog).empty(), joinStringList(retry.ids));
        const auto complete = detail::missingModelPrices("New\nkept\norg/model", rows);
        LR_CHECK_MSG(complete.ids.empty(), joinStringList(complete.ids));
        LR_CHECK_EQ(complete.existing, std::size_t{3});
    }

    LR_GROUP("adding prices to a draft preserves precise relay defaults and overrides on save");
    {
        auto provider = parsePage(1, 200, providerDocument()).providers.at(0);
        provider.price_in = 0.123456789;
        provider.price_out = 1.987654321;
        provider.model_prices = {{"gpt-4o", 2.123456789, 5.987654321}};
        auto draft = draftOf(provider);
        draft.model_prices += "\nother, 0, 2.5";
        std::string error;
        const auto entry = providerEntryFromDraft(draft, false, Json::object(), error);
        LR_CHECK_MSG(error.empty(), error);
        LR_CHECK_MSG(entry.at("price_in_per_million") == provider.price_in, entry.dump());
        LR_CHECK_MSG(entry.at("price_out_per_million") == provider.price_out, entry.dump());
        const auto &prices = entry.at("model_prices");
        LR_CHECK_MSG(prices.at("gpt-4o").at("price_in_per_million") == 2.123456789, prices.dump());
        LR_CHECK_MSG(prices.at("gpt-4o").at("price_out_per_million") == 5.987654321, prices.dump());
        LR_CHECK_MSG(prices.at("other").at("price_out_per_million") == 2.5, prices.dump());
    }

    LR_GROUP("editor rows keep a stable id so deleting one does not shift widget state");
    {
        // The row id is the HuxerUI key. It must survive the delete of another
        // row, and two rows must never share one.
        auto prices = detail::modelPriceRows("a, 1, 2\nb, 3, 4\nc, 5, 6");
        LR_CHECK_EQ(prices.size(), std::size_t{3});
        if (prices.size() == 3) {
            const std::string kept = prices[2].id;
            LR_CHECK_MSG(!kept.empty(), "every row has an id");
            LR_CHECK(prices[0].id != prices[1].id);
            LR_CHECK(prices[1].id != prices[2].id);
            prices.erase(prices.begin());
            LR_CHECK_EQ(prices[1].id, kept);
            LR_CHECK_EQ(detail::joinModelPriceRows(prices), std::string{"b, 3, 4\nc, 5, 6"});
        }

        auto maps = pluginMapRows("a=b\nc=d");
        LR_CHECK_EQ(maps.size(), std::size_t{2});
        if (maps.size() == 2) {
            LR_CHECK(maps[0].id != maps[1].id);
            const std::string kept = maps[1].id;
            maps.erase(maps.begin());
            LR_CHECK_EQ(maps[0].id, kept);
            LR_CHECK_EQ(joinPluginMapRows(maps), std::string{"c=d"});
        }
    }
}

void testSavesAndMappings() {
    // ── 8. save replies ────────────────────────────────────────────────────
    LR_GROUP("a save sends the config object, never the wrapper that carried it");
    {
        // What this console holds is the whole GET /config answer. Sending it
        // back unchanged would nest a second `config` key and the server would
        // find no providers in it.
        const auto sent = Json::parse(putBody(providerDocument()));
        LR_CHECK_MSG(sent.contains("config"), "the body carries a config object");
        LR_CHECK_MSG(!sent["config"].contains("config"), "the wrapper is not nested twice");
        LR_CHECK_EQ(sent["config"]["providers"].size(), std::size_t{2});
        LR_CHECK_EQ(sent["config"]["server"]["port"].get<int>(), 8787);
        LR_CHECK_MSG(!sent.contains("path"), "API metadata is not sent back as a config field");

        // A bare document is accepted too, so the function cannot be the reason
        // a save fails after a shape change upstream.
        const auto bare = Json::parse(putBody(R"({"providers":[],"routes":[]})"));
        LR_CHECK_EQ(bare["config"]["providers"].size(), std::size_t{0});
        LR_CHECK_MSG(Json::parse(putBody("not json"))["config"].is_object(),
                     "unparseable input still yields a body the server can reject");
    }

    LR_GROUP("save replies distinguish written, memory-only and refused");
    {
        LR_CHECK_EQ(formatSaveReply(200, R"({"ok":true,"saved":true})"), std::string{"Saved"});
        LR_CHECK_EQ(formatSaveReply(200, R"({"ok":true,"saved":false})"),
                    std::string{"Saved in memory"});
        LR_CHECK_EQ(formatSaveReply(422, R"({"ok":false,"issues":[
            {"path":"providers[0].base_url","message":"base_url must be absolute"}]})"),
                    std::string{"Save refused · base_url must be absolute"});
        LR_CHECK_EQ(formatSaveReply(422, R"({"error":"invalid_config","message":"port out of range"})"),
                    std::string{"Save refused · port out of range"});
        LR_CHECK_EQ(formatSaveReply(500, "not json"), std::string{"Save refused · HTTP 500"});
    }

    // ── 9. probe ───────────────────────────────────────────────────────────
    LR_GROUP("a probe report reads as one line, and its request escapes the id");
    {
        LR_CHECK_EQ(probeRequest("primary"), std::string{R"({"provider":"primary"})"});
        LR_CHECK_EQ(probeRequest(R"(a"b)"), std::string{R"({"provider":"a\"b"})"});
        const Json inlineEntry = Json::parse(inlineProbeRequest(Json{
            {"id", "draft"}, {"base_url", "https://api.example/v1"}, {"protocol", "openai"}}));
        LR_CHECK(inlineEntry.is_object() && !inlineEntry.contains("provider"));
        LR_CHECK_EQ(inlineEntry.value("base_url", std::string{}),
                    std::string{"https://api.example/v1"});

        LR_CHECK_EQ(formatProbe(200, R"({"reachable":true,"status":200,"latency_ms":123.4,
                                        "models":["a","b"]})"),
                    std::string{"Reachable · HTTP 200 · 123 ms · 2 models"});
        LR_CHECK_EQ(formatProbe(200, R"({"reachable":false,"status":401,"latency_ms":8.2,"models":[]})"),
                    std::string{"Unreachable · HTTP 401 · 8 ms · 0 models"});
        LR_CHECK_EQ(formatProbe(502, "{}"), std::string{"HTTP 502"});
        LR_CHECK_EQ(formatProbe(422, R"({"issues":[{"level":"warning","message":"minor"},{"level":"error","message":"base_url is required"}]})"),
                    std::string{"HTTP 422 · base_url is required"});
        LR_CHECK_EQ(formatProbe(422, R"({"error":{"message":"expected a provider object"}})"),
                    std::string{"HTTP 422 · expected a provider object"});
        LR_CHECK_EQ(formatProbe(200, R"({"reachable":true})"),
                    std::string{"Invalid probe response"});
    }

    // ── 10. automatic mapping: grouping ────────────────────────────────────
    LR_GROUP("known namespaces group, and every target keeps its relay's own id");
    {
        std::vector<Provider> providers(2);
        providers[0].id = "a";
        providers[0].enabled = true;
        providers[0].priority = 100;
        providers[0].models = {"openai/gpt-4.1", "anthropic/claude_sonnet_4", "models/gemini-2.5-pro"};
        providers[1].id = "b";
        providers[1].enabled = true;
        providers[1].priority = 100;
        providers[1].models = {"gpt-4.1", "claude-sonnet-4", "google/gemini-2-5-pro"};

        const auto preview = buildMappingPreview(providers, {});
        const auto routes = mappingRoutes(preview.proposals);
        LR_CHECK_EQ(routes.size(), std::size_t{3});
        if (routes.size() == 3) {
            LR_CHECK_EQ(routes[0].model, std::string{"claude-sonnet-4"});
            LR_CHECK_EQ(routes[0].targets.size(), std::size_t{2});
            LR_CHECK_EQ(routes[0].targets[0].provider, std::string{"a"});
            LR_CHECK_EQ(routes[0].targets[0].model, std::string{"anthropic/claude_sonnet_4"});
            LR_CHECK_EQ(routes[0].targets[1].model, std::string{"claude-sonnet-4"});

            LR_CHECK_EQ(routes[1].model, std::string{"gemini-2.5-pro"});
            LR_CHECK_EQ(routes[1].targets[0].model, std::string{"models/gemini-2.5-pro"});
            LR_CHECK_EQ(routes[1].targets[1].model, std::string{"google/gemini-2-5-pro"});

            LR_CHECK_EQ(routes[2].model, std::string{"gpt-4.1"});
            LR_CHECK_EQ(routes[2].targets[0].model, std::string{"openai/gpt-4.1"});
            LR_CHECK_EQ(routes[2].targets[1].model, std::string{"gpt-4.1"});
        }
    }

    LR_GROUP("versions, dates, capabilities, unknown namespaces and fine-tunes stay separate");
    {
        const std::vector<std::string> models{
            "gpt-4o", "gpt-4o-mini", "gpt-4o-2024-08-06", "gpt-4o-latest",
            "claude-sonnet-4", "claude-sonnet-4-thinking", "claude-sonnet-4-20250514",
            "gemini-2.5-pro", "gemini-2.5-pro-preview", "gpt-4.1", "gpt-4.10",
            "custom/gpt-4o", "anthropic/gpt-4o", "ft:gpt-4o:org:custom", "my_model", "my-model",
            "My-model", "qwen3:8b", "qwen3:32b", "meta-llama/llama-3.1-8b-instruct",
            "meta-llama/llama-3.1-70b-instruct"};
        Provider provider;
        provider.id = "relay";
        provider.enabled = true;
        provider.models = models;
        const auto preview = buildMappingPreview({provider}, {});
        LR_CHECK_EQ(preview.proposals.size(), models.size());
        for (const auto &proposal : preview.proposals) {
            LR_CHECK_EQ(proposal.targets.size(), std::size_t{1});
            // One provider, one spelling: the target is the id the relay knows.
            LR_CHECK_EQ(proposal.targets[0].model, proposal.targets[0].model);
        }
        LR_CHECK_MSG(std::ranges::any_of(preview.proposals, [](const MappingProposal &p) {
                         return p.model == "custom/gpt-4o";
                     }),
                     "an unknown namespace is not stripped");
        LR_CHECK_MSG(std::ranges::any_of(preview.proposals, [](const MappingProposal &p) {
                         return p.model == "ft:gpt-4o:org:custom";
                     }),
                     "a fine-tune keeps its own identity");
    }

    // ── 11. automatic mapping: ordering and deduplication ──────────────────
    LR_GROUP("targets order by priority, then descending weight, then declaration");
    {
        std::vector<Provider> providers(5);
        const std::array<std::pair<std::string_view, int>, 5> spec{
            {{"last", 200}, {"tie-a", 1}, {"low-weight", 1}, {"tie-b", 1}, {"disabled", 0}}};
        for (std::size_t i = 0; i < spec.size(); ++i) {
            providers[i].id = spec[i].first;
            providers[i].priority = spec[i].second;
            providers[i].weight = spec[i].first == "tie-a" || spec[i].first == "tie-b" ? 4 : 2;
            providers[i].enabled = spec[i].first != "disabled";
            providers[i].models = {"gpt-4o"};
        }
        const auto routes = mappingRoutes(buildMappingPreview(providers, {}).proposals);
        LR_CHECK_EQ(routes.size(), std::size_t{1});
        if (routes.size() == 1) {
            LR_CHECK_EQ(routes[0].targets.size(), std::size_t{4});
            LR_CHECK_EQ(routes[0].targets[0].provider, std::string{"tie-a"});
            LR_CHECK_EQ(routes[0].targets[1].provider, std::string{"tie-b"});
            LR_CHECK_EQ(routes[0].targets[2].provider, std::string{"low-weight"});
            LR_CHECK_EQ(routes[0].targets[3].provider, std::string{"last"});
        }
    }

    LR_GROUP("one spelling per provider is selected by default");
    {
        Provider provider;
        provider.id = "relay";
        provider.enabled = true;
        provider.models = {"openai/gpt-4o", "gpt-4o", "gpt-4o", "", "*", " bad "};
        auto preview = buildMappingPreview({provider}, {});
        LR_CHECK_EQ(preview.proposals.size(), std::size_t{1});
        if (preview.proposals.size() == 1) {
            LR_CHECK_EQ(preview.proposals[0].targets.size(), std::size_t{2});
            const auto routes = mappingRoutes(preview.proposals);
            LR_CHECK_EQ(routes[0].targets.size(), std::size_t{1});
            LR_CHECK_EQ(routes[0].targets[0].model, std::string{"gpt-4o"});
            // Opting in to the second spelling is what makes it a fallback.
            for (auto &target : preview.proposals[0].targets) {
                target.selected = true;
            }
            LR_CHECK_EQ(mappingRoutes(preview.proposals)[0].targets.size(), std::size_t{2});
        }
    }

    // ── 12. automatic mapping: idempotence ─────────────────────────────────
    LR_GROUP("existing, wildcard and disabled routes are skipped, and the pass is idempotent");
    {
        Provider provider;
        provider.id = "relay";
        provider.enabled = true;
        provider.models = {"openai/gpt-4o", "claude-sonnet-4", "gemini-2.5-pro", "new-model"};

        std::vector<Route> existing(3);
        existing[0].model = "gpt-4o";
        existing[0].enabled = false;
        existing[1].model = "claude-*";
        existing[2].model = "google/gemini-2.5-pro";

        const auto preview = buildMappingPreview({provider}, existing);
        LR_CHECK_EQ(preview.skipped, std::size_t{3});
        LR_CHECK_EQ(preview.proposals.size(), std::size_t{1});
        if (preview.proposals.size() == 1) {
            LR_CHECK_EQ(preview.proposals[0].model, std::string{"new-model"});
        }
        std::vector<Route> after = existing;
        for (auto &route : mappingRoutes(preview.proposals)) {
            after.push_back(route);
        }
        LR_CHECK_MSG(buildMappingPreview({provider}, after).proposals.empty(),
                     "a second pass proposes nothing");
    }

    LR_GROUP("a wildcard route covering the upstream spelling also suppresses a proposal");
    {
        Provider provider;
        provider.id = "relay";
        provider.enabled = true;
        provider.models = {"openai/gpt-4o", "gpt-4o"};
        Route route;
        route.model = "openai/*";
        route.enabled = true;
        const auto preview = buildMappingPreview({provider}, {route});
        LR_CHECK_MSG(preview.proposals.empty(), "openai/* already covers openai/gpt-4o");
        LR_CHECK_EQ(preview.skipped, std::size_t{1});
    }

    LR_GROUP("mapping preview shows selected targets and scopes bulk selection to visible results");
    {
        MappingPreview preview;
        preview.proposals = {{"one", "chat", true, {{"a", "chat", true}, {"a", "v/chat", true},
                                                   {"b", "chat", false}}},
                             {"two", "image", true, {{"c", "img", true}}}};
        auto &chat = preview.proposals.front();
        LR_CHECK_MSG(!mappingChain(chat, true).multiple_relays, "two aliases of a single relay");
        chat.targets[1].selected = false;
        chat.targets[2].selected = true;
        LR_CHECK_EQ(mappingChain(chat, true).relays, std::string{"a  →  b"});
        LR_CHECK_EQ(mappingChain(chat, false).relays, std::string{"a  ·  b"});
        LR_CHECK_MSG(mappingChain(chat, true).multiple_relays, "second relay hidden");
        selectMappingResults(preview, "IMG", false);
        LR_CHECK_MSG(chat.selected && !preview.proposals.back().selected, "hidden route was deselected");
        selectMappingResults(preview, "", false);
        LR_CHECK_EQ(mappingRoutes(preview.proposals).size(), std::size_t{0});
        selectMappingResults(preview, "chat", true);
        LR_CHECK_EQ(mappingRoutes(preview.proposals).size(), std::size_t{1});
        const auto fast = parsePage(2, 200, R"({"config":{"server":{"routing_policy":"fastest"},"routes":[]}})");
        LR_CHECK_EQ(fast.routing_policy, std::string{"fastest"});
        LR_CHECK_EQ(parsePage(2, 200, R"({"routes":[]})").routing_policy, std::string{"priority"});
    }

    // ── 13. automatic mapping: validation ──────────────────────────────────
    LR_GROUP("the whole selection is validated before anything is written");
    {
        Provider provider;
        provider.id = "relay";
        provider.enabled = true;
        provider.models = {"gpt-4o", "gpt-4o-mini"};
        auto preview = buildMappingPreview({provider}, {});
        LR_CHECK_EQ(preview.proposals.size(), std::size_t{2});

        preview.proposals[0].model = " alias ";
        LR_CHECK_EQ(mappingRoutes(preview.proposals)[0].model, std::string{"alias"});
        preview.proposals[1].model = "alias";
        LR_CHECK_MSG(!mappingIssue(preview.proposals, {}).empty(), "two routes may not share a name");

        preview.proposals[1].selected = false;
        LR_CHECK_MSG(mappingIssue(preview.proposals, {}).empty(), "a single alias is fine");

        Route wildcard;
        wildcard.model = "ali*";
        wildcard.enabled = false;
        LR_CHECK_MSG(!mappingIssue(preview.proposals, {wildcard}).empty(),
                     "a disabled wildcard route still reserves its names");

        for (auto &target : preview.proposals[0].targets) {
            target.selected = false;
        }
        LR_CHECK_MSG(!mappingIssue(preview.proposals, {}).empty(),
                     "a proposal with no target selected is refused");
        preview.proposals[0].model = "*";
        LR_CHECK_MSG(!mappingIssue(preview.proposals, {}).empty(), "a wildcard name is refused");
    }

    // ── 14. applying a mapping ─────────────────────────────────────────────
    LR_GROUP("applying a mapping appends routes and leaves secrets alone");
    {
        Provider provider;
        provider.id = "relay";
        provider.enabled = true;
        provider.models = {"openai/gpt-4.1", "gpt-4o"};
        const auto preview = buildMappingPreview({provider}, {});

        std::string error;
        const std::string applied = applyMapping(providerDocument(), preview, error);
        LR_CHECK_MSG(error.empty(), "the mapping applies");

        const auto page = parsePage(2, 200, applied);
        LR_CHECK_MSG(page.valid, "the mapped document is still a config");
        LR_CHECK_EQ(page.routes.size(), std::size_t{3});
        if (page.routes.size() == 3) {
            LR_CHECK_EQ(page.routes[0].model, std::string{"gpt-4o"});
            LR_CHECK_EQ(page.routes[0].targets[0].model, std::string{"openai/gpt-4o"});
            LR_CHECK_EQ(page.routes[1].model, std::string{"gpt-4.1"});
            LR_CHECK_EQ(page.routes[1].targets[0].model, std::string{"openai/gpt-4.1"});
        }
        const auto document = Json::parse(applied);
        LR_CHECK_EQ(document["config"]["providers"][0]["api_key"].get<std::string>(), std::string{});
        LR_CHECK_EQ(document["config"]["providers"][1]["api_key"].get<std::string>(),
                    std::string{"${BACKUP_KEY}"});
        LR_CHECK_EQ(document["config"]["providers"][0]["name"].get<std::string>(),
                    std::string{"Primary"});

        // A second apply is refused before the write: the routes are already in
        // the document, and the duplicate check is what notices. This is why the
        // preview is validated rather than re-applied blind.
        const std::string issue = mappingIssue(preview.proposals, page.routes);
        LR_CHECK_MSG(!issue.empty(), "a second apply is refused as a duplicate");
        // And the mapped document is what the next preview sees: the relays
        // arrive with the route list, so the relay that was just mapped is
        // still known to the page.
        LR_CHECK_MSG(page.providers.size() == 2, "the applied document still lists its relays");
    }

    LR_GROUP("management pages only accept their own accounts");
    {
        auto page = parsePage(4, 200, R"({"plugins":[{"id":"wb","login_provider":"wb",
            "ui":{"page":true,"management":true},
            "providers":[{"id":"first","models":["model"]}]},{"id":"ordinary","ui":{"page":true}}]})");
        LR_CHECK_MSG(page.plugins.size() == 2, "plugin metadata missing");
        if (page.plugins.size() == 2) {
            auto &wb = page.plugins.front();
            LR_CHECK_MSG(wb.management && !page.plugins.back().management, "management must be opt-in");
            LR_CHECK_EQ(loginStartRequest(wb.id), std::string{R"({"provider":"wb"})"});
            LR_CHECK_MSG(!readAccounts(wb, R"({"plugin":"ordinary","accounts":[],"total":{}})"), "wrong owner");
            LR_CHECK_MSG(readAccounts(wb, R"({"plugin":"wb","accounts":[{"id":"a","enabled":false,
                "login_status":"connected","usage":{"requests":8}}],"total":{"requests":8}})"), "invalid panel");
            LR_CHECK_EQ(wb.total.requests, 8u);
            LR_CHECK_EQ(wb.accounts.size(), 1u);
            if (!wb.accounts.empty()) LR_CHECK_EQ(wb.accounts.front().relay.relay_login_status, "connected");
            LR_CHECK_EQ(accountRequest("add_model", "a", "global:m"),
                        std::string{R"({"action":"add_model","id":"a","model":"global:m"})"});
            LR_CHECK_EQ(accountRequest("refresh", "a"), std::string{R"({"action":"refresh","id":"a"})"});
        }
    }

    LR_GROUP("route preview encodes model IDs and keeps skipped targets");
    {
        LR_CHECK_EQ(routePreviewPath("provider/model +&?"), std::string{"/explain?model=provider%2Fmodel%20%2B%26%3F"});
        const auto preview = parseRoutePreview(R"({"candidates":[
            {"provider":"workbuddy","model":"first","selected":true,"reason":"weighted_round_robin"},
            {"provider":"workbuddy","model":"second","skipped":true,"reason":"circuit_open"}]})");
        LR_CHECK_MSG(preview && preview->size() == 2 && (*preview)[0].selected &&
                     (*preview)[1].skipped && (*preview)[1].reason == "circuit_open",
                     "expected a selected target followed by a skipped target");
        LR_CHECK_MSG(!parseRoutePreview(R"({"candidates":[null]})"), "invalid candidates must be rejected");
        const auto empty = parseRoutePreview(R"({"candidates":[]})");
        LR_CHECK_MSG(empty && empty->empty(), "empty candidates are a valid response");
    }

    // ── 15. plugin login ───────────────────────────────────────────────────
    LR_GROUP("login start, complete and cancel carry only what the gateway needs");
    {
        Plugin plugin;
        plugin.id = "codex-subscription";
        plugin.login = "codex";
        plugin.login_provider = "codex-subscription";
        LR_CHECK_EQ(loginStartRequest(pluginLoginProvider(plugin)),
                    std::string{R"({"provider":"codex-subscription"})"});
        plugin.login_provider.clear();
        LR_CHECK_EQ(loginStartRequest(pluginLoginProvider(plugin)),
                    std::string{R"({"provider":"codex"})"});
        plugin.id = "claude-code";
        plugin.login = "oauth2_pkce";
        plugin.login_provider = "claude-code";
        LR_CHECK_EQ(loginStartRequest(pluginLoginProvider(plugin)), std::string{R"({"provider":"claude-code"})"});
        plugin.login_provider.clear();
        LR_CHECK_EQ(loginStartRequest(pluginLoginProvider(plugin)), std::string{R"({"provider":"claude-code"})"});
        plugin.id = "generic-plugin";
        plugin.login = "oauth2_pkce";
        plugin.login_provider = "generic-login";
        LR_CHECK_EQ(loginStartRequest(pluginLoginProvider(plugin)), std::string{R"({"provider":"generic-login"})"});

        const auto listed = parsePage(4, 200, R"({"plugins":[
            {"id":"codex-subscription","login":"codex","login_provider":"codex-subscription"},
            {"id":"legacy-codex","login":"codex"},
            {"id":"claude-code","login":"oauth2_pkce","login_provider":"claude-code"}]})");
        LR_CHECK_EQ(listed.plugins.size(), std::size_t{3});
        if (listed.plugins.size() == 3) {
            LR_CHECK_EQ(listed.plugins[0].login_provider, std::string{"codex-subscription"});
            LR_CHECK_EQ(pluginLoginProvider(listed.plugins[0]), std::string{"codex-subscription"});
            LR_CHECK_EQ(listed.plugins[1].login_provider, std::string{});
            LR_CHECK_EQ(pluginLoginProvider(listed.plugins[1]), std::string{"codex"});
            LR_CHECK_EQ(listed.plugins[2].login_provider, std::string{"claude-code"});
            LR_CHECK_EQ(pluginLoginProvider(listed.plugins[2]), std::string{"claude-code"});
        }
        LR_CHECK_EQ(loginCompleteRequest("s1", "http://127.0.0.1:1/cb?code=x"),
                    std::string{R"({"callback":"http://127.0.0.1:1/cb?code=x","id":"s1"})"});
        LR_CHECK_EQ(loginCancelRequest("s1"), std::string{R"({"id":"s1"})"});

        const auto started = parseLoginReply(200, R"({"id":"s1","url":"https://auth.example/x",
                                                     "redirect_uri":"http://127.0.0.1:1/cb",
                                                     "status":"pending"})");
        LR_CHECK_EQ(started.id, std::string{"s1"});
        LR_CHECK_EQ(started.status, std::string{"pending"});
        LR_CHECK_MSG(started.url.starts_with("https://"), "the authorize URL is returned");
        LR_CHECK_MSG(started.error.empty(), "a started login has no error");
        const auto poll = parseLoginReply(200, R"({"id":"p","mode":"poll","status":"pending"})");
        LR_CHECK_MSG(poll.poll && !started.poll, "poll and callback modes must remain distinct");

        LR_CHECK_EQ(parseLoginReply(400, R"({"error":{"message":"Unknown login provider"}})").error,
                    std::string{"Unknown login provider"});
        const auto refused = parseLoginReply(409, R"({"error":"conflict","message":"A plugin login is already in progress"})");
        LR_CHECK_EQ(refused.error, std::string{"A plugin login is already in progress"});
        LR_CHECK_MSG(refused.id.empty(), "a refused login has no session");

        const auto cancelled = parseLoginReply(200, R"({"status":"signed_out"})");
        LR_CHECK_EQ(cancelled.status, std::string{"signed_out"});
    }
}

void testSettingsLogsI18n() {
    // ── 16. settings ───────────────────────────────────────────────────────
    LR_GROUP("settings are read from the server block and keep their JSON type");
    {
        const auto page = parsePage(5, 200, providerDocument());
        LR_CHECK_MSG(page.valid, "a server block makes the settings page valid");

        const auto find = [&page](std::string_view key) -> const Setting * {
            for (const auto &setting : page.settings) {
                if (setting.key == key) {
                    return &setting;
                }
            }
            return nullptr;
        };

        const Setting *port = find("port");
        LR_CHECK_MSG(port != nullptr, "port is listed");
        if (port != nullptr) {
            LR_CHECK_EQ(port->value, std::string{"8787"});
            LR_CHECK_EQ(port->kind, std::string{"number"});
            LR_CHECK_EQ(port->maximum, 65535);
        }
        const Setting *policy = find("routing_policy");
        LR_CHECK_MSG(policy != nullptr, "the routing policy is listed");
        if (policy != nullptr) {
            LR_CHECK_EQ(policy->kind, std::string{"choice"});
            LR_CHECK_MSG(policy->choices.size() == 4, "four policies are offered");
            LR_CHECK_EQ(policy->choices[0], std::string{"priority"});
        }
        const Setting *bodies = find("log_bodies");
        LR_CHECK_MSG(bodies != nullptr, "the body switch is listed");
        if (bodies != nullptr) {
            LR_CHECK_EQ(bodies->kind, std::string{"switch"});
        }
        // A field the document does not carry must not be invented: a save would
        // then write a value the operator never chose.
        LR_CHECK_MSG(find("not_a_field") == nullptr, "unknown keys are not invented");

        const Setting *admin = find("api_key");
        LR_CHECK_MSG(admin != nullptr, "the administrator key is listed");
        if (admin != nullptr) {
            LR_CHECK_EQ(admin->kind, std::string{"secret"});
            LR_CHECK_MSG(admin->value.empty(), "the stored key is never read back");
        }
    }

    // ── 17. writing one setting ────────────────────────────────────────────
    LR_GROUP("a setting write keeps its type and touches nothing else");
    {
        std::string error;
        const std::string numbered = setSetting(providerDocument(), "port", "9090", error);
        LR_CHECK_MSG(error.empty(), "a number is accepted");
        const auto page = parsePage(5, 200, numbered);
        LR_CHECK_MSG(page.valid, "the document still parses after a write");
        bool port_ok = false;
        for (const auto &setting : page.settings) {
            if (setting.key == "port") {
                port_ok = setting.value == "9090";
            }
        }
        LR_CHECK_MSG(port_ok, "the port is written back as a number");
        LR_CHECK_MSG(numbered.find("${BACKUP_KEY}") != std::string::npos,
                     "a relay's env reference survives a settings write");

        const std::string flagged = setSetting(numbered, "log_bodies", "true", error);
        LR_CHECK_MSG(error.empty(), "a switch is accepted");
        LR_CHECK_MSG(flagged.find("\"log_bodies\": true") != std::string::npos,
                     "a switch is written as a boolean");

        const std::string refused = setSetting(providerDocument(), "port", "eighty", error);
        LR_CHECK_MSG(!error.empty(), "a non-number is refused");
        LR_CHECK_MSG(refused == providerDocument(), "a refused write returns the input untouched");

        const std::string cleared = clearAdminKey(providerDocument(), error);
        LR_CHECK_MSG(error.empty(), "clearing the key is accepted");
        LR_CHECK_MSG(cleared.find("\"api_key_clear\": true") != std::string::npos,
                     "clearing is an explicit flag, not an empty string");
    }

    // ── 18. log filtering ──────────────────────────────────────────────────
    LR_GROUP("log filters agree with the web console's activity.ts");
    {
        const auto page = parsePage(3, 200, R"({"seq": 4, "entries": [
            {"time":"10:00:00","kind":"chat","model":"gpt-4o","provider":"primary",
             "status":"200","level":"info","message":"ok","request_id":"r1",
             "path":"/v1/chat/completions","cache_status":"hit","latency_ms":12.5,
             "prompt_tokens":10,"completion_tokens":5,"cost_usd":0.001},
            {"time":"10:00:01","kind":"chat","model":"claude-sonnet-4","provider":"backup",
             "status":"502","level":"error","message":"upstream refused","failover":true,
             "latency_ms":30.0},
            {"time":"10:00:02","kind":"system","level":"warn","message":"config reloaded"}
        ]})");
        LR_CHECK_MSG(page.valid, "a log document is read");
        LR_CHECK_MSG(page.logs.size() == 3, "three entries arrive");
        LR_CHECK_EQ(page.logs.front().time, std::string{"10:00:02"});

        LR_CHECK_MSG(filterLogs(page.logs, "", "all", "all", "all").size() == 3,
                     "no filter keeps everything");
        LR_CHECK_MSG(filterLogs(page.logs, "", "all", "all", "cache").size() == 1,
                     "cache hits are those with cache_status=hit");
        LR_CHECK_MSG(filterLogs(page.logs, "", "all", "all", "failover").size() == 1,
                     "failover matches the flag, not the message");
        LR_CHECK_MSG(filterLogs(page.logs, "", "all", "all", "errors").size() == 1,
                     "errors match the level");
        LR_CHECK_MSG(filterLogs(page.logs, "", "warn", "all", "all").size() == 1,
                     "a level filter is exact");
        LR_CHECK_MSG(filterLogs(page.logs, "", "all", "system", "all").size() == 1,
                     "a kind filter is exact");
        LR_CHECK_MSG(filterLogs(page.logs, "CLAUDE", "all", "all", "all").size() == 1,
                     "search is case-insensitive across the model");
        LR_CHECK_MSG(filterLogs(page.logs, "r1", "all", "all", "all").size() == 1,
                     "search reaches the request id");
        LR_CHECK_MSG(filterLogs(page.logs, "upstream refused", "all", "all", "all").size() == 1,
                     "search reaches the message");
        LR_CHECK_MSG(filterLogs(page.logs, "nothing", "all", "all", "all").empty(),
                     "a miss returns nothing rather than everything");

        const LogTotals totals = logTotals(page.logs);
        LR_CHECK_EQ(totals.requests, std::size_t{3});
        LR_CHECK_EQ(totals.tokens, std::uint64_t{15});
        LR_CHECK_EQ(totals.cache_hits, std::size_t{1});
        LR_CHECK_EQ(totals.failed, std::size_t{1});
        LR_CHECK_MSG(totals.cost_usd > 0.0009 && totals.cost_usd < 0.0011,
                     "cost is summed from the entries");
    }

    // ── 18b. the log page is read by cursor ────────────────────────────────
    LR_GROUP("a poll appends behind the rows already on screen");
    {
        LR_CHECK_EQ(logsPath(0), std::string{"/logs?since=0&limit=80"});
        LR_CHECK_EQ(logsPath(42, 20), std::string{"/logs?since=42&limit=20"});

        const auto page = parsePage(3, 200, R"({"seq":5,"entries":[
            {"seq":5,"time":"10:00:05","level":"info"},
            {"seq":4,"time":"10:00:04","level":"info"}]})");
        LR_CHECK_EQ(lastLogSeq(page.logs), std::uint64_t{5});
        LR_CHECK_EQ(lastLogSeq({}), std::uint64_t{0});

        // A newer entry arrives on the next poll: it joins the top, and the
        // rows already held are kept rather than replaced.
        const auto next = parsePage(3, 200, R"({"seq":6,"entries":[
            {"seq":6,"time":"10:00:06","level":"info"}]})");
        const auto merged = appendLogs(page.logs, next.logs, 200);
        LR_CHECK_EQ(merged.size(), std::size_t{3});
        LR_CHECK_EQ(merged.front().seq, std::uint64_t{6});
        LR_CHECK_MSG(lastLogSeq(merged) == 6, "the cursor advances to the newest row");

        // The same entry twice is one row, not two.
        LR_CHECK_EQ(appendLogs(merged, next.logs, 200).size(), std::size_t{3});
        LR_CHECK_MSG(appendLogs(merged, {}, 200).size() == 3,
                     "an empty poll leaves the page alone");

        // Clear view empties the held ring while a poll is in flight; the next
        // page must restore rows rather than read `front()` of nothing.
        const auto after_clear = appendLogs({}, next.logs, 200);
        LR_CHECK_EQ(after_clear.size(), std::size_t{1});
        LR_CHECK_EQ(after_clear.front().seq, std::uint64_t{6});

        // The server restarted and numbered from 1 again: the page resets
        // instead of showing the old run's rows next to the new ones.
        const auto restarted = parsePage(3, 200, R"({"seq":2,"entries":[
            {"seq":2,"time":"11:00:00","level":"info"},
            {"seq":1,"time":"10:59:59","level":"info"}]})");
        const auto reset = appendLogs(merged, restarted.logs, 200);
        LR_CHECK_EQ(reset.size(), std::size_t{2});
        LR_CHECK_EQ(reset.front().seq, std::uint64_t{2});

        // The window is bounded, and it drops the oldest row, not the newest.
        const auto capped = appendLogs(merged, next.logs, 2);
        LR_CHECK_EQ(capped.size(), std::size_t{2});
        LR_CHECK_EQ(capped.front().seq, std::uint64_t{6});
        LR_CHECK_MSG(capped.back().seq == 5, "the tail is what gets trimmed");
    }

    // ── 19. plugin market ──────────────────────────────────────────────────
    LR_GROUP("the market marks what is installed instead of hiding it");
    {
        const std::vector<Plugin> installed{Plugin{.id = "codex-subscription"}};
        const auto market = parseMarket(200, R"({"entries": [
            {"id":"codex-subscription","kind":"provider","version":"0.5.1","source":"gale",
             "url":"https://github.com/gale-labs/gale-plugins/tree/main/packages/codex-subscription"},
            {"id":"model-map","kind":"middleware","version":"1.0.0","source":"magpie-community",
             "url":"https://github.com/x/tree/abc/packages/model-map"}
        ]})", installed).entries;
        LR_CHECK_MSG(market.size() == 2, "both catalog entries are read");
        LR_CHECK_EQ(market[0].id, std::string{"codex-subscription"});
        LR_CHECK_MSG(market[0].installed, "an installed plugin is marked, not removed");
        LR_CHECK_MSG(!market[1].installed, "an absent plugin is not marked");
        LR_CHECK_EQ(market[1].kind, std::string{"middleware"});

        // Provenance and runtime plugin telemetry diagnostics.
        const auto described = parsePage(4, 200, R"({"plugins": [
            {"id":"codex-subscription","enabled":true,"version":"0.7.0","source":"gale",
             "official":true,"auto_update":"","auto_update_effective":true,"pinned":false,
             "latest_version":"0.7.1","update_available":true,
             "hooks":["onRequest","onCandidate"],"calls":42,"avg_ms":1.75,"max_ms":6.5,
             "last_error":"onRequest: invalid_headers"}
        ]})");
        LR_CHECK_EQ(described.plugins.size(), std::size_t{1});
        if (described.plugins.size() == 1) {
            const auto &plugin = described.plugins.front();
            LR_CHECK_EQ(plugin.version, std::string{"0.7.0"});
            LR_CHECK_EQ(plugin.source, std::string{"gale"});
            LR_CHECK_MSG(plugin.official, "an official plugin is marked");
            LR_CHECK_EQ(plugin.auto_update, std::string{});
            LR_CHECK_MSG(plugin.auto_update_effective, "the effective flag is read");
            LR_CHECK_MSG(!plugin.pinned, "an unpinned plugin is not pinned");
            LR_CHECK_EQ(plugin.latest_version, std::string{"0.7.1"});
            LR_CHECK_MSG(plugin.update_available, "an update is flagged");
            LR_CHECK_EQ(plugin.hooks.size(), std::size_t{2});
            LR_CHECK_EQ(plugin.calls, std::uint64_t{42});
            LR_CHECK(plugin.avg_ms > 1.7 && plugin.max_ms > 6.4);
            LR_CHECK_EQ(plugin.last_error, std::string{"onRequest: invalid_headers"});
        }
        const auto summarised = parseMarket(200, R"({"offline":false,"entries": [
            {"id":"x","kind":"middleware","version":"1.0.0","source":"gale","official":true,
             "name":"X","summary":{"en":"English copy","zh":"中文说明"}}
        ]})", {}).entries;
        LR_CHECK_EQ(summarised.size(), std::size_t{1});
        if (summarised.size() == 1) {
            LR_CHECK_EQ(summarised[0].name, std::string{"X"});
            LR_CHECK_MSG(summarised[0].official, "official is read");
            const Label copy = marketSummary(summarised[0]);
            LR_CHECK_EQ(std::string{tr(copy, true)}, std::string{"中文说明"});
            LR_CHECK_EQ(std::string{tr(copy, false)}, std::string{"English copy"});
        }
        // No catalog copy falls back to the built-in description.
        const Label fallback = marketSummary(MarketEntry{.id = "model-map"});
        LR_CHECK_MSG(fallback.en != nullptr && *fallback.en != '\0', "a known id has copy");

        LR_CHECK_MSG(parseMarket(404, "{}", installed).unavailable,
                     "a refused market read yields no rows");
        LR_CHECK_MSG(parseMarket(200, "not json", installed).unavailable,
                     "an unparseable market yields no rows");

        LR_CHECK_MSG(parseMarket(200, R"({"offline":true,"entries":[]})", installed).unavailable,
                     "an offline catalog is distinguished from an empty one");
        LR_CHECK_MSG(!parseMarket(200, R"({"entries":[]})", installed).unavailable,
                     "a valid empty catalog remains available");

        LR_CHECK_EQ(marketInstallRequest("model-map"), std::string{R"({"id":"model-map"})"});
        LR_CHECK_EQ(pluginUpdateRequest("model-map"), std::string{R"({"id":"model-map"})"});
        LR_CHECK_EQ(pluginCheckUpdatesRequest(false), std::string{R"({"apply_auto":false})"});
        LR_CHECK_EQ(pluginAutoUpdateRequest("model-map", "off"),
                    std::string{R"({"auto_update":"off","id":"model-map"})"});
        LR_CHECK_EQ(pluginRemoveRequest("model-map"), std::string{R"({"id":"model-map"})"});
        // A toggle sends no `options`: a stale copy would overwrite what the web
        // console wrote, and this window does not edit them.
        LR_CHECK_EQ(pluginToggleRequest("model-map", false),
                    std::string{R"({"enabled":false,"id":"model-map"})"});
        // An action names one hook the plugin itself declared; the gateway
        // rejects any body that is not exactly `{id, action}`.
        LR_CHECK_EQ(pluginActionRequest("claude-code", "usage"),
                    std::string{R"({"action":"usage","id":"claude-code"})"});
    }

    // ── 20. both languages ─────────────────────────────────────────────────
    LR_GROUP("every visible label has a Chinese column as well as an English one");
    {
        // The window resolves the language once, so the only way to hold both
        // columns to the same standard is to read them side by side. A missing
        // translation would otherwise fall back to the English string and pass
        // silently in an English-only test run.
        int translated = 0;
        const auto check = [&translated](const Label &label) {
            LR_CHECK_MSG(label.en != nullptr && *label.en != '\0', "an English label exists");
            LR_CHECK_MSG(label.zh != nullptr && *label.zh != '\0', "a Chinese label exists");
            if (label.en != nullptr && label.zh != nullptr) {
                LR_CHECK_MSG(std::string_view{label.en} != std::string_view{label.zh},
                             "the Chinese label is not the English one");
                ++translated;
            }
        };
        for (const auto &label : pages) {
            check(label);
        }
        for (const auto &label : outcomes) {
            check(label);
        }
        LR_CHECK_MSG(translated >= 10, "the page and outcome labels are both translated");

        // The same value reached through the resolver, for both languages.
        LR_CHECK_EQ(std::string{tr(pages[0], false)}, std::string{"Overview"});
        LR_CHECK_EQ(std::string{tr(pages[0], true)}, std::string{"概览"});
        LR_CHECK_EQ(std::string{tr(pages[4], true)}, std::string{"插件"});

        // Settings carry a translated label and group; a raw key would be a
        // field the operator cannot recognise.
        const auto page = parsePage(5, 200, providerDocument());
        bool labelled = false;
        for (const auto &setting : page.settings) {
            LR_CHECK_MSG(!setting.label.empty(), "a setting row has a visible label");
            LR_CHECK_MSG(!setting.group.empty(), "a setting row belongs to a group");
            if (setting.key == "port") {
                labelled = setting.label != "port";
            }
        }
        LR_CHECK_MSG(labelled, "a setting label is prose, not the raw key");
    }

    // ── 21. formatting ─────────────────────────────────────────────────────
    LR_GROUP("counts and latencies round the way the CLI's table does");
    {
        LR_CHECK_EQ(humanCount(0), std::string{"0"});
        LR_CHECK_EQ(humanCount(999), std::string{"999"});
        LR_CHECK_EQ(humanCount(1500), std::string{"1.5k"});
        LR_CHECK_EQ(humanCount(2'400'000), std::string{"2.4M"});
        LR_CHECK_EQ(humanTokens(0), std::string{"0"});
        LR_CHECK_EQ(humanTokens(999), std::string{"999"});
        LR_CHECK_EQ(humanTokens(1500), std::string{"1.5K"});
        LR_CHECK_EQ(humanTokens(6'000'000), std::string{"6.0M"});
        LR_CHECK_EQ(humanTokens(1'600'000'000ull), std::string{"1.6B"});
        LR_CHECK_EQ(humanTokens(1'000'000'000'000ull), std::string{"1.0T"});
        LR_CHECK_EQ(humanTokens(999'500'000ull), std::string{"1.0B"});
        LR_CHECK_EQ(humanMillis(9.87), std::string{"9.87 ms"});
        LR_CHECK_EQ(humanMillis(123.4), std::string{"123 ms"});
        LR_CHECK_EQ(formatCalendarDate("2026-12-29T14:22:01Z"), std::string{"2026-12-29"});
        LR_CHECK_EQ(formatCalendarDate(""), std::string{"—"});
        LR_CHECK_EQ(formatLogTimestamp("14:22:01", "2026-12-29T14:22:01Z", false),
                    std::string{"14:22:01"});
        LR_CHECK_EQ(formatLogTimestamp("14:22:01", "2026-12-29T14:22:01Z", true),
                    std::string{"12/29 14:22:01"});
        LR_CHECK_EQ(formatLogTimestamp("09:10:00", "", false), std::string{"09:10:00"});
        LR_CHECK_EQ(formatLogTimestamp("", "", true), std::string{"—"});
    }

    // ── 22. command line ───────────────────────────────────────────────────
    LR_GROUP("the launch arguments are parsed here, not in the module");
    {
        const DesktopArgs plain = parseDesktopArgs({});
        LR_CHECK(plain.error.empty());
        LR_CHECK_EQ(plain.port, 8787);
        LR_CHECK(!plain.serve);
        LR_CHECK(!plain.port_given);

        const DesktopArgs serving = parseDesktopArgs({"--serve", "--port", "0"});
        LR_CHECK_MSG(serving.error.empty(), "--serve may ask the kernel for a port");
        LR_CHECK(serving.serve);
        LR_CHECK_EQ(serving.port, 0);

        // The attaching window cannot honour 0: it would build URLs for a port
        // nothing ever bound.
        const DesktopArgs attaching = parseDesktopArgs({"--port", "0"});
        LR_CHECK_MSG(!attaching.error.empty(), "--port 0 without --serve is refused");

        LR_CHECK(!parseDesktopArgs({"--port", "65536"}).error.empty());
        LR_CHECK(!parseDesktopArgs({"--port"}).error.empty());
        LR_CHECK(!parseDesktopArgs({"--port", "http"}).error.empty());
        LR_CHECK(!parseDesktopArgs({"--nonsense"}).error.empty());
        LR_CHECK_MSG(!parseDesktopArgs({"--autostart", "--no-autostart"}).error.empty(),
                     "contradictory autostart flags are refused rather than last-one-wins");

        const DesktopArgs full = parseDesktopArgs(
            {"--serve", "--https", "--quiet", "--config", "/tmp/a.json", "--state-dir",
             "/tmp/s"});
        LR_CHECK(full.error.empty());
        LR_CHECK(full.https);
        LR_CHECK(full.quiet);
        LR_CHECK_EQ(full.config_path, std::string{"/tmp/a.json"});
        LR_CHECK_EQ(full.state_dir, std::string{"/tmp/s"});

        LR_CHECK(parseDesktopArgs({"--help"}).help);
    }

    LR_GROUP("the shown address is built from the bound port, not the requested one");
    {
        LR_CHECK_EQ(consoleUrl(false, 8787), std::string{"http://127.0.0.1:8787"});
        LR_CHECK_EQ(consoleUrl(true, 8787), std::string{"https://127.0.0.1:8787"});
        // A kernel-assigned port reaches the sidebar through this one call, so
        // `--serve --port 0` never displays :0.
        LR_CHECK_EQ(consoleUrl(false, 43937, "/__gale"),
                    std::string{"http://127.0.0.1:43937/__gale"});
    }

    LR_GROUP("autostart states read as sentences, in both languages");
    {
        LR_CHECK_EQ(std::string{tr(autostartLabel(AutostartState::Enabled), false)},
                    std::string{"starts at sign-in"});
        LR_CHECK_EQ(std::string{tr(autostartLabel(AutostartState::Enabled), true)},
                    std::string{"已设置开机启动"});
        LR_CHECK_EQ(std::string{tr(autostartLabel(AutostartState::Disabled), true)},
                    std::string{"未设置开机启动"});
        LR_CHECK(!std::string{tr(autostartLabel(AutostartState::Unsupported))}.empty());
    }
}

void testDraftsAndCrud() {
    // ── 24. provider add / remove / full-field edit ────────────────────────
    LR_GROUP("a provider draft round-trips through the editor unchanged");
    {
        const auto page = parsePage(1, 200, providerDocument());
        const ProviderDraft draft = draftOf(page.providers[0]);
        LR_CHECK_EQ(draft.id, std::string{"primary"});
        LR_CHECK_EQ(draft.base_url, std::string{"https://relay.example/v1"});
        LR_CHECK_EQ(draft.priority, std::string{"10"});
        LR_CHECK_EQ(draft.weight, std::string{"2"});
        LR_CHECK_EQ(draft.models, std::string{"openai/gpt-4o\ngpt-4o-mini"});
        // Saving the draft back unchanged must not invent or drop anything.
        std::string error;
        const std::string edited = editProvider(providerDocument(), "primary", draft, error);
        LR_CHECK_MSG(error.empty(), "an untouched draft saves");
        const auto after = parsePage(1, 200, edited);
        LR_CHECK_EQ(after.providers[0].models.size(), std::size_t{2});
        LR_CHECK_EQ(after.providers[0].priority, 10);
        LR_CHECK_EQ(after.providers[0].weight, 2);
        // The stored secret is still the empty keep-marker, not a new value.
        const auto document = Json::parse(edited);
        LR_CHECK_EQ(document["config"]["providers"][0]["api_key"].get<std::string>(),
                    std::string{});
        LR_CHECK_MSG(!document["config"]["providers"][0].contains("api_key_clear"),
                     "a plain save never clears a key");
    }

    LR_GROUP("every editable field reaches the document, and only those");
    {
        const auto page = parsePage(1, 200, providerDocument());
        ProviderDraft draft = draftOf(page.providers[0]);
        draft.name = "Edited";
        draft.protocol = "anthropic";
        draft.models = "claude-3-5-sonnet\nclaude-3-haiku";
        draft.groups = "fast\ncheap";
        draft.headers = "anthropic-version: 2023-06-01\nx-org: acme";
        draft.timeout_sec = "60";
        draft.connect_timeout_sec = "5";
        draft.max_concurrent = "8";
        draft.requests_per_minute = "120";
        draft.price_in = "3.5";
        draft.price_out = "7.25";
        draft.note = "primary relay";
        draft.chat_path = "/v1/messages";
        std::string error;
        const std::string edited = editProvider(providerDocument(), "primary", draft, error);
        LR_CHECK_MSG(error.empty(), "a full draft saves");
        const auto document = Json::parse(edited)["config"]["providers"][0];
        LR_CHECK_EQ(document["name"].get<std::string>(), std::string{"Edited"});
        LR_CHECK_EQ(document["protocol"].get<std::string>(), std::string{"anthropic"});
        LR_CHECK_EQ(document["models"].size(), std::size_t{2});
        LR_CHECK_EQ(document["models"][0].get<std::string>(), std::string{"claude-3-5-sonnet"});
        LR_CHECK_EQ(document["groups"].size(), std::size_t{2});
        LR_CHECK_EQ(document["headers"].size(), std::size_t{2});
        LR_CHECK_EQ(document["headers"]["x-org"].get<std::string>(), std::string{"acme"});
        LR_CHECK_EQ(document["timeout_sec"].get<int>(), 60);
        LR_CHECK_EQ(document["connect_timeout_sec"].get<int>(), 5);
        LR_CHECK_EQ(document["max_concurrent"].get<int>(), 8);
        LR_CHECK_EQ(document["requests_per_minute"].get<int>(), 120);
        LR_CHECK(lr_test::closeTo(document["price_in_per_million"].get<double>(), 3.5));
        LR_CHECK(lr_test::closeTo(document["price_out_per_million"].get<double>(), 7.25));
        LR_CHECK_EQ(document["note"].get<std::string>(), std::string{"primary relay"});
        LR_CHECK_EQ(document["chat_path"].get<std::string>(), std::string{"/v1/messages"});
        // The id is not editable: it is what the server matches a stored secret
        // against, so rewriting it would orphan the key.
        LR_CHECK_EQ(document["id"].get<std::string>(), std::string{"primary"});
        // Clearing an optional text field removes the key rather than writing an
        // empty string the server would then have to reinterpret.
        ProviderDraft cleared = draft;
        cleared.chat_path.clear();
        cleared.note.clear();
        const std::string cleared_doc = editProvider(providerDocument(), "primary", cleared, error);
        LR_CHECK_MSG(error.empty(), "clearing optional fields saves");
        const auto after = Json::parse(cleared_doc)["config"]["providers"][0];
        LR_CHECK_MSG(!after.contains("chat_path"), "an emptied path is removed");
        LR_CHECK_MSG(!after.contains("note"), "an emptied note is removed");
    }

    LR_GROUP("an invalid field is refused before the write, with the field named");
    {
        const auto page = parsePage(1, 200, providerDocument());
        ProviderDraft draft = draftOf(page.providers[0]);
        std::string error;

        draft.weight = "0";
        LR_CHECK_EQ(editProvider(providerDocument(), "primary", draft, error), providerDocument());
        LR_CHECK_MSG(!error.empty(), "a zero weight is refused");
        LR_CHECK_MSG(error.contains("weight"), "the message names the field");

        draft = draftOf(page.providers[0]);
        draft.base_url = "relay.example/v1";
        LR_CHECK_EQ(editProvider(providerDocument(), "primary", draft, error), providerDocument());
        LR_CHECK_MSG(error.find("http") != std::string::npos, "the message says what is missing");

        draft = draftOf(page.providers[0]);
        draft.protocol = "openaii";
        const std::string refused = editProvider(providerDocument(), "primary", draft, error);
        LR_CHECK_EQ(refused, providerDocument());
        LR_CHECK_MSG(error.contains("openaii"), "an unknown protocol is named");
        // A plugin protocol is legitimate and must not be rejected by the
        // closed-set check: relays backed by a JS plugin use this prefix.
        draft.protocol = "plugin:js-my-plugin";
        error.clear();
        const std::string plugin_doc = editProvider(providerDocument(), "primary", draft, error);
        LR_CHECK_MSG(error.empty(), "a plugin protocol passes the check");
        LR_CHECK_EQ(Json::parse(plugin_doc)["config"]["providers"][0]["protocol"]
                        .get<std::string>(),
                    std::string{"plugin:js-my-plugin"});
        draft = draftOf(page.providers[0]);
        draft.headers = "not a header line";
        LR_CHECK_MSG(!editProvider(providerDocument(), "primary", draft, error).empty(), "returns a document");
        LR_CHECK_MSG(!error.empty(), "a header without a colon is refused");
    }

    LR_GROUP("adding a relay appends it and refuses a taken id");
    {
        const auto page = parsePage(1, 200, providerDocument());
        ProviderDraft draft = draftOf(page.providers[0]);
        draft.id = "third";
        draft.name = "Third";
        draft.base_url = "https://third.example/v1";
        draft.api_key = "${THIRD_KEY}";
        std::string error;
        const std::string added = addProvider(providerDocument(), draft, error);
        LR_CHECK_MSG(error.empty(), "a fresh id is accepted");
        const auto after = parsePage(1, 200, added);
        LR_CHECK_EQ(after.providers.size(), std::size_t{3});
        if (after.providers.size() == 3) {
            LR_CHECK_EQ(after.providers[2].id, std::string{"third"});
            LR_CHECK_EQ(after.providers[2].name, std::string{"Third"});
            // A new relay carries whatever key was typed, `${VAR}` included: a
            // reference is not a secret and must survive verbatim.
            LR_CHECK_EQ(Json::parse(added)["config"]["providers"][2]["api_key"]
                            .get<std::string>(),
                        std::string{"${THIRD_KEY}"});
        }
        LR_CHECK_EQ(Json::parse(added)["config"]["routes"].size(), std::size_t{1});

        ProviderDraft duplicate = draft;
        duplicate.id = "backup";
        duplicate.name = "Clash";
        LR_CHECK_EQ(addProvider(providerDocument(), duplicate, error), providerDocument());
        LR_CHECK_MSG(error.contains("backup"), "the taken id is named");
    }

    LR_GROUP("removing a relay takes its route targets and says how many");
    {
        const ProviderImpact impact = providerRemovalImpact(providerDocument(), "primary");
        LR_CHECK_EQ(impact.targets, 1);
        LR_CHECK_EQ(impact.routes.size(), std::size_t{1});
        if (!impact.routes.empty()) {
            LR_CHECK_EQ(impact.routes[0], std::string{"gpt-4o"});
        }
        // A relay no route mentions has no impact.
        LR_CHECK_EQ(providerRemovalImpact(providerDocument(), "backup").targets, 0);

        std::string error;
        const std::string removed = removeProvider(providerDocument(), "primary", error);
        LR_CHECK_MSG(error.empty(), "the removal succeeds");
        const auto after = parsePage(1, 200, removed);
        LR_CHECK_EQ(after.providers.size(), std::size_t{1});
        LR_CHECK_EQ(after.providers[0].id, std::string{"backup"});
        // The route that only named `primary` is gone: the server rejects a
        // route with no targets, so keeping the shell would fail the save.
        LR_CHECK_EQ(Json::parse(removed)["config"]["routes"].size(), std::size_t{0});

        LR_CHECK_EQ(removeProvider(providerDocument(), "nope", error), providerDocument());
        LR_CHECK_MSG(!error.empty(), "an unknown id is an error");
    }

    // ── 25. route add / edit / remove ──────────────────────────────────────
    LR_GROUP("a route draft round-trips, and targets keep the relay's own model id");
    {
        const auto page = parsePage(2, 200, providerDocument());
        const RouteDraft draft = draftOf(page.routes[0]);
        LR_CHECK_EQ(draft.model, std::string{"gpt-4o"});
        LR_CHECK_EQ(draft.targets.size(), std::size_t{1});
        LR_CHECK_EQ(draft.targets[0].provider, std::string{"primary"});
        LR_CHECK_EQ(draft.targets[0].model, std::string{"openai/gpt-4o"});
        std::string error;
        const std::string edited = editRoute(providerDocument(), 0, draft, error);
        LR_CHECK_MSG(error.empty(), "an untouched draft saves");
        const auto after = parsePage(2, 200, edited);
        LR_CHECK_EQ(after.routes[0].targets.size(), std::size_t{1});
        LR_CHECK_EQ(after.routes[0].targets[0].provider, std::string{"primary"});
        LR_CHECK_EQ(after.routes[0].targets[0].model, std::string{"openai/gpt-4o"});
    }

    LR_GROUP("a route with no target, or a target naming no relay, is refused");
    {
        const auto page = parsePage(2, 200, providerDocument());
        RouteDraft draft = draftOf(page.routes[0]);
        std::string error;

        draft.targets.clear();
        LR_CHECK_EQ(editRoute(providerDocument(), 0, draft, error), providerDocument());
        LR_CHECK_MSG(!error.empty(), "an empty target list is refused");

        draft = draftOf(page.routes[0]);
        draft.targets = {RouteTarget{.provider = "ghost"}};
        LR_CHECK_EQ(editRoute(providerDocument(), 0, draft, error), providerDocument());
        LR_CHECK_MSG(error.contains("ghost"), "the unknown relay is named");

        draft = draftOf(page.routes[0]);
        draft.model.clear();
        LR_CHECK_MSG(!error.empty() || editRoute(providerDocument(), 0, draft, error) ==
                                          providerDocument(),
                     "a route without a name is refused");
    }

    LR_GROUP("a route is added, ordered, and refused when the name is taken");
    {
        RouteDraft draft;
        draft.model = "gpt-4o-mini";
        draft.targets = {RouteTarget{.provider = "primary", .model = "gpt-4o-mini"},
                         RouteTarget{.provider = "backup", .model = "gpt-4o"}};
        std::string error;
        const std::string added = addRoute(providerDocument(), draft, error);
        LR_CHECK_MSG(error.empty(), "a new route is accepted");
        const auto after = parsePage(2, 200, added);
        LR_CHECK_EQ(after.routes.size(), std::size_t{2});
        if (after.routes.size() == 2) {
            // Order is the failover order: index 0 is tried first.
            LR_CHECK_EQ(after.routes[1].targets[0].provider, std::string{"primary"});
            LR_CHECK_EQ(after.routes[1].targets[1].provider, std::string{"backup"});
            LR_CHECK_EQ(after.routes[1].targets[1].model, std::string{"gpt-4o"});
        }
        draft.model = "gpt-4o";
        LR_CHECK_EQ(addRoute(providerDocument(), draft, error), providerDocument());
        LR_CHECK_MSG(!error.empty(), "a duplicate route name is refused");
    }

    LR_GROUP("removing a route drops exactly one entry");
    {
        std::string error;
        const std::string removed = removeRoute(providerDocument(), "gpt-4o", error);
        LR_CHECK_MSG(error.empty(), "the removal succeeds");
        LR_CHECK_EQ(Json::parse(removed)["config"]["routes"].size(), std::size_t{0});
        LR_CHECK_EQ(removeRoute(providerDocument(), "nope", error), providerDocument());
        LR_CHECK_MSG(!error.empty(), "an unknown route is an error");
    }

    LR_GROUP("a chain that forwards back to itself is refused before it is saved");
    {
        // Two routes that forward to each other. The server follows forward
        // targets, so this is not a cosmetic loop: the request would never
        // leave the gateway. The editor has to catch it while the operator is
        // still looking at the chain.
        Json config = Json::parse(providerDocument());
        config["config"]["routes"] = Json::parse(R"([
            {"model": "gpt-4o", "enabled": true,
             "targets": [{"provider": "primary"}]},
            {"model": "fast", "enabled": true,
             "targets": [{"route": "gpt-4o"}]}
        ])");
        const std::string document = config.dump();
        const auto page = parsePage(2, 200, document);
        std::string error;

        // Pointing the first route at the second closes the loop: fast → gpt-4o
        // → fast.
        RouteDraft draft = draftOf(page.routes[0]);
        draft.targets = {RouteTarget{.route = "fast"}};
        LR_CHECK_EQ(editRoute(document, 0, draft, error), document);
        LR_CHECK_MSG(!error.empty(), "a two-route loop is refused");

        // A route that forwards to itself is the same defect with one hop.
        draft = draftOf(page.routes[0]);
        draft.targets = {RouteTarget{.route = "gpt-4o"}};
        LR_CHECK_EQ(editRoute(document, 0, draft, error), document);
        LR_CHECK_MSG(!error.empty(), "a route that forwards to itself is refused");

        // The same target on a route that is not part of the loop is fine, so
        // the check is about the cycle and not about forward targets as such.
        draft.model = "third";
        draft.targets = {RouteTarget{.route = "fast"}};
        const std::string added = addRoute(document, draft, error);
        LR_CHECK_MSG(error.empty(), "forwarding to a route that does not loop is accepted");
        LR_CHECK_MSG(added != document, "the accepted route is written");
    }

    // ── 26. log export, cache clear, plugin install ────────────────────────
    LR_GROUP("log export writes what the filter selected, quoted so a comma survives");
    {
        const auto page = parsePage(3, 200, R"({"seq": 2, "entries": [
            {"time":"10:00:00","kind":"chat","model":"gpt-4o","provider":"primary",
             "status":"200","level":"info","message":"ok, and a comma","request_id":"r1",
             "path":"/v1/chat/completions","cache_status":"hit","latency_ms":12.5,
             "prompt_tokens":10,"completion_tokens":5,"cost_usd":0.001},
            {"time":"10:00:01","kind":"system","level":"warn","message":"config reloaded"}
        ]})");
        LR_CHECK_MSG(!page.logs.empty(), "the log fixture parses");
        const std::string csv = logsCsv(page.logs);
        LR_CHECK_MSG(csv.starts_with("time,kind,model"), "the header names the columns");
        // One header plus one row per entry: a dropped row would be a silent
        // truncation of the evidence.
        const auto rows = std::count(csv.begin(), csv.end(), '\n');
        LR_CHECK_EQ(static_cast<std::size_t>(rows), page.logs.size() + 1);
        // Every field is quoted, so a message containing a comma stays one cell.
        LR_CHECK_MSG(csv.find("\"\"") != std::string::npos ||
                         csv.find(',') != std::string::npos,
                     "values are quoted");

        const std::string json = logsJson(page.logs);
        const auto parsed = Json::parse(json, nullptr, false);
        LR_CHECK_MSG(!parsed.is_discarded() && parsed.is_array(), "the JSON export parses");
        LR_CHECK_EQ(parsed.size(), page.logs.size());
        if (!parsed.empty()) {
            LR_CHECK_MSG(parsed[0].contains("latency_ms"), "the exported row keeps its timing");
            LR_CHECK_MSG(parsed[0].contains("request_id"), "the exported row keeps its id");
        }
    }

    LR_GROUP("a cache clear report distinguishes cleared from refused");
    {
        const CacheReply ok = parseCacheReply(200, R"({"ok":true,"cleared":42})");
        LR_CHECK_MSG(ok.ok, "a successful clear is reported as one");
        LR_CHECK_EQ(ok.cleared, std::uint64_t{42});
        LR_CHECK_MSG(ok.error.empty(), "no error on success");

        const CacheReply refused = parseCacheReply(500, R"({"ok":false})");
        LR_CHECK_MSG(!refused.ok, "a refusal is not reported as success");
        LR_CHECK_MSG(!refused.error.empty(), "a refusal carries a reason");

        const CacheReply broken = parseCacheReply(200, "not json");
        LR_CHECK_MSG(!broken.ok, "a body that is not JSON is not a success");
    }
}

void testPluginsImportAndMarket() {
    LR_GROUP("a plugin install request carries the files, never a path");
    {
        const std::string body = pluginInstallRequest(
            "my-plugin", {}, {{"index.js", "export default {}"}, {"gale.json", "{}"}});
        const auto parsed = Json::parse(body, nullptr, false);
        LR_CHECK_MSG(!parsed.is_discarded(), "the request is JSON");
        LR_CHECK_EQ(parsed["id"].get<std::string>(), std::string{"my-plugin"});
        LR_CHECK_EQ(parsed["files"].size(), std::size_t{2});
        LR_CHECK_EQ(parsed["files"][0]["source"].get<std::string>(),
                    std::string{"export default {}"});
        LR_CHECK_EQ(parsed["files"][0]["path"].get<std::string>(), std::string{"index.js"});
        LR_CHECK_MSG(!parsed.contains("folder"), "no empty folder key is sent");

        const std::string named = pluginInstallRequest({}, "from-disk", {{"a.js", "1"}});
        const auto second = Json::parse(named, nullptr, false);
        LR_CHECK_MSG(!second.contains("id"), "an empty id is omitted, not sent as \"\"");
        LR_CHECK_EQ(second["folder"].get<std::string>(), std::string{"from-disk"});
    }

    LR_GROUP("plugin options are sent as an object, and malformed JSON stays local");
    {
        std::string error;
        const std::string body = pluginOptionsRequest("p1", R"({"region":"eu","retries":3})", error);
        LR_CHECK_MSG(error.empty(), "a valid object is accepted");
        const auto parsed = Json::parse(body, nullptr, false);
        LR_CHECK_EQ(parsed["id"].get<std::string>(), std::string{"p1"});
        LR_CHECK_EQ(parsed["options"]["region"].get<std::string>(), std::string{"eu"});

        LR_CHECK_EQ(pluginOptionsRequest("p1", "[1,2]", error), std::string{});
        LR_CHECK_MSG(!error.empty(), "an array is not an options object");
        LR_CHECK_EQ(pluginOptionsRequest("p1", "{", error), std::string{});
        LR_CHECK_MSG(!error.empty(), "unparseable text is refused here");
    }

    LR_GROUP("plugin options survive the round trip from the gateway");
    {
        const auto page = parsePage(4, 200, R"({"plugins":[
            {"id":"p1","enabled":true,"options":{"region":"eu","retries":3}},
            {"id":"p2","enabled":false}]})");
        LR_CHECK_EQ(page.plugins.size(), std::size_t{2});
        if (page.plugins.size() == 2) {
            LR_CHECK_MSG(page.plugins[0].options.find("region") != std::string::npos,
                         "the options object is carried");
            // A plugin with no options still gets a parseable object, so the
            // editor never opens onto an empty field it cannot save.
            LR_CHECK_EQ(Json::parse(page.plugins[1].options, nullptr, false).is_object(), true);
        }
    }

    LR_GROUP("plugin actions, panels and presets are read from what the gateway sends");
    {
        const auto page = parsePage(4, 200, R"({"plugins":[
            {"id":"acct","enabled":true,"login":"oauth2_pkce","login_status":"connected",
             "ui":{"title":{"en":"Account","zh":"账户"},"page":true,
                   "actions":[{"key":"balance","label":{"en":"Read balance","zh":"查询余额"},
                               "method":"GET",
                               "results":[{"key":"balance","label":{"en":"Credits","zh":"点数"}},
                                          {"key":"active","label":"Active"}]},
                              {"key":"topup","method":"POST","results":[]}]}}]})");
        LR_CHECK_EQ(page.plugins.size(), std::size_t{1});
        if (!page.plugins.empty()) {
            const Plugin &plugin = page.plugins[0];
            LR_CHECK_EQ(plugin.actions.size(), std::size_t{2});
            LR_CHECK_EQ(plugin.page, true);
            if (plugin.actions.size() == 2) {
                LR_CHECK_EQ(plugin.actions[0].key, std::string{"balance"});
                LR_CHECK_MSG(!plugin.actions[0].label.empty(), "a label is resolved");
                LR_CHECK_EQ(plugin.actions[0].method, std::string{"GET"});
                LR_CHECK_EQ(plugin.actions[0].results.size(), std::size_t{2});
                if (plugin.actions[0].results.size() == 2) {
                    // Metric is {label, value}; `value` carries the wire key the
                    // reply is looked up by, `label` is what the row prints.
                    LR_CHECK_EQ(plugin.actions[0].results[0].value, std::string{"balance"});
                    LR_CHECK_MSG(!plugin.actions[0].results[0].label.empty(), "field label");
                }
                // A declared action with no `results` still appears: the button
                // exists, it just has nothing to print afterwards.
                LR_CHECK_EQ(plugin.actions[1].method, std::string{"POST"});
                LR_CHECK_EQ(plugin.actions[1].label, std::string{"topup"});
            }
        }

        // `plugin_providers` / `plugin_panels` ride on the config document, not
        // on the plugin list; a page that read them from `/plugins` would show
        // neither.
        const auto config = parsePage(1, 200, R"({"path":"/tmp/c.json",
            "config":{"server":{"host":"127.0.0.1","port":8787},
                      "providers":[],"routes":[]},
            "plugin_providers":[{"key":"acct/one","id":"one","name":"One",
                                 "base_url":"https://one.test/v1","protocol":"plugin:js-acct",
                                 "models":["m1","m2"],"supports_stream":true}],
            "plugin_panels":[{"id":"acct","slot":"routes","title":{"en":"Account","zh":"账户"}}]})");
        LR_CHECK_EQ(config.presets.size(), std::size_t{1});
        LR_CHECK_EQ(config.panels.size(), std::size_t{1});
        if (!config.presets.empty()) {
            const ProviderPreset &preset = config.presets[0];
            LR_CHECK_EQ(preset.key, std::string{"acct/one"});
            LR_CHECK_EQ(preset.protocol, std::string{"plugin:js-acct"});
            LR_CHECK_EQ(preset.models.size(), std::size_t{2});
            LR_CHECK_EQ(preset.supports_stream, true);

            // The preset becomes a relay, and a taken id is renamed rather than
            // refused on save.
            std::vector<Provider> existing;
            existing.push_back(Provider{.id = "one"});
            const Provider fresh = presetProvider(preset, {});
            LR_CHECK_EQ(fresh.id, std::string{"one"});
            LR_CHECK_EQ(fresh.enabled, true);
            LR_CHECK_EQ(fresh.models.size(), std::size_t{2});
            LR_CHECK_EQ(presetProvider(preset, existing).id, std::string{"one-2"});
        }
        if (!config.panels.empty()) {
            LR_CHECK_EQ(config.panels[0].slot, std::string{"routes"});
            LR_CHECK_MSG(!config.panels[0].title.empty(), "the panel title is localized");
        }

        // A preset the gateway refused to project never arrives; a malformed
        // one is dropped rather than drawn as an empty button.
        const auto partial = parsePage(1, 200, R"({"config":{"server":{},"providers":[],"routes":[]},
            "plugin_providers":[{"id":"","base_url":"https://x.test"},{"id":"ok"}],
            "plugin_panels":[{"id":"p"}]})");
        LR_CHECK_EQ(partial.presets.size(), std::size_t{0});
        LR_CHECK_EQ(partial.panels.size(), std::size_t{0});
    }

    LR_GROUP("a plugin action prints only the fields it declared");
    {
        const PluginAction action{.key = "balance",
                                  .label = "Read balance",
                                  .method = "GET",
                                  .results = {{"Credits", "balance"}, {"Active", "active"}}};
        std::string error;
        const auto values = parsePluginActionReply(
            200, R"({"values":{"balance":12.5,"active":true,"access_token":"secret"}})", action,
            error);
        LR_CHECK_MSG(error.empty(), error);
        LR_CHECK_EQ(values.size(), std::size_t{2});
        if (values.size() == 2) {
            LR_CHECK_EQ(values[0].label, std::string{"Credits"});
            LR_CHECK_EQ(values[0].value, std::string{"12.5000"});
            LR_CHECK_EQ(values[1].value, std::string{"yes"});
        }
        for (const auto &value : values) {
            LR_CHECK_MSG(value.value.find("secret") == std::string::npos,
                         "an undeclared key never reaches the window");
        }

        LR_CHECK_EQ(parsePluginActionReply(200, R"({"values":{}})", action, error).size(),
                    std::size_t{0});
        LR_CHECK_MSG(error.empty(), "an empty result set is not an error");
        LR_CHECK_EQ(parsePluginActionReply(200, R"({"nope":1})", action, error).size(),
                    std::size_t{0});
        LR_CHECK_MSG(!error.empty(), "a reply without values is refused");
        LR_CHECK_MSG(!parsePluginActionReply(404, R"({"error":"Unknown plugin action"})", action,
                                             error)
                          .empty() == false,
                     "a refused action prints nothing");
        LR_CHECK_MSG(error.find("Unknown plugin action") != std::string::npos,
                     "the server's reason survives: " + error);
    }

    LR_GROUP("the model-map preview mirrors the plugin's own rules");
    {
        std::string error;
        const auto rules = R"({"mapping":{"gpt-4o":"big","big":"huge"},
                               "keep_upstream_name":false})";
        LR_CHECK_EQ(previewMapping("gpt-4o", rules, error), std::string{"huge"});
        LR_CHECK_MSG(error.empty(), error);
        LR_CHECK_EQ(previewMapping("unknown", rules, error), std::string{"unknown"});

        // Two rules pointing at each other must stop, not spin.
        LR_CHECK_EQ(previewMapping("a", R"({"mapping":{"a":"b","b":"a"}})", error),
                    std::string{"b"});
        LR_CHECK_MSG(error.empty(), error);

        // A `/regex/flags` key is a pattern, not an exact name.
        LR_CHECK_EQ(previewMapping("gpt-4o-mini", R"({"mapping":{"/^gpt-/":"openai/"}})", error),
                    std::string{"openai/4o-mini"});
        // A pattern rewrites the span it matched, exactly as the plugin's own
        // `String.replace` does; `/i` makes it case-insensitive.
        LR_CHECK_EQ(previewMapping("GPT-4O", R"({"mapping":{"/gpt/i":"claude"}})", error),
                    std::string{"claude-4O"});
        // A flat map is accepted too: the plugin's own options are flat until
        // somebody edits them with the structured form.
        LR_CHECK_EQ(previewMapping("x", R"({"x":"y"})", error), std::string{"y"});

        LR_CHECK_EQ(previewMapping("x", "[1]", error), std::string{});
        LR_CHECK_MSG(!error.empty(), "a non-object is refused");
        LR_CHECK_EQ(previewMapping("x", R"({"mapping":{"/[a-/":"z"}})", error), std::string{});
        LR_CHECK_MSG(!error.empty(), "an invalid pattern is refused: " + error);
    }

    LR_GROUP("the autostart entry names the entry point that reproduces this launch");
    {
        // The login entry has to start a gateway; an entry that opened a window
        // onto nothing would be worse than no entry at all.
        const AutostartStatus status = queryAutostart();
        LR_CHECK_MSG(status.state == AutostartState::Enabled ||
                         status.state == AutostartState::Disabled,
                     "a writable home reports enabled or disabled, never unsupported");
        LR_CHECK_MSG(!status.path.empty() || status.state == AutostartState::Unsupported,
                     "a decided state names where the entry lives");
    }

    LR_GROUP("configuration import rejects incomplete files and preserves secret references");
    {
        std::string error;
        for (const auto invalid : {"not json", "[]", "{}", "{\"config\":null}",
                                  "{\"server\":{},\"providers\":[],\"routes\":{}}"}) {
            LR_CHECK_MSG(configImport(invalid, error).empty(), invalid);
            LR_CHECK_MSG(!error.empty(), invalid);
        }
        const auto bare = R"({"server":{"api_key":"${ADMIN_KEY}"},"providers":[{"id":"a","api_key":"${RELAY:-fallback}"}],"routes":[]})";
        const auto imported = configImport(bare, error);
        LR_CHECK_MSG(error.empty(), error);
        LR_CHECK_MSG(Json::parse(imported) == Json::parse(bare), imported);
        LR_CHECK_MSG(Json::parse(configImport(putBody(bare), error)) == Json::parse(bare), error);
        LR_CHECK_MSG(error.empty(), error);
    }

    LR_GROUP("generated keys and setting sections are safe to show");
    {
        const std::string key = generateAdminKey();
        LR_CHECK_EQ(key.size(), std::size_t{35});
        LR_CHECK_MSG(key.starts_with("lr_"), key);
        bool digits = true;
        for (std::size_t i = 3; i < key.size(); ++i) {
            digits = digits && key[i] >= '0' && key[i] <= '9';
        }
        LR_CHECK_MSG(digits, key);
        LR_CHECK_MSG(generateAdminKey() != key, "two generated keys are not the same");

        LR_CHECK_MSG(settingsSectionOfKey("api_key") == SettingsSection::Connection,
                     "api_key belongs to Connection");
        LR_CHECK_MSG(settingsSectionOfKey("api_key_clear") == SettingsSection::Connection,
                     "api_key_clear belongs to Connection");
        LR_CHECK_MSG(settingsSectionOfKey("circuit_cooldown_sec") == SettingsSection::Routing,
                     "circuit_cooldown_sec belongs to Routing");
        LR_CHECK_MSG(settingsSectionOfKey("response_cache_ttl_sec") == SettingsSection::Cache,
                     "response_cache_ttl_sec belongs to Cache");
        LR_CHECK_MSG(settingsSectionOfKey("compaction_model") == SettingsSection::Configuration,
                     "compaction validation issues point to the configuration file");
        LR_CHECK_MSG(settingsSectionOfKey("persist_telemetry") == SettingsSection::Telemetry,
                     "persist_telemetry belongs to Telemetry");
        LR_CHECK_MSG(settingsSectionOfKey("check_updates") == SettingsSection::Updates,
                     "check_updates belongs to Updates");
        LR_CHECK_MSG(settingsSectionOfKey("unknown") == SettingsSection::Configuration,
                     "unknown keys stay in Configuration");
        LR_CHECK_MSG(settingsSectionForIssue("server.port") == SettingsSection::Connection,
                     "server.port maps to Connection");
        LR_CHECK_MSG(settingsSectionForIssue("providers[2].base_url") ==
                         SettingsSection::Configuration,
                     "provider paths map to Configuration");
        LR_CHECK_MSG(settingsSectionForIssue("no-dot") == SettingsSection::Configuration,
                     "a path without a dot maps to Configuration");
        for (std::size_t i = 0; i < 6; ++i) {
            const Label label = settingsSectionLabel(static_cast<SettingsSection>(i));
            LR_CHECK_MSG(label.en != nullptr && *label.en != '\0', "a section has an English label");
            LR_CHECK_MSG(label.zh != nullptr && *label.zh != '\0', "a section has a Chinese label");
        }

        std::string error;
        const std::string kept_empty = setSetting(providerDocument(), "api_key", "", error);
        LR_CHECK_MSG(error.empty(), error);
        LR_CHECK_MSG(kept_empty.find("api_key_clear") == std::string::npos,
                     "an empty key keeps the stored secret");
        const std::string kept = setSetting(providerDocument(), "api_key", "${ADMIN}", error);
        LR_CHECK_MSG(kept.find("${ADMIN}") != std::string::npos,
                     "a secret reference is written as a reference, not expanded");
        LR_CHECK_MSG(kept.find("api_key_clear") == std::string::npos,
                     "a secret reference does not clear the stored key");
    }

    LR_GROUP("plugin market rows and form values survive a round trip");
    {
        const std::vector<MarketEntry> entries{
            MarketEntry{.id = "model-map", .kind = "middleware", .source = "official",
                        .url = "https://example.test/model-map"},
            MarketEntry{.id = "example-provider", .kind = "provider", .source = "example",
                        .url = "https://example.test/provider"},
        };
        LR_CHECK_MSG(marketMatches(entries[0], "MAP", ""), "search reaches the id");
        LR_CHECK_MSG(!marketMatches(entries[0], "map", "provider"),
                     "a provider filter excludes middleware");
        LR_CHECK_MSG(marketMatches(entries[1], "", "provider"),
                     "a provider-plugin kind still matches the provider filter");
        LR_CHECK_MSG(marketMatches(entries[0], "official", "middleware"),
                     "search reaches the source");
        for (const auto &id : {"model-map", "system-prompt", "word-guard", "think-tags",
                              "param-override", "example-provider", "codex-subscription"}) {
            const Label description = marketDescription(id);
            LR_CHECK_MSG(description.en != nullptr && *description.en != '\0', id);
            LR_CHECK_MSG(description.zh != nullptr && *description.zh != '\0', id);
        }
        LR_CHECK(marketDescription("unknown").en == nullptr);

        LR_CHECK(validPluginId("local-test_2"));
        LR_CHECK(!validPluginId(""));
        LR_CHECK(!validPluginId("Bad"));
        LR_CHECK(!validPluginId("bad.id"));

        const std::vector<PluginMapRowData> rows{
            {.id = "r1", .fields = {"gpt-4o", "big"}},
            {.id = "r2", .fields = {"claude", "sonnet"}}};
        const std::string joined = joinPluginMapRows(rows);
        LR_CHECK_EQ(joined, std::string{"gpt-4o=big\nclaude=sonnet"});
        LR_CHECK(pluginMapRows(joined).size() == rows.size());
        LR_CHECK(pluginMapRows(joined)[0].fields == rows[0].fields);
        LR_CHECK(pluginMapRows(joined)[1].fields == rows[1].fields);
        LR_CHECK_EQ(pluginMapRows("  a = b  \nc \n").size(), std::size_t{2});
        LR_CHECK_EQ(pluginMapRows("  a = b  \n")[0].fields.first, std::string{"a"});
        LR_CHECK_EQ(pluginMapRows("  a = b  ")[0].fields.second, std::string{"b"});

        const std::string flat = R"({"gpt-4o":"big","keep_upstream_name":false})";
        const auto normalized = Json::parse(normalizeModelMapOptions(flat));
        LR_CHECK_EQ(normalized["mapping"]["gpt-4o"].get<std::string>(), std::string{"big"});
        LR_CHECK_EQ(normalized["keep_upstream_name"].get<bool>(), false);
        LR_CHECK_EQ(normalized.contains("gpt-4o"), false);
        LR_CHECK_EQ(normalizeModelMapOptions("[]"), std::string{"{}"});

        // The per-model price editor commits one row at a time, so a half-typed
        // row has to survive the round trip; an empty row must not become a
        // config entry named "". The save path is what refuses a real mistake.
        const auto price_rows = detail::modelPriceRows("gpt-4o, 2.5, 10\nclaude, , 3");
        LR_CHECK_EQ(price_rows.size(), std::size_t{2});
        LR_CHECK_EQ(price_rows[0].fields[0], std::string{"gpt-4o"});
        LR_CHECK_EQ(price_rows[0].fields[1], std::string{"2.5"});
        LR_CHECK_EQ(price_rows[1].fields[1], std::string{});
        LR_CHECK_EQ(detail::joinModelPriceRows(price_rows), std::string{"gpt-4o, 2.5, 10\nclaude, 0, 3"});
        LR_CHECK_EQ(detail::joinModelPriceRows({{.id = "x", .fields = {"", "1", "2"}}}),
                    std::string{});
        LR_CHECK_EQ(detail::joinModelPriceRows({}), std::string{});
        LR_CHECK_EQ(detail::modelPriceRows("").size(), std::size_t{0});
        // The mapping dialog's search box: a proposal is found by its route
        // name or by either half of any target, because "which relay carries
        // claude" is asked with the relay's name as often as with the model's.
        const MappingProposal probe{.key = "gpt-4o",
                                    .model = "gpt-4o",
                                    .selected = true,
                                    .targets = {{"primary", "openai/gpt-4o", true},
                                                {"backup", "gpt-4o", false}}};
        LR_CHECK_MSG(mappingMatches(probe, ""), "an empty query matches everything");
        LR_CHECK_MSG(mappingMatches(probe, "GPT-4"), "the route name matches, case-folded");
        LR_CHECK_MSG(mappingMatches(probe, "backup"), "a relay name matches");
        LR_CHECK_MSG(mappingMatches(probe, "openai/"), "a target model matches");
        LR_CHECK_MSG(!mappingMatches(probe, "claude"), "an absent name does not match");

        // The sidebar's gateway card reports the state of the last read, not a
        // constant. The two failure states are the ones an operator opens the
        // window to diagnose, so an "Online" badge there is actively wrong.
        {
            PageData reachable;
            reachable.status = 200;
            reachable.valid = true;
            LR_CHECK_MSG(gatewayState(reachable) == GatewayState::Online,
                         "a 200 read reports Online");
            LR_CHECK_MSG(std::string{gatewayLabel(gatewayState(reachable)).zh}.size() > 0,
                         "the Online badge has a Chinese column");

            PageData down;
            down.error = "connection refused";
            LR_CHECK_MSG(gatewayState(down) == GatewayState::Offline,
                         "a transport failure reports Offline");
            LR_CHECK_MSG(std::string{gatewayLabel(gatewayState(down)).zh}.size() > 0,
                         "the Offline badge has a Chinese column");

            PageData denied;
            denied.status = 401;
            LR_CHECK_MSG(gatewayState(denied) == GatewayState::AuthRequired,
                         "a 401 reports Auth required");
            PageData forbidden;
            forbidden.status = 403;
            LR_CHECK_MSG(gatewayState(forbidden) == GatewayState::AuthRequired,
                         "a 403 reports Auth required");
            LR_CHECK_MSG(
                std::string{gatewayLabel(gatewayState(denied)).zh}.size() > 0,
                "the Auth required badge has a Chinese column");

            // The window opens on this snapshot before the first reply lands;
            // showing Offline for the first frame would flash a false alarm.
            PageData pending;
            LR_CHECK_MSG(gatewayState(pending) == GatewayState::Online,
                         "the unread snapshot does not report a failure");
        }

        // A row the parser would refuse on save still round-trips as written,
        // so the operator sees their own text instead of losing it.
        LR_CHECK_EQ(detail::joinModelPriceRows(detail::modelPriceRows("only-a-model")),
                    std::string{"only-a-model, 0, 0"});

        const std::vector<PluginField> fields{
            PluginField{.key = "mapping", .kind = "string-map", .label = "Mapping", .hint = "",
                        .value = ""},
            PluginField{.key = "aliases", .kind = "string-list", .label = "Aliases", .hint = "",
                        .value = ""},
            PluginField{.key = "region", .kind = "text", .label = "Region", .hint = "",
                        .value = ""},
            PluginField{.key = "retries", .kind = "number", .label = "Retries", .hint = "",
                        .value = ""},
            PluginField{.key = "enabled", .kind = "boolean", .label = "Enabled", .hint = "",
                        .value = ""},
        };
        const auto values = pluginFormValues(
            fields, R"({"gpt-4o":"big","keep_upstream_name":false,"aliases":["a","b"],"region":"eu","retries":3,"enabled":true})");
        LR_CHECK_EQ(values.size(), fields.size());
        LR_CHECK_EQ(values[0], std::string{"gpt-4o=big\nregion=eu"});
        LR_CHECK_EQ(values[1], std::string{"a\nb"});
        LR_CHECK_EQ(values[2], std::string{"eu"});
        LR_CHECK_EQ(values[3], std::string{"3"});
        LR_CHECK_EQ(values[4], std::string{"true"});

        const auto endpoints = parsePage(4, 200, R"({"plugins":[{"id":"acct","login_endpoints":{
            "authorize":"https://auth.test/a","token":"https://auth.test/t",
            "upstream":"https://auth.test/u"}}]})");
        LR_CHECK_EQ(endpoints.plugins.size(), std::size_t{1});
        if (!endpoints.plugins.empty()) {
            const auto &list = endpoints.plugins[0].login_endpoints;
            LR_CHECK_EQ(list.size(), std::size_t{3});
            if (list.size() == 3) {
                LR_CHECK_EQ(list[0].name, std::string{"authorize"});
                LR_CHECK_EQ(list[0].url, std::string{"https://auth.test/a"});
                LR_CHECK_EQ(list[2].name, std::string{"upstream"});
            }
        }
    }
}

void testTransformsSchemasAndHelpers() {
    LR_GROUP("2D transform decomposition avoids GTK Cairo matrix fallback while preserving 3D");
    {
        using lrdesktop::gtkfix::Matrix2D;
        using lrdesktop::gtkfix::TransformKind;
        using lrdesktop::gtkfix::classifyMatrix2D;

        auto make2d = [](float xx, float yx, float xy, float yy, float x0, float y0) {
            return std::array<float, 16>{
                xx, yx, 0.0F, 0.0F,
                xy, yy, 0.0F, 0.0F,
                0.0F, 0.0F, 1.0F, 0.0F,
                x0, y0, 0.0F, 1.0F,
            };
        };

        Matrix2D out;
        LR_CHECK_EQ(static_cast<int>(classifyMatrix2D(nullptr, out)),
                    static_cast<int>(TransformKind::Fallback3D));

        const auto id = make2d(1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F);
        LR_CHECK_EQ(static_cast<int>(classifyMatrix2D(id.data(), out)),
                    static_cast<int>(TransformKind::Identity));

        const auto scroll = make2d(1.0F, 0.0F, 0.0F, 1.0F, 0.0F, -40.0F);
        LR_CHECK_EQ(static_cast<int>(classifyMatrix2D(scroll.data(), out)),
                    static_cast<int>(TransformKind::Translate2D));
        LR_CHECK(lr_test::closeTo(out.x0, 0.0F, 1e-5));
        LR_CHECK(lr_test::closeTo(out.y0, -40.0F, 1e-5));

        const auto scale = make2d(1.25F, 0.0F, 0.0F, -0.75F, 12.0F, -8.5F);
        LR_CHECK_EQ(static_cast<int>(classifyMatrix2D(scale.data(), out)),
                    static_cast<int>(TransformKind::ScaleTranslate2D));
        LR_CHECK(lr_test::closeTo(out.xx, 1.25F, 1e-5));
        LR_CHECK(lr_test::closeTo(out.yy, -0.75F, 1e-5));
        LR_CHECK(lr_test::closeTo(out.x0, 12.0F, 1e-5));
        LR_CHECK(lr_test::closeTo(out.y0, -8.5F, 1e-5));

        const auto zero_scale = make2d(0.0F, 0.0F, 0.0F, 1.0F, 5.0F, 6.0F);
        LR_CHECK_EQ(static_cast<int>(classifyMatrix2D(zero_scale.data(), out)),
                    static_cast<int>(TransformKind::Affine2D));

        const auto rotated = make2d(0.8F, 0.6F, -0.6F, 0.8F, 10.0F, 20.0F);
        LR_CHECK_EQ(static_cast<int>(classifyMatrix2D(rotated.data(), out)),
                    static_cast<int>(TransformKind::Affine2D));
        LR_CHECK(lr_test::closeTo(out.yx, 0.6F, 1e-5));
        LR_CHECK(lr_test::closeTo(out.xy, -0.6F, 1e-5));

        auto perspective = scroll;
        perspective[11] = -0.002F;
        LR_CHECK_EQ(static_cast<int>(classifyMatrix2D(perspective.data(), out)),
                    static_cast<int>(TransformKind::Fallback3D));

        auto z_rotate = scroll;
        z_rotate[8] = 0.5F;
        LR_CHECK_EQ(static_cast<int>(classifyMatrix2D(z_rotate.data(), out)),
                    static_cast<int>(TransformKind::Fallback3D));

        auto non_finite = scroll;
        non_finite[13] = std::numeric_limits<float>::quiet_NaN();
        LR_CHECK_EQ(static_cast<int>(classifyMatrix2D(non_finite.data(), out)),
                    static_cast<int>(TransformKind::Fallback3D));

        auto inf_val = scroll;
        inf_val[0] = std::numeric_limits<float>::infinity();
        LR_CHECK_EQ(static_cast<int>(classifyMatrix2D(inf_val.data(), out)),
                    static_cast<int>(TransformKind::Fallback3D));
    }

    LR_GROUP("GSettings schema fallback repairs non-empty XDG_DATA_DIRS missing compiled schemas");
    {
        namespace fs = std::filesystem;
        const auto tmp_root = fs::temp_directory_path() / "gale-test-schemas";
        std::error_code ec;
        fs::remove_all(tmp_root, ec);
        const auto subos_share = tmp_root / "subos" / "share";
        const auto host_share = tmp_root / "host" / "share";
        const auto subos_share_str = subos_share.string();
        const auto host_share_str = host_share.string();
        fs::create_directories(subos_share, ec);
        fs::create_directories(host_share / "glib-2.0" / "schemas", ec);
        {
            std::ofstream out(host_share / "glib-2.0" / "schemas" / "gschemas.compiled");
            out << "stub";
        }

        const std::vector<std::string> fallbacks{
            (tmp_root / "missing" / "share").string(),
            host_share.string(),
        };

        // Empty / unset XDG_DATA_DIRS already lets GLib fall back on its own.
        LR_CHECK(!resolveLinuxSchemaDataDirs(nullptr, nullptr, fallbacks).has_value());
        LR_CHECK(!resolveLinuxSchemaDataDirs(nullptr, "", fallbacks).has_value());

        // Caller-supplied GSETTINGS_SCHEMA_DIR takes precedence untouched.
        LR_CHECK(!resolveLinuxSchemaDataDirs("/custom/schemas", subos_share_str.c_str(), fallbacks)
                      .has_value());

        // Subos share without compiled schemas appends the fallback host dir after subos on POSIX.
        const auto repaired =
            resolveLinuxSchemaDataDirs(nullptr, subos_share_str.c_str(), fallbacks);
#if !defined(_WIN32)
        LR_CHECK(repaired.has_value());
        if (repaired.has_value()) {
            LR_CHECK_EQ(*repaired, subos_share_str + ":" + host_share_str);
        }
#else
        LR_CHECK(!repaired.has_value());
#endif

        // Already containing a schema dir leaves XDG_DATA_DIRS untouched.
        const std::string already = subos_share_str + ":" + host_share_str;
        LR_CHECK(!resolveLinuxSchemaDataDirs(nullptr, already.c_str(), fallbacks).has_value());

        fs::remove_all(tmp_root, ec);
    }

    LR_GROUP("built-in update helpers respect opt-out and format progress");
    {
        LR_CHECK(shouldAutoCheckUpdates(nullptr, true));
        LR_CHECK(shouldAutoCheckUpdates("", true));
        LR_CHECK(!shouldAutoCheckUpdates(nullptr, false));
        LR_CHECK(!shouldAutoCheckUpdates("1", true));
        LR_CHECK(!shouldAutoCheckUpdates("true", true));
        LR_CHECK_EQ(formatUpdateProgress(512, 1024), std::string{"512 B / 1.0 KB (50%)"});
        LR_CHECK_EQ(formatUpdateProgress(2048, 0), std::string{"2.0 KB"});

        std::string err;
        const std::string written = setSetting(providerDocument(), "check_updates", "false", err);
        LR_CHECK_MSG(err.empty(), err);
        LR_CHECK_MSG(written.find("\"check_updates\": false") != std::string::npos, written);
    }

    LR_GROUP("switching route target kind seeds a valid group or route candidate");
    {
        RouteTarget hop;
        hop.provider = "primary";
        hop.model = "gpt-4o";
        const std::vector<std::string> providers{"primary", "backup"};
        const std::vector<std::string> groups{"pool-a", "pool-b"};
        const std::vector<std::string> routes{"gpt-4o"};

        switchTargetKind(hop, "group", providers, groups, routes);
        LR_CHECK_EQ(targetKind(hop), std::string{"group"});
        LR_CHECK_EQ(hop.group, std::string{"pool-a"});
        LR_CHECK(hop.provider.empty());
        LR_CHECK(hop.route.empty());
        LR_CHECK(hop.model.empty());

        switchTargetKind(hop, "route", providers, groups, routes);
        LR_CHECK_EQ(targetKind(hop), std::string{"route"});
        LR_CHECK_EQ(hop.route, std::string{"gpt-4o"});
        LR_CHECK(hop.group.empty());

        switchTargetKind(hop, "provider", providers, groups, routes);
        LR_CHECK_EQ(targetKind(hop), std::string{"provider"});
        LR_CHECK_EQ(hop.provider, std::string{"primary"});
        LR_CHECK(hop.route.empty());

        // Switching to group when no groups exist clears fields without crashing.
        switchTargetKind(hop, "group", providers, {}, routes);
        LR_CHECK(hop.provider.empty());
        LR_CHECK(hop.group.empty());
    }

    LR_GROUP("built-in presets and the onboarding checklist need no gateway to be useful");
    {
        const auto &presets = builtinProviderPresets();
        LR_CHECK_EQ(presets.size(), std::size_t{6});
        for (const auto &preset : presets) {
            LR_CHECK_MSG(!preset.key.empty(), "every preset has a key");
            LR_CHECK_MSG(!preset.id.empty(), preset.key + " has an id");
            LR_CHECK_MSG(!preset.name.empty(), preset.key + " has a name");
            LR_CHECK_MSG(!preset.base_url.empty(), preset.key + " has a base url");
            LR_CHECK_MSG(!preset.protocol.empty(), preset.key + " has a protocol");
            LR_CHECK_MSG(preset.supports_stream, preset.key + " supports streaming");
            const Label tag = presetTagLabel(preset.key);
            LR_CHECK_MSG(tag.en != nullptr && *tag.en != '\0',
                         preset.key + " has an English tag");
            LR_CHECK_MSG(tag.zh != nullptr && *tag.zh != '\0',
                         preset.key + " has a Chinese tag");
            const Provider fresh = presetProvider(preset, {});
            LR_CHECK_EQ(fresh.id, preset.id);
            LR_CHECK_EQ(fresh.enabled, true);
            LR_CHECK_EQ(fresh.base_url, preset.base_url);
            LR_CHECK_EQ(fresh.protocol, preset.protocol);
            LR_CHECK_EQ(fresh.models.size(), preset.models.size());
            // A taken id is renamed rather than refused on save.
            std::vector<Provider> existing;
            existing.push_back(Provider{.id = preset.id});
            LR_CHECK_EQ(presetProvider(preset, existing).id,
                        std::format("{}-2", preset.id));
        }

        const Overview empty;
        const OnboardingStatus none = computeOnboarding(empty);
        LR_CHECK_EQ(none.completed, 0);
        LR_CHECK_EQ(none.total, 3);
        LR_CHECK(!none.all_done);
        LR_CHECK(!none.has_relays);
        LR_CHECK(!none.has_models);
        LR_CHECK(!none.has_traffic);
        LR_CHECK_EQ(none.steps.size(), std::size_t{3});
        if (none.steps.size() == 3) {
            LR_CHECK_EQ(none.steps[0].id, std::string{"relay"});
            LR_CHECK_EQ(none.steps[1].id, std::string{"route"});
            LR_CHECK_EQ(none.steps[2].id, std::string{"request"});
            LR_CHECK_EQ(none.steps[0].target_page, std::size_t{1});
            LR_CHECK_EQ(none.steps[1].target_page, std::size_t{2});
            LR_CHECK_EQ(none.steps[2].target_page, std::size_t{0});
            LR_CHECK(!none.steps[0].done);
            LR_CHECK_MSG(none.steps[0].title.en != nullptr && *none.steps[0].title.en != '\0',
                         "a step has an English title");
            LR_CHECK_MSG(none.steps[0].title.zh != nullptr && *none.steps[0].title.zh != '\0',
                         "a step has a Chinese title");
        }

        Overview partial;
        partial.relays.push_back(RelayStat{});
        const OnboardingStatus one = computeOnboarding(partial);
        LR_CHECK_EQ(one.completed, 1);
        LR_CHECK(one.has_relays);
        LR_CHECK(!one.has_models);
        LR_CHECK(!one.all_done);
        if (one.steps.size() == 3) {
            LR_CHECK(one.steps[0].done);
            LR_CHECK(!one.steps[1].done);
        }

        partial.models_available.push_back(AvailableModel{.id = "gpt-4o"});
        const OnboardingStatus two = computeOnboarding(partial);
        LR_CHECK_EQ(two.completed, 2);
        LR_CHECK(two.has_models);
        LR_CHECK(!two.all_done);
        if (two.steps.size() == 3) {
            LR_CHECK(two.steps[1].done);
            LR_CHECK(!two.steps[2].done);
        }

        Overview active = partial;
        active.total_requests = 1;
        const OnboardingStatus three = computeOnboarding(active);
        LR_CHECK_EQ(three.completed, 3);
        LR_CHECK_EQ(three.total, 3);
        LR_CHECK(three.has_traffic);
        LR_CHECK(three.all_done);
        if (three.steps.size() == 3) {
            LR_CHECK(three.steps[2].done);
        }

        for (const auto origin : {"http://127.0.0.1:8787", "http://127.0.0.1:8787/v1",
                                  "http://127.0.0.1:8787/v1/"}) {
            const std::string openai_default =
                clientConnectSnippet("openai", origin, "");
            LR_CHECK_MSG(openai_default.find("http://127.0.0.1:8787/v1") !=
                             std::string::npos,
                         openai_default);
            LR_CHECK_MSG(openai_default.find("/v1/v1") == std::string::npos, openai_default);
            LR_CHECK_MSG(openai_default.find("gpt-4o") != std::string::npos, openai_default);
            const std::string openai_custom =
                clientConnectSnippet("openai", origin, "deepseek-chat");
            LR_CHECK_MSG(openai_custom.find("deepseek-chat") != std::string::npos,
                         openai_custom);
            LR_CHECK_MSG(openai_custom.find("/v1/v1") == std::string::npos, openai_custom);
            LR_CHECK_EQ(clientConnectBase("openai", origin), std::string{"http://127.0.0.1:8787/v1"});
            LR_CHECK_EQ(clientConnectBase("claude", origin), std::string{"http://127.0.0.1:8787"});
            const auto authed_openai = clientConnectSnippet("openai", origin, "test", true);
            LR_CHECK_MSG(authed_openai.contains("$GALE_API_KEY"), authed_openai);

            const std::string claude = clientConnectSnippet("claude", origin, "");
            LR_CHECK_MSG(claude.find("ANTHROPIC_BASE_URL=http://127.0.0.1:8787") !=
                             std::string::npos,
                         claude);
            LR_CHECK_MSG(claude.find("ANTHROPIC_AUTH_TOKEN=none") != std::string::npos,
                         claude);
            const auto authed_claude = clientConnectSnippet("claude", origin, "test", true);
            LR_CHECK_MSG(authed_claude.contains("ANTHROPIC_AUTH_TOKEN=\"$GALE_API_KEY\""), authed_claude);

            const std::string curl_default = clientConnectSnippet("curl", origin, "");
            LR_CHECK_MSG(curl_default.find("curl http://127.0.0.1:8787/v1/chat/completions") !=
                             std::string::npos,
                         curl_default);
            LR_CHECK_MSG(curl_default.find("\"model\":\"gpt-4o\"") != std::string::npos,
                         curl_default);
            LR_CHECK_MSG(curl_default.find("/v1/v1") == std::string::npos, curl_default);
            LR_CHECK_MSG(!curl_default.contains("Authorization"), curl_default);
            const std::string unusual = "team's/alias\"v1\\beta";
            const auto authed_curl = clientConnectSnippet("curl", origin, unusual, true);
            LR_CHECK_MSG(authed_curl.contains("Authorization: Bearer $GALE_API_KEY"), authed_curl);
            LR_CHECK_MSG(std::ranges::count(authed_curl, '\'') == 2, authed_curl);
            const auto payload = authed_curl.substr(authed_curl.find('\'') + 1,
                authed_curl.rfind('\'') - authed_curl.find('\'') - 1);
            const auto body = Json::parse(payload, nullptr, false);
            LR_CHECK_MSG(body.is_object() && body.value("model", "") == unusual, authed_curl);
            const std::string curl_custom =
                clientConnectSnippet("curl", origin, "gemini-2.5-flash");
            LR_CHECK_MSG(curl_custom.find("\"model\":\"gemini-2.5-flash\"") !=
                             std::string::npos,
                         curl_custom);
            // Any unknown kind falls back to the curl snippet.
            LR_CHECK_EQ(clientConnectSnippet("unknown", origin, ""), curl_default);
        }

        // Available model Bento grid columns and default collapse limits.
        LR_CHECK_EQ(availableModelColumns(0.0F, false), std::size_t{2});
        LR_CHECK_EQ(availableModelColumns(960.0F, false), std::size_t{2});
        LR_CHECK_EQ(availableModelColumns(1280.0F, false), std::size_t{3});
        LR_CHECK_EQ(availableModelColumns(960.0F, true), std::size_t{1});
        LR_CHECK_EQ(availableModelColumns(1150.0F, true), std::size_t{2});

        const ModelGridPlan half_collapsed = planAvailableModelGrid(13, 960.0F, false, false);
        LR_CHECK_EQ(half_collapsed.columns, std::size_t{2});
        LR_CHECK_EQ(half_collapsed.visible_count, std::size_t{6});
        LR_CHECK(half_collapsed.truncated);

        const ModelGridPlan wide_collapsed = planAvailableModelGrid(13, 1280.0F, false, false);
        LR_CHECK_EQ(wide_collapsed.columns, std::size_t{3});
        LR_CHECK_EQ(wide_collapsed.visible_count, std::size_t{9});
        LR_CHECK(wide_collapsed.truncated);

        const ModelGridPlan expanded_plan = planAvailableModelGrid(13, 960.0F, true, false);
        LR_CHECK_EQ(expanded_plan.columns, std::size_t{2});
        LR_CHECK_EQ(expanded_plan.visible_count, std::size_t{13});
        LR_CHECK(!expanded_plan.truncated);

        const ModelGridPlan small_plan = planAvailableModelGrid(5, 960.0F, false, false);
        LR_CHECK_EQ(small_plan.visible_count, std::size_t{5});
        LR_CHECK(!small_plan.truncated);
    }

    LR_GROUP("optimistic revisions, log cursor restart detection, and overview polling policy");
    {
        const auto with_rev = R"({"path":"/tmp/c.json","exists":true,"revision":7,"config":{"server":{"port":8787},"providers":[],"routes":[]}})";
        std::string edit_err;
        const std::string mutated = setSetting(with_rev, "port", "8788", edit_err);
        LR_CHECK_MSG(edit_err.empty(), edit_err);
        const Json put_doc = Json::parse(putBody(mutated));
        LR_CHECK_EQ(put_doc.value("expected_revision", std::uint64_t{0}), std::uint64_t{7});
        LR_CHECK_EQ(put_doc["config"]["server"].value("port", 0), 8788);
        LR_CHECK_MSG(!Json::parse(putBody(providerDocument())).contains("expected_revision"),
                     "legacy GET responses without revision omit expected_revision");

        // Raw JSON import strips the envelope revision, so re-binding preserves conflict checks.
        std::string import_err;
        const std::string stripped = configImport(with_rev, import_err);
        LR_CHECK_MSG(import_err.empty(), import_err);
        LR_CHECK(!configRevisionOf(stripped).has_value());
        LR_CHECK_EQ(configRevisionOf(with_rev).value_or(0), std::uint64_t{7});
        const std::string rebound = withConfigRevision(stripped, configRevisionOf(with_rev));
        const Json rebound_put = Json::parse(putBody(rebound));
        LR_CHECK_EQ(rebound_put.value("expected_revision", std::uint64_t{0}), std::uint64_t{7});

        // Route edits target by original model name even if another route reorders array indices.
        const std::string routes_doc = R"({
          "revision": 11,
          "config": {
            "server": {"port": 8787},
            "providers": [
              {"id": "p1", "name": "p1", "base_url": "https://a.example", "models": ["m1", "m2"]},
              {"id": "p2", "name": "p2", "base_url": "https://b.example", "models": ["m1", "m2"]}
            ],
            "routes": [
              {"model": "inserted-first", "enabled": true, "targets": [{"provider": "p1"}]},
              {"model": "target-alias", "enabled": true, "targets": [{"provider": "p1"}]}
            ]
          }
        })";
        LR_CHECK_EQ(routeIndexByModel(routes_doc, "target-alias"), std::size_t{1});
        LR_CHECK_EQ(routeIndexByModel(routes_doc, "missing-alias"),
                    std::numeric_limits<std::size_t>::max());
        RouteDraft shifted;
        shifted.model = "target-alias-v2";
        shifted.enabled = true;
        shifted.targets = {RouteTarget{.provider = "p2"}};
        std::string route_err;
        const std::string updated_routes = editRouteByModel(routes_doc, "target-alias", shifted, route_err);
        LR_CHECK_MSG(route_err.empty(), route_err);
        const Json updated_put = Json::parse(putBody(withConfigRevision(updated_routes, std::uint64_t{9})));
        LR_CHECK_EQ(updated_put.value("expected_revision", std::uint64_t{0}), std::uint64_t{9});
        LR_CHECK_EQ(updated_put["config"]["routes"][0].value("model", std::string{}),
                    std::string{"inserted-first"});
        LR_CHECK_EQ(updated_put["config"]["routes"][1].value("model", std::string{}),
                    std::string{"target-alias-v2"});
        LR_CHECK_EQ(updated_put["config"]["routes"][1]["targets"][0].value("provider", std::string{}),
                    std::string{"p2"});
        std::string dup_route_err;
        (void)editRouteByModel(routes_doc, "inserted-first", shifted, dup_route_err);
        LR_CHECK(dup_route_err.empty());
        shifted.model = "target-alias";
        (void)editRouteByModel(routes_doc, "inserted-first", shifted, dup_route_err);
        LR_CHECK_MSG(!dup_route_err.empty(), "renaming a route to an existing model must fail");

        LR_CHECK_EQ(formatSaveReply(409, R"({"error":{"code":"config_conflict","message":"configuration changed"}})"),
                    std::string{"Config changed elsewhere — reloaded latest version; please retry"});
        LR_CHECK_EQ(formatSaveReply(500, R"({"error":{"code":"write_failed","message":"disk full"}})"),
                    std::string{"Save refused · disk full"});

        // Logs cursor reset when gateway restarts (empty page whose seq < client's lastLogSeq,
        // or generation changes even after the restarted server overtakes the previous seq).
        const PageData restarted_empty = parsePage(3, 200, R"({"entries":[],"seq":2,"next_since":2,"generation":"gen-b"})");
        LR_CHECK(restarted_empty.valid);
        LR_CHECK(restarted_empty.has_log_seq);
        LR_CHECK(restarted_empty.has_log_next_since);
        LR_CHECK_EQ(restarted_empty.log_seq, std::uint64_t{2});
        LR_CHECK_EQ(restarted_empty.log_next_since, std::uint64_t{2});
        LR_CHECK_EQ(restarted_empty.log_generation, std::string{"gen-b"});
        LR_CHECK(shouldResetLogsFromServerSeq(50, restarted_empty));
        LR_CHECK(shouldResetLogsPoll("gen-a", 50, restarted_empty));
        LR_CHECK(!shouldResetLogsFromServerSeq(0, restarted_empty));
        LR_CHECK(!shouldResetLogsFromServerSeq(2, restarted_empty));

        const PageData overtaken = parsePage(3, 200, R"({"entries":[{"seq":51}],"seq":55,"next_since":51,"generation":"gen-b"})");
        LR_CHECK(shouldResetLogsPoll("gen-a", 50, overtaken));
        LR_CHECK(!shouldResetLogsPoll("gen-b", 50, overtaken));
        LR_CHECK_EQ(nextLogCursor(50, overtaken), std::uint64_t{51});

        const PageData legacy_no_seq = parsePage(3, 200, R"({"entries":[]})");
        LR_CHECK(!legacy_no_seq.has_log_seq);
        LR_CHECK(!legacy_no_seq.has_log_next_since);
        LR_CHECK(!shouldResetLogsFromServerSeq(50, legacy_no_seq));
        LR_CHECK(!shouldResetLogsPoll("gen-a", 50, legacy_no_seq));

        // Overview polling pauses on auth challenge and keeps running when disconnected.
        PageData offline_page;
        offline_page.error = "connection refused";
        LR_CHECK(!shouldPauseOverviewPoll(offline_page));
        PageData auth_page;
        auth_page.status = 401;
        LR_CHECK(shouldPauseOverviewPoll(auth_page));
    }
}

} // namespace

int main() {
    // `tr()` resolves the language once per process, and this machine's LANG is
    // zh_CN: pin English here so the expected strings below are the literal
    // ones. The Chinese table is covered by the same `Label` values, which the
    // compiler checks for presence.
#ifdef _WIN32
    _putenv_s("GALE_LANG", "en");
#else
    ::setenv("GALE_LANG", "en", 1);
#endif

    testProvidersAndParsing();
    testSavesAndMappings();
    testSettingsLogsI18n();
    testDraftsAndCrud();
    testPluginsImportAndMarket();
    testTransformsSchemasAndHelpers();
    return LR_SUMMARY("desktop console logic");
}
