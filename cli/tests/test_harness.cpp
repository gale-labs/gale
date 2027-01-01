#include <fstream>
#include <string>

#include "lr_test_check.h"

import gale.core;
import nlohmann.json;
import tomlplusplus;

#include "../../shared/harness_config.hpp"

int main() {
    namespace fs = std::filesystem;
    const auto tmp = fs::temp_directory_path() / ("gale-harness-unit-" + gale::hexId(6));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);
    struct Cleanup {
        fs::path dir;
        ~Cleanup() {
            std::error_code clean_ec;
            std::filesystem::remove_all(dir, clean_ec);
        }
    } cleanup{tmp};

    LR_GROUP("harness summary redacts existing secrets and summarizes owned keys");
    {
        const auto gale_cfg = tmp / "gale.json";
        const auto claude_cfg = tmp / "claude.json";
        {
            std::ofstream out{claude_cfg, std::ios::binary};
            out << R"({"env":{"ANTHROPIC_AUTH_TOKEN":"sk-super-secret-existing"}})";
        }
        const auto plan = gale_harness::prepare("claude", gale::pathToUtf8(claude_cfg),
                                                "http://127.0.0.1:8787", {"claude-sonnet-4-6"},
                                                true, gale_cfg);
        LR_CHECK_MSG(plan.has_value(), plan ? "" : std::string{plan.error()});
        if (plan) {
            bool saw_base = false;
            bool saw_redacted_token = false;
            for (const auto &entry : plan->summary) {
                LR_CHECK_MSG(entry.value.find("sk-super-secret-existing") == std::string::npos,
                             entry.value);
                if (entry.key == "ANTHROPIC_BASE_URL") {
                    saw_base = (entry.value == "http://127.0.0.1:8787");
                }
                if (entry.key == "ANTHROPIC_AUTH_TOKEN") {
                    saw_redacted_token = (entry.value == "<preserved>");
                }
            }
            LR_CHECK(saw_base && saw_redacted_token);

            LR_GROUP("concurrent .gale-lock aborts saveHarnessFile without mutating target");
            auto lock_dir = claude_cfg;
            lock_dir += ".gale-lock";
            fs::create_directories(lock_dir, ec);
            const auto contended = gale_harness::apply(*plan);
            LR_CHECK(!contended.has_value());
            if (!contended) {
                LR_CHECK_EQ(contended.error(),
                            std::string_view{"The harness configuration is being written by another Gale process"});
            }
            fs::remove_all(lock_dir, ec);

            const auto saved = gale_harness::apply(*plan);
            LR_CHECK_MSG(saved.has_value() && saved->changed && !saved->backup.empty(),
                         saved ? "saved" : std::string{saved.error()});
        }
    }

    LR_GROUP("model choices follow the advertised order and batch validation is all-or-nothing");
    {
        const auto ids = gale_harness::modelChoices({"*", "", "b", "a", "b", "wild-*", "\n", "x\ty"});
        LR_CHECK_MSG((ids == std::vector<std::string>{"b", "a"}), std::format("{} choices", ids.size()));
        const auto file = tmp / "batch.json";
        const auto prepare = [&](std::string_view client, const std::vector<std::string> &models) {
            return gale_harness::prepare(client, gale::pathToUtf8(file), "http://127.0.0.1:8787",
                                         models, false, tmp / "gale.json");
        };
        for (const auto *client : {"codex", "claude"}) {
            LR_CHECK_MSG(!prepare(client, ids), client);
        }
        LR_CHECK_MSG(!prepare("pi", {}), "empty batch accepted");
        LR_CHECK_MSG(!prepare("pi", {"b", "a*"}), "wildcard batch accepted");
        const std::string malformed = R"({"providers":{"gale":{"models":{"a":false}}}})";
        std::ofstream{file, std::ios::binary} << malformed;
        const auto invalid = prepare("opencode", ids);
        LR_CHECK_MSG(!invalid, "malformed second model did not abort the merge");
        std::ifstream input{file, std::ios::binary};
        const std::string actual{std::istreambuf_iterator<char>{input}, {}};
        LR_CHECK_EQ(actual, malformed);
    }

    LR_GROUP("restore verifies both files and preserves exact snapshot bytes");
    {
        const auto file = tmp / "editor.jsonc";
        const auto source = tmp / "editor.jsonc.gale-backup-abcdef123456";
        const auto restore = [&] {
            return gale_harness::prepareRestore("opencode", gale::pathToUtf8(file), tmp / "gale.json");
        };
        const std::string before = "{// keep\r\n\"model\":\"old\",}\r\n";
        std::ofstream{file} << "{}";
        std::ofstream{source} << "not-json";
        LR_CHECK_MSG(!restore(), "invalid JSONC accepted");
        std::ofstream{source, std::ios::binary} << before;
        std::ofstream{tmp / "editor.jsonc.gale-backup-not-a-snapshot"} << "bad";
        const auto preview = restore();
        LR_CHECK_MSG(preview && preview->backups.size() == 1 && preview->updated == before,
                     preview ? "wrong preview" : std::string{preview.error()});
        if (preview) {
            std::ofstream{source} << "{}";
            LR_CHECK_MSG(!gale_harness::apply(*preview), "source was changed");
            std::ofstream{source, std::ios::binary} << before;
            std::ofstream{file} << "{\"changed\":true}";
            LR_CHECK_MSG(!gale_harness::apply(*preview), "target was changed");
            fs::remove(file, ec);
            const auto missing = restore();
            LR_CHECK_MSG(missing && gale_harness::apply(*missing) && gale_harness::readRegularFile(file) == before,
                         "missing target was not recreated byte-for-byte");
            fs::remove(source, ec);
            fs::create_symlink(file, source, ec);
            if (!ec) LR_CHECK_MSG(!restore(), "symlink backup accepted");
        }
    }

    LR_GROUP("first-time harness creation publishes cleanly and refuses concurrent creation");
    {
        const auto gale_cfg = tmp / "gale.json";
        const auto fresh_cfg = tmp / "fresh-pi.json";
        const auto plan = gale_harness::prepare("pi", gale::pathToUtf8(fresh_cfg),
                                                "http://127.0.0.1:8787", {"gpt-4o"},
                                                false, gale_cfg);
        LR_CHECK_MSG(plan.has_value() && !plan->exists && plan->wouldChange(), "fresh plan prepared");
        if (plan) {
            {
                std::ofstream intruder{fresh_cfg, std::ios::binary};
                intruder << R"({"providers":{}})";
            }
            const auto raced = gale_harness::apply(*plan);
            LR_CHECK(!raced.has_value());
            if (!raced) {
                LR_CHECK_EQ(raced.error(),
                            std::string_view{"The harness configuration changed while it was being read"});
            }
            fs::remove(fresh_cfg, ec);
            const auto saved = gale_harness::apply(*plan);
            LR_CHECK_MSG(saved.has_value() && saved->changed && fs::is_regular_file(fresh_cfg, ec),
                         saved ? "created" : std::string{saved.error()});
        }
    }

    return LR_SUMMARY("test_harness");
}
