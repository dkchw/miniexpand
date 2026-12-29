#pragma once

#include "core/config.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace miniexpand {

enum class SnippetStatus {
    Active,
    Shadowed,
    Disabled,
    ProfileDisabled,
};

std::string_view toString(SnippetStatus status);

struct EffectiveProfile {
    std::string id;
    bool baseEnable = true;
    bool effectiveEnable = true;
    int64_t basePriority = 0;
    int64_t effectivePriority = 0;
    bool isEnableOverridden = false;
    bool isPriorityOverridden = false;
    size_t snippetCount = 0;
    size_t activeSnippetCount = 0;
};

struct EffectiveSnippet {
    std::string profileId;
    std::string trigger;
    std::string matchKey; // exact or Unicode folded
    std::string replace;
    std::string description;
    std::vector<std::string> tags;

    bool baseExists = false;
    bool baseEnable = true;
    bool effectiveEnable = true;
    bool isTemporary = false;
    bool isEnableOverridden = false;

    bool profileEnabled = true;
    int64_t profilePriority = 0;

    SnippetStatus status = SnippetStatus::Active;
    std::string winnerProfileId;
    bool isTieConflict = false;
    std::string shadowedReason;
};

struct ConflictWarning {
    std::string matchKey;
    std::string winningProfileId;
    std::vector<std::string> tiedProfileIds;
    int64_t priority = 0;
};

struct DiffEntry {
    std::string kind; // "global.enabled", "preset", "profile.enable", "profile.priority", "snippet.enable", "snippet.upsert"
    std::string profileId;
    std::string trigger;
    std::string summary;
    bool hasOldBool = false;
    bool oldBool = false;
    bool hasNewBool = false;
    bool newBool = false;
    bool hasOldInt = false;
    int64_t oldInt = 0;
    bool hasNewInt = false;
    int64_t newInt = 0;
    bool hasOldText = false;
    std::string oldText;
    bool hasNewText = false;
    std::string newText;
};

struct ResolvedSnapshot {
    BaseConfig base;
    OverridesConfig overrides;
    bool baseLoaded = false;
    bool overridesValid = true;
    bool effectiveEnabled = true;
    uint64_t revision = 0;
    std::string activationToken;
    std::optional<std::string> activePreset;
    size_t pendingChangeCount = 0;

    std::map<std::string, EffectiveProfile> profiles;
    std::vector<EffectiveSnippet> snippets;
    std::unordered_map<std::string, size_t> activeByMatchKey;
    std::vector<ConflictWarning> conflicts;
    std::vector<std::string> warnings;
    std::vector<std::string> diagnostics;

    // Look up effective active winner for a trigger (respecting base.settings.caseSensitive)
    const EffectiveSnippet *findActiveByTrigger(std::string_view trigger) const;

    // Look up a specific snippet by identity (profileId, exact trigger)
    const EffectiveSnippet *findByIdentity(std::string_view profileId, std::string_view trigger) const;
};

// Combines base config + overrides (already validated, or pass overridesValid=false to fail closed to base)
ResolvedSnapshot resolveSnapshot(
    const BaseConfig &base,
    const OverridesConfig &overrides,
    bool baseLoaded,
    bool overridesValid,
    const std::vector<std::string> &diagnostics = {});

// Counts pending effective changes (excluding redundant overrides)
size_t countPendingChanges(const ResolvedSnapshot &snapshot);

// Returns structured list of pending differences between base and effective state
std::vector<DiffEntry> computeDiff(const ResolvedSnapshot &snapshot);

// Computes deterministic unique descending priorities when reordering profiles
// Ordered input list: first element receives highest priority.
std::map<std::string, int64_t> computeReorderedPriorities(
    const std::vector<std::string> &orderedProfileIds,
    const std::map<std::string, EffectiveProfile> &currentProfiles);

} // namespace miniexpand
