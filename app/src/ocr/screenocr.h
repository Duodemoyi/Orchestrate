#pragma once

#include <QImage>
#include <QObject>
#include <QPoint>
#include <memory>

class QDialog;
class QProcess;
class QWidget;

class ScreenOcr final : public QObject {
    Q_OBJECT
public:
    explicit ScreenOcr(QObject *parent = nullptr);
    ~ScreenOcr() override;
    void selectRegion();
    void recognize(const QImage &image);
    void cancel();
    bool selecting() const { return !overlays_.isEmpty(); }
    bool recognizing() const { return worker_ != nullptr; }
    static QImage prepareForOcr(const QImage &image);
signals:
    void recognized(const QString &text);
    void failed(const QString &message);
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
private:
    class EscapeHotkey;
    void startRecognition(const QImage &image, const QPoint &anchor);
    void showBusy(const QPoint &anchor);
    void dismissBusy();
    void showNotice(const QString &message, const QPoint &anchor);
    void dismissNotice();
    void reportFailure(const QString &message, const QPoint &anchor);
    void dismissOverlays();
    QList<QDialog *> overlays_;
    quint64 overlayGeneration_ = 0;
    QWidget *busy_ = nullptr;
    QWidget *notice_ = nullptr;
    QProcess *worker_ = nullptr;
    std::unique_ptr<EscapeHotkey> escapeHotkey_;
};
