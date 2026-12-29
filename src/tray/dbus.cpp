#include "tray/dbus.hpp"

#include <nlohmann/json.hpp>

#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QThread>
#include <QVariantList>
#include <QVariantMap>

namespace miniexpand::tray {

MiniExpandDBusAdaptor::MiniExpandDBusAdaptor(TrayModel *model, QObject *parent)
    : QObject(parent), model_(model) {
    connect(model_, &TrayModel::snapshotChanged, this, [this]() {
        if (auto snap = model_->snapshot()) {
            emit StateChanged(static_cast<qulonglong>(snap->revision));
        }
    });
}

void MiniExpandDBusAdaptor::ShowManagement(const QString &tab) {
    if (tab.isEmpty() || tab == "profiles" || tab == "snippets" || tab == "add") {
        emit showManagementRequested(tab);
    } else {
        emit showManagementRequested("");
    }
}

void MiniExpandDBusAdaptor::TogglePause() {
    auto snap = model_->snapshot();
    if (snap && snap->baseLoaded && snap->base.runtime.enable) {
        (void)model_->setGlobalEnabled(!snap->effectiveEnabled);
    }
}

void MiniExpandDBusAdaptor::NotifyReload() {
    model_->reload();
}

void MiniExpandDBusAdaptor::Quit() {
    emit quitRequested();
}

QString MiniExpandDBusAdaptor::GetStatus() const {
    auto snap = model_->snapshot();
    if (!snap) return "{}";
    nlohmann::json obj = {
        {"version", MINIEXPAND_VERSION},
        {"enabled", snap->effectiveEnabled},
        {"paused", !snap->effectiveEnabled},
        {"revision", snap->revision},
        {"pendingChanges", snap->pendingChangeCount},
        {"baseLoaded", snap->baseLoaded},
        {"overridesValid", snap->overridesValid},
    };
    return QString::fromStdString(obj.dump());
}

SingleInstanceResult acquireSingleInstance(
    MiniExpandDBusAdaptor *adaptor,
    bool showExisting,
    const QString &tab) {
    auto bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        return SingleInstanceResult::NoSessionBus;
    }

    if (bus.registerService(kDBusService)) {
        bus.registerObject(
            kDBusPath,
            kDBusInterface,
            adaptor,
            QDBusConnection::ExportAllSlots | QDBusConnection::ExportAllSignals);
        return SingleInstanceResult::Acquired;
    }

    // Already owned — retry once briefly in case an old instance is exiting
    QDBusInterface remote(kDBusService, kDBusPath, kDBusInterface, bus);
    if (remote.isValid()) {
        if (showExisting) {
            remote.call(QDBus::BlockWithGui, "ShowManagement", tab);
        }
        return SingleInstanceResult::ForwardedToExisting;
    }

    QThread::msleep(60);
    if (bus.registerService(kDBusService)) {
        bus.registerObject(
            kDBusPath,
            kDBusInterface,
            adaptor,
            QDBusConnection::ExportAllSlots | QDBusConnection::ExportAllSignals);
        return SingleInstanceResult::Acquired;
    }
    return SingleInstanceResult::ForwardedToExisting;
}

void sendFreedesktopNotification(const QString &summary, const QString &body) {
    auto bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) return;
    auto msg = QDBusMessage::createMethodCall(
        "org.freedesktop.Notifications",
        "/org/freedesktop/Notifications",
        "org.freedesktop.Notifications",
        "Notify");
    QVariantList args;
    args << QStringLiteral("MiniExpand");
    args << static_cast<uint>(0);
    args << QStringLiteral("miniexpand");
    args << summary;
    args << body;
    args << QStringList{};
    args << QVariantMap{};
    args << 4000;
    msg.setArguments(args);
    (void)bus.asyncCall(msg);
}

} // namespace miniexpand::tray
