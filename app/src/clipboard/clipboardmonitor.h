#pragma once
#include "data/appdatabase.h"
#include <QObject>
#include <QTimer>
#include <QSet>

class ClipboardMonitor final : public QObject {
    Q_OBJECT
public:
    explicit ClipboardMonitor(AppDatabase *database, QObject *parent=nullptr);
    bool enabled() const { return enabled_; }
    bool setEnabled(bool enabled, QString *error=nullptr);
    int historyLimit() const { return historyLimit_; }
    bool setHistoryLimit(int limit, QString *error=nullptr);
    void protectEditingItem(int id, bool protect) { if (id>0) { if (protect) editingItems_.insert(id); else editingItems_.remove(id); } }
    bool copyItem(int id, QString *error=nullptr, quint32 *writtenSequence=nullptr);
    // Supplying historyId requests the normal history policy and returns the reused or new row.
    // A successful clipboard write can still carry a history-save warning.
    bool copyText(const QString &text, QString *error, quint32 *writtenSequence, int *historyId = nullptr);
signals:
    void enabledChanged(bool enabled);
    void recorded();
    void captureError(const QString &message);
private:
    void capture();
    bool writeItem(const AppDatabase::ClipboardItem &item, QString *error, quint32 *writtenSequence);
    AppDatabase *database_;
    bool enabled_=false;
    bool writing_=false;
    quint32 lastSequence_=0;
    int historyLimit_=500;
    QSet<int> editingItems_;
    QTimer timer_;
};
