#pragma once

namespace gale::detail {

// Sanitizes tool/function names in an outgoing request JSON payload when any
// name violates the target wire shape's identifier constraints (for example,
// an earlier turn emitted a malformed tool name containing spaces or XML tags).
// Returns the original text untouched when every tool name is already valid.
std::string sanitizeRequestToolNames(std::string_view request_json, WireShape shape);

} // namespace gale::detail
