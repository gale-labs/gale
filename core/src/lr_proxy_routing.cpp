module;

#include "lr_http.h"

module gale.core;

import std;
import nlohmann.json;

#include "lr_proxy_internal.h"

namespace gale {
using namespace proxy_detail;

std::string ProxyServer::Impl::affinityProvider(const std::string &key, double now_unix) {
    if (key.empty()) {
        return {};
    }
    std::scoped_lock lock{affinity_mutex};
    const auto it = affinity.find(key);
    if (it == affinity.end()) {
        return {};
    }
    if (it->second.expires_unix <= now_unix) {
        affinity.erase(it);
        return {};
    }
    return it->second.provider;
}

void ProxyServer::Impl::rememberAffinity(const std::string &key, const std::string &provider, double ttl_sec,
                      double now_unix) {
    if (key.empty() || provider.empty() || ttl_sec <= 0.0) {
        return;
    }
    std::scoped_lock lock{affinity_mutex};
    if (affinity.size() >= kMaxAffinityEntries && !affinity.contains(key)) {
        // Drop what has already expired first; only then the oldest entry, so
        // a steady stream of new conversations cannot evict warm ones while
        // stale ones survive.
        std::erase_if(affinity, [now_unix](const auto &entry) {
            return entry.second.expires_unix <= now_unix;
        });
        if (affinity.size() >= kMaxAffinityEntries) {
            auto oldest = affinity.begin();
            for (auto it = affinity.begin(); it != affinity.end(); ++it) {
                if (it->second.expires_unix < oldest->second.expires_unix) {
                    oldest = it;
                }
            }
            affinity.erase(oldest);
        }
    }
    affinity[std::string{key}] = Affinity{provider, now_unix + ttl_sec};
}

// ── candidate ordering ───────────────────────────────────────────────────

// Skip cooling candidates unless this entire compatible chain is cooling.
// Router orders that recovery chain by the earliest cooldown expiry.
std::vector<Candidate> ProxyServer::Impl::order(std::vector<Candidate> candidates) {
    const bool usable = std::ranges::any_of(candidates, [](const auto &c) { return !c.skipped; });
    if (usable) {
        std::erase_if(candidates, [](const auto &c) { return c.skipped; });
    } else if (!candidates.empty()) {
        // Router orders the recovery candidates by earliest cooldown expiry.
        candidates.resize(1);
        candidates.front().skipped = false;
    }
    return candidates;
}

std::size_t ProxyServer::Impl::attemptBudget(const AppConfig &cfg, std::size_t candidates) {
    if (cfg.server.max_attempts <= 0) {
        return candidates;
    }
    return std::min<std::size_t>(candidates, static_cast<std::size_t>(cfg.server.max_attempts));
}

// Round-robin is deliberately applied to the ordered candidate list rather
// than inside the router: the router is a pure decision layer, while the
// scheduler state belongs here. Grouping by provider keeps each relay's
// model fallback chain intact. When every candidate uses one provider,

void ProxyServer::Impl::rotateRoundRobin(const std::string &model, const AppConfig &config,
                      std::vector<Candidate> &candidates, bool advance) {
    if (candidates.size() < 2) {
        return;
    }

    struct Group {
        std::string key;
        std::vector<Candidate> candidates;
        std::int64_t weight = 1;
    };
    const bool single_provider = std::ranges::all_of(candidates, [&](const Candidate &candidate) {
        return candidate.provider == candidates.front().provider;
    });
    std::vector<Group> groups;
    for (auto &candidate : candidates) {
        std::string key = candidate.provider;
        if (single_provider) {
            key.push_back('\0');
            key += candidate.model;
        }
        auto group = std::ranges::find(groups, key, &Group::key);
        if (group == groups.end()) {
            const auto *provider = config.provider(candidate.provider);
            const auto configured_weight = provider == nullptr ? 1 : provider->weight;
            groups.push_back(Group{.key = std::move(key),
                                   .weight = std::max<std::int64_t>(1, configured_weight)});
            group = std::prev(groups.end());
        }
        group->candidates.push_back(std::move(candidate));
    }
    if (groups.size() < 2) {
        candidates.clear();
        for (auto &candidate : groups.front().candidates) {
            candidates.push_back(std::move(candidate));
        }
        return;
    }

    std::vector<std::string> providers;
    std::vector<std::int64_t> weights;
    providers.reserve(groups.size());
    weights.reserve(groups.size());
    for (const auto &group : groups) {
        providers.push_back(group.key);
        weights.push_back(group.weight);
    }

    const auto nextGroup = [&](std::vector<std::int64_t> &current_weights) {
        std::int64_t total_weight = 0;
        for (std::size_t index = 0; index < groups.size(); ++index) {
            total_weight += groups[index].weight;
            current_weights[index] += groups[index].weight;
        }
        std::size_t selected = 0;
        for (std::size_t index = 1; index < groups.size(); ++index) {
            if (current_weights[index] > current_weights[selected]) {
                selected = index;
            }
        }
        current_weights[selected] -= total_weight;
        return selected;
    };

    std::size_t first = 0;
    {
        std::scoped_lock lock{round_robin_mutex};
        std::vector<std::int64_t> current_weights(groups.size(), 0);
        RoundRobinState *state = nullptr;
        if (advance) {
            if (!round_robin_state.contains(model) &&
                round_robin_state.size() >= kMaxRoundRobinModels) {
                round_robin_state.erase(round_robin_state.begin());
            }
            state = &round_robin_state[model];
        }
        if (state != nullptr) {
            if (state->providers != providers || state->weights != weights) {
                state->providers = providers;
                state->weights = weights;
                state->current_weights.assign(groups.size(), 0);
            }
            current_weights = state->current_weights;
        } else if (const auto it = round_robin_state.find(model);
                   it != round_robin_state.end() && it->second.providers == providers &&
                   it->second.weights == weights &&
                   it->second.current_weights.size() == groups.size()) {
            current_weights = it->second.current_weights;
        }
        first = nextGroup(current_weights);
        if (state != nullptr) state->current_weights = std::move(current_weights);
    }

    candidates.clear();
    candidates.reserve(groups.size() * 2);
    for (std::size_t index = 0; index < groups.size(); ++index) {
        for (auto &candidate : groups[(index + first) % groups.size()].candidates) {
            candidates.push_back(std::move(candidate));
        }
    }
    // The router marks an open circuit per provider/model. Rotation is
    // traffic balancing, not permission to jump an unhealthy group ahead of
    // a healthy one, so restore that invariant after moving whole groups.
    std::stable_partition(candidates.begin(), candidates.end(),
                          [](const Candidate &candidate) { return !candidate.skipped; });
}

void ProxyServer::Impl::applyPolicyToSlice(const std::string &rr_key, const std::string &model,
                        const std::string &policy, const AppConfig &config,
                        std::vector<Candidate> &candidates, bool advance_round_robin) {
    if (candidates.size() < 2) {
        return;
    }
    if (policy == "fastest" || policy == "cheapest") {
        const bool fastest = policy == "fastest";
        const auto metric_of = [&](const Candidate &candidate) -> double {
            if (!fastest) {
                const ProviderConfig *provider = config.provider(candidate.provider);
                if (provider == nullptr) return -1.0;
                const auto [p_in, p_out] = provider->pricesFor(candidate.model, model);
                if (p_in <= 0.0 && p_out <= 0.0) return -1.0;
                return p_in + p_out;
            }
            const double measured = latencyMetric(candidate.provider);
            return measured > 0.0 ? measured : -1.0;
        };
        std::stable_sort(candidates.begin(), candidates.end(),
                         [&](const Candidate &a, const Candidate &b) {
                             if (a.skipped != b.skipped) return !a.skipped;
                             const double left = metric_of(a);
                             const double right = metric_of(b);
                             if (left < 0.0 || right < 0.0) {
                                 return left >= 0.0 && right < 0.0;
                             }
                             return left < right;
                         });
    } else if (policy == "round_robin") {
        rotateRoundRobin(rr_key, config, candidates, advance_round_robin);
    }
}

void ProxyServer::Impl::applyRoutingPolicy(const std::string &model, const AppConfig &config,
                        std::vector<Candidate> &candidates, bool advance_round_robin,
                        detail::JsRequest *js, const json &meta) {
    if (candidates.size() < 2) {
        return;
    }
    std::vector<std::vector<Candidate>> tiers;
    for (auto &candidate : candidates) {
        if (tiers.empty() || tiers.back().front().tier != candidate.tier) {
            tiers.emplace_back();
        }
        tiers.back().push_back(std::move(candidate));
    }
    const bool single_tier = tiers.size() == 1;
    candidates.clear();
    for (auto &slice : tiers) {
        const std::string effective_policy =
            slice.front().policy.empty() ? config.server.routing_policy : slice.front().policy;
        const std::string rr_key =
            single_tier ? model : std::format("{}#tier:{}", model, slice.front().tier);
        applyPolicyToSlice(rr_key, model, effective_policy, config, slice,
                           advance_round_robin);
        if (js && slice.size() > 1 && effective_policy.contains('/')) {
            auto seats = candidateSeats(slice);
            if (auto order = js->order(effective_policy, seats, meta)) applyPermutation(slice, *order);
        }
        for (auto &candidate : slice) {
            candidates.push_back(std::move(candidate));
        }
    }
}

json ProxyServer::Impl::routeExplanation(const std::string &model) {
    const AppConfig config = snapshotConfig();
    auto raw = router.candidatesFor(model);
    auto candidates = order(raw);
    applyRoutingPolicy(model, config, candidates, false);
    // Keep the attempt order intact and report filtered circuits afterward.
    for (auto &candidate : raw) {
        if (candidate.skipped && std::ranges::none_of(candidates, [&](const Candidate &entry) {
                return entry.provider == candidate.provider && entry.model == candidate.model;
            })) {
            candidates.push_back(std::move(candidate));
        }
    }
    const RouteConfig *matched_route = config.matchRoute(model);
    const std::string route_policy =
        (matched_route != nullptr && !matched_route->policy.empty())
            ? matched_route->policy
            : config.server.routing_policy;

    json result = json::object();
    result["model"] = model;
    if (matched_route != nullptr) {
        result["matched_route"] = matched_route->model;
    }
    result["policy"] = route_policy;
    result["max_attempts"] = config.server.max_attempts;
    result["session_affinity_applied"] = false;
    if (std::ranges::any_of(js_plugins.snapshot(), [](const auto &p) {
            return p->enabled && p->error.empty() && !p->strategies().empty();
        })) result["plugin_order_applied"] = false;
    json entries = json::array();
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        const auto &candidate = candidates[index];
        const ProviderConfig *provider = config.provider(candidate.provider);
        const std::string effective_policy =
            candidate.policy.empty() ? config.server.routing_policy : candidate.policy;
        json item = json::object();
        item["rank"] = index + 1;
        item["provider"] = candidate.provider;
        item["model"] = candidate.model;
        if (!candidate.group.empty()) {
            item["group"] = candidate.group;
        }
        if (!candidate.via_route.empty()) {
            item["via_route"] = candidate.via_route;
        }
        item["priority"] = provider == nullptr ? 0 : provider->priority;
        item["weight"] = provider == nullptr ? 1 : provider->weight;
        item["skipped"] = candidate.skipped;
        item["selected"] = index == 0 && !candidate.skipped;
        if (provider != nullptr) {
            const double latency = latencyMetric(candidate.provider);
            if (latency > 0.0) item["latency_ms_p95"] = latency;
            const auto [price_in, price_out] = provider->pricesFor(candidate.model, model);
            if (price_in > 0.0 || price_out > 0.0) {
                item["price_usd_per_million"] = price_in + price_out;
            }
        }
        std::string reason = "configured_order";
        if (candidate.skipped) reason = "circuit_open";
        else if (effective_policy == "fastest") reason = "measured_latency";
        else if (effective_policy == "cheapest") reason = "configured_price";
        else if (effective_policy == "round_robin") reason = "weighted_round_robin";
        item["reason"] = reason;
        entries.push_back(std::move(item));
    }
    result["candidates"] = std::move(entries);
    return result;
}

// ── the chat / embeddings pipeline ───────────────────────────────────────

json ProxyServer::Impl::candidateSeats(const std::vector<Candidate> &candidates) {
    json seats = json::array();
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        seats.push_back({{"index", i}, {"provider", candidates[i].provider}, {"model", candidates[i].model}});
    }
    return seats;
}

void ProxyServer::Impl::applyPermutation(std::vector<Candidate> &candidates, const json &order) {
    if (!order.is_array() || order.size() != candidates.size()) return;
    std::vector<bool> seen(candidates.size());
    std::vector<Candidate> result;
    result.reserve(candidates.size());
    for (const auto &index : order) {
        if (!index.is_number_integer()) return;
        const auto i = index.get<std::size_t>();
        if (i >= candidates.size() || seen[i]) return;
        seen[i] = true;
        result.push_back(candidates[i]);
    }
    candidates = std::move(result);
}

} // namespace gale
