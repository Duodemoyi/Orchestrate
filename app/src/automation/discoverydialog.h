#pragma once
#include "manifesttarget.h"
#include "tooleditor.h"
#include <QPointer>
#include <QSignalBlocker>
#include <QTreeWidget>
#include <QTimer>

class DiscoveryDialog final : public ToolEditor::Dialog {
public:
    using ManifestParser = std::function<bool(const QByteArray &,const QString &,
        const AppDatabase::AutomationTool &,AppDatabase::AutomationTool *,
        QList<AppDatabase::ToolCommand> *,QString *)>;
    using PreparationReader = std::function<void(QObject *,const AppDatabase::AutomationTool &,
        ManifestTarget::Callback)>;
    using FileReader = std::function<void(QObject *,const AppDatabase::AutomationTool &,
        const QString &,OptionsSource::RawCallback)>;
    explicit DiscoveryDialog(const AppDatabase::AutomationTool &tool,QWidget *parent=nullptr,
                             ManifestParser parser={},PreparationReader preparer=ManifestTarget::prepare,
                             FileReader fileReader={},QList<AppDatabase::ToolGroup> groups={})
        : Dialog(QStringLiteral("接入工具"),parent),initial_(tool),tool_(tool),parser_(std::move(parser)),
          preparer_(std::move(preparer)),fileReader_(std::move(fileReader))
    {
        setObjectName("toolDiscoveryDialog");resize(700,480);
        if(!preparer_)preparer_=ManifestTarget::prepare;
        if(!fileReader_)fileReader_=[](QObject *context,const AppDatabase::AutomationTool &target,
            const QString &path,OptionsSource::RawCallback callback){
            OptionsSource::readRaw(context,target,{{"kind","file"},{"path",path}},{},std::move(callback));
        };
        auto *fields=new QWidget;
        auto *source=new QFormLayout(fields);
        source->setContentsMargins(0,0,0,0);source->setVerticalSpacing(12);body->addWidget(fields);
        target_=new QComboBox;target_->setObjectName("directoryTarget");
        target_->addItem(QStringLiteral("本地 Windows"),"windows-local");
        target_->addItem("WSL","wsl");target_->addItem("SSH","ssh");
        target_->setCurrentIndex(qMax(0,target_->findData(tool.targetType)));
        source->addRow(QStringLiteral("执行目标"),target_);
        host_=new QComboBox;host_->setObjectName("directoryHost");host_->setEditable(true);
        source->addRow(QStringLiteral("主机 / 发行版"),host_);
        user_=ToolEditor::line(source,QStringLiteral("用户"),
            tool.targetType=="wsl"?tool.wslUser:tool.sshUser,"directoryUser");
        user_->setPlaceholderText(QStringLiteral("留空读取默认用户，接入后固定该用户"));
        directory_=new QLineEdit;directory_->setObjectName("directoryPath");
        auto *row=new QHBoxLayout;row->addWidget(directory_,1);
        browse_=new QPushButton(QStringLiteral("选择…"));browse_->setAutoDefault(false);row->addWidget(browse_);
        inspect_=new QPushButton(QStringLiteral("读取"));inspect_->setObjectName("readToolDirectory");
        inspect_->setAutoDefault(false);row->addWidget(inspect_);source->addRow(QStringLiteral("声明路径"),row);
        group_=new QComboBox;group_->setObjectName("toolGroup");group_->addItem(QStringLiteral("未分组"),0);
        for(const auto &group:groups){
            if(group.id==0){if(!group.name.isEmpty())group_->setItemText(0,group.name);continue;}
            if(group.id>0&&group_->findData(group.id)<0)group_->addItem(group.name,group.id);
        }
        if(tool.groupId>0&&group_->findData(tool.groupId)<0)
            group_->addItem(QStringLiteral("当前分组（%1）").arg(tool.groupId),tool.groupId);
        group_->setCurrentIndex(qMax(0,group_->findData(tool.groupId)));
        source->addRow(QStringLiteral("分组"),group_);
        recommendation_=ToolEditor::hint(QStringLiteral("请读取明确选择的 JSON 声明。"));
        recommendation_->setObjectName("discoveryRecommendation");body->addWidget(recommendation_);
        list_=new QTreeWidget;list_->setObjectName("discoveredCommands");
        list_->setRootIsDecorated(false);list_->setColumnCount(2);
        list_->setHeaderLabels({QStringLiteral("名称"),QStringLiteral("用途")});
        list_->header()->setSectionResizeMode(0,QHeaderView::ResizeToContents);
        list_->header()->setSectionResizeMode(1,QHeaderView::Stretch);
        list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        list_->setSelectionMode(QAbstractItemView::NoSelection);list_->setMinimumHeight(220);body->addWidget(list_,1);
        save->setText(QStringLiteral("保存"));
        connect(browse_,&QPushButton::clicked,this,[this]{
            const auto path=QFileDialog::getOpenFileName(this,QStringLiteral("选择 JSON 声明"),
                directory_->text(),QStringLiteral("所有文件 (*)"));
            if(!path.isEmpty()){directory_->setText(path);readManifest(false);}
        });
        connect(inspect_,&QPushButton::clicked,this,[this]{readManifest(false);});
        connect(save,&QPushButton::clicked,this,[this]{
            if(busy_)return;
            if(ready_)accept();else readManifest(true);
        });
        connect(group_,&QComboBox::activated,this,[this](int){
            groupSelectionExplicit_=true;
            if(initial_.id==0)tool_.groupId=group_->currentData().toInt();
        });
        const auto changeTarget=[this,source]{
            const bool local=target_->currentData()=="windows-local";
            source->setRowVisible(host_,!local);source->setRowVisible(user_,!local);browse_->setVisible(local);
            directory_->setPlaceholderText(local?QStringLiteral("选择或填写本机声明文件的绝对路径")
                :QStringLiteral("例如 ~/config/tool.json 或 /opt/tool/declaration"));
            {
                const QSignalBlocker hostBlock(host_),userBlock(user_),directoryBlock(directory_);
                host_->clear();user_->clear();directory_->clear();
                if(target_->currentData()=="ssh")host_->addItems(SshConnection::Config::load().aliases);
            }
            invalidate();
            if(target_->currentData()=="wsl"){
                const auto revision=revision_;const QPointer<DiscoveryDialog> guard(this);
                WslProcess::capture(this,{"--list","--quiet"},[guard,revision](bool ok,
                    const QByteArray &bytes,const QString &){
                    if(!ok||!guard||revision!=guard->revision_||guard->target_->currentData()!="wsl")return;
                    const auto previous=guard->host_->currentText();const QSignalBlocker blocker(guard->host_);
                    for(const auto &name:WslProcess::distributions(bytes))
                        if(guard->host_->findText(name)<0)guard->host_->addItem(name);
                    if(!previous.isEmpty())guard->host_->setCurrentText(previous);
                });
            }
        };
        connect(target_,&QComboBox::currentIndexChanged,this,changeTarget);
        connect(host_,&QComboBox::currentTextChanged,this,[this]{invalidate();});
        connect(user_,&QLineEdit::textChanged,this,[this]{invalidate();});
        connect(directory_,&QLineEdit::textChanged,this,[this]{invalidate();});
        changeTarget();
        {
            const QSignalBlocker hostBlock(host_),userBlock(user_),directoryBlock(directory_);
            host_->setCurrentText(tool.targetType=="wsl"?tool.wslDistribution:tool.sshHost);
            user_->setText(tool.targetType=="wsl"?tool.wslUser:tool.sshUser);
            directory_->setText(tool.registrationPath);
        }
        setBusy(false);
        if(!tool.registrationPath.isEmpty()){
            const auto revision=revision_;
            QTimer::singleShot(0,this,[this,revision]{if(revision==revision_&&!busy_)readManifest(false);});
        }
    }
    QList<AppDatabase::ToolCommand> selected() const {return selected_;}
    AppDatabase::AutomationTool configuredTool() const {return tool_;}
    QJsonObject environment() const {return tool_.environment;}
    bool groupSelectionExplicit() const {return groupSelectionExplicit_;}
private:
    void clearPreview(){ready_=false;selected_.clear();list_->clear();}
    void invalidate(){
        ++revision_;tool_=initial_;parseFailed_=false;clearPreview();problem({});
        recommendation_->setText(QStringLiteral("请读取明确选择的 JSON 声明。"));setBusy(false);
    }
    void setBusy(bool busy){
        busy_=busy;const bool locked=initial_.id>0;
        target_->setEnabled(!busy&&!locked);host_->setEnabled(!busy&&!locked);user_->setEnabled(!busy&&!locked);
        directory_->setEnabled(!busy);browse_->setEnabled(!busy);inspect_->setEnabled(!busy);
        group_->setEnabled(!busy&&!locked);
        save->setEnabled(!busy&&!parseFailed_&&!directory_->text().trimmed().isEmpty());
    }
    bool sourceTool(AppDatabase::AutomationTool *result){
        auto request=initial_;
        request.targetType=initial_.id>0?initial_.targetType:target_->currentData().toString();
        request.registrationPath=directory_->text();request.workingDirectory.clear();
        request.groupId=initial_.id>0?initial_.groupId:group_->currentData().toInt();
        request.sshHost.clear();request.sshUser.clear();request.wslDistribution.clear();request.wslUser.clear();
        const auto &path=request.registrationPath;
        if(path.trimmed().isEmpty()){problem(QStringLiteral("请先选择或填写声明文件路径。"));return false;}
        if(request.targetType=="windows-local"){
            if(!QDir::isAbsolutePath(path)){
                problem(QStringLiteral("请提供 JSON 声明文件的 Windows 绝对路径，不能填写工具目录或启动入口。"));return false;
            }
            if(QFileInfo(path).isDir()){
                problem(QStringLiteral("请选择 JSON 声明文件，而不是工具目录。"));return false;
            }
        }else if(request.targetType=="wsl"||request.targetType=="ssh"){
            const auto host=host_->currentText().trimmed(),user=user_->text().trimmed();
            if((request.targetType=="wsl"?!WslProcess::validDistribution(host):!SshConnection::validHost(host))
                ||(!user.isEmpty()&&!PosixRegistration::validUser(user))){
                problem(QStringLiteral("请填写有效的主机 / 发行版及用户。"));return false;
            }
            if(!PosixRegistration::validPath(path)
                ||!(path.startsWith('/')||path=="~"||path.startsWith("~/"))){
                problem(QStringLiteral("声明路径须为 Linux 绝对路径或 ~/ 开头的路径。"));return false;
            }
            if(request.targetType=="wsl"){
                request.wslDistribution=host;request.wslUser=user;
            }else{request.sshHost=host;request.sshUser=user;}
        }else{problem(QStringLiteral("不支持的工具执行目标。"));return false;}
        *result=request;return true;
    }
    void readManifest(bool thenAccept){
        if(busy_)return;
        const auto revision=++revision_;tool_=initial_;parseFailed_=false;clearPreview();problem({});
        AppDatabase::AutomationTool request;
        if(!sourceTool(&request)){
            parseFailed_=true;
            recommendation_->setText(QStringLiteral("请检查声明路径与执行目标。"));setBusy(false);return;
        }
        setBusy(true);recommendation_->setText(QStringLiteral("正在准备声明路径…"));
        const QPointer<DiscoveryDialog> guard(this);
        preparer_(this,request,[guard,revision,request,thenAccept](bool ok,
            const QJsonObject &preparation,const QString &failure){
            if(!guard||revision!=guard->revision_)return;
            if(!ok){
                guard->tool_=guard->initial_;guard->recommendation_->setText(QStringLiteral("声明目标准备失败。"));
                guard->problem(failure.isEmpty()?QStringLiteral("无法准备声明路径。"):failure);
                guard->setBusy(false);return;
            }
            const QString path=preparation.value("path").toString();
            const QString directory=preparation.value("directory").toString();
            const QString user=preparation.value("user").toString();
            const bool local=request.targetType=="windows-local";
            const bool valid=local?(QDir::isAbsolutePath(path)&&QDir::isAbsolutePath(directory))
                :(PosixRegistration::validPath(path)&&path.startsWith('/')
                    &&PosixRegistration::validPath(directory)&&directory.startsWith('/')
                    &&PosixRegistration::validUser(user));
            if(!valid){
                guard->tool_=guard->initial_;guard->recommendation_->setText(QStringLiteral("声明目标准备失败。"));
                guard->problem(QStringLiteral("声明目标返回的数据不完整或格式无效。"));guard->setBusy(false);return;
            }
            auto prepared=request;prepared.registrationPath=path;prepared.workingDirectory=directory;
            if(request.targetType=="wsl")prepared.wslUser=user;
            else if(request.targetType=="ssh")prepared.sshUser=user;
            guard->tool_=prepared;
            {
                const QSignalBlocker directoryBlock(guard->directory_),userBlock(guard->user_);
                guard->directory_->setText(path);if(!local)guard->user_->setText(user);
            }
            guard->recommendation_->setText(QStringLiteral("正在读取声明…"));guard->setBusy(true);
            guard->fileReader_(guard.data(),prepared,path,[guard,revision,prepared,path,thenAccept](bool ok,
                const QByteArray &bytes,const QString &failure){
                if(!guard||revision!=guard->revision_)return;
                QString error=failure;auto parsed=prepared;
                QList<AppDatabase::ToolCommand> commands;const bool read=ok;
                if(ok){
                    if(guard->parser_)ok=guard->parser_(bytes,path,prepared,&parsed,&commands,&error);
                    else{ok=false;error=QStringLiteral("声明解析器不可用。");}
                }
                if(!ok){
                    guard->tool_=guard->initial_;guard->parseFailed_=read;guard->clearPreview();
                    guard->recommendation_->setText(read?QStringLiteral("声明解析失败。")
                        :QStringLiteral("声明读取失败。"));
                    if(error.isEmpty())error=read?QStringLiteral("工具声明无效。"):QStringLiteral("无法读取声明文件。");
                    guard->problem(error);guard->setBusy(false);return;
                }
                parsed.id=guard->initial_.id;
                if(guard->initial_.id>0){
                    parsed.groupId=guard->initial_.groupId;
                }else{
                    const int declaredGroup=parsed.groupId;
                    if(!guard->groupSelectionExplicit_&&declaredGroup>0){
                        const QSignalBlocker groupBlock(guard->group_);
                        guard->group_->setCurrentIndex(qMax(0,guard->group_->findData(declaredGroup)));
                        parsed.groupId=declaredGroup;
                    }else{
                        parsed.groupId=guard->group_->currentData().toInt();
                    }
                }
                parsed.builtin=guard->initial_.builtin;parsed.targetType=prepared.targetType;
                parsed.registrationPath=path;parsed.sshHost=prepared.sshHost;parsed.sshUser=prepared.sshUser;
                parsed.wslDistribution=prepared.wslDistribution;parsed.wslUser=prepared.wslUser;
                guard->tool_=parsed;guard->selected_=commands;guard->ready_=true;guard->populate();guard->problem({});
                guard->recommendation_->setText(QStringLiteral("已读取 %1 条命令。").arg(commands.size()));
                // Reading only prepares the preview. Acceptance always requires a
                // separate click after the asynchronous read has completed.
                guard->setBusy(false);Q_UNUSED(thenAccept)
            });
        });
    }
    void populate(){
        list_->clear();
        for(const auto &command:selected_){
            auto *item=new QTreeWidgetItem(list_,{command.name,command.description});
            item->setFlags(Qt::ItemIsEnabled);item->setToolTip(0,command.name);item->setToolTip(1,command.description);
        }
    }
    AppDatabase::AutomationTool initial_,tool_;
    ManifestParser parser_;PreparationReader preparer_;FileReader fileReader_;
    QComboBox *target_,*host_,*group_;QLineEdit *user_,*directory_;QPushButton *browse_,*inspect_;
    QTreeWidget *list_;QLabel *recommendation_;QList<AppDatabase::ToolCommand> selected_;
    bool busy_=false,ready_=false,parseFailed_=false,groupSelectionExplicit_=false;quint64 revision_=0;
};
