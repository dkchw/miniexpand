#include "fcitx5/candidates.hpp"

#include <fcitx-utils/key.h>

#include <algorithm>

namespace miniexpand::fcitx_addon {

namespace {

std::string formatSingleLinePreview(std::string_view text, size_t maxBytes = 64) {
    std::string out;
    out.reserve(std::min(text.size(), maxBytes + 6));
    for (char c : text) {
        if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out.push_back(c);
        if (out.size() >= maxBytes) {
            out += "...";
            break;
        }
    }
    return out;
}

} // namespace

SnippetCandidateWord::SnippetCandidateWord(
    fcitx::Text labelText,
    fcitx::Text commentText,
    std::string replacement,
    CandidateCommitCallback onCommit)
    : fcitx::CandidateWord(std::move(labelText)),
      replacement_(std::move(replacement)),
      onCommit_(std::move(onCommit)) {
    setComment(std::move(commentText));
}

void SnippetCandidateWord::select(fcitx::InputContext *inputContext) const {
    if (onCommit_ && inputContext) {
        onCommit_(inputContext, replacement_);
    }
}

std::unique_ptr<fcitx::CommonCandidateList> buildInlineCandidateList(
    const Matcher &matcher,
    std::string_view query,
    bool showDisabled,
    bool showShadowed,
    bool showPreview,
    CandidateCommitCallback onCommit) {
    auto list = std::make_unique<fcitx::CommonCandidateList>();
    list->setPageSize(9);
    list->setLayoutHint(fcitx::CandidateLayoutHint::Vertical);
    list->setLabels({"1.", "2.", "3.", "4.", "5.", "6.", "7.", "8.", "9."});
    list->setCursorIncludeUnselected(false);
    list->setCursorKeepInSamePage(false);
    list->setCursorPositionAfterPaging(fcitx::CursorPositionAfterPaging::ResetToFirst);

    const auto snap = matcher.snapshot();
    if (!snap) {
        return list;
    }

    auto hits = matcher.search(query, showDisabled, showShadowed);
    for (const auto &hit : hits) {
        const auto &snip = snap->snippets[hit.snippetIndex];
        std::string comment = "[" + snip.profileId;
        if (snip.status != SnippetStatus::Active) {
            comment += ":" + std::string(toString(snip.status));
        }
        if (snip.isTemporary) {
            comment += ",temp";
        }
        comment += "]";
        if (showPreview) {
            comment += " " + formatSingleLinePreview(snip.replace);
        }
        list->append<SnippetCandidateWord>(
            fcitx::Text(snip.trigger),
            fcitx::Text(std::move(comment)),
            snip.replace,
            onCommit);
    }

    if (!list->empty()) {
        list->setGlobalCursorIndex(0);
    }
    return list;
}

} // namespace miniexpand::fcitx_addon
