#pragma once

#include "lr_dump.h"
#include "lr_js_plugins.h"
#include "lr_plugin_login.h"
#include "lr_proxy_client_internal.h"

namespace gale {

namespace proxy_detail {

using json = nlohmann::json;
namespace h = httplib;

// Liveness and readiness, which answer two different questions and are
// therefore two endpoints.
//
// Liveness ("is this process alive?") answers before any credential is
// presented, because the things that ask it hold no key — a container runtime,
// a load balancer, a systemd unit — and gating it behind `server.api_key` turns
// every such probe into a 401 and reports a healthy proxy as down. It leaks
// nothing: the body is a constant, and it says only that the listener is up.
//
// Readiness ("should traffic be sent here?") is the one that may say no: a
// proxy whose config has no enabled relay can accept a connection and still
// cannot answer a single request, and a load balancer that keeps sending to it
// is sending to a proxy that will 503. `/health` is the historical name for the
// liveness probe and keeps meaning that, so an existing healthcheck does not
// silently change behaviour.
enum class HealthProbe { None, Live, Ready };

HealthProbe healthProbeFor(std::string_view path);

inline constexpr std::size_t kAffinityKeyChars = 4096;
inline constexpr std::size_t kMaxRequestBody = 64ull * 1024 * 1024;
inline constexpr std::size_t kStreamHighWatermark = 64 * 1024;
inline constexpr std::size_t kMaxErrorBody = 64 * 1024;
inline constexpr auto kStateFlushInterval = std::chrono::seconds{3};
inline constexpr std::size_t kPersistedLogEntries = 500;

#include "lr_media.h"

bool ciEqual(std::string_view a, std::string_view b);
bool safeAdminWrite(const h::Request &req);
bool headerExists(const std::vector<std::pair<std::string, std::string>> &headers,
                  std::string_view name);
std::string headerValue(const std::vector<std::pair<std::string, std::string>> &headers,
                        std::string_view name);
std::string headerValue(const std::map<std::string, std::string> &headers,
                        std::string_view name);
std::string stripTags(std::string_view html);
std::string extractTagContent(std::string_view html, std::string_view tag);

template <typename HeadersT>
bool isHtmlResponse(const HeadersT &headers, std::string_view body) {
    return isHtmlResponseBody(headerValue(headers, "content-type"), body);
}

template <typename HeadersT>
bool isCloudflareBlocked(int status, const HeadersT &headers, std::string_view body) {
    return isCloudflareBlockedBody(status, headerValue(headers, "server"),
                                   headerValue(headers, "cf-ray"), body);
}

template <typename HeadersT>
std::string summarizeHtmlError(std::string_view provider_id, int status,
                               const HeadersT &headers, std::string_view body) {
    const std::string cf_ray = headerValue(headers, "cf-ray");
    const bool is_cf_block = isCloudflareBlocked(
        status, headers, body);

    const std::string title = extractTagContent(body, "title");
    const std::string h1 = extractTagContent(body, "h1");
    const std::string h2 = extractTagContent(body, "h2");

    const std::string lower_body = toLower(body);
    const bool is_aliyun_waf = lower_body.find("aliyun_waf_") != std::string::npos ||
                               lower_body.find("aliyuncaptcha") != std::string::npos;

    std::string detail;
    if (is_aliyun_waf) {
        detail = "Aliyun WAF / captcha challenge";
    } else if (!h1.empty()) {
        detail = h1;
        if (!h2.empty() && h2 != h1) {
            detail += " — " + h2;
        }
    } else if (!title.empty()) {
        detail = title;
    } else {
        detail = truncateUtf8(stripTags(body), 160);
    }

    std::string prefix;
    if (is_cf_block) {
        prefix = "Cloudflare WAF / protection blocked request";
    } else if (status >= 200 && status < 300) {
        prefix = std::format("Upstream returned HTTP {} with unexpected HTML response", status);
    } else {
        prefix = std::format("Upstream returned HTTP {} with HTML error", status);
    }

    std::string msg;
    if (!detail.empty()) {
        msg = std::format("{} from `{}`: {}", prefix, provider_id, detail);
    } else {
        msg = std::format("{} from `{}`", prefix, provider_id);
    }

    if (!cf_ray.empty()) {
        msg += std::format(" (Ray ID: {})", cf_ray);
    }
    return msg;
}

// Headers that belong to one hop and must not be forwarded: the connection
// framing either side negotiated, and the length/encoding of a body the client

bool isHopByHop(std::string_view name);
std::string contentTypeOf(const UpstreamResult &result);
std::string contentTypeOf(const std::vector<std::pair<std::string, std::string>> &headers);
json errorBody(std::string message, std::string type, std::string code);
void sendError(h::Response &res, int status, std::string message,
               std::string type = "invalid_request_error",
               std::string code = "invalid_request");

// A relay's recent latencies, for the p95 the console shows. Kept here rather
// than in ProviderStat because it is a window over the last attempts, not a
// lifetime total — and it has no business being written to the state file.
struct LatencyWindow {
    static constexpr std::size_t kDepth = 64;
    std::array<double, kDepth> samples{};
    std::size_t count = 0;
    std::size_t next = 0;

    inline void add(double ms) {
        samples[next] = ms;
        next = (next + 1) % kDepth;
        if (count < kDepth) {
            ++count;
        }
    }

    inline double p95() const {
        if (count == 0) {
            return 0.0;
        }
        std::array<double, kDepth> sorted{};
        std::copy_n(samples.begin(), count, sorted.begin());
        // Nearest-rank: the smallest sample at or above 95% of the window, so
        // the value is always one the relay actually served.
        const std::size_t rank =
            static_cast<std::size_t>(std::ceil(0.95 * static_cast<double>(count))) - 1;
        std::nth_element(sorted.begin(), sorted.begin() + static_cast<long>(rank),
                         sorted.begin() + static_cast<long>(count));
        return sorted[rank];
    }
};

// The window an upstream asked for in `Retry-After`, in seconds.
//
// Only the delta-seconds form is read: it is what the APIs and relays this
// speaks to send, and leaving the date form unparsed costs nothing worse than
// the configured cooldown. The value is capped so a relay having a bad day
// cannot park itself for a week. Templated because the buffered path carries its
// headers as a map and the streamed bridge as a vector.
template <typename Headers>
double retryAfterSeconds(const Headers &headers) {
    constexpr double kMaxRetryAfter = 86400.0;
    const std::string raw = trim(headerValue(headers, "retry-after"));
    if (raw.empty()) {
        return 0.0;
    }
    long long seconds = 0;
    const auto *begin = raw.data();
    const auto *end = begin + raw.size();
    const auto parsed = std::from_chars(begin, end, seconds);
    if (parsed.ec != std::errc{} || parsed.ptr != end || seconds <= 0) {
        return 0.0;
    }
    return std::min<double>(static_cast<double>(seconds), kMaxRetryAfter);
}

// This process's id, for the pid file. There is no portable spelling of it, and

bool isLoopbackRoot(std::string_view root);
std::string existingInstance(const ServerConfig &server,
                             const std::filesystem::path &pid_path);
bool configTargetWritable(const std::string &path);
bool writePidFile(const std::filesystem::path &path, const ServerConfig &server,
                  const std::string &config_path);

struct LogRing {
    std::deque<LogEntry> entries;
    // Overwritten by setCapacity() from server.log_capacity before anything can
    // be pushed; the initial value tracks the same default so the two cannot
    // disagree about what an unconfigured core does.
    std::size_t capacity = static_cast<std::size_t>(ServerConfig{}.log_capacity);
    std::uint64_t next_seq = 1;

    inline void setCapacity(std::size_t value) {
        capacity = std::max<std::size_t>(16, value);
        while (entries.size() > capacity) {
            entries.pop_front();
        }
    }

    // Used only for the ring read back from the state file: the sequence keeps
    // counting from where the previous process stopped, so a console that has
    // cached `log_seq` does not see it jump backwards.
    inline void restore(std::deque<LogEntry> restored, std::uint64_t next) {
        entries = std::move(restored);
        for (const auto &entry : entries) {
            next = std::max(next, entry.seq + 1);
        }
        next_seq = std::max<std::uint64_t>(next, 1);
        while (entries.size() > capacity) {
            entries.pop_front();
        }
    }

    inline void push(LogEntry entry) {
        entry.seq = next_seq++;
        if (entry.time_unix == 0.0) {
            entry.time_unix = nowUnix();
        }
        entries.push_back(std::move(entry));
        while (entries.size() > capacity) {
            entries.pop_front();
        }
    }

    inline std::vector<LogEntry> since(std::uint64_t seq, std::size_t limit) const {
        std::vector<LogEntry> out;
        if (seq == 0) {
            // `since=0` means "I have nothing; show me the tail". Returning the
            // OLDEST entries instead would make a freshly opened log page show
            // whatever happened at startup and never the request just made.
            const std::size_t skip = entries.size() > limit ? entries.size() - limit : 0;
            out.reserve(entries.size() - skip);
            for (std::size_t i = skip; i < entries.size(); ++i) {
                out.push_back(entries[i]);
            }
            return out;
        }
        for (const auto &entry : entries) {
            if (entry.seq > seq) {
                out.push_back(entry);
                if (out.size() >= limit) {
                    break;
                }
            }
        }
        return out;
    }
};


// Everything one request carries through its attempts. Held by value on the
// stack of the handler, so a request never reads another request's fields —
// which a member on the server would have allowed.
struct RequestContext {
    bool attempted_upstream = false;
    std::string id;
    std::string kind;
    std::string method;
    std::string path;
    std::string ingress_protocol;
    std::string client_ip;
    std::string user_agent;
    std::string model;
    std::string body;
    // Which conversation this request belongs to, for prompt-cache affinity.
    // Empty when the feature is off or the body has nothing stable to key on.
    std::string affinity_key;
    bool stream = false;
    double started = 0.0;
    AppConfig config;
    std::uint64_t config_revision = 1;
    std::shared_ptr<detail::JsRequest> js;
    std::string caller_agent = "other";
    std::map<std::string, std::string> safe_headers;
    inline json jsContext() const {
        const auto &proto = ingress_protocol;
        json hdrs = json::object();
        for (const auto &[k, v] : safe_headers) {
            hdrs[k] = v;
        }
        return {{"model", model},
                {"stream", stream},
                {"path", path},
                {"agent", caller_agent},
                {"caller", {{"agent", caller_agent}, {"user_agent", user_agent}}},
                {"headers", std::move(hdrs)},
                {"protocol", proto == "openai" ? "chat" : (proto == "openai_responses" ? "responses" : proto)}};
    }
    inline json pluginMetadata() const {
        return {{"request_id", id}, {"kind", kind}, {"ingress_protocol", ingress_protocol},
                {"model", model}, {"stream", stream}};
    }
    // Conversation compaction, when enabled. Filled before the candidate loop:
    // the summary call goes through the same router as a normal request, so it
    // can live on a different relay. Only the ingress body is rewritten; the
    // client keeps its full history and the cache key stays on the original.
    bool compacted = false;
    // Every path that ends a request calls finish(), and for a streamed
    // response TWO lambdas can: the content provider when the stream completes,
    // and the resource releaser when httplib tears the response down. They hold
    // separate copies of this struct, so the flag has to be shared for "exactly
    // once" to mean anything — otherwise the second call double-counts the
    // request and logs a phantom abort.
    std::shared_ptr<std::atomic<bool>> reported =
        std::make_shared<std::atomic<bool>>(false);
};


// Parses one buffered response body and does both jobs at once: folds its
// usage counters into `stat` and reports whether a valid token count (an
// explicit zero included) was present. Kept here so the public wrappers
// `ProxyServer::accumulateUsage` and `tokenUsageReported` share one parse.
bool accumulateBufferedUsage(std::string_view body, ProviderStat &stat);

} // namespace proxy_detail

struct ProxyServer::Impl {
    using json = nlohmann::json;
    using HealthProbe = proxy_detail::HealthProbe;
    using LatencyWindow = proxy_detail::LatencyWindow;
    using LogRing = proxy_detail::LogRing;
    using RequestContext = proxy_detail::RequestContext;
    using MediaRequest = proxy_detail::MediaRequest;
    using MediaUsageFilter = proxy_detail::MediaUsageFilter;

    // Recreated on every start(). httplib's Server latches `is_decommissioned`
    // in stop() and refuses to bind again afterwards, so a console whose Stop
    // then Start would otherwise work exactly once. Owning it behind a pointer
    // and constructing a fresh one per start is the whole fix.
    std::unique_ptr<httplib::Server> server;
    detail::JsPlugins js_plugins;
    detail::PluginLogins plugin_logins;
    void restoreWorkBuddy(const AppConfig &current);
    std::filesystem::path jsDirectory() const;
    std::mutex js_usage_mutex;
    std::condition_variable js_usage_cv;
    std::deque<std::pair<std::shared_ptr<detail::JsRequest>, json>> js_usage;
    std::thread js_usage_worker;
    bool js_usage_stop = false;
    void startJsUsage();
    void stopJsUsage();

    // ── per-plugin auto-update ───────────────────────────────────────────────
    //
    // One hourly pass: ask the catalog what is current, then update the plugins
    // whose policy says yes. A plain thread with a stop flag, like the flusher —
    // this toolchain's libc++ does not link <stop_token>. The check runs off the
    // request path, and a failed download only costs the next tick.
    static constexpr auto kPluginUpdateInterval = std::chrono::hours(1);
    std::thread plugin_update_worker;
    std::atomic<bool> plugin_update_stop{false};
    std::mutex plugin_update_mutex;
    std::condition_variable plugin_update_cv;

    void startPluginUpdates();
    void stopPluginUpdates();
    Router router;
    // Two more gates in front of a relay, for two questions the breaker cannot
    // answer: is this relay full, and has this exact question already been
    // answered.
    UpstreamLimiter upstream_limiter;
    ResponseCache response_cache;
    // Round-robin state is per logical model, so one busy model cannot change
    // which relay another model starts on. Bounded like affinity: an arbitrary
    // pass-through model name must not grow this table forever.
    struct RoundRobinState {
        std::vector<std::string> providers;
        std::vector<std::int64_t> weights;
        std::vector<std::int64_t> current_weights;
    };
    static constexpr std::size_t kMaxRoundRobinModels = 256;
    mutable std::mutex round_robin_mutex;
    std::map<std::string, RoundRobinState, std::less<>> round_robin_state;

    mutable std::mutex config_mutex;
    // Serializes validation and publication of config changes with plugin removal.
    std::mutex config_write_mutex;
    AppConfig config;
    std::uint64_t config_revision = 1;
    // Actual transport is separate from the next-start settings in config.
    ServerConfig bound_server;
    std::string config_path;
    // Whether that path can actually be written; probed in setConfigPath().
    bool config_writable = false;

    std::thread runner;
    std::atomic<bool> running{false};
    std::atomic<bool> stopping{false};
    std::mutex shutdown_mutex;
    std::thread shutdown_thread;
    bool shutdown_scheduled = false;
    // Signed, and always released through releaseInFlight(): a counter that can
    // only be decremented is one bug away from wrapping to 4 billion.
    std::atomic<int> active_requests{0};
    std::atomic<int> bound_port{0};

    double started_unix = 0.0;

    // ── prompt-cache affinity ────────────────────────────────────────────────
    //
    // Which relay last answered a given conversation, and until when. Bounded on
    // both axes: entries expire, and the table is capped so a busy proxy with
    // many conversations cannot grow it without limit.
    struct Affinity {
        std::string provider;
        double expires_unix = 0.0;
    };
    static constexpr std::size_t kMaxAffinityEntries = 256;
    mutable std::mutex affinity_mutex;
    std::map<std::string, Affinity, std::less<>> affinity;

    std::string affinityProvider(const std::string &key, double now_unix);
    void rememberAffinity(const std::string &key, const std::string &provider, double ttl_sec,
                          double now_unix);
    // The last buckets of traffic, oldest first. Bounded by construction: the
    // oldest falls off when a new bucket starts. Both the width and the count
    // come from server.traffic_bucket_sec / server.traffic_bucket_count, so a
    // relay being debugged right now can be watched at minute resolution
    // instead of hour resolution.
    std::size_t traffic_bucket_count = 24;
    int traffic_bucket_sec = 3600;
    std::deque<TrafficBucket> hourly;

    mutable std::mutex telemetry_mutex;
    std::map<std::string, ProviderStat, std::less<>> stats;
    std::map<std::string, ModelStat, std::less<>> model_stats;
    std::map<std::string, LatencyWindow, std::less<>> latency_windows;
    LogRing log;
    std::string log_generation;
    std::uint64_t total_requests = 0;
    std::uint64_t total_success = 0;
    std::uint64_t total_failure = 0;
    std::uint64_t bytes_out = 0;
    std::uint64_t tokens_prompt = 0;
    std::uint64_t tokens_completion = 0;
    double cost_usd = 0.0;
    double latency_ms_avg = 0.0;

    // ── persisted telemetry ──────────────────────────────────────────────────
    //
    // Counters, per-relay and per-model stats, and the request ring are all in
    // memory, so without this every restart reset `status` to zeros and emptied the log.
    // They are written to `<state dir>/telemetry-<port>.json` on a short timer and on
    // stop(), and read back once per process at the first start().
    //
    // The path is fixed when the server starts and the switch is what moves at
    // runtime, so a request thread reading it (markStateDirty is on the hot
    // path) never races with a live config edit.
    std::filesystem::path state_path;
    // Set only once this process has written its own pid file, so stop() can
    // never remove the record of an instance that refused to start next to.
    std::filesystem::path pid_path;
    std::atomic<bool> persist_enabled{false};
    bool state_restored = false;
    bool state_write_failed = false;
    std::atomic<bool> state_dirty{false};
    // A plain thread with a stop flag rather than std::jthread: this toolchain's
    // libc++ exports stop_token's out-of-line helpers under an ABI tag the
    // linker does not match, so <stop_token> does not link here.
    std::atomic<bool> flush_stop{false};
    std::mutex flush_wait_mutex;
    std::condition_variable flush_wait;
    std::thread flusher;

    // ── OTLP metrics export ──────────────────────────────────────────────────
    //
    // The Prometheus endpoint is pull-based, which is the wrong shape for a
    // machine behind a home router or inside a container nobody scrapes. This
    // pushes the same numbers to a collector the operator already runs. The
    // endpoint is read under its own lock and re-read every tick, so editing it
    // in the console takes effect without a restart.
    mutable std::mutex otlp_mutex;
    std::string otlp_endpoint;
    double last_otlp_export_unix = 0.0;
    bool otlp_write_failed = false;

    AppConfig snapshotConfig() const;
    std::pair<AppConfig, std::uint64_t> snapshotConfigRevision() const;
    std::uint64_t configRevision() const;
    std::string configPath() const;
    bool configWritable() const;
    void scheduleShutdown(ProxyServer *owner);
    void joinShutdownThread();
    void setConfigPath(std::string path);

    ProviderStat &statFor(std::string_view provider);
    ModelStat &modelStatFor(std::string_view model);
    void appendLog(LogEntry entry);
    void releaseInFlight();
    std::string logged_body(const RequestContext &ctx, std::string_view body) const;
    static std::string strippedStateNote(int stripped);
    struct AttemptFacts {
        std::string provider;
        // What the relay was actually asked for, which differs from what the
        // client asked for whenever a route renames the model. Empty when no
        // relay was reached.
        std::string upstream_model;
        int status = 0;
        std::uint64_t bytes = 0;
        // The relay's own token report for this request, and what it cost at the
        // prices written down for it. Kept here as well as in recordAttempt()
        // because the hourly bucket needs them and it is accumulated per
        // *request*, while recordAttempt() sees every attempt.
        std::uint64_t prompt_tokens = 0;
        std::uint64_t completion_tokens = 0;
        double cost_usd = 0.0;
        bool usage_reported = false;
        std::uint64_t request_bytes = 0;
        std::string cache_status;
        std::string message;
        // Where the time went — see LogEntry for what each of the three means.
        double wait_ms = 0.0;
        double ttfb_ms = 0.0;
        double stream_ms = 0.0;
        // The answer as the client received it. Only kept when log_bodies is on
        // (the caller passes what it already capped).
        std::string response_body;
        bool failover = false;
        int attempt = 1;
        int attempts_total = 1;
    };
    void finish(const RequestContext &ctx, AttemptFacts facts);
    double latencyMetric(std::string_view provider) const;
    void noteHour(const AttemptFacts &facts, double cost_usd, double time_unix);
    void recordSystem(std::string message, std::string level = "info");
    void setPersistence(bool enabled);
    void markStateDirty();
    std::string stateJson() const;
    void reportStateProblem(std::string message);
    void writeState();
    void loadState();

    void validatePluginProviders(const AppConfig &config, ValidationReport &report) const;
    ValidationReport validateActiveConfig(const AppConfig &config) const;
    ProviderProbe probeActiveProvider(const ProviderConfig &provider);
    std::map<std::string, std::vector<std::string>> workbuddy_catalogs;
    std::expected<void, std::string> saveAccounts(const AppConfig &next);
    std::expected<std::string, std::string> connectWorkBuddy(const detail::PluginOAuth &oauth,
                                                           const ProviderConfig &transport);
    void applyConfig(const AppConfig &config);
    // ── config file watching ─────────────────────────────────────────────────
    //
    // Piggybacked on the flush tick rather than given a thread of its own: that
    // thread already exists, and three seconds is a fine resolution for a human
    // editing a file. Off unless server.reload_on_change is set.
    std::filesystem::file_time_type config_stamp{};
    std::uintmax_t config_size = 0;
    bool config_stamp_valid = false;
    void rememberConfigStamp();
    void checkConfigFile();
    void startFlusher();
    static constexpr double kOtlpIntervalSec = 30.0;
    static json otlpMetric(std::string name, std::string unit, double value,
                           std::string_view start_nano, std::string_view now_nano,
                           bool gauge, const json &attributes);
    static json otlpAttribute(std::string_view key, std::string_view value);
    std::string otlpPayload();
    void exportOtlp();
    void joinFlusher();
    void stopFlusher();
    enum class AttemptOutcome { Success, Failure, Aborted };
    void recordAttempt(const ProviderConfig &relay, std::string_view model,
                       AttemptOutcome outcome, double latency_ms,
                       std::uint64_t bytes, std::uint64_t prompt_tokens,
                       std::uint64_t completion_tokens, std::uint64_t bytes_in = 0,
                       double cost_usd = 0.0);
    void noteAffinity(const RequestContext &ctx, std::string_view provider,
                      AttemptOutcome outcome);
    void noteAbsorbed(std::string_view provider);
    void logFailover(const RequestContext &ctx, const std::string &provider, int attempt,
                     std::string upstream_model, double latency_ms, double wait_ms, int status,
                     std::string message, int attempts_total);

    static std::string requestKey(const httplib::Request &req);
    static bool authorized(const AppConfig &cfg, const httplib::Request &req);
    bool admitClient(const httplib::Request &req, httplib::Response &res, RequestContext &ctx);
    static void applyCors(const httplib::Request &req, httplib::Response &res);

    static std::vector<Candidate> order(std::vector<Candidate> candidates);
    static std::size_t attemptBudget(const AppConfig &cfg, std::size_t candidates);
    void rotateRoundRobin(const std::string &model, const AppConfig &config,
                          std::vector<Candidate> &candidates, bool advance = true);
    void applyPolicyToSlice(const std::string &rr_key, const std::string &model,
                            const std::string &policy, const AppConfig &config,
                            std::vector<Candidate> &candidates, bool advance_round_robin);
    void applyRoutingPolicy(const std::string &model, const AppConfig &config,
                            std::vector<Candidate> &candidates, bool advance_round_robin = true,
                            detail::JsRequest *js = nullptr, const json &meta = nullptr);
    json routeExplanation(const std::string &model);

    static json candidateSeats(const std::vector<Candidate> &candidates);
    static void applyPermutation(std::vector<Candidate> &candidates, const json &order);
    void serveJson(const httplib::Request &req, httplib::Response &res, std::string_view kind,
                   const MediaRequest *multipart = nullptr);
    int relayStream(const RequestContext &ctx, httplib::Response &res, const ProviderConfig &provider,
                    const Candidate &candidate, const std::string &path,
                    const std::string &payload, std::size_t attempt, std::size_t budget,
                    std::string &last_error, const std::string &ingress_protocol,
                    const std::string &request_type = "application/json",
                    bool opaque_response = false,
                    std::shared_ptr<UpstreamSlot> slot = nullptr,
                    int stripped_state = 0, std::shared_ptr<const detail::JsPlugin> plugin = nullptr,
                    json plugin_context = nullptr,
                    json js_context = nullptr, bool codex = false,
                    std::vector<std::pair<std::string, std::string>> plugin_headers = {});

    void registerApiRoutes();
    void registerPluginRoutes(ProxyServer &owner);
    void registerAdminRoutes(ProxyServer &owner);
};

} // namespace gale
