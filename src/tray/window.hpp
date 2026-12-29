#pragma once

#include "core/nix_export.hpp"
#include "tray/model.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTabWidget>
#include <QTableWidget>
#include <QWidget>

#include <string>
#include <vector>

namespace miniexpand::tray {

// Renders the colored brand icon (miniexpand.svg) for window/app icon.
QIcon renderAppIcon();

// Renders the status tray icon (normal / paused / pending), substituting currentColor from palette.
QIcon renderStatusIcon(bool paused, size_t pendingCount, const QPalette &palette);

// Copies text to clipboard (wl-copy first when available for persistence after exit, QClipboard fallback).
bool copyTextVerified(const std::string &text, std::string *errorOut = nullptr);

class ManagementWindow final : public QWidget {
    Q_OBJECT

public:
    explicit ManagementWindow(TrayModel *model, bool hideOnClose, QWidget *parent = nullptr);

    void setHideOnClose(bool hideOnClose) { hideOnClose_ = hideOnClose; }
    void showTab(const QString &tabName);
    void refreshFromModel();
    void exportAllToClipboard(ExportScope scope);
    void exportAllToFile();

protected:
    void closeEvent(QCloseEvent *event) override;

private slots:
    void onTogglePause();
    void onResetClicked();
    void onApplyPreset();
    void onMoveProfile(int delta);
    void onProfileRowsReordered();
    void onSnippetSelectionChanged();
    void onToggleSelectedSnippet();
    void onDeleteSelectedTemporary();
    void onCopySelectedText();
    void onCopySelectedNix(ExportScope scope);
    void onSaveNewSnippet(bool copyNixAfter);
    void onUpdateAddValidation();

private:
    void buildUi();
    void refreshHeader();
    void refreshProfilesTab();
    void refreshSnippetsTab();
    void refreshAddTabProfiles();
    void showToast(const QString &message, bool isError = false);

    TrayModel *model_;
    bool hideOnClose_ = true;
    bool refreshingProfiles_ = false;
    bool refreshingSnippets_ = false;
    bool lastAddSavedWarning_ = false;

    // Header
    QLabel *statusBadge_ = nullptr;
    QLabel *pendingBadge_ = nullptr;
    QPushButton *pauseBtn_ = nullptr;
    QPushButton *exportBtn_ = nullptr;
    QPushButton *resetBtn_ = nullptr;
    QLabel *tempWarningBanner_ = nullptr;
    QLabel *toastLabel_ = nullptr;

    QTabWidget *tabs_ = nullptr;

    // Profiles tab
    QComboBox *presetCombo_ = nullptr;
    QPushButton *applyPresetBtn_ = nullptr;
    QTableWidget *profilesTable_ = nullptr;
    QPushButton *moveUpBtn_ = nullptr;
    QPushButton *moveDownBtn_ = nullptr;
    std::vector<std::string> profileRowOrder_;

    // Snippets tab
    QLineEdit *snippetSearch_ = nullptr;
    QComboBox *snippetStatusFilter_ = nullptr;
    QComboBox *snippetProfileFilter_ = nullptr;
    QTableWidget *snippetsTable_ = nullptr;
    QLabel *detailMetaLabel_ = nullptr;
    QLabel *detailReasonLabel_ = nullptr;
    QPlainTextEdit *detailPreview_ = nullptr;
    QPushButton *toggleSnippetBtn_ = nullptr;
    QPushButton *copyTextBtn_ = nullptr;
    QPushButton *copyNixBtn_ = nullptr;
    QPushButton *deleteTempBtn_ = nullptr;

    struct RowIdentity {
        std::string profileId;
        std::string trigger;
        bool isTemporary = false;
    };
    std::vector<RowIdentity> snippetRowIds_;

    // Add tab
    QComboBox *addProfileCombo_ = nullptr;
    QLineEdit *addTriggerEdit_ = nullptr;
    QLineEdit *addDescEdit_ = nullptr;
    QPlainTextEdit *addReplaceEdit_ = nullptr;
    QCheckBox *addReplaceExistingCheck_ = nullptr;
    QComboBox *addCopyScopeCombo_ = nullptr;
    QLabel *addConflictLabel_ = nullptr;
    QPushButton *saveTempBtn_ = nullptr;
    QPushButton *saveCopyNixBtn_ = nullptr;
};

class LookupDialog final : public QDialog {
    Q_OBJECT

public:
    explicit LookupDialog(TrayModel *model, bool outputToStdout, QWidget *parent = nullptr);
    const std::string &selectedReplacement() const { return selectedReplacement_; }

private:
    void populateList();
    void acceptSelected();

    TrayModel *model_;
    bool outputToStdout_ = false;
    QLineEdit *searchEdit_ = nullptr;
    QListWidget *listWidget_ = nullptr;
    QPlainTextEdit *previewEdit_ = nullptr;
    std::vector<size_t> snippetIndices_;
    std::string selectedReplacement_;
};

} // namespace miniexpand::tray
