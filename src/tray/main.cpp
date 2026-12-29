#include "core/nix_export.hpp"
#include "core/process.hpp"
#include "tray/dbus.hpp"
#include "tray/model.hpp"
#include "tray/window.hpp"

#include <QAction>
#include <QApplication>
#include <QEvent>
#include <QMenu>
#include <QSystemTrayIcon>

#include <functional>
#include <iostream>
#include <string>

using namespace miniexpand;
using namespace miniexpand::tray;

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName("MiniExpand");
    app.setDesktopFileName("io.github.dkchw.MiniExpand");
    app.setWindowIcon(renderAppIcon());

    bool showOnStart = false;
    bool lookupMode = false;
    bool lookupStdout = false;
    bool showPendingIndicator = true;
    bool showNotifications = true;
    QString initialTab;

    const auto args = app.arguments();
    for (int i = 1; i < args.size(); ++i) {
        if (args[i] == "--show") {
            showOnStart = true;
        } else if (args[i] == "--tab" && i + 1 < args.size()) {
            initialTab = args[++i];
        } else if (args[i] == "--lookup") {
            lookupMode = true;
        } else if (args[i] == "--stdout") {
            lookupStdout = true;
        } else if (args[i] == "--no-pending-indicator") {
            showPendingIndicator = false;
        } else if (args[i] == "--no-notifications") {
            showNotifications = false;
        }
    }

    TrayModel model;

    // Standalone Qt lookup mode (does not conflict with running tray singleton)
    if (lookupMode) {
        LookupDialog dlg(&model, lookupStdout);
        if (dlg.exec() == QDialog::Accepted) {
            if (lookupStdout) {
                std::cout << dlg.selectedReplacement();
            }
            return 0;
        }
        return 1;
    }

    MiniExpandDBusAdaptor adaptor(&model);
    auto single = acquireSingleInstance(&adaptor, showOnStart, initialTab);
    if (single == SingleInstanceResult::ForwardedToExisting) {
        return 0;
    }

    const bool trayAvailable = QSystemTrayIcon::isSystemTrayAvailable();
    // If no tray host is available, still open management window and exit when closed.
    const bool hideOnClose = trayAvailable;
    app.setQuitOnLastWindowClosed(!trayAvailable);

    ManagementWindow window(&model, hideOnClose);

    QObject::connect(&adaptor, &MiniExpandDBusAdaptor::showManagementRequested,
                     &window, [&](const QString &tab) {
                         window.showTab(tab);
                     });
    QObject::connect(&adaptor, &MiniExpandDBusAdaptor::quitRequested,
                     &app, &QApplication::quit);

    QSystemTrayIcon *trayIcon = nullptr;
    QMenu *trayMenu = nullptr;
    QAction *pauseAction = nullptr;
    QMenu *presetsMenu = nullptr;
    QAction *exportAction = nullptr;

    auto updateTray = [&]() {
        auto snap = model.snapshot();
        if (!snap || !trayIcon) return;
        const bool paused = !snap->effectiveEnabled;
        const size_t pending = snap->pendingChangeCount;
        const bool showPending = showPendingIndicator && snap->base.runtime.warnOnUncommittedChanges;

        trayIcon->setIcon(renderStatusIcon(paused, showPending ? pending : 0, app.palette()));
        QString tooltip = QString("MiniExpand — %1").arg(paused ? "Expansion paused (lookup available)" : "Active");
        if (pending > 0) {
            tooltip += QString(" (%1 pending change%2)").arg(pending).arg(pending == 1 ? "" : "s");
        }
        trayIcon->setToolTip(tooltip);

        if (pauseAction) {
            pauseAction->setText(paused ? "Resume expansion" : "Pause expansion");
            pauseAction->setEnabled(snap->baseLoaded && snap->base.runtime.enable);
        }
        if (exportAction) {
            exportAction->setEnabled(snap->overridesValid && pending > 0);
        }
        if (presetsMenu) {
            presetsMenu->clear();
            if (snap->base.presets.empty()) {
                auto *emptyAct = presetsMenu->addAction("(no presets)");
                emptyAct->setEnabled(false);
            } else {
                for (const auto &[presetId, _] : snap->base.presets) {
                    std::string pid = presetId;
                    auto *act = presetsMenu->addAction(QString::fromStdString(pid));
                    act->setCheckable(true);
                    act->setChecked(snap->activePreset.has_value() && *snap->activePreset == pid);
                    act->setEnabled(snap->base.runtime.enable);
                    QObject::connect(act, &QAction::triggered, &model, [&, pid]() {
                        auto res = model.applyPreset(pid);
                        if (!res.ok && showNotifications) {
                            sendFreedesktopNotification("MiniExpand", QString::fromStdString(res.error));
                        }
                    });
                }
            }
        }
    };

    if (trayAvailable) {
        trayIcon = new QSystemTrayIcon(&app);
        trayMenu = new QMenu(&window);

        pauseAction = trayMenu->addAction("Pause expansion", [&]() {
            auto snap = model.snapshot();
            if (snap) (void)model.setGlobalEnabled(!snap->effectiveEnabled);
        });
        trayMenu->addAction("Lookup", [&]() {
            auto snap = model.snapshot();
            if (snap && snap->base.lookup.backend == LookupBackend::Qt) {
                LookupDialog dlg(&model, false);
                dlg.exec();
            } else {
                std::string cli = "miniexpand";
                std::string selfDir = QApplication::applicationDirPath().toStdString();
                if (executableExists(selfDir + "/miniexpand")) {
                    cli = selfDir + "/miniexpand";
                }
                (void)spawnDetached({cli, "lookup"});
            }
        });
        trayMenu->addAction("Manage...", [&]() { window.showTab(""); });
        presetsMenu = trayMenu->addMenu("Presets");
        exportAction = trayMenu->addAction("Export all changes", [&]() {
            window.exportAllToClipboard(ExportScope::Module);
        });
        trayMenu->addSeparator();
        trayMenu->addAction("Quit tray", &app, &QApplication::quit);

        trayIcon->setContextMenu(trayMenu);
        QObject::connect(trayIcon, &QSystemTrayIcon::activated,
                         &window, [&](QSystemTrayIcon::ActivationReason reason) {
                             if (reason == QSystemTrayIcon::Trigger) {
                                 if (window.isVisible()) {
                                     window.hide();
                                 } else {
                                     window.showTab("");
                                 }
                             }
                         });

        QObject::connect(&model, &TrayModel::snapshotChanged, trayIcon, updateTray);
        class PaletteWatcher final : public QObject {
        public:
            std::function<void()> cb;
            bool eventFilter(QObject *, QEvent *ev) override {
                if (ev->type() == QEvent::ApplicationPaletteChange && cb) {
                    cb();
                }
                return false;
            }
        };
        auto *paletteWatcher = new PaletteWatcher();
        paletteWatcher->setParent(trayIcon);
        paletteWatcher->cb = updateTray;
        app.installEventFilter(paletteWatcher);
        updateTray();
        trayIcon->show();
    }

    if (showOnStart || !trayAvailable) {
        window.showTab(initialTab);
    }

    return app.exec();
}
