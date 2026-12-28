#include "../src/lr_http.h"
#include "lr_test_check.h"

import gale.core;
import nlohmann.json;

int main() {
    using json = nlohmann::json;
    lr_test::ProxyEnvironment environment;
    const lr_test::EnvGuard stateEnv{"GALE_STATE_DIR"};
    const auto directory = std::filesystem::temp_directory_path() /
                           ("gale-management-" + gale::hexId(6));
    std::filesystem::create_directories(directory);
    stateEnv.assign(gale::pathToUtf8(directory));
    std::atomic<int> calls{0};
    std::string probePath, probeHeader;
    std::mutex probeMutex;
    httplib::Server relay;
    relay.Post("/chat/completions", [&](const auto &, auto &reply) {
        ++calls;
        reply.set_content(R"({"choices":[],"usage":{"prompt_tokens":5,"completion_tokens":3}})",
                          "application/json");
    });
    relay.Get("/v1beta/models", [&](const auto &request, auto &reply) {
        std::scoped_lock lock{probeMutex};
        probePath = request.path;
        probeHeader = request.get_header_value("x-goog-api-key");
        reply.set_content(R"({"models":[{"name":"models/gemini-fixture"}]})", "application/json");
    });
    relay.Get("/models", [&](const auto &request, auto &reply) {
        std::scoped_lock lock{probeMutex};
        probePath = request.path;
        probeHeader = request.get_header_value("authorization");
        reply.set_content(R"({"data":[{"id":"gpt-fixture"}]})", "application/json");
    });
    const int upstreamPort = relay.bind_to_any_port("127.0.0.1");
    LR_CHECK_MSG(upstreamPort > 0, "relay did not bind");
    std::thread worker([&] { relay.listen_after_bind(); });
    relay.wait_until_ready();
    {
        gale::AppConfig config;
        config.server.port = 0;
        config.server.persist_telemetry = false;
        config.server.response_cache_ttl_sec = 60;
        config.server.traffic_bucket_sec = 60;
        config.server.traffic_bucket_count = 10;
        config.providers = {{.id = "priced", .base_url = std::format("http://127.0.0.1:{}", upstreamPort),
                             .api_key = "stored-secret", .price_in_per_million = 2,
                             .price_out_per_million = 3}};
        config.routes = {{.model = "m", .targets = {{.provider = "priced"}}}};
        gale::ProxyServer proxy;
        const auto started = proxy.start(config);
        LR_CHECK_MSG(started.has_value(), started ? "" : started.error());
        if (started) {
            httplib::Client client{"127.0.0.1", proxy.boundPort()};
            client.set_read_timeout(5);
            LR_GROUP("the admin reader preserves every cache, usage, price and trend field");
            for (int i = 0; i < 2; ++i) {
                const auto response = client.Post("/v1/chat/completions", R"({"model":"m","messages":[]})",
                                                   "application/json");
                LR_CHECK_MSG(response && response->status == 200, response ? response->body : "no answer");
            }
            const auto direct = proxy.snapshot();
            const auto remote = gale::fetchStatus(direct.base_url);
            LR_CHECK_MSG(remote.reachable, remote.error);
            if (remote.reachable) {
                LR_CHECK_MSG(remote.snapshot.cache_enabled && remote.snapshot.cache_hits == 1 &&
                             remote.snapshot.cache_misses == 1 && remote.snapshot.cache_entries == 1,
                             "cache state was replaced by reader defaults");
                // Uptime changes during the HTTP round trip; everything else
                // must round-trip the exact serializer fields, not a subset.
                auto actual = json::parse(gale::toJsonString(remote.snapshot));
                auto expected = json::parse(gale::toJsonString(direct));
                actual.erase("uptime_sec");
                expected.erase("uptime_sec");
                LR_CHECK_MSG(actual == expected, "admin snapshot did not round-trip: " + actual.dump());
            }
            LR_CHECK_MSG(calls.load() == 1, "cached request was unnecessarily forwarded");
            LR_GROUP("inline probes honor the requested protocol and authentication");
            const json probe{{"protocol", "gemini"}, {"api_key", "fake-gemini-key"},
                             {"base_url", config.providers.front().base_url}};
            const auto reply = client.Post("/__gale/probe", probe.dump(), "application/json");
            LR_CHECK_MSG(reply && reply->status == 200, reply ? reply->body : "probe failed");
            {
                std::scoped_lock lock{probeMutex};
                LR_CHECK_MSG(probePath == "/v1beta/models" && probeHeader == "fake-gemini-key",
                             "inline probe used OpenAI's path or credential");
            }
            const auto wrapped = client.Post(
                "/__gale/probe",
                json{{"provider", {{"id", "wrapped"}, {"protocol", "gemini"},
                                   {"api_key", "wrapped-gemini-key"},
                                   {"base_url", config.providers.front().base_url}}}}.dump(),
                "application/json");
            LR_CHECK_MSG(wrapped && wrapped->status == 200, wrapped ? wrapped->body : "wrapped probe failed");
            {
                std::scoped_lock lock{probeMutex};
                LR_CHECK_MSG(probePath == "/v1beta/models" && probeHeader == "wrapped-gemini-key",
                             "wrapped inline probe lost protocol or credential");
            }
            const auto redacted = client.Post(
                "/__gale/probe",
                json{{"id", "priced"}, {"protocol", "openai"}, {"api_key", ""},
                     {"base_url", config.providers.front().base_url}}.dump(),
                "application/json");
            LR_CHECK_MSG(redacted && redacted->status == 200, redacted ? redacted->body : "redacted probe failed");
            {
                std::scoped_lock lock{probeMutex};
                LR_CHECK_MSG(probePath == "/models" && probeHeader == "Bearer stored-secret",
                             "inline probe for existing provider dropped stored secret");
            }
            const auto cleared = client.Post(
                "/__gale/probe",
                json{{"id", "priced"}, {"protocol", "openai"}, {"api_key", ""},
                     {"api_key_clear", true},
                     {"base_url", config.providers.front().base_url}}.dump(),
                "application/json");
            LR_CHECK_MSG(cleared && cleared->status == 200, cleared ? cleared->body : "cleared probe failed");
            {
                std::scoped_lock lock{probeMutex};
                LR_CHECK_MSG(probePath == "/models" && probeHeader.empty(),
                             "api_key_clear did not clear stored secret on inline probe");
            }
            const auto badWrapper = client.Post("/__gale/probe", R"({"provider":123})", "application/json");
            LR_CHECK_MSG(badWrapper && badWrapper->status == 422, "non-object wrapped probe was not rejected");
            const auto invalid = client.Post("/__gale/probe",
                R"({"base_url":"http://127.0.0.1:0","protocol":"gemini"})", "application/json");
            LR_CHECK_MSG(invalid && invalid->status == 422, "invalid inline probe was not rejected");

            LR_GROUP("optimistic config revisions prevent stale overwrites and logs keep a consistent cursor");
            const auto initialCfgRes = client.Get("/__gale/config");
            LR_CHECK_MSG(initialCfgRes && initialCfgRes->status == 200, "GET /__gale/config failed");
            if (initialCfgRes && initialCfgRes->status == 200) {
                const json get1 = json::parse(initialCfgRes->body, nullptr, false);
                LR_CHECK_MSG(get1.is_object() && get1.contains("revision") && get1["revision"].is_number_unsigned(),
                             initialCfgRes->body);
                const std::uint64_t rev1 = get1.value("revision", std::uint64_t{0});
                LR_CHECK(rev1 >= 1);

                // First writer wins cleanly with expected_revision == rev1 while preserving redacted secret.
                json firstDoc = get1["config"];
                firstDoc["server"]["log_capacity"] = 250;
                const auto put1 = client.Put("/__gale/config",
                                             json{{"config", firstDoc}, {"expected_revision", rev1}}.dump(),
                                             "application/json");
                LR_CHECK_MSG(put1 && put1->status == 200, put1 ? put1->body : "put1 failed");
                const json put1Body = json::parse(put1->body, nullptr, false);
                const std::uint64_t rev2 = put1Body.value("revision", std::uint64_t{0});
                LR_CHECK_MSG(rev2 > rev1, put1->body);
                LR_CHECK_EQ(proxy.config().server.log_capacity, 250);
                LR_CHECK_EQ(proxy.config().providers.front().api_key, std::string{"stored-secret"});

                // Competing stale writer holding rev1 gets 409 Conflict and cannot revert log_capacity.
                json staleDoc = get1["config"];
                staleDoc["server"]["log_capacity"] = 999;
                const auto stalePut = client.Put("/__gale/config",
                                                 json{{"config", staleDoc}, {"expected_revision", rev1}}.dump(),
                                                 "application/json");
                LR_CHECK_MSG(stalePut && stalePut->status == 409,
                             stalePut ? std::format("status={}", stalePut->status) : "stalePut failed");
                const json staleBody = json::parse(stalePut->body, nullptr, false);
                LR_CHECK_MSG(staleBody.contains("error") &&
                                 staleBody["error"].value("code", "") == "config_conflict" &&
                                 staleBody["error"].value("current_revision", std::uint64_t{0}) == rev2,
                             stalePut->body);
                LR_CHECK_EQ(proxy.config().server.log_capacity, 250);
                LR_CHECK_EQ(proxy.config().providers.front().api_key, std::string{"stored-secret"});

                // Callers omitting expected_revision remain backwards-compatible.
                staleDoc["server"]["log_capacity"] = 300;
                const auto unguardedPut = client.Put("/__gale/config", json{{"config", staleDoc}}.dump(),
                                                     "application/json");
                LR_CHECK_MSG(unguardedPut && unguardedPut->status == 200,
                             unguardedPut ? unguardedPut->body : "unguardedPut failed");
                LR_CHECK_EQ(proxy.config().server.log_capacity, 300);
            }

            const auto logsRes = client.Get("/__gale/logs?since=0&limit=50");
            LR_CHECK_MSG(logsRes && logsRes->status == 200, "GET /__gale/logs failed");
            std::string first_generation;
            if (logsRes && logsRes->status == 200) {
                const json logsJson = json::parse(logsRes->body, nullptr, false);
                LR_CHECK_MSG(logsJson.is_object() && logsJson.contains("entries") &&
                                 logsJson["entries"].is_array() && !logsJson["entries"].empty() &&
                                 logsJson.contains("seq") && logsJson["seq"].is_number_unsigned() &&
                                 logsJson.contains("next_since") && logsJson["next_since"].is_number_unsigned() &&
                                 logsJson.contains("generation") && logsJson["generation"].is_string(),
                             logsRes->body);
                first_generation = logsJson.value("generation", "");
                LR_CHECK(!first_generation.empty());
                if (logsJson["entries"].is_array() && !logsJson["entries"].empty()) {
                    const std::uint64_t tailSeq = logsJson["entries"].back().value("seq", std::uint64_t{0});
                    LR_CHECK(tailSeq <= logsJson["seq"].get<std::uint64_t>());
                    LR_CHECK_EQ(logsJson.value("next_since", std::uint64_t{0}), tailSeq);
                }
            }

            // Resumable limit=1 paging advances page-by-page without jumping to head_seq.
            (void)client.Post("/__gale/reload");
            (void)client.Post("/__gale/reset-stats");
            (void)client.Post("/v1/chat/completions", R"({"model":"m","messages":[]})",
                              "application/json");
            const std::string baseUrl = direct.base_url;
            const auto fullPage = gale::fetchLogs(baseUrl, 0, 50);
            LR_CHECK(fullPage.reachable && fullPage.entries.size() >= 3);
            if (fullPage.entries.size() >= 3) {
                const std::uint64_t startCursor =
                    fullPage.entries[fullPage.entries.size() - 3].seq - 1;
                const auto step1 = gale::fetchLogs(baseUrl, startCursor, 1);
                LR_CHECK(step1.reachable && step1.entries.size() == 1);
                LR_CHECK(step1.next_since < step1.seq);
                const auto step2 = gale::fetchLogs(baseUrl, step1.next_since, 1);
                LR_CHECK(step2.reachable && step2.entries.size() == 1);
                LR_CHECK(step2.entries[0].seq == step1.entries[0].seq + 1);
                const auto step3 = gale::fetchLogs(baseUrl, step2.next_since, 1);
                LR_CHECK(step3.reachable && step3.entries.size() == 1);
                LR_CHECK_EQ(step3.entries[0].seq, step3.next_since);
            }

            // Restarting the server assigns a new generation even on the same config.
            proxy.stop();
            const auto restarted = proxy.start(config);
            LR_CHECK_MSG(restarted.has_value(), restarted ? "" : restarted.error());
            if (restarted) {
                const auto secondPage = gale::fetchLogs(
                    std::format("http://127.0.0.1:{}", proxy.boundPort()), 0, 50);
                LR_CHECK(secondPage.reachable && !secondPage.generation.empty());
                LR_CHECK_MSG(secondPage.generation != first_generation,
                             std::format("old={} new={}", first_generation, secondPage.generation));
                proxy.stop();
            }
        }
    }
    relay.stop();
    worker.join();
    std::error_code ec;
    std::filesystem::remove_all(directory, ec);
    return LR_SUMMARY("test_management");
}
