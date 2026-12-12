#pragma once

#include "commandparameters.h"
#include "commandline.h"
#include "optionssource.h"

#include "sshconnection.h"
#include "wslprocess.h"
#include "data/appdatabase.h"
#include "ui/theme.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QInputDialog>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

namespace ToolEditor {
class Dialog : public QDialog {
public:
    QVBoxLayout *body;
    QLabel *error;
    QPushButton *save;
    explicit Dialog(const QString &title, QWidget *parent) : QDialog(parent)
    {
        setWindowTitle(title);
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(20, 20, 20, 20); layout->setSpacing(12);
        auto *scroll = new QScrollArea(this); scroll->setWidgetResizable(true); scroll->setFrameShape(QFrame::NoFrame);
        auto *content = new QWidget(scroll); body = new QVBoxLayout(content); body->setContentsMargins(0, 0, 8, 0); body->setSpacing(12); body->setAlignment(Qt::AlignTop);
        scroll->setWidget(content); content->setAutoFillBackground(false); scroll->viewport()->setAutoFillBackground(false);
        layout->addWidget(scroll, 1);
        error = new QLabel(this); error->setTextFormat(Qt::PlainText); error->setWordWrap(true); error->hide(); layout->addWidget(error);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
        save = buttons->button(QDialogButtonBox::Save); save->setText(QStringLiteral("保存")); save->setObjectName("saveConfiguration");
        buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        layout->addWidget(buttons);
        resize(620, 560);
    }
    void problem(const QString &message) { error->setText(message); error->setVisible(!message.isEmpty()); }
};
inline QLineEdit *line(QFormLayout *form, const QString &label, const QString &value, const char *name)
{
    auto *edit = new QLineEdit(value); edit->setObjectName(QString::fromLatin1(name)); edit->setAccessibleName(label);
    form->addRow(label, edit); return edit;
}
inline QLabel *hint(const QString &text)
{
    auto *label = new QLabel(text); label->setTextFormat(Qt::PlainText); label->setWordWrap(true); UiTheme::setRole(label, "muted"); label->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum); return label;
}

inline bool editSource(QJsonObject *source, const AppDatabase::AutomationTool &tool, QWidget *parent,
    const QList<AppDatabase::ToolCommand> & ={},const QHash<QString,QString> &currentValues={})
{
    Dialog dialog(QStringLiteral("下拉选项来源"), parent); dialog.setObjectName("optionsSourceEditor"); dialog.resize(680, 610);
    auto *form = new QFormLayout; form->setVerticalSpacing(12); dialog.body->addLayout(form);
    auto *kind = new QComboBox; kind->addItem(QStringLiteral("读取文件"), "file"); kind->addItem(QStringLiteral("执行查询命令"), "command");
    kind->setCurrentIndex(qMax(0,kind->findData(source->value("kind").toString()))); form->addRow(QStringLiteral("来源"),kind);
    auto *path = line(form,QStringLiteral("文件路径"),source->value("path").toString(),"sourcePath");
    QStringList words; if (!source->value("executable").toString().isEmpty()) words << source->value("executable").toString();
    for (const auto &arg : source->value("arguments").toArray()) words << arg.toString();
    auto *command = line(form,QStringLiteral("查询命令"),CommandLine::join(words),"sourceCommand");
    command->setPlaceholderText(QStringLiteral("例如 python -m tool instances --account {account}"));
    auto *format = new QComboBox;format->setObjectName("sourceFormat");format->addItem(QStringLiteral("自动识别"),"auto");format->addItem("JSON", "json"); format->addItem(QStringLiteral("每行一个选项"), "lines"); format->addItem(QStringLiteral("按分隔符取列"), "delimited");
    format->setCurrentIndex(qMax(0,format->findData(source->value("format").toString("auto")))); form->addRow(QStringLiteral("输出格式"),format);
    auto *items = line(form,QStringLiteral("列表路径"),source->value("items_path").toString(),"sourceItems"); items->setPlaceholderText(QStringLiteral("例如 data.items；根数组留空"));
    auto *value = line(form,QStringLiteral("值字段"),source->value("value_key").toString("value"),"sourceValue");
    auto *label = line(form,QStringLiteral("显示字段"),source->value("label_key").toString("label"),"sourceLabel");
    auto *delimiter = line(form,QStringLiteral("分隔符"),source->value("delimiter").toString("|"),"sourceDelimiter");
    auto *valueColumn = new QSpinBox; auto *labelColumn = new QSpinBox; auto *columns = new QSpinBox;
    for (auto *spin : {valueColumn,labelColumn}) spin->setRange(1,100);
    columns->setRange(0,100); columns->setSpecialValueText(QStringLiteral("不限"));
    valueColumn->setValue(source->value("value_column").toInt(1)); labelColumn->setValue(source->value("label_column").toInt(1)); columns->setValue(source->value("columns").toInt(0));
    form->addRow(QStringLiteral("值所在列"),valueColumn); form->addRow(QStringLiteral("显示所在列"),labelColumn); form->addRow(QStringLiteral("每行列数"),columns);
    auto *empty = line(form,QStringLiteral("空列表提示（可选）"),source->value("empty_text").toString(),"sourceEmpty");
    auto *pattern = line(form,QStringLiteral("值校验表达式（可选）"),source->value("value_pattern").toString(),"sourcePattern");
    auto *header=new QCheckBox(QStringLiteral("第一行是列名"));header->setChecked(source->value("header").toBool());form->addRow(QString(),header);
    auto *mapping=new QWidget;auto *mappingForm=new QFormLayout(mapping);mappingForm->setContentsMargins(0,0,0,0);
    auto *actualColumn=new QComboBox;actualColumn->setObjectName("sourceActualColumn");auto *displayColumn=new QComboBox;displayColumn->setObjectName("sourceDisplayColumn");
    actualColumn->setPlaceholderText(QStringLiteral("请选择实际参数值所在列…"));
    mappingForm->addRow(hint(QStringLiteral("选择两列，保存后自动读取。")));
    mappingForm->addRow(QStringLiteral("实际参数值所在列"),actualColumn);mappingForm->addRow(QStringLiteral("下拉显示文字所在列"),displayColumn);
    auto *table=new QTableWidget;table->setObjectName("sourceTablePreview");table->setEditTriggers(QAbstractItemView::NoEditTriggers);table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);table->setMaximumHeight(180);
    mappingForm->addRow(table);dialog.body->addWidget(mapping);mapping->hide();
    const auto showFields = [&] {
        form->setRowVisible(path,kind->currentData()=="file"); form->setRowVisible(command,kind->currentData()=="command");
        for (auto *field : {items,value,label}) form->setRowVisible(field,format->currentData()=="json");
        form->setRowVisible(delimiter,format->currentData()=="delimited"&&mapping->isHidden());
        for (auto *spin : {valueColumn,labelColumn,columns}) form->setRowVisible(spin,format->currentData()=="delimited"&&mapping->isHidden());
        form->setRowVisible(header,format->currentData()=="delimited");
        form->setRowVisible(empty,(format->currentData()=="lines"||format->currentData()=="delimited")&&mapping->isHidden()); form->setRowVisible(pattern,(format->currentData()=="lines"||format->currentData()=="delimited")&&mapping->isHidden());
    };
    QObject::connect(kind,&QComboBox::currentIndexChanged,&dialog,showFields); QObject::connect(format,&QComboBox::currentIndexChanged,&dialog,showFields); showFields();
    command->setToolTip(QStringLiteral("用 {参数名} 引用上级参数；查询沿用工具环境，请选择只查询列表的命令。"));
    const auto read = [&](QJsonObject *result) {
        *result = {{"kind",kind->currentData().toString()},{"format",format->currentData().toString()}};
        if(source->contains("value_hint"))(*result)["value_hint"]=source->value("value_hint");
        if (kind->currentData()=="file") (*result)["path"] = path->text();
        else {
            QStringList parts; QString error;
            if (!CommandLine::split(command->text(),&parts,&error)) {dialog.problem(error);return false;}
            (*result)["executable"] = parts.takeFirst(); (*result)["arguments"] = QJsonArray::fromStringList(parts);
        }
        if(format->currentData()=="json"){
            (*result)["items_path"]=items->text().trimmed(); (*result)["value_key"]=value->text().trimmed(); (*result)["label_key"]=label->text().trimmed();
        }
        if(format->currentData()=="delimited"){
            (*result)["delimiter"]=delimiter->text(); (*result)["value_column"]=valueColumn->value(); (*result)["label_column"]=labelColumn->value(); (*result)["columns"]=columns->value();(*result)["header"]=header->isChecked();
        }
        if(!mapping->isHidden()&&format->currentData()=="delimited"&&actualColumn->currentIndex()<0){dialog.problem(QStringLiteral("请先选择实际参数值所在列。"));return false;}
        if(format->currentData()=="lines"||format->currentData()=="delimited"){(*result)["empty_text"]=empty->text(); (*result)["value_pattern"]=pattern->text();}
        QString error; if (!CommandParameters::validate("选项",{QJsonObject{{"key","source"},{"type","choice"},{"options_source",*result}}},{},&error,false)) {dialog.problem(error);return false;}
        return true;
    };
    auto *preview = new QPlainTextEdit; preview->setReadOnly(true); preview->setMaximumHeight(130); preview->hide();
    auto *test = new QPushButton(QStringLiteral("测试读取")); test->setAutoDefault(false); dialog.body->addWidget(test,0,Qt::AlignLeft); dialog.body->addWidget(preview);
    test->setObjectName("testOptionsSource");
    QObject::connect(actualColumn,&QComboBox::currentIndexChanged,&dialog,[&]{if(actualColumn->currentIndex()>=0)valueColumn->setValue(actualColumn->currentIndex()+1);});
    QObject::connect(displayColumn,&QComboBox::currentIndexChanged,&dialog,[&]{if(displayColumn->currentIndex()>=0)labelColumn->setValue(displayColumn->currentIndex()+1);});
    QObject::connect(test,&QPushButton::clicked,&dialog,[&] {
        QJsonObject config; if (!read(&config)) return;
        QHash<QString,QString> samples;
        for (const auto &dependency : CommandParameters::sourceDependencies(config)) {
            if(!currentValues.value(dependency).isEmpty()){samples[dependency]=currentValues.value(dependency);continue;}
            bool ok=false; const QString sample=QInputDialog::getText(&dialog,QStringLiteral("测试上级参数"),dependency,QLineEdit::Normal,{},&ok);
            if (!ok || sample.isEmpty()) return;
            samples[dependency]=sample;
        }
        test->setEnabled(false);dialog.save->setEnabled(false);mapping->setEnabled(false);for(int i=0;i<form->count();++i)if(auto *field=form->itemAt(i)->widget())field->setEnabled(false); preview->show(); preview->setPlainText(QStringLiteral("正在读取…"));
        OptionsSource::readRaw(&dialog,tool,config,samples,[&,config,test,preview](bool ok,const QByteArray &bytes,const QString &failure) {
            test->setEnabled(true);dialog.save->setEnabled(true);mapping->setEnabled(true);for(int i=0;i<form->count();++i)if(auto *field=form->itemAt(i)->widget())field->setEnabled(true);QString error=failure;QList<CommandParameters::Option> options;
            if(ok)ok=OptionsSource::parse(bytes,config,&options,&error);
            if(!ok&&config.value("format")=="auto"){
                const auto output=OptionsFormat::table(QString::fromUtf8(bytes));
                if(!output.rows.isEmpty()){
                    table->clear();table->setColumnCount(output.rows.first().size());table->setRowCount(qMin<int>(20,output.rows.size()));actualColumn->clear();displayColumn->clear();
                    for(int c=0;c<table->columnCount();++c){const auto title=QStringLiteral("第 %1 列").arg(c+1);table->setHorizontalHeaderItem(c,new QTableWidgetItem(title));
                        const auto sample=title+QStringLiteral(" · ")+output.rows.first()[c].left(40);actualColumn->addItem(sample);displayColumn->addItem(sample);}
                    for(int r=0;r<table->rowCount();++r)for(int c=0;c<table->columnCount();++c)table->setItem(r,c,new QTableWidgetItem(output.rows[r][c]));
                    actualColumn->setCurrentIndex(-1);displayColumn->setCurrentIndex(0);delimiter->setText(output.delimiter);columns->setValue(table->columnCount());header->setChecked(false);
                    mapping->show();format->setCurrentIndex(format->findData("delimited"));showFields();
                    preview->setPlainText(QStringLiteral("选一次实际参数值和显示文字所在列，再保存。请使用完整输出；若工具截断了 ID，应改用 JSON 或其他完整输出。"));return;
                }
            }
            QStringList rows;
            for (const auto &option : options) rows << option.label+"  →  "+option.value;
            preview->setPlainText(ok ? rows.isEmpty()?QStringLiteral("空列表"):rows.join('\n') : error);
        });
    });
    QObject::connect(dialog.save,&QPushButton::clicked,&dialog,[&]{QJsonObject value; if(read(&value)){*source=value;dialog.accept();}});
    return dialog.exec()==QDialog::Accepted;
}
}
