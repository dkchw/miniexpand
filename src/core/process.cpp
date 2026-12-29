#include "core/process.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <vector>

namespace miniexpand {

namespace {

bool isExecutableFile(const std::string &path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return false;
    if (!S_ISREG(st.st_mode)) return false;
    return ::access(path.c_str(), X_OK) == 0;
}

void setNonBlocking(int fd) {
    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
}

void closeIfValid(int &fd) {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}

} // namespace

bool executableExists(std::string_view name) {
    if (name.empty()) return false;
    if (name.find('/') != std::string_view::npos) {
        return isExecutableFile(std::string(name));
    }
    const char *pathEnv = std::getenv("PATH");
    if (!pathEnv || pathEnv[0] == '\0') return false;

    std::string_view pathView(pathEnv);
    size_t start = 0;
    while (start <= pathView.size()) {
        size_t colon = pathView.find(':', start);
        std::string_view dir = (colon == std::string_view::npos)
                                   ? pathView.substr(start)
                                   : pathView.substr(start, colon - start);
        if (!dir.empty()) {
            std::string candidate(dir);
            if (candidate.back() != '/') candidate.push_back('/');
            candidate += name;
            if (isExecutableFile(candidate)) {
                return true;
            }
        }
        if (colon == std::string_view::npos) break;
        start = colon + 1;
    }
    return false;
}

CommandResult runProcess(
    const std::vector<std::string> &argv,
    std::string_view stdinData,
    bool captureStdout,
    bool redirectStdoutToNullWhenNotCaptured,
    int timeoutMs) {
    CommandResult res;
    if (argv.empty()) {
        res.error = "Empty argv";
        return res;
    }
    if (!executableExists(argv.front())) {
        res.error = "Executable not found: " + argv.front();
        return res;
    }

    int inPipe[2] = {-1, -1};
    int outPipe[2] = {-1, -1};
    int errPipe[2] = {-1, -1};

    if (::pipe2(inPipe, O_CLOEXEC) != 0) {
        res.error = std::string("pipe2 failed: ") + std::strerror(errno);
        return res;
    }
    if (captureStdout && ::pipe2(outPipe, O_CLOEXEC) != 0) {
        closeIfValid(inPipe[0]);
        closeIfValid(inPipe[1]);
        res.error = std::string("pipe2 failed: ") + std::strerror(errno);
        return res;
    }
    if (::pipe2(errPipe, O_CLOEXEC) != 0) {
        closeIfValid(inPipe[0]);
        closeIfValid(inPipe[1]);
        closeIfValid(outPipe[0]);
        closeIfValid(outPipe[1]);
        res.error = std::string("pipe2 failed: ") + std::strerror(errno);
        return res;
    }

    std::vector<char *> cargv;
    cargv.reserve(argv.size() + 1);
    for (const auto &a : argv) {
        cargv.push_back(const_cast<char *>(a.c_str()));
    }
    cargv.push_back(nullptr);

    pid_t pid = ::fork();
    if (pid < 0) {
        closeIfValid(inPipe[0]);
        closeIfValid(inPipe[1]);
        closeIfValid(outPipe[0]);
        closeIfValid(outPipe[1]);
        closeIfValid(errPipe[0]);
        closeIfValid(errPipe[1]);
        res.error = std::string("fork failed: ") + std::strerror(errno);
        return res;
    }

    if (pid == 0) {
        (void)::dup2(inPipe[0], STDIN_FILENO);
        if (captureStdout) {
            (void)::dup2(outPipe[1], STDOUT_FILENO);
        } else if (redirectStdoutToNullWhenNotCaptured) {
            int devnull = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
            if (devnull >= 0) {
                (void)::dup2(devnull, STDOUT_FILENO);
                ::close(devnull);
            }
        }
        (void)::dup2(errPipe[1], STDERR_FILENO);

        closeIfValid(inPipe[0]);
        closeIfValid(inPipe[1]);
        closeIfValid(outPipe[0]);
        closeIfValid(outPipe[1]);
        closeIfValid(errPipe[0]);
        closeIfValid(errPipe[1]);

        ::execvp(cargv[0], cargv.data());
        _exit(127);
    }

    // Parent
    res.started = true;
    closeIfValid(inPipe[0]);
    closeIfValid(outPipe[1]);
    closeIfValid(errPipe[1]);

    // Block SIGPIPE on this thread while writing to child stdin
    sigset_t sigpipeSet, oldSet;
    sigemptyset(&sigpipeSet);
    sigaddset(&sigpipeSet, SIGPIPE);
    (void)::pthread_sigmask(SIG_BLOCK, &sigpipeSet, &oldSet);

    if (stdinData.empty()) {
        closeIfValid(inPipe[1]);
    } else {
        setNonBlocking(inPipe[1]);
    }
    if (outPipe[0] >= 0) setNonBlocking(outPipe[0]);
    if (errPipe[0] >= 0) setNonBlocking(errPipe[0]);

    size_t writeOffset = 0;
    const auto start = std::chrono::steady_clock::now();
    bool timedOut = false;

    while (inPipe[1] >= 0 || outPipe[0] >= 0 || errPipe[0] >= 0) {
        int remaining = -1;
        if (timeoutMs > 0) {
            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start).count();
            if (elapsed >= timeoutMs) {
                timedOut = true;
                break;
            }
            remaining = static_cast<int>(timeoutMs - elapsed);
        }

        std::vector<struct pollfd> fds;
        if (inPipe[1] >= 0) fds.push_back({inPipe[1], POLLOUT, 0});
        if (outPipe[0] >= 0) fds.push_back({outPipe[0], POLLIN, 0});
        if (errPipe[0] >= 0) fds.push_back({errPipe[0], POLLIN, 0});

        int prc = ::poll(fds.data(), fds.size(), remaining);
        if (prc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (prc == 0) {
            timedOut = true;
            break;
        }

        for (const auto &pfd : fds) {
            if (pfd.fd == inPipe[1] && (pfd.revents & (POLLOUT | POLLERR | POLLHUP))) {
                ssize_t n = ::write(inPipe[1], stdinData.data() + writeOffset, stdinData.size() - writeOffset);
                if (n > 0) {
                    writeOffset += static_cast<size_t>(n);
                    if (writeOffset >= stdinData.size()) {
                        closeIfValid(inPipe[1]);
                    }
                } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                    // Retry next poll
                } else {
                    closeIfValid(inPipe[1]);
                }
            } else if (pfd.fd == outPipe[0] && (pfd.revents & (POLLIN | POLLERR | POLLHUP))) {
                char buf[4096];
                while (true) {
                    ssize_t n = ::read(outPipe[0], buf, sizeof(buf));
                    if (n > 0) res.stdoutData.append(buf, static_cast<size_t>(n));
                    else if (n == 0) { closeIfValid(outPipe[0]); break; }
                    else if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    else if (errno == EINTR) continue;
                    else { closeIfValid(outPipe[0]); break; }
                }
            } else if (pfd.fd == errPipe[0] && (pfd.revents & (POLLIN | POLLERR | POLLHUP))) {
                char buf[4096];
                while (true) {
                    ssize_t n = ::read(errPipe[0], buf, sizeof(buf));
                    if (n > 0) res.stderrData.append(buf, static_cast<size_t>(n));
                    else if (n == 0) { closeIfValid(errPipe[0]); break; }
                    else if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    else if (errno == EINTR) continue;
                    else { closeIfValid(errPipe[0]); break; }
                }
            }
        }
    }

    (void)::pthread_sigmask(SIG_SETMASK, &oldSet, nullptr);
    closeIfValid(inPipe[1]);
    closeIfValid(outPipe[0]);
    closeIfValid(errPipe[0]);

    if (timedOut) {
        (void)::kill(pid, SIGTERM);
        int status = 0;
        for (int i = 0; i < 10; ++i) {
            if (::waitpid(pid, &status, WNOHANG) == pid) {
                res.error = "Process timed out";
                return res;
            }
            ::usleep(10000);
        }
        (void)::kill(pid, SIGKILL);
        (void)::waitpid(pid, &status, 0);
        res.error = "Process timed out";
        return res;
    }

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            res.error = std::string("waitpid failed: ") + std::strerror(errno);
            return res;
        }
    }
    if (WIFEXITED(status)) {
        res.exitCode = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        res.exitCode = 128 + WTERMSIG(status);
    }
    return res;
}

bool copyViaWlCopy(std::string_view text, std::string *errorOut) {
    // Redirect stdout and stderr; wl-copy forks a daemon to hold the Wayland selection and returns 0.
    // Pass --type text/plain;charset=utf-8 and payload strictly via stdin (no snippet text in argv).
    std::vector<std::string> argv = {"wl-copy", "--type", "text/plain;charset=utf-8"};
    if (text.empty()) {
        argv = {"wl-copy", "--clear"};
    }
    auto res = runProcess(argv, text, false, true, 3000);
    if (!res.started || res.exitCode != 0) {
        if (errorOut) {
            *errorOut = !res.error.empty() ? res.error
                        : (!res.stderrData.empty() ? res.stderrData : "wl-copy exited with code " + std::to_string(res.exitCode));
        }
        return false;
    }
    return true;
}

bool sendDesktopNotificationCli(
    std::string_view summary,
    std::string_view body,
    std::string_view iconName) {
    const char *bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    if (!bus || bus[0] == '\0') {
        return false;
    }
    if (!executableExists("notify-send")) {
        return false;
    }
    std::vector<std::string> argv = {
        "notify-send",
        "--app-name=MiniExpand",
        "--icon=" + std::string(iconName),
        std::string(summary),
        std::string(body),
    };
    auto res = runProcess(argv, "", false, true, 2000);
    return res.started && res.exitCode == 0;
}

std::optional<size_t> runRofiDmenu(
    const std::vector<std::string> &rows,
    std::string_view prompt,
    bool *failedOut,
    std::string *errorOut) {
    if (failedOut) *failedOut = false;
    std::string input;
    for (const auto &row : rows) {
        input += row;
        input.push_back('\n');
    }

    std::vector<std::string> argv = {
        "rofi", "-dmenu", "-i",
        "-p", std::string(prompt),
        "-format", "i",
        "-no-custom",
    };
    auto res = runProcess(argv, input, true, true, 0);
    if (!res.started) {
        if (failedOut) *failedOut = true;
        if (errorOut) *errorOut = res.error;
        return std::nullopt;
    }
    if (res.exitCode == 1) {
        // User pressed Escape / cancelled
        return std::nullopt;
    }
    if (res.exitCode != 0) {
        if (failedOut) *failedOut = true;
        if (errorOut) {
            *errorOut = res.stderrData.empty()
                            ? ("rofi exited with code " + std::to_string(res.exitCode))
                            : res.stderrData;
        }
        return std::nullopt;
    }

    std::string out = res.stdoutData;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) {
        out.pop_back();
    }
    if (out.empty()) {
        return std::nullopt;
    }
    try {
        size_t idxPos = 0;
        long idx = std::stol(out, &idxPos);
        if (idxPos != out.size() || idx < 0 || static_cast<size_t>(idx) >= rows.size()) {
            if (failedOut) *failedOut = true;
            if (errorOut) *errorOut = "Invalid index returned by rofi";
            return std::nullopt;
        }
        return static_cast<size_t>(idx);
    } catch (...) {
        if (failedOut) *failedOut = true;
        if (errorOut) *errorOut = "Failed to parse rofi selection index";
        return std::nullopt;
    }
}

bool spawnDetached(const std::vector<std::string> &argv, std::string *errorOut) {
    if (argv.empty()) {
        if (errorOut) *errorOut = "Empty argv";
        return false;
    }
    if (!executableExists(argv.front())) {
        if (errorOut) *errorOut = "Executable not found: " + argv.front();
        return false;
    }

    int errPipe[2] = {-1, -1};
    if (::pipe2(errPipe, O_CLOEXEC) != 0) {
        if (errorOut) *errorOut = std::string("pipe2 failed: ") + std::strerror(errno);
        return false;
    }

    std::vector<char *> cargv;
    cargv.reserve(argv.size() + 1);
    for (const auto &a : argv) cargv.push_back(const_cast<char *>(a.c_str()));
    cargv.push_back(nullptr);

    pid_t pid = ::fork();
    if (pid < 0) {
        closeIfValid(errPipe[0]);
        closeIfValid(errPipe[1]);
        if (errorOut) *errorOut = std::string("fork failed: ") + std::strerror(errno);
        return false;
    }
    if (pid == 0) {
        (void)::setsid();
        pid_t grand = ::fork();
        if (grand > 0) _exit(0);
        if (grand < 0) {
            uint8_t b = 1;
            ssize_t ignored = ::write(errPipe[1], &b, 1);
            (void)ignored;
            _exit(1);
        }
        int devnull = ::open("/dev/null", O_RDWR | O_CLOEXEC);
        if (devnull >= 0) {
            (void)::dup2(devnull, STDIN_FILENO);
            (void)::dup2(devnull, STDOUT_FILENO);
            (void)::dup2(devnull, STDERR_FILENO);
            ::close(devnull);
        }
        ::execvp(cargv[0], cargv.data());
        uint8_t b = 2;
        ssize_t ignored = ::write(errPipe[1], &b, 1);
        (void)ignored;
        _exit(127);
    }

    closeIfValid(errPipe[1]);
    int status = 0;
    (void)::waitpid(pid, &status, 0);

    uint8_t b = 0;
    ssize_t n = ::read(errPipe[0], &b, 1);
    closeIfValid(errPipe[0]);
    if (n > 0) {
        if (errorOut) *errorOut = "Failed to execute " + argv.front();
        return false;
    }
    return true;
}

} // namespace miniexpand
