#include "fileoperation.h"

#include <QDialog>
#include <QFutureWatcher>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace {
class TransferDialog final : public QDialog
{
public:
    TransferDialog(QWidget *parent, const QString &title, const QString &message, std::function<void()> cancel)
        : QDialog(parent), cancelJob_(std::move(cancel))
    {
        setWindowTitle(title);
        auto *layout = new QVBoxLayout(this);
        label_ = new QLabel(message, this);
        layout->addWidget(label_);
        auto *progress = new QProgressBar(this);
        progress->setRange(0, 0);
        layout->addWidget(progress);
        cancel_ = new QPushButton(QStringLiteral("取消"), this);
        layout->addWidget(cancel_, 0, Qt::AlignRight);
        connect(cancel_, &QPushButton::clicked, this, &TransferDialog::reject);
    }
    void reject() override
    {
        cancelJob_();
        cancel_->setEnabled(false);
        label_->setText(QStringLiteral("正在取消，请稍候…"));
    }
private:
    std::function<void()> cancelJob_;
    QLabel *label_;
    QPushButton *cancel_;
};
}

QString FileOperation::run(QWidget *parent, const QString &title, const QString &message,
                           std::function<QString()> work, std::function<void()> cancel)
{
    TransferDialog progress(parent, title, message, std::move(cancel));
    QFutureWatcher<QString> watcher;
    QObject::connect(&watcher, &QFutureWatcher<QString>::finished, &progress, &QDialog::accept);
    watcher.setFuture(QtConcurrent::run(std::move(work)));
    progress.exec();
    return watcher.result();
}
