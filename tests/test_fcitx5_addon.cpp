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

        // 3b. Ctrl+Tab and Shift+Tab must NOT trigger explicit Tab expansion
        ic.clearLog();
        ic.surroundingText().setText("dx :dka", 7, 7);
        ic.updateSurroundingText();
        fcitx::KeyEvent ctrlTab(&ic, fcitx::Key(FcitxKey_Tab, fcitx::KeyState::Ctrl));
        CHECK(!ic.keyEvent(ctrlTab));
        fcitx::KeyEvent shiftTab(&ic, fcitx::Key(FcitxKey_Tab, fcitx::KeyState::Shift));
        CHECK(!ic.keyEvent(shiftTab));
        CHECK(ic.deleted.empty() && ic.committed.empty());

        // 3c. Unfocused IC must NOT expand
        ic.focusOut();
        ic.clearLog();
        ic.surroundingText().setText("dx :dka", 7, 7);
        fcitx::KeyEvent tabUnfocused(&ic, fcitx::Key(FcitxKey_Tab));
        CHECK(!ic.keyEvent(tabUnfocused));
        CHECK(ic.deleted.empty() && ic.committed.empty());
        ic.focusIn();
        ic.setCapabilityFlags(fcitx::CapabilityFlag::SurroundingText);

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

        // 6b. No-match Tab passes through untouched
        ic.clearLog();
        ic.surroundingText().setText("plain text", 10, 10);
        ic.updateSurroundingText();
        fcitx::KeyEvent tabNoMatch(&ic, fcitx::Key(FcitxKey_Tab));
        CHECK(!ic.keyEvent(tabNoMatch));
        CHECK(ic.deleted.empty() && ic.committed.empty());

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

        // 7b. Mouse selection revalidation: focusOut cancels inline search; selection blocks candidate commit
        ic.clearLog();
        fcitx::KeyEvent openInlineMouse(&ic, fcitx::Key(FcitxKey_semicolon, fcitx::KeyState::Ctrl));
        CHECK(ic.keyEvent(openInlineMouse));
        auto candList = ic.inputPanel().candidateList();
        CHECK(candList && !candList->empty());
        ic.surroundingText().setText("selected :dka", 13, 0);
        ic.updateSurroundingText();
        candList->candidate(0).select(&ic); // simulates mouse click while selection appeared
        CHECK(ic.committed.empty());
        CHECK(ic.inputPanel().empty());

        // 7c. Switch input method / focusOut cancels active inline search cleanly
        ic.surroundingText().setText("clean", 5, 5);
        ic.updateSurroundingText();
        fcitx::KeyEvent openInlineFocus(&ic, fcitx::Key(FcitxKey_semicolon, fcitx::KeyState::Ctrl));
        CHECK(ic.keyEvent(openInlineFocus));
        CHECK(!ic.inputPanel().empty());
        ic.focusOut();
        CHECK(ic.inputPanel().empty());
        ic.focusIn();
        ic.setCapabilityFlags(fcitx::CapabilityFlag::SurroundingText);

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

        // 10. Dual-verified automatic mode:
        // (a) Cursor movement, mouse jump, paste, undo/redo, app edits, focus switch,
        //     and unbacked +1 delta MUST all safely no-op!
        writeConfig(configFile, "automatic", true);
        addon->reloadConfig();
        ic.clearLog();
        ic.surroundingText().setText(":dka existing", 0, 0);
        ic.updateSurroundingText();
        // Cursor move / mouse jump past existing trigger
        ic.surroundingText().setText(":dka existing", 4, 4);
        ic.updateSurroundingText();
        // Paste / app-generated edit ending in trigger
        ic.surroundingText().setText("pasted :loop", 12, 12);
        ic.updateSurroundingText();
        // +1 delta with NO keystroke evidence
        ic.surroundingText().setText("pasted :loo", 11, 11);
        ic.updateSurroundingText();
        ic.surroundingText().setText("pasted :loop", 12, 12);
        ic.updateSurroundingText();
        // Ctrl+V paste shortcut clears buffer and never triggers
        fcitx::KeyEvent pasteKey(&ic, fcitx::Key(FcitxKey_v, fcitx::KeyState::Ctrl));
        (void)ic.keyEvent(pasteKey);
        ic.surroundingText().setText("x :dka", 6, 6);
        ic.updateSurroundingText();
        // Focus switch onto existing trigger
        ic.focusOut();
        ic.focusIn();
        ic.setCapabilityFlags(fcitx::CapabilityFlag::SurroundingText);
        ic.surroundingText().setText(":dka", 4, 4);
        ic.updateSurroundingText();
        CHECK(ic.deleted.empty() && ic.committed.empty());

        // (b) Genuine typed trigger with per-keystroke surrounding-text echo EXPANDS (no Tab needed!)
        ic.clearLog();
        ic.surroundingText().setText("hi ", 3, 3);
        ic.updateSurroundingText();
        std::string typed = "hi ";
        for (fcitx::KeySym ks : {FcitxKey_colon, FcitxKey_d, FcitxKey_k, FcitxKey_a}) {
            fcitx::KeyEvent ke(&ic, fcitx::Key(ks));
            (void)ic.keyEvent(ke);
            typed += fcitx::Key::keySymToUTF8(ks);
            ic.surroundingText().setText(typed, static_cast<unsigned int>(typed.size()), static_cast<unsigned int>(typed.size()));
            ic.updateSurroundingText();
        }
        CHECK(ic.deleted.size() == 1 && ic.deleted[0].first == -4 && ic.deleted[0].second == 4);
        CHECK(ic.committed.size() == 1 && ic.committed[0] == "Diabetic ketoacidosis");

        // (c) Echo update after recursive trigger (:loop -> "prefix :loop") MUST NOT recurse!
        ic.clearLog();
        ic.surroundingText().setText("hi Diabetic ketoacidosis ", 25, 25);
        ic.updateSurroundingText();
        typed = "hi Diabetic ketoacidosis ";
        for (fcitx::KeySym ks : {FcitxKey_colon, FcitxKey_l, FcitxKey_o, FcitxKey_o, FcitxKey_p}) {
            fcitx::KeyEvent ke(&ic, fcitx::Key(ks));
            (void)ic.keyEvent(ke);
        }
        // Batched surrounding-text update arriving after fast typing!
        typed += ":loop";
        ic.surroundingText().setText(typed, static_cast<unsigned int>(typed.size()), static_cast<unsigned int>(typed.size()));
        ic.updateSurroundingText();
        CHECK(ic.deleted.size() == 1 && ic.deleted[0].first == -5 && ic.deleted[0].second == 5);
        CHECK(ic.committed.size() == 1 && ic.committed[0] == "prefix :loop");
        ic.clearLog();
        ic.surroundingText().setText("hi Diabetic ketoacidosis prefix :loop", 37, 37);
        ic.updateSurroundingText();
        CHECK(ic.deleted.empty() && ic.committed.empty());

        // (d) BackSpace recovery during trigger entry (":dkx" + BackSpace + "a" -> expands ":dka")
        ic.clearLog();
        ic.surroundingText().setText("", 0, 0);
        ic.updateSurroundingText();
        typed.clear();
        for (fcitx::KeySym ks : {FcitxKey_colon, FcitxKey_d, FcitxKey_k, FcitxKey_x}) {
            fcitx::KeyEvent ke(&ic, fcitx::Key(ks));
            (void)ic.keyEvent(ke);
            typed += fcitx::Key::keySymToUTF8(ks);
            ic.surroundingText().setText(typed, static_cast<unsigned int>(typed.size()), static_cast<unsigned int>(typed.size()));
            ic.updateSurroundingText();
        }
        fcitx::KeyEvent bs(&ic, fcitx::Key(FcitxKey_BackSpace));
        (void)ic.keyEvent(bs);
        typed.pop_back();
        ic.surroundingText().setText(typed, static_cast<unsigned int>(typed.size()), static_cast<unsigned int>(typed.size()));
        ic.updateSurroundingText();
        fcitx::KeyEvent keyA(&ic, fcitx::Key(FcitxKey_a));
        (void)ic.keyEvent(keyA);
        typed.push_back('a');
        ic.surroundingText().setText(typed, static_cast<unsigned int>(typed.size()), static_cast<unsigned int>(typed.size()));
        ic.updateSurroundingText();
        CHECK(ic.deleted.size() == 1 && ic.deleted[0].first == -4 && ic.deleted[0].second == 4);
        CHECK(ic.committed.size() == 1 && ic.committed[0] == "Diabetic ketoacidosis");

        // (e) Missing SurroundingText capability in automatic mode MUST NOT delete/commit
        ic.clearLog();
        ic.setCapabilityFlags(fcitx::CapabilityFlag::NoFlag);
        for (fcitx::KeySym ks : {FcitxKey_colon, FcitxKey_d, FcitxKey_k, FcitxKey_a}) {
            fcitx::KeyEvent ke(&ic, fcitx::Key(ks));
            (void)ic.keyEvent(ke);
        }
        CHECK(ic.deleted.empty() && ic.committed.empty());

        // (f) Typing only final 'a' after landing on existing ":dk" via cursor move MUST NOT expand
        ic.clearLog();
        ic.setCapabilityFlags(fcitx::CapabilityFlag::SurroundingText);
        ic.surroundingText().setText(":dk", 3, 3);
        ic.updateSurroundingText();
        fcitx::KeyEvent loneA(&ic, fcitx::Key(FcitxKey_a));
        (void)ic.keyEvent(loneA);
        ic.surroundingText().setText(":dka", 4, 4);
        ic.updateSurroundingText();
        CHECK(ic.deleted.empty() && ic.committed.empty());

        // (g) External deleteSurroundingText (e.g. IME rewrite like Lotus) clears typedBuffer
        ic.clearLog();
        ic.surroundingText().setText("", 0, 0);
        ic.updateSurroundingText();
        typed.clear();
        for (fcitx::KeySym ks : {FcitxKey_colon, FcitxKey_d, FcitxKey_k}) {
            fcitx::KeyEvent ke(&ic, fcitx::Key(ks));
            (void)ic.keyEvent(ke);
            typed += fcitx::Key::keySymToUTF8(ks);
            ic.surroundingText().setText(typed, static_cast<unsigned int>(typed.size()), static_cast<unsigned int>(typed.size()));
            ic.updateSurroundingText();
        }
        ic.deleteSurroundingText(-1, 1);
        ic.commitString("k");
        ic.surroundingText().setText(":dk", 3, 3);
        ic.updateSurroundingText();
        fcitx::KeyEvent loneA2(&ic, fcitx::Key(FcitxKey_a));
        (void)ic.keyEvent(loneA2);
        ic.surroundingText().setText(":dka", 4, 4);
        ic.updateSurroundingText();
        CHECK(ic.deleted.size() == 1 && ic.committed.size() == 1 && ic.committed[0] == "k");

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
