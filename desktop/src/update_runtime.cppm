export module gale.desktop.update_runtime;
import std;
import huxerui;
import gale.core;
import gale.desktop.logic;

using namespace huxerui;
using namespace lrdesktop;

// ── built-in self-update runtime ────────────────────────────────────────────
//
// Network checks and downloads run on a short-lived worker thread (never on the
// UI thread) and publish plain snapshots behind a mutex so HuxerUI only mutates
// State<T> from its own event loop.
export struct UpdateSnapshot {
    bool checking = false;
    bool installing = false;
    bool checked = false;
    bool applied = false;
    bool restart_required = false;
    std::uint64_t downloaded = 0;
    std::uint64_t total = 0;
    gale::UpdateInfo info;
    std::string staged_path;
    std::string status_message;
    std::string error;
    std::uint64_t generation = 0;
};

export struct UpdateRuntime {
    std::mutex mutex;
    UpdateSnapshot state;

    UpdateSnapshot snapshot() {
        std::scoped_lock lock{mutex};
        return state;
    }

    bool busy() {
        std::scoped_lock lock{mutex};
        return state.checking || state.installing;
    }
};

export struct UpdatePreferences {
    bool china_mirror = false;
    std::string channel = "every";
    std::string source = "auto";
    std::string mirror;
};

export void launchUpdateCheck(std::shared_ptr<UpdateRuntime> runtime, bool silent,
                       UpdatePreferences prefs = {}) {
    {
        std::scoped_lock lock{runtime->mutex};
        if (runtime->state.checking || runtime->state.installing) {
            return;
        }
        runtime->state.checking = true;
        if (!silent) {
            runtime->state.error.clear();
            runtime->state.status_message.clear();
        }
        ++runtime->state.generation;
    }
    std::thread([runtime = std::move(runtime), silent, prefs = std::move(prefs)] {
        gale::UpdateCheckOptions opts;
        opts.kind = gale::UpdateChannelKind::Desktop;
        opts.china_mirror = prefs.china_mirror;
        opts.channel = prefs.channel.empty() ? "every" : prefs.channel;
        opts.source = prefs.source.empty() ? "auto" : prefs.source;
        opts.mirror = prefs.mirror;
        auto result = gale::checkForUpdate(opts);
        std::scoped_lock lock{runtime->mutex};
        runtime->state.checking = false;
        if (result) {
            runtime->state.checked = true;
            runtime->state.info = std::move(*result);
            runtime->state.error.clear();
        } else if (!silent) {
            runtime->state.error = result.error();
        }
        ++runtime->state.generation;
    }).detach();
}

export void launchUpdateInstall(std::shared_ptr<UpdateRuntime> runtime,
                         gale::UpdateInfo info,
                         std::filesystem::path executable,
                         std::vector<std::string> relaunch_args,
                         std::string mirror_prefix = {}) {
    {
        std::scoped_lock lock{runtime->mutex};
        if (runtime->state.checking || runtime->state.installing) {
            return;
        }
        runtime->state.installing = true;
        runtime->state.applied = false;
        runtime->state.restart_required = false;
        runtime->state.downloaded = 0;
        runtime->state.total = info.asset.size;
        runtime->state.staged_path.clear();
        runtime->state.status_message.clear();
        runtime->state.error.clear();
        ++runtime->state.generation;
    }
    std::thread([runtime = std::move(runtime), info = std::move(info),
                 executable = std::move(executable),
                 relaunch_args = std::move(relaunch_args),
                 mirror_prefix = std::move(mirror_prefix)] {
        const std::filesystem::path download_dir = gale::defaultStateDir() / "updates";
        auto downloaded = gale::downloadAndVerifyUpdate(
            info, download_dir,
            [&runtime](std::uint64_t done, std::uint64_t total) {
                std::scoped_lock lock{runtime->mutex};
                runtime->state.downloaded = done;
                if (total > 0) {
                    runtime->state.total = total;
                }
                ++runtime->state.generation;
            },
            300, mirror_prefix);
        if (!downloaded) {
            std::scoped_lock lock{runtime->mutex};
            runtime->state.installing = false;
            runtime->state.error = downloaded.error();
            ++runtime->state.generation;
            return;
        }
        auto applied = gale::applyDesktopUpdate(
            downloaded->file_path, executable, relaunch_args, true);
        std::scoped_lock lock{runtime->mutex};
        runtime->state.installing = false;
        if (!applied) {
            runtime->state.error = applied.error();
            runtime->state.staged_path = gale::pathToUtf8(downloaded->file_path);
        } else {
            runtime->state.applied = applied->applied;
            runtime->state.restart_required = applied->restart_required;
            runtime->state.staged_path = gale::pathToUtf8(applied->staged_path);
            runtime->state.status_message = applied->message;
            if (!applied->applied) {
                runtime->state.error.clear();
            }
        }
        ++runtime->state.generation;
    }).detach();
}
