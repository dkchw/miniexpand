#pragma once

#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextproperty.h>

#include <cstdint>
#include <string>

namespace miniexpand::fcitx_addon {

// Per-input-context transient state. Never logged or persisted; typedBuffer is
// capped to maxTriggerBytes and cleared on navigation, shortcuts, focus loss,
// reset, IM switch, sensitive hints, reload, pause, or expansion.
class MiniExpandContextState : public fcitx::InputContextProperty {
public:
    bool inlineActive = false;
    std::string inlineQuery;
    fcitx::ICUUID inlineContextUuid{};

    // Reentrancy guard to prevent recursive expansion
    int reentrancyDepth = 0;

    // Dual-verification state for automatic expansion mode (RAM-only, short-lived)
    std::string typedBuffer;
    bool hasPendingCommit = false;
    fcitx::ICUUID pendingContextUuid{};
    std::string pendingText;
    size_t pendingCodepoints = 0;
    bool pendingHasAnchor = false;
    unsigned int pendingAnchorCursor = 0;
    uint64_t pendingTimestampUs = 0;

    bool awaitingBackspaceEcho = false;
    unsigned int expectedBackspaceCursor = 0;
    uint64_t backspaceTimestampUs = 0;

    bool lastConfirmedValid = false;
    unsigned int lastConfirmedCursor = 0;

    void resetAll();
    void clearInline();
    void clearAutoState();
    void clearPendingCommit();
};

class ReentrancyGuard {
public:
    explicit ReentrancyGuard(int &depth) : depth_(depth) { ++depth_; }
    ~ReentrancyGuard() { --depth_; }
    ReentrancyGuard(const ReentrancyGuard &) = delete;
    ReentrancyGuard &operator=(const ReentrancyGuard &) = delete;

private:
    int &depth_;
};

} // namespace miniexpand::fcitx_addon
