#include "screenocr.h"
#include "platform/windowactivation.h"
#include "ui/theme.h"

#include <QAbstractNativeEventFilter>
#include <QApplication>
#include <QCoreApplication>
#include <QCursor>
#include <QDataStream>
#include <QDebug>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QProcess>
#include <QScreen>
#include <QShowEvent>
#include <QTimer>
#include <QUuid>
#include <QWidget>
#include <functional>
#include <utility>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
class RegionSelector final : public QDialog {
public:
    RegionSelector(QScreen *screen, QPixmap snapshot)
        : QDialog(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint),
          screen_(screen),
          snapshot_(std::move(snapshot))
    {
        setWindowTitle(QStringLiteral("截图识字"));
        setAccessibleName(QStringLiteral("拖动选择识字区域，Esc 取消"));
        setAttribute(Qt::WA_QuitOnClose, false);
        setCursor(Qt::CrossCursor);
        setScreen(screen);
        setGeometry(screen->geometry());
    }

    QScreen *targetScreen() const { return screen_; }
    QPoint selectionAnchor() const { return mapToGlobal(selectedRect().center()); }

    QRect selectionPixels() const
    {
        // Each screen has its own DPR. Round endpoints independently for fractional scaling.
        const auto area = selectedRect();
        if (area.isEmpty() || width() <= 0 || height() <= 0) return {};
        const qreal xScale = qreal(snapshot_.width()) / width();
        const qreal yScale = qreal(snapshot_.height()) / height();
        const int left = qRound(area.x() * xScale), top = qRound(area.y() * yScale);
        const int right = qRound((area.x() + area.width()) * xScale);
        const int bottom = qRound((area.y() + area.height()) * yScale);
        return QRect(left, top, qMax(0, right - left), qMax(0, bottom - top));
    }

    QImage selection() const
    {
        return snapshot_.copy(selectionPixels()).toImage();
    }
protected:
    void showEvent(QShowEvent *event) override
    {
        QDialog::showEvent(event);
        if (screen_ && geometry() != screen_->geometry()) setGeometry(screen_->geometry());
    }
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.drawPixmap(rect(), snapshot_);
        const QRect selection = dragging_ ? selectedRect() : QRect();
        painter.save();
        painter.setClipRegion(QRegion(rect()).subtracted(selection));
        painter.fillRect(rect(), QColor(0, 0, 0, 96));
        painter.restore();
        painter.setRenderHint(QPainter::Antialiasing);
        if (!selection.isEmpty()) {
            // Dual-contrast frame so the selection stays crisp over any wallpaper or UI color.
            const QRectF bounds = QRectF(selection).adjusted(0.5, 0.5, -0.5, -0.5);
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(QColor(0, 0, 0, 125), 1.0));
            painter.drawRect(bounds);
            painter.setPen(QPen(UiTheme::Accent, 1.5));
            painter.drawRect(bounds.adjusted(1.0, 1.0, -1.0, -1.0));

            // Crisp corner L-brackets.
            const qreal arm = qMin<qreal>(10.0, qMin(bounds.width(), bounds.height()) / 3.0);
            if (arm >= 4.0) {
                painter.setPen(QPen(UiTheme::Accent, 2.5, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
                const QRectF c = bounds.adjusted(1.0, 1.0, -1.0, -1.0);
                painter.drawLine(c.topLeft(), c.topLeft() + QPointF(arm, 0));
                painter.drawLine(c.topLeft(), c.topLeft() + QPointF(0, arm));
                painter.drawLine(c.topRight(), c.topRight() + QPointF(-arm, 0));
                painter.drawLine(c.topRight(), c.topRight() + QPointF(0, arm));
                painter.drawLine(c.bottomLeft(), c.bottomLeft() + QPointF(arm, 0));
                painter.drawLine(c.bottomLeft(), c.bottomLeft() + QPointF(0, -arm));
                painter.drawLine(c.bottomRight(), c.bottomRight() + QPointF(-arm, 0));
                painter.drawLine(c.bottomRight(), c.bottomRight() + QPointF(0, -arm));
            }

            // Live dimension pill showing exact captured pixel dimensions (matching selection()).
            const QSize captureSize = selectionPixels().size();
            const QString sizeLabel = QStringLiteral("%1 × %2").arg(captureSize.width()).arg(captureSize.height());
            QFont sizeFont = font();
            sizeFont.setPixelSize(11);
            sizeFont.setWeight(QFont::DemiBold);
            const QFontMetrics fm(sizeFont);
            const int pillW = fm.horizontalAdvance(sizeLabel) + 16;
            const int pillH = 22;
            const int pillX = qBound(8, selection.left(), qMax(8, width() - pillW - 8));
            int pillY = selection.top() - pillH - 6;
            if (pillY < 8) pillY = selection.bottom() + 6;
            if (pillY + pillH > height() - 8) pillY = selection.top() + 8;
            const QRectF pill(pillX, pillY, pillW, pillH);
            painter.setPen(QPen(QColor(255, 255, 255, 36), 1.0));
            painter.setBrush(QColor(24, 28, 34, 212));
            painter.drawRoundedRect(pill, 6.0, 6.0);
            painter.setFont(sizeFont);
            painter.setPen(QColor(245, 248, 250));
            painter.drawText(pill, Qt::AlignCenter, sizeLabel);
        } else {
            const QString hint = QStringLiteral("拖动框选识字区域   ·   Esc 或右键取消");
            QFont hintFont = font();
            hintFont.setPixelSize(13);
            const QFontMetrics fm(hintFont);
            const int pillW = fm.horizontalAdvance(hint) + 32;
            const int pillH = qMax(34, fm.height() + 14);
            const QRectF pill((width() - pillW) / 2.0, 24.0, pillW, pillH);
            const qreal radius = pillH / 2.0;
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(0, 0, 0, 42));
            painter.drawRoundedRect(pill.adjusted(-2, 1, 2, 4), radius + 1.0, radius + 1.0);
            painter.setBrush(UiTheme::Surface);
            painter.setPen(QPen(UiTheme::ControlBorder, 1.0));
            painter.drawRoundedRect(pill, radius, radius);
            painter.setFont(hintFont);
            painter.setPen(UiTheme::Text);
            painter.drawText(pill, Qt::AlignCenter, hint);
        }
    }
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::RightButton) { reject(); return; }
        if (event->button() != Qt::LeftButton) return;
        dragging_ = true;
        anchor_ = end_ = event->position().toPoint();
        update();
    }
    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!dragging_) return;
        end_ = event->position().toPoint();
        update();
    }
    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (!dragging_ || event->button() != Qt::LeftButton) return;
        end_ = event->position().toPoint();
        const auto size = selectedRect().size();
        if (size.width() >= 3 && size.height() >= 3) {
            accept();
        } else {
            // Treat a stray click or focus click as a cancelled drag instead of dropping the freeze.
            dragging_ = false;
            anchor_ = end_ = {};
            update();
        }
    }
private:
    QRect selectedRect() const { return QRect(anchor_, end_).normalized().intersected(rect()); }
    QPointer<QScreen> screen_;
    QPixmap snapshot_;
    QPoint anchor_, end_;
    bool dragging_ = false;
};

class OcrPill final : public QWidget {
public:
    OcrPill(const QString &text, bool warning, const QString &objectName)
        : QWidget(nullptr, Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint
                               | Qt::WindowDoesNotAcceptFocus | Qt::WindowTransparentForInput
                               | Qt::NoDropShadowWindowHint),
          text_(text),
          warning_(warning)
    {
        setObjectName(objectName);
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_QuitOnClose, false);
        QFont f = font();
        f.setPixelSize(12);
        const QFontMetrics fm(f);
        const QRect bounds = fm.boundingRect(QRect(0, 0, 300, 200),
                                             Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap, text_);
        const int pillW = bounds.width() + 40;
        const int pillH = qMax(32, bounds.height() + 14);
        resize(pillW + 16, pillH + 16);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF pill = QRectF(rect()).adjusted(8.0, 6.0, -8.0, -10.0);
        const qreal radius = qMin(pill.height() / 2.0, 16.0);
        const bool dark = UiTheme::Surface.lightness() < 128;

        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0, 0, 0, dark ? 52 : 24));
        painter.drawRoundedRect(pill.adjusted(-2, 1, 2, 4), radius + 1.0, radius + 1.0);
        painter.setBrush(UiTheme::Surface);
        painter.setPen(QPen(warning_ ? UiTheme::Warning : UiTheme::ControlBorder, 1.0));
        painter.drawRoundedRect(pill.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);

        painter.setPen(Qt::NoPen);
        painter.setBrush(warning_ ? UiTheme::Warning : UiTheme::Accent);
        painter.drawEllipse(QPointF(pill.left() + 15.0, pill.center().y()), 3.5, 3.5);

        QFont f = font();
        f.setPixelSize(12);
        painter.setFont(f);
        painter.setPen(UiTheme::Text);
        painter.drawText(pill.adjusted(24.0, 4.0, -12.0, -4.0),
                         Qt::AlignVCenter | Qt::AlignLeft | Qt::TextWordWrap, text_);
    }

private:
    const QString text_;
    const bool warning_;
};

void positionFloating(QWidget *pill, const QPoint &anchor)
{
    auto *screen = QGuiApplication::screenAt(anchor);
    if (!screen) screen = QGuiApplication::primaryScreen();
    if (!screen) return;
    const auto area = screen->availableGeometry();
    const QPoint target(anchor.x() - pill->width() / 2, anchor.y() - pill->height() / 2);
    pill->move(qBound(area.left() + 8, target.x(), qMax(area.left() + 8, area.right() - 7 - pill->width())),
               qBound(area.top() + 8, target.y(), qMax(area.top() + 8, area.bottom() - 7 - pill->height())));
}
} // namespace

// Keeps Esc responsive even when an elevated window prevents the overlay from taking foreground.
class ScreenOcr::EscapeHotkey final : public QAbstractNativeEventFilter {
public:
    explicit EscapeHotkey(std::function<void()> onEscape) : onEscape_(std::move(onEscape)) {}
    ~EscapeHotkey() override { disarm(); }

    void arm()
    {
#ifdef Q_OS_WIN
        if (id_ || QGuiApplication::platformName() != QStringLiteral("windows")) return;
        const QString name = QStringLiteral("Orchestrate.OcrEscape.") + QUuid::createUuid().toString();
        const ATOM atom = GlobalAddAtomW(reinterpret_cast<LPCWSTR>(name.utf16()));
        if (!atom) return;
        if (!RegisterHotKey(nullptr, atom, MOD_NOREPEAT, VK_ESCAPE)) {
            GlobalDeleteAtom(atom);
            return;
        }
        id_ = atom;
        if (auto *app = QCoreApplication::instance()) app->installNativeEventFilter(this);
#endif
    }

    void disarm()
    {
#ifdef Q_OS_WIN
        if (!id_) return;
        if (auto *app = QCoreApplication::instance()) app->removeNativeEventFilter(this);
        UnregisterHotKey(nullptr, id_);
        GlobalDeleteAtom(id_);
        id_ = 0;
#endif
    }

    bool nativeEventFilter(const QByteArray &eventType, void *message, qintptr *result) override
    {
#ifdef Q_OS_WIN
        if (id_ && message && (eventType == "windows_generic_MSG" || eventType == "windows_dispatcher_MSG")) {
            const auto *msg = static_cast<const MSG *>(message);
            if (msg->message == WM_HOTKEY && msg->wParam == id_
                && LOWORD(msg->lParam) == 0 && HIWORD(msg->lParam) == VK_ESCAPE) {
                if (result) *result = 0;
                if (onEscape_) onEscape_();
                return true;
            }
        }
#else
        Q_UNUSED(eventType);
        Q_UNUSED(message);
        Q_UNUSED(result);
#endif
        return false;
    }

private:
    std::function<void()> onEscape_;
#ifdef Q_OS_WIN
    ATOM id_ = 0;
#endif
};

ScreenOcr::ScreenOcr(QObject *parent)
    : QObject(parent),
      escapeHotkey_(std::make_unique<EscapeHotkey>([this] { dismissOverlays(); }))
{
    connect(qApp, &QGuiApplication::screenRemoved, this, [this] { dismissOverlays(); });
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this] { dismissOverlays(); });
}

ScreenOcr::~ScreenOcr()
{
    ++overlayGeneration_;
    if (escapeHotkey_) escapeHotkey_->disarm();
    for (auto *overlay : std::exchange(overlays_, {})) {
        overlay->removeEventFilter(this);
        overlay->hide();
        delete overlay;
    }
    if (auto *busy = std::exchange(busy_, nullptr)) {
        busy->hide();
        delete busy;
    }
    if (auto *notice = std::exchange(notice_, nullptr)) {
        notice->hide();
        delete notice;
    }
    worker_ = nullptr;
    for (auto *worker : findChildren<QProcess *>()) {
        worker->disconnect(this);
        if (worker->state() != QProcess::NotRunning) {
            worker->kill();
            worker->waitForFinished(1000);
        }
        delete worker;
    }
}

QImage ScreenOcr::prepareForOcr(const QImage &image)
{
    constexpr int MaxDimension = 2600;
    if (image.isNull()) return {};
    QImage input = image;
    if (input.width() > MaxDimension || input.height() > MaxDimension)
        input = input.scaled(MaxDimension, MaxDimension, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    else if (input.height() < 96 && input.width() <= MaxDimension / 2)
        input = input.scaled(input.size() * 2, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return input.convertToFormat(QImage::Format_RGB32);
}

bool ScreenOcr::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::WindowDeactivate && !overlays_.isEmpty()) {
        const auto generation = overlayGeneration_;
        QTimer::singleShot(0, this, [this, generation] {
            if (generation != overlayGeneration_ || overlays_.isEmpty()) return;
            auto *active = qobject_cast<QDialog *>(QApplication::activeWindow());
            if (!active || !overlays_.contains(active)) dismissOverlays();
        });
    }
    return QObject::eventFilter(watched, event);
}

void ScreenOcr::showBusy(const QPoint &anchor)
{
    dismissBusy();
    dismissNotice();
    auto *busy = new OcrPill(QStringLiteral("正在识别文字…"), false, QStringLiteral("screenOcrBusy"));
    positionFloating(busy, anchor);
    busy->show();
    busy_ = busy;
}

void ScreenOcr::dismissBusy()
{
    if (auto *busy = std::exchange(busy_, nullptr)) {
        busy->hide();
        busy->deleteLater();
    }
}

void ScreenOcr::showNotice(const QString &message, const QPoint &anchor)
{
    dismissNotice();
    if (message.isEmpty()) return;
    auto *notice = new OcrPill(message, true, QStringLiteral("screenOcrNotice"));
    positionFloating(notice, anchor);
    notice->show();
    notice_ = notice;
    QTimer::singleShot(4500, notice, [this, notice] {
        if (notice_ == notice) dismissNotice();
    });
}

void ScreenOcr::dismissNotice()
{
    if (auto *notice = std::exchange(notice_, nullptr)) {
        notice->hide();
        notice->deleteLater();
    }
}

void ScreenOcr::reportFailure(const QString &message, const QPoint &anchor)
{
    showNotice(message, anchor);
    emit failed(message);
}

void ScreenOcr::dismissOverlays()
{
    ++overlayGeneration_;
    if (escapeHotkey_) escapeHotkey_->disarm();
    for (auto *overlay : std::exchange(overlays_, {})) {
        overlay->removeEventFilter(this);
        overlay->hide();
        overlay->deleteLater();
    }
}

void ScreenOcr::cancel()
{
    dismissOverlays();
    dismissBusy();
    dismissNotice();
    if (auto *worker = std::exchange(worker_, nullptr)) {
        worker->disconnect(this);
        if (worker->state() == QProcess::NotRunning) {
            worker->deleteLater();
        } else {
            connect(worker, &QProcess::finished, worker, &QObject::deleteLater);
            worker->kill();
        }
    }
}

void ScreenOcr::selectRegion()
{
    const bool wasSelecting = selecting();
    cancel();
    if (wasSelecting || QApplication::activeModalWidget()) return;
    // Freeze all screens before displaying the first overlay.
    for (auto *screen : QGuiApplication::screens()) {
        QPixmap snapshot = screen->grabWindow(0);
        if (snapshot.isNull()) continue;
        auto *overlay = new RegionSelector(screen, std::move(snapshot));
        overlay->installEventFilter(this);
        overlays_.append(overlay);
        connect(overlay, &QDialog::rejected, this, &ScreenOcr::dismissOverlays);
        connect(overlay, &QDialog::accepted, this, [this, overlay] {
            const QImage image = overlay->selection();
            const QPoint anchor = overlay->selectionAnchor();
            dismissOverlays();
            startRecognition(image, anchor);
        });
    }
    if (overlays_.isEmpty()) {
        reportFailure(QStringLiteral("无法截取屏幕，请返回桌面后重试。"), QCursor::pos());
        return;
    }
    if (escapeHotkey_) escapeHotkey_->arm();
    QDialog *active = overlays_.first();
    for (auto *overlay : std::as_const(overlays_)) {
        overlay->show();
        if (auto *selector = static_cast<RegionSelector *>(overlay);
            selector->targetScreen() && overlay->geometry() != selector->targetScreen()->geometry())
            overlay->setGeometry(selector->targetScreen()->geometry());
        if (overlay->geometry().contains(QCursor::pos())) active = overlay;
    }
    WindowActivation::activate(active);
}

void ScreenOcr::recognize(const QImage &image)
{
    startRecognition(image, QCursor::pos());
}

void ScreenOcr::startRecognition(const QImage &image, const QPoint &anchor)
{
    cancel();
    QFile script(":/ocr/recognize.ps1");
    const QImage pixels = prepareForOcr(image);
    if (pixels.isNull() || !script.open(QIODevice::ReadOnly)) {
        reportFailure(QStringLiteral("无法读取识字区域，请重新框选。"), anchor);
        return;
    }
    const QString command = QString::fromUtf8(script.readAll());
    const auto encoded = QByteArrayView(reinterpret_cast<const char *>(command.utf16()), command.size() * 2).toByteArray().toBase64();
    auto *worker = new QProcess(this);
    worker_ = worker;
    QTimer::singleShot(30000, worker, [this, worker, anchor] {
        if (worker_ != worker) return;
        cancel();
        reportFailure(QStringLiteral("识字超时，请缩小选区后重试。"), anchor);
    });
    connect(worker, &QProcess::errorOccurred, this, [this, anchor](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        cancel();
        reportFailure(QStringLiteral("无法启动 Windows PowerShell，请检查系统组件。"), anchor);
    });
    connect(worker, &QProcess::finished, this, [this, worker, anchor](int code, QProcess::ExitStatus status) {
        worker_ = nullptr;
        dismissBusy();
        worker->deleteLater();
        const QString text = QString::fromUtf8(worker->readAllStandardOutput()).replace("\r\n", "\n").trimmed();
        const QString errorOutput = QString::fromUtf8(worker->readAllStandardError()).trimmed();
        if (status == QProcess::NormalExit && code == 0 && !text.isEmpty()) emit recognized(text);
        else if (status == QProcess::NormalExit && code == 0) reportFailure(QStringLiteral("没有识别到文字，请框选更清晰的区域。"), anchor);
        else {
            if (!errorOutput.isEmpty())
                qWarning().noquote() << QStringLiteral("屏幕识字失败（退出码 %1）：%2").arg(code).arg(errorOutput);
            if (code == 2) reportFailure(QStringLiteral("请在 Windows 语言设置中安装中文或英文的光学字符识别组件，然后重试。"), anchor);
            else if (code == 3) reportFailure(QStringLiteral("选区过大，请缩小后重试。"), anchor);
            else reportFailure(QStringLiteral("Windows 文字识别失败，请检查系统 OCR 语言组件后重试。"), anchor);
        }
    });
    const auto powershell = QDir(qEnvironmentVariable("SystemRoot", "C:/Windows"))
                                .filePath("System32/WindowsPowerShell/v1.0/powershell.exe");
    worker->start(powershell, {"-NoLogo", "-NoProfile", "-NonInteractive", "-EncodedCommand", QString::fromLatin1(encoded)});
    if (worker_ != worker) return;
    showBusy(anchor);
    QDataStream header(worker);
    header.setByteOrder(QDataStream::LittleEndian);
    header << qint32(pixels.width()) << qint32(pixels.height());
    worker->write(reinterpret_cast<const char *>(pixels.constBits()), pixels.sizeInBytes());
    worker->closeWriteChannel();
}
