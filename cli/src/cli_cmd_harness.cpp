#include <CLI/CLI.hpp>
#include <cstdlib>
#include <fstream>
#ifdef _WIN32
#include <process.h>
#else
#include <cerrno>
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "cli_context.hpp"
#include "cli_ui.hpp"

import gale.core;
import nlohmann.json;

#include "cli_core.hpp"
#include "cli_json.hpp"

namespace lrcli {
namespace {

using gale::i18n::tr;
using json = nlohmann::json;

bool setChildEnv(const char *name, const std::string &value) {
#ifdef _WIN32
    return _wputenv_s(gale::pathFromUtf8(name).c_str(), gale::pathFromUtf8(value).c_str()) == 0;
#else
    return value.empty() ? ::unsetenv(name) == 0 : ::setenv(name, value.c_str(), 1) == 0;
#endif
}

#ifdef _WIN32
// The Windows C runtime joins spawn arguments into a single command line.
std::wstring quoteWindowsArg(std::wstring_view arg) {
    std::wstring out{L"\""};
    std::size_t slashes = 0;
    for (wchar_t ch : arg) {
        if (ch == L'\\') {
            ++slashes;
            continue;
        }
        out.append(ch == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        out += ch;
        slashes = 0;
    }
    out.append(slashes * 2, L'\\');
    out += L'"';
    return out;
}
#endif

std::optional<int> launchHarness(const std::vector<std::string> &args) {
#ifdef _WIN32
    const auto executable = gale::pathFromUtf8(args.front()).native();
    std::vector<std::wstring> quoted;
    for (const auto &arg : args) quoted.push_back(quoteWindowsArg(gale::pathFromUtf8(arg).native()));
    std::vector<const wchar_t *> argv;
    for (const auto &arg : quoted) argv.push_back(arg.c_str());
    argv.push_back(nullptr);
    const auto status = _wspawnvp(_P_WAIT, executable.c_str(), argv.data());
    return status == -1 ? std::nullopt : std::optional{static_cast<int>(status)};
#else
    std::vector<char *> argv;
    for (const auto &arg : args) argv.push_back(const_cast<char *>(arg.c_str()));
    argv.push_back(nullptr);
    const pid_t child = ::fork();
    if (child < 0) return std::nullopt;
    if (child == 0) {
        ::execvp(argv.front(), argv.data());
        ::_exit(errno == ENOENT ? 127 : 126);
    }
    const auto previous = std::signal(SIGINT, SIG_IGN);
    int status = 0;
    pid_t result;
    do {
        result = ::waitpid(child, &status, 0);
    } while (result < 0 && errno == EINTR);
    if (previous != SIG_ERR) std::signal(SIGINT, previous);
    if (result < 0) return std::nullopt;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
#endif
}

struct PiExtension {
    std::filesystem::path directory;

    ~PiExtension() {
        if (directory.empty()) return;
        std::error_code error;
        std::filesystem::remove_all(directory, error);
    }

    std::filesystem::path create(const std::string &url, const std::string &model) {
        std::error_code error;
        const auto temp = std::filesystem::temp_directory_path(error);
        if (error) return {};
        const auto candidate = temp / ("gale-pi-" + gale::hexId(16));
        if (!std::filesystem::create_directory(candidate, error)) return {};
        directory = candidate;
        const auto path = directory / "gale.mjs";
        std::ofstream out{path, std::ios::binary};
        const json model_info = {{"type", "chat"}, {"id", model}, {"name", model},
            {"reasoning", false}, {"input", {"text"}}, {"contextWindow", 32000}, {"maxTokens", 4096},
            {"cost", {{"input", 0}, {"output", 0}, {"cacheRead", 0}, {"cacheWrite", 0}}}};
        const json provider = {{"name", "Gale"}, {"baseUrl", url}, {"apiKey", "$GALE_HARNESS_TOKEN"},
            {"api", "openai-completions"}, {"models", json::array({model_info})}};
        out << "export default function (pi) { pi.registerProvider('gale', "
            << dumpJson(provider) << "); }\n";
        out.close();
        return out ? path : std::filesystem::path{};
    }
};

void runHarness(Context &ctx, std::string_view client, const std::string &model,
                const std::vector<std::string> &forwarded) {
    const auto fail = [&](std::string_view message, int code = kExitConfig) {
        printError(std::string{tr(message)});
        ctx.exitCode = code;
    };
    if (gale::trim(model).empty() || model.contains('*') ||
        std::ranges::any_of(model, [](unsigned char ch) { return ch < 0x20 || ch == 0x7f; })) {
        fail("Choose a concrete Gale model ID");
        return;
    }
    const auto store = loadStore(ctx);
    if (!store) {
        ctx.exitCode = kExitConfig;
        return;
    }
    const auto url = gale::runningServerBaseUrl(store->config().server, store->path());
    if (!url) {
        fail("Could not find the Gale endpoint. Start Gale first.");
        return;
    }
    const char *provided = std::getenv("GALE_API_KEY");
    if (!store->config().server.api_key.empty() && (provided == nullptr || *provided == '\0')) {
        fail("Set GALE_API_KEY to the Gale gateway key before starting a harness");
        return;
    }
    const std::string token = store->config().server.api_key.empty() ? "gale-local" : provided;
    if (!setChildEnv("GALE_HARNESS_TOKEN", token)) {
        fail("Could not prepare the harness environment", kExitFail);
        return;
    }

    const std::string v1 = *url + "/v1";
    std::vector<std::string> args;
    PiExtension extension;
    if (client == "codex") {
        const json endpoint = v1;
        args = {"codex", "-c", "model_provider=\"gale\"", "-c",
                "model_providers.gale={name=\"Gale\",wire_api=\"responses\",env_key=\"GALE_HARNESS_TOKEN\",base_url=" +
                    dumpJson(endpoint) + "}",
                "-c", "model=" + dumpJson(json(model))};
    } else if (client == "claude") {
        if (!setChildEnv("ANTHROPIC_BASE_URL", *url) ||
            !setChildEnv("ANTHROPIC_API_KEY", "") ||
            !setChildEnv("ANTHROPIC_AUTH_TOKEN", token) ||
            !setChildEnv("ANTHROPIC_MODEL", model) ||
            !setChildEnv("ANTHROPIC_DEFAULT_HAIKU_MODEL", model) ||
            !setChildEnv("ANTHROPIC_DEFAULT_SONNET_MODEL", model) ||
            !setChildEnv("ANTHROPIC_DEFAULT_OPUS_MODEL", model)) {
            fail("Could not prepare the harness environment", kExitFail);
            return;
        }
        args = {"claude", "--model", model};
    } else if (client == "opencode") {
        const json provider = {{"name", "Gale"}, {"env", {"GALE_HARNESS_TOKEN"}},
            {"package", "@opencode/ai/providers/openai-compatible"}, {"settings", {{"baseURL", v1}}},
            {"models", {{model, {{"name", model}}}}}};
        if (!setChildEnv("OPENCODE_CONFIG_CONTENT", dumpJson(json{{"providers", {{"gale", provider}}}, {"model", "gale/" + model}}))) {
            fail("Could not prepare the harness environment", kExitFail);
            return;
        }
        args = {"opencode", "--standalone"};
    } else {
        const auto path = extension.create(v1, model);
        if (path.empty()) {
            fail("Could not create the temporary Pi provider", kExitFail);
            return;
        }
        args = {"pi", "--extension", gale::pathToUtf8(path), "--provider", "gale", "--model", model};
    }
    auto first = forwarded.begin();
    if (first != forwarded.end() && *first == "--") ++first;
    args.insert(args.end(), first, forwarded.end());
    const auto status = launchHarness(args);
    if (!status || *status == 126 || *status == 127)
        fail("Could not launch the harness. Check that it is installed and on PATH.", status.value_or(kExitFail));
    else
        ctx.exitCode = *status;
}

} // namespace

void register_harness(CLI::App &root, Context &ctx) {
    auto *harness = root.add_subcommand("harness", std::string{tr("Launch a coding harness through Gale")});
    harness->require_subcommand(1);
    for (const auto *name : {"pi", "codex", "claude", "opencode"}) {
        auto *command = harness->add_subcommand(name, std::string{tr("Configure and launch for this session")});
        auto model = std::make_shared<std::string>();
        command->add_option("--model", *model, std::string{tr("Model ID exposed by Gale")})->required();
        command->prefix_command();
        command->callback([&, command, name, model] { runHarness(ctx, name, *model, command->remaining()); });
    }
}

} // namespace lrcli
