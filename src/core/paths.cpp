#include "core/paths.hpp"

#include <cstdlib>

namespace miniexpand {

namespace {

std::filesystem::path getEnvPath(const char *name) {
    const char *val = std::getenv(name);
    if (!val || val[0] == '\0') {
        return {};
    }
    return std::filesystem::path(val);
}

std::filesystem::path homeDir() {
    auto home = getEnvPath("HOME");
    return home;
}

} // namespace

Paths resolvePaths(const PathOverrides &overrides) {
    Paths paths;

    if (overrides.configFile.has_value()) {
        paths.configFile = *overrides.configFile;
    } else {
        auto xdgConfig = getEnvPath("XDG_CONFIG_HOME");
        if (xdgConfig.empty()) {
            auto home = homeDir();
            if (!home.empty()) {
                xdgConfig = home / ".config";
            }
        }
        if (!xdgConfig.empty()) {
            paths.configFile = xdgConfig / "miniexpand" / "config.json";
        }
    }

    if (overrides.stateDir.has_value()) {
        paths.persistentStateDir = *overrides.stateDir;
    } else {
        auto xdgState = getEnvPath("XDG_STATE_HOME");
        if (xdgState.empty()) {
            auto home = homeDir();
            if (!home.empty()) {
                xdgState = home / ".local" / "state";
            }
        }
        if (!xdgState.empty()) {
            paths.persistentStateDir = xdgState / "miniexpand";
        }
    }

    if (overrides.runtimeDir.has_value()) {
        paths.ephemeralStateDir = *overrides.runtimeDir / "miniexpand";
    } else {
        auto xdgRuntime = getEnvPath("XDG_RUNTIME_DIR");
        if (!xdgRuntime.empty()) {
            paths.ephemeralStateDir = xdgRuntime / "miniexpand";
        }
    }

    return paths;
}

std::optional<std::filesystem::path> selectActiveStateDir(
    const Paths &paths,
    bool persistAcrossReboot,
    std::string *errorOut) {
    if (persistAcrossReboot) {
        if (paths.persistentStateDir.empty()) {
            if (errorOut) {
                *errorOut = "Unable to resolve XDG_STATE_HOME or HOME for runtime state";
            }
            return std::nullopt;
        }
        return paths.persistentStateDir;
    }

    if (paths.ephemeralStateDir.empty()) {
        if (errorOut) {
            *errorOut = "runtime.persistAcrossReboot is false, but XDG_RUNTIME_DIR is unset";
        }
        return std::nullopt;
    }
    return paths.ephemeralStateDir;
}

} // namespace miniexpand
