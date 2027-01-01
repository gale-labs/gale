module;

#include "lr_http.h"

module gale.core;

import std;
import nlohmann.json;

#include "lr_thought_sig.h"
#include "lr_tool_names.h"
#include "lr_proxy_internal.h"

namespace gale {
using namespace proxy_detail;

namespace {

// ── session affinity ────────────────────────────────────────────────────────

// How much of a conversation is hashed to identify it. Long enough that two
// different chats do not collide on a shared greeting, short enough that a long
// system prompt is not hashed whole on every request.
constexpr std::size_t kAffinityKeyChars = 4096;

// A conversation's fingerprint: the system prompt plus the first message. Those
// are the parts a chat client keeps identical from turn to turn — and the parts
// a provider's prompt cache keys on — while the tail is exactly what changes.
std::string sessionKey(const json &body) {
    std::string material;
    const auto pull = [&material](const json &node) {
        if (node.is_string()) {
            material += node.get<std::string>();
        } else if (node.is_array()) {
            for (const auto &part : node) {
                if (part.is_object() && part.contains("text") && part["text"].is_string()) {
                    material += part["text"].get<std::string>();
                }
            }
        }
    };
    if (const auto it = body.find("system"); it != body.end()) {
        pull(*it);
    }
    if (const auto it = body.find("messages");
        it != body.end() && it->is_array() && !it->empty()) {
        const auto &first = (*it)[0];
        if (first.is_object() && first.contains("content")) {
            pull(first["content"]);
        }
    }
    material.resize(std::min(material.size(), kAffinityKeyChars));
    if (material.empty()) {
        return {};
    }
    return std::format("{:016x}", std::hash<std::string>{}(material));
}

ProviderConfig providerForRequest(const ProviderConfig &provider, const h::Request &req) {
    // Business headers, including unknown SDK/relay extensions, survive by
    // default. Credentials and transport metadata belong to this hop: the
    // upstream key, body, destination and compression can all be different.
    static constexpr std::string_view kLocalHeaders[]{
        "authorization", "x-api-key", "api-key", "x-goog-api-key", "cookie",
        "host", "connection", "keep-alive", "proxy-connection", "proxy-authenticate",
        "proxy-authorization", "te", "trailer", "transfer-encoding", "upgrade",
        "accept", "accept-encoding", "content-type", "content-length", "content-encoding",
        "expect", "content-md5", "digest", "content-digest", "repr-digest",
        "forwarded", "x-forwarded-for", "x-forwarded-host", "x-forwarded-proto",
        "x-forwarded-port", "x-real-ip", "x-amz-date", "x-amz-content-sha256",
        "x-amz-security-token", "access-control-request-method", "access-control-request-headers",
    };
    std::set<std::string, std::less<>> connection_headers;
    for (const auto &[name, value] : req.headers) {
        if (!ciEqual(name, "connection")) continue;
        std::string_view remaining = value;
        while (!remaining.empty()) {
            const auto comma = remaining.find(',');
            const std::string token = toLower(trim(remaining.substr(0, comma)));
            if (!token.empty()) connection_headers.insert(token);
            if (comma == std::string_view::npos) break;
            remaining.remove_prefix(comma + 1);
        }
    }
    const WireShape shape = wireShapeOf(provider.protocol);
    const auto allowed = [shape, scripted = detail::isPluginProtocol(provider.protocol),
                          &connection_headers](std::string_view name) {
        if (connection_headers.contains(name) ||
            std::ranges::find(kLocalHeaders, name) != std::end(kLocalHeaders)) {
            return false;
        }
        // A protocol conversion does not make the destination understand the
        // source API's negotiation or account-selection headers.
        if (name == "openai-beta" || name == "openai-organization" || name == "openai-project") {
            return !scripted && (shape == WireShape::OpenAi || shape == WireShape::Responses);
        }
        if (name == "anthropic-version" || name == "anthropic-beta") {
            return shape == WireShape::Anthropic;
        }
        return true;
    };

    ProviderConfig forwarded = provider;
    forwarded.headers.clear();
    for (const auto &[name, value] : req.headers) {
        const std::string key = toLower(name);
        if (!allowed(key)) continue;
        const auto [entry, inserted] = forwarded.headers.try_emplace(key, value);
        // Beta negotiation is a comma-separated list, so every repeated
        // field contributes features. Other headers keep their first value.
        if (!inserted && (key == "anthropic-beta" || key == "openai-beta")) {
            entry->second += ", " + value;
        }
    }
    // Normalize once so both transports receive the same single value. An
    // explicit relay setting always wins, including differently cased names.
    for (const auto &[name, value] : provider.headers) {
        if (!name.empty()) forwarded.headers.insert_or_assign(toLower(name), value);
    }
    return forwarded;
}

std::string requestCacheKey(const h::Request &req, const AppConfig &config,
                            const std::vector<Candidate> &candidates,
                            std::string_view protocol, std::string_view model,
                            std::string_view body) {
    const auto append = [](std::string &out, std::string_view field) {
        out += std::format("{}:", field.size());
        out.append(field);
    };
    std::vector<std::string> contexts;
    for (const auto &candidate : candidates) {
        const auto *provider = config.provider(candidate.provider);
        if (provider == nullptr || !provider->enabled) continue;
        const auto forwarded = providerForRequest(*provider, req);
        std::string context;
        append(context, candidate.provider);
        append(context, candidate.model);
        append(context, provider->base_url);
        append(context, provider->protocol);
        // Endpoint and credential edits apply immediately, even while an old
        // answer is still inside its TTL. Use the actual derived path so Azure
        // API versions and Vertex project/location changes cannot reuse it.
        const std::string_view upstream_model = candidate.model.empty()
            ? model : std::string_view{candidate.model};
        append(context, resolveChatPath(*provider, upstream_model, false));
        append(context, provider->embeddings_path);
        append(context, provider->api_key);
        append(context, provider->credentials_file);
        append(context, provider->region);
        append(context, provider->aws_access_key);
        append(context, provider->aws_secret_key);
        append(context, provider->aws_session_token);
        for (const auto &[name, value] : forwarded.headers) {
            append(context, name);
            append(context, value);
        }
        contexts.push_back(std::move(context));
    }
    // A business header can change the answer without changing the JSON body.
    // Hash the actual forwarded values (after overrides), sorted independently
    // of breaker/latency ordering. Length prefixes prevent ambiguous joins.
    std::ranges::sort(contexts);
    std::string material{"gale-request-with-headers-v1"};
    append(material, req.path);
    // The same-protocol path forwards the whole original body. Its cache key
    // must retain fields the cross-protocol adapter does not understand, such
    // as a Responses previous_response_id or a future vendor extension.
    append(material, body);
    for (const auto &context : contexts) append(material, context);
    return ResponseCache::keyFor(protocol, model, material);
}

} // namespace

void ProxyServer::Impl::serveJson(const h::Request &req, h::Response &res, std::string_view kind,
               const MediaRequest *multipart) {
    const bool media = kind == "audio" || kind == "images";
    const bool legacy_completion = req.path == "/v1/completions";
    RequestContext ctx;
    ctx.id = hexId(6);
    ctx.kind = std::string{kind};
    ctx.method = req.method;
    ctx.path = req.path;
    ctx.client_ip = req.remote_addr;
    ctx.user_agent = truncateUtf8(req.get_header_value("User-Agent"), 512);
    {
        const std::string lower_ua = toLower(ctx.user_agent);
        if (lower_ua.contains("claude")) ctx.caller_agent = "claude";
        else if (lower_ua.contains("codex")) ctx.caller_agent = "codex";
        else if (lower_ua.contains("opencode")) ctx.caller_agent = "opencode";
        else if (lower_ua.starts_with("pi/") || lower_ua.starts_with("pi-")) ctx.caller_agent = "pi";
        else if (lower_ua.contains("gemini")) ctx.caller_agent = "gemini";
        else if (lower_ua.contains("openai") || lower_ua.contains("anthropic")) ctx.caller_agent = "sdk";
        static constexpr std::string_view kSafeContextHeaders[] = {
            "user-agent", "anthropic-version", "anthropic-beta", "openai-beta", "accept-language",
            "x-stainless-lang", "x-stainless-package-version", "x-stainless-os",
            "x-stainless-arch", "x-stainless-runtime", "x-stainless-runtime-version"};
        for (const auto &[name, value] : req.headers) {
            const std::string lower = toLower(name);
            if (!std::ranges::any_of(kSafeContextHeaders, [&](std::string_view k) { return lower == k; })) continue;
            if (!detail::isPluginHeaderValue(value)) continue;
            ctx.safe_headers[lower] = truncateUtf8(value, 512);
        }
    }
    ctx.body = multipart ? multipart->metadata() : req.body;
    ctx.started = nowUnix();
    ctx.config = snapshotConfig();

    std::string ingress_protocol = "openai";
    if (kind == "anthropic") {
        ingress_protocol = "anthropic";
    } else if (kind == "gemini" || kind == "gemini_stream") {
        ingress_protocol = "gemini";
    } else if (kind == "responses") {
        ingress_protocol = "openai_responses";
    }
    ctx.ingress_protocol = ingress_protocol;

    if (ingress_protocol == "gemini" && req.matches.size() > 1) {
        ctx.model = req.matches[1].str();
    }

    if (!admitClient(req, res, ctx)) {
        finish(ctx, {.status = res.status, .message = "client admission rejected"});
        return;
    }
    std::string rewritten_body;
    const std::string *request_source = &req.body;
    std::map<std::string, std::string> request_plugin_headers;
    if (!media && !legacy_completion && kind != "embeddings") {
        auto run = std::make_shared<detail::JsRequest>(js_plugins.snapshot());
        if (run->active()) ctx.js = std::move(run);
    }
    if (ctx.js && ctx.js->has("onRequest")) {
        auto original = json::parse(*request_source, nullptr, false);
        if (original.is_object()) {
            if (ingress_protocol == "gemini") original["model"] = ctx.model;
            else if (const auto m = original.find("model"); m != original.end() && m->is_string()) ctx.model = m->get<std::string>();
            ctx.stream = kind == "gemini_stream" || (ingress_protocol == "gemini" && req.get_param_value("alt") == "sse") ||
                         (original.contains("stream") && original["stream"] == true);
            json rejection;
            json seen = ctx.js->rewrite("onRequest", original, ctx.jsContext(), &rejection,
                                        &request_plugin_headers);
            if (rejection.is_object() && rejection.contains("status") && rejection["status"].is_number_integer() &&
                rejection.contains("message") && rejection["message"].is_string()) {
                const auto status = rejection["status"].get<int>();
                if (status >= 400 && status <= 599) {
                    sendError(res, status, rejection["message"].get<std::string>(), "invalid_request_error", "plugin_rejected");
                    finish(ctx, {.status = res.status, .message = "request rejected by middleware"});
                    return;
                }
            }
            if (seen.is_object() && seen.contains("model") && seen["model"].is_string() &&
                !seen["model"].get_ref<const std::string &>().empty() && seen != original) {
                ctx.model = seen["model"].get<std::string>();
                if (ingress_protocol == "gemini") seen.erase("model");
                rewritten_body = dumpJson(seen);
                ctx.body = rewritten_body;
                request_source = &rewritten_body;
            }
        }
    }

    if (!media && !legacy_completion && !ctx.config.server.compaction_model.empty() &&
        ctx.config.server.compact_after_turns > 0) {
        if (auto plan = planCompaction(*request_source, ingress_protocol, ctx.config.server)) {
            std::string summary = plan->source; // extraction fallback, always available
            // Route by model, not by a provider id: a summarizer can be a
            // route's target, a group, or a relay that advertises the model.
            // The name is operator-controlled config, never client input.
            auto candidates = router.candidatesFor(ctx.config.server.compaction_model);
            const ProviderConfig *summarizer = nullptr;
            std::string summary_model = ctx.config.server.compaction_model;
            for (auto &candidate : candidates) {
                const auto *provider = ctx.config.provider(candidate.provider);
                if (!provider || !provider->enabled || detail::isPluginProtocol(provider->protocol)) continue;
                if (wireShapeOf(provider->protocol) != WireShape::OpenAi) continue;
                summarizer = provider;
                summary_model = std::move(candidate.model);
                break;
            }
            if (summarizer) {
            json summary_request = {
                {"model", summary_model},
                {"stream", false},
                {"messages", json::array({
                    {{"role", "system"}, {"content", std::string{compactionPrompt()}}},
                    {{"role", "user"}, {"content", plan->source}},
                })},
            };
            const auto summary_path = resolveChatPath(*summarizer, summary_model, false);
            const auto result = upstreamPost(*summarizer, summary_path, dumpJson(summary_request),
                                            ctx.config.server.compaction_timeout_sec);
            if (result.ok && result.status >= 200 && result.status < 300) {
                const auto parsed = json::parse(result.body, nullptr, false);
                if (!parsed.is_discarded() && parsed.is_object()) {
                    std::string text;
                    if (parsed.contains("choices") && parsed["choices"].is_array() && !parsed["choices"].empty()) {
                        text = parsed["choices"][0].value("message", json::object()).value("content", "");
                    }
                    if (text.empty() && parsed.contains("content")) text = parsed["content"].get<std::string>();
                    if (!text.empty()) summary = std::move(text);
                }
            }
            ProviderStat summary_usage;
            ProxyServer::accumulateUsage(result.body, summary_usage);
            const auto [s_in, s_out] = summarizer->pricesFor(summary_model, ctx.config.server.compaction_model);
            const double compaction_cost = estimateCost(s_in, s_out, summary_usage.tokens_prompt,
                                                       summary_usage.tokens_completion);
            recordAttempt(*summarizer, ctx.config.server.compaction_model,
                          AttemptOutcome::Success, result.latency_ms, result.body.size(),
                          summary_usage.tokens_prompt, summary_usage.tokens_completion,
                          summary_request.dump().size(), compaction_cost);
            }
            rewritten_body = applyCompactionSummary(plan->body, ingress_protocol, summary);
            ctx.body = rewritten_body;
            request_source = &rewritten_body;
            ctx.compacted = true;
        }
    }

    const auto &request_body = *request_source;
    std::string adapted_req_body;
    const std::string *effective_req_body = &ctx.body;
    if (ingress_protocol == "openai_responses") {
        adapted_req_body = adaptResponsesToChat(request_body);
        effective_req_body = &adapted_req_body;
    } else if (ingress_protocol == "anthropic") {
        adapted_req_body = adaptAnthropicToChat(request_body);
        effective_req_body = &adapted_req_body;
    } else if (ingress_protocol == "gemini") {
        adapted_req_body = adaptGeminiToChat(request_body, ctx.model);
        effective_req_body = &adapted_req_body;
    }

    json body = json::parse(*effective_req_body, nullptr, false);
    if (body.is_discarded() || !body.is_object()) {
        sendError(res, 400, "request body is not a JSON object");
        finish(ctx, {.status = res.status, .message = "malformed JSON body"});
        return;
    }

    if (ctx.model.empty()) {
        if (const auto it = body.find("model"); it != body.end() && it->is_string()) {
            ctx.model = it->get<std::string>();
        }
    }
    if (ctx.model.empty() && kind == "images" && !body.contains("model")) {
        ctx.model = "dall-e-2";
    } else if (ctx.model.empty() && kind == "images" && multipart && multipart->model.empty()) {
        ctx.model = "dall-e-2";
    }
    if (ctx.model.empty()) {
        sendError(res, 400, "`model` is required");
        finish(ctx, {.status = res.status, .message = "missing model"});
        return;
    }

    if (media) {
        // Speech responses can be binary and start arriving before the
        // generation finishes, even without an explicit JSON stream flag.
        ctx.stream = req.path == "/v1/audio/speech" ||
                     (body.contains("stream") && body["stream"].is_boolean() && body["stream"].get<bool>());
    } else if (kind == "gemini_stream") {
        ctx.stream = true;
    } else if (ingress_protocol == "gemini") {
        ctx.stream = req.has_param("alt") && req.get_param_value("alt") == "sse";
    } else {
        ctx.stream = (kind == "chat" || kind == "responses" || kind == "anthropic") &&
                     body.contains("stream") && body["stream"].is_boolean() && body["stream"].get<bool>();
    }

    if (!media && ctx.config.server.session_affinity_sec > 0) {
        const auto key = sessionKey(body);
        if (!key.empty()) ctx.affinity_key = key;
    }
    // Release the parsed request DOM before routing unless embeddings still
    // need it for per-candidate model mapping.
    if (kind != "embeddings") body = json();

    // ── conversation compaction ────────────────────────────────────────
    // Runs before protocol adaptation and before the response cache: the
    // planner needs the ingress wire shape, and two different histories
    // must not collide on one cache entry.
    // ── the local response cache ────────────────────────────────────────
    // Looked up before a candidate is attempted, because a hit needs no relay
    // at all. Streaming is excluded by construction: a cached answer is one
    // body, and the client asked for an event stream. Media is excluded
    // because its request is multipart and its answer can be binary.
    auto candidates = router.candidatesFor(ctx.model);
    const bool plugin_candidate = std::ranges::any_of(candidates, [&](const auto &candidate) {
        const auto *provider = ctx.config.provider(candidate.provider);
        return provider && detail::isPluginProtocol(provider->protocol);
    });
    if (plugin_candidate) {
        std::erase_if(candidates, [&](const Candidate &candidate) {
            const auto *provider = ctx.config.provider(candidate.provider);
            if (!provider || !detail::isPluginProtocol(provider->protocol)) return false;
            const auto plugin = ctx.js ? ctx.js->provider(provider->protocol) : nullptr;
            return !plugin || (ctx.stream && !plugin->streaming);
        });
        if (candidates.empty()) {
            sendError(res, 400, "no plugin protocol candidate supports this request",
                      "invalid_request_error", "unsupported_plugin_protocol");
            finish(ctx, {.status = res.status, .message = "unsupported plugin protocol request"});
            return;
        }
    }
    if (legacy_completion && !candidates.empty()) {
        std::erase_if(candidates, [&](const auto &candidate) {
            const auto *provider = ctx.config.provider(candidate.provider);
            return provider == nullptr || wireShapeOf(provider->protocol) != WireShape::OpenAi;
        });
        if (candidates.empty()) {
            sendError(res, 400, "legacy completions require an OpenAI or Azure provider",
                      "invalid_request_error", "unsupported_completions_protocol");
            finish(ctx, {.status = res.status, .message = "legacy completions require an OpenAI or Azure provider"});
            return;
        }
    }
    const bool cacheable = !media && !ctx.stream && !plugin_candidate && !ctx.js && response_cache.enabled();
    const std::string cache_key =
        cacheable ? requestCacheKey(req, ctx.config, candidates, ingress_protocol,
                                   ctx.model, request_body)
                  : std::string{};
    if (cacheable) {
        if (auto hit = response_cache.lookup(cache_key, nowUnix()); hit) {
            res.status = hit->status;
            res.set_header("X-Gale-Cache", "hit");
            res.set_content(hit->body, hit->content_type);
            // Counted as a request, and counted against nobody: no relay was
            // asked, so no relay stat moves and no tokens are charged. That
            // is the point of the cache.
            finish(ctx, {.provider = "cache",
                         .status = hit->status,
                         .bytes = hit->body.size(),
                         .cache_status = "hit",
                         .message = std::format("{} · served from the local response cache",
                                                ctx.model)});
            return;
        }
    }

    if (media && !candidates.empty()) {
        std::erase_if(candidates, [&](const Candidate &candidate) {
            const auto *provider = ctx.config.provider(candidate.provider);
            return provider == nullptr ||
                   (!provider->protocol.empty() && !ciEqual(provider->protocol, "openai") &&
                    !ciEqual(provider->protocol, "openai_compatible") &&
                    !ciEqual(provider->protocol, "openai_chat"));
        });
        if (candidates.empty()) {
            sendError(res, 400, "audio and image endpoints require an openai provider",
                      "invalid_request_error", "unsupported_media_protocol");
            finish(ctx, {.status = res.status, .message = "unsupported media protocol"});
            return;
        }

    }
    if (ctx.stream && !media && !candidates.empty()) {
        // This capability filters the chain before max_attempts is applied:
        // an incapable relay must neither consume an attempt nor receive a
        // non-streaming request whose JSON answer would be mislabeled SSE.
        std::erase_if(candidates, [&](const Candidate &candidate) {
            const auto *provider = ctx.config.provider(candidate.provider);
            return provider == nullptr || !provider->supports_stream;
        });
        if (candidates.empty()) {
            sendError(res, 400, "no relay for this model supports streaming",
                      "invalid_request_error", "unsupported_stream");
            finish(ctx, {.status = res.status, .message = "no relay for this model supports streaming"});
            return;
        }
    }
    // Capabilities are filtered before breaker recovery and attempt budgets:
    // an incompatible healthy provider must not hide a compatible cooling one.
    candidates = order(std::move(candidates));
    // Share this order with the read-only `explain` endpoint so its preview
    // cannot drift from the chain a request would actually try.
    applyRoutingPolicy(ctx.model, ctx.config, candidates, true, ctx.js.get(), ctx.js ? ctx.jsContext() : json{});
    if (!ctx.affinity_key.empty()) {
        const std::string warm = affinityProvider(ctx.affinity_key, nowUnix());
        if (!warm.empty()) {
            // Only the warm relay moves, and only if it is still a candidate
            // that is not being skipped; the rest of the chain keeps the order
            // the operator asked for.
            std::stable_partition(candidates.begin(), candidates.end(),
                                  [&warm](const Candidate &candidate) {
                                      return !candidate.skipped && candidate.provider == warm;
                                  });
        }
    }
    if (candidates.empty()) {
        sendError(res, 404,
                  std::format("no relay can serve `{}`. Add it to a route, or list it in a "
                              "relay's `models` array.",
                              ctx.model),
                  "invalid_request_error", "model_not_found");
        finish(ctx, {.status = res.status, .message = "no candidate"});
        return;
    }

    const std::size_t budget = attemptBudget(ctx.config, candidates.size());
    // The whole request's budget, as opposed to one attempt's: a chain of
    // slow relays can otherwise keep a client waiting for minutes, and the
    // client asked for an answer, not for an explanation of why not.
    const double deadline_unix =
        ctx.config.server.request_deadline_sec > 0
            ? ctx.started + static_cast<double>(ctx.config.server.request_deadline_sec)
            : 0.0;
    std::string last_error;
    int last_status = 0;
    bool deadline_hit = false;
    // Set when a candidate was passed over because the relay is at its own
    // concurrency or rate limit, which is a different answer to give the
    // client than "every relay failed".
    bool rate_limited = false;
    int last_retry_after = 1;

    std::size_t attempt = 0;
    for (std::size_t idx = 0; idx < candidates.size() && attempt < budget; ++idx) {
        const Candidate &candidate = candidates[idx];
        const ProviderConfig *provider = ctx.config.provider(candidate.provider);
        if (provider == nullptr || !provider->enabled) {
            ++attempt;
            continue;
        }
        const std::string upstream_model =
            candidate.model.empty() ? ctx.model : candidate.model;
        if (deadline_unix > 0.0 && deadline_unix - nowUnix() <= 0.5) {
            // Half a second is not enough to dial anything, so this is where
            // the request stops rather than where another relay is tried.
            deadline_hit = true;
            last_error = std::format(
                "the {}s request deadline passed after {} attempt(s); `{}` was not tried",
                ctx.config.server.request_deadline_sec, attempt, candidate.provider);
            break;
        }
        const std::string egress_protocol = provider->protocol.empty() ? "openai" : provider->protocol;
        if (ctx.js && (ctx.js->has("onCandidate") || ctx.js->has("onAccount"))) {
            const json candidate_desc{
                {"id", provider->id},
                {"name", provider->name},
                {"model", upstream_model},
                {"protocol", egress_protocol},
                {"priority", provider->priority},
                {"weight", provider->weight},
                {"healthy", !router.circuitOpen(provider->id, upstream_model, nowUnix())},
                {"latency_ms", latencyMetric(provider->id)},
            };
            const auto decision = ctx.js->vetCandidate(candidate_desc, ctx.jsContext());
            if (decision.skip) {
                logFailover(ctx, provider->id, static_cast<int>(attempt), upstream_model, 0.0,
                            (nowUnix() - ctx.started) * 1000.0, 0,
                            std::format("skipped by plugin `{}`", decision.plugin_id),
                            static_cast<int>(budget));
                continue;
            }
        }
        const std::size_t attempt_index = attempt++;

        const bool effective_stream = ctx.stream && provider->supports_stream;

        // ── relay-side admission ────────────────────────────────────────
        // A relay that is full is not a relay that failed, which is why this
        // does not touch the breaker: skipping it for this request and
        // letting the next candidate answer is the right remedy, and the
        // relay may be perfectly healthy again a second from now. The slot
        // lives until the attempt's response ends — for a stream, until the
        // last byte — so a limit of 4 really does mean four in flight.
        auto admitted = upstream_limiter.admit(provider->id, nowUnix());
        if (!admitted) {
            last_error = std::format("{}: {}", provider->id, admitted.error().message);
            last_status = 429;
            rate_limited = true;
            last_retry_after = std::max(last_retry_after, admitted.error().retry_after_sec);
            logFailover(ctx, provider->id, static_cast<int>(attempt_index), upstream_model, 0.0,
                        (nowUnix() - ctx.started) * 1000.0, 429,
                        std::format("{} — skipping a full relay", last_error),
                        static_cast<int>(budget));
            continue;
        }
        const std::shared_ptr<UpstreamSlot> slot = std::move(*admitted);

        const auto plugin = ctx.js ? ctx.js->provider(egress_protocol) : nullptr;
        if (!plugin && detail::isPluginProtocol(egress_protocol)) continue;
        const bool codex = plugin && plugin->codex_login;
        auto js_context = ctx.js ? ctx.jsContext() : json::object();
        std::map<std::string, std::string> attempt_plugin_headers = request_plugin_headers;
        std::string edited_attempt_body, edited_canonical_body;
        const std::string *attempt_source = &request_body;
        const std::string *canonical_source = effective_req_body;
        if (ctx.js) {
            js_context["provider"] = {{"id", provider->id}, {"name", provider->name}, {"model", upstream_model}};
            if (ctx.js->has("onProvider")) {
                auto original = json::parse(request_body, nullptr, false);
                if (original.is_object()) {
                    auto edited = ctx.js->rewrite("onProvider", original, js_context, nullptr,
                                                  &attempt_plugin_headers);
                    if (edited != original) {
                        // A provider-scoped hook edits parameters, not the already selected route or stream mode.
                        for (const char *field : {"model", "stream"}) {
                            if (original.contains(field)) edited[field] = original[field];
                            else edited.erase(field);
                        }
                        edited_attempt_body = dumpJson(edited);
                        attempt_source = &edited_attempt_body;
                        if (ingress_protocol == "openai_responses") edited_canonical_body = adaptResponsesToChat(edited_attempt_body);
                        else if (ingress_protocol == "anthropic") edited_canonical_body = adaptAnthropicToChat(edited_attempt_body);
                        else if (ingress_protocol == "gemini") edited_canonical_body = adaptGeminiToChat(edited_attempt_body, ctx.model);
                        canonical_source = ingress_protocol == "openai" ? attempt_source : &edited_canonical_body;
                    }
                }
            }
        }
        const auto &attempt_body = *attempt_source;
        const auto &canonical_request = *canonical_source;
        // Compared by wire shape, not by name: an `azure` relay speaks
        // OpenAI's JSON, so a request that arrived in OpenAI's shape needs no
        // conversion even though the two protocol names differ. Comparing
        // names here would send an unconverted body to a relay that cannot
        // read it.
        const bool same_protocol =
            !plugin && (media || wireShapeOf(ingress_protocol) == wireShapeOf(egress_protocol));

        std::string path =
            media ? req.path.substr(3)
                  : (kind == "embeddings" ? provider->embeddings_path
                                          : (plugin ? provider->chat_path :
                                             resolveChatPath(*provider, upstream_model, effective_stream)));
        if (legacy_completion) {
            if (provider->chat_path.empty() || provider->chat_path == "/chat/completions") {
                if (const auto at = path.find("/chat/completions"); at != std::string::npos) {
                    path.replace(at, std::string_view{"/chat/completions"}.size(), "/completions");
                } else {
                    path = "/completions";
                }
            }
        }
        std::string payload;
        // Headers an `encode` hook added. Applied once the forwarded config
        // exists, so a per-request value (a session id, a per-call Accept)
        // wins over a static provider.headers default.
        std::map<std::string, std::string> plugin_headers;
        // How many Responses fields the relay below did not get to see, so
        // the log line can say the workaround actually fired instead of
        // leaving the operator to guess whether it did.
        int stripped_state = 0;
        const std::string request_type = multipart ? multipart->contentType() : "application/json";
        json plugin_context;
        if (codex) {
            const ProviderConfig responses{.protocol = "openai_responses"};
            auto body = json::parse(ingress_protocol == "openai_responses" ? attempt_body :
                adaptChatRequest(responses, upstream_model, canonical_request, true), nullptr, false);
            if (!body.is_object()) continue;
            body["model"] = upstream_model;
            json state = json::object();
            auto adapted = plugin->call("codexRequest", body, json::object(), state);
            if (!adapted || !adapted->is_object()) {
                last_error = "Codex request conversion failed";
                last_status = 502;
                continue;
            }
            (*adapted)["model"] = upstream_model;
            (*adapted)["stream"] = true;
            (*adapted)["store"] = false;
            adapted->erase("previous_response_id");
            path = "/responses";
            payload = detail::sanitizeRequestToolNames(dumpJson(*adapted), WireShape::Responses);
        } else if (plugin) {
            plugin_context = ctx.pluginMetadata();
            plugin_context["provider"] = provider->id;
            plugin_context["upstream_model"] = upstream_model;
            plugin_context["chat_path"] = path;
            json args = plugin_context;
            args["body"] = json::parse(
                detail::sanitizeRequestToolNames(canonical_request, WireShape::OpenAi),
                nullptr, false);
            if (!args["body"].is_object()) continue;
            args["body"]["model"] = upstream_model;
            json hook_state = json::object();
            auto encoded = plugin->call("encode", args, json::object(), hook_state);
            auto extra_headers = encoded && encoded->is_object() ? detail::pluginHeaders(*encoded)
                                                                : std::expected<std::map<std::string, std::string>, std::string>{};
            if (!extra_headers) {
                recordSystem(plugin->id + " / encode: " + extra_headers.error(), "warn");
                last_error = "plugin protocol could not encode the request";
                last_status = 502;
                continue;
            }
            if (encoded && encoded->is_object() && encoded->contains("path") &&
                (*encoded)["path"].is_string() &&
                detail::isPluginPath((*encoded)["path"].get_ref<const std::string &>()) &&
                (!plugin->oauth || (*encoded)["path"] == plugin->oauth->chat_path) &&
                encoded->contains("body") && (*encoded)["body"].is_object()) {
                path = (*encoded)["path"].get<std::string>();
                payload = dumpJson((*encoded)["body"]);
                plugin_headers = std::move(*extra_headers);
            } else {
                recordSystem(plugin->id + " / encode: expected a valid path and JSON body", "warn");
                last_error = "plugin protocol could not encode the request";
                last_status = 502;
                continue;
            }
        } else if (multipart) {
            payload = multipart->payload(upstream_model);
        } else if (kind == "embeddings" && upstream_model != ctx.model) {
            json patched = body;
            patched["model"] = upstream_model;
            payload = dumpJson(patched);
        } else if (kind != "embeddings") {
            if (same_protocol) {
                // Direct passthrough! When model renaming is configured, rewrite model only if not Gemini (Gemini embeds in path)
                if (!candidate.model.empty() && candidate.model != ctx.model &&
                    wireShapeOf(egress_protocol) != WireShape::Gemini) {
                    json parsed_req = json::parse(attempt_body, nullptr, false);
                    if (!parsed_req.is_discarded() && parsed_req.is_object()) {
                        parsed_req["model"] = upstream_model;
                        payload = detail::sanitizeRequestToolNames(dumpJson(parsed_req), wireShapeOf(egress_protocol));
                    } else {
                        payload = detail::sanitizeRequestToolNames(attempt_body, wireShapeOf(egress_protocol));
                    }
                } else {
                    payload = detail::sanitizeRequestToolNames(attempt_body, wireShapeOf(egress_protocol));
                }
            } else if (wireShapeOf(egress_protocol) == WireShape::Gemini) {
                payload = adaptChatRequest(*provider, upstream_model,
                                           detail::enrichChatThoughtSignatures(canonical_request),
                                           effective_stream);
            } else {
                payload = adaptChatRequest(*provider, upstream_model, canonical_request, effective_stream);
            }
        } else {
            payload = attempt_body;
        }
        // Only a relay that speaks the Responses wire shape can be holding
        // the state, and only when it asked for this: the flag is a
        // workaround for one deployment, not a global opinion about
        // statelessness. A converted body (chat) has no such state left, so
        // this runs after the branch above and only touches a passthrough.
        if (provider->strip_responses_state && !media && kind != "embeddings" &&
            wireShapeOf(egress_protocol) == WireShape::Responses) {
            payload = stripResponsesState(payload, stripped_state);
        }

        ctx.attempted_upstream = true;
        ProviderConfig forwarded_provider = providerForRequest(*provider, req);
        // Plugins use the regular HTTP/JSON transport and bearer/configured
        // headers. The public raw transport rejects unadapted plugin names.
        if (codex) {
            auto transport = plugin_logins.transport(*provider);
            if (!transport) {
                last_error = transport.error();
                last_status = 502;
                continue;
            }
            forwarded_provider = std::move(*transport);
        } else if (plugin && plugin->oauth) {
            auto transport = plugin_logins.transport(*provider, plugin->id, *plugin->oauth);
            if (!transport) {
                last_error = transport.error();
                last_status = 502;
                continue;
            }
            forwarded_provider = std::move(*transport);
        } else if (plugin) forwarded_provider.protocol = "openai";
        for (auto &[name, value] : plugin_headers) {
            const auto existing = std::ranges::find_if(attempt_plugin_headers, [&](const auto &pair) {
                return ciEqual(pair.first, name);
            });
            if (existing != attempt_plugin_headers.end()) attempt_plugin_headers.erase(existing);
            attempt_plugin_headers.emplace(name, value);
        }
        std::vector<std::pair<std::string, std::string>> outbound_plugin_headers;
        outbound_plugin_headers.reserve(attempt_plugin_headers.size());
        for (const auto &[name, value] : attempt_plugin_headers) {
            outbound_plugin_headers.emplace_back(name, value);
        }
        if (ctx.stream) {
            last_status = relayStream(
                ctx, res, forwarded_provider, candidate, path, payload, attempt_index, budget,
                last_error, ingress_protocol, request_type, media, slot, stripped_state,
                codex ? nullptr : plugin, std::move(plugin_context), std::move(js_context), codex,
                codex ? std::vector<std::pair<std::string, std::string>>{}
                      : std::move(outbound_plugin_headers));
            if (last_status == 0) {
                return; // committed: the response is the client's now
            }
            continue;
        }

        const double attempt_started = nowUnix();
        UpstreamResult result = codex ? detail::postCodexBuffered(forwarded_provider, payload)
            : detail::upstreamPostWithPluginHeaders(
                  forwarded_provider, path, payload,
                  media ? std::string_view{request_type} : std::string_view{},
                  media ? std::string_view{"*/*"} : std::string_view{"application/json"},
                  outbound_plugin_headers);
        const auto waited_ms = [&] { return (attempt_started - ctx.started) * 1000.0; };
        if (!result.ok) {
            last_error = std::format("{}: {}", provider->id, result.error);
            last_status = 502;
            router.recordFailure(provider->id, upstream_model, result.error, nowUnix());
            // No response at all: the request never reached the relay's
            // socket, so it counts as nothing sent.
            recordAttempt(*provider, ctx.model, AttemptOutcome::Failure,
                          result.latency_ms, 0, 0, 0);
            continue;
        }

        // Classified through the same gate the streaming path uses, so a
        // relay that reports its own capacity problem under a 400 fails
        // over on both transports instead of only on one of them.
        const std::vector<std::pair<std::string, std::string>> upstream_headers(
            result.headers.begin(), result.headers.end());
        UpstreamFailure verdict =
            classifyUpstreamFailure(result.status, result.body, upstream_headers);
        const bool html_2xx = !media && result.status >= 200 && result.status < 300 &&
                              isHtmlResponseBody(contentTypeOf(result), result.body);
        if (html_2xx) {
            verdict.html_page = true;
            verdict.worth_retrying = true;
        }
        const bool is_cf_block = verdict.cloudflare_blocked;
        const bool is_html_err = verdict.html_page;
        const bool retryable = verdict.worth_retrying;
        const bool more = attempt_index + 1 < budget;

        if (retryable && more) {
            last_error = is_cf_block
                             ? std::format("{}: Cloudflare WAF blocked (HTTP {})", provider->id, result.status)
                             : std::format("{}: HTTP {}", provider->id, result.status);
            if (html_2xx) {
                last_error += ", unexpected HTML response";
            } else if (!Router::retryableStatus(result.status) && !is_cf_block) {
                // Name the reason the status code does not: an operator
                // reading the log needs to know why a 400 moved on.
                last_error += ", capacity limit in the body";
            }
            last_status = html_2xx ? 502 : result.status;
            router.recordFailure(provider->id, upstream_model, last_error, nowUnix(),
                                 retryAfterSeconds(result.headers));
            recordAttempt(*provider, ctx.model, AttemptOutcome::Failure,
                          result.latency_ms, 0, 0, 0, payload.size());
            logFailover(ctx, provider->id, static_cast<int>(attempt_index), upstream_model,
                        result.latency_ms, waited_ms(), result.status,
                        std::format("{} — failing over", last_error),
                        static_cast<int>(budget));
            continue;
        }

        // Terminal: a success, or a status no other relay could fix.
        // Either way the answer is passed through — which is what lets a
        // relay's own 400 ("context length exceeded") reach the user
        // unedited instead of becoming a generic gateway error.
        //
        // If the upstream returned an HTML error page (e.g. Cloudflare WAF
        // block, Nginx 502 HTML), wrap it as standard OpenAI error JSON
        // so client libraries (OpenAI Python SDK, LangChain) do not crash
        // with JSONDecodeError.
        const bool good = result.status >= 200 && result.status < 300 && !html_2xx;
        const int client_status = html_2xx ? 502 : result.status;
        std::string decoded;
        if (codex && good) {
            decoded = adaptChatResponse(forwarded_provider, result.body, ctx.model);
        } else if (plugin && good) {
            auto &args = plugin_context;
            args["status"] = result.status;
            // Stream-only providers can still serve a buffered client.
            // Keep framing intact for the provider-specific decoder.
            if (toLower(contentTypeOf(result)).starts_with("text/event-stream")) {
                args["body"] = nullptr;
                args["sse"] = result.body;
            } else {
                args["body"] = json::parse(result.body, nullptr, false);
            }
            json hook_state = json::object();
            auto converted = args["body"].is_discarded() ? std::nullopt
                : plugin->call("decode", args, json::object(), hook_state);
            if (!converted || !converted->is_object()) {
                recordSystem(plugin->id + " / decode: plugin protocol could not decode the response", "warn");
                last_error = "plugin protocol could not decode the response";
                last_status = 502;
                recordAttempt(*provider, ctx.model, AttemptOutcome::Failure,
                              result.latency_ms, result.body.size(), 0, 0, payload.size());
                continue;
            }
            (*converted)["model"] = ctx.model;
            decoded = dumpJson(*converted);
        }
        const bool relay_behaved = good || (!retryable && !is_html_err && result.status != 403);
        if (relay_behaved) {
            router.recordSuccess(provider->id, upstream_model, result.latency_ms, nowUnix());
        } else {
            router.recordFailure(provider->id, upstream_model, std::format("HTTP {}", result.status),
                                 nowUnix(), retryAfterSeconds(result.headers));
        }

        ProviderStat usage;
        const std::string &usage_body = plugin && good ? decoded : result.body;
        const bool usage_reported = accumulateBufferedUsage(usage_body, usage);
        const auto [p_in, p_out] = provider->pricesFor(upstream_model, ctx.model);
        const double attempt_cost =
            estimateCost(p_in, p_out, usage.tokens_prompt, usage.tokens_completion);
        recordAttempt(*provider, ctx.model,
                      relay_behaved ? AttemptOutcome::Success : AttemptOutcome::Failure,
                      result.latency_ms, result.body.size(), usage.tokens_prompt,
                      usage.tokens_completion, payload.size(), attempt_cost);
        // Only a relay that answered usefully becomes the conversation's
        // home: pinning a conversation to whatever answered "400 context
        // length exceeded" would bake in the failure.
        noteAffinity(ctx, provider->id,
                            good ? AttemptOutcome::Success : AttemptOutcome::Failure);
        if (good && attempt_index > 0) {
            noteAbsorbed(provider->id);
        }

        const std::size_t original_body_size = result.body.size();
        std::string out_body;
        std::string out_content_type = contentTypeOf(result);
        if (is_html_err) {
            const std::string msg = summarizeHtmlError(provider->id, result.status,
                                                       result.headers, result.body);
            out_body = dumpJson(
            errorBody(msg, "upstream_error", is_cf_block ? "cf_blocked" : "upstream_error"));
            out_content_type = "application/json";
        } else if (good && kind != "embeddings") {
            if (codex && ingress_protocol == "openai_responses") {
                auto response = json::parse(result.body, nullptr, false);
                response["model"] = ctx.model;
                out_body = dumpJson(response);
            } else if (same_protocol) {
                out_body = std::move(result.body);
                out_content_type = contentTypeOf(result);
            } else {
                std::string canonical_resp = plugin ? std::move(decoded)
                                                    : adaptChatResponse(*provider, result.body, ctx.model);
                if (wireShapeOf(egress_protocol) == WireShape::Gemini) {
                    detail::rememberChatThoughtSignatures(canonical_resp);
                }
                if (ingress_protocol == "openai") {
                    out_body = std::move(canonical_resp);
                } else if (ingress_protocol == "openai_responses") {
                    out_body = adaptChatToResponses(canonical_resp, ctx.model);
                } else if (ingress_protocol == "anthropic") {
                    out_body = adaptChatToAnthropic(canonical_resp, ctx.model);
                } else if (ingress_protocol == "gemini") {
                    out_body = adaptChatToGemini(canonical_resp, ctx.model);
                }
                out_content_type = "application/json";
            }
        } else {
            out_body = std::move(result.body);
        }

        res.status = client_status;
        if (ctx.js && ctx.js->has("onResponse") && !is_html_err && original_body_size <= 4 * 1024 * 1024) {
            auto original = json::parse(out_body, nullptr, false);
            if (original.is_object()) {
                js_context["status"] = client_status;
                auto edited = ctx.js->rewrite("onResponse", original, js_context);
                if (edited != original) out_body = dumpJson(edited);
            }
        }
        for (const auto &[name, value] : result.headers) {
            if (!isHopByHop(name) && (!(is_html_err || (plugin && good)) || !ciEqual(name, "content-type"))) {
                res.set_header(name, value);
            }
        }
        res.set_content(std::move(out_body), out_content_type);
        if (cacheable && good && response_cache.enabled()) {
            // Stored after the client-facing transformation, not before: the
            // cache must hold what this client would have been sent, or a
            // later hit would hand an Anthropic client an OpenAI body.
            response_cache.store(cache_key,
                                 CachedResponse{client_status, out_content_type, res.body},
                                 nowUnix());
            // Marked only when the cache actually stored something. A
            // disabled cache that still answered "miss" would be claiming a
            // decision it did not make, and an operator debugging a stale
            // answer would look in the wrong place.
            res.set_header("X-Gale-Cache", "miss");
        }

        finish(ctx, {.provider = provider->id,
                     .upstream_model = upstream_model,
                     .status = client_status,
                     .bytes = res.body.size(),
                     .prompt_tokens = usage.tokens_prompt,
                     .completion_tokens = usage.tokens_completion,
                     .cost_usd = attempt_cost,
                     .usage_reported = usage_reported,
                     .request_bytes = payload.size(),
                     .cache_status = cacheable && good && response_cache.enabled() ? "miss" : std::string{},
                     .message = std::format("{} → {}{}", ctx.model, upstream_model,
                                            strippedStateNote(stripped_state)),
                     // A buffered answer arrives in one piece: httplib reports one
                     // number for connect-plus-answer, so that number is the relay's
                     // time to first byte and there is no streaming phase to report.
                     .wait_ms = waited_ms(),
                     .ttfb_ms = result.latency_ms,
                     .response_body = logged_body(ctx, res.body),
                     .failover = attempt_index > 0,
                     .attempt = static_cast<int>(attempt_index) + 1,
                     .attempts_total = static_cast<int>(budget)});
        return;
    }

    // A request that ran out of time is a gateway timeout, not a service
    // that is unavailable: the relays may be perfectly fine, they were
    // simply not given the chance. The retryable-status rule below would
    // otherwise turn it into a 503, which says something less true.
    //
    // A relay-side limit is reported as 429 rather than 503 because it comes
    // with a real Retry-After and because the client's remedy is to slow
    // down and come back, which is exactly what a 429 says.
    const int status = deadline_hit
                           ? 504
                           : (rate_limited
                                  ? 429
                                  : (last_status != 0 && !Router::retryableStatus(last_status)
                                         ? last_status
                                         : 503));
    if (last_error.empty()) {
        last_error = std::format("every relay for `{}` was skipped or disabled", ctx.model);
    }
    sendError(res, status, last_error, rate_limited ? "rate_limit_error" : "upstream_error",
              rate_limited ? "relay_capacity_exceeded" : "all_relays_failed");
    if (rate_limited) {
        res.set_header("Retry-After", std::to_string(last_retry_after));
    }
    finish(ctx, {.status = status,
                 .message = last_error,
                 .failover = budget > 1,
                 .attempt = static_cast<int>(budget),
                 .attempts_total = static_cast<int>(budget)});
}

// Runs one streaming attempt. Returns 0 when the response was committed —
// the caller must then return — and the HTTP status it failed with

} // namespace gale
