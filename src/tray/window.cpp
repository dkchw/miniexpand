#include "tray/window.hpp"
#include "core/nix_export.hpp"
#include "core/process.hpp"
#include "core/state.hpp"
#include "core/unicode.hpp"
#include "tray/dbus.hpp"

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDir>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeySequence>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QShortcut>
#include <QSpinBox>
#include <QSvgRenderer>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace miniexpand::tray {

namespace {

QString sanitizeSingleLine(std::string_view text, size_t maxBytes = 72) {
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
    return QString::fromUtf8(out.data(), static_cast<qsizetype>(out.size()));
}

QIcon renderSvgResource(const QString &resPath, const QColor &currentColor) {
    QFile f(resPath);
    if (!f.open(QIODevice::ReadOnly)) {
        return QIcon();
    }
    QByteArray svg = f.readAll();
    if (currentColor.isValid()) {
        svg.replace("currentColor", currentColor.name().toUtf8());
    }
    QSvgRenderer renderer(svg);
    if (!renderer.isValid()) {
        return QIcon();
    }
    QIcon icon;
    for (int sz : {16, 22, 24, 32, 48, 64}) {
        QPixmap pm(sz, sz);
        pm.fill(Qt::transparent);
        QPainter painter(&pm);
        renderer.render(&painter);
        icon.addPixmap(pm);
    }
    return icon;
}

class ProfileReorderTable final : public QTableWidget {
public:
    std::function<void()> onDropped;

    explicit ProfileReorderTable(QWidget *parent = nullptr) : QTableWidget(parent) {
        setDragEnabled(true);
        setAcceptDrops(true);
        viewport()->setAcceptDrops(true);
        setDragDropMode(QAbstractItemView::InternalMove);
        setDragDropOverwriteMode(false);
        setSelectionBehavior(QAbstractItemView::SelectRows);
        setSelectionMode(QAbstractItemView::SingleSelection);
    }

protected:
    void dropEvent(QDropEvent *event) override {
        if (event->source() != this || selectedRanges().isEmpty()) {
            QTableWidget::dropEvent(event);
            return;
        }
        const int srcRow = selectedRanges().first().topRow();
        int dstRow = indexAt(event->position().toPoint()).row();
        if (dstRow < 0) dstRow = rowCount() - 1;
        if (srcRow == dstRow || srcRow < 0 || dstRow >= rowCount()) {
            event->ignore();
            return;
        }
        // Swap ID order via table vertical move callback handled by model reorder
        const QString srcId = item(srcRow, 1) ? item(srcRow, 1)->data(Qt::UserRole).toString() : QString();
        const QString dstId = item(dstRow, 1) ? item(dstRow, 1)->data(Qt::UserRole).toString() : QString();
        if (!srcId.isEmpty() && !dstId.isEmpty()) {
            setProperty("reorderSrcId", srcId);
            setProperty("reorderDstId", dstId);
            if (onDropped) onDropped();
        }
        event->accept();
    }
};

} // namespace

QIcon renderAppIcon() {
    QIcon themed = QIcon::fromTheme("miniexpand");
    if (!themed.isNull()) {
        return themed;
    }
    return renderSvgResource(":/icons/miniexpand.svg", QColor());
}

QIcon renderStatusIcon(bool paused, size_t pendingCount, const QPalette &palette) {
    QString name = "miniexpand-symbolic";
    QString res = ":/icons/miniexpand-symbolic.svg";
    if (paused && pendingCount > 0) {
        // Distinct 4th state preserving the exact SVG geometry: muted base + diagonal slash + amber pending dot.
        const QByteArray svg =
            R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64" viewBox="0 0 64 64">)"
            R"(<g stroke="#888888" stroke-width="4" stroke-linecap="round" stroke-linejoin="round" fill="none">)"
            R"(<path d="M7 25 H17 M7 34 H17"/><path d="M23 30 H34 M29 25 L34 30 L29 35"/>)"
            R"(<path d="M41 18 H57 M41 30 H57 M41 42 H57"/></g>)"
            R"(<path d="M10 51 L54 7" stroke="#888888" stroke-width="4" stroke-linecap="round"/>)"
            R"(<circle cx="56" cy="8" r="5" fill="#f59e0b"/></svg>)";
        QSvgRenderer renderer(svg);
        if (renderer.isValid()) {
            QIcon icon;
            for (int sz : {16, 22, 24, 32, 48, 64}) {
                QPixmap pm(sz, sz);
                pm.fill(Qt::transparent);
                QPainter painter(&pm);
                renderer.render(&painter);
                icon.addPixmap(pm);
            }
            return icon;
        }
        res = ":/icons/miniexpand-pending-symbolic.svg";
    } else if (pendingCount > 0) {
        name = "miniexpand-pending-symbolic";
        res = ":/icons/miniexpand-pending-symbolic.svg";
    } else if (paused) {
        name = "miniexpand-paused-symbolic";
        res = ":/icons/miniexpand-paused-symbolic.svg";
    }

    QIcon embedded = renderSvgResource(res, palette.color(QPalette::WindowText));
    if (!embedded.isNull()) {
        return embedded;
    }
    return QIcon::fromTheme(name, renderAppIcon());
}

bool copyTextVerified(const std::string &text, std::string *errorOut) {
    // Prefer wl-copy so Wayland clipboard contents survive tray exit.
    if (executableExists("wl-copy")) {
        std::string wlErr;
        if (copyViaWlCopy(text, &wlErr)) {
            return true;
        }
        // Fall through to QClipboard only if wl-copy wasn't usable in current session
        if (auto *cb = QGuiApplication::clipboard()) {
            cb->setText(QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())));
            if (cb->text().toStdString() == text) {
                return true;
            }
        }
        if (errorOut) *errorOut = wlErr;
        return false;
    }

    auto *cb = QGuiApplication::clipboard();
    if (!cb) {
        if (errorOut) *errorOut = "Clipboard is unavailable (wl-copy missing and no QClipboard)";
        return false;
    }
    const QString qtext = QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
    cb->setText(qtext);
    if (cb->text() != qtext) {
        if (errorOut) *errorOut = "Clipboard write could not be verified";
        return false;
    }
    return true;
}

ManagementWindow::ManagementWindow(TrayModel *model, bool hideOnClose, QWidget *parent)
    : QWidget(parent), model_(model), hideOnClose_(hideOnClose) {
    setWindowTitle("MiniExpand");
    setWindowIcon(renderAppIcon());
    setMinimumSize(640, 460);
    resize(780, 560);

    buildUi();
    connect(model_, &TrayModel::snapshotChanged, this, &ManagementWindow::refreshFromModel);
    refreshFromModel();

    auto *escShortcut = new QShortcut(QKeySequence::Cancel, this);
    connect(escShortcut, &QShortcut::activated, this, &QWidget::close);
}

void ManagementWindow::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 10);
    root->setSpacing(8);

    // Header
    auto *header = new QHBoxLayout();
    auto *iconLbl = new QLabel(this);
    iconLbl->setPixmap(renderAppIcon().pixmap(28, 28));
    iconLbl->setAccessibleName("MiniExpand icon");
    header->addWidget(iconLbl);

    auto *titleLbl = new QLabel("<b>MiniExpand</b>", this);
    header->addWidget(titleLbl);

    statusBadge_ = new QLabel(this);
    statusBadge_->setAccessibleName("Expansion status");
    header->addWidget(statusBadge_);

    pendingBadge_ = new QLabel(this);
    pendingBadge_->setAccessibleName("Pending changes count");
    header->addWidget(pendingBadge_);

    header->addStretch(1);

    pauseBtn_ = new QPushButton("Pause expansion", this);
    pauseBtn_->setAccessibleName("Pause or resume text expansion (manual lookup remains available)");
    connect(pauseBtn_, &QPushButton::clicked, this, &ManagementWindow::onTogglePause);
    header->addWidget(pauseBtn_);

    exportBtn_ = new QPushButton("Export All", this);
    exportBtn_->setAccessibleName("Export all temporary changes as Nix");
    auto *exportMenu = new QMenu(exportBtn_);
    exportMenu->addAction("Copy full Nix module ({ ... }: { ... })", this, [this]() {
        exportAllToClipboard(ExportScope::Module);
    });
    exportMenu->addAction("Copy attribute assignments (programs.miniexpand.*)", this, [this]() {
        exportAllToClipboard(ExportScope::ModuleAttr);
    });
    exportMenu->addAction("Copy relative inside programs.miniexpand = { ... }", this, [this]() {
        exportAllToClipboard(ExportScope::Relative);
    });
    exportMenu->addSeparator();
    exportMenu->addAction("Save Nix module to file...", this, &ManagementWindow::exportAllToFile);
    exportBtn_->setMenu(exportMenu);
    header->addWidget(exportBtn_);

    resetBtn_ = new QPushButton("Reset", this);
    resetBtn_->setAccessibleName("Reset all temporary overrides");
    connect(resetBtn_, &QPushButton::clicked, this, &ManagementWindow::onResetClicked);
    header->addWidget(resetBtn_);

    root->addLayout(header);

    // Temporary-changes warning banner
    tempWarningBanner_ = new QLabel(
        "Temporary changes survive reboot, but are removed on the next Home Manager activation unless included in your Nix configuration.",
        this);
    tempWarningBanner_->setWordWrap(true);
    tempWarningBanner_->setAccessibleName("Temporary changes warning");
    tempWarningBanner_->setStyleSheet("padding: 6px 8px; border: 1px solid #d97706; border-radius: 4px;");
    tempWarningBanner_->setVisible(false);
    root->addWidget(tempWarningBanner_);

    // Tabs
    tabs_ = new QTabWidget(this);
    tabs_->setAccessibleName("MiniExpand management tabs");

    // --- Tab 1: Profiles ---
    auto *profilesPage = new QWidget(tabs_);
    auto *pLayout = new QVBoxLayout(profilesPage);

    auto *presetBar = new QHBoxLayout();
    presetBar->addWidget(new QLabel("Preset:", profilesPage));
    presetCombo_ = new QComboBox(profilesPage);
    presetCombo_->setAccessibleName("Select preset");
    presetCombo_->setMinimumWidth(180);
    presetBar->addWidget(presetCombo_);
    applyPresetBtn_ = new QPushButton("Apply Preset", profilesPage);
    connect(applyPresetBtn_, &QPushButton::clicked, this, &ManagementWindow::onApplyPreset);
    presetBar->addWidget(applyPresetBtn_);
    presetBar->addStretch(1);
    moveUpBtn_ = new QPushButton("Move Up", profilesPage);
    moveDownBtn_ = new QPushButton("Move Down", profilesPage);
    connect(moveUpBtn_, &QPushButton::clicked, this, [this]() { onMoveProfile(-1); });
    connect(moveDownBtn_, &QPushButton::clicked, this, [this]() { onMoveProfile(1); });
    presetBar->addWidget(moveUpBtn_);
    presetBar->addWidget(moveDownBtn_);
    pLayout->addLayout(presetBar);

    auto *pTable = new ProfileReorderTable(profilesPage);
    pTable->onDropped = [this]() { onProfileRowsReordered(); };
    profilesTable_ = pTable;
    profilesTable_->setColumnCount(6);
    profilesTable_->setHorizontalHeaderLabels({"Enabled", "Profile", "Active / Total", "Priority", "State", "Export"});
    profilesTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    profilesTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    profilesTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    profilesTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    profilesTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    profilesTable_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    profilesTable_->verticalHeader()->setVisible(false);
    profilesTable_->setAccessibleName("Profiles list");
    pLayout->addWidget(profilesTable_);

    auto *pNote = new QLabel(
        "Higher numeric priority wins. Ties resolve by ascending profile ID. Reordering assigns deterministic unique priorities.",
        profilesPage);
    pNote->setWordWrap(true);
    pLayout->addWidget(pNote);
    tabs_->addTab(profilesPage, "Profiles");

    // --- Tab 2: Snippets ---
    auto *snippetsPage = new QWidget(tabs_);
    auto *sLayout = new QVBoxLayout(snippetsPage);

    auto *filterBar = new QHBoxLayout();
    snippetSearch_ = new QLineEdit(snippetsPage);
    snippetSearch_->setPlaceholderText("Search trigger, content, profile, description, or tag...");
    snippetSearch_->setAccessibleName("Search snippets");
    connect(snippetSearch_, &QLineEdit::textChanged, this, [this]() { refreshSnippetsTab(); });
    filterBar->addWidget(snippetSearch_, 1);

    snippetStatusFilter_ = new QComboBox(snippetsPage);
    snippetStatusFilter_->addItems({"All", "Active", "Disabled", "Shadowed", "Temporary"});
    snippetStatusFilter_->setAccessibleName("Filter snippets by status");
    connect(snippetStatusFilter_, &QComboBox::currentIndexChanged, this, [this]() { refreshSnippetsTab(); });
    filterBar->addWidget(snippetStatusFilter_);

    snippetProfileFilter_ = new QComboBox(snippetsPage);
    snippetProfileFilter_->setAccessibleName("Filter snippets by profile");
    connect(snippetProfileFilter_, &QComboBox::currentIndexChanged, this, [this]() { refreshSnippetsTab(); });
    filterBar->addWidget(snippetProfileFilter_);
    sLayout->addLayout(filterBar);

    snippetsTable_ = new QTableWidget(snippetsPage);
    snippetsTable_->setColumnCount(5);
    snippetsTable_->setHorizontalHeaderLabels({"Trigger", "Profile", "Status", "Preview", "Quick Actions"});
    snippetsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    snippetsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    snippetsTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    snippetsTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    snippetsTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    snippetsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    snippetsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    snippetsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    snippetsTable_->verticalHeader()->setVisible(false);
    snippetsTable_->setAccessibleName("Snippets list");
    connect(snippetsTable_, &QTableWidget::itemSelectionChanged, this, &ManagementWindow::onSnippetSelectionChanged);
    sLayout->addWidget(snippetsTable_, 2);

    auto *detailBox = new QGroupBox("Selected Snippet", snippetsPage);
    auto *dLayout = new QVBoxLayout(detailBox);
    detailMetaLabel_ = new QLabel("Select a snippet to inspect.", detailBox);
    detailMetaLabel_->setWordWrap(true);
    dLayout->addWidget(detailMetaLabel_);
    detailReasonLabel_ = new QLabel(detailBox);
    detailReasonLabel_->setWordWrap(true);
    dLayout->addWidget(detailReasonLabel_);
    detailPreview_ = new QPlainTextEdit(detailBox);
    detailPreview_->setReadOnly(true);
    detailPreview_->setMaximumHeight(96);
    detailPreview_->setAccessibleName("Snippet replacement preview");
    dLayout->addWidget(detailPreview_);

    auto *dBtns = new QHBoxLayout();
    toggleSnippetBtn_ = new QPushButton("Disable", detailBox);
    connect(toggleSnippetBtn_, &QPushButton::clicked, this, &ManagementWindow::onToggleSelectedSnippet);
    dBtns->addWidget(toggleSnippetBtn_);
    copyTextBtn_ = new QPushButton("Copy text", detailBox);
    connect(copyTextBtn_, &QPushButton::clicked, this, &ManagementWindow::onCopySelectedText);
    dBtns->addWidget(copyTextBtn_);
    copyNixBtn_ = new QPushButton("Copy Nix", detailBox);
    auto *copyNixMenu = new QMenu(copyNixBtn_);
    copyNixMenu->addAction("Copy attribute assignment (programs.miniexpand.*)", this, [this]() {
        onCopySelectedNix(ExportScope::ModuleAttr);
    });
    copyNixMenu->addAction("Copy relative inside programs.miniexpand = { ... }", this, [this]() {
        onCopySelectedNix(ExportScope::Relative);
    });
    copyNixBtn_->setMenu(copyNixMenu);
    dBtns->addWidget(copyNixBtn_);
    deleteTempBtn_ = new QPushButton("Delete temporary", detailBox);
    connect(deleteTempBtn_, &QPushButton::clicked, this, &ManagementWindow::onDeleteSelectedTemporary);
    dBtns->addWidget(deleteTempBtn_);
    dBtns->addStretch(1);
    dLayout->addLayout(dBtns);
    sLayout->addWidget(detailBox, 1);

    tabs_->addTab(snippetsPage, "Snippets");

    // --- Tab 3: Add ---
    auto *addPage = new QWidget(tabs_);
    auto *aLayout = new QVBoxLayout(addPage);
    auto *form = new QFormLayout();

    addProfileCombo_ = new QComboBox(addPage);
    addProfileCombo_->setAccessibleName("Target profile");
    connect(addProfileCombo_, &QComboBox::currentIndexChanged, this, &ManagementWindow::onUpdateAddValidation);
    form->addRow("Profile:", addProfileCombo_);

    addTriggerEdit_ = new QLineEdit(addPage);
    addTriggerEdit_->setPlaceholderText(":aki");
    addTriggerEdit_->setAccessibleName("Snippet trigger");
    connect(addTriggerEdit_, &QLineEdit::textChanged, this, &ManagementWindow::onUpdateAddValidation);
    form->addRow("Trigger:", addTriggerEdit_);

    addDescEdit_ = new QLineEdit(addPage);
    addDescEdit_->setPlaceholderText("Optional description");
    addDescEdit_->setAccessibleName("Snippet description");
    form->addRow("Description:", addDescEdit_);

    addReplaceEdit_ = new QPlainTextEdit(addPage);
    addReplaceEdit_->setPlaceholderText("Static replacement text (multiline supported)...");
    addReplaceEdit_->setAccessibleName("Snippet replacement text");
    connect(addReplaceEdit_, &QPlainTextEdit::textChanged, this, &ManagementWindow::onUpdateAddValidation);
    form->addRow("Replacement:", addReplaceEdit_);

    addCopyScopeCombo_ = new QComboBox(addPage);
    addCopyScopeCombo_->addItem("Full attribute assignment (programs.miniexpand.*)", static_cast<int>(ExportScope::ModuleAttr));
    addCopyScopeCombo_->addItem("Relative inside programs.miniexpand = { ... }", static_cast<int>(ExportScope::Relative));
    addCopyScopeCombo_->setAccessibleName("Copy Nix scope format");
    form->addRow("Copy Nix format:", addCopyScopeCombo_);

    aLayout->addLayout(form);

    addReplaceExistingCheck_ = new QCheckBox("Replace existing snippet with the same profile and trigger", addPage);
    addReplaceExistingCheck_->setVisible(false);
    connect(addReplaceExistingCheck_, &QCheckBox::toggled, this, &ManagementWindow::onUpdateAddValidation);
    aLayout->addWidget(addReplaceExistingCheck_);

    addConflictLabel_ = new QLabel(addPage);
    addConflictLabel_->setWordWrap(true);
    addConflictLabel_->setAccessibleName("Validation and conflict preview");
    aLayout->addWidget(addConflictLabel_);

    auto *aHint = new QLabel(
        "Copying Nix never marks a change permanent. Merge the copied snippet into your Nix configuration before rebuilding.",
        addPage);
    aHint->setWordWrap(true);
    aLayout->addWidget(aHint);

    auto *aBtns = new QHBoxLayout();
    saveTempBtn_ = new QPushButton("Save temporary", addPage);
    connect(saveTempBtn_, &QPushButton::clicked, this, [this]() { onSaveNewSnippet(false); });
    aBtns->addWidget(saveTempBtn_);
    saveCopyNixBtn_ = new QPushButton("Save && copy Nix", addPage);
    connect(saveCopyNixBtn_, &QPushButton::clicked, this, [this]() { onSaveNewSnippet(true); });
    aBtns->addWidget(saveCopyNixBtn_);
    aBtns->addStretch(1);
    aLayout->addLayout(aBtns);
    aLayout->addStretch(1);

    tabs_->addTab(addPage, "Add");
    root->addWidget(tabs_, 1);

    // Toast bar
    toastLabel_ = new QLabel(this);
    toastLabel_->setWordWrap(true);
    toastLabel_->setAccessibleName("Status feedback");
    root->addWidget(toastLabel_);
}

void ManagementWindow::showTab(const QString &tabName) {
    if (tabName == "profiles") tabs_->setCurrentIndex(0);
    else if (tabName == "snippets") tabs_->setCurrentIndex(1);
    else if (tabName == "add") tabs_->setCurrentIndex(2);
    show();
    raise();
    activateWindow();
}

void ManagementWindow::closeEvent(QCloseEvent *event) {
    if (hideOnClose_) {
        hide();
        event->ignore();
        return;
    }
    QWidget::closeEvent(event);
}

void ManagementWindow::showToast(const QString &message, bool isError) {
    toastLabel_->setText(message);
    if (isError) {
        toastLabel_->setStyleSheet("color: #dc2626;");
    } else {
        toastLabel_->setStyleSheet("");
    }
}

void ManagementWindow::refreshFromModel() {
    refreshHeader();
    refreshProfilesTab();
    refreshSnippetsTab();
    refreshAddTabProfiles();
    onUpdateAddValidation();
}

void ManagementWindow::refreshHeader() {
    auto snap = model_->snapshot();
    if (!snap) return;

    const bool paused = !snap->effectiveEnabled;
    statusBadge_->setText(paused ? "[Expansion paused]" : "[Active]");
    pauseBtn_->setText(paused ? "Resume expansion" : "Pause expansion");
    pauseBtn_->setEnabled(snap->baseLoaded && snap->base.runtime.enable);

    const size_t pending = snap->pendingChangeCount;
    pendingBadge_->setText(pending > 0
                               ? QString("• %1 pending").arg(pending)
                               : QString());
    pendingBadge_->setVisible(pending > 0);
    pendingBadge_->setStyleSheet(pending > 0 ? "color: #d97706; font-weight: bold;" : "");

    tempWarningBanner_->setVisible(pending > 0 || lastAddSavedWarning_);
    exportBtn_->setEnabled(snap->overridesValid && pending > 0);
    resetBtn_->setEnabled(snap->baseLoaded && snap->base.runtime.enable && pending > 0);

    if (!snap->diagnostics.empty()) {
        showToast(QString::fromStdString(snap->diagnostics.front()), true);
    } else if (snap->baseLoaded && snap->base.settings.expansionMode == ExpansionMode::Automatic) {
        showToast("Automatic mode is disabled as unsupported in V2; switch to explicit mode (Tab) or inline search.", true);
    } else if (!snap->warnings.empty() && toastLabel_->text().isEmpty()) {
        showToast(QString::fromStdString(snap->warnings.front()), false);
    }
}

void ManagementWindow::refreshProfilesTab() {
    auto snap = model_->snapshot();
    if (!snap) return;
    refreshingProfiles_ = true;

    // Presets dropdown
    const QString prevPreset = presetCombo_->currentData().toString();
    presetCombo_->clear();
    for (const auto &[id, _] : snap->base.presets) {
        presetCombo_->addItem(QString::fromStdString(id), QString::fromStdString(id));
    }
    if (snap->activePreset.has_value()) {
        int idx = presetCombo_->findData(QString::fromStdString(*snap->activePreset));
        if (idx >= 0) presetCombo_->setCurrentIndex(idx);
    } else if (!prevPreset.isEmpty()) {
        int idx = presetCombo_->findData(prevPreset);
        if (idx >= 0) presetCombo_->setCurrentIndex(idx);
    }
    const bool hasPresets = !snap->base.presets.empty() && snap->base.runtime.enable;
    presetCombo_->setEnabled(hasPresets);
    applyPresetBtn_->setEnabled(hasPresets);

    std::vector<const EffectiveProfile *> ordered;
    for (const auto &[_, p] : snap->profiles) ordered.push_back(&p);
    std::sort(ordered.begin(), ordered.end(), [](const EffectiveProfile *a, const EffectiveProfile *b) {
        if (a->effectivePriority != b->effectivePriority) return a->effectivePriority > b->effectivePriority;
        return a->id < b->id;
    });

    profileRowOrder_.clear();
    profilesTable_->setRowCount(static_cast<int>(ordered.size()));
    const bool canMutate = snap->baseLoaded && snap->base.runtime.enable;

    for (int r = 0; r < static_cast<int>(ordered.size()); ++r) {
        const auto *p = ordered[r];
        profileRowOrder_.push_back(p->id);

        auto *chk = new QCheckBox(profilesTable_);
        chk->setChecked(p->effectiveEnable);
        chk->setEnabled(canMutate);
        chk->setAccessibleName(QString("Enable profile %1").arg(QString::fromStdString(p->id)));
        std::string pid = p->id;
        connect(chk, &QCheckBox::toggled, this, [this, pid](bool checked) {
            if (refreshingProfiles_) return;
            auto res = model_->setProfileEnabled(pid, checked);
            if (!res.ok) showToast(QString::fromStdString(res.error), true);
            else showToast(QString("Profile \"%1\" %2 (temporary — survives reboot, cleared on HM activation).")
                               .arg(QString::fromStdString(pid), checked ? "enabled" : "disabled"));
        });
        auto *chkWrap = new QWidget(profilesTable_);
        auto *chkLay = new QHBoxLayout(chkWrap);
        chkLay->setContentsMargins(6, 0, 6, 0);
        chkLay->setAlignment(Qt::AlignCenter);
        chkLay->addWidget(chk);
        profilesTable_->setCellWidget(r, 0, chkWrap);

        auto *idItem = new QTableWidgetItem(QString::fromStdString(p->id));
        idItem->setData(Qt::UserRole, QString::fromStdString(p->id));
        idItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled);
        profilesTable_->setItem(r, 1, idItem);

        auto *cntItem = new QTableWidgetItem(QString("%1 / %2").arg(p->activeSnippetCount).arg(p->snippetCount));
        cntItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        profilesTable_->setItem(r, 2, cntItem);

        auto *spin = new QSpinBox(profilesTable_);
        spin->setRange(static_cast<int>(kMinPriority), static_cast<int>(kMaxPriority));
        spin->setValue(static_cast<int>(p->effectivePriority));
        spin->setEnabled(canMutate);
        spin->setAccessibleName(QString("Priority for profile %1").arg(QString::fromStdString(p->id)));
        connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, pid](int val) {
            if (refreshingProfiles_) return;
            auto res = model_->setProfilePriority(pid, val);
            if (!res.ok) showToast(QString::fromStdString(res.error), true);
            else showToast(QString("Priority for \"%1\" set to %2 (temporary).").arg(QString::fromStdString(pid)).arg(val));
        });
        profilesTable_->setCellWidget(r, 3, spin);

        const bool changed = p->isEnableOverridden || p->isPriorityOverridden;
        auto *stItem = new QTableWidgetItem(changed ? "Pending" : "Nix");
        stItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        profilesTable_->setItem(r, 4, stItem);

        if (changed) {
            auto *btn = new QPushButton("Copy Nix", profilesTable_);
            connect(btn, &QPushButton::clicked, this, [this, pid]() {
                auto s = model_->snapshot();
                if (!s) return;
                const auto *ep = s->profiles.contains(pid) ? &s->profiles.at(pid) : nullptr;
                if (!ep) return;
                std::string nix;
                if (ep->isEnableOverridden) {
                    auto r = exportProfileEnableNix(pid, ep->effectiveEnable, ExportScope::ModuleAttr);
                    if (r.ok) nix += r.nix;
                }
                if (ep->isPriorityOverridden) {
                    auto r = exportProfilePriorityNix(pid, ep->effectivePriority, ExportScope::ModuleAttr);
                    if (r.ok) nix += r.nix;
                }
                std::string cerr;
                if (copyTextVerified(nix, &cerr)) {
                    showToast("Copied profile Nix assignment to clipboard (does not mark change permanent).");
                } else {
                    showToast(QString::fromStdString(cerr), true);
                }
            });
            profilesTable_->setCellWidget(r, 5, btn);
        } else {
            profilesTable_->setCellWidget(r, 5, nullptr);
        }
    }

    moveUpBtn_->setEnabled(canMutate && ordered.size() > 1);
    moveDownBtn_->setEnabled(canMutate && ordered.size() > 1);
    refreshingProfiles_ = false;
}

void ManagementWindow::refreshSnippetsTab() {
    auto snap = model_->snapshot();
    if (!snap) return;
    refreshingSnippets_ = true;

    // Populate profile filter preserving selection
    const QString prevProf = snippetProfileFilter_->currentData().toString();
    snippetProfileFilter_->blockSignals(true);
    snippetProfileFilter_->clear();
    snippetProfileFilter_->addItem("All profiles", "");
    for (const auto &[pid, _] : snap->profiles) {
        snippetProfileFilter_->addItem(QString::fromStdString(pid), QString::fromStdString(pid));
    }
    int pidx = snippetProfileFilter_->findData(prevProf);
    snippetProfileFilter_->setCurrentIndex(pidx >= 0 ? pidx : 0);
    snippetProfileFilter_->blockSignals(false);

    const std::string query = snippetSearch_->text().toStdString();
    const int statusFilter = snippetStatusFilter_->currentIndex(); // 0=All,1=Active,2=Disabled,3=Shadowed,4=Temp
    const std::string profFilter = snippetProfileFilter_->currentData().toString().toStdString();

    auto hits = model_->matcher().search(query, true, true);
    snippetRowIds_.clear();
    std::vector<const EffectiveSnippet *> rows;
    for (const auto &h : hits) {
        const auto &s = snap->snippets[h.snippetIndex];
        if (!profFilter.empty() && s.profileId != profFilter) continue;
        if (statusFilter == 1 && s.status != SnippetStatus::Active) continue;
        if (statusFilter == 2 && s.status != SnippetStatus::Disabled && s.status != SnippetStatus::ProfileDisabled) continue;
        if (statusFilter == 3 && s.status != SnippetStatus::Shadowed) continue;
        if (statusFilter == 4 && !s.isTemporary && !s.isEnableOverridden) continue;
        rows.push_back(&s);
    }

    snippetsTable_->setRowCount(static_cast<int>(rows.size()));
    for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
        const auto *s = rows[r];
        snippetRowIds_.push_back({s->profileId, s->trigger, s->isTemporary});

        snippetsTable_->setItem(r, 0, new QTableWidgetItem(QString::fromStdString(s->trigger)));
        snippetsTable_->setItem(r, 1, new QTableWidgetItem(QString::fromStdString(s->profileId)));

        QString st = QString::fromLatin1(toString(s->status).data(), static_cast<qsizetype>(toString(s->status).size()));
        if (s->isTemporary) st += " [temp]";
        else if (s->isEnableOverridden) st += " [mod]";
        if (s->isTieConflict) st += " [tie!]";
        snippetsTable_->setItem(r, 2, new QTableWidgetItem(st));
        snippetsTable_->setItem(r, 3, new QTableWidgetItem(sanitizeSingleLine(s->replace)));

        if (s->isTemporary || s->isEnableOverridden) {
            auto *wrap = new QWidget(snippetsTable_);
            auto *hl = new QHBoxLayout(wrap);
            hl->setContentsMargins(2, 1, 2, 1);
            hl->setSpacing(4);
            std::string pid = s->profileId;
            std::string trig = s->trigger;
            std::string rep = s->replace;

            auto *cNix = new QPushButton("Copy Nix", wrap);
            cNix->setAccessibleName(QString("Copy Nix for %1 in %2").arg(QString::fromStdString(trig), QString::fromStdString(pid)));
            connect(cNix, &QPushButton::clicked, this, [this, pid, trig]() {
                auto sn = model_->snapshot();
                if (!sn) return;
                auto res = exportSnippetNix(*sn, pid, trig, ExportScope::ModuleAttr);
                if (!res.ok) { showToast(QString::fromStdString(res.error), true); return; }
                std::string cerr;
                if (copyTextVerified(res.nix, &cerr)) {
                    showToast("Copied raw Nix snippet assignment (change remains temporary until rebuilt).");
                } else {
                    showToast(QString::fromStdString(cerr), true);
                }
            });
            auto *cTxt = new QPushButton("Copy text", wrap);
            connect(cTxt, &QPushButton::clicked, this, [this, rep]() {
                std::string cerr;
                if (copyTextVerified(rep, &cerr)) showToast("Copied snippet replacement text.");
                else showToast(QString::fromStdString(cerr), true);
            });
            hl->addWidget(cNix);
            hl->addWidget(cTxt);
            snippetsTable_->setCellWidget(r, 4, wrap);
        } else {
            snippetsTable_->setCellWidget(r, 4, nullptr);
        }
    }

    refreshingSnippets_ = false;
    onSnippetSelectionChanged();
}

void ManagementWindow::refreshAddTabProfiles() {
    auto snap = model_->snapshot();
    if (!snap) return;
    const QString prev = addProfileCombo_->currentData().toString();
    addProfileCombo_->blockSignals(true);
    addProfileCombo_->clear();
    for (const auto &[pid, _] : snap->profiles) {
        addProfileCombo_->addItem(QString::fromStdString(pid), QString::fromStdString(pid));
    }
    int idx = addProfileCombo_->findData(prev);
    if (idx >= 0) addProfileCombo_->setCurrentIndex(idx);
    addProfileCombo_->blockSignals(false);
}

void ManagementWindow::onTogglePause() {
    auto snap = model_->snapshot();
    if (!snap) return;
    const bool nextEnabled = !snap->effectiveEnabled;
    auto res = model_->setGlobalEnabled(nextEnabled);
    if (!res.ok) showToast(QString::fromStdString(res.error), true);
    else showToast(nextEnabled ? "Expansion resumed." : "Expansion paused (lookup remains available).");
}

void ManagementWindow::onResetClicked() {
    auto snap = model_->snapshot();
    if (!snap) return;
    auto reply = QMessageBox::question(
        this,
        "Reset Temporary Changes",
        QString("Discard all %1 pending temporary change(s)?\nPermanent Nix configuration is not modified.")
            .arg(snap->pendingChangeCount),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (reply != QMessageBox::Yes) return;
    auto res = model_->resetAll();
    if (!res.ok) {
        showToast(QString::fromStdString(res.error), true);
        return;
    }
    lastAddSavedWarning_ = false;
    showToast(QString("Reset complete. Discarded %1 temporary change(s).").arg(res.discardedChanges));
}

void ManagementWindow::onApplyPreset() {
    const std::string presetId = presetCombo_->currentData().toString().toStdString();
    if (presetId.empty()) return;
    auto res = model_->applyPreset(presetId);
    if (!res.ok) showToast(QString::fromStdString(res.error), true);
    else showToast(QString("Applied preset \"%1\" (temporary).").arg(QString::fromStdString(presetId)));
}

void ManagementWindow::onMoveProfile(int delta) {
    const int row = profilesTable_->currentRow();
    if (row < 0 || row >= static_cast<int>(profileRowOrder_.size())) return;
    const int target = row + delta;
    if (target < 0 || target >= static_cast<int>(profileRowOrder_.size())) return;
    auto order = profileRowOrder_;
    std::swap(order[row], order[target]);
    auto res = model_->reorderProfiles(order);
    if (!res.ok) showToast(QString::fromStdString(res.error), true);
    else {
        profilesTable_->selectRow(target);
        showToast("Reordered profiles with deterministic unique priorities (temporary).");
    }
}

void ManagementWindow::onProfileRowsReordered() {
    const std::string srcId = profilesTable_->property("reorderSrcId").toString().toStdString();
    const std::string dstId = profilesTable_->property("reorderDstId").toString().toStdString();
    auto order = profileRowOrder_;
    auto sit = std::find(order.begin(), order.end(), srcId);
    auto dit = std::find(order.begin(), order.end(), dstId);
    if (sit == order.end() || dit == order.end() || sit == dit) return;
    std::string moved = *sit;
    order.erase(sit);
    auto insertIt = std::find(order.begin(), order.end(), dstId);
    order.insert(insertIt, moved);
    auto res = model_->reorderProfiles(order);
    if (!res.ok) showToast(QString::fromStdString(res.error), true);
    else showToast("Reordered profiles with deterministic unique priorities (temporary).");
}

void ManagementWindow::onSnippetSelectionChanged() {
    auto snap = model_->snapshot();
    const int row = snippetsTable_->currentRow();
    const bool valid = snap && row >= 0 && row < static_cast<int>(snippetRowIds_.size());
    toggleSnippetBtn_->setEnabled(valid && snap->base.runtime.enable);
    copyTextBtn_->setEnabled(valid);
    copyNixBtn_->setEnabled(valid);
    deleteTempBtn_->setEnabled(false);

    if (!valid) {
        detailMetaLabel_->setText("Select a snippet to inspect.");
        detailReasonLabel_->clear();
        detailPreview_->clear();
        return;
    }

    const auto &id = snippetRowIds_[row];
    const auto *s = snap->findByIdentity(id.profileId, id.trigger);
    if (!s) return;

    QString meta = QString("<b>%1</b> in profile <b>%2</b> (priority %3) — %4")
                       .arg(QString::fromStdString(s->trigger).toHtmlEscaped(),
                            QString::fromStdString(s->profileId).toHtmlEscaped(),
                            QString::number(s->profilePriority),
                            QString::fromLatin1(toString(s->status).data(), static_cast<qsizetype>(toString(s->status).size())));
    if (s->isTemporary) meta += " [temporary]";
    detailMetaLabel_->setText(meta);

    if (!s->shadowedReason.empty()) {
        detailReasonLabel_->setText(QString::fromStdString(s->shadowedReason));
    } else if (s->isTieConflict) {
        detailReasonLabel_->setText("Winning tie-break by ascending profile ID.");
    } else {
        detailReasonLabel_->setText("Effective winner.");
    }

    detailPreview_->setPlainText(QString::fromStdString(s->replace));
    toggleSnippetBtn_->setText(s->effectiveEnable ? "Disable" : "Enable");
    deleteTempBtn_->setEnabled(snap->base.runtime.enable && (s->isTemporary || s->isEnableOverridden));
}

void ManagementWindow::onToggleSelectedSnippet() {
    auto snap = model_->snapshot();
    const int row = snippetsTable_->currentRow();
    if (!snap || row < 0 || row >= static_cast<int>(snippetRowIds_.size())) return;
    const auto &id = snippetRowIds_[row];
    const auto *s = snap->findByIdentity(id.profileId, id.trigger);
    if (!s) return;
    auto res = model_->setSnippetEnabled(id.profileId, id.trigger, !s->effectiveEnable);
    if (!res.ok) showToast(QString::fromStdString(res.error), true);
    else showToast(QString("Snippet \"%1\" %2 (temporary).").arg(QString::fromStdString(id.trigger), !s->effectiveEnable ? "enabled" : "disabled"));
}

void ManagementWindow::onDeleteSelectedTemporary() {
    const int row = snippetsTable_->currentRow();
    if (row < 0 || row >= static_cast<int>(snippetRowIds_.size())) return;
    const auto &id = snippetRowIds_[row];
    auto res = model_->removeTemporarySnippet(id.profileId, id.trigger);
    if (!res.ok) showToast(QString::fromStdString(res.error), true);
    else showToast(QString("Removed temporary override for \"%1\".").arg(QString::fromStdString(id.trigger)));
}

void ManagementWindow::onCopySelectedText() {
    auto snap = model_->snapshot();
    const int row = snippetsTable_->currentRow();
    if (!snap || row < 0 || row >= static_cast<int>(snippetRowIds_.size())) return;
    const auto &id = snippetRowIds_[row];
    const auto *s = snap->findByIdentity(id.profileId, id.trigger);
    if (!s) return;
    std::string cerr;
    if (copyTextVerified(s->replace, &cerr)) {
        showToast("Copied snippet replacement text.");
    } else {
        showToast(QString::fromStdString(cerr), true);
    }
}

void ManagementWindow::onCopySelectedNix(ExportScope scope) {
    auto snap = model_->snapshot();
    const int row = snippetsTable_->currentRow();
    if (!snap || row < 0 || row >= static_cast<int>(snippetRowIds_.size())) return;
    const auto &id = snippetRowIds_[row];
    auto res = exportSnippetNix(*snap, id.profileId, id.trigger, scope);
    if (!res.ok) {
        showToast(QString::fromStdString(res.error), true);
        return;
    }
    std::string cerr;
    if (copyTextVerified(res.nix, &cerr)) {
        showToast("Copied raw Nix assignment (does not mark change permanent).");
    } else {
        showToast(QString::fromStdString(cerr), true);
    }
}

void ManagementWindow::onUpdateAddValidation() {
    auto snap = model_->snapshot();
    const bool canMutate = snap && snap->baseLoaded && snap->base.runtime.enable && !snap->profiles.empty();
    saveTempBtn_->setEnabled(false);
    saveCopyNixBtn_->setEnabled(false);
    addReplaceExistingCheck_->setVisible(false);

    if (!canMutate) {
        addConflictLabel_->setText(snap && !snap->base.runtime.enable
                                       ? "Runtime mutations are disabled (runtime.enable = false)."
                                       : "No profiles configured.");
        return;
    }

    const std::string pid = addProfileCombo_->currentData().toString().toStdString();
    const std::string trig = addTriggerEdit_->text().toStdString();
    const std::string rep = addReplaceEdit_->toPlainText().toStdString();

    if (trig.empty()) {
        addConflictLabel_->setText("Enter a trigger (for example :aki).");
        return;
    }
    if (auto terr = validateTrigger(trig)) {
        addConflictLabel_->setText(QString::fromStdString(*terr));
        return;
    }
    if (auto rerr = validateReplacement(rep)) {
        addConflictLabel_->setText(QString::fromStdString(*rerr));
        return;
    }

    const bool sameExists = (snap->findByIdentity(pid, trig) != nullptr);
    QString note;
    if (sameExists) {
        addReplaceExistingCheck_->setVisible(true);
        if (!addReplaceExistingCheck_->isChecked()) {
            addConflictLabel_->setText(
                QString("Conflict: \"%1\" already exists in profile \"%2\". Check 'Replace existing' to overwrite temporarily.")
                    .arg(QString::fromStdString(trig), QString::fromStdString(pid)));
            return;
        }
        note = "Will temporarily replace the existing snippet in this profile.";
    } else if (const auto *other = snap->findActiveByTrigger(trig)) {
        const auto &myProf = snap->profiles.at(pid);
        if (!myProf.effectiveEnable) {
            note = QString("Note: profile \"%1\" is currently disabled; \"%2\" remains the active winner.")
                       .arg(QString::fromStdString(pid), QString::fromStdString(other->profileId));
        } else if (other->profilePriority > myProf.effectivePriority) {
            note = QString("Shadow preview: \"%1\" (priority %2) will still win over \"%3\" (priority %4).")
                       .arg(QString::fromStdString(other->profileId), QString::number(other->profilePriority),
                            QString::fromStdString(pid), QString::number(myProf.effectivePriority));
        } else if (other->profilePriority == myProf.effectivePriority) {
            const std::string winner = (pid < other->profileId) ? pid : other->profileId;
            note = QString("Tie warning: same priority (%1) as \"%2\"; \"%3\" wins bytewise.")
                       .arg(QString::number(myProf.effectivePriority),
                            QString::fromStdString(other->profileId),
                            QString::fromStdString(winner));
        } else {
            note = QString("Will shadow \"%1\" (priority %2 < %3).")
                       .arg(QString::fromStdString(other->profileId),
                            QString::number(other->profilePriority),
                            QString::number(myProf.effectivePriority));
        }
    } else {
        note = "Ready to save as temporary snippet.";
    }

    if (rep.empty()) {
        note += " (Empty replacement deletes trigger text when confirmed.)";
    }
    addConflictLabel_->setText(note);
    saveTempBtn_->setEnabled(true);
    saveCopyNixBtn_->setEnabled(true);
}

void ManagementWindow::onSaveNewSnippet(bool copyNixAfter) {
    const std::string pid = addProfileCombo_->currentData().toString().toStdString();
    const std::string trig = addTriggerEdit_->text().toStdString();
    const std::string desc = addDescEdit_->text().toStdString();
    const std::string rep = addReplaceEdit_->toPlainText().toStdString();
    const bool allowReplace = addReplaceExistingCheck_->isVisible() && addReplaceExistingCheck_->isChecked();
    const auto scope = static_cast<ExportScope>(addCopyScopeCombo_->currentData().toInt());

    if (rep.empty()) {
        auto ans = QMessageBox::question(
            this,
            "Confirm Empty Replacement",
            QString("Replacement for \"%1\" is empty (expanding it will delete the trigger text). Continue?")
                .arg(QString::fromStdString(trig)),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (ans != QMessageBox::Yes) return;
    }

    auto res = model_->addOrReplaceSnippet(pid, trig, rep, desc, allowReplace);
    if (!res.ok) {
        showToast(QString::fromStdString(res.error), true);
        return;
    }

    lastAddSavedWarning_ = true;
    tempWarningBanner_->setVisible(true);

    if (copyNixAfter) {
        auto exp = exportSnippetDefNix(pid, trig, true, rep, desc, {}, scope);
        if (!exp.ok) {
            showToast(QString::fromStdString(exp.error), true);
        } else {
            std::string cerr;
            if (copyTextVerified(exp.nix, &cerr)) {
                showToast("Saved temporary snippet and copied raw Nix assignment (still removed on next HM activation unless pasted into Nix).");
            } else {
                showToast(QString("Saved temporary snippet, but clipboard copy failed: %1").arg(QString::fromStdString(cerr)), true);
            }
        }
    } else {
        showToast("Saved temporary snippet. Survives reboot; removed on next Home Manager activation unless included in Nix.");
    }

    addTriggerEdit_->clear();
    addDescEdit_->clear();
    addReplaceEdit_->clear();
    addReplaceExistingCheck_->setChecked(false);
    refreshHeader();
}

void ManagementWindow::exportAllToClipboard(ExportScope scope) {
    auto snap = model_->snapshot();
    if (!snap) return;
    auto exp = exportAllChangesNix(*snap, scope);
    if (!exp.ok) {
        showToast(QString::fromStdString(exp.error), true);
        return;
    }
    std::string cerr;
    if (copyTextVerified(exp.nix, &cerr)) {
        showToast("Copied all pending changes as raw Nix (merge carefully with existing definitions).");
    } else {
        showToast(QString::fromStdString(cerr), true);
    }
}

void ManagementWindow::exportAllToFile() {
    auto snap = model_->snapshot();
    if (!snap) return;
    auto exp = exportAllChangesNix(*snap, ExportScope::Module);
    if (!exp.ok) {
        showToast(QString::fromStdString(exp.error), true);
        return;
    }
    QString path = QFileDialog::getSaveFileName(
        this,
        "Export MiniExpand Pending Changes as Nix Module",
        QDir::homePath() + "/miniexpand-pending.nix",
        "Nix files (*.nix);;All files (*)");
    if (path.isEmpty()) return;
    std::string werr;
    if (atomicWriteFile(path.toStdString(), exp.nix, 0644, &werr)) {
        showToast(QString("Exported Nix module to %1 (file is outside runtime reset lifecycle).").arg(path));
    } else {
        showToast(QString::fromStdString(werr), true);
    }
}

LookupDialog::LookupDialog(TrayModel *model, bool outputToStdout, QWidget *parent)
    : QDialog(parent), model_(model), outputToStdout_(outputToStdout) {
    setWindowTitle("MiniExpand Lookup");
    setWindowIcon(renderAppIcon());
    resize(560, 420);

    auto *layout = new QVBoxLayout(this);
    searchEdit_ = new QLineEdit(this);
    searchEdit_->setPlaceholderText("Type to filter snippets (Enter copies, Esc cancels)...");
    searchEdit_->setAccessibleName("Lookup search query");
    layout->addWidget(searchEdit_);

    listWidget_ = new QListWidget(this);
    listWidget_->setAccessibleName("Matching snippets");
    layout->addWidget(listWidget_, 2);

    previewEdit_ = new QPlainTextEdit(this);
    previewEdit_->setReadOnly(true);
    previewEdit_->setMaximumHeight(90);
    layout->addWidget(previewEdit_, 1);

    auto *btns = new QHBoxLayout();
    auto *hint = new QLabel("Enter copies replacement text; paste manually.", this);
    btns->addWidget(hint);
    btns->addStretch(1);
    auto *copyBtn = new QPushButton("Copy", this);
    copyBtn->setDefault(true);
    auto *cancelBtn = new QPushButton("Cancel", this);
    btns->addWidget(cancelBtn);
    btns->addWidget(copyBtn);
    layout->addLayout(btns);

    connect(searchEdit_, &QLineEdit::textChanged, this, &LookupDialog::populateList);
    connect(listWidget_, &QListWidget::currentRowChanged, this, [this](int row) {
        auto snap = model_->snapshot();
        if (!snap || row < 0 || row >= static_cast<int>(snippetIndices_.size())) {
            previewEdit_->clear();
            return;
        }
        previewEdit_->setPlainText(QString::fromStdString(snap->snippets[snippetIndices_[row]].replace));
    });
    connect(listWidget_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *) { acceptSelected(); });
    connect(copyBtn, &QPushButton::clicked, this, &LookupDialog::acceptSelected);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(searchEdit_, &QLineEdit::returnPressed, this, &LookupDialog::acceptSelected);

    populateList();
    searchEdit_->setFocus();
}

void LookupDialog::populateList() {
    auto snap = model_->snapshot();
    if (!snap) return;
    auto hits = model_->matcher().search(
        searchEdit_->text().toStdString(),
        snap->base.lookup.showDisabled,
        snap->base.lookup.showShadowed);

    snippetIndices_.clear();
    listWidget_->clear();
    for (const auto &h : hits) {
        const auto &s = snap->snippets[h.snippetIndex];
        snippetIndices_.push_back(h.snippetIndex);
        QString label = QString("%1  [%2").arg(QString::fromStdString(s.trigger), QString::fromStdString(s.profileId));
        if (s.status != SnippetStatus::Active) {
            label += ":" + QString::fromLatin1(toString(s.status).data(), static_cast<qsizetype>(toString(s.status).size()));
        }
        if (s.isTemporary) label += ",temp";
        label += "]";
        if (snap->base.lookup.showPreview) {
            label += "  →  " + sanitizeSingleLine(s.replace, 64);
        }
        listWidget_->addItem(label);
    }
    if (listWidget_->count() > 0) {
        listWidget_->setCurrentRow(0);
    }
}

void LookupDialog::acceptSelected() {
    auto snap = model_->snapshot();
    int row = listWidget_->currentRow();
    if (!snap || row < 0 || row >= static_cast<int>(snippetIndices_.size())) {
        return;
    }
    selectedReplacement_ = snap->snippets[snippetIndices_[row]].replace;
    if (!outputToStdout_) {
        std::string cerr;
        if (!copyTextVerified(selectedReplacement_, &cerr)) {
            QMessageBox::warning(this, "Clipboard Copy Failed", QString::fromStdString(cerr));
            return;
        }
    }
    accept();
}

} // namespace miniexpand::tray
