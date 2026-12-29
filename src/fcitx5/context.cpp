#include "fcitx5/context.hpp"

namespace miniexpand::fcitx_addon {

void MiniExpandContextState::resetAll() {
    clearInline();
}

void MiniExpandContextState::clearInline() {
    inlineActive = false;
    inlineQuery.clear();
    inlineContextUuid = {};
}

} // namespace miniexpand::fcitx_addon
