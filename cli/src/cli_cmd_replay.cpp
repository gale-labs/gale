// `gale replay` — take a request body a client sent (or one you wrote) and
// run it again against a chosen relay, or against whatever the routing policy
// would pick. That is the question `bench` does not answer: not "which relay is
// fastest" but "what happens to *this* request".
//
// The body is read from a file rather than from the log on purpose. A logged
// body has been truncated to `log_body_limit` and had credentials masked, so
// replaying it would send a different request than the one that was logged —
// which is worse than not replaying it at all.
#include <CLI/CLI.hpp>

#include "cli_context.hpp"
#include "cli_ui.hpp"

#include <fstream>
#include <iterator>

import gale.core;
import nlohmann.json;

#include "cli_core.hpp"
#include "cli_json.hpp"

namespace lrcli {
namespace {

using json = nlohmann::json;

struct ReplayOptions {
    std::string file;
    std::string provider;
    std::string model;
    std::string protocol = "auto";
    int timeout = 0;
    bool show = false;
    bool json = false;
};

std::optional<std::string> normalizeReplayProtocol(std::string_view raw) {
    const std::string lower = gale::toLower(gale::trim(raw));
    if (lower.empty() || lower == "auto") return std::string{"auto"};
    if (lower == "chat" || lower == "openai") return std::string{"chat"};
    if (lower == "responses" || lower == "openai_responses") return std::string{"responses"};
    if (lower == "anthropic" || lower == "claude") return std::string{"anthropic"};
    if (lower == "gemini" || lower == "vertex") return std::string{"gemini"};
    return std::nullopt;
}

std::string detectReplayProtocol(const json &body) {
    if (body.contains("input") || body.contains("instructions")) return "responses";
    if (body.contains("contents") || body.contains("generationConfig") ||
        body.contains("systemInstruction")) return "gemini";
    if (body.contains("messages")) {
        if (body.contains("system") || body.contains("anthropic_version") ||
            body.contains("thinking") || body.contains("stop_sequences")) {
            return "anthropic";
        }
        if (const auto tools = body.find("tools"); tools != body.end() && tools->is_array()) {
            const bool anthropic_tools = std::ranges::any_of(*tools, [](const json &tool) {
                return tool.is_object() && tool.contains("input_schema");
            });
            if (anthropic_tools) return "anthropic";
        }
    }
    return "chat";
}

std::string providerIngressWire(std::string_view protocol) {
    const std::string lower = gale::toLower(protocol);
    if (lower == "anthropic") return "anthropic";
    if (lower == "openai_responses") return "responses";
    if (lower == "gemini" || lower == "vertex") return "gemini";
    if (lower.empty() || lower == "openai" || lower == "azure") return "chat";
    return {};
}

void runReplay(Context &ctx, const ReplayOptions &opts) {
    configureColor(ctx.noColor);
    const auto requested_protocol = normalizeReplayProtocol(opts.protocol);
    if (!requested_protocol) {
        printError(std::format("{}: `{}` — {}",
                               gale::i18n::tr("unknown protocol"), opts.protocol,
                               gale::i18n::tr("expected auto, chat, responses, anthropic, or gemini")));
        ctx.exitCode = kExitConfig;
        return;
    }

    auto store = loadStore(ctx);
    if (!store) {
        ctx.exitCode = kExitConfig;
        return;
    }
    const gale::AppConfig &config = store->config();

    if (opts.file.empty()) {
        printError(tr("replay needs a request body: pass --file request.json"));
        printHint(tr("the body is a chat, responses, anthropic, or gemini JSON request"));
        ctx.exitCode = kExitConfig;
        return;
    }

    std::ifstream input{opts.file};
    if (!input) {
        printError(std::format("cannot read {}", opts.file));
        ctx.exitCode = kExitConfig;
        return;
    }
    const std::string body_text{std::istreambuf_iterator<char>{input},
                                std::istreambuf_iterator<char>{}};
    const json body = json::parse(body_text, nullptr, false);
    if (body.is_discarded() || !body.is_object()) {
        printError(std::format("{} is not a JSON object", opts.file));
        ctx.exitCode = kExitConfig;
        return;
    }

    const std::string protocol =
        *requested_protocol == "auto" ? detectReplayProtocol(body) : *requested_protocol;
    const std::string model = opts.model.empty() ? body.value("model", std::string{}) : opts.model;
    if (model.empty()) {
        printError("no model to replay: pass --model, or put one in the body");
        ctx.exitCode = kExitConfig;
        return;
    }

    // Which relay: the one asked for, or the first the policy would try. The
    // second is the interesting one, because it shows what the proxy itself
    // would have done with this request.
    const gale::ProviderConfig *provider = nullptr;
    std::string upstream_model = model;
    const std::vector<gale::Candidate> chain = routingOrder(config, model);
    if (!opts.provider.empty()) {
        provider = config.provider(opts.provider);
        if (provider == nullptr) {
            printError(std::format("no relay `{}` in {}", opts.provider,
                                   gale::pathToUtf8(configPathFor(ctx))));
            ctx.exitCode = kExitConfig;
            return;
        }
        for (const auto &candidate : chain) {
            if (candidate.provider == opts.provider && !candidate.model.empty()) {
                upstream_model = candidate.model;
                break;
            }
        }
    } else if (!chain.empty()) {
        provider = config.provider(chain.front().provider);
        if (!chain.front().model.empty()) {
            upstream_model = chain.front().model;
        }
    }
    if (provider == nullptr) {
        printError(std::format("no relay can serve `{}`", model));
        printHint("add it to a route, or name one with --provider");
        ctx.exitCode = kExitConfig;
        return;
    }

    // Preserve same-wire requests verbatim (except model aliasing); otherwise
    // normalize through OpenAI Chat and translate to the chosen relay's format.
    const bool same_wire = providerIngressWire(provider->protocol) == protocol;
    std::string payload;
    if (same_wire) {
        json upstream_body = body;
        if (protocol != "gemini") {
            upstream_body["model"] = upstream_model;
        }
        payload = dumpJson(upstream_body);
    } else {
        std::string chat_json;
        if (protocol == "responses") {
            chat_json = gale::adaptResponsesToChat(body_text);
        } else if (protocol == "anthropic") {
            chat_json = gale::adaptAnthropicToChat(body_text);
        } else if (protocol == "gemini") {
            chat_json = gale::adaptGeminiToChat(body_text, upstream_model);
        } else {
            chat_json = body_text;
        }
        json normalized_chat = json::parse(chat_json, nullptr, false);
        if (!normalized_chat.is_object()) {
            normalized_chat = body;
        }
        normalized_chat["model"] = upstream_model;
        payload = gale::adaptChatRequest(*provider, upstream_model, dumpJson(normalized_chat),
                                         /*stream=*/false);
    }
    const std::string path = gale::resolveChatPath(*provider, upstream_model, /*stream=*/false);

    const bool emit_json = opts.json || ctx.json;
    const bool quiet_notes = ctx.quiet || emit_json;

    printNote(std::format("replaying {} request against {} ({})", protocol, provider->id,
                          provider->base_url),
              quiet_notes);
    if (upstream_model != model) {
        printNote(std::format("  the route renames `{}` to `{}` upstream", model, upstream_model),
                  quiet_notes);
    }

    const gale::UpstreamResult result =
        gale::upstreamPost(*provider, path, payload, opts.timeout);
    if (!result.ok) {
        printError(std::format("{}: {}", provider->id, result.error));
        ctx.exitCode = kExitFail;
        return;
    }

    gale::ProviderStat usage;
    gale::ProxyServer::accumulateUsage(result.body, usage);
    const auto [p_in, p_out] = provider->pricesFor(upstream_model, model);
    const double cost = gale::estimateCost(p_in, p_out,
                                                 usage.tokens_prompt, usage.tokens_completion);

    const auto reshapeResponse = [&]() -> std::string {
        if (same_wire) return result.body;
        const std::string chat_answer = gale::adaptChatResponse(*provider, result.body, model);
        if (protocol == "responses") return gale::adaptChatToResponses(chat_answer, model);
        if (protocol == "anthropic") return gale::adaptChatToAnthropic(chat_answer, model);
        if (protocol == "gemini") return gale::adaptChatToGemini(chat_answer, model);
        return chat_answer;
    };

    if (emit_json) {
        const json payload_json{{"protocol", protocol},
                                {"provider", provider->id},
                                {"upstream_model", upstream_model},
                                {"status", result.status},
                                {"latency_ms", result.latency_ms},
                                {"bytes", result.body.size()},
                                {"prompt_tokens", usage.tokens_prompt},
                                {"completion_tokens", usage.tokens_completion},
                                {"cost_usd", cost},
                                {"body", opts.show ? json(reshapeResponse()) : json()}};
        std::println("{}", dumpJson(payload_json, 2));
        if (result.status < 200 || result.status >= 300) {
            ctx.exitCode = kExitFail;
        }
        return;
    }

    KeyValues info;
    info.add(gale::i18n::tr("PROTOCOL"), protocol);
    info.add(gale::i18n::tr("RELAY"), provider->id);
    info.add(gale::i18n::tr("STATUS"),
             colorStatus(result.status, std::to_string(result.status)));
    info.add(gale::i18n::tr("LATENCY"), gale::humanMillis(result.latency_ms));
    info.add(gale::i18n::tr("BYTES"), gale::humanBytes(result.body.size()));
    info.add(gale::i18n::tr("TOKENS"),
             std::format("{} prompt + {} completion", usage.tokens_prompt,
                         usage.tokens_completion));
    if (cost > 0.0) {
        info.add(gale::i18n::tr("COST"), std::format("${:.4f}", cost));
    }
    info.print();

    const std::string shown = reshapeResponse();
    if (opts.show) {
        std::println("{}", shown);
    } else {
        printNote("pass --show to print the answer body", ctx.quiet);
    }
    if (result.status < 200 || result.status >= 300) {
        ctx.exitCode = kExitFail;
    }
}

} // namespace

void register_replay(CLI::App &root, Context &ctx) {
    auto opts = std::make_shared<ReplayOptions>();
    CLI::App *sub = root.add_subcommand(
        "replay", std::string(gale::i18n::tr("Send a saved request body to one relay")));
    sub->add_option("--file", opts->file, lrcli::tr("Request body to replay (JSON)"));
    sub->add_option("--protocol", opts->protocol,
                    lrcli::tr("Request protocol: auto, chat, responses, anthropic, or gemini"));
    sub->add_option("--provider", opts->provider,
                    lrcli::tr("Relay to send it to (default: the first the policy would try)"));
    sub->add_option("--model", opts->model,
                    lrcli::tr("Model to ask for (default: the body's own)"));
    sub->add_option("--timeout", opts->timeout,
                    lrcli::tr("Per-request timeout in seconds (default: the relay's own)"));
    sub->add_flag("--show", opts->show, lrcli::tr("Print the answer body"));
    sub->add_flag("--json", opts->json, lrcli::tr("Print the outcome as JSON"));
    sub->fallthrough();
    sub->callback([&ctx, opts] { runReplay(ctx, *opts); });
}

} // namespace lrcli
