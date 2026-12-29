#include "core/state.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <random>
#include <set>
#include <sstream>

namespace miniexpand {

namespace {

std::string errnoStr(int err) {
    return std::strerror(err);
}

bool ensureSecureDir(const std::filesystem::path &dir, std::string *errorOut) {
    if (dir.empty()) {
        if (errorOut) *errorOut = "State directory path is empty";
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) {
        if (!std::filesystem::create_directories(dir, ec) && ec) {
            if (errorOut) *errorOut = "Failed to create directory " + dir.string() + ": " + ec.message();
            return false;
        }
    }
    if (!std::filesystem::is_directory(dir, ec)) {
        if (errorOut) *errorOut = "State path is not a directory: " + dir.string();
        return false;
    }
    if (::chmod(dir.c_str(), 0700) != 0) {
        if (errorOut) *errorOut = "Failed to set mode 0700 on " + dir.string() + ": " + errnoStr(errno);
        return false;
    }
    return true;
}

class FlockGuard {
public:
    FlockGuard() = default;
    ~FlockGuard() { unlock(); }
    FlockGuard(const FlockGuard &) = delete;
    FlockGuard &operator=(const FlockGuard &) = delete;

    bool lock(const std::filesystem::path &lockPath, bool exclusive, bool createDir, std::string *errorOut) {
        if (createDir) {
            if (!ensureSecureDir(lockPath.parent_path(), errorOut)) {
                return false;
            }
        }
        int flags = O_CLOEXEC | (exclusive ? (O_CREAT | O_RDWR) : O_RDONLY);
        fd_ = ::open(lockPath.c_str(), flags, 0600);
        if (fd_ < 0) {
            if (!exclusive && errno == ENOENT) {
                // No lock file yet means no state written yet; caller proceeds lock-free read.
                return true;
            }
            if (errorOut) *errorOut = "Failed to open lock file " + lockPath.string() + ": " + errnoStr(errno);
            return false;
        }
        if (exclusive) {
            (void)::fchmod(fd_, 0600);
        }
        const int op = exclusive ? LOCK_EX : LOCK_SH;
        while (::flock(fd_, op) != 0) {
            if (errno == EINTR) continue;
            if (errorOut) *errorOut = "flock failed on " + lockPath.string() + ": " + errnoStr(errno);
            ::close(fd_);
            fd_ = -1;
            return false;
        }
        return true;
    }

    void unlock() {
        if (fd_ >= 0) {
            (void)::flock(fd_, LOCK_UN);
            ::close(fd_);
            fd_ = -1;
        }
    }

private:
    int fd_ = -1;
};

std::string trimAscii(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return std::string(s);
}

bool writeAll(int fd, const char *data, size_t len, std::string *errorOut) {
    size_t written = 0;
    while (written < len) {
        ssize_t n = ::write(fd, data + written, len - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errorOut) *errorOut = "write failed: " + errnoStr(errno);
            return false;
        }
        written += static_cast<size_t>(n);
    }
    return true;
}

bool fsyncDir(const std::filesystem::path &dir) {
    int dfd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) return false;
    int rc = ::fsync(dfd);
    ::close(dfd);
    return rc == 0;
}

std::string utcTimestampCompact() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
    (void)::gmtime_r(&tt, &utc);
    std::ostringstream os;
    os << std::put_time(&utc, "%Y%m%dT%H%M%SZ");
    return os.str();
}

bool writeRecoverySnapshotAndPrune(
    const std::filesystem::path &stateDir,
    std::string_view rawOverridesJson,
    uint64_t prevRev,
    int maxSnapshots,
    std::filesystem::path &createdPathOut,
    std::string *errorOut) {
    const auto recoveryDir = stateDir / "recovery";
    if (!ensureSecureDir(recoveryDir, errorOut)) {
        return false;
    }

    const std::string suffix = generateActivationToken().substr(0, 8);
    const std::string name = "recovery-" + utcTimestampCompact() +
                             "-rev" + std::to_string(prevRev) +
                             "-" + suffix + ".json";
    const auto target = recoveryDir / name;
    if (!atomicWriteFile(target, rawOverridesJson, 0600, errorOut)) {
        return false;
    }
    createdPathOut = target;

    // Bounded retention: keep newest maxSnapshots recovery-*.json files.
    std::error_code ec;
    std::vector<std::filesystem::path> entries;
    for (const auto &entry : std::filesystem::directory_iterator(recoveryDir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const auto fname = entry.path().filename().string();
        if (fname.rfind("recovery-", 0) == 0 && entry.path().extension() == ".json") {
            entries.push_back(entry.path());
        }
    }
    std::sort(entries.begin(), entries.end());
    const size_t keep = static_cast<size_t>(std::max(1, maxSnapshots));
    if (entries.size() > keep) {
        const size_t removeCount = entries.size() - keep;
        for (size_t i = 0; i < removeCount; ++i) {
            std::filesystem::remove(entries[i], ec);
        }
        (void)fsyncDir(recoveryDir);
    }
    return true;
}

} // namespace

std::string generateActivationToken() {
    unsigned char buf[16] = {};
    bool gotEntropy = false;
    int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        size_t got = 0;
        while (got < sizeof(buf)) {
            ssize_t n = ::read(fd, buf + got, sizeof(buf) - got);
            if (n <= 0) {
                if (n < 0 && errno == EINTR) continue;
                break;
            }
            got += static_cast<size_t>(n);
        }
        ::close(fd);
        gotEntropy = (got == sizeof(buf));
    }
    if (!gotEntropy) {
        std::random_device rd;
        for (size_t i = 0; i < sizeof(buf); ++i) {
            buf[i] = static_cast<unsigned char>(rd() & 0xFFu);
        }
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(sizeof(buf) * 2);
    for (unsigned char b : buf) {
        out.push_back(kHex[(b >> 4) & 0xFu]);
        out.push_back(kHex[b & 0xFu]);
    }
    return out;
}

std::optional<std::string> readFileString(
    const std::filesystem::path &path,
    std::string *errorOut,
    bool *missingOut) {
    if (missingOut) *missingOut = false;
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT && missingOut) {
            *missingOut = true;
        }
        if (errorOut) *errorOut = "Failed to open " + path.string() + ": " + errnoStr(errno);
        return std::nullopt;
    }
    std::string content;
    char buf[8192];
    while (true) {
        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errorOut) *errorOut = "Failed to read " + path.string() + ": " + errnoStr(errno);
            ::close(fd);
            return std::nullopt;
        }
        if (n == 0) break;
        content.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    return content;
}

bool atomicWriteFile(
    const std::filesystem::path &path,
    std::string_view content,
    int mode,
    std::string *errorOut) {
    const auto parent = path.parent_path();
    if (parent.empty()) {
        if (errorOut) *errorOut = "Target file has no parent directory: " + path.string();
        return false;
    }

    std::string tmpl = (parent / (path.filename().string() + ".tmp.XXXXXX")).string();
    int fd = ::mkostemp(tmpl.data(), O_CLOEXEC);
    if (fd < 0) {
        if (errorOut) *errorOut = "mkostemp failed in " + parent.string() + ": " + errnoStr(errno);
        return false;
    }

    auto cleanup = [&]() {
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
        (void)::unlink(tmpl.c_str());
    };

    if (::fchmod(fd, static_cast<mode_t>(mode)) != 0) {
        if (errorOut) *errorOut = "fchmod failed: " + errnoStr(errno);
        cleanup();
        return false;
    }
    if (!writeAll(fd, content.data(), content.size(), errorOut)) {
        cleanup();
        return false;
    }
    if (::fsync(fd) != 0) {
        if (errorOut) *errorOut = "fsync failed: " + errnoStr(errno);
        cleanup();
        return false;
    }
    if (::close(fd) != 0) {
        fd = -1;
        if (errorOut) *errorOut = "close failed: " + errnoStr(errno);
        cleanup();
        return false;
    }
    fd = -1;

    if (::rename(tmpl.c_str(), path.c_str()) != 0) {
        if (errorOut) *errorOut = "rename failed: " + errnoStr(errno);
        cleanup();
        return false;
    }
    (void)fsyncDir(parent);
    return true;
}

ParseResult<BaseConfig> loadAndValidateBaseConfig(const std::filesystem::path &configFile) {
    ParseResult<BaseConfig> res;
    if (configFile.empty()) {
        res.error = "Config file path could not be resolved";
        return res;
    }
    std::string ioErr;
    bool missing = false;
    auto text = readFileString(configFile, &ioErr, &missing);
    if (!text.has_value()) {
        res.error = missing ? ("Base config not found: " + configFile.string()) : ioErr;
        return res;
    }
    return parseBaseConfigJson(*text);
}

std::shared_ptr<const ResolvedSnapshot> loadSnapshot(const PathOverrides &pathOverrides) {
    const Paths paths = resolvePaths(pathOverrides);
    std::vector<std::string> diagnostics;

    auto baseRes = loadAndValidateBaseConfig(paths.configFile);
    if (!baseRes.ok) {
        BaseConfig empty;
        empty.settings.enabled = false;
        diagnostics.push_back("Base config error: " + baseRes.error);
        OverridesConfig none;
        return std::make_shared<ResolvedSnapshot>(
            resolveSnapshot(empty, none, false, false, diagnostics));
    }

    const BaseConfig &base = baseRes.value;
    std::string stateDirErr;
    auto stateDir = selectActiveStateDir(paths, base.runtime.persistAcrossReboot, &stateDirErr);
    if (!stateDir.has_value()) {
        diagnostics.push_back(stateDirErr);
        OverridesConfig none;
        return std::make_shared<ResolvedSnapshot>(
            resolveSnapshot(base, none, true, false, diagnostics));
    }

    FlockGuard lock;
    std::string lockErr;
    if (!lock.lock(lockFileIn(*stateDir), false, false, &lockErr)) {
        diagnostics.push_back(lockErr);
        OverridesConfig none;
        return std::make_shared<ResolvedSnapshot>(
            resolveSnapshot(base, none, true, false, diagnostics));
    }

    // Read expected activation token if present
    std::optional<std::string> expectedToken;
    {
        bool missing = false;
        std::string tokErr;
        if (auto tokRaw = readFileString(tokenFileIn(*stateDir), &tokErr, &missing)) {
            std::string trimmed = trimAscii(*tokRaw);
            if (!trimmed.empty()) {
                expectedToken = std::move(trimmed);
            } else {
                diagnostics.push_back("activation.token is empty; ignoring overrides");
                OverridesConfig none;
                return std::make_shared<ResolvedSnapshot>(
                    resolveSnapshot(base, none, true, false, diagnostics));
            }
        } else if (!missing) {
            diagnostics.push_back("Failed to read activation.token: " + tokErr);
            OverridesConfig none;
            return std::make_shared<ResolvedSnapshot>(
                resolveSnapshot(base, none, true, false, diagnostics));
        }
    }

    // Read overrides.json if present
    bool ovMissing = false;
    std::string ovErr;
    auto ovText = readFileString(overridesFileIn(*stateDir), &ovErr, &ovMissing);
    if (!ovText.has_value()) {
        OverridesConfig clean;
        if (expectedToken.has_value()) {
            clean.activationToken = *expectedToken;
        }
        if (!ovMissing) {
            diagnostics.push_back("Failed to read overrides.json: " + ovErr);
            return std::make_shared<ResolvedSnapshot>(
                resolveSnapshot(base, clean, true, false, diagnostics));
        }
        return std::make_shared<ResolvedSnapshot>(
            resolveSnapshot(base, clean, true, true, diagnostics));
    }

    auto ovRes = parseOverridesJson(*ovText);
    if (!ovRes.ok) {
        diagnostics.push_back("Invalid overrides.json (failing closed to base): " + ovRes.error);
        OverridesConfig none;
        return std::make_shared<ResolvedSnapshot>(
            resolveSnapshot(base, none, true, false, diagnostics));
    }

    if (auto verr = validateOverridesAgainstBase(base, ovRes.value, expectedToken)) {
        diagnostics.push_back("Overrides validation failed (failing closed to base): " + *verr);
        OverridesConfig none;
        return std::make_shared<ResolvedSnapshot>(
            resolveSnapshot(base, none, true, false, diagnostics));
    }

    return std::make_shared<ResolvedSnapshot>(
        resolveSnapshot(base, ovRes.value, true, true, diagnostics));
}

MutationResult mutateOverrides(
    const PathOverrides &pathOverrides,
    const OverrideMutator &mutator) {
    MutationResult res;
    const Paths paths = resolvePaths(pathOverrides);

    auto baseRes = loadAndValidateBaseConfig(paths.configFile);
    if (!baseRes.ok) {
        res.usageError = true;
        res.error = "Base config invalid: " + baseRes.error;
        return res;
    }
    const BaseConfig &base = baseRes.value;

    if (!base.runtime.enable) {
        res.usageError = true;
        res.error = "Runtime mutations are disabled (runtime.enable = false)";
        return res;
    }

    std::string stateDirErr;
    auto stateDir = selectActiveStateDir(paths, base.runtime.persistAcrossReboot, &stateDirErr);
    if (!stateDir.has_value()) {
        res.error = stateDirErr;
        return res;
    }

    FlockGuard lock;
    std::string lockErr;
    if (!lock.lock(lockFileIn(*stateDir), true, true, &lockErr)) {
        res.error = lockErr;
        return res;
    }

    // Read or initialize activation token
    std::optional<std::string> expectedToken;
    bool needWriteToken = false;
    {
        bool missing = false;
        std::string tokErr;
        if (auto tokRaw = readFileString(tokenFileIn(*stateDir), &tokErr, &missing)) {
            std::string trimmed = trimAscii(*tokRaw);
            if (!trimmed.empty()) {
                expectedToken = std::move(trimmed);
            }
        } else if (!missing) {
            res.error = "Failed to read activation.token: " + tokErr;
            return res;
        }
    }

    OverridesConfig current;
    current.schemaVersion = kSchemaVersion;
    current.revision = 0;

    std::vector<std::string> diagnostics;
    bool ovMissing = false;
    std::string ovErr;
    auto ovText = readFileString(overridesFileIn(*stateDir), &ovErr, &ovMissing);
    if (ovText.has_value()) {
        auto parsed = parseOverridesJson(*ovText);
        if (parsed.ok) {
            auto verr = validateOverridesAgainstBase(base, parsed.value, expectedToken);
            if (!verr.has_value()) {
                current = std::move(parsed.value);
                if (!expectedToken.has_value()) {
                    expectedToken = current.activationToken;
                    needWriteToken = true;
                }
            } else {
                diagnostics.push_back("Resetting invalid/stale overrides before mutation: " + *verr);
                current.revision = parsed.value.revision;
            }
        } else {
            diagnostics.push_back("Resetting malformed overrides before mutation: " + parsed.error);
        }
    } else if (!ovMissing) {
        res.error = "Failed to read overrides.json: " + ovErr;
        return res;
    }

    if (!expectedToken.has_value()) {
        expectedToken = generateActivationToken();
        needWriteToken = true;
    }
    current.activationToken = *expectedToken;

    MutationResult mutRes = mutator(base, current);
    if (!mutRes.ok) {
        return mutRes;
    }

    pruneRedundantOverrides(base, current);

    if (auto verr = validateOverridesAgainstBase(base, current, expectedToken)) {
        res.usageError = true;
        res.error = *verr;
        return res;
    }

    current.schemaVersion = kSchemaVersion;
    current.activationToken = *expectedToken;
    current.revision += 1;

    std::string writeErr;
    if (needWriteToken) {
        if (!atomicWriteFile(tokenFileIn(*stateDir), *expectedToken + "\n", 0600, &writeErr)) {
            res.error = "Failed to write activation.token: " + writeErr;
            return res;
        }
    }

    const std::string serialized = serializeOverridesJson(current);
    if (!atomicWriteFile(overridesFileIn(*stateDir), serialized, 0600, &writeErr)) {
        res.error = "Failed to write overrides.json: " + writeErr;
        return res;
    }

    res.ok = true;
    res.snapshot = std::make_shared<ResolvedSnapshot>(
        resolveSnapshot(base, current, true, true, diagnostics));
    return res;
}

ResetResult resetOverridesAtomic(
    const PathOverrides &pathOverrides,
    bool resetBothStateDirs) {
    ResetOptions opts;
    opts.resetBothStateDirs = resetBothStateDirs;
    return resetOverridesAtomic(pathOverrides, opts);
}

ResetResult resetOverridesAtomic(
    const PathOverrides &pathOverrides,
    const ResetOptions &options) {
    ResetResult res;
    const Paths paths = resolvePaths(pathOverrides);

    auto baseRes = loadAndValidateBaseConfig(paths.configFile);
    const bool keepRecovery = options.enableRecoverySnapshot.value_or(
        baseRes.ok ? baseRes.value.runtime.recoverySnapshot.enable : false);
    const int maxRecovery = std::clamp(
        options.maxRecoverySnapshots.value_or(
            baseRes.ok ? baseRes.value.runtime.recoverySnapshot.maxSnapshots : 5),
        1, 100);

    std::vector<std::filesystem::path> dirsToReset;
    if (!paths.persistentStateDir.empty()) {
        dirsToReset.push_back(paths.persistentStateDir);
    }
    if (options.resetBothStateDirs && !paths.ephemeralStateDir.empty() &&
        paths.ephemeralStateDir != paths.persistentStateDir) {
        dirsToReset.push_back(paths.ephemeralStateDir);
    }
    if (!options.resetBothStateDirs && baseRes.ok && !baseRes.value.runtime.persistAcrossReboot) {
        dirsToReset.clear();
        if (!paths.ephemeralStateDir.empty()) {
            dirsToReset.push_back(paths.ephemeralStateDir);
        } else {
            res.error = "runtime.persistAcrossReboot is false, but XDG_RUNTIME_DIR is unset";
            return res;
        }
    }
    if (dirsToReset.empty()) {
        res.error = "No state directory could be resolved";
        return res;
    }

    const std::string newToken = generateActivationToken();
    size_t totalDiscarded = 0;
    uint64_t highestRevision = 0;

    for (const auto &dir : dirsToReset) {
        // For ephemeral dir during HM activation reset, skip creating if parent XDG_RUNTIME_DIR doesn't exist
        if (dir != paths.persistentStateDir && !std::filesystem::exists(dir.parent_path())) {
            continue;
        }

        FlockGuard lock;
        std::string lockErr;
        if (!lock.lock(lockFileIn(dir), true, true, &lockErr)) {
            res.error = lockErr;
            return res;
        }

        uint64_t prevRev = 0;
        size_t dirDiscarded = 0;
        bool missing = false;
        auto ovText = readFileString(overridesFileIn(dir), nullptr, &missing);
        if (ovText.has_value()) {
            auto parsed = parseOverridesJson(*ovText);
            if (parsed.ok) {
                prevRev = parsed.value.revision;
                if (baseRes.ok) {
                    auto snap = resolveSnapshot(baseRes.value, parsed.value, true, true);
                    dirDiscarded = snap.pendingChangeCount;
                } else {
                    // Best-effort count when base config isn't readable yet
                    size_t fallbackCount = 0;
                    if (parsed.value.settings.enabled.has_value()) ++fallbackCount;
                    for (const auto &[_, pov] : parsed.value.profiles) {
                        if (pov.enable.has_value()) ++fallbackCount;
                        if (pov.priority.has_value()) ++fallbackCount;
                        fallbackCount += pov.snippets.size();
                    }
                    dirDiscarded = fallbackCount;
                }
            }
        }

        // Write optional private recovery snapshot BEFORE clearing overrides or rotating token.
        // If writing fails, abort reset cleanly so pending state is preserved.
        if (keepRecovery && ovText.has_value() && dirDiscarded > 0) {
            std::filesystem::path created;
            std::string recErr;
            if (!writeRecoverySnapshotAndPrune(dir, *ovText, prevRev, maxRecovery, created, &recErr)) {
                res.error = "Recovery snapshot failed (reset aborted; overrides preserved): " + recErr;
                return res;
            }
            res.recoveryFiles.push_back(std::move(created));
        }

        totalDiscarded += dirDiscarded;
        const uint64_t nextRev = prevRev + 1;
        highestRevision = std::max(highestRevision, nextRev);

        OverridesConfig clean;
        clean.schemaVersion = kSchemaVersion;
        clean.activationToken = newToken;
        clean.revision = nextRev;

        std::string writeErr;
        // Write token first under the same exclusive flock so readers never observe mismatch
        if (!atomicWriteFile(tokenFileIn(dir), newToken + "\n", 0600, &writeErr)) {
            res.error = "Failed to publish activation.token in " + dir.string() + ": " + writeErr;
            return res;
        }
        if (!atomicWriteFile(overridesFileIn(dir), serializeOverridesJson(clean), 0600, &writeErr)) {
            res.error = "Failed to reset overrides.json in " + dir.string() + ": " + writeErr;
            return res;
        }
    }

    res.ok = true;
    res.discardedChanges = totalDiscarded;
    res.newRevision = highestRevision;
    res.newToken = newToken;
    return res;
}

std::vector<std::string> inspectStatePermissions(const std::filesystem::path &stateDir) {
    std::vector<std::string> issues;
    if (stateDir.empty()) return issues;

    struct stat st{};
    if (::stat(stateDir.c_str(), &st) == 0) {
        if ((st.st_mode & 0077) != 0) {
            issues.push_back("State directory " + stateDir.string() + " is accessible by group/others (expected 0700)");
        }
    }
    for (const auto &fname : {"overrides.json", "activation.token", "state.lock"}) {
        auto f = stateDir / fname;
        if (::stat(f.c_str(), &st) == 0) {
            if ((st.st_mode & 0077) != 0) {
                issues.push_back("State file " + f.string() + " is accessible by group/others (expected 0600)");
            }
        }
    }
    return issues;
}

DirectoryWatcher::DirectoryWatcher() = default;

DirectoryWatcher::~DirectoryWatcher() {
    clearWatches();
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

void DirectoryWatcher::clearWatches() {
    if (fd_ < 0) return;
    for (int wd : watchDescriptors_) {
        (void)::inotify_rm_watch(fd_, wd);
    }
    watchDescriptors_.clear();
}

void DirectoryWatcher::addWatchPath(const std::filesystem::path &dir) {
    if (fd_ < 0 || dir.empty()) return;
    const uint32_t mask = IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM |
                          IN_CREATE | IN_DELETE | IN_ATTRIB |
                          IN_DELETE_SELF | IN_MOVE_SELF;
    int wd = ::inotify_add_watch(fd_, dir.c_str(), mask);
    if (wd >= 0) {
        if (std::find(watchDescriptors_.begin(), watchDescriptors_.end(), wd) == watchDescriptors_.end()) {
            watchDescriptors_.push_back(wd);
        }
    }
}

bool DirectoryWatcher::init(const std::vector<std::filesystem::path> &targetFiles, std::string *errorOut) {
    if (fd_ < 0) {
        fd_ = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (fd_ < 0) {
            if (errorOut) *errorOut = "inotify_init1 failed: " + errnoStr(errno);
            return false;
        }
    }
    targetFiles_ = targetFiles;
    rearm();
    return true;
}

void DirectoryWatcher::rearm() {
    clearWatches();
    std::set<std::filesystem::path> dirs;
    std::error_code ec;

    for (const auto &target : targetFiles_) {
        if (target.empty()) continue;
        // Watch parent directory and its parent (handles directory symlink replacement by HM)
        auto parent = target.parent_path();
        if (!parent.empty()) {
            if (std::filesystem::exists(parent, ec)) {
                dirs.insert(parent);
                // If parent itself is a symlink, watch the resolved directory too
                if (std::filesystem::is_symlink(parent, ec)) {
                    auto resolved = std::filesystem::canonical(parent, ec);
                    if (!ec) dirs.insert(resolved);
                }
            }
            auto grandParent = parent.parent_path();
            if (!grandParent.empty() && std::filesystem::exists(grandParent, ec)) {
                dirs.insert(grandParent);
            }
        }
        // If target is a symlink, watch its target's parent directory too (rare but safe)
        if (std::filesystem::is_symlink(target, ec)) {
            auto linkDest = std::filesystem::read_symlink(target, ec);
            if (!ec) {
                if (linkDest.is_relative() && !parent.empty()) {
                    linkDest = parent / linkDest;
                }
                auto lp = linkDest.parent_path();
                if (!lp.empty() && std::filesystem::exists(lp, ec)) {
                    dirs.insert(lp);
                }
            }
        }
    }

    for (const auto &d : dirs) {
        addWatchPath(d);
    }
}

bool DirectoryWatcher::consumeEvents() {
    if (fd_ < 0) return false;

    std::set<std::string> watchedNames;
    std::set<std::string> watchedDirNames;
    for (const auto &t : targetFiles_) {
        if (!t.empty()) {
            watchedNames.insert(t.filename().string());
            if (!t.parent_path().empty()) {
                watchedDirNames.insert(t.parent_path().filename().string());
            }
        }
    }

    alignas(struct inotify_event) char buf[4096];
    bool relevant = false;
    bool needsRearm = false;

    while (true) {
        ssize_t len = ::read(fd_, buf, sizeof(buf));
        if (len < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) continue;
            break;
        }
        if (len == 0) break;

        ssize_t offset = 0;
        while (offset < len) {
            const auto *ev = reinterpret_cast<const struct inotify_event *>(buf + offset);
            if (ev->mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF)) {
                needsRearm = true;
                relevant = true;
            }
            if (ev->len > 0) {
                std::string name(ev->name);
                if (watchedNames.contains(name) || watchedDirNames.contains(name)) {
                    relevant = true;
                    needsRearm = true;
                }
            }
            offset += static_cast<ssize_t>(sizeof(struct inotify_event) + ev->len);
        }
    }

    if (needsRearm) {
        rearm();
    }
    return relevant;
}

} // namespace miniexpand
