// Streaming protocol adapter: incremental bidirectional translation for SSE,
// Ollama NDJSON, and AWS Bedrock binary event streams.

module;

module gale.core;

import std;
import nlohmann.json;

#include "lr_protocol_internal.h"

namespace gale {

namespace {

using namespace protocol_detail;

constexpr std::size_t kMaxPendingStreamFrameBytes = 1024 * 1024;
constexpr std::size_t kCompactionThresholdBytes = 65536;

} // namespace

// ── StreamProtocolAdapter ───────────────────────────────────────────────────

class StreamProtocolAdapter::Impl {
public:
    Impl(std::string from_proto, std::string to_proto, std::string model, std::string request_id)
        : from_proto_(wireShapeName(wireShapeOf(from_proto))),
          to_proto_(wireShapeName(wireShapeOf(to_proto))),
          model_(std::move(model)), request_id_(std::move(request_id)) {
        if (from_proto_.empty()) from_proto_ = "openai";
        if (to_proto_.empty()) to_proto_ = "openai";
    }

    std::string feed(std::string_view chunk) {
        if (from_proto_ == to_proto_) {
            return std::string{chunk};
        }
        if (finished_ || !error_.empty() || bedrock_broken_ || frame_overflow_) {
            return {};
        }

        buffer_.append(chunk);
        std::string out;

        for (;;) {
            if (finished_ || !error_.empty()) break;
            const std::string_view view = pending();
            std::string event_type;
            std::string data_str;

            if (from_proto_ == "ollama") {
                // Ollama streams newline-delimited JSON, not SSE: one complete
                // object per line, with no `data:` prefix and no blank-line
                // terminator. Reusing the SSE splitter here would buffer the
                // whole answer and emit nothing until the stream ended.
                const auto newline = view.find('\n');
                if (newline == std::string_view::npos) break;
                if (newline > kMaxPendingStreamFrameBytes) {
                    out += failStreamError("frame_too_large",
                                           "stream frame exceeded maximum buffered size");
                    return out;
                }
                std::string line{view.substr(0, newline)};
                consume(newline + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (trim(line).empty()) continue;
                data_str = std::move(line);
            } else if (from_proto_ == "bedrock") {
                // AWS event stream: a length-prefixed binary protocol with CRC32
                // checks on both ends of every message.
                const BedrockFrame step = nextBedrockEvent(data_str, event_type);
                if (step == BedrockFrame::NeedMore) break;
                if (step == BedrockFrame::TooLarge) {
                    out += failStreamError("frame_too_large",
                                           "bedrock event frame exceeded maximum buffered size");
                    return out;
                }
                if (step == BedrockFrame::Corrupt) {
                    out += failStreamError("corrupt_bedrock_frame",
                                           "bedrock event frame failed validation");
                    return out;
                }
            } else {
                std::size_t delim_pos = std::string_view::npos;
                std::size_t delim_len = 0;
                const auto pos_crlf = view.find("\r\n\r\n");
                const auto pos_lf = view.find("\n\n");
                if (pos_crlf != std::string_view::npos &&
                    (pos_lf == std::string_view::npos || pos_crlf < pos_lf)) {
                    delim_pos = pos_crlf;
                    delim_len = 4;
                } else if (pos_lf != std::string_view::npos) {
                    delim_pos = pos_lf;
                    delim_len = 2;
                }
                if (delim_pos == std::string_view::npos) break;
                if (delim_pos > kMaxPendingStreamFrameBytes) {
                    out += failStreamError("frame_too_large",
                                           "stream frame exceeded maximum buffered size");
                    return out;
                }

                const std::string event_block{view.substr(0, delim_pos)};
                consume(delim_pos + delim_len);

                std::istringstream stream(event_block);
                std::string line;
                while (std::getline(stream, line)) {
                    if (line.ends_with('\r')) line.pop_back();
                    std::string_view line_sv = line;
                    if (startsWith(line_sv, "event:")) {
                        std::string_view v = line_sv.substr(6);
                        if (!v.empty() && v[0] == ' ') v.remove_prefix(1);
                        event_type = trim(v);
                    } else if (startsWith(line_sv, "data:")) {
                        std::string_view v = line_sv.substr(5);
                        if (!v.empty() && v[0] == ' ') v.remove_prefix(1);
                        if (!data_str.empty()) data_str += "\n";
                        data_str.append(v);
                    }
                }
            }

            if (data_str.empty()) continue;

            std::string text_delta;
            std::string reasoning_delta;
            std::string finish_reason;
            json tool_calls_delta = json::array();
            int out_tokens = 0;
            int in_tokens = 0;
            bool is_done = false;

            if (from_proto_ == "ollama") {
                // Every line is one object: `{"message":{"content":"..."},"done":false}`
                // per token, and a final `{"done":true,...}` carrying the counts.
                const json data = json::parse(data_str, nullptr, false);
                if (!data.is_discarded() && data.is_object()) {
                    if (data.contains("message") && data["message"].is_object()) {
                        const auto &m = data["message"];
                        text_delta = m.value("content", "");
                        reasoning_delta = m.value("thinking", "");
                        if (m.contains("tool_calls") && m["tool_calls"].is_array()) {
                            for (const auto &tc : m["tool_calls"]) {
                                if (!tc.is_object() || !tc.contains("function")) continue;
                                const auto &fn = tc["function"];
                                json call = json::object();
                                call["index"] = tool_index_++;
                                call["id"] = "call_" + hexId(8);
                                call["type"] = "function";
                                call["function"] = json::object();
                                call["function"]["name"] = sanitizeToolNameForShape(
                                    fn.value("name", ""), wireShapeOf(to_proto_));
                                call["function"]["arguments"] =
                                    fn.contains("arguments") && fn["arguments"].is_string()
                                        ? fn["arguments"].get<std::string>()
                                        : dumpJson(fn.value("arguments", json::object()));
                                tool_calls_delta.push_back(std::move(call));
                            }
                        }
                    }
                    if (data.value("done", false)) {
                        is_done = true;
                        finish_reason = data.value("done_reason", "") == "length" ? "length" : "stop";
                        if (!tool_calls_delta.empty()) finish_reason = "tool_calls";
                        in_tokens = static_cast<int>(data.value("prompt_eval_count", std::uint64_t{0}));
                        out_tokens = static_cast<int>(data.value("eval_count", std::uint64_t{0}));
                    }
                }
            } else if (from_proto_ == "bedrock") {
                // Converse stream events. The tool-use input arrives as a stream
                // of JSON *fragments* (not complete JSON), which is exactly what
                // OpenAI's tool_calls delta wants, so it is forwarded as-is.
                const json data = json::parse(data_str, nullptr, false);
                if (!data.is_discarded() && data.is_object()) {
                    if (event_type == "contentBlockStart") {
                        if (data.contains("start") && data["start"].is_object() &&
                            data["start"].contains("toolUse")) {
                            const auto &use = data["start"]["toolUse"];
                            tool_id_ = use.value("toolUseId", "call_" + hexId(8));
                            tool_name_ = sanitizeToolNameForShape(
                                use.value("name", ""), wireShapeOf(to_proto_));
                            json call = json::object();
                            call["index"] = tool_index_;
                            call["id"] = tool_id_;
                            call["type"] = "function";
                            call["function"] = json::object();
                            call["function"]["name"] = tool_name_;
                            call["function"]["arguments"] = "";
                            tool_calls_delta.push_back(std::move(call));
                        }
                    } else if (event_type == "contentBlockDelta" && data.contains("delta") &&
                               data["delta"].is_object()) {
                        const auto &delta = data["delta"];
                        if (delta.contains("text")) {
                            text_delta = delta.value("text", "");
                        } else if (delta.contains("reasoningContent") &&
                                   delta["reasoningContent"].is_object()) {
                            reasoning_delta = delta["reasoningContent"].value("text", "");
                        } else if (delta.contains("toolUse") && delta["toolUse"].is_object()) {
                            const std::string fragment = delta["toolUse"].value("input", "");
                            if (!fragment.empty()) {
                                json call = json::object();
                                call["index"] = tool_index_;
                                call["function"] = json::object();
                                call["function"]["arguments"] = fragment;
                                tool_calls_delta.push_back(std::move(call));
                            }
                        }
                    } else if (event_type == "contentBlockStop") {
                        ++tool_index_;
                    } else if (event_type == "messageStop") {
                        is_done = true;
                        const std::string stop = data.value("stopReason", "");
                        finish_reason = stop == "max_tokens" ? "length" : "stop";
                        if (stop == "tool_use") finish_reason = "tool_calls";
                    } else if (event_type == "metadata" && data.contains("usage") &&
                               data["usage"].is_object()) {
                        in_tokens = static_cast<int>(
                            data["usage"].value("inputTokens", std::uint64_t{0}));
                        out_tokens = static_cast<int>(
                            data["usage"].value("outputTokens", std::uint64_t{0}));
                    } else if (startsWith(event_type, "exception") ||
                               startsWith(event_type, "error")) {
                        is_done = true;
                        finish_reason = "stop";
                    }
                }
            } else if (from_proto_ == "openai_responses") {
                // Each output index identifies a Responses item; function call
                // ids identify the tool result in the next request. They are
                // different ids, and Chat must receive the latter.
                const json data = json::parse(data_str, nullptr, false);
                if (!data.is_discarded() && data.is_object()) {
                    const std::string type = data.value("type", event_type);
                    if (type == "response.created" && data.contains("response") && data["response"].is_object()) {
                        stream_id_ = data["response"].value("id", request_id_);
                    } else if (type == "response.output_text.delta") {
                        text_delta = data.value("delta", "");
                    } else if (type == "response.reasoning_summary_text.delta" || type == "response.reasoning_text.delta") {
                        reasoning_delta = data.value("delta", "");
                    } else if ((type == "response.output_item.added" || type == "response.output_item.done") &&
                               data.contains("item") && data["item"].is_object() && data["item"].value("type", "") == "function_call") {
                        appendResponseCall(tool_calls_delta, data.value("output_index", 0), data["item"], true);
                    } else if (type == "response.function_call_arguments.delta" || type == "response.function_call_arguments.done") {
                        json item = {{"id", data.value("item_id", "")},
                                     {"arguments", data.value(type == "response.function_call_arguments.delta" ? "delta" : "arguments", "")}};
                        appendResponseCall(tool_calls_delta, data.value("output_index", 0), item,
                                           type == "response.function_call_arguments.done");
                    } else if (type == "response.completed" || type == "response.done" || type == "response.incomplete" || type == "response.failed") {
                        is_done = true;
                        if (data.contains("response") && data["response"].is_object()) {
                            const auto &response = data["response"];
                            if (response.contains("usage") && response["usage"].is_object()) {
                                response_usage_ = response["usage"];
                                in_tokens = response_usage_.value("input_tokens", 0);
                                out_tokens = response_usage_.value("output_tokens", 0);
                            }
                            // Some relays only populate tools in the final
                            // snapshot. Emit the missing suffix, never duplicate
                            // arguments already delivered in delta events.
                            if (response.contains("output") && response["output"].is_array()) {
                                int index = 0;
                                for (const auto &item : response["output"]) {
                                    if (item.is_object() && item.value("type", "") == "function_call") {
                                        appendResponseCall(tool_calls_delta, index, item, true);
                                    }
                                    ++index;
                                }
                            }
                            if (response.contains("error") && response["error"].is_object()) response_error_ = response["error"];
                            const auto details = response.value("incomplete_details", json::object());
                            if (type == "response.incomplete" || response.value("status", "") == "incomplete") {
                                finish_reason = details.is_object() && details.value("reason", "") == "content_filter" ? "content_filter" : "length";
                            }
                        }
                        if (type == "response.failed" && response_error_.is_null()) response_error_ = data;
                        if (finish_reason.empty()) finish_reason = incoming_response_calls_.empty() ? "stop" : "tool_calls";
                    } else if (type == "error") {
                        is_done = true;
                        response_error_ = data.contains("error") ? data["error"] : data;
                    }
                }
            } else if (from_proto_ == "openai") {
                if (trim(data_str) == "[DONE]") {
                    is_done = true;
                } else {
                    json data = json::parse(data_str, nullptr, false);
                    if (!data.is_discarded() && data.is_object()) {
                        if (data.contains("error") && data["error"].is_object()) {
                            response_error_ = data["error"];
                            is_done = true;
                        }
                        if (data.contains("choices") && data["choices"].is_array() && !data["choices"].empty()) {
                            const auto &choice = data["choices"][0];
                            if (choice.contains("delta") && choice["delta"].is_object()) {
                                if (choice["delta"].contains("content") && choice["delta"]["content"].is_string()) {
                                    text_delta = choice["delta"]["content"].get<std::string>();
                                }
                                if (choice["delta"].contains("tool_calls") && choice["delta"]["tool_calls"].is_array()) {
                                    tool_calls_delta = choice["delta"]["tool_calls"];
                                }
                                // Reasoning models name this field either way.
                                for (const char *field : {"reasoning_content", "reasoning"}) {
                                    if (choice["delta"].contains(field) &&
                                        choice["delta"][field].is_string()) {
                                        reasoning_delta += choice["delta"][field].get<std::string>();
                                    }
                                }
                            }
                            if (choice.contains("finish_reason") && choice["finish_reason"].is_string()) {
                                finish_reason = choice["finish_reason"].get<std::string>();
                                // Responses completion contains the full usage,
                                // which Chat may send in a separate trailing
                                // chunk before [DONE]. Keep reading that tail.
                                is_done = to_proto_ != "openai_responses";
                            }
                        }
                        if (data.contains("usage") && data["usage"].is_object()) {
                            in_tokens = data["usage"].value("prompt_tokens", 0);
                            out_tokens = data["usage"].value("completion_tokens", 0);
                            response_usage_ = chatUsageToResponse(data["usage"]);
                        }
                    }
                }
            } else if (from_proto_ == "anthropic") {
                json data = json::parse(data_str, nullptr, false);
                if (!data.is_discarded() && data.is_object()) {
                    if (event_type == "message_start" && data.contains("message")) {
                        stream_id_ = data["message"].value("id", request_id_);
                        if (data["message"].contains("usage") && data["message"]["usage"].is_object()) {
                            in_tokens = data["message"]["usage"].value("input_tokens", 0);
                        }
                    } else if (event_type == "content_block_delta" && data.contains("delta")) {
                        const std::string delta_type = data["delta"].value("type", "");
                        if (delta_type == "text_delta" && data["delta"].contains("text")) {
                            text_delta = data["delta"]["text"].get<std::string>();
                        } else if (delta_type == "thinking_delta" && data["delta"].contains("thinking")) {
                            reasoning_delta += data["delta"]["thinking"].get<std::string>();
                        }
                    } else if (event_type == "message_delta" && data.contains("delta")) {
                        std::string stop = data["delta"].value("stop_reason", "stop");
                        finish_reason = (stop == "max_tokens") ? "length" : "stop";
                        if (data.contains("usage") && data["usage"].is_object()) {
                            out_tokens = data["usage"].value("output_tokens", 0);
                        }
                    } else if (event_type == "message_stop") {
                        is_done = true;
                    }
                }
            } else if (from_proto_ == "gemini") {
                json data = json::parse(data_str, nullptr, false);
                if (!data.is_discarded() && data.is_object()) {
                    if (data.contains("error") && data["error"].is_object()) {
                        response_error_ = data["error"];
                        is_done = true;
                    }
                    if (data.contains("candidates") && data["candidates"].is_array() && !data["candidates"].empty()) {
                        const auto &cand = data["candidates"][0];
                        if (cand.contains("content") && cand["content"].contains("parts")) {
                            for (const auto &p : cand["content"]["parts"]) {
                                // A functionCall carries no text; dropping it here
                                // left the client with an empty stream and no
                                // tool call to act on.
                                if (p.contains("functionCall") && p["functionCall"].is_object()) {
                                    const auto &fc = p["functionCall"];
                                    json call = json::object();
                                    call["index"] = tool_index_++;
                                    const std::string call_id = readFunctionCallId(fc);
                                    call["id"] = call_id;
                                    call["type"] = "function";
                                    call["function"] = {{"name", sanitizeToolNameForShape(
                                                            readNonEmptyString(fc, "name"), wireShapeOf(to_proto_))},
                                                       {"arguments", fc.contains("args") ? dumpJson(fc["args"]) : "{}"}};
                                    const std::string sig = extractGeminiThoughtSignature(p, fc);
                                    if (!sig.empty()) {
                                        call["extra_content"] = {{"google", {{"thought_signature", sig}}}};
                                        detail::rememberThoughtSignature(call_id, sig);
                                    }
                                    tool_calls_delta.push_back(std::move(call));
                                    continue;
                                }
                                if (!p.contains("text")) {
                                    continue;
                                }
                                if (p.value("thought", false)) {
                                    reasoning_delta += p["text"].get<std::string>();
                                } else {
                                    text_delta += p["text"].get<std::string>();
                                }
                            }
                        }
                        if (cand.contains("finishReason") && cand["finishReason"].is_string()) {
                            std::string fr = cand["finishReason"].get<std::string>();
                            if (fr == "MAX_TOKENS") {
                                finish_reason = "length";
                            } else if (fr == "SAFETY" || fr == "RECITATION" ||
                                       fr == "BLOCKLIST" || fr == "PROHIBITED_CONTENT" ||
                                       fr == "SPII") {
                                finish_reason = "content_filter";
                            } else {
                                finish_reason = (tool_index_ > 0) ? "tool_calls" : "stop";
                            }
                            is_done = true;
                        }
                    }
                    if (data.contains("usageMetadata") && data["usageMetadata"].is_object()) {
                        in_tokens = data["usageMetadata"].value("promptTokenCount", 0);
                        out_tokens = data["usageMetadata"].value("candidatesTokenCount", 0);
                    }
                }
            }

            if (in_tokens > 0) input_tokens_ = in_tokens;
            if (out_tokens > 0) output_tokens_ = out_tokens;
            if (!finish_reason.empty()) pending_finish_reason_ = finish_reason;
            if (!response_error_.is_null() && to_proto_ != "openai_responses") {
                const json error = {{"error", response_error_}};
                out += (to_proto_ == "anthropic" ? "event: error\ndata: " : "data: ") + dumpJson(error) + "\n\n";
                finished_ = true;
                continue;
            }
            if (to_proto_ == "openai") {
                if (!sent_role_) {
                    sent_role_ = true;
                    json chunk_obj = json::object();
                    chunk_obj["id"] = "chatcmpl-" + (stream_id_.empty() ? request_id_ : stream_id_);
                    chunk_obj["object"] = "chat.completion.chunk";
                    chunk_obj["created"] = static_cast<long long>(nowUnix());
                    chunk_obj["model"] = model_;
                    chunk_obj["choices"] = json::array({
                        {
                            {"index", 0},
                            {"delta", {{"role", "assistant"}, {"content", ""}}},
                            {"finish_reason", nullptr}
                        }
                    });
                    out += "data: " + dumpJson(chunk_obj) + "\n\n";
                }
                if (!reasoning_delta.empty()) {
                    json chunk_obj = json::object();
                    chunk_obj["id"] = "chatcmpl-" + (stream_id_.empty() ? request_id_ : stream_id_);
                    chunk_obj["object"] = "chat.completion.chunk";
                    chunk_obj["created"] = static_cast<long long>(nowUnix());
                    chunk_obj["model"] = model_;
                    chunk_obj["choices"] = json::array({
                        {
                            {"index", 0},
                            {"delta", {{"reasoning_content", reasoning_delta}}},
                            {"finish_reason", nullptr}
                        }
                    });
                    out += "data: " + dumpJson(chunk_obj) + "\n\n";
                }
                if (!text_delta.empty()) {
                    json chunk_obj = json::object();
                    chunk_obj["id"] = "chatcmpl-" + (stream_id_.empty() ? request_id_ : stream_id_);
                    chunk_obj["object"] = "chat.completion.chunk";
                    chunk_obj["created"] = static_cast<long long>(nowUnix());
                    chunk_obj["model"] = model_;
                    chunk_obj["choices"] = json::array({
                        {
                            {"index", 0},
                            {"delta", {{"content", text_delta}}},
                            {"finish_reason", nullptr}
                        }
                    });
                    out += "data: " + dumpJson(chunk_obj) + "\n\n";
                }
                if (!tool_calls_delta.empty()) {
                    json chunk_obj = json::object();
                    chunk_obj["id"] = "chatcmpl-" + (stream_id_.empty() ? request_id_ : stream_id_);
                    chunk_obj["object"] = "chat.completion.chunk";
                    chunk_obj["created"] = static_cast<long long>(nowUnix());
                    chunk_obj["model"] = model_;
                    chunk_obj["choices"] = json::array({
                        {
                            {"index", 0},
                            {"delta", {{"tool_calls", tool_calls_delta}}},
                            {"finish_reason", nullptr}
                        }
                    });
                    out += "data: " + dumpJson(chunk_obj) + "\n\n";
                }
                if (!finish_reason.empty()) {
                    json chunk_obj = json::object();
                    chunk_obj["id"] = "chatcmpl-" + (stream_id_.empty() ? request_id_ : stream_id_);
                    chunk_obj["object"] = "chat.completion.chunk";
                    chunk_obj["created"] = static_cast<long long>(nowUnix());
                    chunk_obj["model"] = model_;
                    chunk_obj["choices"] = json::array({
                        {
                            {"index", 0},
                            {"delta", json::object()},
                            {"finish_reason", finish_reason}
                        }
                    });
                    out += "data: " + dumpJson(chunk_obj) + "\n\n";
                }
                if (is_done) {
                    if (from_proto_ == "openai_responses" && !response_usage_.empty()) {
                        json usage = {{"id", "chatcmpl-" + (stream_id_.empty() ? request_id_ : stream_id_)},
                                      {"object", "chat.completion.chunk"}, {"created", static_cast<long long>(nowUnix())},
                                      {"model", model_}, {"choices", json::array()},
                                      {"usage", responseUsageToChat(response_usage_)}};
                        out += "data: " + dumpJson(usage) + "\n\n";
                    }
                    out += "data: [DONE]\n\n";
                    finished_ = true;
                }
            } else if (to_proto_ == "anthropic") {
                if (!sent_anthropic_start_) {
                    sent_anthropic_start_ = true;
                    json msg_start = {
                        {"type", "message_start"},
                        {"message",
                         {
                             {"id", "msg_" + (stream_id_.empty() ? request_id_ : stream_id_)},
                             {"type", "message"},
                             {"role", "assistant"},
                             {"content", json::array()},
                             {"model", model_},
                             {"stop_reason", nullptr},
                             {"stop_sequence", nullptr},
                             {"usage", {{"input_tokens", in_tokens}, {"output_tokens", 1}}},
                         }},
                    };
                    out += "event: message_start\ndata: " + dumpJson(msg_start) + "\n\n";
                }
                // Blocks are opened lazily and closed in order, because a
                // reasoning delta and a text delta can arrive in either order
                // and Anthropic wants the thinking block before the text block.
                // Each transition emits a real content_block_stop for the old
                // index and a content_block_start for the new one; a client that
                // tracks block indices sees a well-formed sequence instead of
                // deltas addressed to a block it never saw opened.
                const auto close_block = [&out, this] {
                    json block_stop = {{"type", "content_block_stop"},
                                       {"index", anthropic_index_}};
                    out += "event: content_block_stop\ndata: " + dumpJson(block_stop) + "\n\n";
                    ++anthropic_index_;
                    anthropic_block_open_ = false;
                    anthropic_block_is_thinking_ = false;
                };
                const auto open_block = [&out, this](const char *type) {
                    json block_start = json::object();
                    block_start["type"] = "content_block_start";
                    block_start["index"] = anthropic_index_;
                    if (std::string_view{type} == "thinking") {
                        block_start["content_block"] = {{"type", "thinking"}, {"thinking", ""}};
                        anthropic_block_is_thinking_ = true;
                    } else {
                        block_start["content_block"] = {{"type", "text"}, {"text", ""}};
                        anthropic_block_is_thinking_ = false;
                    }
                    out += "event: content_block_start\ndata: " + dumpJson(block_start) + "\n\n";
                    anthropic_block_open_ = true;
                    anthropic_any_block_ = true;
                };
                if (!reasoning_delta.empty()) {
                    if (anthropic_block_open_ && !anthropic_block_is_thinking_) {
                        // Reasoning that arrives after text starts still gets its
                        // own block: dropping it would silently discard content
                        // the client asked to be able to read.
                        close_block();
                    }
                    if (!anthropic_block_open_) {
                        open_block("thinking");
                    }
                    json block_delta = {
                        {"type", "content_block_delta"},
                        {"index", anthropic_index_},
                        {"delta", {{"type", "thinking_delta"}, {"thinking", reasoning_delta}}},
                    };
                    out += "event: content_block_delta\ndata: " + dumpJson(block_delta) + "\n\n";
                }
                if (!text_delta.empty()) {
                    if (anthropic_block_open_ && anthropic_block_is_thinking_) {
                        close_block();
                    }
                    if (!anthropic_block_open_) {
                        open_block("text");
                    }
                    json block_delta = {
                        {"type", "content_block_delta"},
                        {"index", anthropic_index_},
                        {"delta", {{"type", "text_delta"}, {"text", text_delta}}},
                    };
                    out += "event: content_block_delta\ndata: " + dumpJson(block_delta) + "\n\n";
                }
                if (is_done || !finish_reason.empty()) {
                    if (!anthropic_any_block_) {
                        // An answer with no content at all still owes the client
                        // the block shape it was promised when message_start
                        // went out.
                        open_block("text");
                    }
                    if (anthropic_block_open_) {
                        close_block();
                    }
                    std::string stop = (finish_reason == "length") ? "max_tokens" : "end_turn";
                    json msg_delta = {
                        {"type", "message_delta"},
                        {"delta", {{"stop_reason", stop}, {"stop_sequence", nullptr}}},
                        {"usage", {{"output_tokens", out_tokens}}},
                    };
                    out += "event: message_delta\ndata: " + dumpJson(msg_delta) + "\n\n";
                    json msg_stop = {{"type", "message_stop"}};
                    out += "event: message_stop\ndata: " + dumpJson(msg_stop) + "\n\n";
                    finished_ = true;
                }
            } else if (to_proto_ == "openai_responses") {
                startResponse(out);
                if (!reasoning_delta.empty()) {
                    const int index = ensureResponseTextItem(out, true);
                    auto &item = responses_output_[index];
                    item["summary"][0]["text"] = item["summary"][0]["text"].get<std::string>() + reasoning_delta;
                    emitResponseEvent(out, "response.reasoning_summary_text.delta",
                                      {{"item_id", item["id"]}, {"output_index", index}, {"summary_index", 0}, {"delta", reasoning_delta}});
                }
                if (!text_delta.empty()) {
                    const int index = ensureResponseTextItem(out, false);
                    auto &item = responses_output_[index];
                    item["content"][0]["text"] = item["content"][0]["text"].get<std::string>() + text_delta;
                    emitResponseEvent(out, "response.output_text.delta",
                                      {{"item_id", item["id"]}, {"output_index", index}, {"content_index", 0},
                                       {"delta", text_delta}, {"logprobs", json::array()}});
                }
                for (const auto &call : tool_calls_delta) appendChatCall(out, call);
                if (is_done) out += completeResponse();
            } else if (to_proto_ == "gemini") {
                json parts = json::array();
                if (!text_delta.empty()) parts.push_back({{"text", text_delta}});
                for (const auto &call : tool_calls_delta) {
                    if (!call.contains("function")) continue;
                    const auto &fn = call["function"];
                    json args = fn.contains("arguments") && fn["arguments"].is_string()
                                    ? json::parse(fn["arguments"].get<std::string>(), nullptr, false)
                                    : json::object();
                    json call_part = json::object();
                    call_part["name"] = sanitizeToolNameForShape(
                        fn.value("name", ""), WireShape::Gemini);
                    call_part["args"] = args.is_object() ? args : json::object();
                    json part = {{"functionCall", std::move(call_part)}};
                    const std::string sig = extractChatThoughtSignature(call);
                    if (!sig.empty()) {
                        part["thoughtSignature"] = sig;
                    }
                    parts.push_back(std::move(part));
                }
                if (!parts.empty()) {
                    json gem = {
                        {"candidates", json::array({
                            {
                                {"content", {{"parts", std::move(parts)}, {"role", "model"}}},
                                {"index", 0}
                            }
                        })}
                    };
                    out += "data: " + dumpJson(gem) + "\n\n";
                }
                if (is_done || !finish_reason.empty()) {
                    std::string fr = (finish_reason == "length") ? "MAX_TOKENS" : "STOP";
                    json gem = {
                        {"candidates", json::array({
                            {
                                {"content", {{"parts", json::array({ {{"text", ""}} })}, {"role", "model"}}},
                                {"finishReason", fr},
                                {"index", 0}
                            }
                        })}
                    };
                    out += "data: " + dumpJson(gem) + "\n\n";
                    finished_ = true;
                }
            }
        }
        if (!finished_ && error_.empty() &&
            pending().size() > kMaxPendingStreamFrameBytes) {
            out += failStreamError("frame_too_large",
                                   "stream frame exceeded maximum buffered size");
        }
        return out;
    }

    std::string finish() {
        if (from_proto_ == to_proto_ || finished_ || !error_.empty() ||
            bedrock_broken_ || frame_overflow_) {
            return {};
        }
        if (to_proto_ == "openai_responses") return completeResponse();
        if (!finished_) {
            finished_ = true;
            if (to_proto_ == "openai") {
                return "data: [DONE]\n\n";
            } else if (to_proto_ == "anthropic") {
                // The same block bookkeeping the streaming branch uses, so a
                // stream cut short between chunks still closes the index it had
                // actually opened rather than a hard-coded zero.
                std::string out;
                if (!anthropic_any_block_) {
                    out += "event: content_block_start\ndata: {\"type\":\"content_block_start\","
                           "\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n";
                } else if (!anthropic_block_open_) {
                    // Everything already closed; nothing left to terminate.
                    return out;
                }
                out += std::format(
                    "event: content_block_stop\ndata: {{\"type\":\"content_block_stop\","
                    "\"index\":{}}}\n\n",
                    anthropic_index_);
                out += "event: message_delta\ndata: {\"type\":\"message_delta\",\"delta\":{"
                       "\"stop_reason\":\"end_turn\",\"stop_sequence\":null}}\n\n"
                       "event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n";
                return out;
            } else if (to_proto_ == "gemini") {
                return "data: {\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"\"}],\"role\":\"model\"},\"finishReason\":\"STOP\",\"index\":0}]}\n\n";
            }
        }
        return {};
    }

    std::string error() const { return error_; }

private:
    enum class BedrockFrame { Ok, NeedMore, TooLarge, Corrupt };

    std::string failStreamError(std::string_view code, std::string_view message) {
        error_ = std::string{code};
        frame_overflow_ = (code == "frame_too_large");
        bedrock_broken_ = (code == "corrupt_bedrock_frame");
        buffer_.clear();
        read_offset_ = 0;
        json err = {{"message", std::string{message}},
                    {"type", "stream_error"},
                    {"code", std::string{code}}};
        if (to_proto_ == "openai_responses") {
            response_error_ = std::move(err);
            return completeResponse();
        }
        const json wrapped = {{"error", std::move(err)}};
        finished_ = true;
        if (to_proto_ == "anthropic") {
            return "event: error\ndata: " + dumpJson(wrapped) + "\n\n";
        }
        if (to_proto_ == "gemini") {
            return "data: " + dumpJson(wrapped) + "\n\n";
        }
        return "data: " + dumpJson(wrapped) + "\n\ndata: [DONE]\n\n";
    }

    struct IncomingResponseCall {
        int index = -1;
        std::string id;
        std::string name;
        std::string arguments;
    };

    void appendResponseCall(json &deltas, int output_index, const json &item, bool snapshot) {
        auto &call = incoming_response_calls_[output_index];
        json delta = json::object();
        json fn = json::object();
        if (call.index < 0) {
            call.index = tool_index_++;
            call.id = item.value("call_id", item.value("id", "call_" + hexId(8)));
            call.name = sanitizeToolNameForShape(
                item.value("name", ""), wireShapeOf(to_proto_));
            delta["id"] = call.id;
            delta["type"] = "function";
            fn["name"] = call.name;
        }
        const std::string arguments = item.value("arguments", "");
        // added/done/completed carry full arguments; delta carries only the
        // next fragment. Comparing a snapshot to the accumulated prefix keeps
        // the done event from appending the whole JSON a second time.
        std::string fragment = arguments;
        if (snapshot) {
            fragment = arguments.starts_with(call.arguments) ? arguments.substr(call.arguments.size()) : std::string{};
        }
        if (!fragment.empty()) {
            call.arguments += fragment;
            fn["arguments"] = fragment;
        } else if (delta.contains("id")) {
            fn["arguments"] = "";
        }
        if (fn.empty()) return;
        delta["index"] = call.index;
        delta["function"] = std::move(fn);
        deltas.push_back(std::move(delta));
    }

    void emitResponseEvent(std::string &out, const char *type, json event) {
        event["type"] = type;
        event["sequence_number"] = response_sequence_++;
        out += std::string{"event: "} + type + "\ndata: " + dumpJson(event) + "\n\n";
    }

    json responseSnapshot(std::string_view status) const {
        json usage = response_usage_;
        if (usage.empty()) {
            usage = {{"input_tokens", input_tokens_}, {"output_tokens", output_tokens_},
                     {"total_tokens", input_tokens_ + output_tokens_}};
        }
        json response = {{"id", "resp_" + request_id_}, {"object", "response"},
                         {"created_at", response_created_}, {"status", std::string{status}}, {"model", model_},
                         {"output", responses_output_}, {"error", response_error_},
                         {"incomplete_details", nullptr}, {"usage", std::move(usage)}};
        if (status == "incomplete") {
            response["incomplete_details"] = {{"reason", pending_finish_reason_ == "content_filter" ? "content_filter" : "max_output_tokens"}};
        }
        return response;
    }

    void startResponse(std::string &out) {
        if (sent_responses_start_) return;
        sent_responses_start_ = true;
        emitResponseEvent(out, "response.created", {{"response", responseSnapshot("in_progress")}});
        emitResponseEvent(out, "response.in_progress", {{"response", responseSnapshot("in_progress")}});
    }

    int ensureResponseTextItem(std::string &out, bool reasoning) {
        int &index = reasoning ? responses_reasoning_index_ : responses_message_index_;
        if (index >= 0) return index;
        index = static_cast<int>(responses_output_.size());
        json item;
        if (reasoning) {
            item = {{"id", "rs_" + request_id_}, {"type", "reasoning"}, {"summary", json::array()}};
        } else {
            item = {{"id", "msg_" + request_id_}, {"type", "message"}, {"role", "assistant"},
                    {"status", "in_progress"}, {"content", json::array()}};
        }
        responses_output_.push_back(item);
        emitResponseEvent(out, "response.output_item.added", {{"output_index", index}, {"item", item}});
        if (reasoning) {
            json part = {{"type", "summary_text"}, {"text", ""}};
            responses_output_[index]["summary"].push_back(part);
            emitResponseEvent(out, "response.reasoning_summary_part.added",
                              {{"item_id", item["id"]}, {"output_index", index}, {"summary_index", 0}, {"part", part}});
        } else {
            json part = {{"type", "output_text"}, {"text", ""}, {"annotations", json::array()}, {"logprobs", json::array()}};
            responses_output_[index]["content"].push_back(part);
            emitResponseEvent(out, "response.content_part.added",
                              {{"item_id", item["id"]}, {"output_index", index}, {"content_index", 0}, {"part", part}});
        }
        return index;
    }

    void appendChatCall(std::string &out, const json &call) {
        if (!call.is_object() || !call.contains("function") || !call["function"].is_object()) return;
        const int chat_index = call.value("index", 0);
        const auto &fn = call["function"];
        auto found = responses_tool_indices_.find(chat_index);
        if (found == responses_tool_indices_.end()) {
            const int output_index = static_cast<int>(responses_output_.size());
            found = responses_tool_indices_.emplace(chat_index, output_index).first;
            std::string name = fn.contains("name") && fn["name"].is_string()
                                   ? fn["name"].get<std::string>()
                                   : std::string{};
            bool sanitized = false;
            if (!name.empty() && !isValidToolNameForShape(name, WireShape::Responses)) {
                name = sanitizeToolName(name);
                sanitized = true;
            }
            responses_tool_sanitized_[chat_index] = sanitized;
            json item = {{"id", "fc_" + request_id_ + "_" + std::to_string(chat_index)},
                         {"type", "function_call"}, {"status", "in_progress"},
                         {"call_id", call.contains("id") && call["id"].is_string() ? call["id"].get<std::string>() : "call_" + hexId(8)},
                         {"name", std::move(name)},
                         {"arguments", ""}};
            responses_output_.push_back(item);
            emitResponseEvent(out, "response.output_item.added", {{"output_index", output_index}, {"item", item}});
        } else {
            auto &item = responses_output_[found->second];
            if (call.contains("id") && call["id"].is_string()) item["call_id"] = call["id"];
            if (fn.contains("name") && fn["name"].is_string() && !responses_tool_sanitized_[chat_index]) {
                const std::string &piece = fn["name"].get_ref<const std::string &>();
                if (!piece.empty()) {
                    std::string current = item["name"].get<std::string>();
                    if (current.empty()) {
                        if (!isValidToolNameForShape(piece, WireShape::Responses)) {
                            current = sanitizeToolName(piece);
                            responses_tool_sanitized_[chat_index] = true;
                        } else {
                            current = piece;
                        }
                    } else if (!isValidToolNameForShape(piece, WireShape::Responses)) {
                        current += sanitizeToolNameFragment(piece, WireShape::Responses);
                        if (current.size() > 64) {
                            current.resize(64);
                        }
                    } else {
                        current += piece;
                    }
                    item["name"] = std::move(current);
                }
            }
        }
        auto &item = responses_output_[found->second];
        const std::string fragment = fn.contains("arguments") && fn["arguments"].is_string()
                                         ? fn["arguments"].get<std::string>() : std::string{};
        if (!fragment.empty()) {
            item["arguments"] = item["arguments"].get<std::string>() + fragment;
            emitResponseEvent(out, "response.function_call_arguments.delta",
                              {{"item_id", item["id"]}, {"output_index", found->second}, {"delta", fragment}});
        }
    }

    std::string completeResponse() {
        if (finished_) return {};
        std::string out;
        startResponse(out);
        const bool incomplete = pending_finish_reason_ == "length" || pending_finish_reason_ == "content_filter";
        const std::string status = !response_error_.is_null() ? "failed" : incomplete ? "incomplete" : "completed";
        for (std::size_t index = 0; index < responses_output_.size(); ++index) {
            auto &item = responses_output_[index];
            const std::string type = item.value("type", "");
            if (type == "message") {
                for (std::size_t content_index = 0; content_index < item["content"].size(); ++content_index) {
                    const auto &part = item["content"][content_index];
                    emitResponseEvent(out, "response.output_text.done",
                                      {{"item_id", item["id"]}, {"output_index", index}, {"content_index", content_index},
                                       {"text", part.value("text", "")}, {"logprobs", json::array()}});
                    emitResponseEvent(out, "response.content_part.done",
                                      {{"item_id", item["id"]}, {"output_index", index}, {"content_index", content_index}, {"part", part}});
                }
                item["status"] = incomplete || status == "failed" ? "incomplete" : "completed";
            } else if (type == "reasoning") {
                for (std::size_t summary_index = 0; summary_index < item["summary"].size(); ++summary_index) {
                    const auto &part = item["summary"][summary_index];
                    emitResponseEvent(out, "response.reasoning_summary_text.done",
                                      {{"item_id", item["id"]}, {"output_index", index}, {"summary_index", summary_index},
                                       {"text", part.value("text", "")}});
                    emitResponseEvent(out, "response.reasoning_summary_part.done",
                                      {{"item_id", item["id"]}, {"output_index", index}, {"summary_index", summary_index}, {"part", part}});
                }
            } else if (type == "function_call") {
                if (item["name"].get<std::string>().empty()) {
                    item["name"] = sanitizeToolName("");
                }
                emitResponseEvent(out, "response.function_call_arguments.done",
                                  {{"item_id", item["id"]}, {"output_index", index}, {"name", item["name"]}, {"arguments", item["arguments"]}});
                item["status"] = incomplete || status == "failed" ? "incomplete" : "completed";
            }
            emitResponseEvent(out, "response.output_item.done", {{"output_index", index}, {"item", item}});
        }
        const char *event = status == "failed" ? "response.failed" : incomplete ? "response.incomplete" : "response.completed";
        emitResponseEvent(out, event, {{"response", responseSnapshot(status)}});
        finished_ = true;
        return out;
    }

    // ── AWS event stream ─────────────────────────────────────────────────────
    //
    // Bedrock's streaming API is not SSE. Each message is
    //   [total_len:4][headers_len:4][prelude_crc:4][headers][payload][crc:4]
    // big-endian, with a CRC32 over the prelude and another over everything
    // before the trailing CRC. A frame whose checksums do not match is a
    // damaged stream, and guessing at its boundaries would turn framing
    // damage into plausible-looking model output.
    static std::uint32_t crc32Of(const char *data, std::size_t length) {
        static const std::array<std::uint32_t, 256> table = [] {
            std::array<std::uint32_t, 256> out{};
            for (std::uint32_t i = 0; i < 256; ++i) {
                std::uint32_t value = i;
                for (int bit = 0; bit < 8; ++bit) {
                    value = (value & 1) != 0 ? (0xEDB88320u ^ (value >> 1)) : (value >> 1);
                }
                out[i] = value;
            }
            return out;
        }();
        std::uint32_t crc = 0xFFFFFFFFu;
        for (std::size_t i = 0; i < length; ++i) {
            crc = table[(crc ^ static_cast<unsigned char>(data[i])) & 0xFFu] ^ (crc >> 8);
        }
        return crc ^ 0xFFFFFFFFu;
    }

    std::string_view pending() const {
        return std::string_view{buffer_}.substr(read_offset_);
    }

    void consume(std::size_t bytes) {
        read_offset_ += bytes;
        if (read_offset_ >= buffer_.size()) {
            buffer_.clear();
            read_offset_ = 0;
        } else if (read_offset_ >= kCompactionThresholdBytes &&
                   read_offset_ * 2 >= buffer_.size()) {
            buffer_.erase(0, read_offset_);
            read_offset_ = 0;
        }
    }

    static std::uint32_t readU32(std::string_view view, std::size_t at) {
        return (static_cast<std::uint32_t>(static_cast<unsigned char>(view[at])) << 24) |
               (static_cast<std::uint32_t>(static_cast<unsigned char>(view[at + 1])) << 16) |
               (static_cast<std::uint32_t>(static_cast<unsigned char>(view[at + 2])) << 8) |
               static_cast<std::uint32_t>(static_cast<unsigned char>(view[at + 3]));
    }

    // Consumes one frame cleanly, distinguishing incomplete bytes from
    // oversized or corrupt frames without re-synchronizing mid-garbage.
    BedrockFrame nextBedrockEvent(std::string &data_out, std::string &event_type_out) {
        const std::string_view view = pending();
        if (view.size() < 16) return BedrockFrame::NeedMore;
        const std::uint32_t total = readU32(view, 0);
        const std::uint32_t header_length = readU32(view, 4);
        if (total > kMaxPendingStreamFrameBytes) {
            bedrock_broken_ = true;
            return BedrockFrame::TooLarge;
        }
        if (total < 16 || header_length > total - 16) {
            bedrock_broken_ = true;
            return BedrockFrame::Corrupt;
        }
        if (view.size() < total) return BedrockFrame::NeedMore;
        if (readU32(view, 8) != crc32Of(view.data(), 8) ||
            readU32(view, total - 4) != crc32Of(view.data(), total - 4)) {
            bedrock_broken_ = true;
            return BedrockFrame::Corrupt;
        }

        const std::size_t headers_end = 12 + header_length;
        std::size_t at = 12;
        std::string message_type = "event";
        std::string event_type;
        while (at < headers_end) {
            const std::size_t name_length = static_cast<unsigned char>(view[at++]);
            if (at + name_length + 1 > headers_end) break;
            const std::string name{view.substr(at, name_length)};
            at += name_length;
            const unsigned char type = static_cast<unsigned char>(view[at++]);
            const auto read_string = [&]() -> std::string {
                if (at + 2 > headers_end) return {};
                const std::size_t length =
                    (static_cast<std::size_t>(static_cast<unsigned char>(view[at])) << 8) |
                    static_cast<unsigned char>(view[at + 1]);
                at += 2;
                if (at + length > headers_end) return {};
                std::string value{view.substr(at, length)};
                at += length;
                return value;
            };
            std::string value;
            switch (type) {
            case 0: value = "true"; break;
            case 1: value = "false"; break;
            case 2: at += 1; break;
            case 3: at += 2; break;
            case 4: at += 4; break;
            case 5: at += 8; break;
            case 6:
                if (at + 2 <= headers_end) {
                    const std::size_t length =
                        (static_cast<std::size_t>(static_cast<unsigned char>(view[at])) << 8) |
                        static_cast<unsigned char>(view[at + 1]);
                    at += 2 + length;
                }
                break;
            case 7: value = read_string(); break;
            case 8: at += 8; break;
            case 9: at += 16; break;
            default: at = headers_end; break;
            }
            if (name == ":message-type") message_type = value;
            else if (name == ":event-type") event_type = value;
            else if (name == ":exception-type") event_type = value;
        }

        const std::size_t payload_length = total - 4 - headers_end;
        data_out = std::string{view.substr(headers_end, payload_length)};
        event_type_out = message_type == "event" ? event_type : message_type + ":" + event_type;
        consume(total);
        return BedrockFrame::Ok;
    }

    std::string from_proto_;
    std::string to_proto_;
    std::string model_;
    std::string request_id_;
    std::string stream_id_;
    std::string buffer_;
    std::size_t read_offset_ = 0;
    bool finished_ = false;
    bool sent_role_ = false;
    bool sent_anthropic_start_ = false;
    bool sent_responses_start_ = false;
    const long long response_created_ = static_cast<long long>(nowUnix());
    int response_sequence_ = 0;
    int responses_message_index_ = -1;
    int responses_reasoning_index_ = -1;
    int input_tokens_ = 0;
    int output_tokens_ = 0;
    std::string pending_finish_reason_;
    json responses_output_ = json::array();
    json response_usage_ = json::object();
    json response_error_ = nullptr;
    std::map<int, int> responses_tool_indices_;
    std::map<int, bool> responses_tool_sanitized_;
    std::map<int, IncomingResponseCall> incoming_response_calls_;
    // Anthropic content-block bookkeeping: which index is open, whether it is
    // the thinking block, and whether any block was opened at all (an answer
    // with no content still has to be closed properly).
    int anthropic_index_ = 0;
    bool anthropic_block_open_ = false;
    bool anthropic_block_is_thinking_ = false;
    bool anthropic_any_block_ = false;
    // Bedrock/OpenAI tool-call bookkeeping. The index is what OpenAI clients use
    // to stitch streamed argument fragments onto the right call.
    int tool_index_ = 0;
    std::string tool_id_;
    std::string tool_name_;
    bool bedrock_broken_ = false;
    bool frame_overflow_ = false;
    std::string error_;
};

StreamProtocolAdapter::StreamProtocolAdapter(const ProviderConfig &provider,
                                             std::string model,
                                             std::string request_id)
    : impl_(std::make_unique<Impl>(provider.protocol, "openai", std::move(model), std::move(request_id))) {}

StreamProtocolAdapter::StreamProtocolAdapter(std::string from_protocol,
                                             std::string to_protocol,
                                             std::string model,
                                             std::string request_id)
    : impl_(std::make_unique<Impl>(std::move(from_protocol), std::move(to_protocol), std::move(model), std::move(request_id))) {}

StreamProtocolAdapter::~StreamProtocolAdapter() = default;

StreamProtocolAdapter::StreamProtocolAdapter(StreamProtocolAdapter &&) noexcept = default;
StreamProtocolAdapter &StreamProtocolAdapter::operator=(StreamProtocolAdapter &&) noexcept = default;

std::string StreamProtocolAdapter::feed(std::string_view chunk) {
    return impl_->feed(chunk);
}

std::string StreamProtocolAdapter::finish() {
    return impl_->finish();
}

std::string StreamProtocolAdapter::error() const {
    return impl_->error();
}

} // namespace gale
