#include "core/state.hpp"

#include <sys/stat.h>

#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace miniexpand;

namespace {

int failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #cond << "\n"; \
        ++failures; \
    } \
} while (0)

} // namespace

int main() {
    auto tmpRoot = std::filesystem::temp_directory_path() /
                   ("miniexpand-state-test-" + generateActivationToken().substr(0, 12));
    auto configFile = tmpRoot / "config" / "miniexpand" / "config.json";
    auto stateDir = tmpRoot / "state" / "miniexpand";
    auto runtimeDir = tmpRoot / "runtime";
    std::filesystem::create_directories(configFile.parent_path());
    std::filesystem::create_directories(runtimeDir);

    const std::string baseJson = R"JSON({
      "schemaVersion": 1,
      "profiles": {
        "p": {
          "enable": true,
          "priority": 10,
          "snippets": {
            ":base": { "replace": "base" }
          }
        }
      }
    })JSON";
    CHECK(atomicWriteFile(configFile, baseJson, 0644));

    PathOverrides ovPaths{configFile, stateDir, runtimeDir};

    // 1. Concurrent writers must NOT lose updates
    constexpr int kThreads = 8;
    constexpr int kPerThread = 15;
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t]() {
            for (int i = 0; i < kPerThread; ++i) {
                std::string trig = ":t" + std::to_string(t) + "_" + std::to_string(i);
                auto res = mutateOverrides(ovPaths, [&, trig](const BaseConfig &, OverridesConfig &ov) {
                    MutationResult mr;
                    ov.profiles["p"].snippets[trig].replace = "val-" + trig;
                    ov.profiles["p"].snippets[trig].enable = true;
                    mr.ok = true;
                    return mr;
                });
                CHECK(res.ok);
            }
        });
    }
    for (auto &th : threads) th.join();

    auto snap = loadSnapshot(ovPaths);
    CHECK(snap->baseLoaded && snap->overridesValid);
    CHECK(snap->pendingChangeCount == kThreads * kPerThread);

    // Check file permissions (dir 0700, overrides.json 0600, activation.token 0600)
    CHECK(inspectStatePermissions(stateDir).empty());

    // 2. Malformed overrides.json fails closed to base
    CHECK(atomicWriteFile(overridesFileIn(stateDir), "{ not valid json", 0600));
    auto badSnap = loadSnapshot(ovPaths);
    CHECK(badSnap->baseLoaded && !badSnap->overridesValid);
    CHECK(badSnap->pendingChangeCount == 0);
    CHECK(!badSnap->diagnostics.empty());

    // 3. Activation token mismatch fails closed to base
    auto reset1 = resetOverridesAtomic(ovPaths, true);
    CHECK(reset1.ok);
    auto staleOverrides = R"JSON({
      "schemaVersion": 1,
      "activationToken": "old-stale-token",
      "revision": 99,
      "profiles": { "p": { "enable": false } }
    })JSON";
    CHECK(atomicWriteFile(overridesFileIn(stateDir), staleOverrides, 0600));
    auto mismatchSnap = loadSnapshot(ovPaths);
    CHECK(mismatchSnap->baseLoaded && !mismatchSnap->overridesValid);
    CHECK(mismatchSnap->profiles.at("p").effectiveEnable == true);

    // 4. Reset reports discarded count and issues a brand new token
    auto resetClean = resetOverridesAtomic(ovPaths, true);
    CHECK(resetClean.ok);
    CHECK(resetClean.newToken != reset1.newToken);
    auto mutAfter = mutateOverrides(ovPaths, [](const BaseConfig &, OverridesConfig &ov) {
        MutationResult mr;
        ov.profiles["p"].snippets[":tmp1"].replace = "one";
        ov.profiles["p"].snippets[":tmp2"].replace = "two";
        mr.ok = true;
        return mr;
    });
    CHECK(mutAfter.ok);
    auto reset2 = resetOverridesAtomic(ovPaths, true);
    CHECK(reset2.ok);
    CHECK(reset2.discardedChanges == 2);
    CHECK(reset2.newToken != resetClean.newToken);

    auto afterResetSnap = loadSnapshot(ovPaths);
    CHECK(afterResetSnap->overridesValid);
    CHECK(afterResetSnap->pendingChangeCount == 0);

    // 5. DirectoryWatcher detects atomic replacement
    DirectoryWatcher watcher;
    CHECK(watcher.init({configFile, overridesFileIn(stateDir)}));
    CHECK(atomicWriteFile(overridesFileIn(stateDir),
                          serializeOverridesJson(afterResetSnap->overrides), 0600));
    CHECK(watcher.consumeEvents());

    std::error_code ec;
    std::filesystem::remove_all(tmpRoot, ec);

    if (failures > 0) {
        std::cerr << failures << " state concurrency test assertion(s) failed.\n";
        return 1;
    }
    std::cout << "All state/concurrency/watcher tests passed.\n";
    return 0;
}
