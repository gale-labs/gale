#pragma once

#ifndef GALE_DESKTOP_MODULE_BUILD
#include "logic_base.hpp"
#endif

#ifndef LRDESKTOP_EXPORT
#define LRDESKTOP_EXPORT
#endif

LRDESKTOP_EXPORT namespace lrdesktop {


namespace detail {

inline PageData &readLogsPage(const Json &root, PageData &out) {
        const auto entries = root.find("entries");
        if (entries == root.end() || !entries->is_array()) {
            return out;
        }
        for (const auto &entry : *entries) {
            if (!entry.is_object()) {
                continue;
            }
            LogLine line;
            line.time = detail::text(entry, "time");
            line.kind = detail::text(entry, "kind");
            line.model = detail::text(entry, "model");
            line.provider = detail::text(entry, "provider");
            line.status = detail::text(entry, "status");
            line.level = detail::text(entry, "level");
            line.message = detail::text(entry, "message");
            line.request_id = detail::text(entry, "request_id");
            line.path = detail::text(entry, "path");
            line.upstream_model = detail::text(entry, "upstream_model");
            line.cache_status = detail::text(entry, "cache_status");
            line.compacted = detail::flag(entry, "compacted", false);
            line.failover = detail::flag(entry, "failover", false);
            line.latency_ms = entry.contains("latency_ms") && entry["latency_ms"].is_number()
                                  ? entry["latency_ms"].get<double>()
                                  : 0.0;
            line.prompt_tokens = detail::count(entry, "prompt_tokens");
            line.completion_tokens = detail::count(entry, "completion_tokens");
            line.cost_usd = entry.contains("cost_usd") && entry["cost_usd"].is_number()
                                ? entry["cost_usd"].get<double>()
                                : 0.0;
            line.seq = detail::count(entry, "seq");
            line.ingress_protocol = detail::text(entry, "ingress_protocol");
            line.upstream_protocol = detail::text(entry, "upstream_protocol");
            line.client_ip = detail::text(entry, "client_ip");
            line.user_agent = detail::text(entry, "user_agent");
            line.stream = detail::flag(entry, "stream", false);
            line.bytes_in = detail::count(entry, "request_bytes");
            line.bytes_out = detail::count(entry, "bytes");
            line.attempt = detail::integer(entry, "attempt", 0);
            line.attempts_total = detail::integer(entry, "attempts_total", 0);
            line.wait_ms = detail::number(entry, "wait_ms", 0.0);
            line.ttfb_ms = detail::number(entry, "ttfb_ms", 0.0);
            line.stream_ms = detail::number(entry, "stream_ms", 0.0);
            // The gateway writes a refusal into `message`; `error` is only
            // present when the relay itself returned one.
            line.error = detail::text(entry, "error");
            line.request_body = detail::text(entry, "request_body");
            line.response_body = detail::text(entry, "response_body");
            line.datetime = detail::text(entry, "datetime");
            out.logs.push_back(std::move(line));
        }
        // Newest first, without asking the gateway for a second page.
        std::ranges::reverse(out.logs);
        if (const auto seq = root.find("seq"); seq != root.end() && seq->is_number_unsigned()) {
            out.has_log_seq = true;
            out.log_seq = seq->get<std::uint64_t>();
        }
        if (const auto next = root.find("next_since");
            next != root.end() && next->is_number_unsigned()) {
            out.has_log_next_since = true;
            out.log_next_since = next->get<std::uint64_t>();
        }
        out.log_generation = detail::text(root, "generation");
        out.valid = true;
    out.valid = true;
    return out;
}

} // namespace detail

// ── logs: filtering and totals ──────────────────────────────────────────────
//
// A port of `web/src/lib/activity.ts`. The filters must agree with the web
// console because the two read the same log ring, and an operator who switches
// windows must not see a different answer to the same question.

inline std::string_view activityKind(Label label, std::string_view kind) {
    return kind.empty() ? std::string_view{label.en} : kind;
}

// The kinds the gateway emits, with the names the console shows for them. An
// unknown kind is shown as itself rather than dropped: a new kind appearing is
// information, not noise.
inline std::string kindLabel(std::string_view kind) {
    struct Entry {
        std::string_view id;
        Label label;
    };
    static constexpr std::array table{
        Entry{"chat", {"Chat", "对话"}},
        Entry{"responses", {"Responses", "响应"}},
        Entry{"anthropic", {"Anthropic", "Anthropic"}},
        Entry{"gemini", {"Gemini", "Gemini"}},
        Entry{"gemini_stream", {"Gemini stream", "Gemini 流式"}},
        Entry{"embeddings", {"Embeddings", "向量"}},
        Entry{"audio", {"Audio", "音频"}},
        Entry{"images", {"Images", "图像"}},
        Entry{"models", {"Models", "模型列表"}},
        Entry{"admin", {"Admin", "管理"}},
        Entry{"system", {"System", "系统"}},
    };
    for (const auto &entry : table) {
        if (entry.id == kind) {
            return tr(entry.label);
        }
    }
    return std::string{kind};
}

// The filter chips. `all` is first so it is the default and the one a user
// clicks to get back to the full list.
inline constexpr std::array outcomes{Label{"All", "全部"}, Label{"Cache hits", "缓存命中"},
                                     Label{"Failover", "故障转移"},
                                     Label{"Errors", "错误"}};
inline constexpr std::array outcomeIds{"all", "cache", "failover", "errors"};

// The filter selects the console offers, as ids rather than labels: the id is
// what `filterLogs` compares against.
inline const std::vector<std::string> &levelIds() {
    static const std::vector<std::string> ids{"all", "info", "warn", "error"};
    return ids;
}

inline const std::vector<std::string> &kindIds() {
    static const std::vector<std::string> ids{"all",    "chat",       "responses", "anthropic",
                                              "gemini", "embeddings", "other"};
    return ids;
}

// Every field the search box looks at, in the order the web console lists them.
inline bool logMatches(const LogLine &line, std::string_view needle) {
    if (needle.empty()) {
        return true;
    }
    for (const std::string *field : {&line.message, &line.model, &line.provider, &line.request_id,
                                     &line.upstream_model, &line.path}) {
        if (lower(*field).find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

inline std::vector<LogLine> filterLogs(const std::vector<LogLine> &logs, std::string_view query,
                                       std::string_view level, std::string_view kind,
                                       std::string_view outcome) {
    const std::string needle = lower(std::string{query});
    std::vector<LogLine> out;
    out.reserve(logs.size());
    for (const auto &line : logs) {
        if (level != "all" && line.level != level) {
            continue;
        }
        if (kind != "all" && line.kind != kind) {
            // `other` is the catch-all chip: it takes every kind the list above
            // does not name, so a kind this build has never heard of is still
            // reachable by a filter.
            const bool unlisted =
                kind == "other" && std::ranges::find(kindIds(), line.kind) == kindIds().end();
            if (!unlisted) {
                continue;
            }
        }
        if (outcome == "cache" && line.cache_status != "hit") {
            continue;
        }
        if (outcome == "failover" && !line.failover) {
            continue;
        }
        if (outcome == "errors" && line.level != "error") {
            continue;
        }
        if (!logMatches(line, needle)) {
            continue;
        }
        out.push_back(line);
    }
    return out;
}

struct LogTotals {
    std::size_t requests = 0;
    std::uint64_t tokens = 0;
    std::uint64_t prompt_tokens = 0;
    std::uint64_t completion_tokens = 0;
    double cost_usd = 0.0;
    std::size_t cache_hits = 0;
    std::size_t failed = 0;
};

// The filter selects the console offers, as ids rather than labels: the id is
// what `filterLogs` compares against.
inline std::uint64_t lastLogSeq(const std::vector<LogLine> &logs) {
    std::uint64_t last = 0;
    for (const auto &line : logs) {
        last = std::max(last, line.seq);
    }
    return last;
}

// Merges a poll into the ring the page already shows. The gateway's ring is
// ordered by `seq`, so an id already present is the same row rather than a new
// one; `capacity` bounds what the window keeps. A page whose seqs are all lower
// than what is held means the server restarted and started numbering again, so
// the incoming page replaces the view instead of being appended behind it.
inline std::vector<LogLine> appendLogs(std::vector<LogLine> existing,
                                       const std::vector<LogLine> &incoming,
                                       std::size_t capacity) {
    if (incoming.empty()) {
        return existing;
    }
    // Clear view can empty the ring while a poll is in flight: do not read
    // `front()` until there is a row to read.
    const bool restart = !existing.empty() && [&] {
        std::uint64_t lowest = existing.front().seq;
        for (const auto &line : existing) {
            lowest = std::min(lowest, line.seq);
        }
        return std::ranges::all_of(incoming, [&](const LogLine &line) {
            return line.seq < lowest;
        });
    }();
    if (restart) {
        existing = incoming;
    } else {
        for (const auto &line : incoming) {
            const bool known = std::ranges::any_of(
                existing, [&line](const LogLine &held) { return held.seq == line.seq; });
            if (!known) {
                existing.push_back(line);
            }
        }
    }
    // Newest first, the same order `parsePage` returns, so a polled page and a
    // freshly loaded one cannot disagree about which row is on top.
    std::ranges::stable_sort(existing, [](const LogLine &left, const LogLine &right) {
        return left.seq > right.seq;
    });
    if (capacity > 0 && existing.size() > capacity) {
        existing.erase(existing.begin() + static_cast<std::ptrdiff_t>(capacity), existing.end());
    }
    return existing;
}

inline std::uint64_t nextLogCursor(std::uint64_t current, const PageData &page) {
    if (page.has_log_next_since) {
        return page.log_next_since;
    }
    return std::max(current, lastLogSeq(page.logs));
}

// When the gateway restarts cleanly its log cursor moves back below `since`,
// returning an empty incremental page with a smaller `seq`. Refetch the tail
// instead of polling past the end of the restarted ring forever.
inline bool shouldResetLogsFromServerSeq(std::uint64_t requested_since, const PageData &poll) {
    return requested_since > 0 && poll.valid && poll.has_log_seq && poll.log_seq < requested_since;
}

// Resets incremental log polling whenever the gateway generation token changes
// (catching fast restarts whose seqs have already overtaken the client cursor)
// or when an older gateway's head `seq` moves backward below `since`.
inline bool shouldResetLogsPoll(std::string_view current_generation, std::uint64_t requested_since,
                                const PageData &poll) {
    if (!current_generation.empty() && !poll.log_generation.empty() &&
        poll.log_generation != current_generation) {
        return poll.valid;
    }
    return shouldResetLogsFromServerSeq(requested_since, poll);
}

inline LogTotals logTotals(const std::vector<LogLine> &logs) {
    LogTotals out;
    out.requests = logs.size();
    for (const auto &line : logs) {
        out.prompt_tokens += line.prompt_tokens;
        out.completion_tokens += line.completion_tokens;
        out.tokens += line.prompt_tokens + line.completion_tokens;
        out.cost_usd += line.cost_usd;
        if (line.cache_status == "hit") {
            ++out.cache_hits;
        }
        if (line.level == "error") {
            ++out.failed;
        }
    }
    return out;
}

// ── logs: export and clear ──────────────────────────────────────────────────

// The console can only clear its own view: the gateway's ring buffer has no
// truncate endpoint, and inventing one would let a console erase the evidence
// an operator is looking at. Clearing here advances the `since` cursor instead,
// which is what the old console did.
inline std::string logsCsv(const std::vector<LogLine> &lines) {
    const auto quote = [](std::string_view value) {
        std::string out{"\""};
        for (const char c : value) {
            if (c == '"') {
                out += "\"\"";
            } else if (c == '\n' || c == '\r') {
                out += ' ';
            } else {
                out += c;
            }
        }
        out += '"';
        return out;
    };
    std::string out{"time,kind,model,provider,status,level,latency_ms,prompt_tokens,completion_tokens,"
                    "cost_usd,request_id,message\n"};
    for (const auto &line : lines) {
        out += quote(line.time);
        out += ',';
        out += quote(line.kind);
        out += ',';
        out += quote(line.model);
        out += ',';
        out += quote(line.provider);
        out += ',';
        out += quote(line.status);
        out += ',';
        out += quote(line.level);
        out += ',';
        out += std::format("{:.0f},", line.latency_ms);
        out += std::to_string(line.prompt_tokens);
        out += ',';
        out += std::to_string(line.completion_tokens);
        out += ',';
        out += std::format("{:.6f},", line.cost_usd);
        out += quote(line.request_id);
        out += ',';
        out += quote(line.message);
        out += '\n';
    }
    return out;
}

inline std::string logsJson(const std::vector<LogLine> &lines) {
    Json array = Json::array();
    for (const auto &line : lines) {
        array.push_back({{"time", line.time},
                         {"kind", line.kind},
                         {"model", line.model},
                         {"provider", line.provider},
                         {"status", line.status},
                         {"level", line.level},
                         {"message", line.message},
                         {"request_id", line.request_id},
                         {"path", line.path},
                         {"upstream_model", line.upstream_model},
                         {"cache_status", line.cache_status},
                         {"failover", line.failover},
                         {"latency_ms", line.latency_ms},
                         {"prompt_tokens", line.prompt_tokens},
                         {"completion_tokens", line.completion_tokens},
                         {"cost_usd", line.cost_usd}});
    }
    return array.dump(2);
}


} // namespace lrdesktop
