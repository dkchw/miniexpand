#include "core/matcher.hpp"
#include "core/unicode.hpp"

#include <unicode/uchar.h>
#include <unicode/utf8.h>

#include <algorithm>
#include <set>

namespace miniexpand {

namespace {

bool isUnicodeWordChar(UChar32 cp) {
    return u_isalnum(cp) || cp == '_';
}

bool isTriggerBoundaryBefore(std::string_view textBeforeCursor, size_t triggerStartByte, std::string_view trigger) {
    if (triggerStartByte == 0 || trigger.empty()) {
        return true;
    }
    // Triggers starting with punctuation (like ':dka' or ';sig') can fire right after whitespace or other text.
    // Triggers starting with Unicode letters/digits/'_' only fire after a non-word boundary to avoid mid-word expansion.
    int32_t fi = 0;
    UChar32 firstCp = 0;
    U8_NEXT(trigger.data(), fi, static_cast<int32_t>(trigger.size()), firstCp);
    if (firstCp < 0 || !isUnicodeWordChar(firstCp)) {
        return true;
    }
    int32_t pi = static_cast<int32_t>(triggerStartByte);
    UChar32 prevCp = 0;
    U8_PREV(textBeforeCursor.data(), 0, pi, prevCp);
    if (prevCp < 0) {
        return true;
    }
    return !isUnicodeWordChar(prevCp);
}

bool containsFolded(std::string_view foldedHaystack, std::string_view foldedNeedle) {
    return foldedHaystack.find(foldedNeedle) != std::string_view::npos;
}

} // namespace

Matcher::Matcher(std::shared_ptr<const ResolvedSnapshot> snapshot)
    : snapshot_(std::move(snapshot)) {
    if (!snapshot_) {
        return;
    }
    caseSensitive_ = snapshot_->base.settings.caseSensitive;

    std::set<size_t, std::greater<size_t>> lengths;
    for (size_t i = 0; i < snapshot_->snippets.size(); ++i) {
        const auto &s = snapshot_->snippets[i];
        if (s.status != SnippetStatus::Active) {
            continue;
        }
        auto cpLen = utf8CodepointCount(s.trigger);
        if (!cpLen.has_value() || *cpLen == 0) {
            continue;
        }
        lengths.insert(*cpLen);
        if (*cpLen > maxTriggerCodepoints_) {
            maxTriggerCodepoints_ = *cpLen;
        }
        matchMap_.emplace(s.matchKey, i);
    }
    distinctCodepointLengthsDesc_.assign(lengths.begin(), lengths.end());
}

std::optional<MatchResult> Matcher::matchSuffix(
    std::string_view textBeforeCursor,
    bool requireBoundary) const {
    if (!snapshot_ || matchMap_.empty() || textBeforeCursor.empty()) {
        return std::nullopt;
    }
    if (!isValidUtf8(textBeforeCursor)) {
        return std::nullopt;
    }

    if (caseSensitive_) {
        // Fast path: zero allocations.
        for (size_t lenCp : distinctCodepointLengthsDesc_) {
            std::string_view tail = utf8TailCodepoints(textBeforeCursor, lenCp);
            if (tail.empty()) continue;
            auto tailCp = utf8CodepointCount(tail);
            if (!tailCp.has_value() || *tailCp != lenCp) {
                continue;
            }
            auto it = matchMap_.find(std::string(tail));
            if (it != matchMap_.end()) {
                const auto &snip = snapshot_->snippets[it->second];
                const size_t startByte = textBeforeCursor.size() - tail.size();
                if (requireBoundary && !isTriggerBoundaryBefore(textBeforeCursor, startByte, snip.trigger)) {
                    continue;
                }
                return MatchResult{&snip, tail.size(), lenCp};
            }
        }
        return std::nullopt;
    }

    // Case-insensitive Unicode path: check original suffix windows from longest to shortest
    // (handles expansion/contraction in Unicode full case folding, e.g. 'ß' -> 'ss').
    const size_t maxLookback = std::min(textBeforeCursor.size(), maxTriggerCodepoints_ * 3 + 4);
    std::vector<size_t> charStarts;
    {
        size_t pos = textBeforeCursor.size();
        while (pos > 0 && charStarts.size() < maxLookback) {
            --pos;
            if ((static_cast<uint8_t>(textBeforeCursor[pos]) & 0xC0) != 0x80) {
                charStarts.push_back(pos);
            }
        }
    }
    // charStarts[0] is last code point start (lenCp = 1), charStarts[k-1] is lenCp = k
    for (size_t k = charStarts.size(); k >= 1; --k) {
        const size_t startByte = charStarts[k - 1];
        std::string_view origSuffix = textBeforeCursor.substr(startByte);
        auto folded = foldCaseUnicode(origSuffix);
        if (!folded.has_value()) {
            continue;
        }
        auto it = matchMap_.find(*folded);
        if (it != matchMap_.end()) {
            const auto &snip = snapshot_->snippets[it->second];
            if (requireBoundary && !isTriggerBoundaryBefore(textBeforeCursor, startByte, snip.trigger)) {
                continue;
            }
            return MatchResult{&snip, origSuffix.size(), k};
        }
    }

    return std::nullopt;
}

std::vector<SearchHit> Matcher::search(
    std::string_view query,
    bool includeDisabled,
    bool includeShadowed) const {
    std::vector<SearchHit> hits;
    if (!snapshot_) {
        return hits;
    }

    const auto foldedQueryOpt = foldCaseUnicode(query);
    const std::string foldedQuery = foldedQueryOpt.value_or(std::string(query));

    for (size_t i = 0; i < snapshot_->snippets.size(); ++i) {
        const auto &s = snapshot_->snippets[i];
        if (!includeDisabled && (s.status == SnippetStatus::Disabled || s.status == SnippetStatus::ProfileDisabled)) {
            continue;
        }
        if (!includeShadowed && s.status == SnippetStatus::Shadowed) {
            continue;
        }

        int score = 0;
        if (!foldedQuery.empty()) {
            const std::string fTrig = foldCaseUnicode(s.trigger).value_or(s.trigger);
            const std::string fProf = foldCaseUnicode(s.profileId).value_or(s.profileId);
            const std::string fDesc = foldCaseUnicode(s.description).value_or(s.description);
            const std::string fRep = foldCaseUnicode(s.replace).value_or(s.replace);

            if (fTrig == foldedQuery) score = 1000;
            else if (fTrig.rfind(foldedQuery, 0) == 0) score = 800;
            else if (containsFolded(fTrig, foldedQuery)) score = 600;
            else if (containsFolded(fDesc, foldedQuery)) score = 400;
            else if (containsFolded(fProf, foldedQuery)) score = 300;
            else {
                bool tagMatch = false;
                for (const auto &tag : s.tags) {
                    const std::string fTag = foldCaseUnicode(tag).value_or(tag);
                    if (containsFolded(fTag, foldedQuery)) {
                        tagMatch = true;
                        break;
                    }
                }
                if (tagMatch) score = 350;
                else if (containsFolded(fRep, foldedQuery)) score = 200;
                else continue;
            }
        } else {
            score = 100;
        }

        // Favor active winners over shadowed/disabled entries
        if (s.status == SnippetStatus::Active) score += 50;
        else if (s.status == SnippetStatus::Shadowed) score += 10;

        hits.push_back(SearchHit{i, score});
    }

    std::sort(hits.begin(), hits.end(), [&](const SearchHit &a, const SearchHit &b) {
        if (a.score != b.score) return a.score > b.score;
        const auto &sa = snapshot_->snippets[a.snippetIndex];
        const auto &sb = snapshot_->snippets[b.snippetIndex];
        if (sa.status != sb.status) {
            return static_cast<int>(sa.status) < static_cast<int>(sb.status);
        }
        if (sa.profilePriority != sb.profilePriority) {
            return sa.profilePriority > sb.profilePriority;
        }
        if (sa.trigger != sb.trigger) return sa.trigger < sb.trigger;
        return sa.profileId < sb.profileId;
    });

    return hits;
}

} // namespace miniexpand
