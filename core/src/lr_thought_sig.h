#pragma once

namespace gale::detail {

// Records a Gemini `thoughtSignature` emitted on a model `functionCall` under
// its downstream `call_id`, so clients speaking wire shapes that strip custom
// fields (OpenAI Responses, Anthropic) can still round-trip the real token.
void rememberThoughtSignature(std::string_view call_id, std::string_view signature);

// Extracts and caches any `extra_content.google.thought_signature` entries
// from a canonical OpenAI Chat completion response JSON string.
void rememberChatThoughtSignatures(std::string_view canonical_chat_response_json);

// Re-attaches cached `thought_signature` metadata onto canonical `tool_calls`
// items missing a signature before converting to Gemini's wire format.
std::string enrichChatThoughtSignatures(std::string_view canonical_chat_request_json);

} // namespace gale::detail
