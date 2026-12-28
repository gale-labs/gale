// Protocol adapters: endpoint resolution and Chat Completions adaptation
// for upstream provider protocols.

module;

module gale.core;

import std;
import nlohmann.json;

#include "lr_protocol_internal.h"

namespace gale {

using namespace protocol_detail;

namespace {

// The parts of resolveChatPath/resolveModelsPath that are not a protocol's
// default path: the ones that are computed from the relay's own settings.
std::string vertexPath(const ProviderConfig &provider, std::string_view upstream_model,
                       bool stream) {
    const std::string version = provider.api_version.empty() ? "v1" : provider.api_version;
    const std::string location = provider.region.empty() ? "us-central1" : provider.region;
    const std::string base = std::format("/{}/projects/{}/locations/{}/publishers/google/models/{}",
                                         version, provider.project, location, upstream_model);
    return stream ? base + ":streamGenerateContent?alt=sse" : base + ":generateContent";
}

bool hasCustomChatPath(const ProviderConfig &provider) {
    return !provider.chat_path.empty() && provider.chat_path != "/chat/completions";
}

} // namespace

std::string resolveChatPath(const ProviderConfig &provider,
                            std::string_view upstream_model,
                            bool stream) {
    const WireShape shape = wireShapeOf(provider.protocol);
    if (shape == WireShape::Gemini) {
        if (hasCustomChatPath(provider)) {
            return provider.chat_path;
        }
        if (isVertex(provider)) {
            return vertexPath(provider, upstream_model, stream);
        }
        if (stream) {
            return std::format("/v1beta/models/{}:streamGenerateContent?alt=sse", upstream_model);
        }
        return std::format("/v1beta/models/{}:generateContent", upstream_model);
    }
    if (shape == WireShape::Anthropic) {
        return hasCustomChatPath(provider) ? provider.chat_path : std::string{"/v1/messages"};
    }
    if (shape == WireShape::Responses) {
        return hasCustomChatPath(provider) ? provider.chat_path : std::string{"/v1/responses"};
    }
    if (shape == WireShape::OpenAi) {
        if (isAzure(provider)) {
            if (hasCustomChatPath(provider)) {
                return provider.chat_path;
            }
            // Azure names the model in the path as a *deployment*, not in the
            // body, and requires an api-version query — the two reasons it
            // cannot share the plain OpenAI path.
            const std::string version = provider.api_version.empty()
                                            ? std::string{kAzureApiVersion}
                                            : provider.api_version;
            return std::format("/openai/deployments/{}/chat/completions?api-version={}",
                               upstream_model, version);
        }
        return provider.chat_path;
    }
    if (shape == WireShape::Ollama) {
        return hasCustomChatPath(provider) ? provider.chat_path : std::string{"/api/chat"};
    }
    if (shape == WireShape::Bedrock) {
        if (hasCustomChatPath(provider)) {
            return provider.chat_path;
        }
        // The Converse API is one endpoint with its own body, not the OpenAI
        // schema: /model/{id}/converse is the only shape that exists.
        return stream ? std::format("/model/{}/converse-stream", upstream_model)
                      : std::format("/model/{}/converse", upstream_model);
    }
    return provider.chat_path;
}

std::string resolveModelsPath(const ProviderConfig &provider) {
    const WireShape shape = wireShapeOf(provider.protocol);
    if (shape == WireShape::Gemini) {
        if (isVertex(provider)) {
            const std::string version = provider.api_version.empty() ? "v1" : provider.api_version;
            const std::string location = provider.region.empty() ? "us-central1" : provider.region;
            return std::format("/{}/projects/{}/locations/{}/publishers/google/models", version,
                               provider.project, location);
        }
        return "/v1beta/models";
    }
    if (shape == WireShape::Anthropic) {
        return "/v1/models";
    }
    if (isAzure(provider)) {
        const std::string version =
            provider.api_version.empty() ? std::string{kAzureApiVersion} : provider.api_version;
        return std::format("/openai/models?api-version={}", version);
    }
    if (shape == WireShape::Ollama) {
        // Ollama lists local models on /api/tags, and the reply is
        // {"models":[{"name":...}]} — a shape parseModelIds already reads.
        return "/api/tags";
    }
    if (shape == WireShape::Bedrock) {
        // Bedrock's model catalogue lives on a different host and a different
        // signing service (bedrock, not bedrock-runtime), so a probe cannot
        // list it. It still reports reachability, which is the useful half.
        return "/models";
    }
    return "/models";
}

std::string adaptChatRequest(const ProviderConfig &provider,
                             std::string_view upstream_model,
                             std::string_view openai_request_json,
                             bool stream) {
    const json req = json::parse(openai_request_json, nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        return std::string{openai_request_json};
    }

    // Dispatched on the wire shape rather than the protocol name: `vertex` is
    // Gemini's body, and `azure` is OpenAI's. A name comparison here would send
    // an OpenAI body to Vertex and an unadapted one to a plain OpenAI relay.
    const WireShape shape = wireShapeOf(provider.protocol);

    if (shape == WireShape::Anthropic) {
        json anthropic = json::object();
        anthropic["model"] = std::string{upstream_model};
        anthropic["stream"] = stream;

        if (req.contains("max_tokens") && req["max_tokens"].is_number()) {
            anthropic["max_tokens"] = req["max_tokens"];
        } else if (req.contains("max_completion_tokens") && req["max_completion_tokens"].is_number()) {
            anthropic["max_tokens"] = req["max_completion_tokens"];
        } else {
            anthropic["max_tokens"] = 4096;
        }

        if (req.contains("temperature")) anthropic["temperature"] = req["temperature"];
        if (req.contains("top_p")) anthropic["top_p"] = req["top_p"];
        if (req.contains("top_k")) anthropic["top_k"] = req["top_k"];

        std::string system_str;
        json raw_msgs = json::array();

        if (req.contains("messages") && req["messages"].is_array()) {
            for (const auto &m : req["messages"]) {
                if (!m.is_object()) continue;
                std::string role = m.value("role", "user");
                if (role == "system") {
                    if (!system_str.empty()) system_str += "\n\n";
                    if (m.contains("content")) {
                        if (m["content"].is_string()) {
                            system_str += m["content"].get<std::string>();
                        } else if (m["content"].is_array()) {
                            for (const auto &p : m["content"]) {
                                if (p.value("type", "") == "text" && p.contains("text")) {
                                    system_str += p["text"].get<std::string>();
                                }
                            }
                        }
                    }
                } else {
                    json msg = json::object();
                    if (role == "tool" || role == "function") {
                        msg["role"] = "user";
                        json content_arr = json::array();
                        json tool_res = json::object();
                        tool_res["type"] = "tool_result";
                        tool_res["tool_use_id"] = m.value("tool_call_id", m.value("name", "call_0"));
                        tool_res["content"] =
                            m.contains("content")
                                ? (m["content"].is_string() ? m["content"].get<std::string>()
                                                            : dumpJson(m["content"]))
                                : "";
                        content_arr.push_back(tool_res);
                        msg["content"] = content_arr;
                    } else if (role == "assistant" && m.contains("tool_calls") && m["tool_calls"].is_array() &&
                               !m["tool_calls"].empty()) {
                        msg["role"] = "assistant";
                        json content_arr = json::array();
                        if (m.contains("content") && m["content"].is_string() && !m["content"].get<std::string>().empty()) {
                            content_arr.push_back({{"type", "text"}, {"text", m["content"].get<std::string>()}});
                        }
                        for (const auto &tc : m["tool_calls"]) {
                            json tool_use = json::object();
                            tool_use["type"] = "tool_use";
                            tool_use["id"] = tc.value("id", "call_" + hexId(8));
                            if (tc.contains("function") && tc["function"].is_object()) {
                                tool_use["name"] = sanitizeToolNameForShape(
                                    tc["function"].value("name", ""), WireShape::Anthropic);
                                std::string args_str = tc["function"].value("arguments", "{}");
                                json parsed_args = json::parse(args_str, nullptr, false);
                                tool_use["input"] = parsed_args.is_discarded() ? json::object() : parsed_args;
                            }
                            content_arr.push_back(tool_use);
                        }
                        msg["content"] = content_arr;
                    } else {
                        msg["role"] = (role == "assistant") ? "assistant" : "user";
                        if (m.contains("content")) {
                            if (m["content"].is_string()) {
                                msg["content"] = m["content"].get<std::string>();
                            } else if (m["content"].is_array()) {
                                json content_arr = json::array();
                                for (const auto &p : m["content"]) {
                                    std::string ptype = p.value("type", "text");
                                    if (ptype == "text") {
                                        content_arr.push_back({{"type", "text"}, {"text", p.value("text", "")}});
                                    } else if (ptype == "reasoning_content") {
                                        // Deliberately not turned into a `thinking`
                                        // block: extended thinking is only accepted
                                        // back WITH the signature the provider issued
                                        // for it, and inventing one turns a request
                                        // that would have succeeded into a 400. The
                                        // reasoning is dropped here instead — see
                                        // adaptChatToAnthropic() for the direction
                                        // where no signature has to be checked.
                                    } else if (ptype == "image_url" && p.contains("image_url")) {
                                        std::string url = p["image_url"].value("url", "");
                                        if (startsWith(url, "data:") && url.find(";base64,") != std::string::npos) {
                                            auto comma = url.find(";base64,");
                                            std::string mime = url.substr(5, comma - 5);
                                            std::string b64 = url.substr(comma + 8);
                                            content_arr.push_back({
                                                {"type", "image"},
                                                {"source", {
                                                    {"type", "base64"},
                                                    {"media_type", mime},
                                                    {"data", b64}
                                                }}
                                            });
                                        }
                                    }
                                }
                                msg["content"] = content_arr;
                            }
                        } else {
                            msg["content"] = "";
                        }
                    }
                    raw_msgs.push_back(msg);
                }
            }
        }

        if (!system_str.empty()) {
            anthropic["system"] = system_str;
        }

        json merged_msgs = json::array();
        for (const auto &m : raw_msgs) {
            if (merged_msgs.empty()) {
                if (m["role"] == "assistant") {
                    merged_msgs.push_back({{"role", "user"}, {"content", "..."}});
                }
                merged_msgs.push_back(m);
            } else if (merged_msgs.back()["role"] == m["role"]) {
                auto &prev = merged_msgs.back();
                if (prev["content"].is_string() && m["content"].is_string()) {
                    prev["content"] = prev["content"].get<std::string>() + "\n\n" + m["content"].get<std::string>();
                } else {
                    json prev_arr = prev["content"].is_array()
                        ? prev["content"]
                        : json::array({ {{"type", "text"}, {"text", prev["content"].get<std::string>()}} });
                    json curr_arr = m["content"].is_array()
                        ? m["content"]
                        : json::array({ {{"type", "text"}, {"text", m["content"].get<std::string>()}} });
                    for (const auto &item : curr_arr) {
                        prev_arr.push_back(item);
                    }
                    prev["content"] = prev_arr;
                }
            } else {
                merged_msgs.push_back(m);
            }
        }
        if (merged_msgs.empty()) {
            merged_msgs.push_back({{"role", "user"}, {"content", "..."}});
        }
        anthropic["messages"] = merged_msgs;

        if (req.contains("tools") && req["tools"].is_array() && !req["tools"].empty()) {
            json tools = json::array();
            for (const auto &t : req["tools"]) {
                if (t.value("type", "") == "function" && t.contains("function")) {
                    const auto &fn = t["function"];
                    tools.push_back({
                        {"name", sanitizeToolNameForShape(fn.value("name", ""), WireShape::Anthropic)},
                        {"description", fn.value("description", "")},
                        {"input_schema", fn.value("parameters", json::object())}
                    });
                }
            }
            if (!tools.empty()) {
                anthropic["tools"] = tools;
            }
        }
        return dumpJson(anthropic);
    }

    if (shape == WireShape::Gemini) {
        json gemini = json::object();
        json contents = json::array();
        json system_inst;
        std::unordered_map<std::string, std::string> tool_call_names;
        std::vector<std::string> pending_tool_names;
        std::size_t pending_tool_pos = 0;

        if (req.contains("messages") && req["messages"].is_array()) {
            for (const auto &m : req["messages"]) {
                if (!m.is_object()) continue;
                std::string role = m.value("role", "user");
                if (role == "system" || role == "developer") {
                    const std::string sys_text = contentAsText(m);
                    if (!sys_text.empty()) {
                        if (system_inst.empty()) {
                            system_inst = {{"parts", json::array({json{{"text", sys_text}}})}};
                        } else {
                            system_inst["parts"].push_back({{"text", sys_text}});
                        }
                    }
                } else if (role == "tool" || role == "function") {
                    // A tool result is a functionResponse part and belongs to the
                    // user turn that answers the call. OpenAI Chat, Responses and
                    // Anthropic tool results commonly carry only tool_call_id, so
                    // recover the function name from the matching assistant call;
                    // Gemini rejects an empty function_response.name with 400.
                    const std::string result = m.contains("content") && m["content"].is_string()
                                                   ? m["content"].get<std::string>()
                                                   : dumpJson(m.value("content", json::object()));
                    const std::string call_id =
                        m.contains("tool_call_id") && m["tool_call_id"].is_string()
                            ? m["tool_call_id"].get<std::string>()
                            : std::string{};
                    std::string fn_name;
                    if (m.contains("name") && m["name"].is_string()) {
                        fn_name = m["name"].get<std::string>();
                    }
                    if (fn_name.empty() && !call_id.empty()) {
                        if (const auto found = tool_call_names.find(call_id);
                            found != tool_call_names.end()) {
                            fn_name = found->second;
                        }
                    }
                    if (fn_name.empty() && pending_tool_pos < pending_tool_names.size()) {
                        fn_name = pending_tool_names[pending_tool_pos++];
                    }
                    if (fn_name.empty()) {
                        fn_name = call_id;
                    }
                    fn_name = sanitizeToolNameForShape(fn_name, WireShape::Gemini);
                    json response_body = json::object();
                    response_body["result"] = result;
                    json function_response = json::object();
                    function_response["name"] = std::move(fn_name);
                    function_response["response"] = std::move(response_body);
                    json part = json::object();
                    part["functionResponse"] = std::move(function_response);
                    if (!contents.empty() && contents.back().value("role", "") == "user") {
                        contents.back()["parts"].push_back(std::move(part));
                    } else {
                        contents.push_back({{"role", "user"}, {"parts", json::array({std::move(part)})}});
                    }
                } else {
                    std::string gemini_role = (role == "assistant") ? "model" : "user";
                    json parts = json::array();
                    if (m.contains("content")) {
                        if (m["content"].is_string()) {
                            const std::string &text = m["content"].get_ref<const std::string &>();
                            if (!text.empty()) {
                                parts.push_back({{"text", text}});
                            }
                        } else if (m["content"].is_array()) {
                            for (const auto &p : m["content"]) {
                                if (p.is_object() && p.value("type", "") == "text" &&
                                    p.contains("text") && p["text"].is_string()) {
                                    const std::string &text = p["text"].get_ref<const std::string &>();
                                    if (!text.empty()) {
                                        parts.push_back({{"text", text}});
                                    }
                                }
                            }
                        }
                    }
                    if (m.contains("tool_calls") && m["tool_calls"].is_array()) {
                        pending_tool_names.clear();
                        pending_tool_pos = 0;
                        bool turn_has_signature = false;
                        for (const auto &tc : m["tool_calls"]) {
                            if (!tc.is_object() || !tc.contains("function") ||
                                !tc["function"].is_object()) {
                                continue;
                            }
                            const auto &fn = tc["function"];
                            const std::string fn_name = sanitizeToolNameForShape(
                                fn.value("name", ""), WireShape::Gemini);
                            if (tc.contains("id") && tc["id"].is_string() && !fn_name.empty()) {
                                tool_call_names[tc["id"].get<std::string>()] = fn_name;
                            }
                            if (!fn_name.empty()) {
                                pending_tool_names.push_back(fn_name);
                            }
                            json args = json::object();
                            if (fn.contains("arguments")) {
                                if (fn["arguments"].is_string()) {
                                    args = json::parse(fn["arguments"].get<std::string>(), nullptr, false);
                                } else if (fn["arguments"].is_object()) {
                                    args = fn["arguments"];
                                }
                            }
                            json call_part = json::object();
                            call_part["name"] = fn_name;
                            call_part["args"] = args.is_object() ? args : json::object();
                            json part = {{"functionCall", std::move(call_part)}};
                            // Gemini 3+ requires a `thoughtSignature` on the first
                            // functionCall part of each model turn. Prefer the
                            // preserved/cached real signature, and fall back to
                            // Google's documented bypass sentinel when absent.
                            const std::string sig = extractChatThoughtSignature(tc);
                            if (!sig.empty()) {
                                part["thoughtSignature"] = sig;
                                turn_has_signature = true;
                            } else if (!turn_has_signature) {
                                part["thoughtSignature"] = std::string{kSkipThoughtSignatureValidator};
                                turn_has_signature = true;
                            }
                            parts.push_back(std::move(part));
                        }
                    }
                    if (!parts.empty()) {
                        contents.push_back({{"role", gemini_role}, {"parts", parts}});
                    }
                }
            }
        }
        if (contents.empty()) {
            contents.push_back({{"role", "user"}, {"parts", {{{"text", "..."}}}}});
        }
        gemini["contents"] = contents;
        if (!system_inst.empty()) {
            gemini["systemInstruction"] = system_inst;
        }

        // Without these the model is never told a tool exists, so it answers
        // "I have no way to read files" instead of calling one.
        if (req.contains("tools") && req["tools"].is_array() && !req["tools"].empty()) {
            json decls = json::array();
            for (const auto &t : req["tools"]) {
                if (!t.is_object() || !t.contains("function") || !t["function"].is_object()) continue;
                const auto &fn = t["function"];
                json decl = {{"name", sanitizeToolNameForShape(fn.value("name", ""), WireShape::Gemini)}};
                if (fn.contains("description") && fn["description"].is_string()) {
                    decl["description"] = fn["description"];
                }
                if (fn.contains("parameters") && fn["parameters"].is_object()) {
                    decl["parameters"] = sanitizeGeminiSchema(fn["parameters"]);
                }
                decls.push_back(std::move(decl));
            }
            if (!decls.empty()) {
                gemini["tools"] = json::array({{{"functionDeclarations", std::move(decls)}}});
            }
        }

        json gen_config = json::object();
        if (req.contains("temperature")) gen_config["temperature"] = req["temperature"];
        if (req.contains("top_p")) gen_config["topP"] = req["top_p"];
        if (req.contains("max_tokens")) gen_config["maxOutputTokens"] = req["max_tokens"];
        else if (req.contains("max_completion_tokens")) gen_config["maxOutputTokens"] = req["max_completion_tokens"];
        if (!gen_config.empty()) {
            gemini["generationConfig"] = gen_config;
        }
        return dumpJson(gemini);
    }

    if (shape == WireShape::Responses) {
        return dumpJson(chatRequestToResponse(req, upstream_model, stream));
    }

    if (shape == WireShape::Ollama) {
        // Ollama's /api/chat is OpenAI-shaped at the message level but puts its
        // sampling knobs under `options` with its own names (num_predict for
        // max_tokens), and it has no `developer` role.
        json out = json::object();
        out["model"] = std::string{upstream_model};
        out["stream"] = stream;
        json messages = json::array();
        if (req.contains("messages") && req["messages"].is_array()) {
            for (const auto &m : req["messages"]) {
                if (!m.is_object()) continue;
                json msg = json::object();
                const std::string role = m.value("role", "user");
                msg["role"] = role == "developer" ? "system" : role;
                msg["content"] = contentAsText(m);
                if (m.contains("tool_calls")) msg["tool_calls"] = m["tool_calls"];
                if (m.contains("tool_call_id")) msg["tool_call_id"] = m["tool_call_id"];
                // Ollama takes images as bare base64 strings, not as data URLs.
                if (m.contains("content") && m["content"].is_array()) {
                    json images = json::array();
                    for (const auto &part : m["content"]) {
                        if (!part.is_object() || part.value("type", "") != "image_url" ||
                            !part.contains("image_url")) {
                            continue;
                        }
                        std::string mime;
                        std::string base64;
                        if (splitDataUrl(part["image_url"].value("url", ""), mime, base64)) {
                            images.push_back(std::move(base64));
                        }
                    }
                    if (!images.empty()) msg["images"] = std::move(images);
                }
                messages.push_back(std::move(msg));
            }
        }
        out["messages"] = std::move(messages);
        json options = json::object();
        if (req.contains("temperature")) options["temperature"] = req["temperature"];
        if (req.contains("top_p")) options["top_p"] = req["top_p"];
        if (req.contains("max_tokens")) options["num_predict"] = req["max_tokens"];
        else if (req.contains("max_completion_tokens")) options["num_predict"] = req["max_completion_tokens"];
        if (req.contains("stop")) options["stop"] = req["stop"];
        if (req.contains("frequency_penalty")) options["frequency_penalty"] = req["frequency_penalty"];
        if (req.contains("presence_penalty")) options["presence_penalty"] = req["presence_penalty"];
        if (!options.empty()) out["options"] = std::move(options);
        // Ollama's tool schema is already OpenAI's, so this is a pass-through
        // rather than a translation.
        if (req.contains("tools")) out["tools"] = req["tools"];
        sanitizeRequestJsonToolNames(out, WireShape::Ollama);
        return dumpJson(out);
    }

    if (shape == WireShape::Bedrock) {
        // The Converse API. Its shape is its own: content is a list of typed
        // blocks (text / image / toolUse / toolResult), the system prompt is a
        // separate top-level list rather than a message, and every sampling knob
        // lives under inferenceConfig.
        json out = json::object();
        json messages = json::array();
        json system_blocks = json::array();
        if (req.contains("messages") && req["messages"].is_array()) {
            for (const auto &m : req["messages"]) {
                if (!m.is_object()) continue;
                const std::string role = m.value("role", "user");
                if (role == "system" || role == "developer") {
                    const std::string text = contentAsText(m);
                    if (!text.empty()) system_blocks.push_back({{"text", text}});
                    continue;
                }
                json msg = json::object();
                json blocks = json::array();
                if (role == "tool" || role == "function") {
                    // Converse has no tool role: a result is a user turn holding
                    // a toolResult block.
                    msg["role"] = "user";
                    json result = json::object();
                    result["toolUseId"] = m.value("tool_call_id", m.value("name", "call_0"));
                    result["content"] = json::array({json{{"text", contentAsText(m)}}});
                    blocks.push_back({{"toolResult", result}});
                } else if (role == "assistant" && m.contains("tool_calls") &&
                           m["tool_calls"].is_array() && !m["tool_calls"].empty()) {
                    msg["role"] = "assistant";
                    const std::string text = contentAsText(m);
                    if (!text.empty()) blocks.push_back({{"text", text}});
                    for (const auto &tc : m["tool_calls"]) {
                        if (!tc.is_object()) continue;
                        json use = json::object();
                        use["toolUseId"] = tc.value("id", "call_" + hexId(8));
                        if (tc.contains("function") && tc["function"].is_object()) {
                            use["name"] = sanitizeToolNameForShape(
                                tc["function"].value("name", ""), WireShape::Bedrock);
                            const json parsed = json::parse(
                                tc["function"].value("arguments", "{}"), nullptr, false);
                            use["input"] = parsed.is_discarded() ? json::object() : parsed;
                        }
                        blocks.push_back({{"toolUse", use}});
                    }
                } else {
                    msg["role"] = role == "assistant" ? "assistant" : "user";
                    const std::string text = contentAsText(m);
                    if (!text.empty()) blocks.push_back({{"text", text}});
                    if (m.contains("content") && m["content"].is_array()) {
                        for (const auto &part : m["content"]) {
                            if (!part.is_object() || part.value("type", "") != "image_url" ||
                                !part.contains("image_url")) {
                                continue;
                            }
                            std::string mime;
                            std::string base64;
                            if (!splitDataUrl(part["image_url"].value("url", ""), mime, base64)) {
                                continue;
                            }
                            const std::string format = mime == "image/png"    ? "png"
                                                       : mime == "image/gif"  ? "gif"
                                                       : mime == "image/webp" ? "webp"
                                                                               : "jpeg";
                            blocks.push_back({{"image",
                                               {{"format", format},
                                                {"source", {{"bytes", std::move(base64)}}}}}});
                        }
                    }
                }
                if (blocks.empty()) blocks.push_back({{"text", ""}});
                msg["content"] = std::move(blocks);
                messages.push_back(std::move(msg));
            }
        }
        if (messages.empty()) {
            messages.push_back({{"role", "user"}, {"content", json::array({json{{"text", "..."}}})}});
        }
        if (!system_blocks.empty()) out["system"] = std::move(system_blocks);
        out["messages"] = std::move(messages);
        json config = json::object();
        if (req.contains("max_tokens")) config["maxTokens"] = req["max_tokens"];
        else if (req.contains("max_completion_tokens")) config["maxTokens"] = req["max_completion_tokens"];
        if (req.contains("temperature")) config["temperature"] = req["temperature"];
        if (req.contains("top_p")) config["topP"] = req["top_p"];
        if (req.contains("stop")) {
            config["stopSequences"] =
                req["stop"].is_string() ? json::array({req["stop"]}) : req["stop"];
        }
        if (!config.empty()) out["inferenceConfig"] = std::move(config);
        if (req.contains("tools") && req["tools"].is_array() && !req["tools"].empty()) {
            json tools = json::array();
            for (const auto &t : req["tools"]) {
                if (!t.is_object() || t.value("type", "") != "function" || !t.contains("function")) {
                    continue;
                }
                const auto &fn = t["function"];
                tools.push_back({{"toolSpec",
                                  {{"name", sanitizeToolNameForShape(fn.value("name", ""), WireShape::Bedrock)},
                                   {"description", fn.value("description", "")},
                                   {"inputSchema",
                                    {{"json", fn.value("parameters", json::object())}}}}}});
            }
            if (!tools.empty()) out["toolConfig"] = {{"tools", std::move(tools)}};
        }
        return dumpJson(out);
    }

    // Default OpenAI format
    json out = req;
    const bool tool_changed = sanitizeRequestJsonToolNames(out, WireShape::OpenAi);
    if (!tool_changed && req.value("model", "") == upstream_model &&
        ((!req.contains("stream") && !stream) || (req.contains("stream") && req["stream"].get<bool>() == stream))) {
        return std::string{openai_request_json};
    }
    out["model"] = std::string{upstream_model};
    if (stream || req.contains("stream")) {
        out["stream"] = stream;
    }
    return dumpJson(out);
}

std::string adaptChatResponse(const ProviderConfig &provider,
                              std::string_view upstream_response,
                              std::string_view requested_model) {
    const WireShape shape = wireShapeOf(provider.protocol);
    if (shape == WireShape::OpenAi) {
        // OpenAI's own shape needs no conversion at all. A Responses-shaped
        // upstream body does: it is a different document (output/usage instead
        // of choices/usage) that still has to reach a chat client as a chat
        // completion.
        return std::string{upstream_response};
    }

    const json root = json::parse(upstream_response, nullptr, false);
    if (root.is_discarded() || !root.is_object() || (root.contains("error") && !root["error"].is_null())) {
        return std::string{upstream_response};
    }

    if (shape == WireShape::Ollama) {
        json choice = json::object();
        choice["index"] = 0;
        json message = json::object();
        message["role"] = "assistant";
        std::string content;
        std::string reasoning;
        json tool_calls = json::array();
        if (root.contains("message") && root["message"].is_object()) {
            const auto &m = root["message"];
            content = m.value("content", "");
            // Ollama names reasoning `thinking`.
            reasoning = m.value("thinking", "");
            if (m.contains("tool_calls") && m["tool_calls"].is_array()) {
                for (const auto &tc : m["tool_calls"]) {
                    if (!tc.is_object() || !tc.contains("function")) continue;
                    const auto &fn = tc["function"];
                    json call = json::object();
                    call["id"] = "call_" + hexId(8);
                    call["type"] = "function";
                    call["function"] = json::object();
                    call["function"]["name"] = sanitizeToolNameForShape(
                        fn.value("name", ""), WireShape::OpenAi);
                    call["function"]["arguments"] =
                        fn.contains("arguments") && fn["arguments"].is_string()
                            ? fn["arguments"].get<std::string>()
                            : dumpJson(fn.value("arguments", json::object()));
                    tool_calls.push_back(std::move(call));
                }
            }
        }
        message["content"] = content;
        if (!reasoning.empty()) message["reasoning_content"] = reasoning;
        if (!tool_calls.empty()) message["tool_calls"] = tool_calls;
        choice["message"] = std::move(message);
        if (!tool_calls.empty()) {
            choice["finish_reason"] = "tool_calls";
        } else if (root.value("done_reason", "") == "length") {
            choice["finish_reason"] = "length";
        } else {
            choice["finish_reason"] = "stop";
        }
        const auto prompt = root.value("prompt_eval_count", std::uint64_t{0});
        const auto completion = root.value("eval_count", std::uint64_t{0});
        json out = json::object();
        out["id"] = "chatcmpl-" + hexId(8);
        out["object"] = "chat.completion";
        out["created"] = static_cast<long long>(nowUnix());
        out["model"] = std::string{requested_model};
        out["choices"] = json::array({std::move(choice)});
        out["usage"] = json::object();
        out["usage"]["prompt_tokens"] = prompt;
        out["usage"]["completion_tokens"] = completion;
        out["usage"]["total_tokens"] = prompt + completion;
        return dumpJson(out);
    }

    if (shape == WireShape::Bedrock) {
        json choice = json::object();
        choice["index"] = 0;
        json message = json::object();
        message["role"] = "assistant";
        std::string content;
        std::string reasoning;
        json tool_calls = json::array();
        if (root.contains("output") && root["output"].is_object() &&
            root["output"].contains("message") && root["output"]["message"].is_object()) {
            const auto &m = root["output"]["message"];
            if (m.contains("content") && m["content"].is_array()) {
                for (const auto &block : m["content"]) {
                    if (!block.is_object()) continue;
                    if (block.contains("text")) {
                        content += block.value("text", "");
                    } else if (block.contains("reasoningContent") &&
                               block["reasoningContent"].is_object()) {
                        const auto &r = block["reasoningContent"];
                        if (r.contains("reasoningText") && r["reasoningText"].is_object()) {
                            reasoning += r["reasoningText"].value("text", "");
                        }
                    } else if (block.contains("toolUse") && block["toolUse"].is_object()) {
                        const auto &use = block["toolUse"];
                        json call = json::object();
                        call["id"] = use.value("toolUseId", "call_" + hexId(8));
                        call["type"] = "function";
                        call["function"] = json::object();
                        call["function"]["name"] = sanitizeToolNameForShape(
                            use.value("name", ""), WireShape::OpenAi);
                        call["function"]["arguments"] =
                            use.contains("input") ? dumpJson(use["input"]) : std::string{"{}"};
                        tool_calls.push_back(std::move(call));
                    }
                }
            }
        }
        message["content"] = content;
        if (!reasoning.empty()) message["reasoning_content"] = reasoning;
        if (!tool_calls.empty()) message["tool_calls"] = tool_calls;
        choice["message"] = std::move(message);
        const std::string stop = root.value("stopReason", "");
        if (!tool_calls.empty()) {
            choice["finish_reason"] = "tool_calls";
        } else if (stop == "max_tokens") {
            choice["finish_reason"] = "length";
        } else {
            choice["finish_reason"] = "stop";
        }
        std::uint64_t prompt = 0;
        std::uint64_t completion = 0;
        if (root.contains("usage") && root["usage"].is_object()) {
            prompt = root["usage"].value("inputTokens", std::uint64_t{0});
            completion = root["usage"].value("outputTokens", std::uint64_t{0});
        }
        json out = json::object();
        out["id"] = "chatcmpl-" + hexId(8);
        out["object"] = "chat.completion";
        out["created"] = static_cast<long long>(nowUnix());
        out["model"] = std::string{requested_model};
        out["choices"] = json::array({std::move(choice)});
        out["usage"] = json::object();
        out["usage"]["prompt_tokens"] = prompt;
        out["usage"]["completion_tokens"] = completion;
        out["usage"]["total_tokens"] = prompt + completion;
        return dumpJson(out);
    }

    if (shape == WireShape::Anthropic) {
        json choice = json::object();
        choice["index"] = 0;
        json message = json::object();
        message["role"] = "assistant";
        std::string text_content;
        std::string reasoning_content;
        json tool_calls = json::array();

        if (root.contains("content") && root["content"].is_array()) {
            for (const auto &block : root["content"]) {
                std::string btype = block.value("type", "");
                if (btype == "text" && block.contains("text")) {
                    text_content += block["text"].get<std::string>();
                } else if (btype == "thinking" && block.contains("thinking")) {
                    // Extended thinking: the reasoning the client asked for and
                    // paid for, which had nowhere to go before this. It leaves as
                    // `reasoning_content`, the field OpenAI-compatible clients and
                    // relays read. `redacted_thinking` is left alone — its content
                    // is encrypted and there is nothing readable to hand on.
                    reasoning_content += block["thinking"].get<std::string>();
                } else if (btype == "tool_use") {
                    json tc = json::object();
                    tc["id"] = block.value("id", "call_" + hexId(8));
                    tc["type"] = "function";
                    json fn = json::object();
                    fn["name"] = sanitizeToolNameForShape(
                        block.value("name", ""), WireShape::OpenAi);
                    fn["arguments"] = block.contains("input") ? dumpJson(block["input"]) : "{}";
                    tc["function"] = fn;
                    tool_calls.push_back(tc);
                }
            }
        }
        message["content"] = text_content;
        if (!reasoning_content.empty()) {
            message["reasoning_content"] = reasoning_content;
        }
        if (!tool_calls.empty()) {
            message["tool_calls"] = tool_calls;
        }
        choice["message"] = message;

        std::string stop_reason = root.value("stop_reason", "end_turn");
        std::string finish_reason = "stop";
        if (stop_reason == "max_tokens") finish_reason = "length";
        else if (stop_reason == "tool_use") finish_reason = "tool_calls";
        choice["finish_reason"] = finish_reason;

        json out = json::object();
        out["id"] = "chatcmpl-" + root.value("id", hexId(12));
        out["object"] = "chat.completion";
        out["created"] = static_cast<long long>(nowUnix());
        out["model"] = std::string{requested_model};
        out["choices"] = json::array({choice});

        int in_tokens = 0;
        int out_tokens = 0;
        if (root.contains("usage") && root["usage"].is_object()) {
            in_tokens = root["usage"].value("input_tokens", 0);
            out_tokens = root["usage"].value("output_tokens", 0);
        }
        out["usage"] = {
            {"prompt_tokens", in_tokens},
            {"completion_tokens", out_tokens},
            {"total_tokens", in_tokens + out_tokens}
        };
        return dumpJson(out);
    }

    if (shape == WireShape::Gemini) {
        json choice = json::object();
        choice["index"] = 0;
        json message = json::object();
        message["role"] = "assistant";
        std::string text_content;
        std::string reasoning_content;
        json tool_calls = json::array();

        if (root.contains("candidates") && root["candidates"].is_array() && !root["candidates"].empty()) {
            const auto &cand = root["candidates"][0];
            if (cand.contains("content") && cand["content"].contains("parts")) {
                for (const auto &p : cand["content"]["parts"]) {
                    // A functionCall part carries no text, and skipping it is
                    // what made a tool-using answer arrive as an empty turn.
                    if (p.contains("functionCall") && p["functionCall"].is_object()) {
                        const auto &fc = p["functionCall"];
                        json call = json::object();
                        call["id"] = readFunctionCallId(fc);
                        call["type"] = "function";
                        call["function"] = {{"name", sanitizeToolNameForShape(
                                                readNonEmptyString(fc, "name"), WireShape::OpenAi)},
                                           {"arguments", fc.contains("args") ? dumpJson(fc["args"]) : "{}"}};
                        const std::string sig = extractGeminiThoughtSignature(p, fc);
                        if (!sig.empty()) {
                            call["extra_content"] = {{"google", {{"thought_signature", sig}}}};
                        }
                        tool_calls.push_back(std::move(call));
                        continue;
                    }
                    if (!p.contains("text")) {
                        continue;
                    }
                    // `thought` marks the model's reasoning. Appending it to the
                    // content — which is what this loop used to do — handed the
                    // caller the model's thinking as if it were the answer.
                    if (p.value("thought", false)) {
                        reasoning_content += p["text"].get<std::string>();
                    } else {
                        text_content += p["text"].get<std::string>();
                    }
                }
            }
            std::string finish = cand.value("finishReason", "STOP");
            if (finish == "MAX_TOKENS") choice["finish_reason"] = "length";
            else choice["finish_reason"] = tool_calls.empty() ? "stop" : "tool_calls";
        } else {
            choice["finish_reason"] = "stop";
        }
        message["content"] = text_content;
        if (!reasoning_content.empty()) {
            message["reasoning_content"] = reasoning_content;
        }
        if (!tool_calls.empty()) {
            message["tool_calls"] = std::move(tool_calls);
        }
        choice["message"] = message;

        json out = json::object();
        out["id"] = "chatcmpl-gemini-" + hexId(12);
        out["object"] = "chat.completion";
        out["created"] = static_cast<long long>(nowUnix());
        out["model"] = std::string{requested_model};
        out["choices"] = json::array({choice});

        int prompt_tokens = 0;
        int cand_tokens = 0;
        if (root.contains("usageMetadata") && root["usageMetadata"].is_object()) {
            prompt_tokens = root["usageMetadata"].value("promptTokenCount", 0);
            cand_tokens = root["usageMetadata"].value("candidatesTokenCount", 0);
        }
        out["usage"] = {
            {"prompt_tokens", prompt_tokens},
            {"completion_tokens", cand_tokens},
            {"total_tokens", prompt_tokens + cand_tokens}
        };
        return dumpJson(out);
    }

    if (shape == WireShape::Responses) {
        json message = {{"role", "assistant"}};
        std::string text_content;
        std::string reasoning_content;
        std::string refusal;
        json calls = json::array();
        if (root.contains("output") && root["output"].is_array()) {
            for (const auto &item : root["output"]) {
                if (!item.is_object()) continue;
                const std::string type = item.value("type", "");
                if (type == "reasoning") {
                    // A reasoning item carries its readable text as a summary;
                    // some relays use content. Encrypted reasoning has no Chat
                    // equivalent and must not become ordinary assistant text.
                    for (const char *field : {"summary", "content"}) {
                        if (!item.contains(field) || !item[field].is_array()) continue;
                        for (const auto &part : item[field]) {
                            if (part.is_object()) reasoning_content += part.value("text", "");
                        }
                    }
                } else if (type == "function_call") {
                    calls.push_back(responseFunctionToChat(item));
                } else if (type == "message" && item.contains("content") && item["content"].is_array()) {
                    for (const auto &part : item["content"]) {
                        if (!part.is_object()) continue;
                        const std::string part_type = part.value("type", "");
                        // Retain the historical relay alias while accepting the
                        // actual Responses API output content discriminator.
                        if (part_type == "output_text" || part_type == "text") text_content += part.value("text", "");
                        else if (part_type == "refusal") refusal += part.value("refusal", "");
                    }
                }
            }
        }
        message["content"] = text_content.empty() && !calls.empty() ? json(nullptr) : json(text_content);
        if (!reasoning_content.empty()) message["reasoning_content"] = reasoning_content;
        if (!refusal.empty()) message["refusal"] = refusal;
        if (!calls.empty()) message["tool_calls"] = calls;
        std::string finish = calls.empty() ? "stop" : "tool_calls";
        if (root.value("status", "") == "incomplete") {
            const auto details = root.value("incomplete_details", json::object());
            finish = details.is_object() && details.value("reason", "") == "content_filter" ? "content_filter" : "length";
        }
        json out = {{"id", "chatcmpl-" + root.value("id", hexId(12))},
                    {"object", "chat.completion"},
                    {"created", root.value("created_at", static_cast<long long>(nowUnix()))},
                    {"model", std::string{requested_model}},
                    {"choices", json::array({{{"index", 0}, {"message", std::move(message)}, {"finish_reason", finish}}})}};
        if (root.contains("usage") && root["usage"].is_object()) out["usage"] = responseUsageToChat(root["usage"]);
        return dumpJson(out);
    }

    return std::string{upstream_response};
}

} // namespace gale
