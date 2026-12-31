#pragma once

#include "core/matcher.hpp"
#include "core/state.hpp"
#include "fcitx5/context.hpp"

#include <fcitx-utils/event.h>
#include <fcitx-utils/eventloopinterface.h>
#include <fcitx-utils/handlertable.h>
#include <fcitx-utils/key.h>
#include <fcitx/addonfactory.h>
#include <fcitx/addoninstance.h>
#include <fcitx/addonmanager.h>
#include <fcitx/event.h>
#include <fcitx/instance.h>

#include <memory>
#include <vector>

namespace miniexpand::fcitx_addon {

class MiniExpandAddon final : public fcitx::AddonInstance {
public:
    explicit MiniExpandAddon(fcitx::Instance *instance);
    ~MiniExpandAddon() override;

    void reloadConfig() override;

    void commitInlineCandidate(fcitx::InputContext *ic, const std::string &replacement);

private:
    void setupWatcher();
    void scheduleReload();
    void clearAllContextStates();

    bool isContextUnsafe(fcitx::InputContext *ic) const;
    bool hasActiveComposition(fcitx::InputContext *ic) const;
    bool canUseSurroundingText(fcitx::InputContext *ic, std::string_view &beforeCursorOut, unsigned int &cursorOut) const;

    void onPreKeyEvent(fcitx::KeyEvent &event);
    void onPostKeyEvent(fcitx::KeyEvent &event);
    void onCommitString(fcitx::CommitStringEvent &event);
    void onExternalDeleteSurrounding(fcitx::InputContext *ic);
    void onSurroundingTextUpdated(fcitx::SurroundingTextUpdatedEvent &event);
    void onInvalidateContext(fcitx::InputContext *ic, bool destroyed = false);

    void recordAutoCommitEvidence(fcitx::InputContext *ic, MiniExpandContextState *state, std::string_view utf8);
    void handleAutoKeyEvent(fcitx::KeyEvent &event, MiniExpandContextState *state);
    void tryAutomaticExpansion(fcitx::InputContext *ic, MiniExpandContextState *state);

    void handleInlineKeyEvent(fcitx::KeyEvent &event, MiniExpandContextState *state);
    void updateInlinePanel(fcitx::InputContext *ic, MiniExpandContextState *state);
    void cancelInline(fcitx::InputContext *ic, MiniExpandContextState *state, bool destroyed = false);

    void tryExplicitExpansion(fcitx::KeyEvent &event, MiniExpandContextState *state);

    fcitx::Instance *instance_;
    fcitx::FactoryFor<MiniExpandContextState> stateFactory_;
    std::vector<std::unique_ptr<fcitx::HandlerTableEntry<fcitx::EventHandler>>> eventHandlers_;

    DirectoryWatcher watcher_;
    std::unique_ptr<fcitx::EventSourceIO> watchEvent_;
    std::unique_ptr<fcitx::EventSourceTime> debounceTimer_;
    std::vector<std::filesystem::path> watchedTargets_;

    std::shared_ptr<const Matcher> matcher_;
    size_t maxTypedBufferBytes_ = 64;
    fcitx::Key confirmKey_;
    fcitx::Key inlineSearchKey_;
};

class MiniExpandAddonFactory final : public fcitx::AddonFactory {
public:
    fcitx::AddonInstance *create(fcitx::AddonManager *manager) override {
        return new MiniExpandAddon(manager->instance());
    }
};

} // namespace miniexpand::fcitx_addon
