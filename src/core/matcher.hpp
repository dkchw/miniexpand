#pragma once

#include "core/resolve.hpp"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace miniexpand {

struct MatchResult {
    const EffectiveSnippet *snippet = nullptr;
    size_t matchedOriginalBytes = 0;
    size_t matchedOriginalCodepoints = 0;
};

struct SearchHit {
    size_t snippetIndex = 0;
    int score = 0;
};

// Immutable matcher built from a ResolvedSnapshot; performs no allocation in matchSuffix() for case-sensitive mode
// and no I/O in any method.
class Matcher {
public:
    explicit Matcher(std::shared_ptr<const ResolvedSnapshot> snapshot);

    std::shared_ptr<const ResolvedSnapshot> snapshot() const { return snapshot_; }

    // Finds the longest active trigger immediately at the end of textBeforeCursor.
    // For automatic mode, pass requireBoundary=true to prevent mid-word firing when trigger starts with alnum.
    std::optional<MatchResult> matchSuffix(
        std::string_view textBeforeCursor,
        bool requireBoundary = false) const;

    // Searches snippets with Unicode case-insensitive substring matching and relevance ranking.
    std::vector<SearchHit> search(
        std::string_view query,
        bool includeDisabled,
        bool includeShadowed) const;

    size_t maxTriggerCodepoints() const { return maxTriggerCodepoints_; }

private:
    std::shared_ptr<const ResolvedSnapshot> snapshot_;
    bool caseSensitive_ = true;
    size_t maxTriggerCodepoints_ = 0;
    std::vector<size_t> distinctCodepointLengthsDesc_;
    std::unordered_map<std::string, size_t> matchMap_; // matchKey -> index in snapshot_->snippets
};

} // namespace miniexpand
