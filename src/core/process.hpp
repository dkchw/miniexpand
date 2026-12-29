#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace miniexpand {

struct CommandResult {
    bool started = false;
    int exitCode = -1;
    std::string stdoutData;
    std::string stderrData;
    std::string error;
};

// Executes an external program directly via fork/execvp (NO shell interpolation).
// Writes stdinData to child stdin, optionally captures stdout/stderr, enforces timeoutMs (>0).
CommandResult runProcess(
    const std::vector<std::string> &argv,
    std::string_view stdinData = "",
    bool captureStdout = true,
    bool redirectStdoutToNullWhenNotCaptured = true,
    int timeoutMs = 0);

// Checks whether an executable exists on PATH.
bool executableExists(std::string_view name);

// Copies exact text via wl-copy (stdin, no shell, no snippet text in argv).
// Returns true only when wl-copy runs and exits 0.
bool copyViaWlCopy(std::string_view text, std::string *errorOut = nullptr);

// Sends a best-effort desktop notification via notify-send when DBUS_SESSION_BUS_ADDRESS is set.
// Never blocks longer than 2 seconds; safe to ignore return value.
bool sendDesktopNotificationCli(
    std::string_view summary,
    std::string_view body,
    std::string_view iconName = "miniexpand");

// Runs Rofi dmenu lookup using stable integer index (-format i), passing display labels via stdin.
// Returns selected index (>=0), nullopt if user cancelled, or sets *failed=true if rofi failed to launch.
std::optional<size_t> runRofiDmenu(
    const std::vector<std::string> &rows,
    std::string_view prompt,
    bool *failedOut = nullptr,
    std::string *errorOut = nullptr);

// Launches a detached process (setsid, stdin/stdout/stderr redirected to /dev/null).
bool spawnDetached(const std::vector<std::string> &argv, std::string *errorOut = nullptr);

} // namespace miniexpand
