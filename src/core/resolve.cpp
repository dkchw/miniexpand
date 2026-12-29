#include "core/resolve.hpp"

#include <algorithm>
#include <cmath>
#include <set>

namespace miniexpand {

std::string_view toString(SnippetStatus status) {
    switch (status) {
    case SnippetStatus::Active:
        return "active";
    case SnippetStatus::Shadowed:
        return "shadowed";
    case SnippetStatus::Disabled:
        return "disabled";
    case SnippetStatus::ProfileDisabled:
        return "profile-disabled";
    }
    return "disabled";
}

const EffectiveSnippet *ResolvedSnapshot::findActiveByTrigger(std::string_view trigger) const {
    auto key = triggerMatchKey(trigger, base.settings.caseSensitive);
    if (!key.has_value()) {
        return nullptr;
    }
    auto it = activeByMatchKey.find(*key);
    if (it == activeByMatchKey.end()) {
        return nullptr;
    }
    return &snippets[it->second];
}

const EffectiveSnippet *ResolvedSnapshot::findByIdentity(
    std::string_view profileId,
    std::string_view trigger) const {
    for (const auto &s : snippets) {
        if (s.profileId == profileId && s.trigger == trigger) {
            return &s;
        }
    }
    return nullptr;
}

ResolvedSnapshot resolveSnapshot(
    const BaseConfig &base,
    const OverridesConfig &overrides,
    bool baseLoaded,
    bool overridesValid,
    const std::vector<std::string> &diagnostics) {
    ResolvedSnapshot snap;
    snap.base = base;
    snap.baseLoaded = baseLoaded;
    snap.overridesValid = overridesValid;
    snap.diagnostics = diagnostics;

    if (overridesValid) {
        snap.overrides = overrides;
        pruneRedundantOverrides(snap.base, snap.overrides);
        snap.revision = overrides.revision;
        snap.activationToken = overrides.activationToken;
        snap.activePreset = snap.overrides.activePreset;
    } else {
        snap.overrides.schemaVersion = kSchemaVersion;
        snap.revision = 0;
    }

    snap.effectiveEnabled = snap.overrides.settings.enabled.value_or(base.settings.enabled);

    // Resolve profiles
    for (const auto &[pid, bprof] : base.profiles) {
        EffectiveProfile ep;
        ep.id = pid;
        ep.baseEnable = bprof.enable;
        ep.basePriority = bprof.priority;
        ep.effectiveEnable = bprof.enable;
        ep.effectivePriority = bprof.priority;

        const ProfileOverride *pov = nullptr;
        if (overridesValid) {
            if (auto it = snap.overrides.profiles.find(pid); it != snap.overrides.profiles.end()) {
                pov = &it->second;
                if (pov->enable.has_value()) {
                    ep.effectiveEnable = *pov->enable;
                    ep.isEnableOverridden = (ep.effectiveEnable != ep.baseEnable);
                }
                if (pov->priority.has_value()) {
                    ep.effectivePriority = *pov->priority;
                    ep.isPriorityOverridden = (ep.effectivePriority != ep.basePriority);
                }
            }
        }
        snap.profiles.emplace(pid, std::move(ep));
    }

    // Collect effective snippet identities per profile
    for (const auto &[pid, bprof] : base.profiles) {
        const auto &ep = snap.profiles.at(pid);
        const ProfileOverride *pov = nullptr;
        if (overridesValid) {
            if (auto it = snap.overrides.profiles.find(pid); it != snap.overrides.profiles.end()) {
                pov = &it->second;
            }
        }

        std::set<std::string> triggers;
        for (const auto &[trig, _] : bprof.snippets) triggers.insert(trig);
        if (pov) {
            for (const auto &[trig, _] : pov->snippets) triggers.insert(trig);
        }

        for (const auto &trig : triggers) {
            EffectiveSnippet es;
            es.profileId = pid;
            es.trigger = trig;
            auto mk = triggerMatchKey(trig, base.settings.caseSensitive);
            es.matchKey = mk.value_or(trig);
            es.profileEnabled = ep.effectiveEnable;
            es.profilePriority = ep.effectivePriority;

            auto bit = bprof.snippets.find(trig);
            if (bit != bprof.snippets.end()) {
                es.baseExists = true;
                es.baseEnable = bit->second.enable;
                es.effectiveEnable = bit->second.enable;
                es.replace = bit->second.replace;
                es.description = bit->second.description;
                es.tags = bit->second.tags;
            }

            if (pov) {
                if (auto oit = pov->snippets.find(trig); oit != pov->snippets.end()) {
                    const auto &sov = oit->second;
                    if (sov.isUpsert()) {
                        es.isTemporary = true;
                        es.replace = *sov.replace;
                        es.effectiveEnable = sov.enable.value_or(true);
                        if (sov.description.has_value()) {
                            es.description = *sov.description;
                        } else if (!es.baseExists) {
                            es.description.clear();
                        }
                        if (sov.tags.has_value()) {
                            es.tags = *sov.tags;
                        } else if (!es.baseExists) {
                            es.tags.clear();
                        }
                    } else if (sov.enable.has_value()) {
                        es.effectiveEnable = *sov.enable;
                    }
                    es.isEnableOverridden = es.baseExists && (es.effectiveEnable != es.baseEnable);
                }
            }

            snap.profiles.at(pid).snippetCount += 1;
            snap.snippets.push_back(std::move(es));
        }
    }

    // Group candidate indices by matchKey
    std::unordered_map<std::string, std::vector<size_t>> groups;
    for (size_t i = 0; i < snap.snippets.size(); ++i) {
        groups[snap.snippets[i].matchKey].push_back(i);
    }

    // Resolve winners deterministically: higher priority wins, then profileId ascending bytewise
    for (auto &[matchKey, indices] : groups) {
        std::vector<size_t> enabledCandidates;
        for (size_t idx : indices) {
            auto &s = snap.snippets[idx];
            if (!s.profileEnabled) {
                s.status = SnippetStatus::ProfileDisabled;
                s.shadowedReason = "profile \"" + s.profileId + "\" is disabled";
            } else if (!s.effectiveEnable) {
                s.status = SnippetStatus::Disabled;
                s.shadowedReason = "snippet is disabled";
            } else {
                enabledCandidates.push_back(idx);
            }
        }

        if (enabledCandidates.empty()) {
            continue;
        }

        std::sort(enabledCandidates.begin(), enabledCandidates.end(),
                  [&](size_t a, size_t b) {
                      const auto &sa = snap.snippets[a];
                      const auto &sb = snap.snippets[b];
                      if (sa.profilePriority != sb.profilePriority) {
                          return sa.profilePriority > sb.profilePriority;
                      }
                      return sa.profileId < sb.profileId; // ascending bytewise
                  });

        const size_t winIdx = enabledCandidates.front();
        auto &winner = snap.snippets[winIdx];
        winner.status = SnippetStatus::Active;
        winner.winnerProfileId = winner.profileId;
        snap.activeByMatchKey.emplace(matchKey, winIdx);
        snap.profiles.at(winner.profileId).activeSnippetCount += 1;

        // Detect exact priority ties at winning priority
        std::vector<std::string> tiedProfiles;
        tiedProfiles.push_back(winner.profileId);
        for (size_t k = 1; k < enabledCandidates.size(); ++k) {
            auto &loser = snap.snippets[enabledCandidates[k]];
            loser.status = SnippetStatus::Shadowed;
            loser.winnerProfileId = winner.profileId;
            if (loser.profilePriority == winner.profilePriority) {
                loser.isTieConflict = true;
                winner.isTieConflict = true;
                tiedProfiles.push_back(loser.profileId);
                loser.shadowedReason = "tie at priority " + std::to_string(winner.profilePriority) +
                                       "; \"" + winner.profileId + "\" wins bytewise";
            } else {
                loser.shadowedReason = "shadowed by \"" + winner.profileId + "\" (priority " +
                                       std::to_string(winner.profilePriority) + " > " +
                                       std::to_string(loser.profilePriority) + ")";
            }
        }

        if (tiedProfiles.size() > 1) {
            ConflictWarning cw;
            cw.matchKey = matchKey;
            cw.winningProfileId = winner.profileId;
            cw.tiedProfileIds = tiedProfiles;
            cw.priority = winner.profilePriority;

            std::string msg = "Priority tie (" + std::to_string(winner.profilePriority) +
                              ") for trigger \"" + winner.trigger + "\" across profiles [";
            for (size_t t = 0; t < tiedProfiles.size(); ++t) {
                if (t > 0) msg += ", ";
                msg += tiedProfiles[t];
            }
            msg += "]; \"" + winner.profileId + "\" wins by ascending profile ID";
            snap.warnings.push_back(std::move(msg));
            snap.conflicts.push_back(std::move(cw));
        }
    }

    // Keep snippets ordered deterministically: trigger asc, profile priority desc, profileId asc
    std::sort(snap.snippets.begin(), snap.snippets.end(),
              [](const EffectiveSnippet &a, const EffectiveSnippet &b) {
                  if (a.trigger != b.trigger) return a.trigger < b.trigger;
                  if (a.profilePriority != b.profilePriority) return a.profilePriority > b.profilePriority;
                  return a.profileId < b.profileId;
              });

    // Rebuild activeByMatchKey indices after sorting
    snap.activeByMatchKey.clear();
    for (size_t i = 0; i < snap.snippets.size(); ++i) {
        if (snap.snippets[i].status == SnippetStatus::Active) {
            snap.activeByMatchKey.emplace(snap.snippets[i].matchKey, i);
        }
    }

    snap.pendingChangeCount = countPendingChanges(snap);
    return snap;
}

std::vector<DiffEntry> computeDiff(const ResolvedSnapshot &snapshot) {
    std::vector<DiffEntry> diffs;
    if (!snapshot.overridesValid) {
        return diffs;
    }

    if (snapshot.overrides.settings.enabled.has_value() &&
        *snapshot.overrides.settings.enabled != snapshot.base.settings.enabled) {
        DiffEntry d;
        d.kind = "global.enabled";
        d.hasOldBool = true;
        d.oldBool = snapshot.base.settings.enabled;
        d.hasNewBool = true;
        d.newBool = *snapshot.overrides.settings.enabled;
        d.summary = std::string("global enabled: ") +
                    (d.oldBool ? "true" : "false") + " -> " + (d.newBool ? "true" : "false");
        diffs.push_back(std::move(d));
    }

    for (const auto &[pid, pov] : snapshot.overrides.profiles) {
        auto bit = snapshot.base.profiles.find(pid);
        if (bit == snapshot.base.profiles.end()) continue;
        const auto &bprof = bit->second;

        if (pov.enable.has_value() && *pov.enable != bprof.enable) {
            DiffEntry d;
            d.kind = "profile.enable";
            d.profileId = pid;
            d.hasOldBool = true;
            d.oldBool = bprof.enable;
            d.hasNewBool = true;
            d.newBool = *pov.enable;
            d.summary = "profile " + pid + " enable: " +
                        (d.oldBool ? "true" : "false") + " -> " + (d.newBool ? "true" : "false");
            diffs.push_back(std::move(d));
        }

        if (pov.priority.has_value() && *pov.priority != bprof.priority) {
            DiffEntry d;
            d.kind = "profile.priority";
            d.profileId = pid;
            d.hasOldInt = true;
            d.oldInt = bprof.priority;
            d.hasNewInt = true;
            d.newInt = *pov.priority;
            d.summary = "profile " + pid + " priority: " +
                        std::to_string(d.oldInt) + " -> " + std::to_string(d.newInt);
            diffs.push_back(std::move(d));
        }

        for (const auto &[trigger, sov] : pov.snippets) {
            auto bsit = bprof.snippets.find(trigger);
            if (sov.isUpsert()) {
                DiffEntry d;
                d.kind = "snippet.upsert";
                d.profileId = pid;
                d.trigger = trigger;
                d.hasNewBool = true;
                d.newBool = sov.enable.value_or(true);
                d.hasNewText = true;
                d.newText = *sov.replace;
                if (bsit != bprof.snippets.end()) {
                    d.hasOldBool = true;
                    d.oldBool = bsit->second.enable;
                    d.hasOldText = true;
                    d.oldText = bsit->second.replace;
                    d.summary = "snippet replace " + pid + " \"" + trigger + "\"";
                } else {
                    d.summary = "snippet add " + pid + " \"" + trigger + "\"";
                }
                diffs.push_back(std::move(d));
            } else if (bsit != bprof.snippets.end() && sov.enable.has_value() &&
                       *sov.enable != bsit->second.enable) {
                DiffEntry d;
                d.kind = "snippet.enable";
                d.profileId = pid;
                d.trigger = trigger;
                d.hasOldBool = true;
                d.oldBool = bsit->second.enable;
                d.hasNewBool = true;
                d.newBool = *sov.enable;
                d.summary = "snippet " + pid + " \"" + trigger + "\" enable: " +
                            (d.oldBool ? "true" : "false") + " -> " + (d.newBool ? "true" : "false");
                diffs.push_back(std::move(d));
            }
        }
    }

    return diffs;
}

size_t countPendingChanges(const ResolvedSnapshot &snapshot) {
    return computeDiff(snapshot).size();
}

std::map<std::string, int64_t> computeReorderedPriorities(
    const std::vector<std::string> &orderedProfileIds,
    const std::map<std::string, EffectiveProfile> &currentProfiles) {
    std::map<std::string, int64_t> result;
    const size_t n = orderedProfileIds.size();
    if (n == 0) {
        return result;
    }

    // Choose deterministic step (10 for small sets, 1 if large) so all stay in [kMinPriority, kMaxPriority].
    int64_t step = (n <= 10000) ? 10 : 1;
    int64_t maxVal = std::max<int64_t>(100, static_cast<int64_t>(n) * step);
    if (maxVal > kMaxPriority) {
        step = 1;
        maxVal = kMaxPriority;
    }

    int64_t cur = maxVal;
    for (const auto &pid : orderedProfileIds) {
        if (!currentProfiles.contains(pid)) {
            continue;
        }
        result.emplace(pid, std::clamp(cur, kMinPriority, kMaxPriority));
        cur -= step;
    }
    return result;
}

} // namespace miniexpand
