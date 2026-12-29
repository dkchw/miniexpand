#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace miniexpand {

struct PathOverrides {
    std::optional<std::filesystem::path> configFile;
    std::optional<std::filesystem::path> stateDir;
    std::optional<std::filesystem::path> runtimeDir;
};

struct Paths {
    std::filesystem::path configFile;
    std::filesystem::path persistentStateDir;
    std::filesystem::path ephemeralStateDir; // empty if XDG_RUNTIME_DIR unavailable
};

// Resolves XDG paths (honoring optional overrides and environment variables).
Paths resolvePaths(const PathOverrides &overrides = {});

// Chooses active state dir depending on runtime.persistAcrossReboot.
// Returns error string if persistAcrossReboot is false and XDG_RUNTIME_DIR is unavailable.
std::optional<std::filesystem::path> selectActiveStateDir(
    const Paths &paths,
    bool persistAcrossReboot,
    std::string *errorOut = nullptr);

inline std::filesystem::path overridesFileIn(const std::filesystem::path &dir) {
    return dir / "overrides.json";
}

inline std::filesystem::path lockFileIn(const std::filesystem::path &dir) {
    return dir / "state.lock";
}

inline std::filesystem::path tokenFileIn(const std::filesystem::path &dir) {
    return dir / "activation.token";
}

} // namespace miniexpand
