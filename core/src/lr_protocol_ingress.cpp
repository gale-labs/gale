// Inbound protocol adapters: OpenAI Responses, Anthropic Messages, and
// Google Gemini conversion to and from canonical Chat Completions JSON.

module;

module gale.core;

import std;
import nlohmann.json;

#include "lr_protocol_internal.h"

namespace gale {

namespace {

using namespace protocol_detail;

constexpr std::string_view kEncryptedPartPlaceholder = "[encrypted content omitted]";

bool isEncryptedResponsesPart(const json &part) {
    if (!part.is_object() || part.value("type", "") != "encrypted_content") {
        return false;
    }
    const auto content = part.find("encrypted_content");
    return content != part.end() && content->is_string() && !content->get_ref<const std::string &>().empty();
}

int replaceEncryptedResponsesParts(json &parts) {
    if (!parts.is_array()) {
        return 0;
    }
    int replaced = 0;
    for (auto &part : parts) {
        if (!isEncryptedResponsesPart(part)) {
            continue;
        }
        part = json{{"type", "input_text"}, {"text", kEncryptedPartPlaceholder}};
        ++replaced;
    }
    return replaced;
}

std::optional<std::size_t> currentResponsesRootTaskIndex(const json &input) {
    for (std::size_t index = input.size(); index > 0; --index) {
        const auto &item = input[index - 1];
        if (!item.is_object()) {
            continue;
        }
        const std::string type = item.value("type", "");
        if (type == "compaction_trigger" || type == "additional_tools") {
            continue;
        }
        if (type != "agent_message") {
            return std::nullopt;
        }
        const std::string author = item.value("author", "");
        const std::string recipient = item.value("recipient", "");
        if (author == "/root" && !recipient.empty() && recipient != "/root") {
            return index - 1;
        }
        return std::nullopt;
    }
    return std::nullopt;
}

} // namespace

using namespace protocol_detail;

std::string adaptResponsesToChat(std::string_view responses_request_json) {
    const json req = json::parse(responses_request_json, nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        return std::string{responses_request_json};
    }

    json chat = {{"model", req.value("model", "")}, {"stream", req.value("stream", false)}};
    json messages = json::array();
    if (req.contains("instructions") && req["instructions"].is_string() && !req["instructions"].empty()) {
        messages.push_back({{"role", "system"}, {"content", req["instructions"]}});
    }
    if (req.contains("input")) {
        if (req["input"].is_string()) {
            messages.push_back({{"role", "user"}, {"content", req["input"]}});
        } else if (req["input"].is_array()) {
            std::unordered_map<std::string, std::string> call_names;
            for (const auto &item : req["input"]) {
                if (!item.is_object()) continue;
                const std::string type = item.value("type", "message");
                if (type == "function_call" || type == "custom_tool_call") {
                    // Parallel calls belong to the same assistant turn. A tool
                    // result following it can then reference each id exactly.
                    if (messages.empty() || messages.back().value("role", "") != "assistant") {
                        messages.push_back({{"role", "assistant"}, {"content", nullptr}});
                    }
                    auto &message = messages.back();
                    if (!message.contains("tool_calls")) message["tool_calls"] = json::array();
                    const json call = responseFunctionToChat(item);
                    const std::string call_id = readNonEmptyString(call, "id");
                    const std::string fn_name = readNonEmptyString(call["function"], "name");
                    if (!call_id.empty() && !fn_name.empty()) {
                        call_names[call_id] = fn_name;
                    }
                    message["tool_calls"].push_back(std::move(call));
                } else if (type == "function_call_output" || type == "custom_tool_call_output") {
                    json output = item.contains("output") ? item["output"] : json("");
                    if (output.is_array()) output = responseContentToChat(output);
                    const std::string call_id = readNonEmptyString(item, "call_id");
                    json tool_msg = {{"role", "tool"}, {"tool_call_id", call_id},
                                     {"content", std::move(output)}};
                    std::string fn_name = readNonEmptyString(item, "name");
                    if (fn_name.empty() && !call_id.empty()) {
                        if (const auto found = call_names.find(call_id);
                            found != call_names.end()) {
                            fn_name = found->second;
                        }
                    }
                    if (!fn_name.empty()) {
                        fn_name = sanitizeToolNameForShape(fn_name, WireShape::OpenAi);
                        tool_msg["name"] = std::move(fn_name);
                    }
                    messages.push_back(std::move(tool_msg));
                } else if (type == "message" && item.contains("content")) {
                    const std::string role = item.value("role", "user");
                    json content = responseContentToChat(item["content"]);
                    if (role == "assistant" && !messages.empty() && messages.back().value("role", "") == "assistant") {
                        // Responses may place a message between function_call
                        // items and their results. They still form one assistant
                        // turn: Chat rejects another assistant message between
                        // its tool_calls and the corresponding tool messages.
                        auto &previous = messages.back()["content"];
                        if (previous.is_null()) previous = std::move(content);
                        else if (previous.is_string() && content.is_string()) previous = previous.get<std::string>() + content.get<std::string>();
                        else {
                            if (previous.is_string()) previous = json::array({{{"type", "text"}, {"text", previous}}});
                            if (content.is_string()) content = json::array({{{"type", "text"}, {"text", content}}});
                            if (previous.is_array() && content.is_array()) {
                                for (const auto &part : content) previous.push_back(part);
                            }
                        }
                    } else messages.push_back({{"role", role}, {"content", std::move(content)}});
                }
            }
        }
    }
    chat["messages"] = std::move(messages);
    copyResponseOptions(req, chat);
    if (req.contains("max_output_tokens")) chat["max_completion_tokens"] = req["max_output_tokens"];
    if (req.contains("reasoning") && req["reasoning"].is_object() && req["reasoning"].contains("effort")) {
        chat["reasoning_effort"] = req["reasoning"]["effort"];
    }
    if (req.contains("tools") && req["tools"].is_array()) {
        json tools = json::array();
        for (const auto &tool : req["tools"]) {
            if (!tool.is_object() || tool.value("type", "") != "function") continue;
            json fn = tool;
            fn.erase("type");
            if (fn.contains("name") && fn["name"].is_string()) {
                fn["name"] = sanitizeToolNameForShape(
                    fn["name"].get_ref<const std::string &>(), WireShape::OpenAi);
            }
            tools.push_back({{"type", "function"}, {"function", std::move(fn)}});
        }
        chat["tools"] = std::move(tools);
    }
    if (req.contains("tool_choice")) {
        const auto &choice = req["tool_choice"];
        if (choice.is_object() && choice.value("type", "") == "function") {
            chat["tool_choice"] = {
                {"type", "function"},
                {"function", {{"name", sanitizeToolNameForShape(choice.value("name", ""), WireShape::OpenAi)}}}};
        } else if (choice.is_string()) chat["tool_choice"] = choice;
    }
    if (req.contains("text") && req["text"].is_object() && req["text"].contains("format") &&
        req["text"]["format"].is_object()) {
        const auto &format = req["text"]["format"];
        if (format.value("type", "") == "json_schema") {
            json schema = format;
            schema.erase("type");
            chat["response_format"] = {{"type", "json_schema"}, {"json_schema", std::move(schema)}};
        } else chat["response_format"] = format;
    }
    return dumpJson(chat);
}

std::string stripResponsesState(std::string_view responses_request_json, int &stripped) {
    stripped = 0;
    json root = json::parse(responses_request_json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return std::string{responses_request_json};
    }
    if (root.contains("previous_response_id")) {
        root.erase("previous_response_id");
        ++stripped;
    }
    if (auto input = root.find("input"); input != root.end() && input->is_array()) {
        const auto current_root_task = currentResponsesRootTaskIndex(*input);
        for (std::size_t index = 0; index < input->size(); ++index) {
            auto &item = (*input)[index];
            if (!item.is_object()) continue;
            if (item.contains("id")) {
                item.erase("id");
                ++stripped;
            }
            // `encrypted_content` is the one Azure rejects today; the prefix is
            // matched rather than the single name because the API has grown a
            // second spelling of the same idea and any of them is a value that
            // only the resource that produced it can verify.
            for (auto field = item.begin(); field != item.end();) {
                if (field.key().starts_with("encrypted")) {
                    field = item.erase(field);
                    ++stripped;
                } else {
                    ++field;
                }
            }

            // Codex multi-agent turns keep opaque state inside content arrays:
            // function results and older delegated tasks use an
            // `encrypted_content` part rather than a top-level field. A relay
            // can only validate ciphertext issued by its own backend, so replay
            // across a relay is rejected even after the top-level fields are
            // gone. Replace historical parts with visible text. Keep only the
            // latest root-to-subagent task delegated in this turn; its
            // encrypted payload carries the instructions. Child-to-root
            // results are history and must never masquerade as that task.
            const std::string type = item.value("type", "");
            if (type == "function_call_output" || type == "custom_tool_call_output") {
                auto output = item.find("output");
                if (output != item.end()) {
                    stripped += replaceEncryptedResponsesParts(*output);
                }
            } else if (type == "agent_message") {
                const bool keep = current_root_task && index == *current_root_task;
                if (keep) {
                    continue;
                }
                auto content = item.find("content");
                if (content != item.end()) {
                    stripped += replaceEncryptedResponsesParts(*content);
                }
            }
        }
    }
    // Only re-serialised when something was actually removed: an untouched
    // request keeps the client's exact bytes, key order and formatting included,
    // which is what the same-protocol fast path is for.
    if (stripped == 0) {
        return std::string{responses_request_json};
    }
    return dumpJson(root);
}

std::string adaptChatToResponses(std::string_view chat_completion_response_json,
                                 std::string_view requested_model) {
    const json root = json::parse(chat_completion_response_json, nullptr, false);
    if (root.is_discarded() || !root.is_object() || (root.contains("error") && !root["error"].is_null())) {
        return std::string{chat_completion_response_json};
    }

    json output = json::array();
    std::string finish = "stop";
    if (root.contains("choices") && root["choices"].is_array() && !root["choices"].empty()) {
        const auto &choice = root["choices"][0];
        if (choice.contains("finish_reason") && choice["finish_reason"].is_string()) finish = choice["finish_reason"].get<std::string>();
        if (choice.contains("message") && choice["message"].is_object()) {
            const auto &message = choice["message"];
            // Reasoning first: it is a distinct output item, not answer text.
            std::string reasoning = message.value("reasoning_content", "");
            if (reasoning.empty()) reasoning = message.value("reasoning", "");
            if (!reasoning.empty()) {
                output.push_back({{"id", "rs_" + hexId(12)}, {"type", "reasoning"},
                                  {"summary", json::array({{{"type", "summary_text"}, {"text", reasoning}}})}});
            }
            json content = json::array();
            const std::string text = contentAsText(message);
            if (!text.empty()) content.push_back({{"type", "output_text"}, {"text", text}, {"annotations", json::array()}});
            if (message.contains("refusal") && message["refusal"].is_string() && !message["refusal"].empty()) {
                content.push_back({{"type", "refusal"}, {"refusal", message["refusal"]}});
            }
            const bool has_calls = message.contains("tool_calls") && message["tool_calls"].is_array() && !message["tool_calls"].empty();
            if (!content.empty() || !has_calls) {
                output.push_back({{"id", "msg_" + hexId(12)}, {"type", "message"}, {"role", "assistant"},
                                  {"status", finish == "length" || finish == "content_filter" ? "incomplete" : "completed"},
                                  {"content", std::move(content)}});
            }
            if (has_calls) {
                for (const auto &call : message["tool_calls"]) {
                    if (!call.is_object() || !call.contains("function") || !call["function"].is_object()) continue;
                    const auto &fn = call["function"];
                    output.push_back({{"id", "fc_" + hexId(12)}, {"type", "function_call"}, {"status", "completed"},
                                      {"call_id", call.value("id", "call_" + hexId(8))},
                                      {"name", sanitizeToolNameForShape(fn.value("name", ""), WireShape::Responses)},
                                      {"arguments", fn.value("arguments", "")}});
                }
            }
        }
    }
    const bool incomplete = finish == "length" || finish == "content_filter";
    json resp = {{"id", "resp_" + root.value("id", hexId(12))}, {"object", "response"},
                 {"created_at", root.value("created", static_cast<long long>(nowUnix()))},
                 {"status", incomplete ? "incomplete" : "completed"}, {"model", std::string{requested_model}},
                 {"output", std::move(output)}, {"error", nullptr}, {"incomplete_details", nullptr}};
    if (incomplete) resp["incomplete_details"] = {{"reason", finish == "length" ? "max_output_tokens" : "content_filter"}};
    if (root.contains("usage") && root["usage"].is_object()) resp["usage"] = chatUsageToResponse(root["usage"]);
    return dumpJson(resp);
}

std::string adaptAnthropicToChat(std::string_view anthropic_request_json) {
    const json req = json::parse(anthropic_request_json, nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        return std::string{anthropic_request_json};
    }

    json chat = json::object();
    chat["model"] = req.value("model", "");
    chat["stream"] = req.value("stream", false);

    if (req.contains("temperature")) chat["temperature"] = req["temperature"];
    if (req.contains("top_p")) chat["top_p"] = req["top_p"];
    if (req.contains("max_tokens")) chat["max_tokens"] = req["max_tokens"];

    json msgs = json::array();

    if (req.contains("system")) {
        std::string sys_text;
        if (req["system"].is_string()) {
            sys_text = req["system"].get<std::string>();
        } else if (req["system"].is_array()) {
            for (const auto &b : req["system"]) {
                if (b.is_object() && b.value("type", "") == "text" && b.contains("text")) {
                    if (!sys_text.empty()) sys_text += "\n\n";
                    sys_text += b["text"].get<std::string>();
                }
            }
        }
        if (!sys_text.empty()) {
            msgs.push_back({{"role", "system"}, {"content", sys_text}});
        }
    }

    if (req.contains("messages") && req["messages"].is_array()) {
        std::unordered_map<std::string, std::string> tool_names;
        for (const auto &m : req["messages"]) {
            if (!m.is_object()) continue;
            std::string role = m.value("role", "user");

            if (m.contains("content")) {
                if (m["content"].is_string()) {
                    msgs.push_back({{"role", role}, {"content", m["content"].get<std::string>()}});
                } else if (m["content"].is_array()) {
                    if (role == "assistant") {
                        std::string text_acc;
                        std::string reasoning_acc;
                        json tool_calls = json::array();
                        for (const auto &block : m["content"]) {
                            if (!block.is_object()) continue;
                            std::string btype = block.value("type", "");
                            if (btype == "text" && block.contains("text")) {
                                text_acc += block["text"].get<std::string>();
                            } else if (btype == "thinking" && block.contains("thinking")) {
                                // Carried across so a reasoning-capable upstream
                                // sees the conversation the client believes it is
                                // having; an upstream that does not know the field
                                // ignores it.
                                reasoning_acc += block["thinking"].get<std::string>();
                            } else if (btype == "tool_use") {
                                json tc = json::object();
                                tc["id"] = block.value("id", "call_" + hexId(8));
                                tc["type"] = "function";
                                json fn = json::object();
                                fn["name"] = sanitizeToolNameForShape(
                        block.value("name", ""), WireShape::OpenAi);
                                fn["arguments"] =
                                    block.contains("input")
                                        ? (block["input"].is_string()
                                               ? block["input"].get<std::string>()
                                               : dumpJson(block["input"]))
                                        : "{}";
                                tc["function"] = fn;
                                const std::string tc_id = tc.value("id", "");
                                const std::string fn_name = fn.value("name", "");
                                if (!tc_id.empty() && !fn_name.empty()) {
                                    tool_names[tc_id] = fn_name;
                                }
                                tool_calls.push_back(tc);
                            }
                        }
                        json asst_msg = {{"role", "assistant"}, {"content", text_acc}};
                        if (!reasoning_acc.empty()) {
                            asst_msg["reasoning_content"] = reasoning_acc;
                        }
                        if (!tool_calls.empty()) {
                            asst_msg["tool_calls"] = tool_calls;
                        }
                        msgs.push_back(asst_msg);
                    } else { // user role
                        json user_content_parts = json::array();
                        bool has_complex = false;
                        for (const auto &block : m["content"]) {
                            if (!block.is_object()) continue;
                            std::string btype = block.value("type", "");
                            if (btype == "tool_result") {
                                if (!user_content_parts.empty()) {
                                    msgs.push_back({{"role", "user"}, {"content", user_content_parts}});
                                    user_content_parts.clear();
                                }
                                json tool_msg = json::object();
                                tool_msg["role"] = "tool";
                                const std::string tool_use_id = block.value("tool_use_id", "");
                                tool_msg["tool_call_id"] = tool_use_id;
                                if (const auto found = tool_names.find(tool_use_id);
                                    found != tool_names.end()) {
                                    tool_msg["name"] = found->second;
                                }
                                if (block.contains("content")) {
                                    tool_msg["content"] = block["content"].is_string()
                                        ? block["content"].get<std::string>()
                                        : dumpJson(block["content"]);
                                } else {
                                    tool_msg["content"] = "";
                                }
                                msgs.push_back(tool_msg);
                            } else if (btype == "text") {
                                user_content_parts.push_back({{"type", "text"}, {"text", block.value("text", "")}});
                            } else if (btype == "image") {
                                if (block.contains("source") && block["source"].value("type", "") == "base64") {
                                    std::string mime = block["source"].value("media_type", "image/png");
                                    std::string b64 = block["source"].value("data", "");
                                    user_content_parts.push_back({
                                        {"type", "image_url"},
                                        {"image_url", {{"url", "data:" + mime + ";base64," + b64}}}
                                    });
                                    has_complex = true;
                                }
                            }
                        }
                        if (!user_content_parts.empty()) {
                            if (!has_complex && user_content_parts.size() == 1 && user_content_parts[0].value("type", "") == "text") {
                                msgs.push_back({{"role", "user"}, {"content", user_content_parts[0]["text"]}});
                            } else {
                                msgs.push_back({{"role", "user"}, {"content", user_content_parts}});
                            }
                        }
                    }
                }
            }
        }
    }

    chat["messages"] = msgs;

    if (req.contains("tools") && req["tools"].is_array() && !req["tools"].empty()) {
        json tools = json::array();
        for (const auto &t : req["tools"]) {
            if (!t.is_object()) continue;
            tools.push_back({
                {"type", "function"},
                {"function", {
                    {"name", t.value("name", "")},
                    {"description", t.value("description", "")},
                    {"parameters", t.value("input_schema", json::object())}
                }}
            });
        }
        if (!tools.empty()) {
            chat["tools"] = tools;
        }
    }

    return dumpJson(chat);
}

std::string adaptGeminiToChat(std::string_view gemini_request_json, std::string_view model) {
    const json req = json::parse(gemini_request_json, nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        return std::string{gemini_request_json};
    }

    json chat = json::object();
    chat["model"] = std::string{model};

    json msgs = json::array();

    if (req.contains("systemInstruction") && req["systemInstruction"].is_object()) {
        const auto &si = req["systemInstruction"];
        if (si.contains("parts") && si["parts"].is_array()) {
            std::string sys_text;
            for (const auto &p : si["parts"]) {
                if (p.is_object() && p.contains("text")) {
                    if (!sys_text.empty()) sys_text += "\n\n";
                    sys_text += p["text"].get<std::string>();
                }
            }
            if (!sys_text.empty()) {
                msgs.push_back({{"role", "system"}, {"content", sys_text}});
            }
        }
    }

    if (req.contains("contents") && req["contents"].is_array()) {
        for (const auto &c : req["contents"]) {
            if (!c.is_object()) continue;
            std::string role = c.value("role", "user");
            std::string chat_role = (role == "model") ? "assistant" : "user";
            std::string text_acc;
            json tool_calls = json::array();

            if (c.contains("parts") && c["parts"].is_array()) {
                for (const auto &p : c["parts"]) {
                    if (!p.is_object()) continue;
                    if (p.contains("text")) {
                        text_acc += p["text"].get<std::string>();
                    } else if (p.contains("functionCall") && p["functionCall"].is_object()) {
                        const auto &fc = p["functionCall"];
                        json tc = json::object();
                        tc["id"] = readFunctionCallId(fc);
                        tc["type"] = "function";
                        json fn = json::object();
                        fn["name"] = readNonEmptyString(fc, "name");
                        fn["arguments"] = fc.contains("args") ? dumpJson(fc["args"]) : "{}";
                        tc["function"] = fn;
                        const std::string sig = extractGeminiThoughtSignature(p, fc);
                        if (!sig.empty()) {
                            tc["extra_content"] = {{"google", {{"thought_signature", sig}}}};
                        }
                        tool_calls.push_back(tc);
                    } else if (p.contains("functionResponse")) {
                        const auto &fr = p["functionResponse"];
                        json tool_msg = json::object();
                        tool_msg["role"] = "tool";
                        tool_msg["tool_call_id"] = "call_0";
                        tool_msg["name"] = fr.value("name", "");
                        tool_msg["content"] =
                            fr.contains("response") ? dumpJson(fr["response"]) : "{}";
                        msgs.push_back(tool_msg);
                    }
                }
            }

            if (!text_acc.empty() || !tool_calls.empty()) {
                json msg = {{"role", chat_role}, {"content", text_acc}};
                if (!tool_calls.empty()) {
                    msg["tool_calls"] = tool_calls;
                }
                msgs.push_back(msg);
            }
        }
    }

    chat["messages"] = msgs;

    if (req.contains("generationConfig") && req["generationConfig"].is_object()) {
        const auto &gc = req["generationConfig"];
        if (gc.contains("temperature")) chat["temperature"] = gc["temperature"];
        if (gc.contains("topP")) chat["top_p"] = gc["topP"];
        if (gc.contains("maxOutputTokens")) chat["max_tokens"] = gc["maxOutputTokens"];
    }

    return dumpJson(chat);
}

std::string adaptChatToAnthropic(std::string_view chat_completion_response_json,
                                 std::string_view requested_model) {
    const json root = json::parse(chat_completion_response_json, nullptr, false);
    if (root.is_discarded() || !root.is_object() || root.contains("error")) {
        return std::string{chat_completion_response_json};
    }

    json anthropic = json::object();
    anthropic["id"] = "msg_" + root.value("id", hexId(12));
    anthropic["type"] = "message";
    anthropic["role"] = "assistant";
    anthropic["model"] = std::string{requested_model};

    json content_blocks = json::array();
    std::string stop_reason = "end_turn";

    if (root.contains("choices") && root["choices"].is_array() && !root["choices"].empty()) {
        const auto &choice = root["choices"][0];
        if (choice.contains("message") && choice["message"].is_object()) {
            const auto &msg = choice["message"];
            // Reasoning first, the order Anthropic puts its blocks in. The block
            // carries no `signature`: that is issued by the provider that produced
            // the thinking, and a fabricated one is rejected outright — so a client
            // that echoes this turn back is handled by dropping it on the request
            // side rather than by inventing a signature here.
            std::string reasoning = msg.value("reasoning_content", "");
            if (reasoning.empty()) {
                reasoning = msg.value("reasoning", "");
            }
            if (!reasoning.empty()) {
                content_blocks.push_back({{"type", "thinking"}, {"thinking", reasoning}});
            }
            if (msg.contains("content") && msg["content"].is_string() && !msg["content"].get<std::string>().empty()) {
                content_blocks.push_back({{"type", "text"}, {"text", msg["content"].get<std::string>()}});
            }
            if (msg.contains("tool_calls") && msg["tool_calls"].is_array()) {
                for (const auto &tc : msg["tool_calls"]) {
                    if (!tc.is_object()) continue;
                    json tu = json::object();
                    tu["type"] = "tool_use";
                    tu["id"] = tc.value("id", "call_" + hexId(8));
                    if (tc.contains("function") && tc["function"].is_object()) {
                        tu["name"] = sanitizeToolNameForShape(
                            tc["function"].value("name", ""), WireShape::Anthropic);
                        std::string args_str = tc["function"].value("arguments", "{}");
                        json parsed = json::parse(args_str, nullptr, false);
                        tu["input"] = parsed.is_discarded() ? json::object() : parsed;
                    }
                    content_blocks.push_back(tu);
                }
            }
        }
        std::string fr = choice.value("finish_reason", "stop");
        if (fr == "length") stop_reason = "max_tokens";
        else if (fr == "tool_calls") stop_reason = "tool_use";
        else stop_reason = "end_turn";
    }

    anthropic["content"] = content_blocks;
    anthropic["stop_reason"] = stop_reason;
    anthropic["stop_sequence"] = nullptr;

    int in_tokens = 0;
    int out_tokens = 0;
    if (root.contains("usage") && root["usage"].is_object()) {
        in_tokens = root["usage"].value("prompt_tokens", 0);
        out_tokens = root["usage"].value("completion_tokens", 0);
    }
    anthropic["usage"] = {
        {"input_tokens", in_tokens},
        {"output_tokens", out_tokens}
    };

    return dumpJson(anthropic);
}

std::string adaptChatToGemini(std::string_view chat_completion_response_json,
                              std::string_view requested_model) {
    const json root = json::parse(chat_completion_response_json, nullptr, false);
    if (root.is_discarded() || !root.is_object() || root.contains("error")) {
        return std::string{chat_completion_response_json};
    }

    json gemini = json::object();
    json candidates = json::array();
    json cand = json::object();
    cand["index"] = 0;

    json parts = json::array();
    std::string finish_reason = "STOP";

    if (root.contains("choices") && root["choices"].is_array() && !root["choices"].empty()) {
        const auto &choice = root["choices"][0];
        if (choice.contains("message") && choice["message"].is_object()) {
            const auto &msg = choice["message"];
            // `thought: true` is how Gemini labels the model's reasoning, so a
            // Gemini-shaped client sees it where it expects to.
            const std::string reasoning = [&msg] {
                std::string text = msg.value("reasoning_content", "");
                if (text.empty()) {
                    text = msg.value("reasoning", "");
                }
                return text;
            }();
            if (!reasoning.empty()) {
                parts.push_back({{"text", reasoning}, {"thought", true}});
            }
            if (msg.contains("content") && msg["content"].is_string()) {
                parts.push_back({{"text", msg["content"].get<std::string>()}});
            }
            if (msg.contains("tool_calls") && msg["tool_calls"].is_array()) {
                for (const auto &tc : msg["tool_calls"]) {
                    if (!tc.is_object()) continue;
                    json fc = json::object();
                    if (tc.contains("function") && tc["function"].is_object()) {
                        fc["name"] = sanitizeToolNameForShape(
                            tc["function"].value("name", ""), WireShape::Gemini);
                        std::string args_str = tc["function"].value("arguments", "{}");
                        json parsed = json::parse(args_str, nullptr, false);
                        fc["args"] = parsed.is_discarded() ? json::object() : parsed;
                    }
                    json part = {{"functionCall", fc}};
                    const std::string sig = extractChatThoughtSignature(tc);
                    if (!sig.empty()) {
                        part["thoughtSignature"] = sig;
                    }
                    parts.push_back(std::move(part));
                }
            }
        }
        std::string fr = choice.value("finish_reason", "stop");
        if (fr == "length") finish_reason = "MAX_TOKENS";
        else finish_reason = "STOP";
    }

    cand["content"] = {{"role", "model"}, {"parts", parts}};
    cand["finishReason"] = finish_reason;
    candidates.push_back(cand);
    gemini["candidates"] = candidates;

    int in_tokens = 0;
    int out_tokens = 0;
    if (root.contains("usage") && root["usage"].is_object()) {
        in_tokens = root["usage"].value("prompt_tokens", 0);
        out_tokens = root["usage"].value("completion_tokens", 0);
    }
    gemini["usageMetadata"] = {
        {"promptTokenCount", in_tokens},
        {"candidatesTokenCount", out_tokens},
        {"totalTokenCount", in_tokens + out_tokens}
    };
    gemini["modelVersion"] = std::string{requested_model};

    return dumpJson(gemini);
}

} // namespace gale
