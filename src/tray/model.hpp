#pragma once

#include "core/matcher.hpp"
#include "core/state.hpp"

#include <QObject>
#include <QSocketNotifier>
#include <QTimer>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace miniexpand::tray {

class TrayModel final : public QObject {
    Q_OBJECT

public:
    explicit TrayModel(QObject *parent = nullptr);
    ~TrayModel() override = default;

    std::shared_ptr<const ResolvedSnapshot> snapshot() const { return snapshot_; }
    const Matcher &matcher() const { return *matcher_; }

    void reload();

    MutationResult setGlobalEnabled(bool enabled);
    MutationResult setProfileEnabled(const std::string &profileId, bool enable);
    MutationResult setProfilePriority(const std::string &profileId, int64_t priority);
    MutationResult reorderProfiles(const std::vector<std::string> &orderedProfileIds);
    MutationResult applyPreset(const std::string &presetId);
    MutationResult addOrReplaceSnippet(
        const std::string &profileId,
        const std::string &trigger,
        const std::string &replace,
        const std::string &description,
        bool allowReplace);
    MutationResult setSnippetEnabled(
        const std::string &profileId,
        const std::string &trigger,
        bool enable);
    MutationResult removeTemporarySnippet(
        const std::string &profileId,
        const std::string &trigger);
    ResetResult resetAll();

signals:
    void snapshotChanged();

private:
    void refreshWatcher();
    void scheduleReload();

    DirectoryWatcher watcher_;
    std::unique_ptr<QSocketNotifier> notifier_;
    QTimer debounceTimer_;
    std::vector<std::filesystem::path> watchedTargets_;

    std::shared_ptr<const ResolvedSnapshot> snapshot_;
    std::unique_ptr<Matcher> matcher_;
};

} // namespace miniexpand::tray
