#pragma once

#ifndef GALE_DESKTOP_MODULE_BUILD
#include "logic_base.hpp"
#endif

#ifndef LRDESKTOP_EXPORT
#define LRDESKTOP_EXPORT
#endif

LRDESKTOP_EXPORT namespace lrdesktop {


namespace detail {

// The overview document, read once into typed rows. Every field is read with a
// fallback because the server omits what sits at its default value: an older
// gateway sends no `hourly`, a cache-disabled one sends no `cache_hits`, and a
// window that insisted on them would show nothing at all.
inline Overview readOverview(const Json &root) {
    Overview out;
    out.version = text(root, "version");
    out.running = flag(root, "running", false);
    out.uptime_sec = number(root, "uptime_sec", 0.0);
    out.total_requests = count(root, "total_requests");
    out.total_success = count(root, "total_success");
    out.total_failure = count(root, "total_failure");
    out.active_requests = count(root, "active_requests");
    out.bytes_out = count(root, "bytes_out");
    out.tokens_prompt = count(root, "tokens_prompt");
    out.tokens_completion = count(root, "tokens_completion");
    out.latency_ms_avg = number(root, "latency_ms_avg", 0.0);
    out.cost_usd = number(root, "cost_usd", 0.0);
    out.breakers_open = integer(root, "breakers_open", 0);
    out.traffic_bucket_sec = integer(root, "traffic_bucket_sec", 3600);
    out.cache_enabled = flag(root, "cache_enabled", false);
    out.cache_hits = count(root, "cache_hits");
    out.cache_misses = count(root, "cache_misses");
    out.cache_entries = count(root, "cache_entries");

    if (const auto items = root.find("hourly"); items != root.end() && items->is_array()) {
        for (const auto &item : *items) {
            if (!item.is_object()) {
                continue;
            }
            TrafficBucket bucket;
            bucket.hour_unix = number(item, "hour_unix", 0.0);
            bucket.bucket_sec = integer(item, "bucket_sec", out.traffic_bucket_sec);
            bucket.requests = count(item, "requests");
            bucket.successes = count(item, "successes");
            bucket.failures = count(item, "failures");
            bucket.bytes_out = count(item, "bytes_out");
            bucket.cost_usd = number(item, "cost_usd", 0.0);
            out.hourly.push_back(std::move(bucket));
        }
    }
    if (const auto items = root.find("model_stats"); items != root.end() && items->is_array()) {
        for (const auto &item : *items) {
            if (!item.is_object()) {
                continue;
            }
            ModelStat stat;
            stat.model = text(item, "model");
            if (stat.model.empty()) {
                continue;
            }
            stat.requests = count(item, "requests");
            stat.successes = count(item, "successes");
            stat.failures = count(item, "failures");
            stat.tokens_prompt = count(item, "tokens_prompt");
            stat.tokens_completion = count(item, "tokens_completion");
            stat.cost_usd = number(item, "cost_usd", 0.0);
            stat.latency_ms_avg = number(item, "latency_ms_avg", 0.0);
            stat.last_used_unix = number(item, "last_used_unix", 0.0);
            out.models.push_back(std::move(stat));
        }
        // Busiest first: the table answers "what is being used", and the
        // server's own order is insertion order.
        std::ranges::stable_sort(out.models, [](const ModelStat &a, const ModelStat &b) {
            return a.requests > b.requests;
        });
    }
    if (const auto items = root.find("providers"); items != root.end() && items->is_array()) {
        for (const auto &item : *items) {
            if (!item.is_object()) {
                continue;
            }
            RelayStat stat;
            stat.provider = text(item, "provider");
            stat.requests = count(item, "requests");
            stat.successes = count(item, "successes");
            stat.failures = count(item, "failures");
            stat.aborted = count(item, "aborted");
            stat.retries_in = count(item, "retries_in");
            stat.bytes_out = count(item, "bytes_out");
            stat.bytes_in = count(item, "bytes_in");
            stat.tokens_prompt = count(item, "tokens_prompt");
            stat.tokens_completion = count(item, "tokens_completion");
            stat.latency_ms_avg = number(item, "latency_ms_avg", 0.0);
            stat.latency_ms_p95 = number(item, "latency_ms_p95", 0.0);
            stat.cost_usd = number(item, "cost_usd", 0.0);
            out.relays.push_back(std::move(stat));
        }
    }
    if (const auto items = root.find("health"); items != root.end() && items->is_array()) {
        for (const auto &item : *items) {
            if (!item.is_object()) {
                continue;
            }
            RelayHealth health;
            health.provider = text(item, "provider");
            health.state = text(item, "state");
            if (health.state.empty()) {
                health.state = "unknown";
            }
            health.consecutive_failures = integer(item, "consecutive_failures", 0);
            health.total_failures = count(item, "total_failures");
            health.last_error = text(item, "last_error");
            health.cooldown_remaining = number(item, "cooldown_remaining", 0.0);
            out.health.push_back(std::move(health));
        }
    }
    return out;
}


inline PageData &readOverviewPage(const Json &root, PageData &out) {
        if (!root.contains("total_requests")) {
            return out;
        }
        addMetric(out, {"Version", "版本"}, detail::text(root, "version"));
        addMetric(out, {"Requests", "请求数"}, detail::text(root, "total_requests"));
        addMetric(out, {"Active", "进行中"}, detail::text(root, "active_requests"));
        addMetric(out, {"Failures", "失败数"}, detail::text(root, "total_failure"));
        addMetric(out, {"Average latency (ms)", "平均延迟（毫秒）"}, detail::text(root, "latency_ms_avg"));
        out.overview = detail::readOverview(root);
        // `/status` carries no model list; a caller that merged `/v1/models`
        // in gets it read here so one page object holds both.
        if (const auto models = root.find("models"); models != root.end() && models->is_array()) {
            for (const auto &model : *models) {
                const std::string id =
                    model.is_string() ? model.get<std::string>() : detail::text(model, "id");
                if (id.empty()) {
                    continue;
                }
                out.overview.available_models.push_back(id);
                AvailableModel row;
                row.id = id;
                row.enabled = true;
                const auto meta = model.is_object() ? model.find("gale") : model.end();
                if (meta != model.end() && meta->is_object()) {
                    row.enabled = detail::flag(*meta, "enabled", true);
                    row.policy = detail::text(*meta, "policy");
                    if (const auto hops = meta->find("targets");
                        hops != meta->end() && hops->is_array()) {
                        for (const auto &hop : *hops) {
                            if (hop.is_string()) {
                                row.targets.push_back(hop.get<std::string>());
                            }
                        }
                    }
                }
                out.overview.models_available.push_back(std::move(row));
            }
        }
        out.valid = true;
    out.valid = true;
    return out;
}

} // namespace detail

// Auth challenges require user input, whereas transient disconnects should keep
// polling so Overview recovers automatically when the gateway returns.
inline bool shouldPauseOverviewPoll(const PageData &current) {
    return current.status == 401 || current.status == 403;
}

// ── onboarding checklist ────────────────────────────────────────────────────

struct OnboardingStep {
    std::string id;
    Label title;
    Label description;
    Label action;
    bool done = false;
    std::size_t target_page = 0;
};

struct OnboardingStatus {
    bool has_relays = false;
    bool has_models = false;
    bool has_traffic = false;
    int completed = 0;
    int total = 3;
    bool all_done = false;
    std::vector<OnboardingStep> steps;
};

// Pure computation over what `/status` and `/v1/models` already report, so the
// overview checklist needs no extra management endpoint.
inline OnboardingStatus computeOnboarding(const Overview &overview) {
    OnboardingStatus status;
    status.has_relays = !overview.relays.empty();
    status.has_models = !overview.models_available.empty();
    status.has_traffic = overview.total_requests > 0;
    status.steps.push_back(OnboardingStep{
        "relay",
        {"Add a relay", "添加中转站"},
        {"Enter an upstream base URL and API key.",
         "填写上游地址和密钥。"},
        {"Add relay", "添加中转站"},
        status.has_relays,
        1,
    });
    status.steps.push_back(OnboardingStep{
        "route",
        {"Add a model route", "配置模型路由"},
        {"Map a model name to one or more relays.",
         "把模型名指向一个或多个中转站。"},
        {"Configure routes", "配置路由"},
        status.has_models,
        2,
    });
    status.steps.push_back(OnboardingStep{
        "request",
        {"Send a test request", "发送测试请求"},
        {"Point your client at the local URL below.",
         "把下方本地地址填进你的客户端。"},
        {"Copy address", "复制地址"},
        status.has_traffic,
        0,
    });
    status.completed = 0;
    for (const auto &step : status.steps) {
        if (step.done) {
            ++status.completed;
        }
    }
    status.total = 3;
    status.all_done = status.completed == status.total;
    return status;
}

// Keep the copy-address action and the snippet in sync. Claude Code supplies
// its own /v1 prefix, whereas OpenAI clients expect it in the base URL.
inline std::string clientConnectBase(std::string_view kind, std::string_view origin_url) {
    std::string base{origin_url};
    while (!base.empty() && base.back() == '/') {
        base.pop_back();
    }
    if (base.size() >= 3 && base.compare(base.size() - 3, 3, "/v1") == 0) {
        base.resize(base.size() - 3);
        while (!base.empty() && base.back() == '/') {
            base.pop_back();
        }
    }
    return kind == "claude" ? base : base + "/v1";
}

// Accept only an auth flag: the clipboard must never receive the gateway key.
inline std::string clientConnectSnippet(std::string_view kind, std::string_view origin_url,
                                        std::string_view model_name, bool authenticated = false) {
    const auto base = clientConnectBase(kind, origin_url);
    const std::string_view model = model_name.empty() ? std::string_view{"gpt-4o"} : model_name;
    if (kind == "openai") {
        return std::format("BASE_URL: {}\nAPI_KEY:  {}\nMODEL:    {}",
                           base, authenticated ? "$GALE_API_KEY" : "none", model);
    }
    if (kind == "claude") {
        return std::format("export ANTHROPIC_BASE_URL={}\nexport ANTHROPIC_AUTH_TOKEN={}",
                           base, authenticated ? "\"$GALE_API_KEY\"" : "none");
    }
    // JSON quoting handles double quotes and backslashes; escape apostrophes
    // as JSON as well so the entire payload remains one single-quoted argument.
    auto quoted = Json(std::string{model}).dump();
    for (auto at = quoted.find('\''); at != std::string::npos; at = quoted.find('\'', at + 6))
        quoted.replace(at, 1, "\\u0027");
    return std::format(
        "curl {}/chat/completions \\\n  -H \"Content-Type: application/json\" \\\n{}"
        "  -d '{{\"model\":{},\"messages\":[{{\"role\":\"user\",\"content\":\"Hello!\"}}]}}'",
        base, authenticated ? "  -H \"Authorization: Bearer $GALE_API_KEY\" \\\n" : "", quoted);
}

// The width of a trend window: "24h" for hour-wide buckets, "2h" for
// minute-wide ones. The count alone would read as hours whatever the width is.
inline std::string trendWindow(std::size_t buckets, int bucket_sec) {
    const long long total = static_cast<long long>(buckets) * bucket_sec;
    if (total > 0 && total % 86400 == 0) {
        return std::format("{}d", total / 86400);
    }
    if (total > 0 && total % 3600 == 0) {
        return std::format("{}h", total / 3600);
    }
    return std::format("{}m", total / 60);
}

// Format the stored bucket timestamp in the desktop's local timezone.
inline std::string clockLabel(double unix_seconds, bool include_date = false) {
    if (unix_seconds <= 0.0) {
        return "—";
    }
    const std::time_t when = static_cast<std::time_t>(unix_seconds);
    std::tm parts{};
#if defined(_WIN32)
    localtime_s(&parts, &when);
#else
    localtime_r(&when, &parts);
#endif
    if (include_date) {
        return std::format("{:02}/{:02} {:02}:{:02}", parts.tm_mon + 1, parts.tm_mday,
                           parts.tm_hour, parts.tm_min);
    }
    return std::format("{:02}:{:02}", parts.tm_hour, parts.tm_min);
}

// The one-line answer for a selected interval: when it was, how much traffic it
// carried, and what that cost. Kept pure so the chart's selection is testable
// without a window.
inline std::string bucketDetail(const TrafficBucket &bucket) {
    return std::format("{} · {} {} · {} {} · {} {} · {} · {}", std::format("{} – {}", clockLabel(bucket.hour_unix, true),
                                   clockLabel(bucket.hour_unix + bucket.bucket_sec, true)),
                       humanCount(bucket.requests), tr({"requests", "请求"}),
                       humanCount(bucket.successes), tr({"ok", "成功"}),
                       humanCount(bucket.failures), tr({"failed", "失败"}),
                       humanBytes(bucket.bytes_out), usd(bucket.cost_usd));
}

// The relay health table's verdict for one row. A relay with a healthy breaker
// that has never been asked anything has not been shown healthy, so it reads
// `unknown` rather than `healthy`.
inline std::string_view healthLabel(std::string_view state, std::uint64_t requests) {
    if (state == "healthy") {
        return requests == 0 ? std::string_view{tr({"unknown", "未知"})}
                             : std::string_view{tr({"healthy", "健康"})};
    }
    if (state == "degraded") {
        return tr({"degraded", "降级"});
    }
    if (state == "open") {
        return tr({"open", "已熔断"});
    }
    return tr({"unknown", "未知"});
}

// The busiest interval's request count, which is what the trend scales to. The
// shape is relative, so an absolute axis would only add noise.
inline std::uint64_t trendPeak(const std::vector<TrafficBucket> &buckets) {
    std::uint64_t peak = 0;
    for (const auto &bucket : buckets) {
        peak = std::max(peak, bucket.requests);
    }
    return peak;
}

// One bar per bucket, scaled to the peak. Drawn as text because this toolkit
// has no chart primitive, and a bar of block characters is readable, copyable
// and needs no extra dependency.
inline std::string trendBar(std::uint64_t value, std::uint64_t peak, int width = 12) {
    if (peak == 0 || width <= 0) {
        return std::string(static_cast<std::size_t>(width), ' ');
    }
    const auto filled = static_cast<int>(
        std::max(0.0, std::round(static_cast<double>(value) / static_cast<double>(peak) * width)));
    std::string bar(static_cast<std::size_t>(filled), '#');
    bar.append(static_cast<std::size_t>(width - filled), '.');
    return bar;
}

// Responsive grid plan for overview available models so long model catalogs
// form balanced multi-column rows instead of a tall single column.
struct ModelGridPlan {
    std::size_t columns = 2;
    std::size_t visible_count = 0;
    bool truncated = false;
};

inline std::size_t availableModelColumns(float window_width, bool side_by_side = false) {
    const float w = window_width > 1.0F ? window_width : 1024.0F;
    const float effective = side_by_side ? (w - 340.0F) : w;
    if (effective >= 1150.0F) {
        return 3;
    }
    if (effective >= 640.0F) {
        return 2;
    }
    return 1;
}

inline ModelGridPlan planAvailableModelGrid(std::size_t total, float window_width,
                                            bool expanded, bool side_by_side = false) {
    const std::size_t cols = availableModelColumns(window_width, side_by_side);
    // Show up to 3 complete rows when collapsed (6 in 2-col, 9 in 3-col).
    const std::size_t collapsed_cap = std::max<std::size_t>(cols * 3, 6);
    if (expanded || total <= collapsed_cap) {
        return {.columns = cols, .visible_count = total, .truncated = false};
    }
    return {.columns = cols, .visible_count = collapsed_cap, .truncated = true};
}


} // namespace lrdesktop
