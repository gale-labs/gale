#pragma once

#ifndef GALE_DESKTOP_MODULE_BUILD
#include "logic_base.hpp"
#endif

#ifndef LRDESKTOP_EXPORT
#define LRDESKTOP_EXPORT
#endif

LRDESKTOP_EXPORT namespace lrdesktop {


namespace detail {

inline std::vector<Route> readRoutes(const Json &doc) {
    std::vector<Route> out;
    const auto routes = doc.find("routes");
    if (routes == doc.end() || !routes->is_array()) {
        return out;
    }
    for (const auto &entry : *routes) {
        if (!entry.is_object()) {
            continue;
        }
        Route route;
        route.model = text(entry, "model");
        route.policy = text(entry, "policy");
        route.note = text(entry, "note");
        route.enabled = flag(entry, "enabled", true);
        const auto targets = entry.find("targets");
        if (targets != entry.end() && targets->is_array()) {
            for (const auto &target : *targets) {
                if (!target.is_object()) {
                    continue;
                }
                RouteTarget parsed;
                parsed.provider = text(target, "provider");
                parsed.model = text(target, "model");
                parsed.group = text(target, "group");
                parsed.route = text(target, "route");
                parsed.policy = text(target, "policy");
                route.targets.push_back(std::move(parsed));
            }
        }
        out.push_back(std::move(route));
    }
    return out;
}

} // namespace detail

// The `@group` chips the providers page offers, without the `@` the UI adds.
inline std::vector<std::string> allGroupNames(const std::vector<Provider> &providers) {
    std::vector<std::string> out;
    for (const auto &provider : providers) {
        for (const auto &group : provider.groups) {
            if (!group.empty() && std::ranges::find(out, group) == out.end()) {
                out.push_back(group);
            }
        }
    }
    std::ranges::sort(out);
    return out;
}

// ── route editing ───────────────────────────────────────────────────────────
//
// A route names what a client asks for and lists the relays that can answer it,
// in the order they are tried. The editor writes the whole list at once: a
// route with no targets is rejected by the server, so it can never be saved in
// a half-built state.

// Whether adding `targets` to the route named `model` would make the chain loop
// back on itself. A forward target names another route, and the server follows
// those, so a cycle is not a cosmetic problem: it is a request that never
// leaves the gateway. `routes` is the config as it stands, `model` the route
// being written, so a target that forwards to itself is caught too.
inline bool createsRouteCycle(const std::vector<Route> &routes, std::string_view model,
                              const std::vector<RouteTarget> &targets) {
    // A malformed config could describe a cycle longer than the route list; the
    // budget keeps the walk finite whatever it is handed.
    const std::size_t budget = routes.size() + targets.size() + 8;
    std::vector<std::string> visited;
    std::vector<std::string> pending;
    for (const auto &target : targets) {
        if (!target.route.empty()) {
            pending.push_back(target.route);
        }
    }
    while (!pending.empty()) {
        if (visited.size() >= budget) {
            return true;
        }
        const std::string current = std::move(pending.back());
        pending.pop_back();
        if (current == model) {
            return true;
        }
        if (std::ranges::find(visited, current) != visited.end()) {
            continue;
        }
        visited.push_back(current);
        for (const auto &route : routes) {
            if (route.model != current) {
                continue;
            }
            for (const auto &target : route.targets) {
                if (!target.route.empty()) {
                    pending.push_back(target.route);
                }
            }
        }
    }
    return false;
}

struct RouteDraft {
    std::string model;
    std::string policy;
    bool enabled = true;
    // The chain, in the order it is tried. Structured rather than a text blob:
    // the previous editor asked the operator to type `relay · model` with a
    // Unicode middle dot, which is a character no keyboard has.
    std::vector<RouteTarget> targets;
};

namespace detail {

inline Json targetsJson(const std::vector<RouteTarget> &targets) {
    Json array = Json::array();
    for (const auto &target : targets) {
        Json one = Json::object();
        if (!target.provider.empty()) {
            one["provider"] = target.provider;
        }
        if (!target.group.empty()) {
            one["group"] = target.group;
        }
        if (!target.route.empty()) {
            one["route"] = target.route;
        }
        if (!target.model.empty()) {
            one["model"] = target.model;
        }
        if (!target.policy.empty()) {
            one["policy"] = target.policy;
        }
        array.push_back(std::move(one));
    }
    return array;
}

// Rejects what the server would reject anyway, before the write, so the
// operator reads one message instead of a 422 with a path in it. `config` is
// the inner config object, because a group hop and a forward hop are only
// checkable against the relays and routes it declares.
inline bool applyRouteDraft(Json &entry, const RouteDraft &draft, const Json &config,
                            std::string &error) {
    if (draft.model.empty()) {
        error = tr({"A route needs a model name", "路由需要一个模型名"});
        return false;
    }
    if (draft.targets.empty()) {
        error = tr({"A route needs at least one target", "路由至少需要一个目标"});
        return false;
    }
    const std::vector<Provider> providers = readProviders(config);
    const std::vector<Route> routes = readRoutes(config);
    for (const auto &target : draft.targets) {
        const int kinds = (!target.provider.empty() ? 1 : 0) + (!target.group.empty() ? 1 : 0) +
                          (!target.route.empty() ? 1 : 0);
        if (kinds != 1) {
            error = tr({"Each target names exactly one relay, group, or route",
                        "每个目标只能指定中转站、分组或路由其中之一"});
            return false;
        }
        if (!target.provider.empty() &&
            std::ranges::none_of(providers, [&](const Provider &provider) {
                return provider.id == target.provider;
            })) {
            error = std::format("{} · {}", tr({"No such relay", "没有这个中转站"}),
                                target.provider);
            return false;
        }
        if (!target.group.empty() &&
            std::ranges::none_of(providers, [&](const Provider &provider) {
                return std::ranges::find(provider.groups, target.group) != provider.groups.end();
            })) {
            error = std::format("{} · {}", tr({"No relay is in that group", "没有中转站属于该分组"}),
                                target.group);
            return false;
        }
        if (!target.route.empty() &&
            std::ranges::none_of(routes, [&](const Route &route) {
                return route.model == target.route;
            })) {
            error = std::format("{} · {}", tr({"No such route", "没有这条路由"}), target.route);
            return false;
        }
    }
    if (createsRouteCycle(routes, draft.model, draft.targets)) {
        error = tr({"That chain loops back on itself", "目标链会绕回自身"});
        return false;
    }
    entry["model"] = draft.model;
    entry["enabled"] = draft.enabled;
    entry["targets"] = targetsJson(draft.targets);
    if (draft.policy.empty()) {
        entry.erase("policy");
    } else {
        entry["policy"] = draft.policy;
    }
    return true;
}

} // namespace detail

inline std::size_t routeIndexByModel(std::string_view json, std::string_view model) {
    constexpr auto kNone = std::numeric_limits<std::size_t>::max();
    if (model.empty()) {
        return kNone;
    }
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return kNone;
    }
    const Json &target = root.contains("config") && root["config"].is_object() ? root["config"] : root;
    const auto routes = target.find("routes");
    if (routes == target.end() || !routes->is_array()) {
        return kNone;
    }
    for (std::size_t i = 0; i < routes->size(); ++i) {
        if ((*routes)[i].is_object() && detail::text((*routes)[i], "model") == model) {
            return i;
        }
    }
    return kNone;
}

inline std::string editRoute(std::string_view json, std::size_t index, const RouteDraft &draft,
                             std::string &error) {
    error.clear();
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        error = tr({"Not a config document", "不是配置文档"});
        return std::string{json};
    }
    Json out = root;
    Json &target = out.contains("config") ? out["config"] : out;
    auto routes = target.find("routes");
    if (routes == target.end() || !routes->is_array() || index >= routes->size()) {
        error = tr({"No such route", "没有这条路由"});
        return std::string{json};
    }
    const Json config = target;
    if (!detail::applyRouteDraft((*routes)[index], draft, config, error)) {
        return std::string{json};
    }
    return out.dump(2);
}

// Updates a route addressed by its original model name instead of array position,
// so reordering or inserting routes concurrently never applies a draft to a
// different route.
inline std::string editRouteByModel(std::string_view json, std::string_view original_model,
                                    const RouteDraft &draft, std::string &error) {
    error.clear();
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        error = tr({"Not a config document", "不是配置文档"});
        return std::string{json};
    }
    Json out = root;
    Json &target = out.contains("config") ? out["config"] : out;
    auto routes = target.find("routes");
    const std::size_t index = routeIndexByModel(json, original_model);
    if (routes == target.end() || !routes->is_array() || index >= routes->size()) {
        error = tr({"No such route", "没有这条路由"});
        return std::string{json};
    }
    if (draft.model != original_model) {
        for (std::size_t i = 0; i < routes->size(); ++i) {
            if (i != index && detail::text((*routes)[i], "model") == draft.model) {
                error = std::format("{} · {}", tr({"That route already exists", "该路由已存在"}),
                                    draft.model);
                return std::string{json};
            }
        }
    }
    Json config = target;
    if (original_model != draft.model) {
        for (auto &entry : config["routes"]) {
            if (detail::text(entry, "model") == original_model) {
                entry["model"] = draft.model;
                break;
            }
        }
    }
    if (!detail::applyRouteDraft((*routes)[index], draft, config, error)) {
        return std::string{json};
    }
    return out.dump(2);
}

inline std::string addRoute(std::string_view json, const RouteDraft &draft, std::string &error) {
    error.clear();
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        error = tr({"Not a config document", "不是配置文档"});
        return std::string{json};
    }
    Json out = root;
    Json &target = out.contains("config") ? out["config"] : out;
    if (!target.contains("routes") || !target["routes"].is_array()) {
        target["routes"] = Json::array();
    }
    for (const auto &route : target["routes"]) {
        if (detail::text(route, "model") == draft.model) {
            error = std::format("{} · {}", tr({"That route already exists", "该路由已存在"}),
                                draft.model);
            return std::string{json};
        }
    }
    const Json config = target;
    Json entry = Json::object();
    if (!detail::applyRouteDraft(entry, draft, config, error)) {
        return std::string{json};
    }
    target["routes"].push_back(std::move(entry));
    return out.dump(2);
}

inline std::string removeRoute(std::string_view json, std::string_view model, std::string &error) {
    error.clear();
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        error = tr({"Not a config document", "不是配置文档"});
        return std::string{json};
    }
    Json out = root;
    Json &target = out.contains("config") ? out["config"] : out;
    auto routes = target.find("routes");
    if (routes == target.end() || !routes->is_array()) {
        error = tr({"No routes to remove", "没有可删除的路由"});
        return std::string{json};
    }
    const auto found = std::ranges::find_if(*routes, [&](const Json &entry) {
        return detail::text(entry, "model") == model;
    });
    if (found == routes->end()) {
        error = tr({"No such route", "没有这条路由"});
        return std::string{json};
    }
    routes->erase(found);
    return out.dump(2);
}

inline RouteDraft draftOf(const Route &route) {
    RouteDraft draft;
    draft.model = route.model;
    draft.policy = route.policy;
    draft.enabled = route.enabled;
    draft.targets = route.targets;
    return draft;
}

// What a target points at, in the form the editor stores it: one of the three
// kinds plus a name. `kind` is `provider`, `group`, or `route`; an empty kind
// means the row is still blank.
inline std::string targetKind(const RouteTarget &target) {
    if (!target.provider.empty()) {
        return "provider";
    }
    if (!target.group.empty()) {
        return "group";
    }
    if (!target.route.empty()) {
        return "route";
    }
    return {};
}

inline std::string targetName(const RouteTarget &target) {
    if (!target.provider.empty()) {
        return target.provider;
    }
    if (!target.group.empty()) {
        return target.group;
    }
    return target.route;
}

// Writes `name` into the field `kind` selects, clearing the other two. The
// server refuses a target that names more than one, so the three fields are
// never written independently.
inline void setTargetName(RouteTarget &target, std::string_view kind, std::string name) {
    target.provider.clear();
    target.group.clear();
    target.route.clear();
    if (kind == "provider") {
        target.provider = std::move(name);
    } else if (kind == "group") {
        target.group = std::move(name);
    } else if (kind == "route") {
        target.route = std::move(name);
    }
}

// Switches a route hop's target kind and seeds it with the first available
// candidate of that kind so the hop does not lose its kind when its previous
// name is cleared.
inline void switchTargetKind(RouteTarget &target, std::string_view wanted,
                             const std::vector<std::string> &providers,
                             const std::vector<std::string> &groups,
                             const std::vector<std::string> &routes) {
    std::string fallback;
    if (wanted == "group" && !groups.empty()) {
        fallback = groups.front();
    } else if (wanted == "route" && !routes.empty()) {
        fallback = routes.front();
    } else if (wanted == "provider" && !providers.empty()) {
        fallback = providers.front();
    }
    setTargetName(target, wanted, std::move(fallback));
    target.model.clear();
}

// What is wrong with one hop, in the words the operator needs. Empty when the
// hop will serve. The server reports the same problems as `validation.issues`
// with a `routes[i].targets[j]` path; a route card is read without scrolling to
// a banner, so the reason is attached to the hop it belongs to.
inline std::string targetProblem(const RouteTarget &target, const std::vector<Provider> &providers,
                                 const std::vector<Route> &routes) {
    // Keep these diagnostics on plain string operations. Clang 22 on Windows
    // crashes during code generation for the formatted version in this module.
    const auto skipped = tr({" is disabled, so this hop is skipped",
                             " 已停用，这一跳会被跳过"});
    if (!target.provider.empty()) {
        const auto found = std::find_if(providers.begin(), providers.end(),
                                        [&target](const Provider &provider) {
                                            return provider.id == target.provider;
                                        });
        if (found == providers.end()) {
            return std::string{tr({"no relay ", "没有中转站 "})} + target.provider;
        }
        if (!found->enabled) {
            return std::string{tr({"relay ", "中转站 "})} + target.provider + skipped;
        }
        return {};
    }
    if (!target.group.empty()) {
        std::size_t members = 0;
        std::size_t enabled = 0;
        for (const auto &provider : providers) {
            if (std::find(provider.groups.begin(), provider.groups.end(), target.group) ==
                provider.groups.end()) {
                continue;
            }
            ++members;
            enabled += provider.enabled ? 1 : 0;
        }
        if (members == 0) {
            return std::string{tr({"no relay in ", "没有中转站属于 "})} + "@" + target.group;
        }
        if (enabled == 0) {
            return std::string{tr({"every relay in ", ""})} + "@" + target.group +
                   tr({" is disabled, so this hop is skipped", " 都已停用，这一跳会被跳过"});
        }
        return {};
    }
    if (!target.route.empty()) {
        const auto found = std::find_if(routes.begin(), routes.end(),
                                        [&target](const Route &route) {
                                            return route.model == target.route;
                                        });
        if (found == routes.end()) {
            return std::string{tr({"no route ", "没有路由 "})} + target.route;
        }
        if (!found->enabled) {
            return std::string{tr({"route ", "路由 "})} + target.route + skipped;
        }
        return {};
    }
    return tr({"this hop names nothing", "这一跳没有指定目标"});
}

// How many enabled relays a group hop actually offers, for the `N members`
// caption. Zero for a hop that is not a group.
inline std::size_t enabledGroupMembers(const RouteTarget &target,
                                       const std::vector<Provider> &providers) {
    if (target.group.empty()) {
        return 0;
    }
    return static_cast<std::size_t>(std::ranges::count_if(providers, [&](const Provider &provider) {
        return provider.enabled &&
               std::ranges::find(provider.groups, target.group) != provider.groups.end();
    }));
}

// The models a hop can actually answer with, for the quick-pick chips under the
// upstream-model box: the relay's own list, or every model the enabled members
// of a group advertise. A forward hop offers nothing because its models belong
// to the route it names.
inline std::vector<std::string> targetModels(const RouteTarget &target,
                                             const std::vector<Provider> &providers) {
    std::vector<std::string> out;
    for (const auto &provider : providers) {
        if (!target.provider.empty() && provider.id != target.provider) {
            continue;
        }
        if (!target.group.empty() &&
            std::ranges::find(provider.groups, target.group) == provider.groups.end()) {
            continue;
        }
        if (target.provider.empty() && target.group.empty()) {
            return out;
        }
        for (const auto &model : provider.models) {
            if (!model.empty() && std::ranges::find(out, model) == out.end()) {
                out.push_back(model);
            }
        }
    }
    std::ranges::sort(out);
    return out;
}

// ── routes: the chain, read and written ─────────────────────────────────────

// The policies a route or a hop may override with: the server's four, then
// whatever the installed plugins contribute. The empty string comes first and
// means "inherit", which is what an absent `policy` key already says.
inline std::vector<std::string> routePolicyChoices(const Json &configRoot) {
    std::vector<std::string> out{"", "priority", "fastest", "cheapest", "round_robin"};
    for (const auto &strategy : pluginStrategies(configRoot)) {
        if (std::ranges::find(out, strategy) == out.end()) {
            out.push_back(strategy);
        }
    }
    return out;
}

// `server.routing_policy`, with the server's own default when the key is absent.
inline std::string routingPolicyOf(const Json &configRoot) {
    const Json &doc = configRoot.contains("config") && configRoot["config"].is_object()
                          ? configRoot["config"]
                          : configRoot;
    const auto server = doc.find("server");
    if (server == doc.end() || !server->is_object()) {
        return std::string{"priority"};
    }
    const std::string policy = detail::text(*server, "routing_policy");
    return policy.empty() ? std::string{"priority"} : policy;
}

// Flips one route's `enabled`. A separate write from `editRoute` because the
// card's switch must not re-send the chain: a save that rewrote the targets
// from a stale view would silently undo an edit made in another window.
inline std::string setRouteEnabled(std::string_view json, std::string_view model, bool enabled,
                                   std::string &error) {
    error.clear();
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        error = tr({"Not a config document", "不是配置文档"});
        return std::string{json};
    }
    Json out = root;
    Json &target = out.contains("config") ? out["config"] : out;
    auto routes = target.find("routes");
    if (routes == target.end() || !routes->is_array()) {
        error = tr({"No routes to change", "没有可修改的路由"});
        return std::string{json};
    }
    for (auto &entry : *routes) {
        if (detail::text(entry, "model") == model) {
            entry["enabled"] = enabled;
            return out.dump(2);
        }
    }
    error = tr({"No such route", "没有这条路由"});
    return std::string{json};
}

// The routes page's search box and status chips. Matches a hop's name and its
// upstream model too: an operator hunting for "the route that still points at
// the retired relay" types the relay, not the route name.
inline bool filterRoutes(const Route &route, std::string_view query, std::string_view status) {
    if (status == "enabled" && !route.enabled) {
        return false;
    }
    if (status == "disabled" && route.enabled) {
        return false;
    }
    const std::string needle = lower(query);
    if (needle.empty()) {
        return true;
    }
    if (lower(route.model).find(needle) != std::string::npos ||
        lower(route.policy).find(needle) != std::string::npos) {
        return true;
    }
    for (const auto &target : route.targets) {
        if (lower(targetName(target)).find(needle) != std::string::npos ||
            lower(target.model).find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

// ── plugin login ────────────────────────────────────────────────────────────

struct RoutePreviewCandidate {
    bool operator==(const RoutePreviewCandidate &) const = default;
    std::string provider;
    std::string model;
    std::string reason;
    bool selected = false;
    bool skipped = false;
};

inline std::optional<std::vector<RoutePreviewCandidate>> parseRoutePreview(std::string_view body) {
    const auto root = Json::parse(body, nullptr, false);
    if (!root.is_object() || !root.contains("candidates") || !root["candidates"].is_array())
        return std::nullopt;

    std::vector<RoutePreviewCandidate> candidates;
    for (const auto &entry : root["candidates"]) {
        if (!entry.is_object()) return std::nullopt;
        auto provider = detail::text(entry, "provider");
        auto model = detail::text(entry, "model");
        if (provider.empty() || model.empty()) return std::nullopt;
        candidates.push_back({std::move(provider), std::move(model), detail::text(entry, "reason"),
                              detail::flag(entry, "selected", false),
                              detail::flag(entry, "skipped", false)});
    }
    return candidates;
}

inline Label routePreviewReason(std::string_view reason) {
    if (reason == "circuit_open") return {"Circuit open", "熔断已开启"};
    if (reason == "weighted_round_robin") return {"Round robin", "轮询"};
    if (reason == "measured_latency") return {"Measured latency", "实测延迟"};
    if (reason == "configured_price") return {"Configured price", "配置价格"};
    if (reason == "configured_order") return {"Configured order", "配置顺序"};
    return {"Reason unavailable", "原因未知"};
}


} // namespace lrdesktop
