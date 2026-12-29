#pragma once

#include "core/matcher.hpp"

#include <fcitx/candidatelist.h>

#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace miniexpand::fcitx_addon {

using CandidateCommitCallback = std::function<void(fcitx::InputContext *, const std::string &)>;

class SnippetCandidateWord : public fcitx::CandidateWord {
public:
    SnippetCandidateWord(
        fcitx::Text labelText,
        fcitx::Text commentText,
        std::string replacement,
        CandidateCommitCallback onCommit);

    void select(fcitx::InputContext *inputContext) const override;
    const std::string &replacement() const { return replacement_; }

private:
    std::string replacement_;
    CandidateCommitCallback onCommit_;
};

std::unique_ptr<fcitx::CommonCandidateList> buildInlineCandidateList(
    const Matcher &matcher,
    std::string_view query,
    bool showDisabled,
    bool showShadowed,
    bool showPreview,
    CandidateCommitCallback onCommit);

} // namespace miniexpand::fcitx_addon
