#include "fcitx5/context.hpp"

namespace miniexpand::fcitx_addon {

void MiniExpandContextState::resetAll() {
    clearInline();
    clearObservation();
    awaitingPostExpansionUpdate = false;
}

void MiniExpandContextState::clearInline() {
    inlineActive = false;
    inlineQuery.clear();
}

void MiniExpandContextState::clearObservation() {
    lastObservedValid = false;
    lastObservedHash = 0;
    lastObservedCursor = 0;
}

uint64_t fnv1a64(std::string_view text) {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : text) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

} // namespace miniexpand::fcitx_addon
