#pragma once

namespace lrcli {

struct BenchRow {
    std::string provider;
    std::string upstreamModel;
    int runs = 0;
    int succeeded = 0;
    int failures = 0;
    int lastStatus = 0;
    double latencyMin = 0.0;
    double latencyAvg = 0.0;
    std::uint64_t promptTokens = 0;
    std::uint64_t completionTokens = 0;
    double cost = 0.0;
    std::string error;
};

inline std::string benchHeaderValue(const std::map<std::string, std::string> &headers,
                                    std::string_view wanted) {
    const auto ciEq = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            const unsigned char ca = static_cast<unsigned char>(a[i]);
            const unsigned char cb = static_cast<unsigned char>(b[i]);
            if (std::tolower(ca) != std::tolower(cb)) return false;
        }
        return true;
    };
    for (const auto &[k, v] : headers) {
        if (ciEq(k, wanted)) return v;
    }
    return {};
}

inline bool isBenchCompletion(gale::WireShape shape, std::string_view body) {
    using json = nlohmann::json;
    const json root = json::parse(body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return false;
    }
    if (root.contains("error") && !root["error"].is_null()) {
        return false;
    }
    switch (shape) {
    case gale::WireShape::OpenAi: {
        const auto choices = root.find("choices");
        if (choices == root.end() || !choices->is_array() || choices->empty()) {
            return false;
        }
        for (const auto &choice : *choices) {
            if (!choice.is_object()) continue;
            const auto msg = choice.find("message");
            if (msg == choice.end() || !msg->is_object()) continue;
            if ((msg->contains("content") && (*msg)["content"].is_string()) ||
                (msg->contains("refusal") && (*msg)["refusal"].is_string()) ||
                (msg->contains("tool_calls") && (*msg)["tool_calls"].is_array() &&
                 !(*msg)["tool_calls"].empty())) {
                return true;
            }
        }
        return false;
    }
    case gale::WireShape::Anthropic: {
        if (root.contains("type") && root["type"].is_string() &&
            root["type"].get<std::string>() == "error") {
            return false;
        }
        const auto content = root.find("content");
        if (content == root.end() || !content->is_array() || content->empty()) {
            return false;
        }
        for (const auto &block : *content) {
            if (!block.is_object()) continue;
            const auto type = block.find("type");
            if (type == block.end() || !type->is_string()) continue;
            const std::string kind = type->get<std::string>();
            if (kind == "text" && block.contains("text") && block["text"].is_string()) {
                return true;
            }
            if (kind == "tool_use" && block.contains("name") && block["name"].is_string() &&
                !block["name"].get<std::string>().empty() && block.contains("input") &&
                block["input"].is_object()) {
                return true;
            }
            if (kind == "thinking" && block.contains("thinking") &&
                block["thinking"].is_string()) {
                return true;
            }
        }
        return false;
    }
    case gale::WireShape::Gemini: {
        const auto candidates = root.find("candidates");
        if (candidates == root.end() || !candidates->is_array() || candidates->empty()) {
            return false;
        }
        for (const auto &cand : *candidates) {
            if (!cand.is_object()) continue;
            const auto content = cand.find("content");
            if (content == cand.end() || !content->is_object()) continue;
            const auto parts = content->find("parts");
            if (parts == content->end() || !parts->is_array() || parts->empty()) continue;
            for (const auto &part : *parts) {
                if (!part.is_object()) continue;
                if ((part.contains("text") && part["text"].is_string()) ||
                    (part.contains("functionCall") && part["functionCall"].is_object())) {
                    return true;
                }
            }
        }
        return false;
    }
    case gale::WireShape::Responses: {
        if (const auto st = root.find("status"); st != root.end() && st->is_string()) {
            const std::string s = st->get<std::string>();
            if (s == "failed" || s == "cancelled" || s == "canceled" ||
                s == "queued" || s == "in_progress") {
                return false;
            }
        }
        const auto output = root.find("output");
        if (output == root.end() || !output->is_array() || output->empty()) {
            return false;
        }
        for (const auto &item : *output) {
            if (!item.is_object()) continue;
            const auto type = item.find("type");
            if (type == item.end() || !type->is_string()) continue;
            const std::string t = type->get<std::string>();
            if ((t == "function_call" || t == "custom_tool_call") &&
                item.contains("name") && item["name"].is_string() &&
                !item["name"].get<std::string>().empty()) {
                return true;
            }
            if (t == "message") {
                const auto content = item.find("content");
                if (content == item.end() || !content->is_array()) continue;
                for (const auto &part : *content) {
                    if (!part.is_object()) continue;
                    if ((part.contains("text") && part["text"].is_string()) ||
                        (part.contains("refusal") && part["refusal"].is_string())) {
                        return true;
                    }
                }
            }
        }
        return false;
    }
    case gale::WireShape::Ollama: {
        if (!root.contains("done") || !root["done"].is_boolean() || !root["done"].get<bool>()) {
            return false;
        }
        const auto msg = root.find("message");
        if (msg == root.end() || !msg->is_object()) {
            return false;
        }
        return (msg->contains("content") && (*msg)["content"].is_string()) ||
               (msg->contains("tool_calls") && (*msg)["tool_calls"].is_array() &&
                !(*msg)["tool_calls"].empty());
    }
    case gale::WireShape::Bedrock: {
        const auto output = root.find("output");
        if (output == root.end() || !output->is_object()) {
            return false;
        }
        const auto msg = output->find("message");
        if (msg == output->end() || !msg->is_object()) {
            return false;
        }
        const auto content = msg->find("content");
        if (content == msg->end() || !content->is_array() || content->empty()) {
            return false;
        }
        for (const auto &block : *content) {
            if (!block.is_object()) continue;
            if ((block.contains("text") && block["text"].is_string()) ||
                (block.contains("toolUse") && block["toolUse"].is_object())) {
                return true;
            }
        }
        return false;
    }
    }
    return false;
}

inline std::string validateBenchResponse(const gale::ProviderConfig &provider,
                                         const gale::UpstreamResult &result) {
    if (!result.ok) {
        return result.error;
    }
    if (result.status < 200 || result.status >= 300) {
        return std::format("HTTP {}", result.status);
    }
    const std::string content_type = benchHeaderValue(result.headers, "content-type");
    if (gale::isHtmlResponseBody(content_type, result.body)) {
        return std::format("HTTP {} (unexpected HTML response)", result.status);
    }
    if (!isBenchCompletion(gale::wireShapeOf(provider.protocol), result.body)) {
        return std::format("HTTP {} (invalid completion body)", result.status);
    }
    return {};
}

inline double benchUnitCost(const BenchRow &row) {
    if (row.succeeded <= 0) {
        return 0.0;
    }
    const double per_success = row.cost / static_cast<double>(row.succeeded);
    return std::isfinite(per_success) && per_success > 0.0 ? per_success : 0.0;
}

inline std::size_t cheapestBenchIndex(const std::vector<BenchRow> &rows) {
    constexpr auto kNone = std::numeric_limits<std::size_t>::max();
    std::size_t best = kNone;
    double best_unit = 0.0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const double unit = benchUnitCost(rows[i]);
        if (unit <= 0.0) {
            continue;
        }
        if (best == kNone || unit < best_unit) {
            best = i;
            best_unit = unit;
        }
    }
    return best;
}

} // namespace lrcli
