#include "fcitx5/context.hpp"

namespace miniexpand::fcitx_addon {

void MiniExpandContextState::resetAll() {
    clearInline();
    clearAutoState();
}

void MiniExpandContextState::clearInline() {
    inlineActive = false;
    inlineQuery.clear();
    inlineContextUuid = {};
}

void MiniExpandContextState::clearPendingCommit() {
    hasPendingCommit = false;
    pendingContextUuid = {};
    pendingText.clear();
    pendingCodepoints = 0;
    pendingHasAnchor = false;
    pendingAnchorCursor = 0;
    pendingTimestampUs = 0;
}

void MiniExpandContextState::clearAutoState() {
    typedBuffer.clear();
    clearPendingCommit();
    awaitingBackspaceEcho = false;
    expectedBackspaceCursor = 0;
    backspaceTimestampUs = 0;
    lastConfirmedValid = false;
    lastConfirmedCursor = 0;
}

} // namespace miniexpand::fcitx_addon
