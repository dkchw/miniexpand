#pragma once

#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextproperty.h>

#include <cstdint>
#include <string>

namespace miniexpand::fcitx_addon {

// Per-input-context transient state. Never retains raw typed text across events.
class MiniExpandContextState : public fcitx::InputContextProperty {
public:
    bool inlineActive = false;
    std::string inlineQuery;
    fcitx::ICUUID inlineContextUuid{};

    // Reentrancy guard to prevent recursive expansion
    int reentrancyDepth = 0;

    void resetAll();
    void clearInline();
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
