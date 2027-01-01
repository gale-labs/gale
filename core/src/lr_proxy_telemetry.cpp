module;

#include "lr_http.h"

module gale.core;

import std;
import nlohmann.json;

#include "lr_proxy_internal.h"

namespace gale {
using namespace proxy_detail;

namespace proxy_detail {

// ── log ring ─────────────────────────────────────────────────────────────────

// The one place the persisted telemetry document is shaped, and the reason the
// two readers below exist at all: `fetchStatus` / `fetchLogs` parse the same
// objects off the wire that the state file writes to disk.
ProviderStat providerStatFromJson(const json &item) {
    ProviderStat stat;
    stat.provider = item.value("provider", std::string{});
    stat.requests = item.value("requests", std::uint64_t{0});
    stat.successes = item.value("successes", std::uint64_t{0});
    stat.failures = item.value("failures", std::uint64_t{0});
    stat.aborted = item.value("aborted", std::uint64_t{0});
    stat.retries_in = item.value("retries_in", std::uint64_t{0});
    stat.bytes_out = item.value("bytes_out", std::uint64_t{0});
    stat.bytes_in = item.value("bytes_in", std::uint64_t{0});
    stat.tokens_prompt = item.value("tokens_prompt", std::uint64_t{0});
    stat.tokens_completion = item.value("tokens_completion", std::uint64_t{0});
    stat.protocol = item.value("protocol", "");
    stat.latency_ms_total = item.value("latency_ms_total", 0.0);
    stat.latency_ms_last = item.value("latency_ms_last", 0.0);
    stat.latency_ms_avg = item.value("latency_ms_avg", 0.0);
    stat.latency_ms_p95 = item.value("latency_ms_p95", 0.0);
    stat.last_used_unix = item.value("last_used_unix", 0.0);
    stat.cost_usd = item.value("cost_usd", 0.0);
    return stat;
}

ModelStat modelStatFromJson(const json &item) {
    ModelStat stat;
    stat.model = item.value("model", std::string{});
    stat.requests = item.value("requests", std::uint64_t{0});
    stat.successes = item.value("successes", std::uint64_t{0});
    stat.failures = item.value("failures", std::uint64_t{0});
    stat.tokens_prompt = item.value("tokens_prompt", std::uint64_t{0});
    stat.tokens_completion = item.value("tokens_completion", std::uint64_t{0});
    stat.cost_usd = item.value("cost_usd", 0.0);
    stat.latency_ms_avg = item.value("latency_ms_avg", 0.0);
    stat.last_used_unix = item.value("last_used_unix", 0.0);
    return stat;
}

TrafficBucket trafficBucketFromJson(const json &item) {
    TrafficBucket bucket;
    bucket.hour_unix = item.value("hour_unix", 0.0);
    bucket.bucket_sec = item.value("bucket_sec", 3600);
    bucket.requests = item.value("requests", std::uint64_t{0});
    bucket.successes = item.value("successes", std::uint64_t{0});
    bucket.failures = item.value("failures", std::uint64_t{0});
    bucket.bytes_out = item.value("bytes_out", std::uint64_t{0});
    bucket.tokens_prompt = item.value("tokens_prompt", std::uint64_t{0});
    bucket.tokens_completion = item.value("tokens_completion", std::uint64_t{0});
    bucket.cost_usd = item.value("cost_usd", 0.0);
    return bucket;
}

LogEntry logEntryFromJson(const json &item) {
    LogEntry entry;
    entry.seq = item.value("seq", std::uint64_t{0});
    entry.time_unix = item.value("time_unix", 0.0);
    entry.level = item.value("level", std::string{"info"});
    entry.request_id = item.value("request_id", std::string{});
    entry.kind = item.value("kind", std::string{});
    entry.method = item.value("method", std::string{});
    entry.path = item.value("path", std::string{});
    entry.ingress_protocol = item.value("ingress_protocol", std::string{});
    entry.client_ip = item.value("client_ip", std::string{});
    entry.user_agent = item.value("user_agent", std::string{});
    entry.model = item.value("model", std::string{});
    entry.provider = item.value("provider", std::string{});
    entry.upstream_model = item.value("upstream_model", std::string{});
    entry.upstream_protocol = item.value("upstream_protocol", std::string{});
    entry.status = item.value("status", 0);
    entry.stream = item.value("stream", false);
    entry.failover = item.value("failover", false);
    entry.attempt = item.value("attempt", 1);
    entry.attempts_total = item.value("attempts_total", 1);
    entry.latency_ms = item.value("latency_ms", 0.0);
    entry.wait_ms = item.value("wait_ms", 0.0);
    entry.ttfb_ms = item.value("ttfb_ms", 0.0);
    entry.stream_ms = item.value("stream_ms", 0.0);
    entry.request_bytes = item.value("request_bytes", std::uint64_t{0});
    entry.bytes = item.value("bytes", std::uint64_t{0});
    entry.prompt_tokens = item.value("prompt_tokens", std::uint64_t{0});
    entry.completion_tokens = item.value("completion_tokens", std::uint64_t{0});
    entry.cost_usd = item.value("cost_usd", 0.0);
    entry.cache_status = item.value("cache_status", std::string{});
    entry.message = item.value("message", std::string{});
    entry.request_body = item.value("request_body", std::string{});
    entry.response_body = item.value("response_body", std::string{});
    return entry;
}

} // namespace proxy_detail

// ── telemetry ────────────────────────────────────────────────────────────

ProviderStat &ProxyServer::Impl::statFor(std::string_view provider) {
    if (auto it = stats.find(provider); it != stats.end()) {
        return it->second;
    }
    ProviderStat fresh;
    fresh.provider = std::string{provider};
    return stats.emplace(std::string{provider}, std::move(fresh)).first->second;
}

ModelStat &ProxyServer::Impl::modelStatFor(std::string_view model) {
    if (auto it = model_stats.find(model); it != model_stats.end()) {
        return it->second;
    }
    constexpr std::size_t kMaxModelStats = 512;
    if (model_stats.size() >= kMaxModelStats) {
        auto oldest = model_stats.begin();
        for (auto it = std::next(model_stats.begin()); it != model_stats.end(); ++it) {
            if (it->second.last_used_unix < oldest->second.last_used_unix) {
                oldest = it;
            }
        }
        model_stats.erase(oldest);
    }
    ModelStat fresh;
    fresh.model = std::string{model};
    return model_stats.emplace(std::string{model}, std::move(fresh)).first->second;
}

void ProxyServer::Impl::appendLog(LogEntry entry) {
    std::scoped_lock lock{telemetry_mutex};
    log.push(std::move(entry));
    markStateDirty();
}

void ProxyServer::Impl::releaseInFlight() {
    int current = active_requests.load(std::memory_order_relaxed);
    while (current > 0 && !active_requests.compare_exchange_weak(
                              current, current - 1, std::memory_order_relaxed)) {
    }
}

// The one place a request is accounted for. Called exactly once per
// request, on every path, including the ones that never reached a relay.
// What one finished request owes the log. A struct rather than eight more
// positional arguments: `status, bytes, message, failover, attempt...` at a
// call site said nothing about which was which, and adding the upstream
// model and the response body made that worse rather than better.
// The answer as the log would keep it: only when the operator asked for
// bodies, and only up to the limit they set. The request body is capped the
// same way inside finish().
// Redacted before it is truncated, never after: a truncated key is still a
// prefix of a key, while a masked one is not a key at all.

std::string ProxyServer::Impl::logged_body(const RequestContext &ctx, std::string_view body) const {
    if (!ctx.config.server.log_bodies || ctx.kind == "audio" || ctx.kind == "images") {
        return {};
    }
    return truncateUtf8(redactSecrets(body),
                        static_cast<std::size_t>(ctx.config.server.log_body_limit));
}

// " · stripped 3 Responses state fields" when a relay's
// strip_responses_state removed something, and nothing at all when it did
// not — the log line for a stateless request should not carry a zero. The
// count is what turns "I enabled the workaround" into "it fired", which is
// the difference between reading the log and guessing at it.

std::string ProxyServer::Impl::strippedStateNote(int stripped) {
    if (stripped <= 0) {
        return {};
    }
    return std::format(" · stripped {} Responses state field{}", stripped,
                       stripped == 1 ? "" : "s");
}

void ProxyServer::Impl::finish(const RequestContext &ctx, AttemptFacts facts) {
    if (ctx.reported->exchange(true)) {
        return;
    }
    LogEntry entry;
    entry.level = facts.status >= 200 && facts.status < 300 ? "info" : "error";
    entry.request_id = ctx.id;
    entry.kind = ctx.kind;
    entry.method = ctx.method;
    entry.path = ctx.path;
    entry.ingress_protocol = ctx.ingress_protocol;
    entry.client_ip = ctx.client_ip;
    entry.user_agent = ctx.user_agent;
    entry.model = ctx.model;
    entry.provider = std::move(facts.provider);
    entry.upstream_model = std::move(facts.upstream_model);
    if (const ProviderConfig *provider = ctx.config.provider(entry.provider); provider != nullptr) {
        entry.upstream_protocol = provider->protocol.empty() ? "openai" : provider->protocol;
    }
    entry.status = facts.status;
    entry.stream = ctx.stream;
    entry.failover = facts.failover;
    entry.attempt = facts.attempt;
    entry.attempts_total = facts.attempts_total;
    entry.latency_ms = (nowUnix() - ctx.started) * 1000.0;
    entry.wait_ms = facts.wait_ms;
    entry.ttfb_ms = facts.ttfb_ms;
    entry.stream_ms = facts.stream_ms;
    entry.request_bytes = facts.request_bytes > 0 ? facts.request_bytes : ctx.body.size();
    entry.bytes = facts.bytes;
    entry.prompt_tokens = facts.prompt_tokens;
    entry.completion_tokens = facts.completion_tokens;
    entry.cost_usd = facts.cost_usd;
    entry.cache_status = std::move(facts.cache_status);
    entry.compacted = ctx.compacted;
    entry.message = std::move(facts.message);
    entry.response_body = std::move(facts.response_body);
    if (ctx.config.server.log_bodies) {
        const auto limit = static_cast<std::size_t>(ctx.config.server.log_body_limit);
        entry.request_body = truncateUtf8(redactSecrets(ctx.body), limit);
    }

    if (ctx.js && ctx.js->has("onUsage")) {
        std::scoped_lock lock{js_usage_mutex};
        if (js_usage.size() < 1024) {
            js_usage.emplace_back(ctx.js, json{{"provider", entry.provider}, {"model", entry.model},
                {"served", entry.upstream_model}, {"status", entry.status}, {"kind", entry.kind},
                {"ms", entry.latency_ms}, {"tries", entry.attempt}, {"cost", entry.cost_usd},
                {"tokens", {{"input", entry.prompt_tokens}, {"output", entry.completion_tokens}}}});
            js_usage_cv.notify_one();
        }
    }

    std::scoped_lock lock{telemetry_mutex};
    ++total_requests;
    if (facts.status >= 200 && facts.status < 300) {
        ++total_success;
    } else if (facts.status > 0) {
        ++total_failure;
    }
    bytes_out += facts.bytes;
    noteHour(facts, facts.cost_usd, nowUnix());
    if (!ctx.model.empty()) {
        auto &model_stat = modelStatFor(ctx.model);
        ++model_stat.requests;
        if (facts.status >= 200 && facts.status < 300) {
            ++model_stat.successes;
        } else if (facts.status > 0) {
            ++model_stat.failures;
        }
        if (entry.latency_ms > 0.0) {
            model_stat.latency_ms_avg +=
                (entry.latency_ms - model_stat.latency_ms_avg) /
                static_cast<double>(model_stat.requests);
        }
        model_stat.last_used_unix = nowUnix();
    }
    if (entry.latency_ms > 0.0) {
        latency_ms_avg = latency_ms_avg == 0.0
                             ? entry.latency_ms
                             : latency_ms_avg * 0.85 + entry.latency_ms * 0.15;
    }
    log.push(std::move(entry));
    markStateDirty();
    releaseInFlight();
}

// What a latency-aware policy orders by, read under the lock: building a
// whole Snapshot to get two numbers per candidate would be absurd.
double ProxyServer::Impl::latencyMetric(std::string_view provider) const {
    std::scoped_lock lock{telemetry_mutex};
    const auto it = stats.find(provider);
    if (it == stats.end()) {
        return 0.0;
    }
    return it->second.latency_ms_p95 > 0.0 ? it->second.latency_ms_p95
                                           : it->second.latency_ms_avg;
}

// Called under the telemetry lock from finish(), which is the one place a
// request — as opposed to an attempt — is accounted for, so a failover adds

void ProxyServer::Impl::noteHour(const AttemptFacts &facts, double cost_usd, double time_unix) {
    const double width = static_cast<double>(std::max(60, traffic_bucket_sec));
    const double hour = std::floor(time_unix / width) * width;
    if (hourly.empty() || hourly.back().hour_unix < hour) {
        hourly.push_back(TrafficBucket{});
        hourly.back().hour_unix = hour;
        hourly.back().bucket_sec = std::max(60, traffic_bucket_sec);
        while (hourly.size() > traffic_bucket_count) {
            hourly.pop_front();
        }
    }
    TrafficBucket &bucket = hourly.back();
    ++bucket.requests;
    if (facts.status >= 200 && facts.status < 300) {
        ++bucket.successes;
    } else if (facts.status > 0) {
        ++bucket.failures;
    }
    bucket.bytes_out += facts.bytes;
    bucket.tokens_prompt += facts.prompt_tokens;
    bucket.tokens_completion += facts.completion_tokens;
    bucket.cost_usd += cost_usd;
}


void ProxyServer::Impl::recordSystem(std::string message, std::string level) {
    LogEntry entry;
    entry.level = std::move(level);
    entry.kind = "system";
    entry.message = std::move(message);
    appendLog(std::move(entry));
}

// ── telemetry file ───────────────────────────────────────────────────────

void ProxyServer::Impl::setPersistence(bool enabled) {
    persist_enabled.store(enabled, std::memory_order_relaxed);
}

void ProxyServer::Impl::markStateDirty() {
    if (persist_enabled.load(std::memory_order_relaxed)) {
        state_dirty.store(true, std::memory_order_relaxed);
    }
}

// Assembled under the telemetry lock, written outside it: a request must not

std::string ProxyServer::Impl::stateJson() const {
    json root = json::object();
    root["version"] = 1;
    root["saved_unix"] = nowUnix();

    const auto attach = [](json &array, const std::string &text) {
        json node = json::parse(text, nullptr, false);
        if (!node.is_discarded()) {
            array.push_back(std::move(node));
        }
    };

    std::scoped_lock lock{telemetry_mutex};
    json counters = json::object();
    counters["total_requests"] = total_requests;
    counters["total_success"] = total_success;
    counters["total_failure"] = total_failure;
    counters["bytes_out"] = bytes_out;
    counters["tokens_prompt"] = tokens_prompt;
    counters["tokens_completion"] = tokens_completion;
    counters["latency_ms_avg"] = latency_ms_avg;
    counters["cost_usd"] = cost_usd;
    root["counters"] = std::move(counters);

    json providers = json::array();
    for (auto it = stats.begin(); it != stats.end(); ++it) {
        attach(providers, toJsonString(it->second));
    }
    root["providers"] = std::move(providers);

    json models = json::array();
    for (auto it = model_stats.begin(); it != model_stats.end(); ++it) {
        attach(models, toJsonString(it->second));
    }
    root["model_stats"] = std::move(models);

    json entries = json::array();
    const std::size_t skip = log.entries.size() > kPersistedLogEntries
                                 ? log.entries.size() - kPersistedLogEntries
                                 : 0;
    for (std::size_t i = skip; i < log.entries.size(); ++i) {
        attach(entries, toJsonString(log.entries[i]));
    }
    json ring = json::object();
    ring["next_seq"] = log.next_seq;
    ring["entries"] = std::move(entries);
    root["log"] = std::move(ring);

    // The hourly trend goes to disk with the rest, so a restart does not
    // erase the shape of the day.
    json hours = json::array();
    for (const auto &bucket : hourly) {
        json node = json::object();
        node["hour_unix"] = bucket.hour_unix;
        node["bucket_sec"] = bucket.bucket_sec;
        node["requests"] = bucket.requests;
        node["successes"] = bucket.successes;
        node["failures"] = bucket.failures;
        node["bytes_out"] = bucket.bytes_out;
        node["tokens_prompt"] = bucket.tokens_prompt;
        node["tokens_completion"] = bucket.tokens_completion;
        node["cost_usd"] = bucket.cost_usd;
        hours.push_back(std::move(node));
    }
    root["hourly"] = std::move(hours);

    return dumpJson(root, 2);
}

// Reported once per failure run rather than once per attempt: a full disk

void ProxyServer::Impl::reportStateProblem(std::string message) {
    if (state_write_failed) {
        return;
    }
    state_write_failed = true;
    recordSystem(std::move(message), "error");
}

void ProxyServer::Impl::writeState() {
    if (!persist_enabled.load(std::memory_order_relaxed) || state_path.empty()) {
        return;
    }
    const std::string text = stateJson();
    std::error_code ec;
    std::filesystem::create_directories(state_path.parent_path(), ec);

    // Same temp-then-rename dance as the config file: a reader sees either
    // the previous document or the new one, never a half-written one.
    auto temp = state_path;
    temp += std::format(".tmp-{}", hexId(4));
    {
        std::ofstream output{temp, std::ios::binary | std::ios::trunc};
        if (!output) {
            reportStateProblem(
                std::format("cannot write telemetry file {}", pathToUtf8(temp)));
            return;
        }
        output.write(text.data(), static_cast<std::streamsize>(text.size()));
        output.flush();
        if (!output) {
            output.close();
            std::filesystem::remove(temp, ec);
            reportStateProblem(
                std::format("write to telemetry file {} failed", pathToUtf8(temp)));
            return;
        }
    }
    std::filesystem::rename(temp, state_path, ec);
    if (ec) {
#ifdef _WIN32
        // Windows can refuse the replace above while the destination is
        // open elsewhere; remove-then-rename is the documented fallback.
        ec.clear();
        std::filesystem::remove(state_path, ec);
        ec.clear();
        std::filesystem::rename(temp, state_path, ec);
#endif
        if (ec) {
            std::filesystem::remove(temp, ec);
            reportStateProblem(std::format("cannot replace telemetry file {}: {}",
                                           pathToUtf8(state_path), ec.message()));
            return;
        }
    }
#ifndef _WIN32
    // The log can carry prompts when log_bodies is on, so this file is not
    // for other accounts to read.
    std::filesystem::permissions(state_path,
                                 std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace, ec);
#endif
    state_write_failed = false;
}

// Never fatal: a state file that cannot be read is a run that starts with

void ProxyServer::Impl::loadState() {
    if (!persist_enabled.load(std::memory_order_relaxed) || state_path.empty()) {
        return;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(state_path, ec)) {
        return;
    }
    std::ifstream input{state_path, std::ios::binary};
    if (!input) {
        recordSystem(std::format("cannot read telemetry file {}", pathToUtf8(state_path)),
                     "error");
        return;
    }
    const std::string text{std::istreambuf_iterator<char>{input},
                           std::istreambuf_iterator<char>{}};
    const json root = json::parse(text, nullptr, false);
    if (!root.is_object() || !root.contains("version") ||
        !root.at("version").is_number_integer() || root.at("version") != 1) {
        recordSystem(std::format("ignoring {}: not a readable gale telemetry file",
                                 pathToUtf8(state_path)),
                     "warning");
        return;
    }

    // Read into locals first. nlohmann's accessors throw when a hand-edited
    // file holds the wrong type for a key, and half-applied telemetry is
    // worse than none — so the members are only touched once the whole
    // document has been read successfully.
    std::uint64_t requests = 0;
    std::uint64_t successes = 0;
    std::uint64_t failures = 0;
    std::uint64_t bytes = 0;
    std::uint64_t prompt_tokens = 0;
    std::uint64_t completion_tokens = 0;
    double avg_latency = 0.0;
    double restored_cost = 0.0;
    bool cost_recorded = false;
    std::map<std::string, ProviderStat, std::less<>> restored_stats;
    std::map<std::string, ModelStat, std::less<>> restored_model_stats;
    std::deque<TrafficBucket> restored_hours;
    std::deque<LogEntry> entries;
    std::uint64_t next_seq = 1;
    try {
        if (const auto it = root.find("counters"); it != root.end() && it->is_object()) {
            requests = it->value("total_requests", std::uint64_t{0});
            successes = it->value("total_success", std::uint64_t{0});
            failures = it->value("total_failure", std::uint64_t{0});
            bytes = it->value("bytes_out", std::uint64_t{0});
            prompt_tokens = it->value("tokens_prompt", std::uint64_t{0});
            completion_tokens = it->value("tokens_completion", std::uint64_t{0});
            avg_latency = it->value("latency_ms_avg", 0.0);
            cost_recorded = it->contains("cost_usd");
            restored_cost = it->value("cost_usd", 0.0);
        }
        if (const auto it = root.find("providers"); it != root.end() && it->is_array()) {
            for (const auto &item : *it) {
                if (item.is_object()) {
                    ProviderStat stat = providerStatFromJson(item);
                    restored_stats[stat.provider] = std::move(stat);
                }
            }
        }
        if (const auto it = root.find("model_stats"); it != root.end() && it->is_array()) {
            for (const auto &item : *it) {
                if (!item.is_object()) {
                    continue;
                }
                ModelStat stat = modelStatFromJson(item);
                if (stat.model.empty()) {
                    continue;
                }
                restored_model_stats[stat.model] = std::move(stat);
            }
        }
        if (!cost_recorded) {
            // Older telemetry files still have each provider's cost.
            for (const auto &entry : restored_stats) restored_cost += entry.second.cost_usd;
        }
        if (const auto it = root.find("log"); it != root.end() && it->is_object()) {
            if (const auto list = it->find("entries"); list != it->end() && list->is_array()) {
                for (const auto &item : *list) {
                    if (item.is_object()) {
                        entries.push_back(logEntryFromJson(item));
                    }
                }
            }
            next_seq = it->value("next_seq", std::uint64_t{1});
        }
        if (const auto it = root.find("hourly"); it != root.end() && it->is_array()) {
            for (const auto &item : *it) {
                if (item.is_object()) restored_hours.push_back(trafficBucketFromJson(item));
            }
        }
    } catch (const std::exception &error) {
        recordSystem(std::format("ignoring {}: {}", pathToUtf8(state_path), error.what()),
                     "warning");
        return;
    }

    while (restored_model_stats.size() > 512) {
        auto oldest = restored_model_stats.begin();
        for (auto it = std::next(restored_model_stats.begin());
             it != restored_model_stats.end(); ++it) {
            if (it->second.last_used_unix < oldest->second.last_used_unix) {
                oldest = it;
            }
        }
        restored_model_stats.erase(oldest);
    }

    const std::size_t restored = entries.size();
    {
        std::scoped_lock lock{telemetry_mutex};
        total_requests = requests;
        total_success = successes;
        total_failure = failures;
        bytes_out = bytes;
        tokens_prompt = prompt_tokens;
        tokens_completion = completion_tokens;
        latency_ms_avg = avg_latency;
        cost_usd = restored_cost;
        for (auto it = restored_stats.begin(); it != restored_stats.end(); ++it) {
            stats[it->first] = std::move(it->second);
        }
        for (auto it = restored_model_stats.begin(); it != restored_model_stats.end(); ++it) {
            model_stats[it->first] = std::move(it->second);
        }
        log.restore(std::move(entries), next_seq);
        while (restored_hours.size() > traffic_bucket_count) {
            restored_hours.pop_front();
        }
        hourly = std::move(restored_hours);
    }
    recordSystem(std::format("restored {} log entries from {}", restored,
                             pathToUtf8(state_path)));
}

void ProxyServer::Impl::startFlusher() {
    if (flusher.joinable()) {
        return;
    }
    flush_stop.store(false, std::memory_order_relaxed);
    flusher = std::thread([this] {
        std::unique_lock lock{flush_wait_mutex};
        while (true) {
            // The predicate version, so a stop request wakes this instead of
            // holding up shutdown for the rest of the interval.
            flush_wait.wait_for(lock, kStateFlushInterval,
                                [this] { return flush_stop.load(std::memory_order_relaxed); });
            if (flush_stop.load(std::memory_order_relaxed)) {
                return;
            }
            // This thread owns no caller, so an escaping exception is
            // std::terminate and takes the proxy with it. Telemetry is
            // bookkeeping: losing one tick is always better than dropping
            // every in-flight request.
            try {
                if (state_dirty.exchange(false, std::memory_order_relaxed)) {
                    writeState();
                }
                checkConfigFile();
                exportOtlp();
            } catch (const std::exception &e) {
                recordSystem(std::format("telemetry flush failed: {}", e.what()), "error");
            } catch (...) {
                recordSystem("telemetry flush failed: unknown error", "error");
            }
        }
    });
}

// One OTLP sum or gauge metric, with optional attributes. `monotonic` is
// what tells a collector that a counter never decreases, which is the
// difference between a rate() and a garbage chart.
json ProxyServer::Impl::otlpMetric(std::string name, std::string unit, double value,
                       std::string_view start_nano, std::string_view now_nano,
                       bool gauge, const json &attributes) {
    json point = json::object();
    point["asDouble"] = value;
    point["timeUnixNano"] = std::string{now_nano};
    point["startTimeUnixNano"] = std::string{start_nano};
    if (!attributes.empty()) {
        point["attributes"] = attributes;
    }
    json metric = json::object();
    metric["name"] = std::move(name);
    metric["unit"] = std::move(unit);
    json body = json::object();
    body["dataPoints"] = json::array({std::move(point)});
    if (gauge) {
        metric["gauge"] = std::move(body);
    } else {
        // 2 is CUMULATIVE in the OTLP enumeration; 1 would be DELTA.
        body["aggregationTemporality"] = 2;
        body["isMonotonic"] = true;
        metric["sum"] = std::move(body);
    }
    return metric;
}

json ProxyServer::Impl::otlpAttribute(std::string_view key, std::string_view value) {
    return json::array({json{{"key", std::string{key}},
                             {"value", json{{"stringValue", std::string{value}}}}}});
}

std::string ProxyServer::Impl::otlpPayload() {
    std::uint64_t requests = 0;
    std::uint64_t successes = 0;
    std::uint64_t failures = 0;
    std::uint64_t bytes = 0;
    std::uint64_t prompt_tokens = 0;
    std::uint64_t completion_tokens = 0;
    double cost = 0.0;
    std::vector<ProviderStat> providers;
    {
        std::scoped_lock lock{telemetry_mutex};
        requests = total_requests;
        successes = total_success;
        failures = total_failure;
        bytes = bytes_out;
        prompt_tokens = tokens_prompt;
        completion_tokens = tokens_completion;
        cost = cost_usd;
        for (auto it = stats.begin(); it != stats.end(); ++it) {
            providers.push_back(it->second);
        }
    }
    const std::uint64_t active =
        static_cast<std::uint64_t>(std::max(0, active_requests.load()));
    const std::uint64_t cache_hits = response_cache.hits();
    const std::uint64_t cache_misses = response_cache.misses();
    const std::uint64_t cache_entries = response_cache.size();
    const std::uint64_t cache_enabled = response_cache.enabled() ? 1 : 0;

    // Nanosecond strings: OTLP JSON encodes a uint64 as a string, because a
    // JSON number cannot hold it. The window starts when the process did,
    // which is what makes a cumulative sum meaningful across a restart.
    const auto nano = [](double seconds) {
        return std::format("{}", static_cast<std::uint64_t>(seconds * 1e9));
    };
    const std::string start_nano = nano(started_unix > 0.0 ? started_unix : nowUnix());
    const std::string now_nano = nano(nowUnix());

    json metrics = json::array();
    metrics.push_back(otlpMetric("gale.requests", "1",
                                 static_cast<double>(requests), start_nano, now_nano, false,
                                 json::array()));
    metrics.push_back(otlpMetric("gale.successes", "1",
                                 static_cast<double>(successes), start_nano, now_nano, false,
                                 json::array()));
    metrics.push_back(otlpMetric("gale.failures", "1",
                                 static_cast<double>(failures), start_nano, now_nano, false,
                                 json::array()));
    metrics.push_back(otlpMetric("gale.bytes_out", "By",
                                 static_cast<double>(bytes), start_nano, now_nano, false,
                                 json::array()));
    metrics.push_back(otlpMetric("gale.tokens", "1",
                                 static_cast<double>(prompt_tokens + completion_tokens),
                                 start_nano, now_nano, false, json::array()));
    metrics.push_back(otlpMetric("gale.cost_usd", "USD", cost, start_nano, now_nano,
                                 false, json::array()));
    metrics.push_back(otlpMetric("gale.active_requests", "1",
                                 static_cast<double>(active), start_nano, now_nano, true,
                                 json::array()));
    metrics.push_back(otlpMetric("gale.breakers_open", "1",
                                 static_cast<double>(router.openBreakerCount(nowUnix())),
                                 start_nano, now_nano, true, json::array()));
    metrics.push_back(otlpMetric("gale.cache_enabled", "1",
                                 static_cast<double>(cache_enabled), start_nano, now_nano, true,
                                 json::array()));
    metrics.push_back(otlpMetric("gale.cache_hits", "1",
                                 static_cast<double>(cache_hits), start_nano, now_nano, false,
                                 json::array()));
    metrics.push_back(otlpMetric("gale.cache_misses", "1",
                                 static_cast<double>(cache_misses), start_nano, now_nano, false,
                                 json::array()));
    metrics.push_back(otlpMetric("gale.cache_entries", "1",
                                 static_cast<double>(cache_entries), start_nano, now_nano, true,
                                 json::array()));
    for (const auto &stat : providers) {
        const auto attributes = otlpAttribute("relay", stat.provider);
        metrics.push_back(otlpMetric("gale.relay.requests", "1",
                                     static_cast<double>(stat.requests), start_nano, now_nano,
                                     false, attributes));
        metrics.push_back(otlpMetric("gale.relay.failures", "1",
                                     static_cast<double>(stat.failures), start_nano, now_nano,
                                     false, attributes));
        metrics.push_back(otlpMetric("gale.relay.cost_usd", "USD", stat.cost_usd,
                                     start_nano, now_nano, false, attributes));
        metrics.push_back(otlpMetric("gale.relay.latency_ms_p95", "ms",
                                     stat.latency_ms_p95, start_nano, now_nano, true,
                                     attributes));
    }

    json payload = json::object();
    payload["resourceMetrics"] = json::array({json{
        {"resource", json{{"attributes", otlpAttribute("service.name", "gale")}}},
        {"scopeMetrics", json::array({json{
            {"scope", json{{"name", "gale"}, {"version", std::string{kVersion}}}},
            {"metrics", std::move(metrics)}}})}
    }});
    return dumpJson(payload);
}

void ProxyServer::Impl::exportOtlp() {
    std::string endpoint;
    {
        std::scoped_lock lock{otlp_mutex};
        endpoint = otlp_endpoint;
    }
    if (endpoint.empty()) {
        otlp_write_failed = false;
        return;
    }
    const double now = nowUnix();
    if (last_otlp_export_unix > 0.0 && now - last_otlp_export_unix < kOtlpIntervalSec) {
        return;
    }
    last_otlp_export_unix = now;

    // A synthetic provider rather than a bespoke HTTP call: the collector is
    // just another HTTPS endpoint, and reusing the upstream unit means the
    // trust store, the timeouts and the error text are the same ones every
    // relay already goes through.
    ProviderConfig sink;
    sink.id = "otlp";
    sink.base_url = endpoint;
    sink.timeout_sec = 10;
    sink.connect_timeout_sec = 5;
    const UpstreamResult result =
        upstreamPostRaw(sink, "/v1/metrics", otlpPayload(), "application/json");
    if (!result.ok || result.status < 200 || result.status >= 300) {
        // Reported once per failure run, like the telemetry file: a collector
        // that is down would otherwise fill the log it cannot receive.
        if (!otlp_write_failed) {
            otlp_write_failed = true;
            recordSystem(result.ok
                             ? std::format("OTLP export to {} failed with HTTP {}", endpoint,
                                           result.status)
                             : std::format("OTLP export to {} failed: {}", endpoint,
                                           result.error),
                         "error");
        }
        return;
    }
    otlp_write_failed = false;
}

// Requests a stop and joins. No final write: used by the paths where there
// is nothing worth persisting.
void ProxyServer::Impl::joinFlusher() {
    flush_stop.store(true, std::memory_order_relaxed);
    flush_wait.notify_all();
    if (flusher.joinable()) {
        flusher.join();
    }
}

// Joins and writes the final document — after the caller's last log entry,
// so "stopped" is in the file.
void ProxyServer::Impl::stopFlusher() {
    joinFlusher();
    writeState();
}

// `bytes` is what went downstream; `bytes_in` is what went upstream, which
// is the number that tells an operator whether a relay is being fed the
// context it was told to expect. The two prices are the relay's own, in
// dollars per million tokens; 0 means "not written down", and then the
// attempt costs nothing to the counter rather than costing a guess.
void ProxyServer::Impl::recordAttempt(const ProviderConfig &relay, std::string_view model,
                   AttemptOutcome outcome, double latency_ms,
                   std::uint64_t bytes, std::uint64_t prompt_tokens,
                   std::uint64_t completion_tokens, std::uint64_t bytes_in,
                   double cost_usd) {
    std::scoped_lock lock{telemetry_mutex};
    const auto &provider = relay.id;
    auto &stat = statFor(provider);
    // A reused slug must not transfer another protocol's traffic.
    const std::string protocol = relay.protocol.empty() ? "openai" : relay.protocol;
    if (!stat.protocol.empty() && stat.protocol != protocol) {
        stat = ProviderStat{};
        stat.provider = provider;
        latency_windows.erase(provider);
    }
    stat.protocol = protocol;
    stat.latency_ms_total += latency_ms;
    ++stat.requests;
    switch (outcome) {
    case AttemptOutcome::Success: ++stat.successes; break;
    case AttemptOutcome::Failure: ++stat.failures; break;
    case AttemptOutcome::Aborted: ++stat.aborted; break;
    }
    stat.bytes_out += bytes;
    stat.bytes_in += bytes_in;
    // Priced at the call site rather than at display time: the operator may
    // correct a price later, and the cost already incurred is not re-derived
    // from the new one. The formula is estimateCost(), shared with the CLI's
    // one-off tools so the two cannot drift.
    stat.cost_usd += cost_usd;
    this->cost_usd += cost_usd;
    stat.tokens_prompt += prompt_tokens;
    stat.tokens_completion += completion_tokens;
    if (!model.empty()) {
        auto &model_stat = modelStatFor(model);
        model_stat.tokens_prompt += prompt_tokens;
        model_stat.tokens_completion += completion_tokens;
        model_stat.cost_usd += cost_usd;
    }
    stat.last_used_unix = nowUnix();
    if (latency_ms > 0.0) {
        stat.latency_ms_last = latency_ms;
        stat.latency_ms_avg =
            stat.latency_ms_avg == 0.0 ? latency_ms : stat.latency_ms_avg * 0.75 + latency_ms * 0.25;
        auto &window = latency_windows[std::string{provider}];
        window.add(latency_ms);
        stat.latency_ms_p95 = window.p95();
    }
    tokens_prompt += prompt_tokens;
    tokens_completion += completion_tokens;
}

// Remembers which relay served a conversation, so its next turn is routed
// back there and the provider can reuse the cached prompt prefix.
void ProxyServer::Impl::noteAffinity(const RequestContext &ctx, std::string_view provider,
                  AttemptOutcome outcome) {
    if (outcome != AttemptOutcome::Success) {
        return;
    }
    rememberAffinity(ctx.affinity_key, std::string{provider},
                     static_cast<double>(ctx.config.server.session_affinity_sec), nowUnix());
}

// A relay that answered a request an earlier relay had already failed.

// is a different fact from "this relay was asked and worked".
void ProxyServer::Impl::noteAbsorbed(std::string_view provider) {
    std::scoped_lock lock{telemetry_mutex};
    ++statFor(provider).retries_in;
}

// A relay that was passed over, as its own entry: the request's own entry is
// written once at the end and cannot say which candidate failed. This is the
// line an operator reads when asking why a request moved on, so it carries

// without them a failover reads as "something went wrong, somewhere,
// eventually".
void ProxyServer::Impl::logFailover(const RequestContext &ctx, const std::string &provider, int attempt,
                 std::string upstream_model, double latency_ms, double wait_ms, int status,
                 std::string message, int attempts_total) {
    LogEntry entry;
    entry.level = "warn";
    entry.request_id = ctx.id;
    entry.kind = ctx.kind;
    entry.method = ctx.method;
    entry.path = ctx.path;
    entry.ingress_protocol = ctx.ingress_protocol;
    entry.client_ip = ctx.client_ip;
    entry.user_agent = ctx.user_agent;
    entry.model = ctx.model;
    entry.upstream_model = std::move(upstream_model);
    entry.provider = provider;
    if (const ProviderConfig *selected = ctx.config.provider(provider); selected != nullptr) {
        entry.upstream_protocol =
            selected->protocol.empty() ? "openai" : selected->protocol;
    }
    entry.status = status;
    entry.stream = ctx.stream;
    entry.attempt = attempt + 1;
    entry.attempts_total = attempts_total > 0 ? attempts_total : 1;
    entry.failover = true;
    entry.latency_ms = latency_ms;
    entry.wait_ms = wait_ms;
    // A relay that never answered spent its whole latency getting there.
    entry.ttfb_ms = latency_ms;
    entry.request_bytes = ctx.body.size();
    entry.message = std::move(message);
    if (ctx.config.server.log_bodies) {
        entry.request_body = truncateUtf8(
            redactSecrets(ctx.body),
            static_cast<std::size_t>(ctx.config.server.log_body_limit));
    }
    appendLog(std::move(entry));
}

Snapshot ProxyServer::snapshot() const {
    Snapshot out;
    const AppConfig cfg = impl_->snapshotConfig();

    out.running = impl_->running.load();
    {
        std::scoped_lock lock{impl_->config_mutex};
        out.host = impl_->bound_server.host;
        out.port = impl_->bound_port.load();
        auto bound = impl_->bound_server;
        bound.port = out.port;
        out.base_url = serverBaseUrl(bound);
    }
    out.started_unix = impl_->started_unix;
    out.uptime_sec = out.running ? nowUnix() - impl_->started_unix : 0.0;
    out.version = std::string{kVersion};
    out.breakers_open = impl_->router.openBreakerCount(nowUnix());
    out.active_requests = static_cast<std::uint64_t>(std::max(0, impl_->active_requests.load()));
    out.config_path = impl_->configPath();
    out.config_writable = impl_->configWritable();

    {
        std::scoped_lock lock{impl_->telemetry_mutex};
        out.total_requests = impl_->total_requests;
        out.total_success = impl_->total_success;
        out.total_failure = impl_->total_failure;
        out.bytes_out = impl_->bytes_out;
        out.tokens_prompt = impl_->tokens_prompt;
        out.tokens_completion = impl_->tokens_completion;
        out.cost_usd = impl_->cost_usd;
        out.hourly.assign(impl_->hourly.begin(), impl_->hourly.end());
        out.traffic_bucket_sec = impl_->traffic_bucket_sec;
        out.traffic_bucket_count = static_cast<int>(impl_->traffic_bucket_count);
        out.latency_ms_avg = impl_->latency_ms_avg;
        out.log_seq = impl_->log.next_seq > 0 ? impl_->log.next_seq - 1 : 0;
        for (const auto &entry : impl_->model_stats) {
            out.model_stats.push_back(entry.second);
        }
        for (const auto &provider : cfg.providers) {
            if (auto it = impl_->stats.find(provider.id); it != impl_->stats.end()) {
                out.providers.push_back(it->second);
            } else {
                ProviderStat empty;
                empty.provider = provider.id;
                out.providers.push_back(std::move(empty));
            }
        }
    }
    out.cache_enabled = impl_->response_cache.enabled();
    out.cache_hits = impl_->response_cache.hits();
    out.cache_misses = impl_->response_cache.misses();
    out.cache_entries = impl_->response_cache.size();
    out.health = impl_->router.health(nowUnix());
    return out;
}

std::vector<LogEntry> ProxyServer::logsSince(std::uint64_t seq, std::size_t limit) const {
    std::scoped_lock lock{impl_->telemetry_mutex};
    return impl_->log.since(seq, limit);
}

void ProxyServer::clearLogs() {
    std::scoped_lock lock{impl_->telemetry_mutex};
    impl_->log.entries.clear();
    // Marked so a cleared log is not resurrected from the file by the next
    // start(): the operator asked for it gone.
    impl_->markStateDirty();
}

void ProxyServer::resetStats() {
    {
        std::scoped_lock lock{impl_->telemetry_mutex};
        impl_->stats.clear();
        impl_->model_stats.clear();
        impl_->latency_windows.clear();
        impl_->total_requests = 0;
        impl_->total_success = 0;
        impl_->total_failure = 0;
        impl_->bytes_out = 0;
        impl_->tokens_prompt = 0;
        impl_->tokens_completion = 0;
        impl_->cost_usd = 0.0;
        impl_->hourly.clear();
        impl_->latency_ms_avg = 0.0;
    }
    impl_->router.resetHealth();
    {
        std::scoped_lock lock{impl_->round_robin_mutex};
        impl_->round_robin_state.clear();
    }
    impl_->recordSystem("counters reset");
}

std::string ProxyServer::adminUrl(const std::string &host, int port, std::string_view path) {
    ServerConfig config;
    config.host = host;
    config.port = port;
    return serverBaseUrl(config, path);
}

std::string ProxyServer::adminUrl(const ServerConfig &server, std::string_view path) {
    return serverBaseUrl(server, path);
}

namespace proxy_detail {

bool accumulateBufferedUsage(std::string_view body, ProviderStat &stat) {
    const json root = json::parse(body, nullptr, false);
    if (root.is_discarded()) {
        return false;
    }
    const auto add = [](std::uint64_t a, std::uint64_t b) {
        return b > std::numeric_limits<std::uint64_t>::max() - a
            ? std::numeric_limits<std::uint64_t>::max() : a + b;
    };
    bool reported = false;
    const auto pull = [&](const json &node) {
        if (!node.is_object()) {
            return;
        }
        const auto it = node.find("usage");
        if (it != node.end() && it->is_object()) {
            const auto number = [&](const char *key) -> std::uint64_t {
                const auto value = it->find(key);
                if (value == it->end()) return 0;
                if (value->is_number_unsigned()) {
                    reported = true;
                    return value->get<std::uint64_t>();
                }
                if (value->is_number_float()) {
                    const double n = value->get<double>();
                    if (n >= 0 && n < 18446744073709551616.0 && std::floor(n) == n) {
                        reported = true;
                        return static_cast<std::uint64_t>(n);
                    }
                }
                return 0;
            };
            // OpenAI spells these prompt/completion; the Messages-shaped relays
            // that also expose /v1/chat/completions spell them input/output.
            stat.tokens_prompt = add(stat.tokens_prompt, add(number("prompt_tokens"), number("input_tokens")));
            stat.tokens_completion = add(stat.tokens_completion, add(number("completion_tokens"), number("output_tokens")));
        }
        const auto it_gemini = node.find("usageMetadata");
        if (it_gemini != node.end() && it_gemini->is_object()) {
            const auto number = [&](const char *key) -> std::uint64_t {
                const auto value = it_gemini->find(key);
                if (value == it_gemini->end() || !value->is_number_unsigned()) return 0;
                reported = true;
                return value->get<std::uint64_t>();
            };
            stat.tokens_prompt = add(stat.tokens_prompt, number("promptTokenCount"));
            stat.tokens_completion = add(stat.tokens_completion, number("candidatesTokenCount"));
        }
    };

    // Buffered accounting only reads these top-level envelopes. Stream events
    // have additional nesting; recognizing it here would refund an uncounted
    // response as though it explicitly reported zero tokens.
    if (root.is_object()) {
        pull(root);
    } else if (root.is_array()) {
        for (const auto &item : root) {
            pull(item);
        }
    }
    return reported;
}

} // namespace proxy_detail

void ProxyServer::accumulateUsage(std::string_view body, ProviderStat &stat) {
    (void)accumulateBufferedUsage(body, stat);
}

bool tokenUsageReported(std::string_view body) {
    ProviderStat stat;
    return accumulateBufferedUsage(body, stat);
}

} // namespace gale
