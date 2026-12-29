#pragma once

#include "core/config.hpp"
#include "core/paths.hpp"
#include "core/resolve.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace miniexpand {

struct MutationResult {
    bool ok = false;
    bool notFound = false;
    bool usageError = false;
    std::string error;
    std::shared_ptr<const ResolvedSnapshot> snapshot;
};

struct ResetOptions {
    bool resetBothStateDirs = true;
    // Optional override; if nullopt, uses base.runtime.recoverySnapshot settings (default disabled).
    std::optional<bool> enableRecoverySnapshot;
    std::optional<int> maxRecoverySnapshots;
};

struct ResetResult {
    bool ok = false;
    size_t discardedChanges = 0;
    uint64_t newRevision = 0;
    std::string newToken;
    std::vector<std::filesystem::path> recoveryFiles;
    std::string error;
};

using OverrideMutator = std::function<MutationResult(const BaseConfig &base, OverridesConfig &overrides)>;

// Loads and validates base config + active overrides under shared flock.
// Never throws; fails closed to base (or empty disabled snapshot if base invalid).
std::shared_ptr<const ResolvedSnapshot> loadSnapshot(const PathOverrides &pathOverrides = {});

// Validates a standalone base config JSON file.
ParseResult<BaseConfig> loadAndValidateBaseConfig(const std::filesystem::path &configFile);

// Performs locked read-modify-write mutation on overrides.json with fsync + atomic rename.
MutationResult mutateOverrides(
    const PathOverrides &pathOverrides,
    const OverrideMutator &mutator);

// Atomically clears overrides, generates a fresh random activation token, and publishes both under flock.
// Optionally writes a private (0700 dir / 0600 file) bounded recovery snapshot BEFORE clearing overrides;
// if enabled recovery snapshot writing fails, aborts reset leaving overrides and token untouched.
ResetResult resetOverridesAtomic(
    const PathOverrides &pathOverrides,
    const ResetOptions &options);

// Convenience overload preserving existing call sites (recovery controlled by base config, default false).
ResetResult resetOverridesAtomic(
    const PathOverrides &pathOverrides,
    bool resetBothStateDirs = true);

// Generates a 128-bit hex random token from /dev/urandom.
std::string generateActivationToken();

// Writes bytes atomically to path using temp file in same directory, mode 0600, fsync, rename, dir fsync.
bool atomicWriteFile(
    const std::filesystem::path &path,
    std::string_view content,
    int mode,
    std::string *errorOut = nullptr);

// Reads an entire file into string; returns nullopt on error (missing or unreadable).
std::optional<std::string> readFileString(
    const std::filesystem::path &path,
    std::string *errorOut = nullptr,
    bool *missingOut = nullptr);

// Checks directory (0700) and file (0600) permissions; returns diagnostics if overly permissive.
std::vector<std::string> inspectStatePermissions(const std::filesystem::path &stateDir);

// Linux inotify watcher monitoring parent directories of config.json and overrides.json (and symlink ancestors).
// Zero polling: integrate fd() with Fcitx5 EventLoop::addIOEvent or Qt QSocketNotifier.
class DirectoryWatcher {
public:
    DirectoryWatcher();
    ~DirectoryWatcher();
    DirectoryWatcher(const DirectoryWatcher &) = delete;
    DirectoryWatcher &operator=(const DirectoryWatcher &) = delete;

    bool init(const std::vector<std::filesystem::path> &targetFiles, std::string *errorOut = nullptr);
    int fd() const { return fd_; }

    // Drains pending inotify events; returns true if any watched target/dir changed.
    // Automatically re-arms watches after directory replacement/deletion.
    bool consumeEvents();

    // Manually re-registers all watches (safe to call after reload or path change).
    void rearm();

private:
    void clearWatches();
    void addWatchPath(const std::filesystem::path &dir);

    int fd_ = -1;
    std::vector<std::filesystem::path> targetFiles_;
    std::vector<int> watchDescriptors_;
};

} // namespace miniexpand
