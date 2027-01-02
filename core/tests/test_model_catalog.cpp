// Match against local snapshots only. Never contact models.dev in a test.
#include "lr_test_check.h"

import gale.core;

namespace {
struct Snapshot {
    const std::filesystem::path path = std::filesystem::temp_directory_path() /
                                       ("gale-model-catalog-" + gale::hexId(6) + ".json");
    lr_test::EnvGuard file{"GALE_MODELS_DEV_FILE"};

    Snapshot() { file.assign(gale::pathToUtf8(path)); }
    ~Snapshot() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
    void write(std::string_view text) const {
        std::ofstream out{path, std::ios::binary | std::ios::trunc};
        out << text;
        out.close();
        LR_CHECK_MSG(out, gale::pathToUtf8(path));
    }
};

gale::ModelCatalog lookup(const std::vector<std::string> &ids) {
    auto result = gale::lookupModelsDev(ids);
    LR_CHECK_MSG(result, result ? "" : result.error());
    return result ? std::move(*result) : gale::ModelCatalog{};
}

void expectFailure() {
    const auto result = gale::lookupModelsDev({"gpt-4o"});
    LR_CHECK_MSG(!result, "invalid override returned a catalog");
    if (!result) LR_CHECK_EQ(result.error(), "Could not load the models.dev catalog");
}
} // namespace

int main() {
    Snapshot snapshot;
    LR_GROUP("Qualified and native IDs beat resellers; return only the exact caller keys");
    snapshot.write(R"({
        "openai":{"id":"openai","models":{"gpt-4o":{
            "id":"gpt-4o","name":"GPT-4o","reasoning":false,"tool_call":true,
            "limit":{"context":128000,"output":16384},
            "modalities":{"input":["text","image","pdf"],"output":["text"]},
            "cost":{"input":2.5,"output":10,"cache_read":1.25,"cache_write":0},
            "experimental":{"modes":{"fast":{"cost":{"input":99}}}}
        }}},
        "anthropic":{"models":{"claude-sonnet-4-6":{"name":"Claude"}}},
        "google":{"models":{"gemini-2.5-pro":{"name":"Gemini"}}},
        "deepseek":{"models":{"deepseek-v4-pro":{"name":"DeepSeek"}}},
        "openrouter":{"models":{"openai/gpt-4o":{"name":"Routed"},"vendor/sub":{"name":"Nested"}}},
        "aaa":{"models":{"gpt-4o":{"name":"Other","cost":{"input":0,"output":1}},
            "claude-sonnet-4-6":{"name":"Other"},"gemini-2.5-pro":{"name":"Other"},
            "deepseek-v4-pro":{"name":"Other"},"shared":{"name":"A"},"only":{"reasoning":true}}},
        "zzz":{"models":{"gpt-4o":{"name":"Third"},"shared":{"name":"Z"}}}
    })");
    auto models = lookup({"gpt-4o", "openai/gpt-4o", "aaa/gpt-4o", "openrouter/openai/gpt-4o",
                          "claude-sonnet-4-6", "gemini-2.5-pro", "deepseek-v4-pro", "aaa/shared",
                          "vendor/sub", "only", "only", "shared", "GPT-4O", "unknown/gpt-4o", "sub",
                          "gpt-4o-2024-11-20", "gpt-4o ", "gpt-*", "*", ""});
    LR_CHECK_EQ(models.size(), 10);
    LR_CHECK_EQ(models["openai/gpt-4o"].name, "GPT-4o");
    LR_CHECK_EQ(models["openrouter/openai/gpt-4o"].name, "Routed");
    LR_CHECK_EQ(models["claude-sonnet-4-6"].name, "Claude");
    LR_CHECK_EQ(models["gemini-2.5-pro"].name, "Gemini");
    LR_CHECK_EQ(models["deepseek-v4-pro"].name, "DeepSeek");
    LR_CHECK_EQ(models["aaa/shared"].name, "A");
    LR_CHECK_EQ(models["vendor/sub"].name, "Nested");
    LR_CHECK_MSG(models["only"].reasoning == true, "missing unique model");
    LR_CHECK_MSG(models["aaa/gpt-4o"].price_in == 0, "free provider price was lost");

    LR_GROUP("Keep false, zero and missing distinct; read base prices, not experimental modes");
    const auto &gpt = models["gpt-4o"];
    LR_CHECK_EQ(gpt.name, "GPT-4o");
    LR_CHECK_EQ(gpt.context.value_or(-1), 128000);
    LR_CHECK_EQ(gpt.output.value_or(-1), 16384);
    LR_CHECK_MSG(gpt.reasoning == false && gpt.tool_call == true, gpt.name);
    LR_CHECK_MSG((gpt.inputs == std::vector<std::string>{"text", "image", "pdf"}), gpt.name);
    LR_CHECK_MSG(gpt.outputs == std::vector<std::string>{"text"}, gpt.name);
    LR_CHECK_MSG(gpt.price_in == 2.5 && gpt.price_out == 10, gpt.name);
    LR_CHECK_MSG(gpt.cache_read == 1.25 && gpt.cache_write == 0, gpt.name);
    LR_CHECK_MSG(!models["only"].price_in && !models["only"].tool_call, "missing values became defaults");

    LR_GROUP("A changed override is read afresh; ignore unsafe strings and malformed fields");
    snapshot.write(R"({"openai":{"models":{
        "gpt-4o":{"name":"{file:/tmp/untrusted}","reasoning":"false","tool_call":1,
                  "cost":{"input":-1,"output":1e90,"cache_read":true,"cache_write":"2"},
                  "limit":{"context":18446744073709551615,"output":0.5},
                  "modalities":{"input":["text",0,"text","{env:KEY}","audio","video"],"output":"text"}},
        "bad":{"name":"Name\u001b[2J","limit":{"context":200,"output":300}},
        "zero":{"name":"Zero","limit":{"context":0,"output":-1}},
        "other":{"id":"renamed","name":"Alias"},"gpt-*":{"name":"Glob"},"bad?":{"name":"Glob"},
        "null":null,"empty":{},"wrong":{"cost":"free","limit":[],"modalities":false}
    }},"invalid":{"models":[]},"fake":{"id":"openai","models":{"fake-id":{"name":"Fake"}}}})");
    auto filtered = lookup({"gpt-4o", "bad", "zero", "other", "renamed", "gpt-*", "bad?", "null",
                            "empty", "wrong", "fake-id"});
    LR_CHECK_EQ(filtered.size(), 3);
    const auto &changed = filtered["gpt-4o"];
    LR_CHECK_EQ(changed.name, "");
    LR_CHECK_MSG(!changed.reasoning && !changed.tool_call, "accepted a non-boolean");
    LR_CHECK_MSG(!changed.context && !changed.output, "accepted a non-token count");
    LR_CHECK_MSG(!changed.price_in && !changed.price_out && !changed.cache_read && !changed.cache_write,
                 "accepted a malformed price");
    LR_CHECK_MSG((changed.inputs == std::vector<std::string>{"text", "audio", "video"}) && changed.outputs.empty(),
                 "unexpected input/output modalities");
    LR_CHECK_EQ(filtered["bad"].name, "");
    LR_CHECK_MSG(filtered["bad"].context == 200 && !filtered["bad"].output, "inconsistent token limits");
    LR_CHECK_MSG(!filtered["zero"].context && !filtered["zero"].output, "non-positive token limits");
    LR_CHECK_EQ(lookup({"not-found"}).size(), 0);

    LR_GROUP("Invalid, oversized and missing overrides fail closed with one stable error");
    for (const auto *bad : {"", "{", "[]", "{}", R"({"openai":{"models":false}})"}) {
        snapshot.write(bad);
        expectFailure();
    }
    // The large fixture is still valid JSON: only the size cap may reject it.
    std::string oversized = R"({"openai":{"models":{"gpt-4o":{"name":"Large"}}}})";
    oversized.resize(16 * 1024 * 1024 + 1, ' ');
    snapshot.write(oversized);
    expectFailure();
    snapshot.file.assign(gale::pathToUtf8(snapshot.path) + ".missing");
    expectFailure();
    LR_CHECK_EQ(lookup({}).size(), 0);
    return LR_SUMMARY("test_model_catalog");
}
