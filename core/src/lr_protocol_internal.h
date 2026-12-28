#pragma once

#include "lr_dump.h"
#include "lr_thought_sig.h"
#include "lr_tool_names.h"

namespace gale {

namespace protocol_detail {

using json = nlohmann::json;

// The Azure api-version a relay gets when it names none. A date rather than a
// symbolic alias: Azure retires preview versions, and a config that silently
// follows a moving alias is a config whose behaviour changes without an edit.
inline constexpr std::string_view kAzureApiVersion = "2024-10-21";
inline constexpr std::string_view kSkipThoughtSignatureValidator = "skip_thought_signature_validator";

inline bool ciEqual(std::string_view a, std::string_view b) {
    return a.size() == b.size() && toLower(a) == toLower(b);
}

inline bool isAzure(const ProviderConfig &p) {
    return ciEqual(p.protocol, "azure");
}

inline bool isVertex(const ProviderConfig &p) {
    return ciEqual(p.protocol, "vertex");
}

std::string contentAsText(const json &message);
bool splitDataUrl(std::string_view url, std::string &mime, std::string &base64);
json responseContentToChat(const json &content);
json chatContentToResponse(const json &content, bool assistant);
json responseUsageToChat(const json &usage);
json chatUsageToResponse(const json &usage);
std::string readNonEmptyString(const json &obj, std::string_view key);
std::string readFunctionCallId(const json &fc);
std::string extractGeminiThoughtSignature(const json &part, const json &fc);
std::string extractChatThoughtSignature(const json &tc);
bool isValidToolNameForShape(std::string_view name, WireShape shape);
std::string sanitizeToolName(std::string_view raw);
std::string sanitizeToolNameForShape(std::string_view name, WireShape shape);
std::string sanitizeToolNameFragment(std::string_view piece, WireShape shape);
bool sanitizeRequestJsonToolNames(json &root, WireShape shape);
json responseFunctionToChat(const json &item);
json sanitizeGeminiSchema(const json &schema);
void copyResponseOptions(const json &source, json &target);
json chatRequestToResponse(const json &req, std::string_view model, bool stream);

} // namespace protocol_detail

} // namespace gale
