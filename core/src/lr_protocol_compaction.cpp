// Conversation compaction helpers for long Chat and Responses threads.

module;

module gale.core;

import std;
import nlohmann.json;

#include "lr_dump.h"

namespace gale {

// ─────────────────────────────────────────────────────────────────────────────
// Conversation compaction.
//
// The plugin version of this feature could only excerpt the dropped messages:
// a hook runs in a 250 ms QuickJS sandbox with no network access. Doing the
// work here lets the gateway ask a model to write the summary, which actually
// keeps file paths, decisions and tool results instead of throwing them away.
//
// Three rules govern the cut, all of them about not making the request worse
// than the turn limit it is trying to avoid:
//   1. system/developer instructions are never dropped;
//   2. the cut is a prefix cut, so tool results can only be stranded if the
//      assistant message they answer is on the kept side — walk back over
//      those answers;
//   3. the replacement is always one message at the START of the kept region.
//      Append it to a leading user message instead of adding a second one,
//      because Anthropic rejects consecutive user turns.
// ─────────────────────────────────────────────────────────────────────────────

namespace {

using json = nlohmann::json;

constexpr std::string_view kCompactionMarker = "\x02lr-compaction\x03";
constexpr std::size_t kSourceCap = 24000;
constexpr std::size_t kPerMessageCap = 1500;
constexpr std::size_t kMaxExcerptMessages = 120;

std::string flatten(const json &content) {
    if (content.is_string()) return content.get<std::string>();
    if (!content.is_array()) return {};
    std::string out;
    for (const auto &part : content) {
        if (part.is_string()) {
            if (!out.empty()) out += '\n';
            out += part.get<std::string>();
        } else if (part.is_object() && part.contains("text") && part["text"].is_string()) {
            if (!out.empty()) out += '\n';
            out += part["text"].get<std::string>();
        }
    }
    return out;
}

std::string clip(std::string_view text, std::size_t limit) {
    auto cut = text.substr(0, std::min(text.size(), limit * 4));
    std::string out;
    out.reserve(cut.size());
    bool space = false;
    for (const char c : cut) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!space) out.push_back(' ');
            space = true;
        } else {
            out.push_back(c);
            space = false;
        }
    }
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.size() > limit) {
        out.resize(limit);
        out += "...";
    }
    return out;
}

// A marker is only trusted at the start of a message: user text could contain
// the same bytes, and treating that as a placeholder would let a client inject
// a fabricated summary into its own request.
bool isPlaceholder(const json &message) {
    if (!message.is_object()) return false;
    const auto content = message.find("content");
    if (content == message.end() || !content->is_string()) return false;
    return content->get_ref<const std::string &>().starts_with(kCompactionMarker);
}

json placeholder(std::string_view source, std::string_view content_key) {
    // The marker lives in a field the plan itself owns. `applyCompactionSummary`
    // replaces only values carrying this exact prefix, and only when they sit
    // in a message with the `_lr_compaction` flag: a client can send the marker
    // as ordinary text, but cannot make that text a placeholder.
    const std::string marked = std::string{kCompactionMarker} + std::string{source};
    const json content = content_key == "parts"
        ? json::array({{{"text", marked}}})
        : json(marked);
    return {{"role", "user"}, {std::string{content_key}, std::move(content)},
            {"_lr_compaction", true}};
}

bool leadingInstructions(const json &messages, std::size_t &head) {
    head = 0;
    while (head < messages.size()) {
        const std::string role = messages[head].value("role", "");
        if (role != "system" && role != "developer") break;
        ++head;
    }
    return head > 0;
}

// Walk back from the cut while the last removed message is an assistant turn
// carrying tool_calls whose results are on the kept side. Moving the cut back
// by one message keeps those calls with their results instead of orphaning them
// in the excerpt.
std::size_t toolSafeCut(const json &messages, std::size_t cut, std::size_t head) {
    // A cut at a tool result or at the assistant that issued the call orphans
    // one side of the exchange. Walk back over the whole block: tool results,
    // then the assistant turn carrying the matching tool_calls.
    while (cut > head && cut < messages.size()) {
        const auto &m = messages[cut - 1];
        const std::string role = m.is_object() ? m.value("role", "") : "";
        if (role == "tool") {
            --cut;
            continue;
        }
        if (role == "assistant" && m.contains("tool_calls") && m["tool_calls"].is_array()) {
            --cut;
            continue;
        }
        break;
    }
    return cut;
}

std::string sourceText(const json &messages, std::size_t head, std::size_t cut,
                       std::size_t removed_turns, std::string_view content_key) {
    std::string out = std::format("Compact these {} earlier messages ({} assistant turns). "
                                  "Preserve concrete facts: file paths, identifiers, decisions, "
                                  "tool results and anything still unfinished.\n",
                                  cut - head, removed_turns);
    const std::size_t begin = cut > kMaxExcerptMessages ? cut - kMaxExcerptMessages : head;
    for (std::size_t i = begin; i < cut && out.size() < kSourceCap; ++i) {
        const auto &m = messages[i];
        if (!m.is_object()) continue;
        const std::string role = m.value("role", "user");
        std::string text = clip(flatten(m.contains(content_key) ? m[content_key] : json{}), kPerMessageCap);
        if (m.contains("tool_calls") && m["tool_calls"].is_array()) {
            for (const auto &call : m["tool_calls"]) {
                if (!call.is_object() || !call.contains("function")) continue;
                const auto &fn = call["function"];
                text += " [tool " + fn.value("name", std::string{}) + ": " +
                        clip(fn.value("arguments", std::string{}), kPerMessageCap) + "]";
            }
        }
        if (text.empty()) continue;
        const std::string line = std::format("[{}] {}\n", role, text);
        if (out.size() + line.size() > kSourceCap) break;
        out += line;
    }
    return out;
}

std::optional<CompactionPlan> planChat(const json &request, const ServerConfig &server,
                                       std::string_view key) {
    if (!request.contains(key) || !request[key].is_array()) return {};
    const auto &messages = request[key];
    std::size_t turns = 0;
    for (const auto &m : messages) {
        if (m.is_object()) {
            const std::string role = m.value("role", "");
            if (role == "assistant" || (key == "contents" && role == "model")) ++turns;
        }
    }
    if (turns <= static_cast<std::size_t>(std::max(0, server.compact_after_turns))) return {};
    std::size_t head = 0;
    leadingInstructions(messages, head);
    std::size_t cut = messages.size() -
                      static_cast<std::size_t>(std::min<std::size_t>(server.compaction_keep_recent, messages.size()));
    cut = toolSafeCut(messages, cut, head);
    if (cut <= head) return {};

    CompactionPlan plan;
    plan.needed = true;
    plan.removed = cut - head;
    plan.turns = turns;
    plan.source = sourceText(messages, head, cut, turns, key == "contents" ? "parts" : "content");

    json body = request;
    json kept = json::array();
    for (std::size_t i = 0; i < head; ++i) kept.push_back(messages[i]);
    kept.push_back(placeholder(plan.source, key == "contents" ? "parts" : "content"));
    for (std::size_t i = cut; i < messages.size(); ++i) kept.push_back(messages[i]);
    body[key] = std::move(kept);
    plan.body = dumpJson(body);
    return plan;
}

std::optional<CompactionPlan> planResponses(const json &request, const ServerConfig &server) {
    // A stored response keeps its history upstream. Rewriting `input` here
    // would detach the turn from its own chain.
    if (request.contains("previous_response_id") && !request["previous_response_id"].is_null()) return {};
    if (!request.contains("input") || !request["input"].is_array()) return {};
    const auto &input = request["input"];
    std::size_t turns = 0;
    for (const auto &item : input) {
        if (item.is_object() && item.value("type", "message") == "message" &&
            item.value("role", "") == "assistant") ++turns;
    }
    if (turns <= static_cast<std::size_t>(std::max(0, server.compact_after_turns))) return {};
    std::size_t cut = input.size() -
                      static_cast<std::size_t>(std::min<std::size_t>(server.compaction_keep_recent, input.size()));
    if (cut == 0) return {};
    while (cut > 0) {
        const auto &item = input[cut - 1];
        const std::string type = item.value("type", "");
        if (type != "function_call" && type != "function_call_output") break;
        --cut;
    }
    if (cut == 0) return {};

    std::string text = std::format("Compact these {} earlier Responses input items ({} assistant turns). "
                                   "Preserve concrete facts and unfinished work.\n", cut, turns);
    const std::size_t begin = cut > kMaxExcerptMessages ? cut - kMaxExcerptMessages : 0;
    for (std::size_t i = begin; i < cut && text.size() < kSourceCap; ++i) {
        const auto &item = input[i];
        if (!item.is_object()) continue;
        const std::string type = item.value("type", "message");
        std::string line;
        if (type == "message") {
            line = std::format("[{}] {}\n", item.value("role", "user"),
                               clip(flatten(item.contains("content") ? item["content"] : json{}), kPerMessageCap));
        } else if (type == "function_call") {
            line = "[tool " + item.value("name", std::string{}) + ": " +
                   clip(item.value("arguments", std::string{}), kPerMessageCap) + "]\n";
        } else if (type == "function_call_output") {
            const auto out = item.contains("output") ? item["output"] : json{};
            line = "[tool result] " + clip(out.is_string() ? out.get<std::string>() : flatten(out), kPerMessageCap) + "\n";
        }
        if (line.size() + text.size() > kSourceCap) break;
        text += line;
    }

    CompactionPlan plan;
    plan.needed = true;
    plan.removed = cut;
    plan.turns = turns;
    plan.source = std::move(text);
    json body = request;
    json kept = json::array();
    kept.push_back(json{{"type", "message"}, {"role", "user"},
                        {"content", json::array({{{"type", "input_text"},
                                                  {"text", std::string{kCompactionMarker} + plan.source}}})},
                        {"_lr_compaction", true}});
    for (std::size_t i = cut; i < input.size(); ++i) kept.push_back(input[i]);
    body["input"] = std::move(kept);
    plan.body = dumpJson(body);
    return plan;
}

void replacePlaceholder(json &node, std::string_view summary) {
    if (node.is_array()) {
        for (auto &item : node) replacePlaceholder(item, summary);
    } else if (node.is_object()) {
        const bool is_placeholder = node.value("_lr_compaction", false) == true;
        for (auto it = node.begin(); it != node.end(); ++it) {
            if (it.key() == "_lr_compaction") continue;
            if (is_placeholder && it.value().is_string() &&
                it.value().get_ref<const std::string &>().starts_with(kCompactionMarker)) {
                it.value() = std::string{summary};
            } else if (is_placeholder && it.value().is_array()) {
                for (auto &part : it.value()) {
                    if (!part.is_object()) continue;
                    for (auto p = part.begin(); p != part.end(); ++p) {
                        if (p.value().is_string() &&
                            p.value().get_ref<const std::string &>().starts_with(kCompactionMarker)) {
                            p.value() = std::string{summary};
                        }
                    }
                }
            } else {
                replacePlaceholder(it.value(), summary);
            }
        }
        if (is_placeholder) node.erase("_lr_compaction");
    }
}

} // namespace

std::string_view compactionPrompt() {
    return "You compact a long AI conversation that is about to hit an upstream turn limit. "
           "Write a factual continuation note for the model that will take over. Keep exact file "
           "paths, identifiers, decisions, tool results and unfinished tasks. Omit greetings, "
           "hedging and commentary about the summarization itself. Plain text, no markdown headings.";
}

std::optional<CompactionPlan> planCompaction(std::string_view request_json,
                                             std::string_view ingress_protocol,
                                             const ServerConfig &server) {
    if (server.compact_after_turns <= 0) return {};
    const json request = json::parse(request_json, nullptr, false);
    if (request.is_discarded() || !request.is_object()) return {};
    if (ingress_protocol == "openai" || ingress_protocol == "anthropic") return planChat(request, server, "messages");
    if (ingress_protocol == "gemini") return planChat(request, server, "contents");
    if (ingress_protocol == "openai_responses") return planResponses(request, server);
    return {};
}

std::string applyCompactionSummary(std::string_view planned_body,
                                   std::string_view,
                                   std::string_view summary) {
    const json body = json::parse(planned_body, nullptr, false);
    if (body.is_discarded() || !body.is_object()) return std::string{planned_body};
    json edited = body;
    // A truncated response is still useful: keep whatever the model wrote.
    const std::string text = summary.size() > kSourceCap ? std::string{summary.substr(0, kSourceCap)} : std::string{summary};
    replacePlaceholder(edited, text);
    return dumpJson(edited);
}

} // namespace gale
