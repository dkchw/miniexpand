#include "fcitx5/addon.hpp"
#include "fcitx5/candidates.hpp"
#include "core/paths.hpp"
#include "core/unicode.hpp"

#include <fcitx-utils/capabilityflags.h>
#include <fcitx-utils/keysym.h>
#include <fcitx-utils/log.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/inputpanel.h>

#include <cstdint>
#include <string>

namespace miniexpand::fcitx_addon {

namespace {

constexpr uint64_t kDebounceUsec = 50000; // 50 ms

bool isUsableKeySym(const fcitx::Key &key) {
    return key.isValid();
}

} // namespace

MiniExpandAddon::MiniExpandAddon(fcitx::Instance *instance)
    : instance_(instance),
      stateFactory_([](fcitx::InputContext &) { return new MiniExpandContextState(); }) {
    instance_->inputContextManager().registerProperty("miniexpandState", &stateFactory_);

    reloadConfig();
    setupWatcher();

    // Pre-input-method watcher handles active inline search mode cleanly before the active IME.
    eventHandlers_.push_back(instance_->watchEvent<fcitx::EventType::InputContextKeyEvent>(
        fcitx::EventWatcherPhase::PreInputMethod,
        [this](fcitx::KeyEvent &event) { onPreKeyEvent(event); }));

    // Post-input-method watcher runs AFTER the active IME, so IME candidate selection & composition win Tab.
    eventHandlers_.push_back(instance_->watchEvent<fcitx::EventType::InputContextKeyEvent>(
        fcitx::EventWatcherPhase::PostInputMethod,
        [this](fcitx::KeyEvent &event) { onPostKeyEvent(event); }));

    // Automatic mode (strictly capability-gated & reentrancy-guarded)
    eventHandlers_.push_back(instance_->watchEvent<fcitx::EventType::InputContextSurroundingTextUpdated>(
        fcitx::EventWatcherPhase::PostInputMethod,
        [this](fcitx::SurroundingTextUpdatedEvent &event) { onSurroundingTextUpdated(event); }));

    // Invalidation hooks: clear pending inline/observation state on focus, reset, IM switch, capability change, destroy
    eventHandlers_.push_back(instance_->watchEvent<fcitx::EventType::InputContextFocusIn>(
        fcitx::EventWatcherPhase::PreInputMethod,
        [this](fcitx::FocusInEvent &event) { onInvalidateContext(event.inputContext()); }));
    eventHandlers_.push_back(instance_->watchEvent<fcitx::EventType::InputContextFocusOut>(
        fcitx::EventWatcherPhase::PreInputMethod,
        [this](fcitx::FocusOutEvent &event) { onInvalidateContext(event.inputContext()); }));
    eventHandlers_.push_back(instance_->watchEvent<fcitx::EventType::InputContextReset>(
        fcitx::EventWatcherPhase::PreInputMethod,
        [this](fcitx::ResetEvent &event) { onInvalidateContext(event.inputContext()); }));
    eventHandlers_.push_back(instance_->watchEvent<fcitx::EventType::InputContextSwitchInputMethod>(
        fcitx::EventWatcherPhase::PreInputMethod,
        [this](fcitx::InputContextSwitchInputMethodEvent &event) { onInvalidateContext(event.inputContext()); }));
    eventHandlers_.push_back(instance_->watchEvent<fcitx::EventType::InputContextCapabilityChanged>(
        fcitx::EventWatcherPhase::PreInputMethod,
        [this](fcitx::CapabilityChangedEvent &event) { onInvalidateContext(event.inputContext()); }));
    eventHandlers_.push_back(instance_->watchEvent<fcitx::EventType::InputContextDestroyed>(
        fcitx::EventWatcherPhase::PreInputMethod,
        [this](fcitx::InputContextDestroyedEvent &event) { onInvalidateContext(event.inputContext()); }));
}

MiniExpandAddon::~MiniExpandAddon() {
    debounceTimer_.reset();
    watchEvent_.reset();
    eventHandlers_.clear();
    clearAllContextStates();
    stateFactory_.unregister();
}

void MiniExpandAddon::reloadConfig() {
    auto snap = loadSnapshot();
    matcher_ = std::make_shared<Matcher>(snap);

    fcitx::Key parsedConfirm(snap->base.settings.confirmKey);
    confirmKey_ = isUsableKeySym(parsedConfirm) ? parsedConfirm : fcitx::Key(FcitxKey_Tab);

    fcitx::Key parsedInline(snap->base.settings.inlineSearchKey);
    inlineSearchKey_ = isUsableKeySym(parsedInline)
                           ? parsedInline
                           : fcitx::Key(FcitxKey_semicolon, fcitx::KeyState::Ctrl);

    clearAllContextStates();

    // Privacy-safe log: counts and revision only, never snippet contents or typed text.
    FCITX_INFO() << "MiniExpand reloaded: revision=" << snap->revision
                 << " enabled=" << snap->effectiveEnabled
                 << " mode=" << toString(snap->base.settings.expansionMode)
                 << " active=" << snap->activeByMatchKey.size()
                 << " overridesValid=" << snap->overridesValid;
    for (const auto &diag : snap->diagnostics) {
        FCITX_WARN() << "MiniExpand diagnostic: " << diag;
    }

    // Re-arm directory watcher if active state directory changed
    const Paths paths = resolvePaths();
    std::vector<std::filesystem::path> targets = {paths.configFile};
    if (!paths.persistentStateDir.empty()) {
        targets.push_back(overridesFileIn(paths.persistentStateDir));
        targets.push_back(tokenFileIn(paths.persistentStateDir));
    }
    if (!paths.ephemeralStateDir.empty()) {
        targets.push_back(overridesFileIn(paths.ephemeralStateDir));
        targets.push_back(tokenFileIn(paths.ephemeralStateDir));
    }
    if (targets != watchedTargets_) {
        watchedTargets_ = std::move(targets);
        std::string werr;
        if (!watcher_.init(watchedTargets_, &werr)) {
            FCITX_WARN() << "MiniExpand watcher init failed: " << werr;
        }
    }
}

void MiniExpandAddon::setupWatcher() {
    if (watcher_.fd() < 0) {
        return;
    }
    auto &loop = instance_->eventLoop();
    watchEvent_ = loop.addIOEvent(
        watcher_.fd(),
        fcitx::IOEventFlag::In,
        [this](fcitx::EventSourceIO *, int, fcitx::IOEventFlags) {
            if (watcher_.consumeEvents()) {
                scheduleReload();
            }
            return true;
        });
}

void MiniExpandAddon::scheduleReload() {
    auto &loop = instance_->eventLoop();
    const uint64_t targetUsec = fcitx::now(CLOCK_MONOTONIC) + kDebounceUsec;
    if (!debounceTimer_) {
        debounceTimer_ = loop.addTimeEvent(
            CLOCK_MONOTONIC,
            targetUsec,
            10000,
            [this](fcitx::EventSourceTime *, uint64_t) {
                reloadConfig();
                return false;
            });
    } else {
        debounceTimer_->setTime(targetUsec);
        debounceTimer_->setOneShot();
        debounceTimer_->setEnabled(true);
    }
}

void MiniExpandAddon::clearAllContextStates() {
    instance_->inputContextManager().foreach([this](fcitx::InputContext *ic) {
        if (!ic) return true;
        auto *state = ic->propertyFor(&stateFactory_);
        if (state) {
            if (state->inlineActive) {
                ic->inputPanel().reset();
                ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel, false);
            }
            state->resetAll();
        }
        return true;
    });
}

bool MiniExpandAddon::isContextUnsafe(fcitx::InputContext *ic) const {
    if (!ic) return true;
    const auto caps = ic->capabilityFlags();
    return caps.testAny(fcitx::CapabilityFlag::PasswordOrSensitive) ||
           caps.test(fcitx::CapabilityFlag::Disable);
}

bool MiniExpandAddon::hasActiveComposition(fcitx::InputContext *ic) const {
    if (!ic) return true;
    if (instance_->isComposing(ic)) return true;
    const auto &panel = ic->inputPanel();
    if (!panel.preedit().empty()) return true;
    if (!panel.clientPreedit().empty()) return true;
    if (panel.candidateList() && !panel.candidateList()->empty()) return true;
    return false;
}

bool MiniExpandAddon::canUseSurroundingText(
    fcitx::InputContext *ic,
    std::string_view &beforeCursorOut,
    unsigned int &cursorOut) const {
    if (!ic) return false;
    if (!ic->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText)) {
        return false;
    }
    const auto &surr = ic->surroundingText();
    if (!surr.isValid()) {
        return false;
    }
    // Never expand when a selection is present.
    if (surr.cursor() != surr.anchor()) {
        return false;
    }
    const std::string &text = surr.text();
    if (!isValidUtf8(text)) {
        return false;
    }
    auto byteOffset = utf8ByteOffsetAtCodepoint(text, surr.cursor());
    if (!byteOffset.has_value()) {
        return false;
    }
    beforeCursorOut = std::string_view(text.data(), *byteOffset);
    cursorOut = surr.cursor();
    return true;
}

void MiniExpandAddon::onInvalidateContext(fcitx::InputContext *ic) {
    if (!ic) return;
    auto *state = ic->propertyFor(&stateFactory_);
    if (!state) return;
    if (state->inlineActive) {
        cancelInline(ic, state);
    }
    state->clearObservation();
    state->awaitingPostExpansionUpdate = false;
}

void MiniExpandAddon::onPreKeyEvent(fcitx::KeyEvent &event) {
    auto *ic = event.inputContext();
    if (!ic) return;
    auto *state = ic->propertyFor(&stateFactory_);
    if (!state || !state->inlineActive) return;

    // If focus context became unsafe mid-search, cancel immediately without modifying client text.
    if (isContextUnsafe(ic) || instance_->isComposing(ic)) {
        cancelInline(ic, state);
        return;
    }
    if (event.isRelease()) {
        return;
    }
    handleInlineKeyEvent(event, state);
}

void MiniExpandAddon::onPostKeyEvent(fcitx::KeyEvent &event) {
    if (event.filtered() || event.isRelease()) {
        return;
    }
    auto *ic = event.inputContext();
    if (!ic || !matcher_) return;
    auto *state = ic->propertyFor(&stateFactory_);
    if (!state || state->inlineActive || state->reentrancyDepth > 0) {
        return;
    }

    const auto snap = matcher_->snapshot();
    if (!snap || !snap->baseLoaded) {
        return;
    }

    // Inline search shortcut: works even when paused or when surrounding text is unsupported,
    // as long as there is no password/sensitive hint and no active composition/candidate panel.
    if (event.check(inlineSearchKey_)) {
        if (isContextUnsafe(ic) || hasActiveComposition(ic)) {
            return;
        }
        state->inlineActive = true;
        state->inlineQuery.clear();
        updateInlinePanel(ic, state);
        event.filterAndAccept();
        return;
    }

    // Explicit Tab expansion (default mode)
    if (snap->base.settings.expansionMode == ExpansionMode::Explicit && event.check(confirmKey_)) {
        tryExplicitExpansion(event, state);
    }
}

void MiniExpandAddon::tryExplicitExpansion(fcitx::KeyEvent &event, MiniExpandContextState *state) {
    auto *ic = event.inputContext();
    const auto snap = matcher_->snapshot();
    if (!snap || !snap->effectiveEnabled) {
        return;
    }
    if (isContextUnsafe(ic) || hasActiveComposition(ic)) {
        return;
    }

    std::string_view beforeCursor;
    unsigned int cursor = 0;
    if (!canUseSurroundingText(ic, beforeCursor, cursor)) {
        return;
    }

    auto match = matcher_->matchSuffix(beforeCursor, /*requireBoundary=*/false);
    if (!match.has_value() || !match->snippet) {
        return;
    }
    const size_t delChars = match->matchedOriginalCodepoints;
    if (delChars == 0 || delChars > cursor) {
        return;
    }

    ReentrancyGuard guard(state->reentrancyDepth);
    state->awaitingPostExpansionUpdate = true;

    // Native Fcitx5 replacement: UCS-4 code point units per InputContext::deleteSurroundingTextImpl contract.
    ic->deleteSurroundingText(-static_cast<int>(delChars), static_cast<unsigned int>(delChars));
    if (!match->snippet->replace.empty()) {
        ic->commitString(match->snippet->replace);
    }
    event.filterAndAccept();
}

void MiniExpandAddon::onSurroundingTextUpdated(fcitx::SurroundingTextUpdatedEvent &event) {
    auto *ic = event.inputContext();
    if (!ic || !matcher_) return;
    auto *state = ic->propertyFor(&stateFactory_);
    if (!state || state->inlineActive || state->reentrancyDepth > 0) return;

    const auto snap = matcher_->snapshot();
    if (!snap || !snap->baseLoaded || snap->base.settings.expansionMode != ExpansionMode::Automatic) {
        return;
    }
    tryAutomaticExpansion(ic, state);
}

void MiniExpandAddon::tryAutomaticExpansion(fcitx::InputContext *ic, MiniExpandContextState *state) {
    const auto snap = matcher_->snapshot();
    if (!snap || !snap->effectiveEnabled) {
        state->clearObservation();
        return;
    }
    // Disable automatic mode on XIM or any client lacking safe surrounding text/safety guarantees.
    if (ic->frontendName() == "xim" || isContextUnsafe(ic) || hasActiveComposition(ic)) {
        state->clearObservation();
        return;
    }

    std::string_view beforeCursor;
    unsigned int cursor = 0;
    if (!canUseSurroundingText(ic, beforeCursor, cursor)) {
        state->clearObservation();
        return;
    }

    const uint64_t hash = fnv1a64(beforeCursor);
    if (state->awaitingPostExpansionUpdate) {
        state->awaitingPostExpansionUpdate = false;
        state->lastObservedValid = true;
        state->lastObservedHash = hash;
        state->lastObservedCursor = cursor;
        return;
    }

    const bool forwardCommit = state->lastObservedValid &&
                               cursor > state->lastObservedCursor &&
                               hash != state->lastObservedHash;

    state->lastObservedValid = true;
    state->lastObservedHash = hash;
    state->lastObservedCursor = cursor;

    if (!forwardCommit) {
        return;
    }

    auto match = matcher_->matchSuffix(beforeCursor, /*requireBoundary=*/true);
    if (!match.has_value() || !match->snippet) {
        return;
    }
    const size_t delChars = match->matchedOriginalCodepoints;
    if (delChars == 0 || delChars > cursor) {
        return;
    }

    ReentrancyGuard guard(state->reentrancyDepth);
    state->awaitingPostExpansionUpdate = true;
    ic->deleteSurroundingText(-static_cast<int>(delChars), static_cast<unsigned int>(delChars));
    if (!match->snippet->replace.empty()) {
        ic->commitString(match->snippet->replace);
    }
}

void MiniExpandAddon::commitInlineCandidate(fcitx::InputContext *ic, const std::string &replacement) {
    if (!ic) return;
    auto *state = ic->propertyFor(&stateFactory_);
    if (!state) return;

    ReentrancyGuard guard(state->reentrancyDepth);
    state->clearInline();
    state->awaitingPostExpansionUpdate = true;
    ic->inputPanel().reset();
    ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel, true);
    if (!replacement.empty()) {
        ic->commitString(replacement);
    }
}

void MiniExpandAddon::cancelInline(fcitx::InputContext *ic, MiniExpandContextState *state) {
    state->clearInline();
    ic->inputPanel().reset();
    ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel, true);
}

void MiniExpandAddon::updateInlinePanel(fcitx::InputContext *ic, MiniExpandContextState *state) {
    const auto snap = matcher_->snapshot();
    if (!snap) return;

    auto &panel = ic->inputPanel();
    panel.reset();
    panel.setAuxUp(fcitx::Text(snap->effectiveEnabled ? "MiniExpand: " : "MiniExpand (paused): "));
    panel.setPreedit(fcitx::Text(state->inlineQuery));

    auto list = buildInlineCandidateList(
        *matcher_,
        state->inlineQuery,
        snap->base.lookup.showDisabled,
        snap->base.lookup.showShadowed,
        snap->base.lookup.showPreview,
        [this](fcitx::InputContext *targetIc, const std::string &rep) {
            commitInlineCandidate(targetIc, rep);
        });
    if (list->empty()) {
        panel.setAuxDown(fcitx::Text("No matching snippets"));
    }
    panel.setCandidateList(std::move(list));
    ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel, true);
}

void MiniExpandAddon::handleInlineKeyEvent(fcitx::KeyEvent &event, MiniExpandContextState *state) {
    auto *ic = event.inputContext();
    const auto key = event.key();

    if (key.check(FcitxKey_Escape)) {
        cancelInline(ic, state);
        event.filterAndAccept();
        return;
    }

    auto candList = ic->inputPanel().candidateList();

    if (key.check(FcitxKey_Return) || key.check(FcitxKey_KP_Enter)) {
        if (candList && !candList->empty()) {
            int idx = candList->cursorIndex();
            if (idx < 0 || idx >= candList->size()) idx = 0;
            candList->candidate(idx).select(ic);
        } else {
            cancelInline(ic, state);
        }
        event.filterAndAccept();
        return;
    }

    if (key.check(FcitxKey_Down) || key.check(FcitxKey_Tab) ||
        key.check(FcitxKey_n, fcitx::KeyState::Ctrl)) {
        if (candList && candList->toCursorMovable()) {
            candList->toCursorMovable()->nextCandidate();
            ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel, true);
        }
        event.filterAndAccept();
        return;
    }

    if (key.check(FcitxKey_Up) || key.check(FcitxKey_ISO_Left_Tab) ||
        key.check(FcitxKey_Tab, fcitx::KeyState::Shift) ||
        key.check(FcitxKey_p, fcitx::KeyState::Ctrl)) {
        if (candList && candList->toCursorMovable()) {
            candList->toCursorMovable()->prevCandidate();
            ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel, true);
        }
        event.filterAndAccept();
        return;
    }

    if (key.check(FcitxKey_Page_Down) || key.check(FcitxKey_KP_Page_Down)) {
        if (candList && candList->toPageable() && candList->toPageable()->hasNext()) {
            candList->toPageable()->next();
            ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel, true);
        }
        event.filterAndAccept();
        return;
    }

    if (key.check(FcitxKey_Page_Up) || key.check(FcitxKey_KP_Page_Up)) {
        if (candList && candList->toPageable() && candList->toPageable()->hasPrev()) {
            candList->toPageable()->prev();
            ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel, true);
        }
        event.filterAndAccept();
        return;
    }

    // Quick select via Alt+1..9
    int digitIdx = key.digitSelection(fcitx::KeyState::Alt);
    if (digitIdx >= 0 && digitIdx < 9) {
        if (candList && digitIdx < candList->size()) {
            candList->candidate(digitIdx).select(ic);
        }
        event.filterAndAccept();
        return;
    }

    if (key.check(FcitxKey_BackSpace)) {
        if (!popLastUtf8Codepoint(state->inlineQuery)) {
            cancelInline(ic, state);
        } else {
            updateInlinePanel(ic, state);
        }
        event.filterAndAccept();
        return;
    }

    // Cancel inline search if user invokes another modifier shortcut (do not trap unrelated shortcuts).
    if (key.states().test(fcitx::KeyState::Ctrl) ||
        key.states().test(fcitx::KeyState::Alt) ||
        key.states().test(fcitx::KeyState::Super)) {
        cancelInline(ic, state);
        return;
    }

    // Printable UTF-8 character updates inline filter query
    std::string utf8 = fcitx::Key::keySymToUTF8(key.sym());
    if (!utf8.empty() && !hasForbiddenControlChars(utf8, false)) {
        state->inlineQuery += utf8;
        updateInlinePanel(ic, state);
        event.filterAndAccept();
        return;
    }

    // Ignore bare modifiers while staying in inline search
    if (key.isModifier()) {
        return;
    }

    event.filterAndAccept();
}

} // namespace miniexpand::fcitx_addon

FCITX_ADDON_FACTORY(miniexpand::fcitx_addon::MiniExpandAddonFactory);
