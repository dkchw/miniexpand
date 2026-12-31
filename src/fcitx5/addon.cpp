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

#include <algorithm>
#include <cstdint>
#include <string>

namespace miniexpand::fcitx_addon {

namespace {

constexpr uint64_t kDebounceUsec = 50000; // 50 ms
constexpr uint64_t kAutoEvidenceWindowUsec = 500000; // 500 ms

bool isUsableKeySym(const fcitx::Key &key) {
    return key.isValid();
}

void trimTypedBuffer(std::string &buf, size_t maxBytes) {
    if (buf.size() <= maxBytes) return;
    size_t drop = buf.size() - maxBytes;
    // Advance drop to a UTF-8 codepoint start byte so buffer stays valid UTF-8.
    while (drop < buf.size() && (static_cast<uint8_t>(buf[drop]) & 0xC0) == 0x80) {
        ++drop;
    }
    buf.erase(0, drop);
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

    // Dual-verified automatic mode watchers: require BOTH fresh key/IM-commit evidence
    // (within 500 ms) AND corroborating SurroundingTextUpdated (exact cursor delta + suffix).
    eventHandlers_.push_back(instance_->watchEvent<fcitx::EventType::InputContextCommitString>(
        fcitx::EventWatcherPhase::PostInputMethod,
        [this](fcitx::CommitStringEvent &event) { onCommitString(event); }));
    eventHandlers_.push_back(instance_->watchEvent<fcitx::EventType::InputContextCommitStringWithCursor>(
        fcitx::EventWatcherPhase::PostInputMethod,
        [this](fcitx::CommitStringWithCursorEvent &event) { onExternalDeleteSurrounding(event.inputContext()); }));
    eventHandlers_.push_back(instance_->watchEvent(
        fcitx::EventType::InputContextDeleteSurroundingText,
        fcitx::EventWatcherPhase::PostInputMethod,
        [this](fcitx::Event &event) {
            onExternalDeleteSurrounding(static_cast<fcitx::InputContextEvent &>(event).inputContext());
        }));
    eventHandlers_.push_back(instance_->watchEvent<fcitx::EventType::InputContextSurroundingTextUpdated>(
        fcitx::EventWatcherPhase::PostInputMethod,
        [this](fcitx::SurroundingTextUpdatedEvent &event) { onSurroundingTextUpdated(event); }));

    // Invalidation hooks: clear pending inline and auto state on focus, reset, IM switch, capability change, destroy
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
        [this](fcitx::InputContextDestroyedEvent &event) { onInvalidateContext(event.inputContext(), true); }));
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

    size_t maxTriggerBytes = 0;
    for (const auto &s : snap->snippets) {
        if (s.status == SnippetStatus::Active && s.trigger.size() > maxTriggerBytes) {
            maxTriggerBytes = s.trigger.size();
        }
    }
    // Bound transient typedBuffer to the longest active trigger (with small headroom for UTF-8 case folding).
    maxTypedBufferBytes_ = std::max<size_t>(16, maxTriggerBytes * 2);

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
    if (snap->baseLoaded && snap->base.settings.expansionMode == ExpansionMode::Automatic) {
        FCITX_INFO() << "MiniExpand automatic mode enabled (dual-verified: requires fresh key/IM commit "
                        "evidence within 500 ms + exact surrounding-text cursor delta and suffix match).";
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

void MiniExpandAddon::onInvalidateContext(fcitx::InputContext *ic, bool destroyed) {
    if (!ic) return;
    auto *state = ic->propertyFor(&stateFactory_);
    if (!state) return;
    if (state->inlineActive) {
        cancelInline(ic, state, destroyed);
    } else {
        state->resetAll();
    }
}

void MiniExpandAddon::onPreKeyEvent(fcitx::KeyEvent &event) {
    auto *ic = event.inputContext();
    if (!ic) return;
    auto *state = ic->propertyFor(&stateFactory_);
    if (!state || !state->inlineActive) return;

    // If context lost focus, changed identity, became unsafe, or entered composition, cancel without mutating client text.
    if (!ic->hasFocus() || ic->uuid() != state->inlineContextUuid ||
        isContextUnsafe(ic) || instance_->isComposing(ic) ||
        !ic->inputPanel().clientPreedit().empty()) {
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
    if (!ic || !ic->hasFocus() || !matcher_) return;
    auto *state = ic->propertyFor(&stateFactory_);
    if (!state || state->inlineActive || state->reentrancyDepth > 0) {
        return;
    }

    const auto snap = matcher_->snapshot();
    if (!snap || !snap->baseLoaded) {
        return;
    }

    // Inline search shortcut: works even when expansion is paused or surrounding text is unsupported,
    // as long as focus is active, there is no password/sensitive hint, no selection, and no active composition/candidate panel.
    if (event.check(inlineSearchKey_)) {
        if (isContextUnsafe(ic) || hasActiveComposition(ic)) {
            return;
        }
        const auto &surr = ic->surroundingText();
        if (ic->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText) &&
            surr.isValid() && surr.cursor() != surr.anchor()) {
            return;
        }
        state->inlineActive = true;
        state->inlineQuery.clear();
        state->inlineContextUuid = ic->uuid();
        updateInlinePanel(ic, state);
        event.filterAndAccept();
        return;
    }

    // Explicit confirm-key expansion (default) or dual-verified automatic keystroke evidence.
    if (snap->base.settings.expansionMode == ExpansionMode::Explicit && event.check(confirmKey_)) {
        tryExplicitExpansion(event, state);
    } else if (snap->base.settings.expansionMode == ExpansionMode::Automatic) {
        handleAutoKeyEvent(event, state);
    }
}

void MiniExpandAddon::recordAutoCommitEvidence(
    fcitx::InputContext *ic,
    MiniExpandContextState *state,
    std::string_view utf8) {
    if (!ic || !state || utf8.empty() || !isValidUtf8(utf8) || hasForbiddenControlChars(utf8, false)) {
        return;
    }
    auto cpCount = utf8CodepointCount(utf8);
    if (!cpCount.has_value() || *cpCount == 0) {
        return;
    }

    const uint64_t nowUs = fcitx::now(CLOCK_MONOTONIC);
    if (state->hasPendingCommit &&
        (state->pendingContextUuid != ic->uuid() ||
         nowUs - state->pendingTimestampUs > kAutoEvidenceWindowUsec)) {
        state->clearAutoState();
    }

    if (!state->hasPendingCommit) {
        state->hasPendingCommit = true;
        state->pendingContextUuid = ic->uuid();
        state->pendingText.clear();
        state->pendingCodepoints = 0;
        if (state->lastConfirmedValid) {
            state->pendingHasAnchor = true;
            state->pendingAnchorCursor = state->lastConfirmedCursor;
        } else if (ic->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText) &&
                   ic->surroundingText().isValid() &&
                   ic->surroundingText().cursor() == ic->surroundingText().anchor()) {
            state->pendingHasAnchor = true;
            state->pendingAnchorCursor = ic->surroundingText().cursor();
        } else {
            state->pendingHasAnchor = false;
            state->pendingAnchorCursor = 0;
        }
    }

    state->awaitingBackspaceEcho = false;
    state->pendingText.append(utf8);
    state->pendingCodepoints += *cpCount;
    state->pendingTimestampUs = nowUs;

    state->typedBuffer.append(utf8);
    trimTypedBuffer(state->typedBuffer, maxTypedBufferBytes_);
}

void MiniExpandAddon::handleAutoKeyEvent(fcitx::KeyEvent &event, MiniExpandContextState *state) {
    auto *ic = event.inputContext();
    const auto snap = matcher_->snapshot();
    if (!snap || !snap->effectiveEnabled || !ic || !ic->hasFocus() ||
        isContextUnsafe(ic) || hasActiveComposition(ic)) {
        state->clearAutoState();
        return;
    }
    const auto key = event.key();
    if (key.isModifier()) {
        return;
    }

    // Any Ctrl/Alt/Super shortcut (paste Ctrl+V, undo Ctrl+Z, redo Ctrl+Y, select-all Ctrl+A, etc.)
    // immediately invalidates the typed buffer and pending commit evidence.
    if (key.states().test(fcitx::KeyState::Ctrl) ||
        key.states().test(fcitx::KeyState::Alt) ||
        key.states().test(fcitx::KeyState::Super)) {
        state->clearAutoState();
        return;
    }

    if (key.check(FcitxKey_BackSpace)) {
        // Never allow selection deletion or backspace itself to trigger expansion.
        if (ic->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText) &&
            ic->surroundingText().isValid() &&
            ic->surroundingText().cursor() != ic->surroundingText().anchor()) {
            state->clearAutoState();
            return;
        }
        if (state->hasPendingCommit && popLastUtf8Codepoint(state->pendingText) && state->pendingCodepoints > 0) {
            state->pendingCodepoints -= 1;
            if (state->pendingCodepoints == 0) {
                state->clearPendingCommit();
            }
        } else if (state->lastConfirmedValid && state->lastConfirmedCursor > 0) {
            state->awaitingBackspaceEcho = true;
            state->expectedBackspaceCursor = state->lastConfirmedCursor - 1;
            state->backspaceTimestampUs = fcitx::now(CLOCK_MONOTONIC);
        } else {
            state->clearAutoState();
            return;
        }
        if (!popLastUtf8Codepoint(state->typedBuffer)) {
            state->clearAutoState();
        }
        return;
    }

    if (key.isCursorMove() ||
        key.check(FcitxKey_Return) || key.check(FcitxKey_KP_Enter) ||
        key.check(FcitxKey_Tab) || key.check(FcitxKey_ISO_Left_Tab) ||
        key.check(FcitxKey_Escape) || key.check(FcitxKey_Delete) ||
        key.check(FcitxKey_Insert)) {
        state->clearAutoState();
        return;
    }

    std::string utf8 = fcitx::Key::keySymToUTF8(key.sym());
    if (utf8.empty() || hasForbiddenControlChars(utf8, false)) {
        state->clearAutoState();
        return;
    }

    recordAutoCommitEvidence(ic, state, utf8);
}

void MiniExpandAddon::onCommitString(fcitx::CommitStringEvent &event) {
    auto *ic = event.inputContext();
    if (!ic || !matcher_) return;
    auto *state = ic->propertyFor(&stateFactory_);
    if (!state || state->reentrancyDepth > 0 || state->inlineActive) return;

    const auto snap = matcher_->snapshot();
    if (!snap || !snap->baseLoaded || !snap->effectiveEnabled ||
        snap->base.settings.expansionMode != ExpansionMode::Automatic) {
        return;
    }
    if (!ic->hasFocus() || isContextUnsafe(ic) || hasActiveComposition(ic)) {
        state->clearAutoState();
        return;
    }
    recordAutoCommitEvidence(ic, state, event.text());
}

void MiniExpandAddon::onExternalDeleteSurrounding(fcitx::InputContext *ic) {
    if (!ic) return;
    auto *state = ic->propertyFor(&stateFactory_);
    if (!state || state->reentrancyDepth > 0) return;
    state->clearAutoState();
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
    if (!snap || !snap->effectiveEnabled || !ic->hasFocus() ||
        ic->frontendName() == "xim" || isContextUnsafe(ic) || hasActiveComposition(ic)) {
        state->clearAutoState();
        return;
    }

    std::string_view beforeCursor;
    unsigned int cursor = 0;
    if (!canUseSurroundingText(ic, beforeCursor, cursor)) {
        state->clearAutoState();
        return;
    }

    const uint64_t nowUs = fcitx::now(CLOCK_MONOTONIC);

    // Handle expected echo from a single-character BackSpace during trigger entry.
    if (state->awaitingBackspaceEcho) {
        const bool ok = (nowUs - state->backspaceTimestampUs <= kAutoEvidenceWindowUsec) &&
                        (cursor == state->expectedBackspaceCursor);
        state->awaitingBackspaceEcho = false;
        if (!ok) {
            state->clearAutoState();
        }
        state->lastConfirmedValid = true;
        state->lastConfirmedCursor = cursor;
        return;
    }

    // Without fresh pending commit evidence, treat this update as navigation/paste/undo/app edit.
    if (!state->hasPendingCommit ||
        state->pendingContextUuid != ic->uuid() ||
        nowUs - state->pendingTimestampUs > kAutoEvidenceWindowUsec) {
        state->clearAutoState();
        state->lastConfirmedValid = true;
        state->lastConfirmedCursor = cursor;
        return;
    }

    // Require exact cursor delta when anchor was known.
    if (state->pendingHasAnchor) {
        const uint64_t expectedCursor = static_cast<uint64_t>(state->pendingAnchorCursor) +
                                        static_cast<uint64_t>(state->pendingCodepoints);
        if (static_cast<uint64_t>(cursor) != expectedCursor) {
            state->clearAutoState();
            state->lastConfirmedValid = true;
            state->lastConfirmedCursor = cursor;
            return;
        }
    }

    // Require the newly confirmed surrounding text to end with the exact committed characters.
    if (beforeCursor.size() < state->pendingText.size() ||
        beforeCursor.substr(beforeCursor.size() - state->pendingText.size()) != state->pendingText) {
        state->clearAutoState();
        state->lastConfirmedValid = true;
        state->lastConfirmedCursor = cursor;
        return;
    }

    // Evidence verified! Consume pending commit while retaining bounded typedBuffer.
    state->clearPendingCommit();
    state->lastConfirmedValid = true;
    state->lastConfirmedCursor = cursor;

    // Dual-verify match against BOTH fresh surrounding text AND consecutive typedBuffer.
    auto surrMatch = matcher_->matchSuffix(beforeCursor, /*requireBoundary=*/true);
    if (!surrMatch.has_value() || !surrMatch->snippet) {
        return;
    }
    auto typedMatch = matcher_->matchSuffix(state->typedBuffer, /*requireBoundary=*/false);
    if (!typedMatch.has_value() || typedMatch->snippet != surrMatch->snippet) {
        return;
    }

    const size_t delChars = surrMatch->matchedOriginalCodepoints;
    if (delChars == 0 || delChars > cursor) {
        return;
    }

    // Final safety revalidation immediately before separate non-atomic delete + commit requests.
    if (!ic->hasFocus() || isContextUnsafe(ic) || hasActiveComposition(ic) ||
        !ic->surroundingText().isValid() ||
        ic->surroundingText().cursor() != ic->surroundingText().anchor()) {
        state->clearAutoState();
        return;
    }

    ReentrancyGuard guard(state->reentrancyDepth);
    state->clearAutoState(); // prevents echo/recursion even if replacement contains a trigger
    ic->deleteSurroundingText(-static_cast<int>(delChars), static_cast<unsigned int>(delChars));
    if (!surrMatch->snippet->replace.empty()) {
        ic->commitString(surrMatch->snippet->replace);
    }
}

void MiniExpandAddon::tryExplicitExpansion(fcitx::KeyEvent &event, MiniExpandContextState *state) {
    auto *ic = event.inputContext();
    const auto snap = matcher_->snapshot();
    if (!snap || !snap->effectiveEnabled) {
        return;
    }
    if (!ic || !ic->hasFocus() || state->reentrancyDepth > 0 ||
        isContextUnsafe(ic) || hasActiveComposition(ic)) {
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

    // Revalidate context safety and surrounding text state immediately before issuing requests.
    // Note: deleteSurroundingText and commitString are separate frontend requests and are not
    // guaranteed atomic across all Wayland/X11 clients.
    if (!ic->hasFocus() || isContextUnsafe(ic) || hasActiveComposition(ic) ||
        !ic->surroundingText().isValid() ||
        ic->surroundingText().cursor() != ic->surroundingText().anchor()) {
        return;
    }

    ReentrancyGuard guard(state->reentrancyDepth);
    ic->deleteSurroundingText(-static_cast<int>(delChars), static_cast<unsigned int>(delChars));
    if (!match->snippet->replace.empty()) {
        ic->commitString(match->snippet->replace);
    }
    event.filterAndAccept();
}

void MiniExpandAddon::commitInlineCandidate(fcitx::InputContext *ic, const std::string &replacement) {
    if (!ic || !ic->hasFocus()) return;
    auto *state = ic->propertyFor(&stateFactory_);
    if (!state || !state->inlineActive || state->reentrancyDepth > 0) return;

    // Revalidate identity, sensitive hints, composition, and selection immediately before insertion
    // (critical for mouse-driven candidate selection via KIMPanel/ClassicUI).
    if (ic->uuid() != state->inlineContextUuid ||
        isContextUnsafe(ic) ||
        instance_->isComposing(ic) ||
        !ic->inputPanel().clientPreedit().empty()) {
        cancelInline(ic, state);
        return;
    }
    if (ic->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText)) {
        const auto &surr = ic->surroundingText();
        if (surr.isValid() && surr.cursor() != surr.anchor()) {
            cancelInline(ic, state);
            return;
        }
    }

    ReentrancyGuard guard(state->reentrancyDepth);
    state->clearInline();
    ic->inputPanel().reset();
    ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel, true);
    if (!replacement.empty()) {
        ic->commitString(replacement);
    }
}

void MiniExpandAddon::cancelInline(fcitx::InputContext *ic, MiniExpandContextState *state, bool destroyed) {
    state->clearInline();
    if (!ic) return;
    ic->inputPanel().reset();
    if (!destroyed) {
        ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel, true);
    }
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
