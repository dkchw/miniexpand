#include "tray/model.hpp"
#include "core/paths.hpp"

#include <algorithm>

namespace miniexpand::tray {

TrayModel::TrayModel(QObject *parent) : QObject(parent) {
    debounceTimer_.setSingleShot(true);
    debounceTimer_.setInterval(50);
    connect(&debounceTimer_, &QTimer::timeout, this, &TrayModel::reload);
    reload();
}

void TrayModel::reload() {
    snapshot_ = loadSnapshot();
    matcher_ = std::make_unique<Matcher>(snapshot_);
    refreshWatcher();
    emit snapshotChanged();
}

void TrayModel::refreshWatcher() {
    const Paths paths = resolvePaths();
    std::vector<std::filesystem::path> targets = {paths.configFile};
    if (!paths.persistentStateDir.empty()) {
        targets.push_back(overridesFileIn(paths.persistentStateDir));
        targets.push_back(tokenFileIn(paths.persistentStateDir));
    }
    if (!paths.ephemeralStateDir.empty()) {
        targets.push_back(overridesFileIn(paths.ephemeralStateDir));
        targets.push_back(tokenFileIn(paths.ephemeralStateDir));
    }
    if (targets != watchedTargets_) {
        watchedTargets_ = std::move(targets);
        notifier_.reset();
        if (watcher_.init(watchedTargets_) && watcher_.fd() >= 0) {
            notifier_ = std::make_unique<QSocketNotifier>(
                watcher_.fd(), QSocketNotifier::Read, this);
            connect(notifier_.get(), &QSocketNotifier::activated, this, [this](QSocketDescriptor) {
                if (watcher_.consumeEvents()) {
                    scheduleReload();
                }
            });
        }
    }
}

void TrayModel::scheduleReload() {
    debounceTimer_.start();
}

MutationResult TrayModel::setGlobalEnabled(bool enabled) {
    auto res = mutateOverrides({}, [enabled](const BaseConfig &, OverridesConfig &ov) {
        MutationResult mr;
        ov.settings.enabled = enabled;
        mr.ok = true;
        return mr;
    });
    if (res.ok) reload();
    return res;
}

MutationResult TrayModel::setProfileEnabled(const std::string &profileId, bool enable) {
    auto res = mutateOverrides({}, [&](const BaseConfig &base, OverridesConfig &ov) {
        MutationResult mr;
        if (!base.profiles.contains(profileId)) {
            mr.notFound = true;
            mr.error = "Unknown profile: " + profileId;
            return mr;
        }
        ov.profiles[profileId].enable = enable;
        ov.activePreset.reset();
        mr.ok = true;
        return mr;
    });
    if (res.ok) reload();
    return res;
}

MutationResult TrayModel::setProfilePriority(const std::string &profileId, int64_t priority) {
    auto res = mutateOverrides({}, [&](const BaseConfig &base, OverridesConfig &ov) {
        MutationResult mr;
        if (!base.profiles.contains(profileId)) {
            mr.notFound = true;
            mr.error = "Unknown profile: " + profileId;
            return mr;
        }
        if (auto perr = validatePriority(priority)) {
            mr.usageError = true;
            mr.error = *perr;
            return mr;
        }
        ov.profiles[profileId].priority = priority;
        mr.ok = true;
        return mr;
    });
    if (res.ok) reload();
    return res;
}

MutationResult TrayModel::reorderProfiles(const std::vector<std::string> &orderedProfileIds) {
    auto res = mutateOverrides({}, [&](const BaseConfig &base, OverridesConfig &ov) {
        MutationResult mr;
        std::map<std::string, EffectiveProfile> current;
        for (const auto &[pid, bp] : base.profiles) {
            EffectiveProfile ep;
            ep.id = pid;
            ep.effectivePriority = bp.priority;
            current.emplace(pid, ep);
        }
        auto newPriorities = computeReorderedPriorities(orderedProfileIds, current);
        for (const auto &[pid, prio] : newPriorities) {
            ov.profiles[pid].priority = prio;
        }
        mr.ok = true;
        return mr;
    });
    if (res.ok) reload();
    return res;
}

MutationResult TrayModel::applyPreset(const std::string &presetId) {
    auto res = mutateOverrides({}, [&](const BaseConfig &base, OverridesConfig &ov) {
        MutationResult mr;
        auto it = base.presets.find(presetId);
        if (it == base.presets.end()) {
            mr.notFound = true;
            mr.error = "Unknown preset: " + presetId;
            return mr;
        }
        const auto &enabledSet = it->second.profiles;
        for (const auto &[pid, _] : base.profiles) {
            const bool shouldEnable = std::find(enabledSet.begin(), enabledSet.end(), pid) != enabledSet.end();
            ov.profiles[pid].enable = shouldEnable;
        }
        ov.activePreset = presetId;
        mr.ok = true;
        return mr;
    });
    if (res.ok) reload();
    return res;
}

MutationResult TrayModel::addOrReplaceSnippet(
    const std::string &profileId,
    const std::string &trigger,
    const std::string &replace,
    const std::string &description,
    bool allowReplace) {
    auto res = mutateOverrides({}, [&](const BaseConfig &base, OverridesConfig &ov) {
        MutationResult mr;
        auto bpit = base.profiles.find(profileId);
        if (bpit == base.profiles.end()) {
            mr.notFound = true;
            mr.error = "Unknown profile: " + profileId;
            return mr;
        }
        if (auto terr = validateTrigger(trigger)) { mr.usageError = true; mr.error = *terr; return mr; }
        if (auto rerr = validateReplacement(replace)) { mr.usageError = true; mr.error = *rerr; return mr; }
        if (!description.empty()) {
            if (auto derr = validateTextField(description, "description")) {
                mr.usageError = true;
                mr.error = *derr;
                return mr;
            }
        }
        const bool existsInBase = bpit->second.snippets.contains(trigger);
        bool existsInOv = false;
        if (auto opit = ov.profiles.find(profileId); opit != ov.profiles.end()) {
            auto osit = opit->second.snippets.find(trigger);
            if (osit != opit->second.snippets.end() && osit->second.isUpsert()) {
                existsInOv = true;
            }
        }
        if ((existsInBase || existsInOv) && !allowReplace) {
            mr.usageError = true;
            mr.error = "Snippet \"" + trigger + "\" already exists in profile \"" + profileId + "\". Enable 'Replace existing' to overwrite it temporarily.";
            return mr;
        }
        auto &sov = ov.profiles[profileId].snippets[trigger];
        sov.replace = replace;
        sov.enable = true;
        if (!description.empty()) {
            sov.description = description;
        } else if (!existsInBase) {
            sov.description.reset();
        }
        mr.ok = true;
        return mr;
    });
    if (res.ok) reload();
    return res;
}

MutationResult TrayModel::setSnippetEnabled(
    const std::string &profileId,
    const std::string &trigger,
    bool enable) {
    auto res = mutateOverrides({}, [&](const BaseConfig &base, OverridesConfig &ov) {
        MutationResult mr;
        auto bpit = base.profiles.find(profileId);
        if (bpit == base.profiles.end()) {
            mr.notFound = true;
            mr.error = "Unknown profile: " + profileId;
            return mr;
        }
        const bool existsInBase = bpit->second.snippets.contains(trigger);
        bool isTemp = false;
        if (auto opit = ov.profiles.find(profileId); opit != ov.profiles.end()) {
            if (auto osit = opit->second.snippets.find(trigger); osit != opit->second.snippets.end()) {
                isTemp = osit->second.isUpsert();
            }
        }
        if (!existsInBase && !isTemp) {
            mr.notFound = true;
            mr.error = "Snippet not found";
            return mr;
        }
        ov.profiles[profileId].snippets[trigger].enable = enable;
        mr.ok = true;
        return mr;
    });
    if (res.ok) reload();
    return res;
}

MutationResult TrayModel::removeTemporarySnippet(
    const std::string &profileId,
    const std::string &trigger) {
    auto res = mutateOverrides({}, [&](const BaseConfig &base, OverridesConfig &ov) {
        MutationResult mr;
        if (!base.profiles.contains(profileId)) {
            mr.notFound = true;
            mr.error = "Unknown profile: " + profileId;
            return mr;
        }
        auto opit = ov.profiles.find(profileId);
        if (opit == ov.profiles.end() || !opit->second.snippets.contains(trigger)) {
            mr.usageError = true;
            mr.error = "Only temporary snippets/overrides can be deleted";
            return mr;
        }
        opit->second.snippets.erase(trigger);
        mr.ok = true;
        return mr;
    });
    if (res.ok) reload();
    return res;
}

ResetResult TrayModel::resetAll() {
    auto res = resetOverridesAtomic({}, false);
    if (res.ok) reload();
    return res;
}

} // namespace miniexpand::tray
