// Shared protocol helpers: wire shape mapping, tool-name sanitization,
// thought-signature caching, stream usage tracking, and JSON schema adapters.

module;

module gale.core;

import std;
import nlohmann.json;

#include "lr_protocol_internal.h"

namespace gale {

namespace protocol_detail {

std::string contentAsText(const json &message) {
    if (!message.is_object() || !message.contains("content")) {
        return {};
    }
    const auto &content = message["content"];
    if (content.is_string()) {
        return content.get<std::string>();
    }
    if (content.is_array()) {
        std::string out;
        for (const auto &part : content) {
            if (part.is_object() && part.contains("text") && part["text"].is_string()) {
                out += part["text"].get<std::string>();
            }
        }
        return out;
    }
    return {};
}

// A data URL's media type and payload, for the protocols that want the bytes
// inline rather than as a URL.
bool splitDataUrl(std::string_view url, std::string &mime, std::string &base64) {
    if (!startsWith(url, "data:")) {
        return false;
    }
    const auto comma = url.find(";base64,");
    if (comma == std::string_view::npos) {
        return false;
    }
    mime = std::string{url.substr(5, comma - 5)};
    base64 = std::string{url.substr(comma + 8)};
    return true;
}

// Responses and Chat share concepts, but their messages, content parts and
// function definitions are different wire contracts. Keep these conversions
// together so a tool call and the next turn's result retain the same call id.
json responseContentToChat(const json &content) {
    if (!content.is_array()) return content;
    json parts = json::array();
    for (const auto &part : content) {
        if (!part.is_object()) continue;
        const std::string type = part.value("type", "");
        if (type == "input_text" || type == "output_text" || type == "text") {
            parts.push_back({{"type", "text"}, {"text", part.value("text", "")}});
        } else if (type == "input_image") {
            json image = {{"url", part.value("image_url", "")}};
            if (part.contains("detail")) image["detail"] = part["detail"];
            parts.push_back({{"type", "image_url"}, {"image_url", std::move(image)}});
        } else if (type == "input_file") {
            json file = json::object();
            for (const char *key : {"file_id", "file_data", "filename"}) {
                if (part.contains(key)) file[key] = part[key];
            }
            parts.push_back({{"type", "file"}, {"file", std::move(file)}});
        }
    }
    return parts;
}

json chatContentToResponse(const json &content, bool assistant) {
    if (!content.is_array()) return content;
    json parts = json::array();
    for (const auto &part : content) {
        if (!part.is_object()) continue;
        const std::string type = part.value("type", "");
        if (type == "text") {
            json converted = {{"type", assistant ? "output_text" : "input_text"}, {"text", part.value("text", "")}};
            if (assistant) converted["annotations"] = json::array();
            parts.push_back(std::move(converted));
        } else if (type == "image_url" && part.contains("image_url") &&
                   part["image_url"].is_object()) {
            const auto &image = part["image_url"];
            json converted = {{"type", "input_image"}, {"image_url", image.value("url", "")}};
            if (image.contains("detail")) converted["detail"] = image["detail"];
            parts.push_back(std::move(converted));
        } else if (type == "file" && part.contains("file") && part["file"].is_object()) {
            json converted = part["file"];
            converted["type"] = "input_file";
            parts.push_back(std::move(converted));
        }
    }
    return parts;
}

json responseUsageToChat(const json &usage) {
    if (!usage.is_object()) return json::object();
    const auto input = usage.value("input_tokens", std::uint64_t{0});
    const auto output = usage.value("output_tokens", std::uint64_t{0});
    json result = {{"prompt_tokens", input}, {"completion_tokens", output},
                   {"total_tokens", usage.value("total_tokens", input + output)}};
    if (usage.contains("input_tokens_details")) result["prompt_tokens_details"] = usage["input_tokens_details"];
    if (usage.contains("output_tokens_details")) result["completion_tokens_details"] = usage["output_tokens_details"];
    return result;
}

json chatUsageToResponse(const json &usage) {
    if (!usage.is_object()) return json::object();
    const auto input = usage.value("prompt_tokens", std::uint64_t{0});
    const auto output = usage.value("completion_tokens", std::uint64_t{0});
    json result = {{"input_tokens", input}, {"output_tokens", output},
                   {"total_tokens", usage.value("total_tokens", input + output)}};
    if (usage.contains("prompt_tokens_details")) result["input_tokens_details"] = usage["prompt_tokens_details"];
    if (usage.contains("completion_tokens_details")) result["output_tokens_details"] = usage["completion_tokens_details"];
    return result;
}

std::string readNonEmptyString(const json &obj, std::string_view key) {
    const auto it = obj.find(key);
    if (it != obj.end() && it->is_string()) {
        return it->get<std::string>();
    }
    return {};
}

std::string readFunctionCallId(const json &fc) {
    std::string id = readNonEmptyString(fc, "id");
    if (id.empty()) {
        id = "call_" + hexId(8);
    }
    return id;
}


std::string extractGeminiThoughtSignature(const json &part, const json &fc) {
    for (const char *key : {"thoughtSignature", "thought_signature"}) {
        std::string sig = readNonEmptyString(part, key);
        if (!sig.empty()) return sig;
        sig = readNonEmptyString(fc, key);
        if (!sig.empty()) return sig;
    }
    return {};
}

std::string extractChatThoughtSignature(const json &tc) {
    if (!tc.is_object()) return {};
    if (const auto extra = tc.find("extra_content"); extra != tc.end() && extra->is_object()) {
        if (const auto google = extra->find("google"); google != extra->end() && google->is_object()) {
            for (const char *key : {"thought_signature", "thoughtSignature"}) {
                const std::string sig = readNonEmptyString(*google, key);
                if (!sig.empty()) return sig;
            }
        }
    }
    for (const char *key : {"thoughtSignature", "thought_signature"}) {
        const std::string sig = readNonEmptyString(tc, key);
        if (!sig.empty()) return sig;
    }
    return {};
}

// Bounded FIFO+hash cache mapping Gemini `call_id`s to their returned
// `thoughtSignature`s across turns for downstream wire shapes (OpenAI
// Responses, Anthropic) that have no slot for Gemini per-call signatures.
class ThoughtSignatureStore {
    static constexpr std::size_t kCapacity = 4096;
    static constexpr std::size_t kMaxSignatureBytes = 65536;
    std::mutex mutex_;
    std::unordered_map<std::string, std::string> by_id_;
    std::deque<std::string> order_;

public:
    void remember(std::string_view call_id, std::string_view signature) {
        if (call_id.empty() || signature.empty() || signature.size() > kMaxSignatureBytes) return;
        std::scoped_lock lock{mutex_};
        std::string key{call_id};
        auto [it, inserted] = by_id_.emplace(key, std::string{signature});
        if (!inserted) {
            it->second = std::string{signature};
            return;
        }
        order_.push_back(std::move(key));
        while (order_.size() > kCapacity) {
            by_id_.erase(order_.front());
            order_.pop_front();
        }
    }

    std::string lookup(std::string_view call_id) {
        if (call_id.empty()) return {};
        std::scoped_lock lock{mutex_};
        const auto it = by_id_.find(std::string{call_id});
        if (it == by_id_.end()) return {};
        return it->second;
    }

    bool empty() {
        std::scoped_lock lock{mutex_};
        return by_id_.empty();
    }
};

ThoughtSignatureStore &thoughtSignatureStore() {
    static ThoughtSignatureStore store;
    return store;
}

bool isBaseToolChar(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-';
}

bool isAlphaOrUnderscore(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool isAllowedToolChar(unsigned char c, WireShape shape, bool is_first) {
    if (shape == WireShape::Gemini && is_first) {
        return isAlphaOrUnderscore(c);
    }
    if (isBaseToolChar(c)) {
        return true;
    }
    if (c == '.' && (shape == WireShape::Responses || shape == WireShape::OpenAi ||
                     shape == WireShape::Ollama || shape == WireShape::Gemini)) {
        return true;
    }
    return c == ':' && shape == WireShape::Gemini;
}

bool isValidToolNameForShape(std::string_view name, WireShape shape) {
    if (name.empty()) {
        return false;
    }
    const std::size_t limit = shape == WireShape::Anthropic
                                  ? 128
                                  : ((shape == WireShape::Gemini || shape == WireShape::Bedrock) ? 64 : 0);
    if (limit > 0 && name.size() > limit) {
        return false;
    }
    for (std::size_t i = 0; i < name.size(); ++i) {
        if (!isAllowedToolChar(static_cast<unsigned char>(name[i]), shape, i == 0)) {
            return false;
        }
    }
    return true;
}

// Rewrites a malformed or incompatible tool name into a deterministic
// identifier matching `^[a-zA-Z_][a-zA-Z0-9_-]{0,63}$`, which is accepted by
// OpenAI Responses, OpenAI Chat, Anthropic, Gemini, and Bedrock.
std::string sanitizeToolName(std::string_view raw) {
    std::string clean;
    clean.reserve(std::min<std::size_t>(raw.size(), 64));
    for (unsigned char c : raw) {
        if (isBaseToolChar(c)) {
            clean.push_back(static_cast<char>(c));
        } else if (!clean.empty() && clean.back() != '_') {
            clean.push_back('_');
        }
    }
    while (!clean.empty() && clean.back() == '_') {
        clean.pop_back();
    }
    if (clean.empty()) {
        clean = "tool";
    }
    if (!isAlphaOrUnderscore(static_cast<unsigned char>(clean.front()))) {
        clean.insert(0, "t_");
    }
    std::uint32_t hash = 2166136261u;
    for (unsigned char c : raw) {
        hash ^= c;
        hash *= 16777619u;
    }
    constexpr std::size_t kMaxLen = 64;
    constexpr std::size_t kSuffixLen = 9; // "_" + 8 lowercase hex digits
    if (clean.size() > kMaxLen - kSuffixLen) {
        clean.resize(kMaxLen - kSuffixLen);
        while (!clean.empty() && clean.back() == '_') {
            clean.pop_back();
        }
        if (clean.empty()) {
            clean = "tool";
        }
    }
    return std::format("{}_{:08x}", clean, hash);
}

std::string sanitizeToolNameForShape(std::string_view name, WireShape shape) {
    if (isValidToolNameForShape(name, shape)) {
        return std::string{name};
    }
    return sanitizeToolName(name);
}

std::string sanitizeToolNameFragment(std::string_view piece, WireShape shape) {
    std::string out;
    out.reserve(piece.size());
    for (unsigned char c : piece) {
        out.push_back(isAllowedToolChar(c, shape, false) ? static_cast<char>(c) : '_');
    }
    return out;
}

void sanitizeToolNameField(json &obj, std::string_view key, WireShape shape, bool &changed) {
    const auto it = obj.find(key);
    if (it != obj.end() && it->is_string()) {
        const std::string &current = it->get_ref<const std::string &>();
        if (!isValidToolNameForShape(current, shape)) {
            *it = sanitizeToolName(current);
            changed = true;
        }
    }
}

void sanitizeResponsesToolList(json &tools, WireShape shape, bool &changed) {
    if (!tools.is_array()) {
        return;
    }
    for (auto &tool : tools) {
        if (!tool.is_object()) {
            continue;
        }
        const std::string type = tool.value("type", "");
        if (type == "function" || type == "custom" || type == "namespace") {
            sanitizeToolNameField(tool, "name", shape, changed);
            if (type == "namespace" && tool.contains("tools")) {
                sanitizeResponsesToolList(tool["tools"], shape, changed);
            }
        }
    }
}

bool sanitizeRequestJsonToolNames(json &root, WireShape shape) {
    if (!root.is_object()) {
        return false;
    }
    bool changed = false;
    switch (shape) {
    case WireShape::Responses: {
        if (root.contains("tools")) {
            sanitizeResponsesToolList(root["tools"], shape, changed);
        }
        if (root.contains("tool_choice") && root["tool_choice"].is_object()) {
            auto &choice = root["tool_choice"];
            const std::string type = choice.value("type", "");
            if (type == "function" || type == "custom") {
                sanitizeToolNameField(choice, "name", shape, changed);
            }
        }
        if (root.contains("input") && root["input"].is_array()) {
            for (auto &item : root["input"]) {
                if (!item.is_object()) {
                    continue;
                }
                const std::string type = item.value("type", "");
                if (type == "function_call" || type == "custom_tool_call" ||
                    type == "function_call_output" || type == "custom_tool_call_output") {
                    sanitizeToolNameField(item, "name", shape, changed);
                } else if (type == "tool_search_output" || type == "additional_tools") {
                    if (item.contains("tools")) {
                        sanitizeResponsesToolList(item["tools"], shape, changed);
                    }
                }
            }
        }
        break;
    }
    case WireShape::OpenAi:
    case WireShape::Ollama: {
        if (root.contains("messages") && root["messages"].is_array()) {
            for (auto &msg : root["messages"]) {
                if (!msg.is_object()) {
                    continue;
                }
                const std::string role = msg.value("role", "");
                if (role == "tool" || role == "function") {
                    sanitizeToolNameField(msg, "name", shape, changed);
                }
                if (msg.contains("tool_calls") && msg["tool_calls"].is_array()) {
                    for (auto &tc : msg["tool_calls"]) {
                        if (tc.is_object() && tc.contains("function") && tc["function"].is_object()) {
                            sanitizeToolNameField(tc["function"], "name", shape, changed);
                        }
                    }
                }
            }
        }
        if (root.contains("tools") && root["tools"].is_array()) {
            for (auto &tool : root["tools"]) {
                if (tool.is_object() && tool.value("type", "") == "function" &&
                    tool.contains("function") && tool["function"].is_object()) {
                    sanitizeToolNameField(tool["function"], "name", shape, changed);
                }
            }
        }
        if (root.contains("tool_choice") && root["tool_choice"].is_object()) {
            auto &choice = root["tool_choice"];
            if (choice.value("type", "") == "function" &&
                choice.contains("function") && choice["function"].is_object()) {
                sanitizeToolNameField(choice["function"], "name", shape, changed);
            }
        }
        break;
    }
    case WireShape::Anthropic: {
        if (root.contains("messages") && root["messages"].is_array()) {
            for (auto &msg : root["messages"]) {
                if (!msg.is_object() || !msg.contains("content") || !msg["content"].is_array()) {
                    continue;
                }
                for (auto &block : msg["content"]) {
                    if (block.is_object() && block.value("type", "") == "tool_use") {
                        sanitizeToolNameField(block, "name", shape, changed);
                    }
                }
            }
        }
        if (root.contains("tools") && root["tools"].is_array()) {
            for (auto &tool : root["tools"]) {
                if (!tool.is_object()) {
                    continue;
                }
                const std::string type = tool.value("type", "");
                if (type.empty() || type == "custom") {
                    sanitizeToolNameField(tool, "name", shape, changed);
                }
            }
        }
        if (root.contains("tool_choice") && root["tool_choice"].is_object()) {
            auto &choice = root["tool_choice"];
            if (choice.value("type", "") == "tool") {
                sanitizeToolNameField(choice, "name", shape, changed);
            }
        }
        break;
    }
    case WireShape::Gemini: {
        if (root.contains("contents") && root["contents"].is_array()) {
            for (auto &content : root["contents"]) {
                if (!content.is_object() || !content.contains("parts") ||
                    !content["parts"].is_array()) {
                    continue;
                }
                for (auto &part : content["parts"]) {
                    if (!part.is_object()) {
                        continue;
                    }
                    for (const char *key : {"functionCall", "functionResponse"}) {
                        if (part.contains(key) && part[key].is_object()) {
                            sanitizeToolNameField(part[key], "name", shape, changed);
                        }
                    }
                }
            }
        }
        if (root.contains("tools") && root["tools"].is_array()) {
            for (auto &tool : root["tools"]) {
                if (tool.is_object() && tool.contains("functionDeclarations") &&
                    tool["functionDeclarations"].is_array()) {
                    for (auto &decl : tool["functionDeclarations"]) {
                        if (decl.is_object()) {
                            sanitizeToolNameField(decl, "name", shape, changed);
                        }
                    }
                }
            }
        }
        break;
    }
    case WireShape::Bedrock: {
        if (root.contains("messages") && root["messages"].is_array()) {
            for (auto &msg : root["messages"]) {
                if (!msg.is_object() || !msg.contains("content") || !msg["content"].is_array()) {
                    continue;
                }
                for (auto &block : msg["content"]) {
                    if (block.is_object() && block.contains("toolUse") &&
                        block["toolUse"].is_object()) {
                        sanitizeToolNameField(block["toolUse"], "name", shape, changed);
                    }
                }
            }
        }
        if (root.contains("toolConfig") && root["toolConfig"].is_object() &&
            root["toolConfig"].contains("tools") && root["toolConfig"]["tools"].is_array()) {
            for (auto &tool : root["toolConfig"]["tools"]) {
                if (tool.is_object() && tool.contains("toolSpec") &&
                    tool["toolSpec"].is_object()) {
                    sanitizeToolNameField(tool["toolSpec"], "name", shape, changed);
                }
            }
        }
        break;
    }
    }
    return changed;
}

json responseFunctionToChat(const json &item) {
    std::string call_id = readNonEmptyString(item, "call_id");
    if (call_id.empty()) {
        call_id = readNonEmptyString(item, "id");
    }
    if (call_id.empty()) {
        call_id = "call_" + hexId(8);
    }
    std::string args;
    if (const auto it = item.find("arguments"); it != item.end()) {
        if (it->is_string()) args = it->get<std::string>();
        else if (!it->is_null()) args = dumpJson(*it);
    } else if (item.value("type", "") == "custom_tool_call") {
        if (const auto in = item.find("input"); in != item.end()) {
            if (in->is_object()) args = dumpJson(*in);
            else if (in->is_string()) args = dumpJson(json{{"input", *in}});
        }
    }
    json out = {{"id", std::move(call_id)},
                {"type", "function"},
                {"function", {{"name", sanitizeToolNameForShape(readNonEmptyString(item, "name"), WireShape::OpenAi)},
                              {"arguments", std::move(args)}}}};
    const std::string sig = extractChatThoughtSignature(item);
    if (!sig.empty()) {
        out["extra_content"] = {{"google", {{"thought_signature", sig}}}};
    }
    return out;
}

// Gemini's FunctionDeclaration.parameters uses the restricted Schema proto
// rather than full JSON Schema, rejecting keywords like additionalProperties,
// patternProperties, and const with 400 Unknown name. Keep only fields the
// Schema proto defines, recurse into nested schemas, and rewrite const so
// discriminated unions keep their literal value.
json sanitizeGeminiSchema(const json &schema) {
    json out = json::object();
    for (auto it = schema.begin(); it != schema.end(); ++it) {
        const std::string &key = it.key();
        const json &val = it.value();
        if (key == "properties") {
            if (!val.is_object()) continue;
            json props = json::object();
            for (auto pit = val.begin(); pit != val.end(); ++pit) {
                if (pit.value().is_object()) {
                    props[pit.key()] = sanitizeGeminiSchema(pit.value());
                }
            }
            out["properties"] = std::move(props);
        } else if (key == "items") {
            if (val.is_object()) {
                out["items"] = sanitizeGeminiSchema(val);
            }
        } else if (key == "anyOf") {
            if (!val.is_array()) continue;
            json branches = json::array();
            for (const auto &branch : val) {
                if (branch.is_object()) {
                    branches.push_back(sanitizeGeminiSchema(branch));
                }
            }
            if (!branches.empty()) {
                out["anyOf"] = std::move(branches);
            }
        } else if (key == "type" || key == "format" || key == "title" ||
                   key == "description" || key == "nullable" || key == "enum" ||
                   key == "required" || key == "minItems" || key == "maxItems" ||
                   key == "minProperties" || key == "maxProperties" ||
                   key == "minLength" || key == "maxLength" || key == "pattern" ||
                   key == "minimum" || key == "maximum" || key == "example" ||
                   key == "propertyOrdering" || key == "default") {
            out[key] = val;
        }
    }
    if (schema.contains("const")) {
        const json &c = schema["const"];
        if (c.is_string()) {
            if (!out.contains("enum")) {
                out["enum"] = json::array({c});
            }
            if (!out.contains("type")) {
                out["type"] = "string";
            }
        } else if (c.is_null()) {
            out["nullable"] = true;
        } else {
            if (!out.contains("type")) {
                if (c.is_boolean()) out["type"] = "boolean";
                else if (c.is_number_integer() || c.is_number_unsigned()) out["type"] = "integer";
                else if (c.is_number_float()) out["type"] = "number";
                else if (c.is_object()) out["type"] = "object";
                else if (c.is_array()) out["type"] = "array";
            }
            const std::string note = "Must be " + dumpJson(c) + ".";
            if (out.contains("description") && out["description"].is_string() &&
                !out["description"].get_ref<const std::string &>().empty()) {
                out["description"] = out["description"].get<std::string>() + " " + note;
            } else {
                out["description"] = note;
            }
        }
    }
    return out;
}

// Only fields with the same meaning and spelling belong in this copy. The
// protocol-specific ones below are translated, never forwarded as unknown keys.
void copyResponseOptions(const json &source, json &target) {
    for (const char *key : {"temperature", "top_p", "parallel_tool_calls", "metadata", "store", "user"}) {
        if (source.contains(key)) target[key] = source[key];
    }
}

json chatRequestToResponse(const json &req, std::string_view model, bool stream) {
    json out = {{"model", std::string{model}}, {"stream", stream}};
    json input = json::array();
    if (req.contains("messages") && req["messages"].is_array()) {
        for (const auto &message : req["messages"]) {
            if (!message.is_object()) continue;
            const std::string role = message.value("role", "user");
            if (role == "tool" || role == "function") {
                input.push_back({{"type", "function_call_output"},
                                 {"call_id", message.value("tool_call_id", message.value("name", ""))},
                                 {"output", contentAsText(message)}});
                continue;
            }
            if (message.contains("content") && !message["content"].is_null() &&
                (!message["content"].empty() || !message.contains("tool_calls"))) {
                json converted = {{"role", role}, {"content", chatContentToResponse(message["content"], role == "assistant")}};
                if (role == "assistant" && converted["content"].is_array()) {
                    converted["type"] = "message";
                    converted["id"] = "msg_" + hexId(12);
                    converted["status"] = "completed";
                }
                input.push_back(std::move(converted));
            }
            if (message.contains("tool_calls") && message["tool_calls"].is_array()) {
                for (const auto &call : message["tool_calls"]) {
                    if (!call.is_object() || !call.contains("function") || !call["function"].is_object()) continue;
                    const auto &fn = call["function"];
                    input.push_back({{"type", "function_call"}, {"call_id", call.value("id", "")},
                                     {"name", sanitizeToolNameForShape(fn.value("name", ""), WireShape::Responses)},
                                     {"arguments", fn.value("arguments", "")}});
                }
            }
        }
    }
    out["input"] = std::move(input);
    copyResponseOptions(req, out);
    if (req.contains("max_completion_tokens")) out["max_output_tokens"] = req["max_completion_tokens"];
    else if (req.contains("max_tokens")) out["max_output_tokens"] = req["max_tokens"];
    if (req.contains("reasoning_effort")) out["reasoning"] = {{"effort", req["reasoning_effort"]}};
    if (req.contains("tools") && req["tools"].is_array()) {
        json tools = json::array();
        for (const auto &tool : req["tools"]) {
            if (!tool.is_object() || tool.value("type", "") != "function" ||
                !tool.contains("function") || !tool["function"].is_object()) continue;
            json converted = tool["function"];
            converted["type"] = "function";
            if (converted.contains("name") && converted["name"].is_string()) {
                converted["name"] = sanitizeToolNameForShape(
                    converted["name"].get_ref<const std::string &>(), WireShape::Responses);
            }
            tools.push_back(std::move(converted));
        }
        out["tools"] = std::move(tools);
    }
    if (req.contains("tool_choice")) {
        const auto &choice = req["tool_choice"];
        if (choice.is_object() && choice.value("type", "") == "function" &&
            choice.contains("function") && choice["function"].is_object()) {
            out["tool_choice"] = {{"type", "function"},
                                  {"name", sanitizeToolNameForShape(choice["function"].value("name", ""),
                                                                    WireShape::Responses)}};
        } else if (choice.is_string()) out["tool_choice"] = choice;
    }
    if (req.contains("response_format") && req["response_format"].is_object()) {
        const auto &format = req["response_format"];
        if (format.value("type", "") == "json_schema" && format.contains("json_schema") &&
            format["json_schema"].is_object()) {
            json converted = format["json_schema"];
            converted["type"] = "json_schema";
            out["text"] = {{"format", std::move(converted)}};
        } else out["text"] = {{"format", format}};
    }
    return out;
}


} // namespace protocol_detail

using namespace protocol_detail;

WireShape wireShapeOf(std::string_view protocol) {
    const std::string proto = toLower(protocol);
    if (proto == "anthropic") return WireShape::Anthropic;
    if (proto == "gemini" || proto == "vertex") return WireShape::Gemini;
    if (proto == "openai_responses") return WireShape::Responses;
    if (proto == "ollama") return WireShape::Ollama;
    if (proto == "bedrock") return WireShape::Bedrock;
    // "openai", the two historical aliases, "azure" and anything unrecognised.
    // An unknown protocol falls back to OpenAI's shape because that is what the
    // overwhelming majority of relays speak, and because the alternative —
    // refusing to send anything — turns a typo into an outage.
    return WireShape::OpenAi;
}

std::string_view wireShapeName(WireShape shape) {
    switch (shape) {
    case WireShape::OpenAi: return "openai";
    case WireShape::Anthropic: return "anthropic";
    case WireShape::Gemini: return "gemini";
    case WireShape::Responses: return "openai_responses";
    case WireShape::Ollama: return "ollama";
    case WireShape::Bedrock: return "bedrock";
    }
    return "openai";
}

// ── stream usage ────────────────────────────────────────────────────────────

namespace {

// Far more than one event of any of the four protocols needs, and the bound on
// what an unterminated one can cost.
constexpr std::size_t kUsageCarryLimit = 8192;

// The two numbers under every spelling these protocols use for them. A relay
// advertising "OpenAI-compatible" may still answer with the newer
// input/output naming, so both are read wherever a usage object turns up.
void pullUsage(const json &node, std::uint64_t &prompt, std::uint64_t &completion, bool &reported) {
    if (!node.is_object()) {
        return;
    }
    const auto count = [&node, &reported](const char *key) -> std::uint64_t {
        const auto it = node.find(key);
        if (it == node.end()) {
            return 0;
        }
        if (it->is_number_unsigned()) {
            reported = true;
            return it->get<std::uint64_t>();
        }
        if (it->is_number_integer() && it->get<long long>() >= 0) {
            reported = true;
            return static_cast<std::uint64_t>(it->get<long long>());
        }
        if (it->is_number_float()) {
            const double value = it->get<double>();
            if (value >= 0 && value < 18446744073709551616.0 && std::floor(value) == value) {
                reported = true;
                return static_cast<std::uint64_t>(value);
            }
        }
        // A relay that sends the count as a string is not worth guessing at.
        return 0;
    };
    prompt = std::max(prompt, std::max(count("prompt_tokens"), count("input_tokens")));
    completion =
        std::max(completion, std::max(count("completion_tokens"), count("output_tokens")));
}

// Anthropic and the Responses API both nest the usage object one level down,
// under an envelope that carries the event's own name.
void pullNested(const json &root, const char *key, std::uint64_t &prompt,
                std::uint64_t &completion, bool &reported) {
    const auto it = root.find(key);
    if (it == root.end() || !it->is_object()) {
        return;
    }
    pullUsage(*it, prompt, completion, reported);
    if (const auto inner = it->find("usage"); inner != it->end()) {
        pullUsage(*inner, prompt, completion, reported);
    }
}

void absorbDocument(const json &root, std::uint64_t &prompt, std::uint64_t &completion, bool &reported) {
    if (root.is_array()) {
        // Gemini without ?alt=sse answers with an array of the same objects,
        // and the proxy cannot assume the query string survived the relay.
        for (const auto &item : root) {
            absorbDocument(item, prompt, completion, reported);
        }
        return;
    }
    if (!root.is_object()) {
        return;
    }
    pullUsage(root, prompt, completion, reported);
    if (const auto it = root.find("usage"); it != root.end()) {
        pullUsage(*it, prompt, completion, reported);
    }
    pullNested(root, "message", prompt, completion, reported);
    pullNested(root, "response", prompt, completion, reported);
    if (const auto it = root.find("usageMetadata"); it != root.end() && it->is_object()) {
        // Gemini spells them its own way, and reports them cumulatively on
        // every chunk — which is why the merge is a max everywhere.
        const auto count = [&it, &reported](const char *key) -> std::uint64_t {
            const auto field = it->find(key);
            if (field != it->end() && field->is_number_unsigned()) {
                reported = true;
                return field->get<std::uint64_t>();
            }
            return 0;
        };
        prompt = std::max(prompt, count("promptTokenCount"));
        completion = std::max(completion, count("candidatesTokenCount"));
    }
}

} // namespace

void StreamUsageObserver::absorbLine(std::string_view line) {
    // The cheap test that decides whether any of the work below runs at all.
    if (line.find("usage") == std::string_view::npos) {
        return;
    }
    if (startsWith(line, "event:") || startsWith(line, ":")) {
        return;
    }
    if (startsWith(line, "data:")) {
        line.remove_prefix(5);
    }
    const std::string body{trim(line)};
    if (body.empty() || body == "[DONE]") {
        return;
    }
    const json root = json::parse(body, nullptr, false);
    if (root.is_discarded()) {
        return;
    }
    absorbDocument(root, prompt_, completion_, reported_);
}

void StreamUsageObserver::feed(std::string_view chunk) {
    if (chunk.empty()) {
        return;
    }
    // The fast path, and the reason this class is cheap enough to sit on the hot
    // path of every streamed answer: a chunk that ends on an event boundary and
    // mentions no usage leaves nothing to carry, so nothing is copied and no line
    // is looked at. A chunk that does NOT end on one — an event split across two
    // reads, or the word "usage" itself split — takes the slow path below, where
    // the tail is kept until the event completes.
    if (carry_.empty() && chunk.back() == '\n' && chunk.find("usage") == std::string_view::npos) {
        return;
    }
    carry_.append(chunk);
    // Whole lines only: an event split across two chunks is completed by the
    // next feed, which is the whole reason the tail is kept.
    std::size_t start = 0;
    for (;;) {
        const std::size_t newline = carry_.find('\n', start);
        if (newline == std::string::npos) {
            break;
        }
        absorbLine(std::string_view{carry_}.substr(start, newline - start));
        start = newline + 1;
    }
    carry_.erase(0, start);
    if (carry_.size() > kUsageCarryLimit) {
        carry_.erase(0, carry_.size() - kUsageCarryLimit);
    }
}

TokenUsage StreamUsageObserver::usage() const {
    return TokenUsage{.prompt = prompt_, .completion = completion_, .reported = reported_};
}

bool tokenUsageReported(std::string_view body) {
    const auto root = json::parse(body, nullptr, false);
    // Buffered accounting only reads these top-level envelopes. Stream events
    // have additional nesting; recognizing it here would refund an uncounted
    // response as though it explicitly reported zero tokens.
    const auto reported = [](const json &node) {
        if (!node.is_object()) return false;
        if (const auto usage = node.find("usage"); usage != node.end() && usage->is_object()) {
            for (const auto *key : {"prompt_tokens", "input_tokens", "completion_tokens", "output_tokens"}) {
                const auto value = usage->find(key);
                if (value == usage->end()) continue;
                if (value->is_number_unsigned()) return true;
                if (value->is_number_float()) {
                    const double n = value->get<double>();
                    if (n >= 0 && n < 18446744073709551616.0 && std::floor(n) == n) return true;
                }
            }
        }
        if (const auto usage = node.find("usageMetadata"); usage != node.end() && usage->is_object()) {
            for (const auto *key : {"promptTokenCount", "candidatesTokenCount"}) {
                const auto value = usage->find(key);
                if (value != usage->end() && value->is_number_unsigned()) return true;
            }
        }
        return false;
    };
    if (root.is_object()) return reported(root);
    if (root.is_array()) {
        for (const auto &item : root) {
            if (reported(item)) return true;
        }
    }
    return false;
}

namespace detail {

void rememberThoughtSignature(std::string_view call_id, std::string_view signature) {
    thoughtSignatureStore().remember(call_id, signature);
}

void rememberChatThoughtSignatures(std::string_view canonical_chat_response_json) {
    if (canonical_chat_response_json.find("thought_signature") == std::string_view::npos &&
        canonical_chat_response_json.find("thoughtSignature") == std::string_view::npos) {
        return;
    }
    const json resp = json::parse(canonical_chat_response_json, nullptr, false);
    if (resp.is_discarded() || !resp.is_object() ||
        !resp.contains("choices") || !resp["choices"].is_array()) {
        return;
    }
    auto &store = thoughtSignatureStore();
    for (const auto &choice : resp["choices"]) {
        if (!choice.is_object() || !choice.contains("message") || !choice["message"].is_object()) continue;
        const auto &msg = choice["message"];
        if (!msg.contains("tool_calls") || !msg["tool_calls"].is_array()) continue;
        for (const auto &tc : msg["tool_calls"]) {
            const std::string call_id = readNonEmptyString(tc, "id");
            const std::string sig = extractChatThoughtSignature(tc);
            if (!call_id.empty() && !sig.empty()) {
                store.remember(call_id, sig);
            }
        }
    }
}

std::string enrichChatThoughtSignatures(std::string_view canonical_chat_request_json) {
    auto &store = thoughtSignatureStore();
    if (store.empty() || canonical_chat_request_json.find("\"tool_calls\"") == std::string_view::npos) {
        return std::string{canonical_chat_request_json};
    }
    json req = json::parse(canonical_chat_request_json, nullptr, false);
    if (req.is_discarded() || !req.is_object() ||
        !req.contains("messages") || !req["messages"].is_array()) {
        return std::string{canonical_chat_request_json};
    }
    bool changed = false;
    for (auto &msg : req["messages"]) {
        if (!msg.is_object() || !msg.contains("tool_calls") || !msg["tool_calls"].is_array()) continue;
        for (auto &tc : msg["tool_calls"]) {
            if (!tc.is_object() || !extractChatThoughtSignature(tc).empty()) continue;
            const std::string call_id = readNonEmptyString(tc, "id");
            if (call_id.empty()) continue;
            const std::string sig = store.lookup(call_id);
            if (sig.empty()) continue;
            if (!tc.contains("extra_content") || !tc["extra_content"].is_object()) {
                tc["extra_content"] = json::object();
            }
            if (!tc["extra_content"].contains("google") || !tc["extra_content"]["google"].is_object()) {
                tc["extra_content"]["google"] = json::object();
            }
            tc["extra_content"]["google"]["thought_signature"] = sig;
            changed = true;
        }
    }
    return changed ? dumpJson(req) : std::string{canonical_chat_request_json};
}

std::string sanitizeRequestToolNames(std::string_view request_json, WireShape shape) {
    if (request_json.find("\"name\"") == std::string_view::npos) {
        return std::string{request_json};
    }
    json root = json::parse(request_json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return std::string{request_json};
    }
    if (!sanitizeRequestJsonToolNames(root, shape)) {
        return std::string{request_json};
    }
    return dumpJson(root);
}

} // namespace detail

} // namespace gale
