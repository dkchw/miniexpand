#pragma once

#include <fcitx/inputcontextproperty.h>

#include <cstdint>
#include <string>

namespace miniexpand::fcitx_addon {

// Per-input-context transient state. Never retains raw typed text across events.
class MiniExpandContextState : public fcitx::InputContextProperty {
public:
    bool inlineActive = false;
    std::string inlineQuery;

    // Reentrancy and echo suppression (for automatic mode & avoiding recursive expansion)
    int reentrancyDepth = 0;
    bool awaitingPostExpansionUpdate = false;

    // Fingerprint (FNV-1a hash + cursor) of last observed surrounding text before cursor
    bool lastObservedValid = false;
    uint64_t lastObservedHash = 0;
    unsigned int lastObservedCursor = 0;

    void resetAll();
    void clearInline();
    void clearObservation();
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

uint64_t fnv1a64(std::string_view text);

} // namespace miniexpand::fcitx_addon
