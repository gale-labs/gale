module;

#include "lr_http.h"

module gale.core;

import std;
import nlohmann.json;

#include "lr_proxy_internal.h"

namespace gale {
using namespace proxy_detail;

void ProxyServer::Impl::registerApiRoutes() {
    auto &srv = *server;
// ── OpenAI surface ──────────────────────────────────────────────────────

const auto pipeline = [this](const h::Request &req, h::Response &res, std::string_view kind,
                             const MediaRequest *multipart = nullptr) {
    active_requests.fetch_add(1, std::memory_order_relaxed);
    try {
        serveJson(req, res, kind, multipart);
    } catch (...) {
        // A throw before finish() would otherwise leak the counter and make
        // the console report a permanently busy server.
        releaseInFlight();
        throw;
    }
};

srv.Post("/v1/chat/completions",
            [pipeline](const h::Request &req, h::Response &res) { pipeline(req, res, "chat"); });
// A few clients drop the /v1. Same handler, so behaviour cannot diverge
// between the two spellings.
srv.Post("/chat/completions",
            [pipeline](const h::Request &req, h::Response &res) { pipeline(req, res, "chat"); });
srv.Post("/v1/embeddings", [pipeline](const h::Request &req, h::Response &res) {
    pipeline(req, res, "embeddings");
});
srv.Post("/v1/completions",
            [pipeline](const h::Request &req, h::Response &res) { pipeline(req, res, "chat"); });
srv.Post("/v1/responses", [pipeline](const h::Request &req, h::Response &res) {
    pipeline(req, res, "responses");
});
srv.Post("/responses", [pipeline](const h::Request &req, h::Response &res) {
    pipeline(req, res, "responses");
});

// Read MIME incrementally into bounded ordered parts. httplib's ordinary
// handler separates fields/files, losing their interleaving and raw body.
// The content reader preserves duplicate image[] / timestamp fields and
// all part headers while sharing the JSON pipeline's admission point.
for (const char *path : {"/v1/audio/transcriptions", "/v1/audio/translations",
                         "/v1/audio/speech", "/v1/images/generations",
                         "/v1/images/edits", "/v1/images/variations"}) {
    srv.Post(path, [pipeline](const h::Request &req, h::Response &res,
                                const h::ContentReader &reader) {
        const std::string_view kind = startsWith(req.path, "/v1/audio/") ? "audio" : "images";
        const bool multipart_only = req.path == "/v1/audio/transcriptions" ||
                                    req.path == "/v1/audio/translations" ||
                                    req.path == "/v1/images/variations";
        const bool json_only = req.path == "/v1/audio/speech" ||
                               req.path == "/v1/images/generations";
        if ((multipart_only && !req.is_multipart_form_data()) ||
            (json_only && req.is_multipart_form_data())) {
            sendError(res, 415, multipart_only ? "multipart/form-data is required" : "application/json is required");
            return;
        }
        if (req.is_multipart_form_data()) {
            auto media = readMediaMultipart(reader);
            if (!media) {
                sendError(res, res.status == 413 ? 413 : 400, media.error());
                return;
            }
            pipeline(req, res, kind, &*media);
        } else {
            h::Request buffered = req;
            if (!reader([&](const char *data, std::size_t size) {
                    if (size > kMaxRequestBody - buffered.body.size()) return false;
                    buffered.body.append(data, size);
                    return true;
                })) {
                sendError(res, res.status == 413 ? 413 : 400, "could not read media request");
                return;
            }
            pipeline(buffered, res, kind);
        }
    });
}

// Anthropic Messages API
srv.Post("/v1/messages", [pipeline](const h::Request &req, h::Response &res) {
    pipeline(req, res, "anthropic");
});
srv.Post("/messages", [pipeline](const h::Request &req, h::Response &res) {
    pipeline(req, res, "anthropic");
});

// Google Gemini API
srv.Post(R"(/v1beta/models/(.*?):generateContent)", [pipeline](const h::Request &req, h::Response &res) {
    pipeline(req, res, "gemini");
});
srv.Post(R"(/v1/models/(.*?):generateContent)", [pipeline](const h::Request &req, h::Response &res) {
    pipeline(req, res, "gemini");
});
srv.Post(R"(/v1beta/models/(.*?):streamGenerateContent)", [pipeline](const h::Request &req, h::Response &res) {
    pipeline(req, res, "gemini_stream");
});
srv.Post(R"(/v1/models/(.*?):streamGenerateContent)", [pipeline](const h::Request &req, h::Response &res) {
    pipeline(req, res, "gemini_stream");
});

srv.Get("/v1beta/models", [this](const h::Request &, h::Response &res) {
    const AppConfig cfg = snapshotConfig();
    json models = json::array();
    for (const auto &name : cfg.logicalModels()) {
        json item = json::object();
        item["name"] = "models/" + name;
        item["version"] = "001";
        item["displayName"] = name;
        item["description"] = "Gale model " + name;
        item["supportedGenerationMethods"] = json::array({"generateContent", "streamGenerateContent", "countTokens"});
        models.push_back(std::move(item));
    }
    res.status = 200;
    res.set_content(dumpJson(json{{"models", std::move(models)}}), "application/json");
});

const auto modelsListHandler = [this](const h::Request &, h::Response &res) {
    const AppConfig cfg = snapshotConfig();
    json data = json::array();
    for (const auto &name : cfg.logicalModels()) {
        json item = json::object();
        item["id"] = name;
        item["object"] = "model";
        item["owned_by"] = "gale";
        if (const RouteConfig *route = cfg.route(name); route != nullptr) {
            json hops = json::array();
            for (const auto &target : route->targets) {
                std::string label = !target.group.empty() ? ("@" + target.group)
                                  : !target.route.empty() ? ("route:" + target.route)
                                                          : target.provider;
                if (!target.model.empty()) {
                    label += ":" + target.model;
                }
                hops.push_back(std::move(label));
            }
            json meta = {{"kind", "route"},
                         {"targets", std::move(hops)},
                         {"enabled", route->enabled}};
            if (!route->policy.empty()) {
                meta["policy"] = route->policy;
            }
            item["gale"] = std::move(meta);
        }
        data.push_back(std::move(item));
    }
    res.status = 200;
    res.set_content(dumpJson(json{{"object", "list"}, {"data", std::move(data)}}),
                    "application/json");
};
srv.Get("/v1/models", modelsListHandler);
srv.Get("/models", modelsListHandler);

const auto modelDetailHandler = [this](const h::Request &req, h::Response &res) {
    const AppConfig cfg = snapshotConfig();
    const std::string name = req.matches[1];
    const auto known = cfg.logicalModels();
    if (std::ranges::find(known, name) == known.end() && cfg.matchRoute(name) == nullptr) {
        sendError(res, 404, std::format("unknown model `{}`", name), "invalid_request_error",
                  "model_not_found");
        return;
    }
    res.status = 200;
    res.set_content(
        dumpJson(json{{"id", name}, {"object", "model"}, {"owned_by", "gale"}}),
        "application/json");
};
srv.Get(R"(/v1/models/(.+))", modelDetailHandler);
srv.Get(R"(/models/(.+))", modelDetailHandler);

srv.Get("/health", [](const h::Request &, h::Response &res) {
    res.status = 200;
    res.set_content(R"({"status":"ok"})", "application/json");
});
srv.Get("/health/live", [](const h::Request &, h::Response &res) {
    // Deliberately the same answer as /health: liveness asks whether the
    // process is alive, and a process that can answer this is.
    res.status = 200;
    res.set_content(R"({"status":"ok"})", "application/json");
});
srv.Get("/health/ready", [this](const h::Request &, h::Response &res) {
    // Readiness asks the different question: can this instance actually
    // serve a request? A listener with no enabled relay can accept a
    // connection and still cannot answer anything, and telling a load
    // balancer it is ready would be telling it to send work here to fail.
    const AppConfig cfg = snapshotConfig();
    const bool running = this->running.load();
    const bool has_relay = std::ranges::any_of(cfg.providers, [](const ProviderConfig &p) {
        return p.enabled;
    });
    const bool ready = running && has_relay;
    json body = json::object();
    body["status"] = ready ? "ready" : "not_ready";
    body["running"] = running;
    body["enabled_relays"] = has_relay;
    if (!ready) {
        body["reason"] = running ? "no enabled relay can serve a request"
                                 : "the listener is not accepting requests";
    }
    res.status = ready ? 200 : 503;
    res.set_content(dumpJson(body), "application/json");
});
}

} // namespace gale
