#include "toollibrarywidget.h"
#include "ui/theme.h"
#include "widgets/emptyviewhint.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QFontDatabase>
#include <QFrame>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollBar>
#include <QSet>
#include <QStackedWidget>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <utility>

namespace {

enum Column { NameColumn = 0, VersionColumn = 1, ActionColumn = 2, RemoveColumn = 3 };
enum Role { ToolIdRole = Qt::UserRole, ActionEnabledRole = Qt::UserRole + 1, HasUpdateRole = Qt::UserRole + 2 };

QString htmlTip(const QString &t) { return QStringLiteral("<qt>%1</qt>").arg(t.toHtmlEscaped().replace(u'\n', QStringLiteral("<br>"))); }
QString fmtVer(const QString &v, const QString &u) { return u.isEmpty() ? QStringLiteral("v%1").arg(v) : QStringLiteral("v%1 → v%2").arg(v, u); }

QString fmtSize(qint64 b)
{
    if (b <= 0) return {};
    if (b < 1024) return QStringLiteral("%1 B").arg(b);
    if (b < 1024 * 1024) return QStringLiteral("%1 KB").arg(QString::number(b / 1024.0, 'f', 1));
    return QStringLiteral("%1 MB").arg(QString::number(b / (1024.0 * 1024.0), 'f', 2));
}

QPixmap dotPixmap(const QColor &c)
{
    QPixmap pm(40, 40); pm.setDevicePixelRatio(4.0); pm.fill(Qt::transparent);
    QPainter p(&pm); p.setRenderHint(QPainter::Antialiasing); p.setPen(Qt::NoPen); p.setBrush(c);
    p.drawEllipse(QRectF(1, 1, 8, 8));
    return pm;
}

template <typename Fn>
QPushButton *makeBtn(const QString &text, const QString &name, const char *role, QWidget *parent, Fn &&onClick)
{
    auto *b = new QPushButton(text, parent);
    b->setObjectName(name); b->setAutoDefault(false);
    if (role) UiTheme::setRole(b, role);
    QObject::connect(b, &QPushButton::clicked, parent, std::forward<Fn>(onClick));
    return b;
}

QLabel *makeLbl(const QString &text, const QString &name, const char *role, QWidget *parent, bool wrap = false, bool bold = false)
{
    auto *l = new QLabel(text, parent);
    if (!name.isEmpty()) l->setObjectName(name);
    l->setTextFormat(Qt::PlainText);
    if (wrap) l->setWordWrap(true);
    if (role) UiTheme::setRole(l, role);
    if (bold) { QFont f = l->font(); f.setWeight(QFont::DemiBold); l->setFont(f); }
    return l;
}

QTreeWidgetItem *makeGroup(QTreeWidget &list, const QString &title)
{
    auto *g = new QTreeWidgetItem(&list, {title});
    g->setFlags(Qt::ItemIsEnabled); g->setFirstColumnSpanned(true);
    QFont f; f.setWeight(QFont::DemiBold); g->setFont(NameColumn, f);
    UiTheme::setItemForeground(list.model(), list.indexFromItem(g), "muted");
    return g;
}

class ToolRowDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem &opt, const QModelIndex &idx) const override
    {
        QSize s = QStyledItemDelegate::sizeHint(opt, idx);
        if (!idx.parent().isValid()) s.setHeight(qMax(s.height(), opt.fontMetrics.height() + 10) + (idx.row() > 0 ? 8 : 2));
        return s;
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &opt, const QModelIndex &idx) const override
    {
        QStyleOptionViewItem cell(opt);
        initStyleOption(&cell, idx);
        const auto *style = cell.widget ? cell.widget->style() : QApplication::style();
        const bool sel = cell.state.testFlag(QStyle::State_Selected);
        auto drawText = [&](const QRect &r, int align, const QString &txt, const QPalette &pal, bool on) {
            painter->save(); painter->setFont(cell.font);
            style->drawItemText(painter, r, align, pal, on, txt, sel ? QPalette::HighlightedText : QPalette::Text);
            painter->restore();
        };

        if (idx.column() == NameColumn) {
            const QString text = cell.text;
            const bool grp = !idx.parent().isValid();
            cell.text.clear(); cell.features &= ~QStyleOptionViewItem::HasDisplay;
            style->drawControl(QStyle::CE_ItemViewItem, &cell, painter, cell.widget);
            const QRect r = grp ? cell.rect.adjusted(10, idx.row() > 0 ? 8 : 2, -8, -2) : cell.rect.adjusted(18, 0, -8, 0);
            auto pal = cell.palette;
            if (grp) pal.setColor(QPalette::Text, UiTheme::Muted);
            drawText(r, grp ? (Qt::AlignLeft | Qt::AlignBottom) : (Qt::AlignLeft | Qt::AlignVCenter),
                     cell.fontMetrics.elidedText(text, Qt::ElideRight, qMax(0, r.width())), pal, cell.state.testFlag(QStyle::State_Enabled));
            return;
        }
        if (idx.column() == VersionColumn) {
            if (!sel) cell.palette.setColor(QPalette::Text, idx.data(HasUpdateRole).toBool() ? UiTheme::Accent : UiTheme::Muted);
            style->drawControl(QStyle::CE_ItemViewItem, &cell, painter, cell.widget);
            return;
        }
        const auto en = idx.data(ActionEnabledRole);
        const bool inactive = en.isValid() && !en.toBool();
        if (cell.icon.isNull()) {
            if (!sel) cell.palette.setColor(QPalette::Text, en.toBool() ? UiTheme::Accent : inactive ? UiTheme::Disabled : cell.palette.color(QPalette::Text));
            style->drawControl(QStyle::CE_ItemViewItem, &cell, painter, cell.widget);
            return;
        }
        const QIcon icon = cell.icon; const QString text = cell.text;
        cell.icon = {}; cell.text.clear(); cell.features &= ~(QStyleOptionViewItem::HasDisplay | QStyleOptionViewItem::HasDecoration);
        style->drawControl(QStyle::CE_ItemViewItem, &cell, painter, cell.widget);

        const int iconS = 15, gap = text.isEmpty() ? 0 : 5, h = qMax(iconS, cell.fontMetrics.height());
        const int totalW = iconS + (text.isEmpty() ? 0 : cell.fontMetrics.horizontalAdvance(text) + gap);
        const QRect g = QStyle::alignedRect(cell.direction, Qt::AlignCenter, {totalW, h}, cell.rect);
        icon.paint(painter, QStyle::visualRect(cell.direction, g, {g.left(), g.top() + (h - iconS) / 2, iconS, iconS}),
                   Qt::AlignCenter, inactive ? QIcon::Disabled : sel ? QIcon::Selected : QIcon::Normal);
        if (!text.isEmpty()) {
            auto pal = cell.palette;
            if (inactive) pal.setCurrentColorGroup(QPalette::Disabled);
            else if (en.toBool() && !sel) pal.setColor(QPalette::Text, UiTheme::Accent);
            drawText(QStyle::visualRect(cell.direction, g, g.adjusted(iconS + gap, 0, 0, 0)), Qt::AlignCenter, text, pal, !inactive);
        }
    }
};

} // namespace

ToolLibraryWidget::ToolLibraryWidget(ToolLibrary &library, const QList<AppDatabase::ToolGroup> &groups,
                                     int defaultGroupId, Callbacks callbacks, QWidget *parent)
    : QWidget(parent), library_(library), callbacks_(std::move(callbacks)), countdownTimer_(new QTimer(this))
{
    setObjectName(QStringLiteral("toolLibraryTab"));
    auto *root = new QVBoxLayout(this); UiTheme::setLayoutMetrics(root, {0, 0, 0, 0}, 8);

    // ---- Auth strip ----
    authBar_ = new QFrame(this); authBar_->setObjectName(QStringLiteral("toolLibraryAuthBar"));
    auto *al = new QHBoxLayout(authBar_); UiTheme::setLayoutMetrics(al, {0, 0, 0, 8}, 8);
    authDot_ = new QLabel(authBar_); authDot_->setFixedSize(10, 10);
    accountLabel_ = makeLbl({}, QStringLiteral("toolLibraryAccountLabel"), nullptr, authBar_);
    accountLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    al->addWidget(authDot_, 0, Qt::AlignVCenter); al->addWidget(accountLabel_, 1);
    loginButton_ = makeBtn(QStringLiteral("连接 GitHub"), QStringLiteral("toolLibraryLoginButton"), "primary", authBar_, [this] { startSignIn(false); });
    cancelLoginButton_ = makeBtn(QStringLiteral("取消登录"), QStringLiteral("toolLibraryCancelLoginButton"), "quiet", authBar_, [this] { if (library_.auth()) library_.auth()->cancelDeviceFlow(); });
    switchAccountButton_ = makeBtn(QStringLiteral("切换账号"), QStringLiteral("toolLibrarySwitchAccountButton"), "quiet", authBar_, [this] { startSignIn(true); });
    signOutButton_ = makeBtn(QStringLiteral("退出登录"), QStringLiteral("toolLibrarySignOutButton"), "quiet", authBar_, [this] { signOutAccount(); });
    for (auto *b : {loginButton_, cancelLoginButton_, switchAccountButton_, signOutButton_}) al->addWidget(b);
    root->addWidget(authBar_);

    // ---- Device Flow strip ----
    devicePanel_ = new QFrame(this); devicePanel_->setObjectName(QStringLiteral("toolLibraryDevicePanel"));
    auto *dl = new QVBoxLayout(devicePanel_); UiTheme::setLayoutMetrics(dl, {14, 10, 12, 10}, 8);
    auto *dTop = new QHBoxLayout; dTop->setSpacing(8);
    dTop->addWidget(makeLbl(QStringLiteral("在浏览器中输入设备验证码完成授权"), QStringLiteral("toolLibraryDeviceTitle"), nullptr, devicePanel_, false, true), 1);
    dTop->addWidget(deviceCountdownLabel_ = makeLbl({}, QStringLiteral("toolLibraryDeviceCountdown"), "muted", devicePanel_));
    dl->addLayout(dTop);
    auto *dRow = new QHBoxLayout; dRow->setSpacing(8);
    deviceCodeLabel_ = makeLbl({}, QStringLiteral("toolLibraryDeviceCode"), nullptr, devicePanel_);
    deviceCodeLabel_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    deviceCodeLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    copyAndOpenButton_ = makeBtn(QStringLiteral("复制验证码并打开浏览器"), QStringLiteral("toolLibraryCopyAndOpenButton"), "primary", devicePanel_, [this] { copyDeviceCode(true); });
    auto *copyOnly = makeBtn(QStringLiteral("仅复制"), QStringLiteral("toolLibraryCopyCodeButton"), "quiet", devicePanel_, [this] { copyDeviceCode(false); });
    for (QWidget *w : {static_cast<QWidget *>(deviceCodeLabel_), static_cast<QWidget *>(copyAndOpenButton_), static_cast<QWidget *>(copyOnly)})
        dRow->addWidget(w, 0, Qt::AlignVCenter);
    dRow->addStretch(1); dl->addLayout(dRow);
    deviceHintLabel_ = makeLbl({}, QStringLiteral("toolLibraryDeviceHint"), "muted", devicePanel_, true);
    deviceHintLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    dl->addWidget(deviceHintLabel_); devicePanel_->hide(); root->addWidget(devicePanel_);

    // ---- Status row & progress ----
    statusRow_ = new QWidget(this);
    auto *sl = new QHBoxLayout(statusRow_); sl->setContentsMargins(0, 0, 0, 0); sl->setSpacing(8);
    statusLabel_ = makeLbl({}, QStringLiteral("toolLibraryStatus"), nullptr, statusRow_, true);
    viewToolButton_ = makeBtn(QStringLiteral("查看该工具"), QStringLiteral("toolLibraryViewToolButton"), "quiet", statusRow_, [this] { emit viewToolRequested(); });
    cancelActionButton_ = makeBtn(QStringLiteral("取消"), QStringLiteral("toolLibraryCancelActionButton"), "quiet", statusRow_, [this] {
        if (isDownloadActive()) library_.cancel(); else library_.cancelCatalogRefresh();
    });
    viewToolButton_->hide(); cancelActionButton_->hide();
    sl->addWidget(statusLabel_, 1, Qt::AlignVCenter); sl->addWidget(viewToolButton_, 0, Qt::AlignVCenter); sl->addWidget(cancelActionButton_, 0, Qt::AlignVCenter);
    statusRow_->hide(); root->addWidget(statusRow_);

    progressBar_ = new QProgressBar(this); progressBar_->setObjectName(QStringLiteral("toolLibraryProgress"));
    progressBar_->setTextVisible(false); progressBar_->setMaximumHeight(6); progressBar_->hide();
    root->addWidget(progressBar_);

    // ---- Content stack ----
    contentStack_ = new QStackedWidget(this); contentStack_->setObjectName(QStringLiteral("toolLibraryStack"));

    emptyPage_ = new QWidget(contentStack_); emptyPage_->setObjectName(QStringLiteral("toolLibraryEmptyState"));
    auto *el = new QVBoxLayout(emptyPage_); UiTheme::setLayoutMetrics(el, {88, 24, 88, 24}, 10);
    el->addStretch(1);
    emptyIcon_ = new QLabel(emptyPage_); emptyIcon_->setPixmap(UiTheme::accentIcon(QStringLiteral("toolbox")).pixmap(36, 36));
    emptyIcon_->setAlignment(Qt::AlignCenter); el->addWidget(emptyIcon_);
    emptyTitle_ = makeLbl({}, QStringLiteral("emptyStateTitle"), nullptr, emptyPage_, true); emptyTitle_->setAlignment(Qt::AlignCenter);
    emptyMessage_ = makeLbl({}, QStringLiteral("emptyStateMessage"), nullptr, emptyPage_, true);
    emptyMessage_->setAlignment(Qt::AlignCenter); emptyMessage_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    el->addWidget(emptyTitle_); el->addWidget(emptyMessage_);
    auto *eBtns = new QHBoxLayout; eBtns->setSpacing(8); eBtns->addStretch(1);
    const char *eRoles[3] = {"primary", "quiet", "quiet"};
    const QString eNames[3] = {QStringLiteral("toolLibraryEmptyPrimary"), QStringLiteral("toolLibraryEmptySecondary"), QStringLiteral("toolLibraryEmptyTertiary")};
    for (int i = 0; i < 3; ++i) {
        emptyButtons_[i] = makeBtn({}, eNames[i], eRoles[i], emptyPage_, [this, i] {
            const auto a = emptyActions_[i];
            if (a == EmptyAction::SignIn) startSignIn(false);
            else if (a == EmptyAction::SwitchAccount) startSignIn(true);
            else if (a == EmptyAction::Refresh) refreshCatalog();
            else if (a == EmptyAction::ManualTab) emit manualTabRequested();
        });
        eBtns->addWidget(emptyButtons_[i]);
    }
    eBtns->addStretch(1); el->addLayout(eBtns); el->addStretch(2);
    contentStack_->addWidget(emptyPage_);

    auto *browser = new QWidget(contentStack_);
    auto *bl = new QVBoxLayout(browser); UiTheme::setLayoutMetrics(bl, {0, 0, 0, 0}, 8);
    auto *tb = new QHBoxLayout; tb->setSpacing(8);
    search_ = new QLineEdit(browser);
    search_->setObjectName(QStringLiteral("toolLibrarySearch")); search_->setAccessibleName(QStringLiteral("搜索工具库"));
    search_->setPlaceholderText(QStringLiteral("搜索工具名称、简介、分组或作者")); search_->setClearButtonEnabled(true);
    search_->installEventFilter(this); connect(search_, &QLineEdit::textChanged, this, &ToolLibraryWidget::filterRows);
    tb->addWidget(search_, 2); tb->addWidget(makeLbl(QStringLiteral("接入分组"), {}, "muted", browser));
    groupCombo_ = new QComboBox(browser); groupCombo_->setObjectName(QStringLiteral("toolLibraryGroup"));
    groupCombo_->setToolTip(QStringLiteral("仅对首次接入的新工具生效；更新已接入工具会保留其原有分组。")); groupCombo_->setMinimumWidth(140);
    populateGroups(groups, defaultGroupId > 0 ? defaultGroupId : -1); tb->addWidget(groupCombo_);
    refreshButton_ = makeBtn({}, QStringLiteral("toolLibraryRefreshButton"), "quiet", browser, [this] { refreshCatalog(); });
    refreshButton_->setIcon(UiTheme::icon(QStringLiteral("refresh"))); refreshButton_->setIconSize({16, 16});
    refreshButton_->setToolTip(QStringLiteral("刷新工具库目录（F5）")); refreshButton_->setAccessibleName(QStringLiteral("刷新工具库目录"));
    tb->addWidget(refreshButton_); bl->addLayout(tb);

    list_ = new QTreeWidget(browser); list_->setObjectName(QStringLiteral("toolLibraryList"));
    list_->setAccessibleName(QStringLiteral("工具库列表"));
    list_->setAccessibleDescription(QStringLiteral("方向键浏览工具，回车或空格下载、更新或接入，Ctrl+U 更新，Delete 卸载。"));
    list_->setHeaderLabels({QStringLiteral("工具"), QStringLiteral("版本"), QStringLiteral("操作"), QStringLiteral("卸载")});
    for (int col : {VersionColumn, ActionColumn, RemoveColumn}) {
        list_->headerItem()->setTextAlignment(col, Qt::AlignCenter); list_->header()->setSectionResizeMode(col, QHeaderView::Fixed);
    }
    list_->header()->setSectionResizeMode(NameColumn, QHeaderView::Stretch);
    list_->header()->setStretchLastSection(false); list_->header()->setSectionsMovable(false);
    updateColumnWidths();
    list_->setRootIsDecorated(false); list_->setItemsExpandable(false); list_->setIndentation(0);
    list_->setAllColumnsShowFocus(true); list_->setUniformRowHeights(false);
    list_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel); list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list_->setItemDelegate(new ToolRowDelegate(list_)); list_->setContextMenuPolicy(Qt::CustomContextMenu);
    list_->installEventFilter(this); list_->viewport()->setMouseTracking(true); list_->viewport()->installEventFilter(this);
    installedGroup_ = makeGroup(*list_, QStringLiteral("已安装")); availableGroup_ = makeGroup(*list_, QStringLiteral("可下载"));
    bl->addWidget(list_, 1);

    detailBar_ = new QFrame(browser); detailBar_->setObjectName(QStringLiteral("toolLibraryDetailBar"));
    auto *detL = new QVBoxLayout(detailBar_); UiTheme::setLayoutMetrics(detL, {2, 10, 2, 0}, 4);
    auto *detH = new QHBoxLayout; detH->setSpacing(8);
    detailName_ = makeLbl({}, QStringLiteral("toolLibraryDetailName"), nullptr, detailBar_, true, true);
    detailName_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    detailVersionTag_ = makeLbl({}, QStringLiteral("tagMuted"), nullptr, detailBar_);
    detailVersionTag_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    detH->addWidget(detailName_, 1); detH->addWidget(detailVersionTag_, 0, Qt::AlignVCenter);
    detL->addLayout(detH);
    detL->addWidget(detailSummary_ = makeLbl({}, QStringLiteral("toolLibraryDetailSummary"), nullptr, detailBar_, true));
    detL->addWidget(detailMeta_ = makeLbl({}, QStringLiteral("toolLibraryDetailMeta"), "muted", detailBar_, true));
    detailBar_->hide(); bl->addWidget(detailBar_);
    contentStack_->addWidget(browser); root->addWidget(contentStack_, 1);

    // ---- Connections ----
    countdownTimer_->setInterval(1000);
    connect(countdownTimer_, &QTimer::timeout, this, &ToolLibraryWidget::updateCountdownText);
    connect(list_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *, QTreeWidgetItem *) { updateSelectedDetails(); });
    connect(list_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem *it, int col) {
        if (col == ActionColumn) runAction(it); else if (col == RemoveColumn) triggerRemoveAction(it);
    });
    connect(list_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *it, int col) {
        if (col == NameColumn || col == VersionColumn) runAction(it);
    });
    connect(list_, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint &p) {
        showItemMenu(list_->itemAt(p), list_->viewport()->mapToGlobal(p));
    });

    if (auto *auth = library_.auth()) {
        connect(auth, &GitHubDeviceAuth::authenticatedChanged, this, &ToolLibraryWidget::syncView);
        connect(auth, &GitHubDeviceAuth::pollWarning, this, [this](const QString &m) { showStatus(m, StatusKind::Warning); });
        connect(auth, &GitHubDeviceAuth::deviceFlowStarted, this, [this](const QString &code, const QUrl &uri, int) {
            pendingUserCode_ = code; pendingVerifyUri_ = uri; deviceCodeLabel_->setText(code);
            deviceHintLabel_->setText(library_.auth()->isSwitchingAccount()
                ? QStringLiteral("验证页：%1 · 如浏览器已登录旧账号，请在无痕窗口打开链接；取消将保留原登录。").arg(uri.toString())
                : QStringLiteral("验证页：%1 · 仅申请 %2 只读权限，凭据仅存 Windows 凭据管理器，不入备份。").arg(uri.toString(), library_.repository()));
            devicePanel_->show(); updateCountdownText(); countdownTimer_->start();
            showStatus({}); syncView(); copyAndOpenButton_->setFocus();
        });
        connect(auth, &GitHubDeviceAuth::loginSucceeded, this, [this](const QString &login) {
            countdownTimer_->stop(); devicePanel_->hide(); pendingUserCode_.clear(); pendingVerifyUri_.clear();
            accessDenied_ = false; lastCatalogError_.clear();
            showStatus(login.isEmpty() ? QStringLiteral("GitHub 授权成功，正在加载工具库目录…") : QStringLiteral("已登录 @%1，正在加载工具库目录…").arg(login));
            syncView(); refreshCatalog();
        });
        connect(auth, &GitHubDeviceAuth::loginFailed, this, [this](const QString &e) { countdownTimer_->stop(); devicePanel_->hide(); showStatus(e, StatusKind::Error); syncView(); });
        connect(auth, &GitHubDeviceAuth::loginCancelled, this, [this] { countdownTimer_->stop(); devicePanel_->hide(); showStatus(QStringLiteral("已取消 GitHub 登录。")); syncView(); });
    }

    connect(&library_, &ToolLibrary::installedChanged, this, &ToolLibraryWidget::refreshRows);
    connect(&library_, &ToolLibrary::catalogFinished, this, [this](const QString &err, bool denied, bool cancelled) {
        accessDenied_ = denied; lastCatalogError_ = cancelled ? QString() : err;
        refreshRows();
        if (cancelled) { if (statusLabel_->text().contains(QStringLiteral("正在刷新"))) showStatus(QStringLiteral("已取消刷新目录。")); }
        else if (err.isEmpty() || contentStack_->currentWidget() == emptyPage_) showStatus({});
        else showStatus(err, StatusKind::Error);
        updateAuthBar();
    });
    connect(&library_, &ToolLibrary::downloadProgress, this, [this](const QString &id, qint64 rec, qint64 tot) {
        if (id != downloadingId_) return;
        const QString name = downloadingName_.isEmpty() ? id : downloadingName_;
        if (tot > 0) {
            const int pct = int(qBound(qint64(0), (rec * 100) / tot, qint64(100)));
            progressBar_->setRange(0, 100); progressBar_->setValue(pct);
            showStatus(QStringLiteral("正在下载「%1」（%2%）…").arg(name).arg(pct));
        } else {
            progressBar_->setRange(0, 0);
            const QString sz = fmtSize(rec);
            showStatus(sz.isEmpty() ? QStringLiteral("正在下载「%1」…").arg(name) : QStringLiteral("正在下载「%1」（已下载 %2）…").arg(name, sz));
        }
        progressBar_->show(); updateAuthBar();
    });
    connect(&library_, &ToolLibrary::extracting, this, [this](const QString &id) {
        if (id != downloadingId_) return;
        progressBar_->setRange(0, 0); progressBar_->show();
        showStatus(QStringLiteral("正在校验 SHA-256 并安全解压「%1」…").arg(downloadingName_.isEmpty() ? id : downloadingName_));
        updateAuthBar();
    });
    connect(&library_, &ToolLibrary::packagePrepared, this, [this](const PreparedToolPackage &prepared) {
        const QString id = prepared.entry.id, name = prepared.entry.name, ver = prepared.entry.version;
        const bool wasUpdate = std::exchange(updating_, false);
        downloadingId_.clear(); downloadingName_.clear(); progressBar_->hide();
        showStatus(QStringLiteral("校验完成，请在预览窗口核对工具声明…")); syncView();
        const QPointer<ToolLibraryWidget> self(this);
        QString err;
        const bool ok = callbacks_.installPrepared && callbacks_.installPrepared(prepared, groupCombo_->currentData().toInt(), &err);
        if (!self) return;
        if (ok) {
            itemErrors_.remove(id);
            if (callbacks_.listGroups) populateGroups(callbacks_.listGroups(), groupCombo_->currentData().toInt());
            showStatus(wasUpdate ? QStringLiteral("已将「%1」更新至 v%2。").arg(name, ver) : QStringLiteral("已下载并接入「%1」v%2。").arg(name, ver), StatusKind::Success, true);
        } else if (!err.isEmpty()) { itemErrors_.insert(id, err); showStatus(err, StatusKind::Error); }
        else showStatus(QStringLiteral("已取消接入「%1」，未改动本地文件。").arg(name));
        syncView();
    });
    connect(&library_, &ToolLibrary::installFailed, this, [this](const QString &id, const QString &err, bool cancelled) {
        downloadingId_.clear(); downloadingName_.clear(); updating_ = false; progressBar_->hide();
        if (cancelled) showStatus(QStringLiteral("已取消下载。"));
        else { if (!id.isEmpty() && !err.isEmpty()) itemErrors_.insert(id, err); showStatus(err, StatusKind::Error); }
        syncView();
    });

    syncView();
}

ToolLibraryWidget::~ToolLibraryWidget() { countdownTimer_->stop(); }

void ToolLibraryWidget::populateGroups(const QList<AppDatabase::ToolGroup> &groups, int preferredId)
{
    const QSignalBlocker block(groupCombo_);
    groupCombo_->clear();
    groupCombo_->addItem(QStringLiteral("按声明分组（默认）"), -1);
    groupCombo_->addItem(QStringLiteral("未分组"), 0);
    for (const auto &g : groups) {
        if (g.id == 0) { if (!g.name.isEmpty()) groupCombo_->setItemText(1, g.name); }
        else if (g.id > 0 && groupCombo_->findData(g.id) < 0) groupCombo_->addItem(g.name, g.id);
    }
    groupCombo_->setCurrentIndex(qMax(0, groupCombo_->findData(preferredId)));
}

void ToolLibraryWidget::updateColumnWidths()
{
    if (!list_) return;
    const QFontMetrics fm(list_->fontMetrics());
    list_->setColumnWidth(VersionColumn, qMax(124, fm.horizontalAdvance(QStringLiteral("v10.10.10 → v10.10.10")) + 24));
    list_->setColumnWidth(ActionColumn, qMax(124, fm.horizontalAdvance(QStringLiteral("下载并接入")) + 40));
    list_->setColumnWidth(RemoveColumn, qMax(64, fm.horizontalAdvance(QStringLiteral("卸载")) + 24));
}

void ToolLibraryWidget::initializeIfNeeded()
{
    const bool first = !std::exchange(initialized_, true);
    if (library_.auth() && library_.auth()->isAuthenticated() && !library_.isBusy()
        && (library_.isCatalogStale(600) || (first && library_.catalog().isEmpty()))) refreshCatalog();
}

void ToolLibraryWidget::refreshCatalog()
{
    if (!library_.auth() || !library_.auth()->isAuthenticated() || library_.isBusy()) return;
    accessDenied_ = false; lastCatalogError_.clear();
    showStatus(QStringLiteral("正在刷新工具库目录…")); library_.refreshCatalog(); syncView();
}

void ToolLibraryWidget::cancelPendingWork()
{
    library_.cancel();
    if (library_.auth() && library_.auth()->isSigningIn()) library_.auth()->cancelDeviceFlow();
}

bool ToolLibraryWidget::handleEscape()
{
    if (isDownloadActive()) { library_.cancel(); return true; }
    if (library_.isRefreshingCatalog()) { library_.cancelCatalogRefresh(); return true; }
    if (library_.auth() && library_.auth()->isSigningIn()) { library_.auth()->cancelDeviceFlow(); return true; }
    return false;
}

void ToolLibraryWidget::focusDefaultControl()
{
    if (contentStack_->currentWidget() == emptyPage_) {
        if (devicePanel_->isVisible() && copyAndOpenButton_->isVisible()) copyAndOpenButton_->setFocus();
        else if (emptyButtons_[0]->isVisible() && emptyButtons_[0]->isEnabled()) emptyButtons_[0]->setFocus();
        else emptyPage_->setFocus();
    } else if (list_->isVisible()) list_->setFocus();
    else if (search_->isVisible()) search_->setFocus();
}

void ToolLibraryWidget::notifySwitchBlocked()
{
    showStatus(QStringLiteral("正在下载或解压工具，请等待完成或点击「取消」后再切换页签。"), StatusKind::Warning);
}

void ToolLibraryWidget::updateCountdownText()
{
    if (!library_.auth() || !library_.auth()->isSigningIn()) { countdownTimer_->stop(); devicePanel_->hide(); return; }
    const int s = library_.auth()->remainingCodeSeconds();
    deviceCountdownLabel_->setText(QStringLiteral("剩余 %1:%2").arg(s / 60, 2, 10, u'0').arg(s % 60, 2, 10, u'0'));
}

void ToolLibraryWidget::startSignIn(bool switchAccount)
{
    if (!library_.auth() || isDownloadActive()) return;
    library_.cancelCatalogRefresh(); accessDenied_ = false; lastCatalogError_.clear();
    showStatus(QStringLiteral("正在向 GitHub 请求设备验证码…"));
    library_.auth()->startDeviceFlow(switchAccount); syncView();
}

void ToolLibraryWidget::signOutAccount()
{
    if (!library_.auth() || isDownloadActive()) return;
    library_.cancelCatalogRefresh();
    QString err;
    if (!library_.auth()->signOut(&err)) { showStatus(err, StatusKind::Error); return; }
    accessDenied_ = false; lastCatalogError_.clear(); itemErrors_.clear();
    showStatus(QStringLiteral("已退出 GitHub 登录并清理系统凭据。")); syncView();
}

void ToolLibraryWidget::copyDeviceCode(bool openBrowser)
{
    if (pendingUserCode_.isEmpty()) return;
    if (auto *cb = QApplication::clipboard()) cb->setText(pendingUserCode_);
    if (!openBrowser || !pendingVerifyUri_.isValid()) showStatus(QStringLiteral("验证码 %1 已复制到剪贴板。").arg(pendingUserCode_));
    else if (QDesktopServices::openUrl(pendingVerifyUri_)) showStatus(QStringLiteral("验证码 %1 已复制到剪贴板，请在浏览器页面中粘贴并确认授权。").arg(pendingUserCode_));
    else showStatus(QStringLiteral("验证码 %1 已复制，未能自动打开浏览器，请手动访问：%2").arg(pendingUserCode_, pendingVerifyUri_.toString()), StatusKind::Warning);
}

void ToolLibraryWidget::updateAuthBar()
{
    const auto *auth = library_.auth();
    const bool signedIn = auth && auth->isAuthenticated(), signingIn = auth && auth->isSigningIn();
    const bool downloading = isDownloadActive(), refreshing = library_.isRefreshingCatalog();
    if (signingIn) {
        authDot_->setPixmap(dotPixmap(UiTheme::Accent));
        accountLabel_->setText(QStringLiteral("正在等待 GitHub 授权 · %1").arg(library_.repository()));
    } else if (signedIn) {
        authDot_->setPixmap(dotPixmap(accessDenied_ ? UiTheme::Warning : UiTheme::Success));
        const QString who = auth->accountLogin().isEmpty() ? QStringLiteral("已授权账号") : u'@' + auth->accountLogin();
        accountLabel_->setText(QStringLiteral("GitHub：%1 · %2").arg(who, library_.repository()));
    } else {
        authDot_->setPixmap(dotPixmap(UiTheme::Muted));
        accountLabel_->setText(QStringLiteral("未登录 GitHub · 私有工具库（%1）").arg(library_.repository()));
    }
    accountLabel_->setToolTip(accountLabel_->text());
    loginButton_->setVisible(!signedIn && !signingIn && contentStack_->currentWidget() != emptyPage_);
    cancelLoginButton_->setVisible(signingIn);
    switchAccountButton_->setVisible(signedIn && !signingIn); signOutButton_->setVisible(signedIn && !signingIn);
    switchAccountButton_->setEnabled(!downloading); signOutButton_->setEnabled(!downloading);
    refreshButton_->setEnabled(signedIn && !signingIn && !downloading && !refreshing);
    const bool cancellable = refreshing || (downloading && !library_.activeDownloadId().isEmpty());
    cancelActionButton_->setVisible(cancellable);
    statusRow_->setVisible(!statusLabel_->text().isEmpty() || viewToolButton_->isVisible() || cancellable);
}

void ToolLibraryWidget::updateEmptyState()
{
    contentStack_->setCurrentWidget(emptyPage_);
    auto apply = [&](const QString &title, const QString &msg, std::initializer_list<std::pair<EmptyAction, QString>> btns) {
        emptyTitle_->setText(title); emptyMessage_->setText(msg); emptyActions_.fill(EmptyAction::None);
        int i = 0;
        for (const auto &[a, t] : btns) { emptyActions_[i] = a; emptyButtons_[i++]->setText(t); }
        for (int j = 0; j < 3; ++j) emptyButtons_[j]->setVisible(emptyActions_[j] != EmptyAction::None);
    };
    const auto *auth = library_.auth();
    const bool signedIn = auth && auth->isAuthenticated(), signingIn = auth && auth->isSigningIn();
    if (signingIn)
        apply(QStringLiteral("请在上方完成 GitHub 授权"), QStringLiteral("在浏览器输入上方验证码并确认后，工作台将自动加载工具库目录。"), {});
    else if (!signedIn)
        apply(QStringLiteral("连接 GitHub 以浏览工具库"),
              QStringLiteral("工具库 %1 为私有仓库，仅对授权成员开放。\n凭据仅保存在 Windows 凭据管理器，不写入备份。").arg(library_.repository()),
              {{EmptyAction::SignIn, QStringLiteral("连接 GitHub")}, {EmptyAction::ManualTab, QStringLiteral("手动接入本地 / WSL / SSH")}});
    else if (accessDenied_)
        apply(QStringLiteral("当前账号无权访问工具库"),
              lastCatalogError_.isEmpty() ? QStringLiteral("请联系仓库管理员为当前账号添加读取权限，或切换其他已授权账号。") : lastCatalogError_,
              library_.isBusy() ? std::initializer_list<std::pair<EmptyAction, QString>>{}
                                : std::initializer_list<std::pair<EmptyAction, QString>>{
                                      {EmptyAction::SwitchAccount, QStringLiteral("切换账号")},
                                      {EmptyAction::Refresh, QStringLiteral("重试")},
                                      {EmptyAction::ManualTab, QStringLiteral("手动接入")}});
    else if (library_.isRefreshingCatalog())
        apply(QStringLiteral("正在加载工具库目录…"), QStringLiteral("正在从 %1 读取可用工具列表。").arg(library_.repository()), {});
    else if (!lastCatalogError_.isEmpty())
        apply(QStringLiteral("无法加载工具库目录"), lastCatalogError_,
              {{EmptyAction::Refresh, QStringLiteral("重试")}, {EmptyAction::ManualTab, QStringLiteral("手动接入")}});
    else
        apply(QStringLiteral("工具库中暂无可用工具"), QStringLiteral("可点击刷新目录重试，或切换到“手动接入”导入本地、WSL 与 SSH 的 JSON 声明。"),
              {{EmptyAction::Refresh, QStringLiteral("刷新目录")}, {EmptyAction::ManualTab, QStringLiteral("手动接入")}});
}

void ToolLibraryWidget::refreshRows()
{
    const int scrollPos = list_->verticalScrollBar()->value();
    const QString selId = list_->currentItem() ? list_->currentItem()->data(NameColumn, ToolIdRole).toString() : QString();
    QHash<QString, QTreeWidgetItem *> prev;
    for (auto *g : {installedGroup_, availableGroup_})
        while (g->childCount() > 0) { auto *c = g->takeChild(0); prev.insert(c->data(NameColumn, ToolIdRole).toString(), c); }
    rows_.clear();

    QHash<QString, ToolCatalogEntry> byId;
    for (const auto &e : library_.catalog()) byId.insert(e.id, e);
    auto add = [&](QTreeWidgetItem *group, ToolRow r) {
        auto *it = prev.take(r.id);
        if (!it) {
            it = new QTreeWidgetItem; it->setData(NameColumn, ToolIdRole, r.id);
            for (int col : {VersionColumn, ActionColumn, RemoveColumn}) it->setTextAlignment(col, Qt::AlignCenter);
        }
        group->addChild(it);
        it->setText(NameColumn, r.name); it->setText(VersionColumn, fmtVer(r.version, r.updateVer));
        it->setData(VersionColumn, HasUpdateRole, !r.updateVer.isEmpty());
        it->setToolTip(NameColumn, htmlTip(QStringLiteral("%1（%2）\n%3").arg(r.name, r.id, r.summary)));
        rows_.insert(r.id, std::move(r));
    };

    QSet<QString> instIds;
    for (const auto &inst : library_.installedTools()) {
        instIds.insert(inst.id);
        const bool rem = byId.contains(inst.id); const auto cat = byId.value(inst.id);
        QString name = rem && !cat.name.isEmpty() ? cat.name : !inst.name.isEmpty() ? inst.name
            : callbacks_.registeredDisplayName ? callbacks_.registeredDisplayName(inst.id) : QString();
        add(installedGroup_, {inst.id, name.isEmpty() ? inst.id : name, inst.version,
                              (rem && cat.newerThan(inst.version)) ? cat.version : QString(),
                              rem ? cat.summary : inst.summary, rem ? cat.author : inst.author,
                              rem ? cat.group : QString(), rem ? cat.requirements : inst.requirements,
                              rem ? cat.size : 0, true, callbacks_.isRegistered && callbacks_.isRegistered(inst.id), inst.hasStateDirectory});
    }
    for (const auto &e : library_.catalog())
        if (!instIds.contains(e.id)) add(availableGroup_, {e.id, e.name, e.version, {}, e.summary, e.author, e.group, e.requirements, e.size});
    qDeleteAll(prev);
    if (rows_.isEmpty()) { updateEmptyState(); return; }

    contentStack_->setCurrentIndex(1);
    filterRows();
    if (auto *sel = findItem(selId); sel && !sel->isHidden()) list_->setCurrentItem(sel);
    list_->verticalScrollBar()->setValue(scrollPos);
}

void ToolLibraryWidget::filterRows()
{
    const QString q = search_->text().trimmed();
    QTreeWidgetItem *first = nullptr; bool hasInst = false;
    for (auto *g : {installedGroup_, availableGroup_}) {
        bool any = false;
        for (int i = 0; i < g->childCount(); ++i) {
            auto *it = g->child(i);
            const auto &r = rows_.value(it->data(NameColumn, ToolIdRole).toString());
            const bool hit = q.isEmpty() || r.name.contains(q, Qt::CaseInsensitive) || r.id.contains(q, Qt::CaseInsensitive)
                || r.summary.contains(q, Qt::CaseInsensitive) || r.author.contains(q, Qt::CaseInsensitive)
                || r.group.contains(q, Qt::CaseInsensitive) || r.requirements.contains(q, Qt::CaseInsensitive);
            it->setHidden(!hit);
            if (!hit) continue;
            any = true; if (!first) first = it; if (g == installedGroup_) hasInst = true;
            updateRowActions(it, r);
        }
        g->setHidden(!any); g->setExpanded(true);
    }
    list_->setColumnHidden(RemoveColumn, !hasInst);
    if (auto *cur = list_->currentItem(); !cur || !cur->parent() || cur->isHidden()) list_->setCurrentItem(first);
    EmptyViewHint::update(list_, first ? QString() : QStringLiteral("没有匹配的工具"));
    updateSelectedDetails();
}

void ToolLibraryWidget::updateRowActions(QTreeWidgetItem *it, const ToolRow &r)
{
    const bool dlBusy = isDownloadActive(), remBusy = library_.isBusy() || dlBusy;
    const QString err = itemErrors_.value(r.id);
    QIcon icon; QString text, tip; QVariant en;
    if (r.id == downloadingId_) text = tip = updating_ ? QStringLiteral("更新中…") : QStringLiteral("下载中…");
    else if (r.installed && !r.updateVer.isEmpty()) { icon = UiTheme::accentIcon(QStringLiteral("download")); text = QStringLiteral("更新"); tip = QStringLiteral("更新到 v%1（回车或 Ctrl+U）").arg(r.updateVer); en = !remBusy; }
    else if (r.installed && !r.registered) { text = QStringLiteral("接入"); tip = QStringLiteral("本地已有工具文件，点击预览并重新接入（回车或空格）"); en = !dlBusy; }
    else if (r.installed) { icon = UiTheme::icon(QStringLiteral("check")); text = QStringLiteral("已接入"); tip = QStringLiteral("已安装并接入当前工作台"); }
    else if (!err.isEmpty()) { icon = UiTheme::accentIcon(QStringLiteral("refresh")); text = QStringLiteral("重试"); tip = QStringLiteral("上次下载失败，点击重试：\n%1").arg(err); en = !remBusy; }
    else { icon = UiTheme::accentIcon(QStringLiteral("download")); text = QStringLiteral("下载并接入"); tip = QStringLiteral("下载并核对声明后接入（回车或空格）"); en = !remBusy; }

    it->setIcon(ActionColumn, icon); it->setText(ActionColumn, text); it->setData(ActionColumn, ActionEnabledRole, en);
    it->setToolTip(ActionColumn, htmlTip(tip)); it->setData(ActionColumn, Qt::AccessibleTextRole, text);
    it->setIcon(RemoveColumn, r.installed ? UiTheme::icon(QStringLiteral("trash")) : QIcon());
    it->setData(RemoveColumn, ActionEnabledRole, r.installed && !dlBusy);
    it->setToolTip(RemoveColumn, r.installed ? htmlTip(QStringLiteral("卸载此工具并删除程序目录中的文件（Delete）")) : QString());
    it->setData(RemoveColumn, Qt::AccessibleTextRole, r.installed ? QStringLiteral("卸载工具") : QString());
}

void ToolLibraryWidget::updateSelectedDetails()
{
    auto *it = list_->currentItem();
    if (!it || !it->parent() || it->isHidden()) { detailBar_->hide(); return; }
    const auto &r = rows_.value(it->data(NameColumn, ToolIdRole).toString());
    detailName_->setText(r.name); detailVersionTag_->setText(fmtVer(r.version, r.updateVer));
    const QString tag = r.updateVer.isEmpty() ? QStringLiteral("tagMuted") : QStringLiteral("tag");
    if (detailVersionTag_->objectName() != tag) {
        detailVersionTag_->setObjectName(tag);
        if (auto *s = detailVersionTag_->style()) { s->unpolish(detailVersionTag_); s->polish(detailVersionTag_); }
    }
    detailSummary_->setText(r.summary); detailSummary_->setVisible(!r.summary.isEmpty());
    QStringList meta;
    if (!r.author.isEmpty()) meta << QStringLiteral("作者：%1").arg(r.author);
    if (!r.group.isEmpty()) meta << QStringLiteral("推荐分组：%1").arg(r.group);
    if (const QString sz = fmtSize(r.size); !sz.isEmpty()) meta << sz;
    if (!r.requirements.isEmpty()) meta << QStringLiteral("环境：%1").arg(r.requirements);
    detailMeta_->setText(meta.join(QStringLiteral(" · "))); detailMeta_->setVisible(!meta.isEmpty());
    detailBar_->show();
}

void ToolLibraryWidget::runAction(QTreeWidgetItem *it, bool updateOnly)
{
    if (!it || !it->parent() || it->isHidden()) return;
    if (!updateOnly && !it->data(ActionColumn, ActionEnabledRole).toBool()) return;
    const auto r = rows_.value(it->data(NameColumn, ToolIdRole).toString());
    const bool isUpdate = r.installed && !r.updateVer.isEmpty();
    if (updateOnly && !isUpdate) return;
    if (!isUpdate && r.installed && !r.registered) {
        library_.cancelCatalogRefresh();
        if (const auto local = library_.installedTool(r.id); local && callbacks_.registerInstalled) {
            const QPointer<ToolLibraryWidget> self(this); QString err;
            const bool ok = callbacks_.registerInstalled(*local, groupCombo_->currentData().toInt(), &err);
            if (!self) return;
            if (ok) {
                if (callbacks_.listGroups) populateGroups(callbacks_.listGroups(), groupCombo_->currentData().toInt());
                showStatus(QStringLiteral("已重新接入「%1」。").arg(r.name), StatusKind::Success, true);
            } else if (!err.isEmpty()) showStatus(err, StatusKind::Error);
            syncView();
        }
        return;
    }
    if (library_.isBusy()) return;
    if (isUpdate && callbacks_.isToolBusy && callbacks_.isToolBusy(r.id)) {
        showStatus(QStringLiteral("「%1」正在运行或读取声明，请结束后再更新。").arg(r.name), StatusKind::Error);
        return;
    }
    downloadingId_ = r.id; downloadingName_ = r.name; updating_ = isUpdate;
    showStatus(isUpdate ? QStringLiteral("正在下载「%1」v%2…").arg(r.name, r.updateVer) : QStringLiteral("正在准备下载「%1」…").arg(r.name));
    syncView(); library_.prepareInstall(r.id);
}

void ToolLibraryWidget::triggerRemoveAction(QTreeWidgetItem *it)
{
    if (!it || !it->parent() || it->isHidden() || !it->data(RemoveColumn, ActionEnabledRole).toBool() || !callbacks_.uninstallTool) return;
    library_.cancelCatalogRefresh();
    const auto r = rows_.value(it->data(NameColumn, ToolIdRole).toString());
    const QPointer<ToolLibraryWidget> self(this); QString err;
    const bool ok = callbacks_.uninstallTool(r.id, r.name, r.hasState, &err);
    if (!self) return;
    if (ok) { itemErrors_.remove(r.id); showStatus(QStringLiteral("已卸载工具「%1」。").arg(r.name), StatusKind::Success); }
    else if (!err.isEmpty()) showStatus(err, StatusKind::Error);
    syncView();
}

void ToolLibraryWidget::showItemMenu(QTreeWidgetItem *it, const QPoint &globalPos)
{
    if (!it || !it->parent() || it->isHidden()) return;
    const QString id = it->data(NameColumn, ToolIdRole).toString();
    QMenu menu(this);
    QAction *primary = it->data(ActionColumn, ActionEnabledRole).toBool() ? menu.addAction(it->icon(ActionColumn), it->text(ActionColumn)) : nullptr;
    QAction *remove = nullptr;
    if (it->data(RemoveColumn, ActionEnabledRole).toBool()) {
        if (primary) menu.addSeparator();
        remove = menu.addAction(UiTheme::icon(QStringLiteral("trash")), QStringLiteral("卸载工具"));
    }
    if (menu.isEmpty()) return;
    const QPointer<ToolLibraryWidget> self(this);
    QAction *chosen = menu.exec(globalPos);
    if (!self || !chosen) return;
    if (auto *fresh = findItem(id)) { if (chosen == primary) runAction(fresh); else if (chosen == remove) triggerRemoveAction(fresh); }
}

void ToolLibraryWidget::showStatus(const QString &msg, StatusKind kind, bool showViewTool)
{
    static constexpr const char *Roles[] = {"muted", "success", "warning", "error"};
    statusLabel_->setText(msg); UiTheme::setRole(statusLabel_, Roles[int(kind)]);
    viewToolButton_->setVisible(showViewTool && !msg.isEmpty());
    statusRow_->setVisible(!msg.isEmpty() || viewToolButton_->isVisible() || cancelActionButton_->isVisible());
}

QTreeWidgetItem *ToolLibraryWidget::findItem(const QString &id) const
{
    if (id.isEmpty()) return nullptr;
    for (const auto *g : {installedGroup_, availableGroup_})
        for (int i = 0; i < g->childCount(); ++i)
            if (auto *c = g->child(i); c->data(NameColumn, ToolIdRole).toString() == id) return c;
    return nullptr;
}

bool ToolLibraryWidget::eventFilter(QObject *obj, QEvent *ev)
{
    if (obj == search_ && ev->type() == QEvent::KeyPress) {
        const int k = static_cast<QKeyEvent *>(ev)->key();
        if ((k == Qt::Key_Down || k == Qt::Key_Return || k == Qt::Key_Enter) && list_->isVisible()) { list_->setFocus(); return true; }
    }
    if (obj == list_->viewport() && ev->type() == QEvent::MouseMove) {
        const auto pos = static_cast<QMouseEvent *>(ev)->position().toPoint();
        list_->viewport()->setCursor(list_->indexAt(pos).data(ActionEnabledRole).toBool() ? Qt::PointingHandCursor : Qt::ArrowCursor);
    }
    if (obj == list_ && ev->type() == QEvent::KeyPress) {
        const auto *key = static_cast<QKeyEvent *>(ev);
        auto *it = list_->currentItem();
        if (!key->isAutoRepeat()) {
            if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter || key->key() == Qt::Key_Space) { runAction(it); return true; }
            if (key->key() == Qt::Key_U && key->modifiers() == Qt::ControlModifier) { runAction(it, true); return true; }
            if (key->key() == Qt::Key_Delete) { triggerRemoveAction(it); return true; }
        }
        if (key->key() == Qt::Key_Menu && it && it->parent()) {
            showItemMenu(it, list_->viewport()->mapToGlobal(list_->visualItemRect(it).center())); return true;
        }
    }
    return QWidget::eventFilter(obj, ev);
}

void ToolLibraryWidget::keyPressEvent(QKeyEvent *ev)
{
    if (ev->modifiers() == Qt::ControlModifier && ev->key() == Qt::Key_F && search_ && search_->isVisible()) {
        search_->setFocus(); search_->selectAll(); ev->accept(); return;
    }
    if (ev->key() == Qt::Key_F5 && !ev->isAutoRepeat() && refreshButton_ && refreshButton_->isEnabled()) {
        refreshCatalog(); ev->accept(); return;
    }
    QWidget::keyPressEvent(ev);
}

void ToolLibraryWidget::changeEvent(QEvent *ev)
{
    QWidget::changeEvent(ev);
    if (ev->type() == QEvent::StyleChange && authBar_) {
        if (emptyIcon_) emptyIcon_->setPixmap(UiTheme::accentIcon(QStringLiteral("toolbox")).pixmap(36, 36));
        if (refreshButton_) refreshButton_->setIcon(UiTheme::icon(QStringLiteral("refresh")));
        updateColumnWidths(); syncView();
    }
}
