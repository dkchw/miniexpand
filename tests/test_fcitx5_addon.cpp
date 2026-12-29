#include "core/state.hpp"

#include <fcitx-utils/capabilityflags.h>
#include <fcitx-utils/eventdispatcher.h>
#include <fcitx-utils/key.h>
#include <fcitx-utils/keysym.h>
#include <fcitx-utils/testing.h>
#include <fcitx/addonmanager.h>
#include <fcitx/event.h>
#include <fcitx/focusgroup.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/inputmethodmanager.h>
#include <fcitx/inputpanel.h>
#include <fcitx/instance.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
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

class RecordingInputContext final : public fcitx::InputContext {
public:
    RecordingInputContext(fcitx::InputContextManager &mgr)
        : fcitx::InputContext(mgr, "test-app") {
        created();
    }
    ~RecordingInputContext() override { destroy(); }

    const char *frontend() const override { return "wayland"; }

    void clearLog() {
        committed.clear();
        deleted.clear();
    }

    std::vector<std::string> committed;
    std::vector<std::pair<int, unsigned int>> deleted;

protected:
    void commitStringImpl(const std::string &text) override { committed.push_back(text); }
    void deleteSurroundingTextImpl(int offset, unsigned int size) override {
        deleted.emplace_back(offset, size);
    }
    void forwardKeyImpl(const fcitx::ForwardKeyEvent &) override {}
    void updatePreeditImpl() override {}
};

void writeConfig(const std::filesystem::path &path, const std::string &mode, bool enabled = true) {
    std::filesystem::create_directories(path.parent_path());
    std::string json = R"JSON({
      "schemaVersion": 1,
      "settings": {
        "enabled": )JSON" + std::string(enabled ? "true" : "false") + R"JSON(,
        "expansionMode": ")JSON" + mode + R"JSON(",
        "confirmKey": "Tab",
        "inlineSearchKey": "Control+semicolon",
        "caseSensitive": true,
        "disableDuringComposition": true,
        "disableInPasswordFields": true
      },
      "profiles": {
        "medicine": {
          "enable": true,
          "priority": 80,
          "snippets": {
            ":dka": { "replace": "Diabetic ketoacidosis" },
            ":ae": { "replace": "ä" },
            ":cmb": { "replace": "COMPOSED" },
            ":loop": { "replace": "prefix :loop" },
            ":ml": { "replace": "Line 1\nLine 2" }
          }
        }
      }
    })JSON";
    CHECK(atomicWriteFile(path, json, 0644));
}

} // namespace

int main() {
    auto tmp = std::filesystem::temp_directory_path() /
               ("miniexpand-fcitx-test-" + generateActivationToken().substr(0, 12));
    auto configHome = tmp / "config";
    auto stateHome = tmp / "state";
    auto runtimeDir = tmp / "runtime";
    std::filesystem::create_directories(runtimeDir);
    ::setenv("XDG_CONFIG_HOME", configHome.c_str(), 1);
    ::setenv("XDG_STATE_HOME", stateHome.c_str(), 1);
    ::setenv("XDG_RUNTIME_DIR", runtimeDir.c_str(), 1);

    auto configFile = configHome / "miniexpand" / "config.json";
    writeConfig(configFile, "explicit", true);

    fcitx::setupTestingEnvironmentPath(
        MINIEXPAND_TEST_BINARY_DIR,
        {MINIEXPAND_TEST_ADDON_DIR, FCITX5_SYSTEM_ADDON_DIR},
        {MINIEXPAND_TEST_DATA_DIR, FCITX5_SYSTEM_DATA_DIR});

    char prog[] = "fcitx5-test";
    char flag1[] = "--disable=all";
    char flag2[] = "--enable=miniexpand";
    char *argv[] = {prog, flag1, flag2, nullptr};
    fcitx::Instance instance(3, argv);
    auto &addonMgr = instance.addonManager();
    addonMgr.registerDefaultLoader(nullptr);
    instance.inputContextManager().setPreeditEnabledByDefault(true);

    instance.eventDispatcher().schedule([&]() {
        auto *addon = addonMgr.addon("miniexpand", false);
        CHECK(addon != nullptr);
        if (!addon) {
            instance.exit(1);
            return;
        }

        fcitx::FocusGroup group("wayland:", instance.inputContextManager());
        RecordingInputContext ic(instance.inputContextManager());
        ic.setFocusGroup(&group);
        ic.focusIn();
        ic.setCapabilityFlags(fcitx::CapabilityFlag::SurroundingText);

        // 1. Explicit Tab expansion (ASCII)
        ic.clearLog();
        ic.surroundingText().setText("dx :dka", 7, 7);
        ic.updateSurroundingText();
        fcitx::KeyEvent tab1(&ic, fcitx::Key(FcitxKey_Tab));
        CHECK(ic.keyEvent(tab1));
        CHECK(tab1.filtered());
        CHECK(ic.deleted.size() == 1 && ic.deleted[0].first == -4 && ic.deleted[0].second == 4);
        CHECK(ic.committed.size() == 1 && ic.committed[0] == "Diabetic ketoacidosis");

        // 2. Multibyte & combining marks: "e\xCC\x81:cmb" (2 + 4 = 6 UCS-4 chars, cursor at 6)
        ic.clearLog();
        ic.surroundingText().setText("e\xCC\x81:cmb", 6, 6);
        ic.updateSurroundingText();
        fcitx::KeyEvent tabCmb(&ic, fcitx::Key(FcitxKey_Tab));
        CHECK(ic.keyEvent(tabCmb));
        CHECK(ic.deleted.size() == 1 && ic.deleted[0].first == -4 && ic.deleted[0].second == 4);
        CHECK(ic.committed.size() == 1 && ic.committed[0] == "COMPOSED");

        // 3. Selection active -> leave Tab untouched
        ic.clearLog();
        ic.surroundingText().setText("dx :dka", 7, 3);
        ic.updateSurroundingText();
        fcitx::KeyEvent tabSel(&ic, fcitx::Key(FcitxKey_Tab));
        CHECK(!ic.keyEvent(tabSel));
        CHECK(ic.deleted.empty() && ic.committed.empty());

        // 4. Password / Sensitive capability -> leave Tab untouched
        ic.clearLog();
        ic.setCapabilityFlags(fcitx::CapabilityFlags(fcitx::CapabilityFlag::SurroundingText) | fcitx::CapabilityFlag::Password);
        ic.surroundingText().setText(":dka", 4, 4);
        ic.updateSurroundingText();
        fcitx::KeyEvent tabPwd(&ic, fcitx::Key(FcitxKey_Tab));
        CHECK(!ic.keyEvent(tabPwd));
        CHECK(ic.deleted.empty() && ic.committed.empty());

        // 5. Missing SurroundingText capability -> leave Tab untouched
        ic.clearLog();
        ic.setCapabilityFlags(fcitx::CapabilityFlag::NoFlag);
        ic.surroundingText().setText(":dka", 4, 4);
        fcitx::KeyEvent tabNoSurr(&ic, fcitx::Key(FcitxKey_Tab));
        CHECK(!ic.keyEvent(tabNoSurr));
        CHECK(ic.deleted.empty() && ic.committed.empty());

        // 6. Active preedit -> leave Tab AND inline search untouched
        ic.clearLog();
        ic.setCapabilityFlags(fcitx::CapabilityFlag::SurroundingText);
        ic.surroundingText().setText(":dka", 4, 4);
        ic.inputPanel().setPreedit(fcitx::Text("composing"));
        fcitx::KeyEvent tabPre(&ic, fcitx::Key(FcitxKey_Tab));
        CHECK(!ic.keyEvent(tabPre));
        fcitx::KeyEvent inlinePre(&ic, fcitx::Key(FcitxKey_semicolon, fcitx::KeyState::Ctrl));
        CHECK(!ic.keyEvent(inlinePre));
        CHECK(ic.deleted.empty() && ic.committed.empty());
        ic.inputPanel().reset();

        // 7. Inline search: Ctrl+; -> type "dka" -> Enter commits exact replacement
        ic.clearLog();
        fcitx::KeyEvent openInline(&ic, fcitx::Key(FcitxKey_semicolon, fcitx::KeyState::Ctrl));
        CHECK(ic.keyEvent(openInline));
        CHECK(ic.inputPanel().candidateList() && !ic.inputPanel().candidateList()->empty());
        for (fcitx::KeySym ks : {FcitxKey_d, FcitxKey_k, FcitxKey_a}) {
            fcitx::KeyEvent ke(&ic, fcitx::Key(ks));
            CHECK(ic.keyEvent(ke));
        }
        fcitx::KeyEvent enterKe(&ic, fcitx::Key(FcitxKey_Return));
        CHECK(ic.keyEvent(enterKe));
        CHECK(ic.committed.size() == 1 && ic.committed[0] == "Diabetic ketoacidosis");
        CHECK(ic.inputPanel().empty());

        // 8. Inline search Escape cancels cleanly
        ic.clearLog();
        fcitx::KeyEvent openInline2(&ic, fcitx::Key(FcitxKey_semicolon, fcitx::KeyState::Ctrl));
        CHECK(ic.keyEvent(openInline2));
        fcitx::KeyEvent escKe(&ic, fcitx::Key(FcitxKey_Escape));
        CHECK(ic.keyEvent(escKe));
        CHECK(ic.inputPanel().empty() && ic.committed.empty());

        // 9. Pause disables expansion but preserves inline search
        writeConfig(configFile, "explicit", false);
        addon->reloadConfig();
        ic.clearLog();
        ic.surroundingText().setText(":dka", 4, 4);
        ic.updateSurroundingText();
        fcitx::KeyEvent tabPaused(&ic, fcitx::Key(FcitxKey_Tab));
        CHECK(!ic.keyEvent(tabPaused));
        CHECK(ic.deleted.empty() && ic.committed.empty());
        fcitx::KeyEvent openPaused(&ic, fcitx::Key(FcitxKey_semicolon, fcitx::KeyState::Ctrl));
        CHECK(ic.keyEvent(openPaused));
        fcitx::KeyEvent escPaused(&ic, fcitx::Key(FcitxKey_Escape));
        CHECK(ic.keyEvent(escPaused));

        // 10. Automatic mode: expands on forward commit, suppresses echo & recursion
        writeConfig(configFile, "automatic", true);
        addon->reloadConfig();
        ic.clearLog();
        ic.surroundingText().setText("a", 1, 1);
        ic.updateSurroundingText();
        ic.surroundingText().setText("a :loop", 7, 7);
        ic.updateSurroundingText();
        CHECK(ic.deleted.size() == 1 && ic.deleted[0].first == -5 && ic.deleted[0].second == 5);
        CHECK(ic.committed.size() == 1 && ic.committed[0] == "prefix :loop");
        // Echo update containing ":loop" MUST NOT recursively expand!
        ic.clearLog();
        ic.surroundingText().setText("a prefix :loop", 14, 14);
        ic.updateSurroundingText();
        CHECK(ic.deleted.empty() && ic.committed.empty());

        instance.exit(failures > 0 ? 1 : 0);
    });

    const int rc = instance.exec();
    std::filesystem::remove_all(tmp);

    if (rc != 0 || failures > 0) {
        std::cerr << failures << " Fcitx5 addon test assertion(s) failed (exit=" << rc << ").\n";
        return 1;
    }
    std::cout << "All Fcitx5 addon integration tests passed.\n";
    return 0;
}
