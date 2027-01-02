#include "pages/automationpage.h"
#include "test_support.h"
#ifndef Q_MOC_RUN
#include "automation/discoverydialog.h"
#include "automation/commandform.h"
#include "automation/commandpresentation.h"
#include "automation/toolconfiguration.h"
#include "data/toolidentity.h"
#include "widgets/siblingorderview.h"
#endif
#include <QApplication>
#include <QTest>
#include <QTemporaryDir>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QScopeGuard>
#include <QMenu>
#include <QMessageBox>
#include <QHBoxLayout>
#include <memory>

class ConfigurableToolsTest : public QObject {
    Q_OBJECT
    AppDatabase database_;
    static bool write(const QString &path,const QByteArray &bytes){QFile f(path);return f.open(QIODevice::WriteOnly)&&f.write(bytes)==bytes.size();}
    AppDatabase::AutomationTool tool(QString name="fixture") const {
        AppDatabase::AutomationTool t;t.name=name;t.externalId=name;t.targetType="windows-local";t.workingDirectory=QCoreApplication::applicationDirPath();return t;
    }
    AppDatabase::ToolCommand echo() const {
        AppDatabase::ToolCommand c;c.name=QStringLiteral("显示参数（离线验收）");c.executable=QCoreApplication::applicationFilePath();c.arguments={"--echo-args"};return c;
    }
    bool sql(const QString &statement){
        const QString name=QUuid::createUuid().toString();bool ok;
        {auto db=QSqlDatabase::addDatabase("QSQLITE",name);db.setDatabaseName(database_.databasePath());ok=db.open()&&QSqlQuery(db).exec(statement);}
        QSqlDatabase::removeDatabase(name);return ok;
    }
    static DiscoveryDialog::ManifestParser manifestParser(){
        return [](const QByteArray &bytes,const QString &path,const AppDatabase::AutomationTool &source,
            AppDatabase::AutomationTool *parsedTool,QList<AppDatabase::ToolCommand> *commands,QString *error){
            ManifestParser::Manifest parsed;
            if(!ManifestParser::parse(bytes,path,source.sshHost,&parsed,error,source.wslDistribution,source.wslUser,source.sshUser))return false;
            *parsedTool=parsed.tool;*commands=parsed.commands;return true;
        };
    }
    void assertNoLegacyDiscoveryControls(DiscoveryDialog &dialog){
        for(const char *name:{"toolSourceType","discoveryEntry","readCommandHelp","customizeDiscovery","addDiscoveredCommand","discoveryHelp"})
            QVERIFY2(!dialog.findChild<QWidget*>(name),name);
    }
    void driveCommandMenu(AutomationPage &page,int row,int actionIndex,const std::function<void(QMenu *)> &inspect={}){
        auto *item=page.commandList_->item(row);QVERIFY(item);
        const QPoint position=page.commandList_->visualItemRect(item).center();bool opened=false;int attempts=0;QTimer timer;
        connect(&timer,&QTimer::timeout,this,[&]{
            auto *menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if(!menu){
                if(++attempts>=200){timer.stop();if(auto *popup=QApplication::activePopupWidget())popup->close();QFAIL("命令右键菜单未在有界时间内出现");}
                return;
            }
            timer.stop();opened=true;if(inspect)inspect(menu);
            if(actionIndex<0){menu->close();return;}
            const auto actions=menu->actions();
            if(actionIndex>=actions.size()){menu->close();QFAIL("命令右键菜单动作数量不足");return;}
            menu->setActiveAction(actions[actionIndex]);QTest::keyClick(menu,Qt::Key_Return);
        });
        timer.start(5);page.showCommandContextMenu(position);timer.stop();QVERIFY(opened);
    }
private slots:
    void initTestCase(){
        QVERIFY(QCoreApplication::applicationDirPath().endsWith("configurable-tools-test"));
        QDir data(QCoreApplication::applicationDirPath()+"/data");if(data.exists())QVERIFY(data.removeRecursively());
        QString error;QVERIFY2(database_.open(&error),qPrintable(error));
        TestSupport::loadSystemFont("msyh.ttc");
        TestSupport::loadSystemFont("msyhbd.ttc");
        UiTheme::install(*qApp);
    }
    void optionalStateAndStableCommandEditing(){
        auto t=tool("manual");auto a=echo();auto b=a;b.name="second";QString error;
        QVERIFY(database_.saveAutomationTool(t,{a,b},&t.id,&error));
        auto cleanupTool = qScopeGuard([this, id = t.id] { database_.deleteAutomationTool(id); });
        AutomationPage page(&database_);page.resize(1180,760);page.show();page.loadAll(t.id);
        QVERIFY(page.stateSection_->isHidden());QVERIFY(!page.service_->stateReadsInFlight_.contains(t.id));QVERIFY(!page.service_->stateErrors_.contains(t.id));
        auto commands=database_.toolCommands(t.id);const int first=commands[0].id,second=commands[1].id;
        commands[0].enabled=false;commands.move(0,1);QVERIFY(page.saveUserCommands(t.id,commands));
        auto saved=database_.toolCommands(t.id);QCOMPARE(saved[0].id,second);QCOMPARE(saved[1].id,first);QVERIFY(!saved[1].enabled);
        AppDatabase::AutomationTool stored;QVERIFY(page.findTool(t.id,&stored));QVERIFY(stored.customized);
        page.loadToolDetails(t.id);page.runCommand(page.commandList_->item(1));QVERIFY(!page.service_->runRecords_.contains(t.id));
        page.runCommand(page.commandList_->item(0));
        auto *toolItem = page.tree_->currentItem();
        QCOMPARE(toolItem->text(1), QStringLiteral("运行中"));
        const auto runningIcon = toolItem->icon(0).cacheKey();
        page.service_->appendRunOutput(t.id, QStringLiteral("progress\n"));
        page.renderRunRecord();
        QCOMPARE(toolItem->icon(0).cacheKey(), runningIcon);
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->runRecords_.value(t.id).running, 5000);
        QVERIFY(!page.service_->runRecords_.value(t.id).failed);
        {
            const auto restoreTheme = qScopeGuard([] { UiTheme::apply(*qApp, "mist", "standard"); });
            UiTheme::apply(*qApp, "paper", "standard");
            QCoreApplication::processEvents();
            QCOMPARE(page.runStatus_->font().weight(), QFont::DemiBold);
            const auto icon = toolItem->icon(0).pixmap(32,32).toImage();
            QCOMPARE(icon.pixelColor(16,16), QColor(UiTheme::Muted));
        }
        QVERIFY(sql("CREATE TRIGGER reject_custom BEFORE INSERT ON tool_commands WHEN NEW.name='reject' BEGIN SELECT RAISE(ABORT,'injected'); END"));
        saved[0].name="reject";t.name="should rollback";QVERIFY(!database_.saveAutomationTool(t,saved,nullptr,&error));
        QCOMPARE(database_.toolCommands(t.id)[0].name,QString("second"));QVERIFY(sql("DROP TRIGGER reject_custom"));
        TestSupport::capture(page, "tool-desktop");page.resize(900,600);TestSupport::capture(page, "tool-compact");
        QVERIFY(database_.deleteAutomationTool(t.id)); cleanupTool.dismiss();
    }
    void sourceParsingIsAllOrNothing(){
        QList<CommandParameters::Option> options;QString error;
        QJsonObject source{{"kind","file"},{"format","json"},{"items_path","data.rows"},{"value_key","id"},{"label_key","name"}};
        QVERIFY(OptionsSource::parse(R"({"data":{"rows":[{"id":"a","name":"账号 A"},{"id":"b","name":"账号 B"}]}})",source,&options,&error));
        QCOMPARE(options.size(),2);QCOMPARE(options[1].value,QString("b"));
        QVERIFY(!OptionsSource::parse(R"({"data":{"rows":[{"id":"a","name":"A"},{"id":"a","name":"B"}]}})",source,&options,&error));QVERIFY(options.isEmpty());
        source={{"format","delimited"},{"delimiter","|"},{"value_column",4},{"label_column",1},{"columns",4},{"value_pattern","[A-Za-z0-9_-]+"}};
        QVERIFY(OptionsSource::parse("实例 A | NPU | stopped | key-1\n",source,&options,&error));QCOMPARE(options[0].value,QString("key-1"));
        QVERIFY(!OptionsSource::parse("实例 A | NPU | stopped | key-1\nwrong\n",source,&options,&error));QVERIFY(options.isEmpty());
        source={{"format","lines"},{"empty_text","no accounts"}};QVERIFY(OptionsSource::parse("no accounts\n",source,&options,&error));QVERIFY(options.isEmpty());
    }
    void multiChoiceRequiresExplicitValidTargets()
    {
        auto c = echo();
        c.name = QStringLiteral("批量导出文档");
        c.arguments = {"--targets={targets}"};
        QJsonObject field{{"key","targets"}, {"type","multichoice"}, {"required",true},
                          {"label",QStringLiteral("导出格式")},
                          {"options_source",QJsonObject{{"kind","command"}, {"executable","fixture"},
                                                       {"arguments",QJsonArray{}}}}};
        c.description = QStringLiteral("将当前文档导出为选中的格式。");
        c.parameters = {field};
        QString error;
        QVERIFY(CommandParameters::validate(c.name, c.parameters, c.arguments, &error));
        field["default"] = "all";
        QVERIFY(!CommandParameters::validate(c.name, {field}, c.arguments, &error));
        QList<CommandForm::OptionsCallback> callbacks;
        CommandForm form(c, {}, nullptr, true, [&](QObject *, const auto &, const auto &, auto done) {
            callbacks << done;
        });
        form.show();
        auto *list = form.findChild<QListWidget *>("parameter_targets");
        auto *run = form.findChild<QPushButton *>("primaryButton");
        QVERIFY(list && run);
        QTRY_COMPARE(callbacks.size(), 1);
        const QString key = QStringLiteral("文档 \"{id}\", 1");
        callbacks[0](true, {{key,QStringLiteral("文字版"),{}},
                            {"b",QStringLiteral("带插图的版本"),{}}}, {});
        QCOMPARE(list->count(), 2);
        QVERIFY(form.values()["targets"].isEmpty());
        run->click();
        QVERIFY(form.isVisible());
        list->setCurrentRow(0);
        QTest::keyClick(list, Qt::Key_Space);
        list->item(1)->setCheckState(Qt::Checked);
        const auto args = CommandArguments::expand(c.arguments, form.values());
        QCOMPARE(args.size(), 1);
        QCOMPARE(QJsonDocument::fromJson(args.first().mid(10).toUtf8()).array(), (QJsonArray{key, "b"}));
        TestSupport::capture(form, "multi-choice");
        auto refresh = [&] {
            for (auto *button : form.findChildren<QPushButton *>())
                if (button->text() == QStringLiteral("刷新选项")) button->click();
        };
        refresh();
        QVERIFY(!run->isEnabled());
        QTRY_COMPARE(callbacks.size(), 2);
        callbacks[1](true, {{"b","B",{}}}, {});
        QVERIFY(form.values()["targets"].isEmpty());
        refresh();
        QTRY_COMPARE(callbacks.size(), 3);
        callbacks[2](false, {}, "offline");
        QVERIFY(!run->isEnabled());
        refresh();
        QTRY_COMPARE(callbacks.size(), 4);
        callbacks[3](true, {{"b","B",{}}}, {});
        list->item(0)->setCheckState(Qt::Checked);
        run->click();
        QCOMPARE(form.result(), int(QDialog::Accepted));
    }
    void multiChoiceDefaultsAndSnapshotRefresh()
    {
        auto c = echo();
        QJsonObject field{{"key","formats"}, {"type","multichoice"},
                          {"options",QJsonArray{"pdf","svg","csv"}}, {"default",QJsonArray{"svg","pdf"}}};
        c.parameters = {field};
        CommandForm fixed(c, {});
        QCOMPARE(fixed.values()["formats"], QStringLiteral(R"(["pdf","svg"])"));
        field["default"] = QJsonArray{"pdf","pdf"};
        QString error;
        QVERIFY(!CommandParameters::validate(c.name, {field}, {}, &error));

        field["default"] = QJsonArray{"pdf","missing"};
        QVERIFY(!CommandParameters::validate(c.name, {field}, {}, &error));
        field.remove("options");
        field["options_state_key"] = "formats";
        field["state_key"] = "saved";
        field["default"] = QJsonArray{"pdf"};
        c.parameters = {field};
        const QJsonObject pdf{{"value","pdf"},{"label","PDF"}};
        const QJsonObject svg{{"value","svg"},{"label","SVG"}};
        QJsonObject state{{"formats",QJsonArray{pdf,svg}}, {"saved",QJsonArray{"svg"}}};
        int reads = 0;
        CommandForm form(c, [&](QObject *, CommandForm::StateCallback done) {
            ++reads;
            done(true, state, {});
        });
        form.show();
        QTRY_COMPARE(reads, 1);
        QCOMPARE(form.values()["formats"], QStringLiteral(R"(["svg"])"));
        auto *list = form.findChild<QListWidget *>("parameter_formats");
        auto *refresh = form.findChild<QPushButton *>("commandStateRefresh");
        QVERIFY(list && refresh);
        list->item(0)->setCheckState(Qt::Checked);
        state["formats"] = QJsonArray{svg,pdf};
        refresh->click();
        QCOMPARE(form.values()["formats"], QStringLiteral(R"(["svg","pdf"])"));
        state["formats"] = QJsonArray{pdf};
        refresh->click();
        QVERIFY(form.values()["formats"].isEmpty());
        QCOMPARE(list->item(0)->checkState(), Qt::Unchecked);
        state["formats"] = QJsonArray{pdf,pdf};
        refresh->click();
        QVERIFY(!list->isEnabled());
        QVERIFY(!form.findChild<QPushButton *>("primaryButton")->isEnabled());
    }

    void dependenciesRejectCyclesAndStaleResults(){
        auto c=echo();
        c.parameters={QJsonObject{{"key","account"},{"label",QStringLiteral("账号")},{"type","choice"},{"required",true},{"options",QJsonArray{"alpha","beta"}}},
            QJsonObject{{"key","instance"},{"label",QStringLiteral("实例")},{"type","choice"},{"required",true},{"options_source",QJsonObject{{"kind","command"},{"executable","query"},{"arguments",QJsonArray{"{account}"}}}}}};
        QString error;QVERIFY(CommandParameters::validate(c.name,c.parameters,c.arguments,&error));
        auto cyclic=c.parameters;auto first=cyclic[0].toObject();first.remove("options");first["options_source"]=QJsonObject{{"kind","file"},{"path","{instance}"}};cyclic[0]=first;
        QVERIFY(!CommandParameters::validate(c.name,cyclic,{},&error));
        QList<CommandForm::OptionsCallback> callbacks;QStringList requested;
        CommandForm form(c,{},nullptr,true,[&](QObject *,const QJsonObject &,const QHash<QString,QString> &values,CommandForm::OptionsCallback callback){requested<<values.value("account");callbacks<<callback;});
        form.show();auto *account=form.findChild<QComboBox*>("parameter_account");auto *instance=form.findChild<QComboBox*>("parameter_instance");auto *run=form.findChild<QPushButton*>("primaryButton");
        QTRY_COMPARE(callbacks.size(),1);QCOMPARE(requested[0],QString("alpha"));QVERIFY(!run->isEnabled());
        account->setCurrentIndex(1);QTRY_COMPARE(callbacks.size(),2);callbacks[0](true,{{"old","Old instance",{}}},{});
        QCOMPARE(instance->count(),0);callbacks[1](true,{{"new","New instance",{}}},{});QTRY_COMPARE(instance->count(),1);
        QCOMPARE(instance->currentIndex(),-1);instance->setCurrentIndex(0);QVERIFY(run->isEnabled());
        TestSupport::capture(form, "linked-parameters");
        account->setCurrentIndex(0);QVERIFY(instance->currentData().toString().isEmpty());QVERIFY(!run->isEnabled());
        QTRY_COMPARE(callbacks.size(),3);callbacks[2](false,{},"offline");QVERIFY(!run->isEnabled());
        TestSupport::capture(form, "linked-error");
    }
    void optionsReadFromFileAndCommand(){
        QTemporaryDir dir;auto t=tool();t.workingDirectory=dir.path();QVERIFY(write(dir.filePath("options.json"),R"(["alpha","beta"] )"));
        bool done=false,ok=false;QList<CommandParameters::Option> options;
        OptionsSource::read(this,t,{{"kind","file"},{"path","options.json"},{"format","json"}},{},[&](bool success,const auto &rows,const auto &){ok=success;options=rows;done=true;});
        QTRY_VERIFY(done);QVERIFY(ok);QCOMPARE(options.size(),2);
        done=false;
        OptionsSource::read(this,t,{{"kind","command"},{"executable",QCoreApplication::applicationFilePath()},{"arguments",QJsonArray{"--echo-args","{account}"}},{"format","json"}},{{"account","中文 ' $()"}},[&](bool success,const auto &rows,const auto &){ok=success;options=rows;done=true;});
        QTRY_VERIFY(done);QVERIFY(ok);QCOMPARE(options[0].value,QStringLiteral("中文 ' $()"));
    }
    void declaredOptionSourcesAndDependenciesPreserved(){
        const QJsonObject projectSource{{"kind","command"},{"format","json"},{"executable","orbit"},
            {"arguments",QJsonArray{"list-projects"}}};
        const QJsonObject regionSource{{"kind","command"},{"format","auto"},{"executable","orbit"},
            {"arguments",QJsonArray{"regions","--project","{project}"}}};
        const QJsonArray parameters{
            QJsonObject{{"key","project"},{"label","Project"},{"type","choice"},{"required",true},
                {"options_source",projectSource}},
            QJsonObject{{"key","region"},{"label","Region"},{"type","choice"},{"required",true},
                {"options_source",regionSource}}};
        const QJsonArray commands{
            QJsonObject{{"id","projects-a"},{"name","projects"},{"executable","orbit"},
                {"arguments",QJsonArray{"list-projects"}}},
            QJsonObject{{"id","projects-b"},{"name","projects"},{"executable","orbit"},
                {"arguments",QJsonArray{"list-projects"}}},
            QJsonObject{{"id","deploy"},{"name","deploy"},{"executable","orbit"},
                {"arguments",QJsonArray{"deploy","--project","{project}","--region","{region}"}},
                {"parameters",parameters}}};
        const QJsonObject object{{"schema","orchestrate-tool/v1"},{"id","declared-options"},
            {"name","Declared options"},{"target_type","windows-local"},{"commands",commands}};
        ManifestParser::Manifest parsed;QString error;
        QVERIFY2(ManifestParser::parse(QJsonDocument(object).toJson(),
            QStringLiteral("D:/中文 工具/任意声明.declaration"),{},&parsed,&error),qPrintable(error));
        QCOMPARE(parsed.commands.size(),3);
        QCOMPARE(parsed.commands[2].parameters,parameters);
        QCOMPARE(CommandParameters::sourceDependencies(
            parsed.commands[2].parameters[1].toObject()["options_source"].toObject()),QStringList{"project"});
        QVERIFY(CommandParameters::validate(parsed.commands[2].name,parsed.commands[2].parameters,
            parsed.commands[2].arguments,&error));
    }
    void sourceChangesAndDependencyValidation(){
        QJsonObject source{{"kind","command"},{"format","auto"},{"executable","fixture"},
            {"arguments",QJsonArray{"list","{account}"}}};
        QTimer::singleShot(0,this,[&]{auto *dialog=QApplication::activeModalWidget();QVERIFY(dialog);
            auto combos=dialog->findChildren<QComboBox*>();QComboBox *kind=nullptr;
            for(auto *combo:combos)if(combo->findData("file")>=0&&combo->findData("command")>=0)kind=combo;
            QVERIFY(kind);kind->setCurrentIndex(kind->findData("file"));
            dialog->findChild<QLineEdit*>("sourcePath")->setText("list.json");
            dialog->findChild<QPushButton*>("saveConfiguration")->click();});
        QVERIFY(ToolEditor::editSource(&source,tool(),nullptr));QVERIFY(!source.contains("arguments"));
        QVERIFY(!source.contains("executable"));QVERIFY(CommandParameters::sourceDependencies(source).isEmpty());
        source["arguments"]=QJsonArray{"{obsolete}"};
        QVERIFY(CommandParameters::sourceDependencies(source).isEmpty());source["kind"]="command";
        source["path"]="{hidden}";QCOMPARE(CommandParameters::sourceDependencies(source),QStringList{"obsolete"});
        QJsonObject region{{"key","region"},{"label","region"},{"type","choice"},{"required",true},
            {"options_source",QJsonObject{{"kind","command"},{"executable","fixture"},
                {"arguments",QJsonArray{"regions","{project}"}}}}};
        QJsonObject project{{"key","project"},{"type","choice"},
            {"options_source",QJsonObject{{"kind","command"},{"executable","fixture"},
                {"arguments",QJsonArray{"projects","{region}"}}}}};
        QString error;
        auto cyclic=echo();cyclic.parameters={project,region};
        QVERIFY(!CommandParameters::validate(cyclic.name,cyclic.parameters,cyclic.arguments,&error));
        QCOMPARE(CommandParameters::sourceDependencies(region["options_source"].toObject()),QStringList{"project"});
        auto independent=echo();
        region["options_source"]=QJsonObject{{"kind","file"},{"path","regions.json"}};
        independent.parameters={region};
        QVERIFY2(CommandParameters::validate(independent.name,independent.parameters,independent.arguments,&error),
            qPrintable(error));
    }

    void explicitJsonFileAcrossTargets(){
        QTemporaryDir localDirectory(QDir::tempPath()+QStringLiteral("/Orchestrate 中文 声明-XXXXXX"));QVERIFY(localDirectory.isValid());
        const QString file=localDirectory.filePath(QStringLiteral("任意声明.declaration"));
        QJsonObject manifest{{"schema","orchestrate-tool/v1"},{"id","json-file-fixture"},{"name","JSON fixture"},{"target_type","windows-local"},{"working_directory","."},
            {"commands",QJsonArray{QJsonObject{{"id","list"},{"name",QStringLiteral("列表")},{"description",QStringLiteral("列出固定声明")},{"executable","fixture"},{"arguments",QJsonArray{"list",QStringLiteral("中文 ' 参数"),"$(not-run)"}}}}}};
        QVERIFY(write(file,QJsonDocument(manifest).toJson()));
        auto t=tool();t.workingDirectory=QStringLiteral("不得沿用旧工作目录");
        int localPrepares=0,localReads=0;
        auto preparer=[&](QObject *context,const AppDatabase::AutomationTool &request,ManifestTarget::Callback callback){
            ++localPrepares;QCOMPARE(request.registrationPath,file);QVERIFY(request.workingDirectory.isEmpty());
            const QJsonObject prepared{{"path",QDir::cleanPath(file)},{"directory",QDir::cleanPath(localDirectory.path())},{"user",QString()}};
            QTimer::singleShot(0,context,[callback,prepared]{callback(true,prepared,{});});
        };
        auto fileReader=[&](QObject *context,const AppDatabase::AutomationTool &request,const QString &path,OptionsSource::RawCallback callback){
            ++localReads;QCOMPARE(path,QDir::cleanPath(file));QCOMPARE(request.registrationPath,path);QCOMPARE(request.workingDirectory,QDir::cleanPath(localDirectory.path()));
            QFile input(path);const bool ok=input.open(QIODevice::ReadOnly);const QByteArray bytes=ok?input.readAll():QByteArray();const QString error=ok?QString():input.errorString();
            QTimer::singleShot(0,context,[callback,ok,bytes,error]{callback(ok,bytes,error);});
        };
        DiscoveryDialog local(t,nullptr,manifestParser(),preparer,fileReader);local.show();assertNoLegacyDiscoveryControls(local);
        local.findChild<QLineEdit*>("directoryPath")->setText(file);local.findChild<QPushButton*>("readToolDirectory")->click();
        QTRY_COMPARE(local.findChild<QTreeWidget*>("discoveredCommands")->topLevelItemCount(),1);
        QCOMPARE(localPrepares,1);QCOMPARE(localReads,1);QCOMPARE(local.configuredTool().registrationPath,QDir::cleanPath(file));
        QCOMPARE(local.configuredTool().workingDirectory,QDir::cleanPath(localDirectory.path()));
        auto *preview=local.findChild<QTreeWidget*>("discoveredCommands");QCOMPARE(preview->editTriggers(),QAbstractItemView::NoEditTriggers);
        QVERIFY(!(preview->topLevelItem(0)->flags()&Qt::ItemIsEditable));
        QCOMPARE(local.selected().size(),1);QCOMPARE(local.selected()[0].declarationId,QString("list"));QCOMPARE(local.selected()[0].arguments,(QStringList{"list",QStringLiteral("中文 ' 参数"),"$(not-run)"}));
        TestSupport::capture(local,"json-file-import");local.save->click();QCOMPARE(local.result(),int(QDialog::Accepted));

        for(const QString &target:{QStringLiteral("wsl"),QStringLiteral("ssh")}){
            const QString expectedUser=target=="wsl"?QStringLiteral("alice"):QStringLiteral("bob");
            const QString expectedDirectory=QStringLiteral("/home/")+expectedUser+QStringLiteral("/中文 配置");
            const QString expectedPath=expectedDirectory+QStringLiteral("/任意声明.declaration");
            manifest["target_type"]=target;manifest.remove("working_directory");
            t=tool();t.targetType=target;t.sshHost=target=="ssh"?"fixture-host":"";t.wslDistribution=target=="wsl"?"Fixture Linux":"";t.workingDirectory=QStringLiteral("旧目录不得读取");
            int prepares=0,reads=0;
            auto remotePreparer=[&](QObject *context,const AppDatabase::AutomationTool &request,ManifestTarget::Callback callback){
                ++prepares;QCOMPARE(request.registrationPath,QStringLiteral("~/中文 配置/任意声明.declaration"));QVERIFY(request.workingDirectory.isEmpty());
                QCOMPARE(target=="wsl"?request.wslUser:request.sshUser,QString());
                const QJsonObject prepared{{"path",expectedPath},{"directory",expectedDirectory},{"user",expectedUser}};
                QCOMPARE(prepared.keys(),(QStringList{"directory","path","user"}));
                QTimer::singleShot(0,context,[callback,prepared]{callback(true,prepared,{});});
            };
            auto remoteReader=[&](QObject *context,const AppDatabase::AutomationTool &request,const QString &path,OptionsSource::RawCallback callback){
                ++reads;QCOMPARE(path,expectedPath);QCOMPARE(request.registrationPath,expectedPath);QCOMPARE(request.workingDirectory,expectedDirectory);
                QCOMPARE(target=="wsl"?request.wslUser:request.sshUser,expectedUser);
                QTimer::singleShot(0,context,[callback,manifest]{callback(true,QJsonDocument(manifest).toJson(),{});});
            };
            DiscoveryDialog remote(t,nullptr,manifestParser(),remotePreparer,remoteReader);remote.show();assertNoLegacyDiscoveryControls(remote);
            remote.findChild<QLineEdit*>("directoryPath")->setText(QStringLiteral("~/中文 配置/任意声明.declaration"));remote.save->click();
            QTRY_COMPARE(remote.findChild<QTreeWidget*>("discoveredCommands")->topLevelItemCount(),1);
            QVERIFY(remote.result()!=int(QDialog::Accepted)); // Reading never auto-accepts the preview.
            remote.save->click();QCOMPARE(remote.result(),int(QDialog::Accepted));QCOMPARE(prepares,1);QCOMPARE(reads,1);
            QCOMPARE(remote.configuredTool().registrationPath,expectedPath);QCOMPARE(remote.configuredTool().workingDirectory,expectedDirectory);
            QCOMPARE(target=="wsl"?remote.configuredTool().wslUser:remote.configuredTool().sshUser,expectedUser);
            QCOMPARE(remote.selected().size(),1);QCOMPARE(remote.selected()[0].name,QStringLiteral("列表"));QCOMPARE(remote.selected()[0].arguments.last(),QString("$(not-run)"));
            QCOMPARE(remote.findChild<QTreeWidget*>("discoveredCommands")->editTriggers(),QAbstractItemView::NoEditTriggers);
        }

        t=tool();localPrepares=localReads=0;DiscoveryDialog broken(t,nullptr,manifestParser(),preparer,fileReader);broken.show();
        broken.findChild<QLineEdit*>("directoryPath")->setText(file);broken.findChild<QPushButton*>("readToolDirectory")->click();
        QTRY_COMPARE(broken.findChild<QTreeWidget*>("discoveredCommands")->topLevelItemCount(),1);QVERIFY(broken.save->isEnabled());
        QVERIFY(write(file,"{ invalid JSON"));broken.findChild<QPushButton*>("readToolDirectory")->click();
        QTRY_VERIFY(!broken.error->isHidden());QCOMPARE(broken.findChild<QTreeWidget*>("discoveredCommands")->topLevelItemCount(),0);
        QVERIFY(broken.selected().isEmpty());QVERIFY(!broken.save->isEnabled());QVERIFY(broken.error->text().contains(QStringLiteral("JSON")));
        broken.save->click();QVERIFY(broken.result()!=int(QDialog::Accepted));broken.reject();
    }
    void jsonRereadFailureDiscardsCache(){
        auto t=tool();t.workingDirectory.clear();const QString path=QCoreApplication::applicationDirPath()+QStringLiteral("/缓存 读取.declaration");int prepares=0,reads=0,parses=0;
        const QJsonObject manifest{{"schema","orchestrate-tool/v1"},{"id","reread-fixture"},{"name","Reread fixture"},{"target_type","windows-local"},{"commands",QJsonArray{QJsonObject{{"name","list"},{"executable","fixture"}}}}};
        auto preparer=[&](QObject *context,const AppDatabase::AutomationTool &request,ManifestTarget::Callback callback){++prepares;QCOMPARE(request.registrationPath,path);QTimer::singleShot(0,context,[callback,request]{callback(true,{{"path",request.registrationPath},{"directory",QCoreApplication::applicationDirPath()},{"user",QString()}},{});});};
        auto files=[&](QObject *context,const AppDatabase::AutomationTool &,const QString &actual,OptionsSource::RawCallback callback){++reads;QCOMPARE(actual,path);const bool ok=reads!=2;QTimer::singleShot(0,context,[callback,ok,manifest]{callback(ok,ok?QJsonDocument(manifest).toJson():QByteArray(),ok?QString():QStringLiteral("第二次声明读取失败"));});};
        auto parser=[&](const QByteArray &bytes,const QString &sourcePath,const AppDatabase::AutomationTool &source,AppDatabase::AutomationTool *parsedTool,QList<AppDatabase::ToolCommand> *commands,QString *error){++parses;return manifestParser()(bytes,sourcePath,source,parsedTool,commands,error);};
        DiscoveryDialog dialog(t,nullptr,parser,preparer,files);dialog.show();dialog.findChild<QLineEdit*>("directoryPath")->setText(path);
        auto *read=dialog.findChild<QPushButton*>("readToolDirectory");auto *list=dialog.findChild<QTreeWidget*>("discoveredCommands");
        read->click();QTRY_COMPARE(list->topLevelItemCount(),1);QCOMPARE(reads,1);QCOMPARE(parses,1);QVERIFY(dialog.save->isEnabled());
        read->click();QTRY_COMPARE(reads,2);QTRY_VERIFY(!dialog.error->isHidden());QCOMPARE(list->topLevelItemCount(),0);QVERIFY(dialog.selected().isEmpty());QCOMPARE(parses,1);QVERIFY(dialog.result()!=int(QDialog::Accepted));
        TestSupport::capture(dialog,"json-file-reread-error");dialog.save->click();QTRY_COMPARE(reads,3);
        QTRY_COMPARE(dialog.selected().size(),1);
        QVERIFY(dialog.result()!=int(QDialog::Accepted));
        dialog.save->click();QCOMPARE(dialog.result(),int(QDialog::Accepted));
        QCOMPARE(prepares,3);QCOMPARE(parses,2);QCOMPARE(list->topLevelItemCount(),1);QVERIFY(dialog.error->isHidden());
    }
    void automaticOptionFormats(){
        QJsonObject config{{"format","auto"},{"value_hint","instance_key"}};QList<CommandParameters::Option> options;QString error;
        QVERIFY2(OptionsSource::parse(R"({"data":{"items":[{"instance_key":"full-key-1","name":"First","status":"ready"}]}})",config,&options,&error),qPrintable(error));QCOMPARE(options[0].value,QString("full-key-1"));QCOMPARE(options[0].label,QString("First"));
        QVERIFY(OptionsSource::parse("id | name\na-1 | Alpha\nb-2 | Beta\n",config,&options,&error));QCOMPARE(options.size(),2);QCOMPARE(options[1].value,QString("b-2"));
        QVERIFY(OptionsSource::parse("Alice\nBob\n",config,&options,&error));QCOMPARE(options.size(),2);
        QVERIFY(OptionsSource::parse(QStringLiteral("还没有账号，请先导入。").toUtf8(),config,&options,&error));QVERIFY(options.isEmpty());
        QVERIFY(!OptionsSource::parse("Alpha | GPU | ready | full-key-1\n",config,&options,&error));QVERIFY(options.isEmpty());QVERIFY(error.contains(QStringLiteral("列名")));
        QVERIFY(!OptionsSource::parse(R"({"a":[1],"b":[2]})",config,&options,&error));
        QVERIFY(!OptionsSource::parse("id | name\na... | Alpha\n",config,&options,&error));QVERIFY(options.isEmpty());
        QVERIFY(!OptionsSource::parse("id | name\na | Alpha\nb\n",config,&options,&error));QVERIFY(options.isEmpty());
        QVERIFY(!OptionsSource::parse("Warning: stale credentials\nAlice\n",config,&options,&error));
    }
    void chooseOutputColumnsOnce(){
        const QString path=QCoreApplication::applicationDirPath()+"/output-columns.txt";const auto bytes=QByteArray("Alpha | GPU | stopped | full-key-1\nBeta | CPU | running | full-key-2\n");QVERIFY(write(path,bytes));
        QJsonObject source{{"kind","file"},{"path",path},{"format","auto"}};bool handled=false;
        QTimer poll;connect(&poll,&QTimer::timeout,this,[&]{auto *dialog=QApplication::activeModalWidget();if(!dialog||handled)return;
            auto *test=dialog->findChild<QPushButton*>("testOptionsSource");auto *actual=dialog->findChild<QComboBox*>("sourceActualColumn");
            if(actual->count()==0){if(test->isEnabled())test->click();return;}
            handled=true;QCOMPARE(actual->count(),4);QCOMPARE(actual->currentIndex(),-1);TestSupport::capture(*dialog, "options-column-mapping");actual->setCurrentIndex(3);dialog->findChild<QPushButton*>("saveConfiguration")->click();
        });poll.start(20);QVERIFY(ToolEditor::editSource(&source,tool(),nullptr));poll.stop();QVERIFY(handled);QCOMPARE(source["value_column"].toInt(),4);QCOMPARE(source["label_column"].toInt(),1);
        QList<CommandParameters::Option> options;QString error;QVERIFY(OptionsSource::parse(bytes,source,&options,&error));QCOMPARE(options[0].value,QString("full-key-1"));QCOMPARE(options[0].label,QString("Alpha"));
    }
    void discoveredDropdownDependencies(){
        auto c=echo();c.name=QStringLiteral("通用工具 · 选择项目和区域");c.parameters={QJsonObject{{"key","project"},{"label",QStringLiteral("项目")},{"type","choice"},{"required",true},{"options_source",QJsonObject{{"kind","command"},{"format","auto"},{"executable","fixture"},{"arguments",QJsonArray{"projects"}}}}},QJsonObject{{"key","region"},{"label",QStringLiteral("区域")},{"type","choice"},{"required",true},{"options_source",QJsonObject{{"kind","command"},{"format","auto"},{"executable","fixture"},{"arguments",QJsonArray{"regions","--project","{project}"}}}}}};
        int regionReads=0,edits=0;QString editedKey;
        CommandForm form(c,{},nullptr,true,[&](QObject *context,const QJsonObject &source,const QHash<QString,QString> &values,CommandForm::OptionsCallback callback){
            const bool dependent=CommandParameters::sourceDependencies(source).contains("project");if(dependent){++regionReads;QVERIFY(!values.value("project").isEmpty());}
            QList<CommandParameters::Option> rows=dependent?QList<CommandParameters::Option>{{values.value("project")+"-region",QStringLiteral("区域 1"),{}}}:QList<CommandParameters::Option>{{"alpha",QStringLiteral("项目 A"),{}},{"beta",QStringLiteral("项目 B"),{}}};QTimer::singleShot(0,context,[callback,rows]{callback(true,rows,{});});
        },[&](const QString &key,QJsonObject *source,const QHash<QString,QString> &,QWidget *){editedKey=key;++edits;(*source)["format"]="json";return true;});
        form.show();auto *project=form.findChild<QComboBox*>("parameter_project");auto *region=form.findChild<QComboBox*>("parameter_region");QTRY_COMPARE(project->count(),2);QCOMPARE(regionReads,0);project->setCurrentIndex(0);QTRY_COMPARE(region->count(),1);region->setCurrentIndex(0);QCOMPARE(form.values()["region"],QString("alpha-region"));
        TestSupport::capture(form, "discovered-dropdowns");project->setCurrentIndex(1);QTRY_COMPARE(region->count(),1);QCOMPARE(region->currentIndex(),-1);region->setCurrentIndex(0);QCOMPARE(form.values()["region"],QString("beta-region"));
        form.findChild<QPushButton*>("configure_options_region")->click();QCOMPARE(edits,1);QCOMPARE(editedKey,QString("region"));QTRY_VERIFY(regionReads>=3);form.reject();
    }
    void commandArgumentsExpandOptionalAndExclusiveParameters(){
        const QJsonObject account{{"key","account"},{"label",QStringLiteral("账号")},{"type","string"},{"required",true},{"flag","--account"},{"omit_empty",false}};
        const QJsonObject minutes{{"key","minutes"},{"label",QStringLiteral("分钟")},{"type","number"},{"required",false},{"default",20},{"flag","--minutes"},{"omit_empty",true}};
        const QJsonObject clipboard{{"key","clipboard"},{"label",QStringLiteral("剪贴板")},{"type","boolean"},{"required",false},{"true_value","--clipboard"},{"false_value",""},{"flag","--clipboard"},{"omit_empty",true},{"exclusive_group","input"},{"exclusive_required",true}};
        const QJsonObject file{{"key","file"},{"label",QStringLiteral("文件")},{"type","file"},{"required",false},{"flag","--file"},{"omit_empty",true},{"exclusive_group","input"},{"exclusive_required",true}};
        const QJsonArray parameters{account,minutes,clipboard,file};
        const QStringList arguments{"run","--account","{account}","--minutes","{minutes}","{clipboard}","--file","{file}"};
        QString error;QVERIFY2(CommandParameters::validate("run",parameters,arguments,&error),qPrintable(error));
        QCOMPARE(CommandArguments::expand(arguments,{{"account","A"},{"minutes",""},{"clipboard","--clipboard"},{"file",""}},parameters),(QStringList{"run","--account","A","--clipboard"}));
        QCOMPARE(CommandArguments::expand(arguments,{{"account","Account A"},{"minutes","20"},{"clipboard",""},{"file",QStringLiteral("中文 文件.txt")}},parameters),(QStringList{"run","--account","Account A","--minutes","20","--file",QStringLiteral("中文 文件.txt")}));
        QStringList pasted;QVERIFY2(CommandLine::split("python -m package start --account \"Account A\" --minutes 20 --file '中文 文件.txt'",&pasted,&error),qPrintable(error));
        QCOMPARE(pasted,(QStringList{"python","-m","package","start","--account","Account A","--minutes","20","--file",QStringLiteral("中文 文件.txt")}));
        QVERIFY(!CommandLine::split("python -m package start | other",&pasted,&error));
    }
    void jsonManifestPreservesInterpreterParametersAndQueries(){
        QTemporaryDir dir(QDir::tempPath()+QStringLiteral("/Orchestrate JSON 参数 中文-XXXXXX"));QVERIFY(dir.isValid());
        const QString interpreter=QDir::cleanPath(dir.filePath(".venv/Scripts/python.exe"));
        const QJsonObject account{{"key","account"},{"label",QStringLiteral("账号")},{"type","choice"},{"required",true},{"flag","--account"},{"omit_empty",false},{"options_source",QJsonObject{{"kind","command"},{"format","auto"},{"executable",interpreter},{"arguments",QJsonArray{"-m","fixture_jobs","accounts"}}}}};
        const QJsonObject resource{{"key","resource"},{"label",QStringLiteral("资源")},{"type","choice"},{"required",true},{"flag","--resource"},{"omit_empty",false},{"options_source",QJsonObject{{"kind","command"},{"format","auto"},{"executable",interpreter},{"arguments",QJsonArray{"-m","fixture_jobs","environments","--account","{account}"}}}}};
        const QJsonObject minutes{{"key","minutes"},{"label",QStringLiteral("分钟")},{"type","number"},{"required",false},{"default",20},{"flag","--minutes"},{"omit_empty",true}};
        const QJsonObject start{{"id","start"},{"name","start"},{"description",QStringLiteral("启动固定声明")},{"executable",interpreter},{"arguments",QJsonArray{"-m","fixture_jobs","start","--account","{account}","--resource","{resource}","--minutes","{minutes}",QStringLiteral("中文 ' 参数"),"$(not-run)"}},{"parameters",QJsonArray{account,resource,minutes}}};
        const QJsonObject menu{{"id","menu"},{"name","menu"},{"description",QStringLiteral("交互菜单")},{"executable",interpreter},{"arguments",QJsonArray{"-m","fixture_jobs","menu"}},{"interactive",true}};
        const QJsonObject manifest{{"schema","orchestrate-tool/v1"},{"id","json-parameter-fixture"},{"name","JSON parameter fixture"},{"target_type","windows-local"},{"working_directory","."},{"commands",QJsonArray{start,menu}}};
        const QString path=dir.filePath("orchestrate-tool.json");QVERIFY(write(path,QJsonDocument(manifest).toJson()));
        QVERIFY(write(dir.filePath("settings.json"),R"({"minutes":99,"secret":"not copied"})"));QVERIFY(write(dir.filePath("README.md"),"python -m unrelated --help\n"));
        ManifestParser::Manifest parsed;QString error;QVERIFY2(ManifestParser::parse(QJsonDocument(manifest).toJson(),path,{},&parsed,&error),qPrintable(error));
        QCOMPARE(parsed.tool.workingDirectory,QDir::cleanPath(dir.path()));QCOMPARE(parsed.commands.size(),2);QCOMPARE(parsed.commands[0].executable,interpreter);
        QCOMPARE(parsed.commands[0].arguments.mid(0,3),(QStringList{"-m","fixture_jobs","start"}));QCOMPARE(parsed.commands[0].arguments.at(parsed.commands[0].arguments.size()-2),QStringLiteral("中文 ' 参数"));QCOMPARE(parsed.commands[0].arguments.last(),QString("$(not-run)"));
        QHash<QString,QJsonObject> fields;for(const auto &value:parsed.commands[0].parameters)fields[value.toObject()["key"].toString()]=value.toObject();
        QCOMPARE(fields.size(),3);QCOMPARE(fields["minutes"]["default"].toDouble(),20.);QVERIFY(fields["account"]["required"].toBool());QVERIFY(fields["resource"]["required"].toBool());
        QCOMPARE(fields["account"]["options_source"].toObject()["arguments"].toArray(),(QJsonArray{"-m","fixture_jobs","accounts"}));
        QCOMPARE(fields["resource"]["options_source"].toObject()["arguments"].toArray(),(QJsonArray{"-m","fixture_jobs","environments","--account","{account}"}));
        QCOMPARE(CommandParameters::sourceDependencies(fields["resource"]["options_source"].toObject()),(QStringList{"account"}));
        QVERIFY(parsed.commands[1].interactive);QCOMPARE(parsed.commands[1].arguments,(QStringList{"-m","fixture_jobs","menu"}));QVERIFY(parsed.commands[1].parameters.isEmpty());QVERIFY(!parsed.tool.environment.contains("secret"));
    }
    void commandLineRoundTrip(){
        const QStringList expected{"python", "", QStringLiteral("C:\\中文 路径\\"), "a\"b", "quoted\\\"value", "one\ttwo", "x'y"};
        QStringList actual;QString error;QVERIFY2(CommandLine::split(CommandLine::join(expected),&actual,&error),qPrintable(error));QCOMPARE(actual,expected);
    }
    void windowsTerminalKeepsLiteralArguments(){
        auto t=tool();auto c=echo();const QStringList payload{"",QStringLiteral("中文路径 C:\\目录\\"),"a\"b","$(nothing); & | >","'quoted'","two words"};
        auto spec=CommandLaunch::build(t,c,c.arguments+payload);spec.environment={{"ORCHESTRATE_TEST_ENV","hello"}};
        const QString script=CommandLaunch::terminalScript(spec);QByteArray bytes;for(auto character:script){bytes+=char(character.unicode()&255);bytes+=char(character.unicode()>>8);}
        QProcess ps;ps.start("powershell.exe",{"-NoProfile","-EncodedCommand",QString::fromLatin1(bytes.toBase64())});QVERIFY(ps.waitForFinished(15000));
        const auto output=ps.readAllStandardOutput();QVERIFY2(output.contains("Exit code: 0"),output.constData());
        QCOMPARE(QJsonDocument::fromJson(output.split('\n').first()).array(),QJsonArray::fromStringList(payload));
        QCOMPARE(ps.exitCode(),0);
    }
    void portableLibraryRelocationPreservesCustomization(){
        const QString directory=QCoreApplication::applicationDirPath()+"/tools/synthetic";QDir().mkpath(directory);
        const QString manifestPath=directory+"/orchestrate-tool.json";
        const QString packagePath=directory+"/package.json";
        QJsonObject pkg{{"schemaVersion",1},{"id","synthetic"},{"version","1.0.0"},{"summary","Fixture"},
            {"author","Test"},{"manifest","orchestrate-tool.json"}};
        QJsonObject manifest{{"schema","orchestrate-tool/v1"},{"id","synthetic"},{"name","Library fixture"},{"target_type","windows-local"},
            {"commands",QJsonArray{QJsonObject{{"id","default"},{"name","default"},{"executable","fixture.exe"}}}}};
        QVERIFY(write(packagePath,QJsonDocument(pkg).toJson()));
        QVERIFY(write(manifestPath,QJsonDocument(manifest).toJson()));
        auto cleanupDir=qScopeGuard([directory]{QDir(directory).removeRecursively();});
        // Unregistered folders in tools/ must NOT be auto-imported at startup.
        AutomationPage initialPage(&database_);
        QVERIFY(database_.automationTools().isEmpty());

        ManifestParser::Manifest parsed;QString error;
        QVERIFY2(initialPage.parseManifest(QJsonDocument(manifest).toJson(),manifestPath,{},&parsed,&error),qPrintable(error));
        int toolId=0;QVERIFY2(ManifestParser::save(database_,0,parsed,&toolId,&error),qPrintable(error));
        auto cleanupTool=qScopeGuard([this,toolId]{database_.deleteAutomationTool(toolId);});
        AppDatabase::AutomationTool t;QVERIFY(initialPage.findTool(toolId,&t));
        auto commands=database_.toolCommands(t.id);QCOMPARE(commands.size(),1);commands[0].name="my command";commands[0].enabled=false;
        commands[0].executable=directory+"/bin/便携 工具.exe";commands[0].arguments={directory+"/配置 文件.json","--literal","$(not-run)"};
        QVERIFY(initialPage.saveUserCommands(t.id,commands));auto customized=database_.toolCommands(t.id);const int rowId=customized[0].id;const QString stableKey=customized[0].stableKey;
        QVERIFY(!stableKey.isEmpty());QVERIFY(database_.setCommandNotificationPreference({ToolIdentity::fromTool(t),stableKey},true));
        AppDatabase::AutomationTool oldPortable;QVERIFY(initialPage.findTool(t.id,&oldPortable));auto oldCommands=database_.toolCommands(t.id);
        const QString oldDirectory=QCoreApplication::applicationDirPath()+QStringLiteral("/旧 便携/tools/synthetic");
        oldPortable.registrationPath=oldDirectory+"/orchestrate-tool.json";oldPortable.workingDirectory=oldDirectory;oldPortable.statePath=oldDirectory+"/state.json";oldPortable.customized=true;
        oldCommands[0].executable=oldDirectory+"/bin/便携 工具.exe";oldCommands[0].arguments={oldDirectory+"/配置 文件.json","--literal","$(not-run)"};
        QVERIFY(database_.saveAutomationTool(oldPortable,oldCommands,nullptr,&error));
        initialPage.service_->relocatePortableTools();AppDatabase::AutomationTool savedTool;QVERIFY(initialPage.findTool(t.id,&savedTool));auto saved=database_.toolCommands(t.id);
        QCOMPARE(saved.size(),1);QCOMPARE(saved[0].name,QString("my command"));QVERIFY(!saved[0].enabled);QCOMPARE(saved[0].id,rowId);QCOMPARE(saved[0].stableKey,stableKey);
        QCOMPARE(savedTool.registrationPath,manifestPath);QCOMPARE(savedTool.workingDirectory,directory);QCOMPARE(savedTool.statePath,directory+"/state.json");
        QCOMPARE(saved[0].executable,directory+"/bin/便携 工具.exe");QCOMPARE(saved[0].arguments,(QStringList{directory+"/配置 文件.json","--literal","$(not-run)"}));
        bool reminder=false;QVERIFY(database_.commandNotificationPreference({ToolIdentity::fromTool(savedTool),stableKey},&reminder));QVERIFY(reminder);QVERIFY(saved[0].notificationEnabled);
        QTimer::singleShot(0,&initialPage,[&]{auto *preview=initialPage.findChild<QDialog*>("manifestUpdatePreview");QVERIFY(preview);TestSupport::capture(*preview,"replacement-preview");preview->reject();});
        QVERIFY(!initialPage.confirmManifestUpdate(savedTool,parsed));auto afterCancel=database_.toolCommands(t.id);AppDatabase::AutomationTool cancelledTool;QVERIFY(initialPage.findTool(t.id,&cancelledTool));
        QCOMPARE(afterCancel[0].name,QString("my command"));QVERIFY(!afterCancel[0].enabled);QCOMPARE(afterCancel[0].id,rowId);QCOMPARE(afterCancel[0].stableKey,stableKey);
        QCOMPARE(cancelledTool.registrationPath,manifestPath);QCOMPARE(afterCancel[0].executable,saved[0].executable);reminder=false;QVERIFY(database_.commandNotificationPreference({ToolIdentity::fromTool(cancelledTool),stableKey},&reminder));QVERIFY(reminder);
    }
    void cancelledEditorsPreserveConfiguration(){
        auto t=tool(QStringLiteral("文件转换工具"));
        QJsonObject source{{"kind","command"},{"executable","python"},{"arguments",QJsonArray{"-m","example","instances","--account","{account}"}},{"format","json"},{"items_path","items"},{"value_key","id"},{"label_key","name"}};
        const auto originalSource=source;
        QTimer::singleShot(30,this,[&]{
            auto *dialog=QApplication::activeModalWidget();QVERIFY(dialog);
            auto *command=dialog->findChild<QLineEdit*>("sourceCommand");QVERIFY(command);command->setText("discarded-query --flag");
            TestSupport::capture(*dialog,"options-source-editor");qobject_cast<QDialog*>(dialog)->reject();
        });
        QVERIFY(!ToolEditor::editSource(&source,t,nullptr));QCOMPARE(source,originalSource);

        QTemporaryDir dir(QDir::tempPath()+QStringLiteral("/Orchestrate 取消 声明-XXXXXX"));QVERIFY(dir.isValid());const QString path=dir.filePath(QStringLiteral("取消 声明.declaration"));
        const QJsonObject manifest{{"schema","orchestrate-tool/v1"},{"id","cancelled-json-fixture"},{"name","Cancelled JSON"},{"target_type","windows-local"},{"commands",QJsonArray{QJsonObject{{"name","list"},{"executable","fixture"}}}}};
        QVERIFY(write(path,QJsonDocument(manifest).toJson()));AutomationPage page(&database_);const int before=page.database_->automationTools().size();
        bool cancelled=false;int attempts=0;QTimer timer;connect(&timer,&QTimer::timeout,this,[&]{
            auto *dialog=page.findChild<QDialog*>("toolDiscoveryDialog");if(!dialog){if(++attempts>=200)QFAIL("路径取消对话框未出现");return;}
            timer.stop();dialog->findChild<QLineEdit*>("directoryPath")->setText(path);dialog->reject();cancelled=true;
        });timer.start(5);page.discoverCommands();timer.stop();QVERIFY(cancelled);QCOMPARE(database_.automationTools().size(),before);
        cancelled=false;attempts=0;bool reading=false;connect(&timer,&QTimer::timeout,this,[&]{
            auto *dialog=page.findChild<QDialog*>("toolDiscoveryDialog");
            if(!dialog){if(++attempts>=600)QFAIL("预览取消对话框未出现");return;}
            if(!reading){reading=true;if(auto *tabs=dialog->findChild<QTabBar*>("discoveryModeTabs"))tabs->setCurrentIndex(1);dialog->findChild<QLineEdit*>("directoryPath")->setText(path);dialog->findChild<QPushButton*>("readToolDirectory")->click();return;}
            auto *list=dialog->findChild<QTreeWidget*>("discoveredCommands");
            if(list->topLevelItemCount()==1&&dialog->findChild<QLabel*>("discoveryRecommendation")->text().contains(QStringLiteral("已读取 1"))){timer.stop();TestSupport::capture(*dialog,"manifest-preview-cancel");dialog->reject();cancelled=true;return;}
            if(++attempts>=600){timer.stop();dialog->reject();QFAIL("有效声明预览未在有界时间内出现");}
        });timer.start(5);page.discoverCommands();timer.stop();QVERIFY(cancelled);QCOMPARE(database_.automationTools().size(),before);
        for(const auto &candidate:database_.automationTools())QVERIFY(candidate.externalId!="cancelled-json-fixture");

        int prepares=0,reads=0;auto existing=tool("legacy-no-declaration");existing.id=12345;existing.registrationPath.clear();existing.workingDirectory=dir.path();
        auto preparer=[&](QObject *,const AppDatabase::AutomationTool &,ManifestTarget::Callback){++prepares;};
        auto reader=[&](QObject *,const AppDatabase::AutomationTool &,const QString &,OptionsSource::RawCallback){++reads;};
        DiscoveryDialog oldTool(existing,nullptr,manifestParser(),preparer,reader);oldTool.show();QTest::qWait(30);
        QCOMPARE(prepares,0);QCOMPARE(reads,0);QVERIFY(oldTool.findChild<QLineEdit*>("directoryPath")->text().isEmpty());QVERIFY(oldTool.selected().isEmpty());oldTool.reject();
    }
    void manifestTargetProtocolAndLaunch(){
        const auto encode=[](const QString &path,const QString &directory,const QString &user){
            QByteArray wire;const auto field=[&](const QByteArray &value){wire+=value;wire+='\0';};
            field("orchestrate-manifest-target-v1");field("P");field(path.toUtf8());field("D");field(directory.toUtf8());field("U");field(user.toUtf8());return wire;
        };
        const QString directory=QStringLiteral("/srv/中文 目录/tool's $(literal)");const QString path=directory+QStringLiteral("/任意声明.declaration");
        const QByteArray wire=encode(path,directory,"alice");QJsonObject target;QString error;QVERIFY2(ManifestTarget::decode(wire,&target,&error),qPrintable(error));
        QCOMPARE(target.size(),3);QCOMPARE(target["path"].toString(),path);QCOMPARE(target["directory"].toString(),directory);QCOMPARE(target["user"].toString(),QString("alice"));
        const auto rejects=[&](const QByteArray &bytes){QJsonObject candidate=target;QString failure;QVERIFY(!ManifestTarget::decode(bytes,&candidate,&failure));QVERIFY(candidate.isEmpty());QVERIFY(!failure.isEmpty());};
        rejects(wire.left(wire.size()-1));rejects(wire+QByteArray("X\0extra\0"));rejects(encode(path,directory,"bad user"));rejects(encode("relative.declaration",".","alice"));rejects(encode("/srv/../etc/declaration","/srv/../etc","alice"));

        const QString script=ManifestTarget::script();QVERIFY(script.contains("orchestrate-manifest-target-v1"));
        QVERIFY(!script.contains(QRegularExpression(QStringLiteral("\\b(ls|find|cat)\\b"))));QVERIFY(!script.contains("README",Qt::CaseInsensitive));QVERIFY(!script.contains("settings",Qt::CaseInsensitive));QVERIFY(!script.contains("--help"));
        auto t=tool();t.targetType="wsl";t.wslDistribution="Fixture Linux";t.wslUser="alice";t.registrationPath=path;t.workingDirectory="~/old directory $(not-run)";t.environment={{"SECRET","not-copied"}};
        const QStringList inner{"-c",script,"orchestrate-manifest-target",path};
        const auto wsl=ManifestTarget::launch(t);QCOMPARE(wsl.program,WslProcess::program());QCOMPARE(wsl.arguments,WslProcess::arguments(t.wslDistribution,t.wslUser,"sh",inner,"~"));
        QCOMPARE(wsl.arguments.last(),path);QVERIFY(wsl.arguments.contains("--exec"));QVERIFY(wsl.arguments.contains("alice"));QVERIFY(!wsl.arguments.join('\n').contains("SECRET"));
        t.targetType="ssh";t.wslDistribution.clear();t.wslUser.clear();t.sshHost="fixture-alias";t.sshUser="alice";
        const auto ssh=ManifestTarget::launch(t);QCOMPARE(ssh.program,QString("ssh"));QStringList words{"exec",CommandLaunch::posixQuote("sh")};for(const auto &argument:inner)words<<CommandLaunch::posixQuote(argument);
        const QString remote=words.join(' ');QCOMPARE(ssh.arguments,SshConnection::arguments(t.sshHost,t.sshUser,remote));QVERIFY(ssh.arguments.last().contains(CommandLaunch::posixQuote(path)));
        QVERIFY(!ssh.arguments.last().startsWith("cd "));QVERIFY(!ssh.arguments.last().contains("SECRET"));QVERIFY(!ssh.arguments.last().contains("old directory"));
    }
    void manifestEntryHasNoLegacyDiscoveryControlsOrProcesses(){
        QTemporaryDir dir(QDir::tempPath()+QStringLiteral("/Orchestrate 明确声明-XXXXXX"));QVERIFY(dir.isValid());const QString path=dir.filePath(QStringLiteral("唯一声明.declaration"));
        const QJsonObject manifest{{"schema","orchestrate-tool/v1"},{"id","explicit-only"},{"name","Explicit only"},{"target_type","windows-local"},{"commands",QJsonArray{QJsonObject{{"name","list"},{"executable","fixture"},{"arguments",QJsonArray{"list"}}}}}};
        QVERIFY(write(path,QJsonDocument(manifest).toJson()));QVERIFY(write(dir.filePath("options.json"),R"(["alpha","beta"])"));
        auto t=tool("explicit-only");t.workingDirectory=dir.path();t.registrationPath.clear();int prepares=0,fileReads=0;
        auto preparer=[&](QObject *context,const AppDatabase::AutomationTool &request,ManifestTarget::Callback callback){++prepares;QCOMPARE(request.registrationPath,path);QTimer::singleShot(0,context,[callback,request]{callback(true,{{"path",request.registrationPath},{"directory",QFileInfo(request.registrationPath).absolutePath()},{"user",QString()}},{});});};
        auto reader=[&](QObject *context,const AppDatabase::AutomationTool &,const QString &actual,OptionsSource::RawCallback callback){++fileReads;QCOMPARE(actual,path);QFile file(actual);QVERIFY(file.open(QIODevice::ReadOnly));const auto bytes=file.readAll();QTimer::singleShot(0,context,[callback,bytes]{callback(true,bytes,{});});};
        DiscoveryDialog dialog(t,nullptr,manifestParser(),preparer,reader);dialog.show();assertNoLegacyDiscoveryControls(dialog);QCoreApplication::processEvents();QCOMPARE(prepares,0);QCOMPARE(fileReads,0);
        auto *input=dialog.findChild<QLineEdit*>("directoryPath");
        auto *read=dialog.findChild<QPushButton*>("readToolDirectory");
        input->setText(dir.path());read->click();QVERIFY(!dialog.error->isHidden());
        QVERIFY(dialog.error->text().contains(QStringLiteral("JSON 声明文件")));
        QVERIFY(dialog.selected().isEmpty());QVERIFY(!dialog.save->isEnabled());
        QCOMPARE(prepares,0);QCOMPARE(fileReads,0);
        input->setText("python -m fixture_jobs --help");read->click();QVERIFY(!dialog.error->isHidden());
        QVERIFY(dialog.error->text().contains(QStringLiteral("启动入口")));
        QVERIFY(dialog.selected().isEmpty());QVERIFY(!dialog.save->isEnabled());
        QCOMPARE(prepares,0);QCOMPARE(fileReads,0);
        input->setText(path);QCOMPARE(prepares,0);QCOMPARE(fileReads,0);read->click();QTRY_COMPARE(dialog.selected().size(),1);
        QCOMPARE(prepares,1);QCOMPARE(fileReads,1);dialog.save->click();QCOMPARE(dialog.result(),int(QDialog::Accepted));QCOMPARE(prepares,1);QCOMPARE(fileReads,1);
        bool done=false,ok=false;QList<CommandParameters::Option> options;OptionsSource::read(this,t,{{"kind","file"},{"path","options.json"},{"format","json"}},{},[&](bool success,const auto &rows,const auto &){done=true;ok=success;options=rows;});
        QTRY_VERIFY(done);QVERIFY(ok);QCOMPARE(options.size(),2);QCOMPARE(prepares,1);QCOMPARE(fileReads,1);
    }
    void liveWslManifestPreparationAndExplicitRead(){
        const QString distribution=qEnvironmentVariable("ORCHESTRATE_TEST_WSL");if(distribution.isEmpty())QSKIP("Set ORCHESTRATE_TEST_WSL for isolated WSL manifest validation");
        QTemporaryDir fixture(QDir::tempPath()+QStringLiteral("/orchestrate 目录 ' $value-XXXXXX"));QVERIFY(fixture.isValid());
        const QString fileName=QStringLiteral("任意声明.declaration");
        const QJsonObject manifest{{"schema","orchestrate-tool/v1"},{"id","live-wsl-manifest"},{"name","Live WSL manifest"},{"target_type","wsl"},{"commands",QJsonArray{QJsonObject{{"id","list"},{"name","list"},{"description","List fixture items"},{"executable","fixture"},{"arguments",QJsonArray{"list",QStringLiteral("中文 ' 参数"),"$(not-run)"}}}}}};
        QVERIFY(write(fixture.filePath(fileName),QJsonDocument(manifest).toJson()));QVERIFY(write(fixture.filePath("settings.json"),R"({"minutes":20})"));QVERIFY(write(fixture.filePath("README.md"),"python -m worker --help\n"));
        QString path=QDir::fromNativeSeparators(fixture.filePath(fileName));path="/mnt/"+path.left(1).toLower()+path.mid(2);
        auto t=tool();t.targetType="wsl";t.wslDistribution=distribution;t.wslUser.clear();t.registrationPath=path;t.workingDirectory.clear();
        bool done=false,success=false;QJsonObject prepared;QString failure;
        ManifestTarget::prepare(this,t,[&](bool ok,const QJsonObject &value,const QString &error){done=true;success=ok;prepared=value;failure=error;});
        QTRY_VERIFY_WITH_TIMEOUT(done,35000);QVERIFY2(success,qPrintable(failure));QCOMPARE(prepared["path"].toString(),path);QVERIFY(!prepared["user"].toString().isEmpty());QCOMPARE(prepared.size(),3);
        t.registrationPath=prepared["path"].toString();t.workingDirectory=prepared["directory"].toString();t.wslUser=prepared["user"].toString();done=false;QByteArray bytes;
        OptionsSource::readRaw(this,t,{{"kind","file"},{"path",t.registrationPath}}, {},[&](bool ok,const QByteArray &data,const QString &error){done=true;success=ok;bytes=data;failure=error;});
        QTRY_VERIFY_WITH_TIMEOUT(done,35000);QVERIFY2(success,qPrintable(failure));ManifestParser::Manifest parsed;QVERIFY2(ManifestParser::parse(bytes,t.registrationPath,{},&parsed,&failure,distribution,t.wslUser),qPrintable(failure));
        QCOMPARE(parsed.commands.size(),1);QCOMPARE(parsed.commands[0].arguments.last(),QString("$(not-run)"));QCOMPARE(parsed.tool.wslUser,t.wslUser);QCOMPARE(parsed.tool.registrationPath,path);
        QVERIFY(!QFile::exists(fixture.filePath("help-invoked")));QVERIFY(!QFile::exists(fixture.filePath("directory-enumerated")));

        AppDatabase::ToolCommand background;background.name="Environment probe";
        background.executable="sh";background.background=true;background.stableKey="id:list";
        background.arguments={"-c","printf '%s\\n%s\\n%s\\n' \"$ORCHESTRATE_RUN_ID\" \"$ORCHESTRATE_COMMAND_ID\" \"$FIXTURE_VALUE\""};
        t.environment={{"ORCHESTRATE_RUN_ID","declaration-cannot-win"},
            {"ORCHESTRATE_COMMAND_ID","declaration-cannot-win"},{"FIXTURE_VALUE","preserved"}};
        const CommandLaunch::RunIdentity identity{QStringLiteral("wsl-live-run"),background.stableKey};
        const auto launch=CommandLaunch::build(t,background,background.arguments,&identity);
        auto *process=new QProcess;CommandLaunch::configure(process,launch);
        bool environmentDone=false,environmentSuccess=false;QByteArray environmentOutput;QString environmentError;
        ProcessCapture::capture(this,process,[&](bool ok,const QByteArray &bytes,const QString &error){
            environmentDone=true;environmentSuccess=ok;environmentOutput=bytes;environmentError=error;
        },QStringLiteral("WSL 后台身份"),35000);
        QTRY_VERIFY_WITH_TIMEOUT(environmentDone,35000);QVERIFY2(environmentSuccess,qPrintable(environmentError));
        const auto lines=QString::fromUtf8(environmentOutput).replace("\r\n","\n").trimmed().split('\n');
        QCOMPARE(lines,(QStringList{"wsl-live-run","id:list","preserved"}));
    }
    void backgroundIdentityOverridesEnvironmentAcrossTargets(){
        AppDatabase::ToolCommand command;
        command.declarationId="deploy";command.stableKey="id:deploy";command.name="Deploy";
        command.executable="sh";command.arguments={"-c","printf ready"};command.background=true;
        const CommandLaunch::RunIdentity identity{QStringLiteral("runtime-run"),QStringLiteral("id:deploy")};
        auto local=tool("identity-fixture");
        local.environment={{"ORCHESTRATE_RUN_ID","declared-run"},
            {"ORCHESTRATE_COMMAND_ID","declared-command"},{"FIXTURE_VALUE","preserved"}};

        const auto windows=CommandLaunch::build(local,command,command.arguments,&identity);
        QProcess process;CommandLaunch::configure(&process,windows);
        const auto environment=process.processEnvironment();
        QCOMPARE(environment.value("ORCHESTRATE_RUN_ID"),QString("runtime-run"));
        QCOMPARE(environment.value("ORCHESTRATE_COMMAND_ID"),QString("id:deploy"));
        QCOMPARE(environment.value("FIXTURE_VALUE"),QString("preserved"));
        QCOMPARE(local.environment["ORCHESTRATE_RUN_ID"].toString(),QString("declared-run"));

        auto clean=local;clean.environment={{"FIXTURE_VALUE","preserved"}};
        auto ordinary=command;ordinary.background=false;
        const auto ordinarySpec=CommandLaunch::build(clean,ordinary,ordinary.arguments,&identity);
        QVERIFY(!ordinarySpec.environment.contains("ORCHESTRATE_RUN_ID"));
        QVERIFY(!ordinarySpec.environment.contains("ORCHESTRATE_COMMAND_ID"));
        ordinary.interactive=true;
        const auto terminalSpec=CommandLaunch::build(clean,ordinary,ordinary.arguments,&identity);
        QVERIFY(!terminalSpec.environment.contains("ORCHESTRATE_RUN_ID"));
        QVERIFY(!terminalSpec.environment.contains("ORCHESTRATE_COMMAND_ID"));
        AppDatabase::ToolCommand dynamicQuery;dynamicQuery.executable="query";
        const auto dynamicSpec=CommandLaunch::build(clean,dynamicQuery,{});
        QVERIFY(!dynamicSpec.environment.contains("ORCHESTRATE_RUN_ID"));
        QVERIFY(!dynamicSpec.environment.contains("ORCHESTRATE_COMMAND_ID"));

        auto wslTool=local;wslTool.targetType="wsl";wslTool.wslDistribution="Fixture Linux";
        wslTool.wslUser="alice";wslTool.workingDirectory="/srv/fixture";
        const auto wsl=CommandLaunch::build(wslTool,command,command.arguments,&identity);
        const int execute=wsl.arguments.indexOf("--exec");QVERIFY(execute>=0);
        QCOMPARE(wsl.arguments.value(execute+1),QString("env"));
        QCOMPARE(wsl.arguments.value(execute+2),QString("--"));
        QCOMPARE(wsl.arguments.count("ORCHESTRATE_RUN_ID=runtime-run"),1);
        QCOMPARE(wsl.arguments.count("ORCHESTRATE_COMMAND_ID=id:deploy"),1);
        QVERIFY(!wsl.arguments.contains("ORCHESTRATE_RUN_ID=declared-run"));
        QVERIFY(wsl.arguments.contains("FIXTURE_VALUE=preserved"));

        auto sshTool=local;sshTool.targetType="ssh";sshTool.sshHost="fixture-host";
        sshTool.sshUser="alice";sshTool.workingDirectory="/srv/fixture";
        const auto ssh=CommandLaunch::build(sshTool,command,command.arguments,&identity);
        const QString remote=ssh.arguments.last();QVERIFY(remote.contains("exec env -- "));
        QVERIFY(remote.contains(CommandLaunch::posixQuote("ORCHESTRATE_RUN_ID=runtime-run")));
        QVERIFY(remote.contains(CommandLaunch::posixQuote("ORCHESTRATE_COMMAND_ID=id:deploy")));
        QVERIFY(remote.contains(CommandLaunch::posixQuote("FIXTURE_VALUE=preserved")));
        QVERIFY(!remote.contains("declared-run"));QVERIFY(!remote.contains("declared-command"));
    }
    void manifestCommandsUseSingleLineRowsAndCompleteToolTips(){
        AppDatabase::ToolCommand full;full.declarationId="full";full.name=QStringLiteral("<部署 & 配置> 超长命令名称 ")+QStringLiteral("生产环境").repeated(12);full.description=QStringLiteral("<账号> & 实例：保留原文\n用于核对完整用途与 HTML 特殊字符。");
        full.executable="fixture-private.exe";full.arguments={"deploy","--account","{account}","runtime-账号-值","$(not-run)"};
        full.parameters={QJsonObject{{"key","account"},{"label",QStringLiteral("账号 <A&B>")},{"type","choice"},{"required",true},{"description",QStringLiteral("选择 <主账号> & 环境")},{"default","声明默认值不应显示"}}};full.highRisk=true;full.interactive=true;full.selfPopup=true;
        AppDatabase::ToolCommand background;background.declarationId="background";background.name=QStringLiteral("后台停用命令");background.executable="background-private.exe";background.background=true;background.backgroundTimeoutSeconds=45;background.enabled=false;
        AppDatabase::ToolCommand empty;empty.declarationId="empty";empty.name=QStringLiteral("空字段命令");empty.executable="empty-private.exe";
        ManifestParser::Manifest manifest;manifest.tool=tool("presentation-fixture");manifest.commands={full,background,empty};int toolId=0;QString error;QVERIFY2(ManifestParser::save(database_,0,manifest,&toolId,&error),qPrintable(error));auto cleanup=qScopeGuard([this,toolId]{database_.deleteAutomationTool(toolId);});
        AutomationPage page(&database_);page.resize(1180,760);page.show();page.loadAll(toolId);const auto restoreTheme=qScopeGuard([]{UiTheme::apply(*qApp,"mist","standard");});
        QList<int> standardHeights;
        const auto verifyRows=[&](QList<int> *heights){
            QCoreApplication::processEvents();page.updateCommandRowMetrics();QCoreApplication::processEvents();const auto saved=database_.toolCommands(toolId);QCOMPARE(page.commandList_->count(),saved.size());int previousBottom=-1,totalHeight=0;
            if(heights)heights->clear();
            for(int i=0;i<page.commandList_->count();++i){
                auto *item=page.commandList_->item(i);auto *row=page.commandList_->itemWidget(item);QVERIFY(row);auto *layout=qobject_cast<QHBoxLayout*>(row->layout());QVERIFY(layout);QCOMPARE(layout->count(),2);
                auto *icon=layout->itemAt(0)->widget();auto *name=qobject_cast<QLabel*>(layout->itemAt(1)->widget());QVERIFY(icon);QVERIFY(name);QCOMPARE(name->objectName(),QString("commandName"));QCOMPARE(icon->size(),QSize(22,22));
                QCOMPARE(row->findChildren<QLabel*>().size(),1);for(const char *objectName:{"muted","tag","tagDanger","tagMuted"})QVERIFY(!row->findChild<QWidget*>(objectName));
                QVERIFY(!name->wordWrap());QVERIFY(!name->text().contains('\n'));QCOMPARE(name->accessibleName(),saved[i].name);QCOMPARE(item->toolTip(),CommandPresentation::toolTip(saved[i]));
                const QRect rect=page.commandList_->visualItemRect(item);QVERIFY(rect.height()>0);QVERIFY(rect.top()>previousBottom);previousBottom=rect.bottom();QCOMPARE(item->sizeHint().height(),row->sizeHint().height());totalHeight+=page.commandList_->sizeHintForRow(i)+2*page.commandList_->spacing();if(heights)heights->append(rect.height());
            }
            QCOMPARE(page.commandList_->height(),totalHeight+2*page.commandList_->frameWidth());
        };
        UiTheme::apply(*qApp,"mist","standard");verifyRows(&standardHeights);
        const auto saved=database_.toolCommands(toolId);const QString fullTip=page.commandList_->item(0)->toolTip();
        QVERIFY(fullTip.contains(saved[0].name.toHtmlEscaped()));QVERIFY(fullTip.contains(QStringLiteral("&lt;账号&gt; &amp; 实例：保留原文<br>")));QVERIFY(!fullTip.contains(QStringLiteral("<账号>")));
        QVERIFY(fullTip.contains(QStringLiteral("账号 &lt;A&amp;B&gt;（选项，必填）：选择 &lt;主账号&gt; &amp; 环境")));
        QVERIFY(fullTip.contains(QStringLiteral("高风险命令")));QVERIFY(fullTip.contains(QStringLiteral("外部终端")));QVERIFY(fullTip.contains(QStringLiteral("自带弹窗提醒")));
        QVERIFY(!fullTip.contains("fixture-private.exe"));QVERIFY(!fullTip.contains("runtime-账号-值"));QVERIFY(!fullTip.contains("声明默认值不应显示"));QVERIFY(!fullTip.contains(CommandLine::join(QStringList{saved[0].executable}+saved[0].arguments)));
        const QString backgroundTip=page.commandList_->item(1)->toolTip();QVERIFY(backgroundTip.contains(QStringLiteral("后台运行（超时时间：45 秒）")));QVERIFY(backgroundTip.contains(QStringLiteral("已停用")));QVERIFY(!backgroundTip.contains(QStringLiteral("<b>参数</b>")));
        QCOMPARE(page.commandList_->item(2)->toolTip(),QStringLiteral("<qt><b>空字段命令</b></qt>"));
        auto *disabledRow=page.commandList_->itemWidget(page.commandList_->item(1));auto *disabledName=disabledRow->findChild<QLabel*>("commandName");QVERIFY(!disabledRow->isEnabled());QVERIFY(!disabledName->isEnabled());
        QVERIFY(page.commandList_->item(1)->flags()&Qt::ItemIsEnabled);QVERIFY(page.commandList_->item(1)->flags()&Qt::ItemIsSelectable);QCOMPARE(page.commandList_->itemAt(page.commandList_->visualItemRect(page.commandList_->item(1)).center()),page.commandList_->item(1));
        TestSupport::capture(page,"command-single-line-standard");UiTheme::apply(*qApp,"mist","compact");page.resize(900,600);QList<int> compactHeights;verifyRows(&compactHeights);QCOMPARE(compactHeights.size(),standardHeights.size());
        for(int i=0;i<compactHeights.size();++i)QVERIFY(compactHeights[i]<=standardHeights[i]);
        TestSupport::capture(page,"command-single-line-compact");
        const QPalette applicationPalette=qApp->palette();
        QCOMPARE(disabledName->palette().color(QPalette::Disabled,QPalette::WindowText),applicationPalette.color(QPalette::Disabled,QPalette::WindowText));
        QCOMPARE(disabledRow->palette().color(QPalette::Disabled,QPalette::WindowText),applicationPalette.color(QPalette::Disabled,QPalette::WindowText));
        QCOMPARE(page.commandList_->itemWidget(page.commandList_->item(0))->palette().color(QPalette::Normal,QPalette::WindowText),applicationPalette.color(QPalette::Normal,QPalette::WindowText));
    }
    void repeatManifestPreservesIdentityGroupAndPreferences(){
        int groupId=0;QString error;QVERIFY(database_.addToolGroup(QStringLiteral("重复声明分组"),&groupId,&error));
        ManifestParser::Manifest manifest;manifest.tool=tool("repeat-manifest");manifest.tool.name=QStringLiteral("首次声明");manifest.tool.groupId=groupId;manifest.tool.builtin=true;
        AppDatabase::ToolCommand menu;menu.declarationId="menu";menu.name=QStringLiteral("我的菜单");menu.executable="fixture.exe";menu.arguments={"menu",QStringLiteral("中文 ' 参数")};menu.interactive=true;
        AppDatabase::ToolCommand accounts;accounts.declarationId="accounts";accounts.name="accounts";accounts.executable="fixture.exe";accounts.arguments={"accounts"};manifest.commands={menu,accounts};
        int toolId=0;QVERIFY2(ManifestParser::save(database_,0,manifest,&toolId,&error),qPrintable(error));QVERIFY(toolId>0);auto cleanup=qScopeGuard([this,toolId,groupId]{database_.deleteAutomationTool(toolId);database_.deleteToolGroup(groupId);});
        AppDatabase::AutomationTool firstTool;for(const auto &candidate:database_.automationTools())if(candidate.id==toolId)firstTool=candidate;QCOMPARE(firstTool.groupId,groupId);QVERIFY(!firstTool.builtin);
        const auto first=database_.toolCommands(toolId);QCOMPARE(first.size(),2);QCOMPARE(first[0].declarationId,QString("menu"));QCOMPARE(first[0].stableKey,QString("id:menu"));const int menuRowId=first[0].id;
        QVERIFY(database_.setCommandNotificationPreference({ToolIdentity::fromTool(firstTool),first[0].stableKey},true));bool enabled=false;QVERIFY(database_.commandNotificationPreference({ToolIdentity::fromTool(firstTool),first[0].stableKey},&enabled));QVERIFY(enabled);
        manifest.tool.name=QStringLiteral("重复声明");manifest.tool.groupId=0;manifest.tool.builtin=false;
        AppDatabase::ToolCommand added;added.declarationId="added";added.name="added";added.executable="fixture.exe";added.arguments={"added"};added.notificationEnabled=true;manifest.commands.append(added);
        int repeatedId=0;QVERIFY2(ManifestParser::save(database_,0,manifest,&repeatedId,&error),qPrintable(error));QCOMPARE(repeatedId,toolId);
        int identities=0;AppDatabase::AutomationTool repeatedTool;for(const auto &candidate:database_.automationTools())if(ToolIdentity::fromTool(candidate)==ToolIdentity::fromTool(firstTool)){++identities;repeatedTool=candidate;}QCOMPARE(identities,1);QCOMPARE(repeatedTool.groupId,groupId);QVERIFY(!repeatedTool.builtin);
        const auto repeated=database_.toolCommands(toolId);QCOMPARE(repeated.size(),3);QCOMPARE(repeated[0].id,menuRowId);QCOMPARE(repeated[0].declarationId,QString("menu"));QCOMPARE(repeated[0].stableKey,first[0].stableKey);QVERIFY(repeated[0].notificationEnabled);
        enabled=false;QVERIFY(database_.commandNotificationPreference({ToolIdentity::fromTool(repeatedTool),repeated[0].stableKey},&enabled));QVERIFY(enabled);
        QCOMPARE(repeated[2].declarationId,QString("added"));QCOMPARE(repeated[2].stableKey,QString("id:added"));QVERIFY(repeated[2].id>0);QVERIFY(!repeated[2].notificationEnabled);
        enabled=true;QVERIFY(database_.commandNotificationPreference({ToolIdentity::fromTool(repeatedTool),repeated[2].stableKey},&enabled));QVERIFY(!enabled);
    }
    void commandContextMenuStoresReminderByStableKey(){
        AppDatabase::ToolCommand first;first.declarationId="same-a";first.name=QStringLiteral("同名命令");first.executable="fixture.exe";first.arguments={"first"};
        AppDatabase::ToolCommand second;second.declarationId="same-b";second.name=first.name;second.executable="fixture.exe";second.arguments={"second"};
        AppDatabase::ToolCommand popup;popup.declarationId="popup";popup.name=QStringLiteral("自带弹窗");popup.executable="fixture.exe";popup.selfPopup=true;
        ManifestParser::Manifest manifest;manifest.tool=tool("menu-preferences");manifest.commands={first,second,popup};int toolId=0;QString error;QVERIFY(ManifestParser::save(database_,0,manifest,&toolId,&error));auto cleanup=qScopeGuard([this,toolId]{database_.deleteAutomationTool(toolId);});
        auto page=std::make_unique<AutomationPage>(&database_);page->resize(1000,700);page->show();page->loadAll(toolId);
        auto commands=database_.toolCommands(toolId);QCOMPARE(commands.size(),3);QCOMPARE(commands[0].name,commands[1].name);QVERIFY(commands[0].stableKey!=commands[1].stableKey);QVERIFY(!commands[0].notificationEnabled);QVERIFY(!commands[1].notificationEnabled);QVERIFY(!commands[2].notificationEnabled);
        AppDatabase::AutomationTool storedTool;QVERIFY(page->findTool(toolId,&storedTool));
        const auto preference=[&](int index){bool value=false;QString failure;const auto current=database_.toolCommands(toolId);
            if(!database_.commandNotificationPreference({ToolIdentity::fromTool(storedTool),current[index].stableKey},&value,&failure)){QTest::qFail(qPrintable(failure),__FILE__,__LINE__);return false;}return value;};
        driveCommandMenu(*page,0,0,[&](QMenu *menu){const auto actions=menu->actions();QCOMPARE(actions.size(),2);QCOMPARE(actions[0]->text(),QStringLiteral("任务结束时提醒"));QVERIFY(actions[0]->isCheckable());QVERIFY(!actions[0]->isChecked());QCOMPARE(actions[1]->text(),QStringLiteral("停用命令"));QVERIFY(!menu->findChild<QAction*>("editCommand"));QVERIFY(!menu->findChild<QAction*>("deleteCommand"));});
        QVERIFY(preference(0));QVERIFY(!preference(1));QVERIFY(!preference(2));
        page=std::make_unique<AutomationPage>(&database_);page->resize(1000,700);page->show();page->loadAll(toolId);
        driveCommandMenu(*page,0,-1,[&](QMenu *menu){QVERIFY(menu->actions()[0]->isChecked());QCOMPARE(menu->actions().size(),2);});
        driveCommandMenu(*page,1,0,[&](QMenu *menu){QVERIFY(!menu->actions()[0]->isChecked());});QVERIFY(preference(0));QVERIFY(preference(1));QVERIFY(!preference(2));
        driveCommandMenu(*page,0,0,[&](QMenu *menu){QVERIFY(menu->actions()[0]->isChecked());});QVERIFY(!preference(0));QVERIFY(preference(1));QVERIFY(!preference(2));
        bool infoSeen=false;int infoAttempts=0;QTimer infoTimer;connect(&infoTimer,&QTimer::timeout,this,[&]{
            auto *box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());if(!box){if(++infoAttempts>=200){if(auto *modal=QApplication::activeModalWidget())modal->close();QFAIL("selfPopup 提示框未在有界时间内出现");}return;}
            infoTimer.stop();infoSeen=true;QCOMPARE(box->windowTitle(),QStringLiteral("任务结束时提醒"));QCOMPARE(box->text(),QStringLiteral("该命令已自带弹窗提醒"));box->accept();
        });infoTimer.start(5);
        driveCommandMenu(*page,2,0,[&](QMenu *menu){QVERIFY(menu->actions()[0]->isCheckable());QVERIFY(menu->actions()[0]->isEnabled());QVERIFY(!menu->actions()[0]->isChecked());QCOMPARE(menu->actions().size(),2);});infoTimer.stop();QVERIFY(infoSeen);QVERIFY(!preference(2));QVERIFY(!preference(0));QVERIFY(preference(1));
        driveCommandMenu(*page,0,1,[&](QMenu *menu){QCOMPARE(menu->actions()[1]->text(),QStringLiteral("停用命令"));QVERIFY(!menu->actions().contains(menu->findChild<QAction*>("editCommand")));});QVERIFY(!database_.toolCommands(toolId)[0].enabled);
        auto *disabledItem=page->commandList_->item(0);QVERIFY(disabledItem->flags()&Qt::ItemIsEnabled);auto *disabledRow=page->commandList_->itemWidget(disabledItem);QVERIFY(!disabledRow->isEnabled());
        driveCommandMenu(*page,0,1,[&](QMenu *menu){QCOMPARE(menu->actions()[1]->text(),QStringLiteral("启用命令"));QCOMPARE(menu->actions().size(),2);});QVERIFY(database_.toolCommands(toolId)[0].enabled);QVERIFY(page->commandList_->itemWidget(page->commandList_->item(0))->isEnabled());
        for(const auto &actionText:{QStringLiteral("编辑命令"),QStringLiteral("删除命令")})driveCommandMenu(*page,0,-1,[&](QMenu *menu){for(auto *action:menu->actions())QVERIFY(action->text()!=actionText);});
    }
};
int main(int argc,char **argv){
    if(FileAccess::isHelper(argc,argv)){QCoreApplication app(argc,argv);return FileAccess::runHelper(app.arguments(),false);}
    if(argc>1&&QString::fromLocal8Bit(argv[1])=="--echo-args"){
        QCoreApplication app(argc,argv);QFile output;if(!output.open(stdout,QIODevice::WriteOnly))return 2;output.write(QJsonDocument(QJsonArray::fromStringList(app.arguments().mid(2))).toJson(QJsonDocument::Compact)+"\n");return 0;
    }
    QApplication app(argc,argv);ConfigurableToolsTest test;return QTest::qExec(&test,argc,argv);
}
#include "test_configurable_tools.moc"
