module;

#include "lr_http.h"

module gale.core;

import std;
import nlohmann.json;

#include "lr_proxy_internal.h"

namespace gale {
using namespace proxy_detail;

namespace {

// ── streaming bridge ─────────────────────────────────────────────────────────

// Handoff between the upstream reader thread and the server's response thread.
//
// The reader pushes chunks, the chunked-content provider pops them. The queue is
// bounded (the reader waits when it is full) so a fast relay cannot outrun a
// slow client's socket buffer. `aborted` is the downstream-to-upstream cancel
// signal: when the client hangs up, the provider sets it and calls
// `Client::stop()` so the reader is not left blocked on a socket nobody wants.
struct StreamBridge {
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<std::string> queue;
    std::size_t queued_bytes = 0;

    bool headers_ready = false;
    bool capture_error_only = false;
    bool error_truncated = false;
    bool finished = false;
    bool aborted = false;

    int status = 0;
    // When the relay's first response byte arrived, which is where its own
    // thinking time ends and the streaming of the answer begins.
    double headers_unix = 0.0;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string error;
    // The transport's own code, not just its text: the retry below is only for
    // the one error that means nothing was sent, and a string cannot say that.
    h::Error error_code = h::Error::Success;

    std::shared_ptr<h::Client> client;
    std::atomic<std::uint64_t> bytes_out{0};
};

} // namespace

int ProxyServer::Impl::relayStream(const RequestContext &ctx, h::Response &res, const ProviderConfig &provider,
                const Candidate &candidate, const std::string &path,
                const std::string &payload, std::size_t attempt, std::size_t budget,
                std::string &last_error, const std::string &ingress_protocol,
                const std::string &request_type,
                bool opaque_response,
                std::shared_ptr<UpstreamSlot> slot,
                int stripped_state, std::shared_ptr<const detail::JsPlugin> plugin,
                json plugin_context,
                json js_context, bool codex,
                std::vector<std::pair<std::string, std::string>> plugin_headers) {
    // The transport has rewritten JS protocols to OpenAI. Attribute every
    // attempt to the original relay in the request's immutable snapshot.
    if (const auto proxy = resolveUpstreamProxy(); proxy.scheme == "https" && !proxy.warning.empty()) {
        last_error = proxy.warning;
        return 502;
    }
    std::string root;
    std::string prefix;
    std::string scheme;
    if (!splitBaseUrl(provider.base_url, root, prefix, scheme)) {
        last_error = std::format("{}: invalid base_url", provider.id);
        router.recordFailure(provider.id,
                             candidate.model.empty() ? ctx.model : candidate.model,
                             "invalid base_url", nowUnix());
        recordAttempt(*ctx.config.provider(provider.id), ctx.model, AttemptOutcome::Failure, 0.0, 0, 0, 0);
        return 502;
    }

    auto bridge = std::make_shared<StreamBridge>();
    // One transport attempt: take a pooled connection, build the request on
    // it, and start the reader that will deliver the answer. A lambda because
    // it can run a second time (see the retry at the gate), and because
    // duplicating twenty lines of request setup is how two copies drift.
    std::shared_ptr<h::Client> client;
    std::thread reader;
    const auto open_transport = [&] {
        // The connection comes from the same shared pool the buffered
        // path uses, so a streamed request does not pay for a TCP and TLS
        // handshake the previous one already paid for. Configuration is
        // therefore also shared with that path (follow_location, both
        // timeouts, keep-alive, the trust store) instead of being repeated
        // here, where it could drift.
        UpstreamConnection connection = checkoutUpstreamConnection(root, provider);
        client = std::shared_ptr<h::Client>(connection,
                                            static_cast<h::Client *>(connection.get()));
        bridge->client = client;
        {
            // A retry starts from a clean bridge: whatever the failed attempt
            // had queued is not part of the answer the client will get.
            std::scoped_lock lock{bridge->mutex};
            bridge->headers_ready = false;
            bridge->capture_error_only = false;
            bridge->error_truncated = false;
            bridge->finished = false;
            bridge->aborted = false;
            bridge->error.clear();
            bridge->error_code = h::Error::Success;
            bridge->queue.clear();
            bridge->queued_bytes = 0;
        }
        if (!client->is_valid()) {
            std::scoped_lock lock{bridge->mutex};
            bridge->error = "cannot initialize upstream client";
            bridge->finished = true;
            bridge->cv.notify_all();
            return;
        }

        h::Request upstream;
        upstream.method = "POST";
        upstream.path = joinPath(prefix, path);
        upstream.body = payload;
        upstream.set_header("Content-Type", "application/json");
        upstream.set_header("Accept", opaque_response ? "*/*" : "text/event-stream");
        upstream.set_header("User-Agent", std::string{kUserAgent});
        for (const auto &[name, value] : plugin_headers) {
            if (detail::isPluginHeader(name) && detail::isPluginHeaderValue(value)) {
                upstream.headers.erase(name);
                upstream.set_header(name, value);
            }
        }
        // The same auth unit the buffered path uses, so a signature or a
        // minted Vertex token is produced identically on both legs. A
        // credential that cannot be produced is reported through the bridge,
        // which is what turns it into a failover rather than a crash.
        auto auth = upstreamAuthHeaders(provider, "POST", upstream.path, payload, nowUnix());
        if (!auth) {
            std::scoped_lock lock{bridge->mutex};
            bridge->error = auth.error();
            bridge->finished = true;
            bridge->cv.notify_all();
            return; // never send an unsigned/unauthenticated fallback request
        } else {
            for (const auto &header : *auth) {
                upstream.headers.erase(header.name);
                upstream.set_header(header.name, header.value);
            }
        }
        for (const auto &[name, value] : provider.headers) {
            if (!name.empty()) {
                upstream.headers.erase(name);
                upstream.set_header(name, isSecretReference(value) ? resolveSecret(value) : value);
            }
        }

        // Provider headers cannot override a multipart boundary.
        if (opaque_response) {
            upstream.headers.erase("Content-Type");
            upstream.set_header("Content-Type", request_type);
        }

        upstream.response_handler = [bridge, opaque_response](const h::Response &response) {
#if defined(__linux__) && defined(TCP_QUICKACK)
            // A warm socket can delay ACKs after the initial quick-ACK
            // window. A peer using Nagle then holds its first SSE chunk
            // until our ACK for the headers (~40 ms on loopback).
            const int quick = 1;
            ::setsockopt(bridge->client->socket(), IPPROTO_TCP, TCP_QUICKACK, &quick, sizeof(quick));
#endif
            std::scoped_lock lock{bridge->mutex};
            if (response.status >= 300 && response.status < 400 &&
                response.has_header("Location")) {
                bridge->error = "upstream redirects are disabled; configure the final base_url";
                bridge->finished = true;
                bridge->cv.notify_all();
                return false; // never commit or follow a credential-bearing redirect
            }
            bridge->status = response.status;
            bridge->headers_unix = nowUnix();
            bridge->headers.clear();
            for (const auto &[name, value] : response.headers) {
                bridge->headers.emplace_back(name, value);
            }
            const bool html_2xx =
                !opaque_response && response.status >= 200 && response.status < 300 &&
                isHtmlResponseBody(headerValue(bridge->headers, "content-type"), {});
            bridge->capture_error_only = response.status >= 400 || html_2xx;
            bridge->headers_ready = true;
            bridge->cv.notify_all();
            // The body is wanted either way: on 2xx it is the answer, on a
            // retryable status it is the diagnostic that gets logged.
            return true;
        };

        upstream.content_receiver = [bridge](const char *data, std::size_t length, std::size_t,
                                             std::size_t) {
            std::unique_lock lock{bridge->mutex};
            if (bridge->aborted) {
                return false;
            }
            if (bridge->capture_error_only) {
                // Only kMaxErrorBody bytes of a failed/HTML body are inspected or
                // relayed. Stopping once the prefix is full avoids blocking on
                // kStreamHighWatermark while the consumer waits for finished/prefix.
                if (bridge->queued_bytes < kMaxErrorBody) {
                    const std::size_t take =
                        std::min(length, kMaxErrorBody - bridge->queued_bytes);
                    bridge->queue.emplace_back(data, take);
                    bridge->queued_bytes += take;
                }
                const bool full = bridge->queued_bytes >= kMaxErrorBody;
                // Returning false stops the reader even when this chunk ends
                // exactly at the cap. It may publish `finished` before the
                // consumer wakes; that does not prove we received the tail.
                bridge->error_truncated = full;
                bridge->cv.notify_all();
                return !full;
            }
            bridge->cv.wait(lock, [&] {
                return bridge->aborted || bridge->queued_bytes < kStreamHighWatermark;
            });
            if (bridge->aborted) {
                return false;
            }
            bridge->queue.emplace_back(data, length);
            bridge->queued_bytes += length;
            bridge->cv.notify_all();
            return true;
        };

        reader = std::thread([bridge, client, upstream = std::move(upstream)]() mutable {
            auto result = client->send(upstream);
            std::scoped_lock lock{bridge->mutex};
            if (!result) {
                if (bridge->error.empty()) bridge->error = errorText(result.error());
                bridge->error_code = result.error();
            }
            bridge->finished = true;
            bridge->cv.notify_all();
        });
    };

    // What the relay was asked for: the route's model when it renames, the
    // client's otherwise. Declared before the gate because every outcome —
    // including the failovers, which log their own entry — records it.
    const std::string upstream_model = candidate.model.empty() ? ctx.model : candidate.model;

    // ── the failover gate ───────────────────────────────────────────────
    // Wait for headers-or-death. The deadline is generous because a relay
    // legitimately takes a while to first token on a large prompt; it
    // exists so a black-holed connection cannot pin a worker forever.
    const auto wait_for_gate = [&] {
        // Waiting for a relay to start answering is the one phase a request
        // deadline can still cut short: nothing has been sent to the client
        // yet, so giving up here is a failover, not a truncation.
        double seconds = static_cast<double>(std::max(10, provider.timeout_sec));
        if (ctx.config.server.request_deadline_sec > 0) {
            const double left = (ctx.started +
                                 static_cast<double>(ctx.config.server.request_deadline_sec)) -
                                nowUnix();
            seconds = std::min(seconds, std::max(0.5, left));
        }
        std::unique_lock lock{bridge->mutex};
        bridge->cv.wait_for(lock, std::chrono::duration<double>(seconds),
                            [&] { return bridge->headers_ready || bridge->finished; });
        return bridge->headers_ready;
    };

    const double attempt_started = nowUnix();
    // Everything before this attempt — the proxy's own hand-off and whatever
    // earlier candidates cost — is "wait", and it is the number that makes a
    // failover chain's price visible.
    const auto waited_ms = [&] { return (attempt_started - ctx.started) * 1000.0; };
    open_transport();
    bool got_headers = wait_for_gate();
    if (!got_headers) {
        client->stop();
        if (reader.joinable()) {
            reader.join();
        }
        // A failed connection or TLS handshake sent no HTTP payload.
        // As in the buffered path, retry once, but only if there is no
        // other candidate to move to: otherwise failing over is both faster
        // and likelier to work, and the retry would only add a connect
        // timeout in front of a relay that is down.
        h::Error transport_error = h::Error::Success;
        {
            std::scoped_lock lock{bridge->mutex};
            transport_error = bridge->error_code;
        }
        if (detail::retryBeforeRequest(transport_error) && attempt + 1 >= budget &&
            (ctx.config.server.request_deadline_sec <= 0 ||
             nowUnix() - ctx.started < ctx.config.server.request_deadline_sec)) {
            retireUpstreamConnection(client);
            open_transport();
            got_headers = wait_for_gate();
        }
    }

    if (!got_headers) {
        // Transport failure before any byte: safe to fail over.
        {
            std::scoped_lock lock{bridge->mutex};
            bridge->aborted = true;
            bridge->cv.notify_all();
        }
        client->stop();
        if (reader.joinable()) {
            reader.join();
        }

        std::string reason;
        {
            std::scoped_lock lock{bridge->mutex};
            reason = bridge->error.empty() ? "no response headers" : bridge->error;
        }
        last_error = std::format("{}: {}", provider.id, reason);
        retireUpstreamConnection(client);
        router.recordFailure(provider.id, upstream_model, reason, nowUnix());
        recordAttempt(*ctx.config.provider(provider.id), ctx.model, AttemptOutcome::Failure,
                      (nowUnix() - attempt_started) * 1000.0, 0, 0, 0);
        logFailover(ctx, provider.id, static_cast<int>(attempt), upstream_model,
                    (nowUnix() - attempt_started) * 1000.0, waited_ms(), 0,
                    std::format("{} — failing over", reason), static_cast<int>(budget));
        return 502;
    }

    int status = 0;
    std::string initial_content_type;
    {
        std::scoped_lock lock{bridge->mutex};
        status = bridge->status;
        initial_content_type = headerValue(bridge->headers, "content-type");
    }
    // A WAF challenge or captive portal can answer 200 text/html. Left to
    // the SSE adapter, every line is dropped and the client sees an empty
    // completed turn instead of an error or a failover.
    const bool html_2xx = !opaque_response && status >= 200 && status < 300 &&
                          isHtmlResponseBody(initial_content_type, {});


    // The status alone does not decide this any more: a relay that reports
    // its own capacity problem under a 400 (or a WAF returning 200 HTML)
    // still has to be covered for by the next candidate. The body is drained
    // either way, because a retryable failure needs the reason for the log
    // and a terminal one needs the body to answer the client with — so drain
    // first, decide after, and let the gate below act on the verdict.
    std::string error_detail;
    std::vector<std::pair<std::string, std::string>> error_headers;
    UpstreamFailure verdict;
    bool error_incomplete = false;
    if (status >= 400 || html_2xx) {
        {
            double drain_seconds = 10.0;
            if (ctx.config.server.request_deadline_sec > 0) {
                const double left =
                    (ctx.started + static_cast<double>(ctx.config.server.request_deadline_sec)) -
                    nowUnix();
                drain_seconds = std::min(drain_seconds, std::max(0.05, left));
            }
            std::unique_lock lock{bridge->mutex};
            bridge->cv.wait_for(lock, std::chrono::duration<double>(drain_seconds), [&] {
                return bridge->finished || bridge->queued_bytes >= kMaxErrorBody;
            });
            for (const auto &chunk : bridge->queue) {
                error_detail.append(chunk);
                if (error_detail.size() > kMaxErrorBody) {
                    error_detail.resize(kMaxErrorBody);
                    bridge->error_truncated = true;
                    break;
                }
            }
            error_incomplete = bridge->error_truncated || !bridge->finished;
            error_headers = bridge->headers;
            bridge->aborted = true;
            bridge->cv.notify_all();
        }
        client->stop();
        if (reader.joinable()) {
            reader.join();
        }
        if (codex) {
            error_detail = R"({"error":{"message":"Codex request failed","type":"upstream_error"}})";
            std::erase_if(error_headers, [](const auto &header) { return !ciEqual(header.first, "retry-after"); });
        }
        verdict = classifyUpstreamFailure(status, error_detail, error_headers);
        if (html_2xx) {
            verdict.html_page = true;
            verdict.worth_retrying = true;
        }
    }

    if (verdict.worth_retrying && attempt + 1 < budget) {
        last_error = std::format("{}: HTTP {} {}", provider.id, status,
                                 html_2xx ? std::string{"unexpected HTML response"}
                                          : truncateUtf8(trim(error_detail), 160));
        // The transfer was cut short, so its socket is not one to hand back.
        retireUpstreamConnection(client);
        // A streamed 429 has the same thing to say about when it will be
        // ready as a buffered one does. A 400 that was really a capacity
        // limit says nothing about when, so it contributes no window.
        router.recordFailure(provider.id, upstream_model, std::format("HTTP {}", status), nowUnix(),
                             retryAfterSeconds(error_headers));
        recordAttempt(*ctx.config.provider(provider.id), ctx.model, AttemptOutcome::Failure,
                      (nowUnix() - attempt_started) * 1000.0, 0, 0, 0, payload.size());
        logFailover(ctx, provider.id, static_cast<int>(attempt), upstream_model,
                    (nowUnix() - attempt_started) * 1000.0, waited_ms(), status,
                    std::format("HTTP {} — failing over{}", status,
                                html_2xx ? std::string{", unexpected HTML response"}
                                         : (Router::retryableStatus(status)
                                                ? std::string{}
                                                : std::string{", capacity limit in the body"})),
                    static_cast<int>(budget));
        return html_2xx ? 502 : status;
    }

    // ── a committed error is not a stream ───────────────────────────────
    // A relay's own 4xx/5xx that survives the failover gate is final, and
    // its body is a JSON error, not an event stream. Answering it with a
    // chunked provider would mislabel the content type AND hand httplib two
    // contradictory framings — and on that path httplib's body writer does
    // not install the sink's done() callback, so the provider's own
    // stream-termination call threw bad_function_call and killed the
    // process. Drain it and hand it back exactly like the non-streaming
    // path does: same status, same body, same headers.
    if (status >= 400 || html_2xx) {
        // Already drained above, where the retry verdict was formed, and the
        // "retry or not" decision was made there too — reaching this point
        // means either the body was not retryable or there is no next
        // candidate left to retry on.
        const std::string &body = error_detail;

        const bool is_cf_block = verdict.cloudflare_blocked;
        const bool is_html_err = verdict.html_page;
        const int client_status = html_2xx ? 502 : status;
        // Drained and stopped above: this socket is finished, not reusable.
        retireUpstreamConnection(client);

        const bool ok_status = status >= 200 && status < 300 && !html_2xx;
        const bool relay_behaved =
            ok_status || (!verdict.worth_retrying && !is_html_err && status != 403);
        if (relay_behaved) {
            router.recordSuccess(provider.id, upstream_model, 0.0, nowUnix());
        } else {
            router.recordFailure(provider.id, upstream_model, std::format("HTTP {}", status), nowUnix(),
                                 retryAfterSeconds(error_headers));
        }
        ProviderStat error_usage;
        const bool error_usage_reported = accumulateBufferedUsage(body, error_usage);
        const auto [p_in, p_out] = provider.pricesFor(upstream_model, ctx.model);
        const double error_cost = estimateCost(p_in, p_out, error_usage.tokens_prompt, error_usage.tokens_completion);
        recordAttempt(*ctx.config.provider(provider.id), ctx.model,
                      relay_behaved ? AttemptOutcome::Success : AttemptOutcome::Failure,
                      (nowUnix() - attempt_started) * 1000.0, body.size(),
                      error_usage.tokens_prompt, error_usage.tokens_completion,
                      payload.size(), error_cost);

        std::string out_body = body;
        std::string out_content_type = contentTypeOf(error_headers);
        bool rewrote_body = false;
        const bool looks_json = out_content_type.empty() ||
                                toLower(out_content_type).find("json") != std::string::npos;
        if (is_html_err) {
            const std::string msg = summarizeHtmlError(provider.id, status,
                                                       error_headers, body);
            out_body = dumpJson(
            errorBody(msg, "upstream_error", is_cf_block ? "cf_blocked" : "upstream_error"));
            out_content_type = "application/json";
            rewrote_body = true;
        } else if (error_incomplete && looks_json &&
                   (out_body.empty() || json::parse(out_body, nullptr, false).is_discarded())) {
            const std::string snippet = truncateUtf8(trim(out_body), 200);
            const std::string msg = std::format(
                "{}: upstream HTTP {} truncated error body{}", provider.id, status,
                snippet.empty() ? std::string{} : (": " + snippet));
            out_body = dumpJson(errorBody(msg, "upstream_error", "truncated_error_body"));
            out_content_type = "application/json";
            rewrote_body = true;
        } else if (out_body.empty()) {
            // A relay that failed with a bare status still owes the caller
            // the OpenAI error shape every other failure path produces.
            out_body = dumpJson(errorBody(std::format("{}", provider.id), "upstream_error",
                                          "upstream_error"));
            out_content_type = "application/json";
            rewrote_body = true;
        }

        res.status = client_status;
        for (const auto &[name, value] : error_headers) {
            if (!isHopByHop(name) &&
                (!rewrote_body ||
                 (!ciEqual(name, "content-type") && !ciEqual(name, "content-length")))) {
                res.set_header(name, value);
            }
        }
        res.set_content(out_body, out_content_type);
        finish(ctx, {.provider = provider.id,
                     .upstream_model = upstream_model,
                     .status = client_status,
                     .bytes = out_body.size(),
                     .prompt_tokens = error_usage.tokens_prompt,
                     .completion_tokens = error_usage.tokens_completion,
                     .cost_usd = error_cost,
                     .usage_reported = error_usage_reported,
                     .request_bytes = payload.size(),
                     .message = html_2xx
                                    ? std::format("stream rejected with HTTP {} (unexpected HTML response) — returned as JSON error", status)
                                    : std::format("stream rejected with HTTP {} — returned verbatim", status),
                     .response_body = logged_body(ctx, out_body),
                     .failover = attempt > 0,
                     .attempt = static_cast<int>(attempt) + 1,
                     .attempts_total = static_cast<int>(budget)});
        return 0;
    }

    // ── committed ───────────────────────────────────────────────────────
    // Past the gate the status is final, retryable or not. It still has to
    // be classified before it is recorded: committing a relay's 429 as a
    // success would hide exactly the relay that needs the breaker.
    const bool good = status >= 200 && status < 300;
    const bool relay_ok = good || !Router::retryableStatus(status);
    if (relay_ok) {
        router.recordSuccess(provider.id, upstream_model, 0.0, nowUnix());
    } else {
        std::vector<std::pair<std::string, std::string>> commit_headers;
        {
            std::scoped_lock lock{bridge->mutex};
            commit_headers = bridge->headers;
        }
        router.recordFailure(provider.id, upstream_model, std::format("HTTP {}", status), nowUnix(),
                             retryAfterSeconds(commit_headers));
    }

    std::vector<std::pair<std::string, std::string>> headers;
    {
        std::scoped_lock lock{bridge->mutex};
        headers = bridge->headers;
    }
    res.status = status;
    for (const auto &[name, value] : headers) {
        if (!codex && !isHopByHop(name) && !ciEqual(name, "content-type")) {
            res.set_header(name, value);
        }
    }

    // Keep the relay's own content type when it named one; SSE is the
    // default because that is what a streamed chat answer is.
    std::string stream_type = headerValue(headers, "content-type");
    if (stream_type.empty()) {
        stream_type = opaque_response ? "application/octet-stream" : "text/event-stream";
    } else if (!opaque_response && !startsWith(toLower(stream_type), "text/event-stream")) {
        stream_type = "text/event-stream";
    }
    const bool observe_sse = startsWith(toLower(stream_type), "text/event-stream");
    if (observe_sse) {
        res.set_header("Cache-Control", "no-cache");
        res.set_header("X-Accel-Buffering", "no");
    }

    const std::string provider_id = provider.id;
    const bool failover = attempt > 0;
    const bool absorbed = failover && good;
    const bool stream_ok = relay_ok;
    const int attempt_number = static_cast<int>(attempt) + 1;
    const int total_attempts = static_cast<int>(budget);
    // Captured by value: the request context must outlive the handler call,
    // and by-reference would dangle the moment serveJson returns.
    const RequestContext request_ctx = ctx;

    const std::string egress_proto = provider.protocol.empty() ? "openai" : provider.protocol;
    const std::string ingress_proto = ingress_protocol.empty() ? "openai" : ingress_protocol;
    // Shape, not name — see the note where the buffered path decides this.
    const bool same_protocol = wireShapeOf(ingress_proto) == wireShapeOf(egress_proto);

    std::shared_ptr<StreamProtocolAdapter> adapter;
    if (!opaque_response && !same_protocol) {
        adapter = std::make_shared<StreamProtocolAdapter>(egress_proto, ingress_proto, ctx.model, request_ctx.id);
        stream_type = "text/event-stream";
    }
    auto plugin_stream = plugin ? std::make_shared<detail::JsProviderStream>(std::move(plugin), std::move(plugin_context)) : nullptr;

    // Counting a streamed answer's tokens means watching the stream: the
    // usage block sits somewhere in the tail, and the reader the
    // non-streaming path uses never gets a body here to read it from.
    auto usage_observer = std::make_shared<StreamUsageObserver>();
    auto media_usage_filter = opaque_response ? std::make_shared<MediaUsageFilter>() : nullptr;

    // The log's copy of a streamed answer, for the same reason and with the
    // same bound: a stream is relayed as it arrives, so "the response body"
    // has to be accumulated on the way past. Shared with the provider below,
    // which is what actually sees the bytes that reach the client.
    const bool log_body = ctx.config.server.log_bodies && !opaque_response;
    const std::size_t log_body_limit =
        static_cast<std::size_t>(ctx.config.server.log_body_limit);
    auto streamed_body = std::make_shared<std::string>();
    const std::uint64_t payload_size = payload.size();

    res.set_chunked_content_provider(
        stream_type,
        [this, bridge, client, provider_id, upstream_model, request_ctx, failover, absorbed,
         stream_ok, attempt_number, total_attempts, attempt_started,
         adapter, plugin_stream, codex, codex_events = detail::CodexEvents{}, js_context = std::move(js_context),
         usage_observer, provider, log_body, log_body_limit,
         streamed_body, payload_size, observe_sse, media_usage_filter, stripped_state,
         slot = std::move(slot)](std::size_t, h::DataSink &sink) mutable -> bool {
            // Where this attempt's time went. `headers_unix` is the first
            // response byte, which is the boundary between the relay thinking
            // and the answer arriving; before it, the whole elapsed time is
            // the relay's (or a failure's).
            const auto phases = [&bridge, attempt_started](double fallback_ttfb) {
                double first_byte = 0.0;
                {
                    std::scoped_lock lock{bridge->mutex};
                    first_byte = bridge->headers_unix;
                }
                const std::pair<double, double> out{
                    first_byte > 0.0 ? (first_byte - attempt_started) * 1000.0 : fallback_ttfb,
                    first_byte > 0.0 ? (nowUnix() - first_byte) * 1000.0 : 0.0};
                return out;
            };
            const auto fail_committed_stream = [&](const std::string &err_msg,
                                                   bool record_breaker) {
                {
                    std::scoped_lock lock{bridge->mutex};
                    bridge->aborted = true;
                }
                bridge->cv.notify_all();
                client->stop();
                retireUpstreamConnection(client);
                if (record_breaker) {
                    router.recordFailure(provider_id, upstream_model, err_msg, nowUnix());
                }
                const double latency = (nowUnix() - attempt_started) * 1000.0;
                const auto bytes = bridge->bytes_out.load();
                const auto tokens = usage_observer->usage();
                const auto measured = phases(latency);
                const auto [stream_p_in, stream_p_out] =
                    provider.pricesFor(upstream_model, request_ctx.model);
                const double cost = estimateCost(stream_p_in, stream_p_out,
                                                 tokens.prompt, tokens.completion);
                recordAttempt(*request_ctx.config.provider(provider_id), request_ctx.model,
                              AttemptOutcome::Failure, latency, bytes, tokens.prompt,
                              tokens.completion, payload_size, cost);
                finish(request_ctx, {.provider = provider_id,
                                     .upstream_model = upstream_model,
                                     .status = 502,
                                     .bytes = bytes,
                                     .prompt_tokens = tokens.prompt,
                                     .completion_tokens = tokens.completion,
                                     .cost_usd = cost,
                                     .request_bytes = payload_size,
                                     .message = "upstream stream interrupted: " + err_msg,
                                     .wait_ms = (attempt_started - request_ctx.started) * 1000.0,
                                     .ttfb_ms = measured.first,
                                     .stream_ms = measured.second,
                                     .response_body = log_body ? *streamed_body : std::string{},
                                     .failover = failover,
                                     .attempt = attempt_number,
                                     .attempts_total = total_attempts});
            };
            for (;;) {
                std::string chunk;
                bool done = false;
                {
                    std::unique_lock lock{bridge->mutex};
                    if (!bridge->queue.empty()) {
                        chunk = std::move(bridge->queue.front());
                        bridge->queue.pop_front();
                        bridge->queued_bytes -= chunk.size();
                    } else if (bridge->finished) {
                        done = true;
                    } else if (bridge->aborted) {
                        return false;
                    } else {
                        bridge->cv.wait_for(lock, std::chrono::milliseconds(200), [&] {
                            return !bridge->queue.empty() || bridge->finished || bridge->aborted;
                        });
                        continue;
                    }
                }
                // Wake the reader: it may have been parked on the
                // high-water mark that this pop just cleared.
                bridge->cv.notify_all();

                std::string stream_error;
                bool conversion_failed = false;
                if (done) {
                    std::scoped_lock lock{bridge->mutex};
                    stream_error = bridge->error;
                }
                if (codex && stream_error.empty() &&
                    (done ? !codex_events.response().is_object() : !codex_events.feed(chunk))) {
                    stream_error = "Codex response did not complete";
                }
                if (plugin_stream && stream_error.empty()) {
                    auto converted = done ? plugin_stream->finish() : plugin_stream->feed(chunk);
                    if (converted) {
                        chunk = std::move(*converted);
                    } else {
                        conversion_failed = true;
                        stream_error = converted.error();
                    }
                }
                if (!stream_error.empty()) {
                    // Headers are committed: neither a transport failure
                    // nor a plugin failure can switch providers or emit DONE.
                    fail_committed_stream(stream_error, !conversion_failed);
                    return false;
                }
                if (done) {
                    std::string fin;
                    if (plugin_stream) {
                        usage_observer->feed(chunk);
                        fin = adapter ? adapter->feed(chunk) : std::move(chunk);
                    }
                    if (adapter) {
                        fin += adapter->finish();
                    }
                    if (observe_sse && request_ctx.js) {
                        fin = request_ctx.js->events(fin, js_context);
                        fin += request_ctx.js->flushEvents();
                    }
                    if (!fin.empty() && (!sink.is_writable || sink.is_writable()) &&
                        sink.write(fin.data(), fin.size())) {
                        bridge->bytes_out += fin.size();
                    }
                    // httplib only installs the sink's done() callback on
                    // the two chunked body writers; the Content-Length
                    // writer calls the provider directly and leaves it
                    // empty. Terminating through an unset std::function
                    // throws bad_function_call inside the server's request
                    // thread, which std::terminate turns into a dead
                    // process — so this is checked, not assumed. The code
                    // above keeps the two framings from ever meeting, and
                    // this is the belt to that pair of braces.
                    if (sink.done) {
                        sink.done();
                    }
                    if (adapter && !adapter->error().empty()) {
                        fail_committed_stream(adapter->error(), true);
                        return true;
                    }
                    const double latency = (nowUnix() - attempt_started) * 1000.0;
                    const std::uint64_t bytes = bridge->bytes_out.load();
                    const TokenUsage tokens = usage_observer->usage();
                    // A stream is the one case where the two halves of a
                    // relay's cost are separable: how long it took to start
                    // answering, and how long the answer took to arrive.
                    const std::pair<double, double> measured = phases(latency);
                    const double ttfb = measured.first;
                    const double streamed_for = measured.second;
                    const auto [stream_p_in, stream_p_out] =
                        provider.pricesFor(upstream_model, request_ctx.model);
                    const double attempt_cost =
                        estimateCost(stream_p_in,
                                     stream_p_out, tokens.prompt,
                                     tokens.completion);
                    recordAttempt(*request_ctx.config.provider(provider_id), request_ctx.model,
                                  stream_ok ? AttemptOutcome::Success
                                            : AttemptOutcome::Failure,
                                  latency, bytes, tokens.prompt, tokens.completion,
                                  payload_size, attempt_cost);
                    noteAffinity(request_ctx, provider_id,
                                 stream_ok ? AttemptOutcome::Success
                                           : AttemptOutcome::Failure);
                    if (absorbed) {
                        noteAbsorbed(provider_id);
                    }
                    finish(request_ctx, {.provider = provider_id,
                                         .upstream_model = upstream_model,
                                         .status = bridge->status,
                                         .bytes = bytes,
                                         .prompt_tokens = tokens.prompt,
                                         .completion_tokens = tokens.completion,
                                         .cost_usd = attempt_cost,
                                         .usage_reported = tokens.reported,
                                         .request_bytes = payload_size,
                                         .message = std::format("stream complete · {} · {}{}",
                                                                humanBytes(bytes),
                                                                humanMillis(latency),
                                                                strippedStateNote(stripped_state)),
                                         .wait_ms = (attempt_started - request_ctx.started) * 1000.0,
                                         .ttfb_ms = ttfb,
                                         .stream_ms = streamed_for,
                                         .response_body = log_body ? *streamed_body
                                                                   : std::string{},
                                         .failover = failover,
                                         .attempt = attempt_number,
                                         .attempts_total = total_attempts});
                    return true;
                }

                if (chunk.empty()) {
                    continue;
                }
                // Watched before conversion: the counts are the upstream's.
                if (observe_sse || plugin_stream) {
                    if (media_usage_filter) usage_observer->feed(media_usage_filter->feed(chunk));
                    else usage_observer->feed(chunk);
                }

                std::string send_chunk;
                std::string adapter_err;
                if (adapter) {
                    send_chunk = adapter->feed(chunk);
                    adapter_err = adapter->error();
                } else {
                    send_chunk = std::move(chunk);
                }
                if (observe_sse && request_ctx.js) send_chunk = request_ctx.js->events(send_chunk, js_context);

                if (!adapter_err.empty()) {
                    const bool writable = !sink.is_writable || sink.is_writable();
                    if (!send_chunk.empty() && writable &&
                        sink.write(send_chunk.data(), send_chunk.size())) {
                        bridge->bytes_out += send_chunk.size();
                    }
                    // The adapter emitted a clean terminal SSE error event, so
                    // terminate chunked HTTP cleanly via sink.done() so clients
                    // actually receive the error frame rather than a socket reset,
                    // while still counting this hop as a failed stream attempt.
                    if (sink.done) {
                        sink.done();
                    }
                    fail_committed_stream(adapter_err, true);
                    return true;
                }

                if (send_chunk.empty()) {
                    continue;
                }

                // A dead peer can also be caught before the write buffer
                // notices, and a half-written chunk is worse than a clean
                // close. Treated exactly like a failed write.
                const bool writable = !sink.is_writable || sink.is_writable();
                if (writable && log_body && streamed_body->size() < log_body_limit) {
                    // Capped as it goes, so a long answer cannot make the log
                    // grow beyond what the operator allowed for an entry, and
                    // redacted for the same reason the request body is: a
                    // relay's answer can quote a key back.
                    const std::string masked = redactSecrets(std::string_view{send_chunk}.substr(
                        0, std::min(send_chunk.size(),
                                    log_body_limit - streamed_body->size())));
                    streamed_body->append(masked);
                }
                if (!writable || !sink.write(send_chunk.data(), send_chunk.size())) {
                    // The client hung up. Tell the reader, and unblock it
                    // from a socket nobody is waiting on any more.
                    {
                        std::scoped_lock lock{bridge->mutex};
                        bridge->aborted = true;
                    }
                    bridge->cv.notify_all();
                    client->stop();
                    retireUpstreamConnection(client);
                    const double latency = (nowUnix() - attempt_started) * 1000.0;
                    const std::uint64_t bytes = bridge->bytes_out.load();
                    const std::pair<double, double> measured = phases(latency);
                    recordAttempt(*request_ctx.config.provider(provider_id), request_ctx.model,
                                  AttemptOutcome::Aborted, latency, bytes, 0, 0,
                                  payload_size);
                    finish(request_ctx,
                           {.provider = provider_id,
                            .upstream_model = upstream_model,
                            .status = 0,
                            .bytes = bytes,
                            .request_bytes = payload_size,
                            .message = "client disconnected before the stream ended",
                            .wait_ms = (attempt_started - request_ctx.started) * 1000.0,
                            .ttfb_ms = measured.first,
                            .stream_ms = measured.second,
                            .response_body = log_body ? *streamed_body : std::string{},
                            .failover = failover,
                            .attempt = attempt_number,
                            .attempts_total = total_attempts});
                    return false;
                }
                bridge->bytes_out += send_chunk.size();
            }
        },
        [this, bridge, client, provider_id, upstream_model, request_ctx, failover,
         attempt_number, total_attempts, payload_size](bool) {
            // This fires at the end of EVERY chunked response, not only when
            // something went wrong, which makes it the place that decides
            // whether the connection goes back to the pool or is retired.
            //
            // A transfer that finished left its socket in a clean state, so
            // the client must NOT be stopped here: `stop()` closes the
            // socket, and closing it after every streamed answer is exactly
            // what would make the pool pointless — the next request would
            // dial a fresh connection and pay the handshake the pool exists
            // to avoid. A release that arrives while the reader is still on
            // the socket is a different thing (the reader would otherwise
            // outlive the response), and that one is stopped and retired.
            bool finished = false;
            {
                std::scoped_lock lock{bridge->mutex};
                finished = bridge->finished;
                if (!finished) {
                    bridge->aborted = true;
                }
            }
            if (!finished) {
                bridge->cv.notify_all();
                client->stop();
                retireUpstreamConnection(client);
            }

            // finish() is idempotent, so this is a no-op on every path
            // that already accounted for the request. It is here for the
            // one path that has no other reporter: httplib released the
            // provider WITHOUT ever calling it — a client that vanished
            // between the handler returning and the body being written.
            // Without this the in-flight counter would never come down and
            // the console would report a permanently busy server.
            finish(request_ctx, {.provider = provider_id,
                                 .upstream_model = upstream_model,
                                 .status = 0,
                                 .bytes = bridge->bytes_out.load(),
                                 .request_bytes = payload_size,
                                 .message = "stream ended before any bytes were written",
                                 .failover = failover,
                                 .attempt = attempt_number,
                                 .attempts_total = total_attempts});
        });

    // The provider owns the bridge now; the reader ends with the stream.
    reader.detach();
    return 0;
}

} // namespace gale
