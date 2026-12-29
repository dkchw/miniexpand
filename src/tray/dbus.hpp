#pragma once

#include "tray/model.hpp"

#include <QObject>
#include <QString>

namespace miniexpand::tray {

constexpr const char *kDBusService = "io.github.dkchw.MiniExpand";
constexpr const char *kDBusPath = "/io/github/dkchw/MiniExpand";
constexpr const char *kDBusInterface = "io.github.dkchw.MiniExpand";

enum class SingleInstanceResult {
    Acquired,
    ForwardedToExisting,
    NoSessionBus,
};

class MiniExpandDBusAdaptor final : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "io.github.dkchw.MiniExpand")

public:
    explicit MiniExpandDBusAdaptor(TrayModel *model, QObject *parent = nullptr);

public slots:
    void ShowManagement(const QString &tab);
    void TogglePause();
    void NotifyReload();
    void Quit();
    QString GetStatus() const;

signals:
    void StateChanged(qulonglong revision);

    // Internal Qt signals consumed by main controller
    void showManagementRequested(const QString &tab);
    void quitRequested();

private:
    TrayModel *model_;
};

// Attempts to acquire session D-Bus service name.
// If already owned, invokes ShowManagement(tab) on the existing instance if showExisting is true.
SingleInstanceResult acquireSingleInstance(
    MiniExpandDBusAdaptor *adaptor,
    bool showExisting,
    const QString &tab);

// Best-effort non-blocking desktop notification via org.freedesktop.Notifications.
void sendFreedesktopNotification(const QString &summary, const QString &body);

} // namespace miniexpand::tray
