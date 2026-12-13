#pragma once

#include <QFuture>
#include <QString>
#include <atomic>

// One bounded job per cold start. A backup, restore or shutdown joins the worker.
class ImageMaintenance final {
public:
    explicit ImageMaintenance(const QString &path);
    ~ImageMaintenance();
    void start();
    void stop();
    void wait() { task_.waitForFinished(); }

private:
    const QString path_;
    const quint64 generation_;
    std::atomic_bool cancelled_{false};
    bool started_ = false;
    QFuture<void> task_;
};
