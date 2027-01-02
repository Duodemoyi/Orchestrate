#pragma once
#include "manifesttarget.h"
#include "tooleditor.h"
#include "toollibrarywidget.h"
#include "widgets/emptyviewhint.h"
#include <QKeyEvent>
#include <QPointer>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTabBar>
#include <QTimer>
#include <QTreeWidget>

class DiscoveryDialog final : public QDialog {
public:
    using ManifestParser = std::function<bool(const QByteArray &, const QString &,
        const AppDatabase::AutomationTool &, AppDatabase::AutomationTool *,
        QList<AppDatabase::ToolCommand> *, QString *)>;
    using PreparationReader = std::function<void(QObject *, const AppDatabase::AutomationTool &,
        ManifestTarget::Callback)>;
    using FileReader = std::function<void(QObject *, const AppDatabase::AutomationTool &,
        const QString &, OptionsSource::RawCallback)>;

    explicit DiscoveryDialog(const AppDatabase::AutomationTool &tool, QWidget *parent = nullptr,
                             ManifestParser parser = {}, PreparationReader preparer = ManifestTarget::prepare,
                             FileReader fileReader = {}, QList<AppDatabase::ToolGroup> groups = {},
                             ToolLibrary *library = nullptr, ToolLibraryWidget::Callbacks libraryCallbacks = {})
        : QDialog(parent), initial_(tool), tool_(tool), parser_(std::move(parser)),
          preparer_(preparer ? std::move(preparer) : PreparationReader(ManifestTarget::prepare)),
          fileReader_(std::move(fileReader))
    {
        setObjectName(QStringLiteral("toolDiscoveryDialog"));
        setWindowTitle(QStringLiteral("接入工具"));
        if (!fileReader_) {
            fileReader_ = [](QObject *ctx, const AppDatabase::AutomationTool &t, const QString &p, OptionsSource::RawCallback cb) {
                OptionsSource::readRaw(ctx, t, {{"kind", "file"}, {"path", p}}, {}, std::move(cb));
            };
        }

        const bool showLibrary = (tool.id == 0 && library != nullptr);
        setMinimumSize(showLibrary ? 680 : 580, showLibrary ? 500 : 440);
        resize(showLibrary ? 780 : 700, showLibrary ? 580 : 480);

        auto *root = new QVBoxLayout(this);
        UiTheme::setLayoutMetrics(root, {20, 14, 20, 16}, 10);

        if (showLibrary) {
            modeTabs_ = new QTabBar(this);
            modeTabs_->setObjectName(QStringLiteral("discoveryModeTabs"));
            modeTabs_->setExpanding(false);
            modeTabs_->setDrawBase(false);
            modeTabs_->addTab(QStringLiteral("工具库"));
            modeTabs_->addTab(QStringLiteral("手动接入"));
            auto *strip = new QFrame(this);
            strip->setObjectName(QStringLiteral("discoveryTabStrip"));
            auto *sl = new QHBoxLayout(strip);
            sl->setContentsMargins(0, 0, 0, 0);
            sl->addWidget(modeTabs_);
            sl->addStretch(1);
            root->addWidget(strip);
        }

        pages_ = new QStackedWidget(this);
        if (showLibrary) {
            libraryWidget_ = new ToolLibraryWidget(*library, groups, tool.groupId, std::move(libraryCallbacks), pages_);
            pages_->addWidget(libraryWidget_);
            connect(libraryWidget_, &ToolLibraryWidget::manualTabRequested, this, [this] { showManualTab(); });
            connect(libraryWidget_, &ToolLibraryWidget::viewToolRequested, this, &QDialog::reject);
        }

        // ---- Manual JSON declaration page ----
        auto *manualPage = new QWidget(pages_);
        auto *manualOuter = new QVBoxLayout(manualPage);
        UiTheme::setLayoutMetrics(manualOuter, {0, 0, 0, 0}, 10);

        auto *scroll = new QScrollArea(manualPage);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto *content = new QWidget(scroll);
        auto *body = new QVBoxLayout(content);
        UiTheme::setLayoutMetrics(body, {0, 0, 0, 0}, 10);
        body->setAlignment(Qt::AlignTop);
        scroll->setWidget(content);
        content->setAutoFillBackground(false);
        scroll->viewport()->setAutoFillBackground(false);

        auto *fields = new QWidget(content);
        auto *source = new QFormLayout(fields);
        source->setContentsMargins(0, 0, 0, 0);
        source->setHorizontalSpacing(12);
        source->setVerticalSpacing(10);
        body->addWidget(fields);

        target_ = new QComboBox(fields);
        target_->setObjectName(QStringLiteral("directoryTarget"));
        target_->addItem(QStringLiteral("本地 Windows"), "windows-local");
        target_->addItem(QStringLiteral("WSL"), "wsl");
        target_->addItem(QStringLiteral("SSH"), "ssh");
        target_->setCurrentIndex(qMax(0, target_->findData(tool.targetType)));
        source->addRow(QStringLiteral("执行目标"), target_);

        host_ = new QComboBox(fields);
        host_->setObjectName(QStringLiteral("directoryHost"));
        host_->setEditable(true);
        source->addRow(QStringLiteral("主机 / 发行版"), host_);

        user_ = ToolEditor::line(source, QStringLiteral("用户"),
            tool.targetType == QLatin1String("wsl") ? tool.wslUser : tool.sshUser, "directoryUser");
        user_->setPlaceholderText(QStringLiteral("留空读取默认用户，接入后固定该用户"));

        directory_ = new QLineEdit(fields);
        directory_->setObjectName(QStringLiteral("directoryPath"));
        auto *row = new QHBoxLayout;
        row->setSpacing(8);
        row->addWidget(directory_, 1);
        browse_ = new QPushButton(QStringLiteral("选择…"), fields);
        browse_->setAutoDefault(false);
        inspect_ = new QPushButton(QStringLiteral("读取"), fields);
        inspect_->setObjectName(QStringLiteral("readToolDirectory"));
        inspect_->setAutoDefault(false);
        row->addWidget(browse_);
        row->addWidget(inspect_);
        source->addRow(QStringLiteral("声明路径"), row);

        group_ = new QComboBox(fields);
        group_->setObjectName(QStringLiteral("toolGroup"));
        group_->addItem(QStringLiteral("未分组"), 0);
        for (const auto &g : groups) {
            if (g.id == 0) { if (!g.name.isEmpty()) group_->setItemText(0, g.name); }
            else if (g.id > 0 && group_->findData(g.id) < 0) group_->addItem(g.name, g.id);
        }
        if (tool.groupId > 0 && group_->findData(tool.groupId) < 0)
            group_->addItem(QStringLiteral("当前分组（%1）").arg(tool.groupId), tool.groupId);
        group_->setCurrentIndex(qMax(0, group_->findData(tool.groupId)));
        source->addRow(QStringLiteral("分组"), group_);
        for (QWidget *w : {static_cast<QWidget *>(target_), static_cast<QWidget *>(host_),
                           static_cast<QWidget *>(user_), static_cast<QWidget *>(group_)}) {
            w->setMaximumWidth(320);
        }

        recommendation_ = ToolEditor::hint(QStringLiteral("请读取明确选择的 JSON 声明。"));
        recommendation_->setObjectName(QStringLiteral("discoveryRecommendation"));
        body->addWidget(recommendation_);

        list_ = new QTreeWidget(content);
        list_->setObjectName(QStringLiteral("discoveredCommands"));
        list_->setRootIsDecorated(false);
        list_->setColumnCount(2);
        list_->setHeaderLabels({QStringLiteral("名称"), QStringLiteral("用途")});
        list_->header()->setMinimumSectionSize(160);
        list_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        list_->header()->setSectionResizeMode(1, QHeaderView::Stretch);
        list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        list_->setSelectionMode(QAbstractItemView::NoSelection);
        list_->setMinimumHeight(180);
        EmptyViewHint::update(list_, QStringLiteral("读取 JSON 声明后，此处将预览工具命令"));
        body->addWidget(list_, 1);

        manualOuter->addWidget(scroll, 1);
        error = new QLabel(manualPage);
        error->setTextFormat(Qt::PlainText);
        error->setWordWrap(true);
        UiTheme::setRole(error, "error");
        error->hide();
        manualOuter->addWidget(error);
        pages_->addWidget(manualPage);
        root->addWidget(pages_, 1);

        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
        save = buttons->button(QDialogButtonBox::Save);
        save->setText(QStringLiteral("保存"));
        save->setObjectName(QStringLiteral("saveConfiguration"));
        cancel_ = buttons->button(QDialogButtonBox::Cancel);
        cancel_->setText(QStringLiteral("取消"));
        cancel_->setAutoDefault(false);
        cancel_->setDefault(false);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        root->addWidget(buttons);

        connect(browse_, &QPushButton::clicked, this, [this] {
            const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("选择 JSON 声明"),
                directory_->text(), QStringLiteral("所有文件 (*)"));
            if (!path.isEmpty()) { directory_->setText(path); readManifest(); }
        });
        connect(inspect_, &QPushButton::clicked, this, [this] { readManifest(); });
        connect(save, &QPushButton::clicked, this, [this] {
            if (!busy_) { if (ready_) accept(); else readManifest(); }
        });
        connect(group_, &QComboBox::activated, this, [this](int) {
            groupSelectionExplicit_ = true;
            if (initial_.id == 0) tool_.groupId = group_->currentData().toInt();
        });

        const auto changeTarget = [this, source] {
            const bool local = target_->currentData() == "windows-local";
            source->setRowVisible(host_, !local);
            source->setRowVisible(user_, !local);
            browse_->setVisible(local);
            directory_->setPlaceholderText(local
                ? QStringLiteral("选择或填写本机声明文件的绝对路径")
                : QStringLiteral("例如 ~/config/tool.json 或 /opt/tool/declaration"));
            {
                const QSignalBlocker hb(host_), ub(user_), db(directory_);
                host_->clear(); user_->clear(); directory_->clear();
                if (target_->currentData() == "ssh") host_->addItems(SshConnection::Config::load().aliases);
            }
            invalidate();
            if (target_->currentData() == "wsl") {
                const auto rev = revision_;
                const QPointer<DiscoveryDialog> guard(this);
                WslProcess::capture(this, {"--list", "--quiet"}, [guard, rev](bool ok, const QByteArray &bytes, const QString &) {
                    if (!ok || !guard || rev != guard->revision_ || guard->target_->currentData() != "wsl") return;
                    const auto prev = guard->host_->currentText();
                    const QSignalBlocker blk(guard->host_);
                    for (const auto &name : WslProcess::distributions(bytes))
                        if (guard->host_->findText(name) < 0) guard->host_->addItem(name);
                    if (!prev.isEmpty()) guard->host_->setCurrentText(prev);
                });
            }
        };
        connect(target_, &QComboBox::currentIndexChanged, this, changeTarget);
        connect(host_, &QComboBox::currentTextChanged, this, [this] { invalidate(); });
        connect(user_, &QLineEdit::textChanged, this, [this] { invalidate(); });
        connect(directory_, &QLineEdit::textChanged, this, [this] { invalidate(); });
        changeTarget();
        {
            const QSignalBlocker hb(host_), ub(user_), db(directory_);
            host_->setCurrentText(tool.targetType == "wsl" ? tool.wslDistribution : tool.sshHost);
            user_->setText(tool.targetType == "wsl" ? tool.wslUser : tool.sshUser);
            directory_->setText(tool.registrationPath);
        }
        setBusy(false);

        auto applyTab = [this](int index, bool focus) {
            pages_->setCurrentIndex(index);
            const bool manual = (index == 1);
            save->setVisible(manual);
            cancel_->setText(manual ? QStringLiteral("取消") : QStringLiteral("关闭"));
            if (!focus) return;
            if (!manual && libraryWidget_) { libraryWidget_->initializeIfNeeded(); libraryWidget_->focusDefaultControl(); }
            else directory_->setFocus();
        };
        if (modeTabs_) {
            connect(modeTabs_, &QTabBar::currentChanged, this, [this, applyTab](int index) {
                if (index == 1 && libraryWidget_ && libraryWidget_->isDownloadActive()) {
                    const QSignalBlocker block(modeTabs_);
                    modeTabs_->setCurrentIndex(0);
                    libraryWidget_->notifySwitchBlocked();
                    return;
                }
                applyTab(index, true);
            });
            connect(this, &QDialog::finished, this, [this] { if (libraryWidget_) libraryWidget_->cancelPendingWork(); });
            const int startTab = tool.registrationPath.isEmpty() ? 0 : 1;
            modeTabs_->setCurrentIndex(startTab);
            applyTab(startTab, false);
            QTimer::singleShot(0, this, [this, applyTab] { applyTab(modeTabs_->currentIndex(), true); });
        } else {
            QTimer::singleShot(0, this, [this] { directory_->setFocus(); });
        }

        if (!tool.registrationPath.isEmpty()) {
            const auto rev = revision_;
            QTimer::singleShot(0, this, [this, rev] { if (rev == revision_ && !busy_) readManifest(); });
        }
    }

    void showManualTab() { if (modeTabs_) modeTabs_->setCurrentIndex(1); }
    void showLibraryTab() { if (modeTabs_) modeTabs_->setCurrentIndex(0); }

    QLabel *error = nullptr;
    QPushButton *save = nullptr;
    QList<AppDatabase::ToolCommand> selected() const { return selected_; }
    AppDatabase::AutomationTool configuredTool() const { return tool_; }
    QJsonObject environment() const { return tool_.environment; }
    bool groupSelectionExplicit() const { return groupSelectionExplicit_; }

protected:
    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Escape && modeTabs_ && modeTabs_->currentIndex() == 0
            && libraryWidget_ && libraryWidget_->handleEscape()) {
            event->accept();
            return;
        }
        QDialog::keyPressEvent(event);
    }

private:
    void problem(const QString &msg) { error->setText(msg); error->setVisible(!msg.isEmpty()); }

    void clearPreview()
    {
        ready_ = false;
        selected_.clear();
        list_->clear();
        EmptyViewHint::update(list_, QStringLiteral("读取 JSON 声明后，此处将预览工具命令"));
    }

    void invalidate()
    {
        ++revision_;
        tool_ = initial_;
        parseFailed_ = false;
        clearPreview();
        problem({});
        recommendation_->setText(QStringLiteral("请读取明确选择的 JSON 声明。"));
        setBusy(false);
    }

    void setBusy(bool busy)
    {
        busy_ = busy;
        const bool locked = initial_.id > 0;
        for (QWidget *w : {static_cast<QWidget *>(target_), static_cast<QWidget *>(host_),
                           static_cast<QWidget *>(user_), static_cast<QWidget *>(group_)}) w->setEnabled(!busy && !locked);
        for (QWidget *w : {static_cast<QWidget *>(directory_), static_cast<QWidget *>(browse_),
                           static_cast<QWidget *>(inspect_)}) w->setEnabled(!busy);
        save->setEnabled(!busy && !parseFailed_ && !directory_->text().trimmed().isEmpty());
    }

    bool sourceTool(AppDatabase::AutomationTool *result)
    {
        auto req = initial_;
        req.targetType = initial_.id > 0 ? initial_.targetType : target_->currentData().toString();
        req.registrationPath = directory_->text();
        req.workingDirectory.clear();
        req.groupId = initial_.id > 0 ? initial_.groupId : group_->currentData().toInt();
        req.sshHost.clear(); req.sshUser.clear(); req.wslDistribution.clear(); req.wslUser.clear();
        const auto &path = req.registrationPath;
        if (path.trimmed().isEmpty()) { problem(QStringLiteral("请先选择或填写声明文件路径。")); return false; }
        if (req.targetType == "windows-local") {
            if (!QDir::isAbsolutePath(path)) { problem(QStringLiteral("请提供 JSON 声明文件的 Windows 绝对路径，不能填写工具目录或启动入口。")); return false; }
            if (QFileInfo(path).isDir()) { problem(QStringLiteral("请选择 JSON 声明文件，而不是工具目录。")); return false; }
        } else if (req.targetType == "wsl" || req.targetType == "ssh") {
            const auto host = host_->currentText().trimmed(), user = user_->text().trimmed();
            if ((req.targetType == "wsl" ? !WslProcess::validDistribution(host) : !SshConnection::validHost(host))
                || (!user.isEmpty() && !PosixRegistration::validUser(user))) {
                problem(QStringLiteral("请填写有效的主机 / 发行版及用户。"));
                return false;
            }
            if (!PosixRegistration::validPath(path) || !(path.startsWith('/') || path == "~" || path.startsWith("~/"))) {
                problem(QStringLiteral("声明路径须为 Linux 绝对路径或 ~/ 开头的路径。"));
                return false;
            }
            (req.targetType == "wsl" ? req.wslDistribution : req.sshHost) = host;
            (req.targetType == "wsl" ? req.wslUser : req.sshUser) = user;
        } else {
            problem(QStringLiteral("不支持的工具执行目标。"));
            return false;
        }
        *result = req;
        return true;
    }

    void readManifest()
    {
        if (busy_) return;
        const auto rev = ++revision_;
        tool_ = initial_; parseFailed_ = false; clearPreview(); problem({});
        AppDatabase::AutomationTool req;
        if (!sourceTool(&req)) { parseFailed_ = true; recommendation_->setText(QStringLiteral("请检查声明路径与执行目标。")); setBusy(false); return; }
        setBusy(true);
        recommendation_->setText(QStringLiteral("正在准备声明路径…"));
        const QPointer<DiscoveryDialog> guard(this);
        preparer_(this, req, [guard, rev, req](bool ok, const QJsonObject &prep, const QString &failure) {
            if (!guard || rev != guard->revision_) return;
            if (!ok) {
                guard->tool_ = guard->initial_;
                guard->recommendation_->setText(QStringLiteral("声明目标准备失败。"));
                guard->problem(failure.isEmpty() ? QStringLiteral("无法准备声明路径。") : failure);
                guard->setBusy(false);
                return;
            }
            const QString path = prep.value("path").toString(), dir = prep.value("directory").toString(), user = prep.value("user").toString();
            const bool local = req.targetType == "windows-local";
            const bool valid = local ? (QDir::isAbsolutePath(path) && QDir::isAbsolutePath(dir))
                : (PosixRegistration::validPath(path) && path.startsWith('/')
                   && PosixRegistration::validPath(dir) && dir.startsWith('/') && PosixRegistration::validUser(user));
            if (!valid) {
                guard->tool_ = guard->initial_;
                guard->recommendation_->setText(QStringLiteral("声明目标准备失败。"));
                guard->problem(QStringLiteral("声明目标返回的数据不完整或格式无效。"));
                guard->setBusy(false);
                return;
            }
            auto prepared = req;
            prepared.registrationPath = path;
            prepared.workingDirectory = dir;
            if (req.targetType == "wsl") prepared.wslUser = user;
            else if (req.targetType == "ssh") prepared.sshUser = user;
            guard->tool_ = prepared;
            {
                const QSignalBlocker db(guard->directory_), ub(guard->user_);
                guard->directory_->setText(path);
                if (!local) guard->user_->setText(user);
            }
            guard->recommendation_->setText(QStringLiteral("正在读取声明…"));
            guard->setBusy(true);
            guard->fileReader_(guard.data(), prepared, path, [guard, rev, prepared, path](bool ok,
                const QByteArray &bytes, const QString &failure) {
                if (!guard || rev != guard->revision_) return;
                QString err = failure;
                auto parsed = prepared;
                QList<AppDatabase::ToolCommand> cmds;
                const bool read = ok;
                if (ok) {
                    if (guard->parser_) ok = guard->parser_(bytes, path, prepared, &parsed, &cmds, &err);
                    else { ok = false; err = QStringLiteral("声明解析器不可用。"); }
                }
                if (!ok) {
                    guard->tool_ = guard->initial_; guard->parseFailed_ = read; guard->clearPreview();
                    guard->recommendation_->setText(read ? QStringLiteral("声明解析失败。") : QStringLiteral("声明读取失败。"));
                    guard->problem(!err.isEmpty() ? err : read ? QStringLiteral("工具声明无效。") : QStringLiteral("无法读取声明文件。"));
                    guard->setBusy(false);
                    return;
                }
                parsed.id = guard->initial_.id;
                if (guard->initial_.id > 0) parsed.groupId = guard->initial_.groupId;
                else if (!guard->groupSelectionExplicit_ && parsed.groupId > 0) {
                    const QSignalBlocker gb(guard->group_);
                    guard->group_->setCurrentIndex(qMax(0, guard->group_->findData(parsed.groupId)));
                } else parsed.groupId = guard->group_->currentData().toInt();
                parsed.builtin = false;
                parsed.targetType = prepared.targetType;
                parsed.registrationPath = path;
                parsed.sshHost = prepared.sshHost; parsed.sshUser = prepared.sshUser;
                parsed.wslDistribution = prepared.wslDistribution; parsed.wslUser = prepared.wslUser;
                guard->tool_ = parsed; guard->selected_ = cmds; guard->ready_ = true;
                guard->populate(); guard->problem({});
                guard->recommendation_->setText(QStringLiteral("已读取 %1 条命令。").arg(cmds.size()));
                guard->setBusy(false);
            });
        });
    }

    void populate()
    {
        list_->clear();
        for (const auto &c : selected_) {
            auto *item = new QTreeWidgetItem(list_, {c.name, c.description});
            item->setFlags(Qt::ItemIsEnabled);
            item->setToolTip(0, c.name);
            item->setToolTip(1, c.description);
        }
        EmptyViewHint::update(list_, selected_.isEmpty() ? QStringLiteral("此声明未包含可执行命令") : QString());
    }

    AppDatabase::AutomationTool initial_, tool_;
    ManifestParser parser_;
    PreparationReader preparer_;
    FileReader fileReader_;
    QTabBar *modeTabs_ = nullptr;
    QStackedWidget *pages_ = nullptr;
    ToolLibraryWidget *libraryWidget_ = nullptr;
    QComboBox *target_ = nullptr, *host_ = nullptr, *group_ = nullptr;
    QLineEdit *user_ = nullptr, *directory_ = nullptr;
    QPushButton *browse_ = nullptr, *inspect_ = nullptr, *cancel_ = nullptr;
    QTreeWidget *list_ = nullptr;
    QLabel *recommendation_ = nullptr;
    QList<AppDatabase::ToolCommand> selected_;
    bool busy_ = false, ready_ = false, parseFailed_ = false, groupSelectionExplicit_ = false;
    quint64 revision_ = 0;
};
