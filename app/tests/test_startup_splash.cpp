#include "mainwindow.h"
#include "data/workspacerepository.h"
#include "startupcoordinator.h"
#include "test_support.h"
#include "test_skin_fixture.h"
#include "ui/startupsplash.h"
#include "ui/theme.h"
#ifdef Q_OS_WIN
#include "platform/portablelauncher.h"
#include <qt_windows.h>
#include <shellapi.h>
#endif

#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QImage>
#include <QKeyEvent>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSystemTrayIcon>
#include <QTemporaryDir>
#include <QTextLayout>
#include <QTimer>
#include <QVariantAnimation>
#include <QtTest>

namespace {
QImage brand()
{
    const QImage image(QStringLiteral(":/app-icon/512.png"));
    return image;
}

bool resetPortableFixture()
{
    const QDir executable(QCoreApplication::applicationDirPath());
    if (executable.dirName() != QStringLiteral("startup-splash-test")) return false;
    const QString data = executable.filePath(QStringLiteral("data"));
    if (QFileInfo::exists(data) && !QDir(data).removeRecursively()) return false;
    if (!QDir().mkpath(data)) return false;
    AppDatabase database;
    QString error;
    if (!database.open(&error)) return false;
    return database.setSetting(QStringLiteral("global_shortcut_enabled"), QStringLiteral("false"))
        && database.setSetting(QStringLiteral("quick_clipboard_enabled"), QStringLiteral("false"))
        && database.setSetting(QStringLiteral("screen_ocr_enabled"), QStringLiteral("false"))
        && database.setSetting(QStringLiteral("close_to_tray"), QStringLiteral("true"));
}

class EventCounter final : public QObject {
public:
    int mousePresses = 0;
    int escapePresses = 0;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        auto *widget = qobject_cast<QWidget *>(watched);
        if (qobject_cast<StartupSplash *>(widget)) return false;
        if (window_ && widget && (widget == window_ || window_->isAncestorOf(widget))) {
            if (event->type() == QEvent::MouseButtonPress) ++mousePresses;
            if (event->type() == QEvent::KeyPress
                && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) ++escapePresses;
        }
        return false;
    }

private:
    QWidget *window_ = nullptr;

public:
    void watch(QWidget *window) { window_ = window; }
};
} // namespace

class StartupSplashTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QApplication::setWindowIcon(QIcon(QStringLiteral(":/app-icon/32.png")));
        QVERIFY(!QApplication::windowIcon().pixmap(32).isNull());
    }

    void timingIsBoundedForShortLongAndEmptyText()
    {
        const SplashTiming shortTiming = StartupSplash::timingFor(QStringLiteral("你好"));
        QVERIFY(shortTiming.totalMs >= 2000 && shortTiming.totalMs <= 3000);
        QVERIFY(shortTiming.revealMs <= 1500);
        QVERIFY(shortTiming.readingMs >= 1200 && shortTiming.readingMs <= 4500);
        QCOMPARE(shortTiming.totalMs, shortTiming.revealMs + shortTiming.readingMs);

        const SplashTiming welcome = StartupSplash::timingFor(QString());
        QCOMPARE(welcome.totalMs, 2500);
        const SplashTiming longTiming = StartupSplash::timingFor(QStringLiteral("长").repeated(300));
        QVERIFY(longTiming.revealMs <= 1500);
        QCOMPARE(longTiming.readingMs, 4500);
        QVERIFY(longTiming.totalMs <= 6500);
        QVERIFY(longTiming.totalMs >= longTiming.revealMs + longTiming.readingMs);
    }

    void graphemesSurviveNarrowNaturalWrapping()
    {
        const QString combining = QString::fromUtf8("e\u0301");
        const QString family = QString::fromUtf8("\U0001F469\u200D\U0001F4BB");
        const QString text = combining + QLatin1Char(' ') + family
            + QStringLiteral(" Supercalifragilisticexpialidocious 中文");
        const QStringList clusters = StartupSplash::graphemeClusters(text);
        QCOMPARE(clusters.first(), combining);
        QVERIFY(clusters.contains(family));
        QCOMPARE(clusters.join(QString()), text);
        QVERIFY(clusters.size() < text.size());

        StartupSplash splash(text, brand());
        splash.resize(360, 520);
        splash.show();
        QCoreApplication::processEvents();
        QVERIFY(splash.textLayout_->lineCount() > 1);
        QCOMPARE(splash.graphemes_.size(), clusters.size());
        int textPosition = 0;
        for (const auto &item : splash.graphemes_) {
            QVERIFY(!item.text.isEmpty());
            const QTextLine line = splash.textLayout_->lineForTextPosition(textPosition);
            const qreal cursorX = line.isValid() ? line.cursorToX(textPosition) : -1000.0;
            const QString details = QStringLiteral(
                "cluster=%1 x=%2 canvas=%3x%4 lineX=%5 linePos=%6 lineWidth=%7 natural=%8 cursor=%9")
                .arg(item.text).arg(item.position.x()).arg(splash.width()).arg(splash.height())
                .arg(line.isValid() ? line.x() : -1000.0)
                .arg(line.isValid() ? line.position().x() : -1000.0)
                .arg(line.isValid() ? line.width() : -1000.0)
                .arg(line.isValid() ? line.naturalTextWidth() : -1000.0)
                .arg(cursorX);
            textPosition += item.text.size();
            // QTextLine may place a collapsed trailing space just past its wrap
            // edge; it paints no pixels. Visible graphemes must remain on canvas.
            if (item.text.trimmed().isEmpty()) continue;
            QVERIFY2(item.position.x() >= 0.0 && item.position.x() < splash.width(), qPrintable(details));
            QVERIFY2(item.position.y() >= splash.brandRect().bottom() && item.position.y() < splash.height(),
                     qPrintable(details));
        }
        // Final rendering always uses the single, complete QTextLayout.
        splash.start(StartupSplash::timingFor(text), false);
        QVERIFY(splash.isStatic());
        QCOMPARE(splash.progress_, 1.0);
        QVERIFY(!splash.grab().isNull());
    }

    void longTextFitsAnimatedAndStaticFinalBounds()
    {
        const QString multiline = QStringList{QStringLiteral("甲").repeated(74),
            QStringLiteral("乙").repeated(74), QStringLiteral("丙").repeated(74),
            QStringLiteral("丁").repeated(75)}.join(QLatin1Char('\n'));
        QCOMPARE(StartupSplash::graphemeClusters(multiline).size(), 300);
        const QString english = QStringLiteral("W").repeated(300);
        for (const QString &text : {multiline, english}) {
            const SplashTiming timing = StartupSplash::timingFor(text);
            for (const QSize &size : {QSize(680, 520), QSize(360, 180)}) {
                for (const bool animated : {true, false}) {
                    StartupSplash splash(text, brand());
                    splash.setFixedSize(size);
                    QCoreApplication::processEvents();
                    QCOMPARE(splash.size(), size);
                    QCOMPARE(splash.graphemes_.size(), StartupSplash::graphemeClusters(text).size());
                    splash.start(timing, animated);
                    if (animated) {
                        splash.animation_->stop();
                        splash.progress_ = 1.0;
                    } else {
                        QVERIFY(splash.isStatic());
                    }
                    QCOMPARE(splash.finishTimer_->interval(), timing.totalMs);
                    const QRectF canvas(QPointF(0, 0), QSizeF(splash.size()));
                    QVERIFY2(canvas.contains(QRectF(splash.brandRect())),
                             qPrintable(QStringLiteral("brand x=%1 y=%2 side=%3 canvas=%4x%5")
                                 .arg(splash.brandRect().x()).arg(splash.brandRect().y())
                                 .arg(splash.brandRect().width()).arg(splash.width()).arg(splash.height())));
                    const QRectF content = splash.textLayout_->boundingRect().translated(splash.textOrigin_);
                    QVERIFY2(content.left() >= 0.0 && content.top() >= 0.0
                             && content.right() <= splash.width() && content.bottom() <= splash.height(),
                             qPrintable(QStringLiteral("content bottom=%1 canvas=%2x%3 font=%4")
                                 .arg(content.bottom()).arg(splash.width()).arg(splash.height())
                                 .arg(splash.textLayout_->font().pixelSize())));
                    for (int index = 0; index < splash.textLayout_->lineCount(); ++index) {
                        const QRectF line = splash.textLayout_->lineAt(index).rect().translated(splash.textOrigin_);
                        QVERIFY(line.left() >= -0.01 && line.top() >= -0.01
                                && line.right() <= splash.width() + 0.01
                                && line.bottom() <= splash.height() + 0.01);
                    }
                    if (text == multiline) QVERIFY(splash.textLayout_->lineCount() >= 4);
                    QVERIFY(!splash.grab().isNull());
                    QCOMPARE(StartupSplash::timingFor(text).totalMs, timing.totalMs);
                }
            }
        }
    }

    void reducedMotionKeepsTheSameNonzeroStayDuration()
    {
        const QString text = QStringLiteral("欢迎使用Orchestrate！");
        StartupSplash splash(text, brand());
        const SplashTiming timing = StartupSplash::timingFor(text);
        splash.start(timing, false);
        QVERIFY(splash.isStatic());
        QCOMPARE(splash.progress_, 1.0);
        QVERIFY(splash.animation_->state() != QAbstractAnimation::Running);
        QVERIFY(splash.finishTimer_->isActive());
        QCOMPARE(splash.finishTimer_->interval(), timing.totalMs);
        QCOMPARE(timing.totalMs, 2500);
    }

    void naturalAnimationCompletionUsesOneIdempotentExit()
    {
        StartupSplash splash(QStringLiteral("自然完成"), brand());
        QSignalSpy finished(&splash, &StartupSplash::finishRequested);
        splash.show();
        splash.start({20, 30, 50}, true);
        QVERIFY(splash.animation_->state() == QAbstractAnimation::Running);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 500);
        QCOMPARE(splash.state(), SplashState::Finishing);
        QCOMPARE(finished.first().first().toInt(), static_cast<int>(SplashFinishReason::Completed));
        QVERIFY(splash.animation_->state() != QAbstractAnimation::Running);
        QVERIFY(!splash.finishTimer_->isActive());
        splash.requestFinish(SplashFinishReason::Skipped);
        QCOMPARE(finished.count(), 1);
        splash.closeForStartup();
        QCOMPARE(splash.state(), SplashState::Closed);
    }

    void mouseCanSkipTheFirstFrameAndRepeatDoesNothing()
    {
        StartupSplash splash(QStringLiteral("第一帧鼠标跳过"), brand());
        QSignalSpy finished(&splash, &StartupSplash::finishRequested);
        splash.show();
        splash.start({5000, 1200, 6200}, true);
        QCoreApplication::processEvents();
        QTest::mouseClick(&splash, Qt::LeftButton, Qt::NoModifier, splash.rect().center());
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.first().first().toInt(), static_cast<int>(SplashFinishReason::Skipped));
        QCOMPARE(splash.state(), SplashState::Finishing);
        QVERIFY(splash.animation_->state() != QAbstractAnimation::Running);
        splash.requestFinish(SplashFinishReason::Completed);
        splash.requestFinish(SplashFinishReason::Skipped);
        QCOMPARE(finished.count(), 1);
        splash.closeForStartup();
    }

    void escapeCanSkipTheFirstFrame()
    {
        StartupSplash splash(QStringLiteral("第一帧 Esc 跳过"), brand());
        QSignalSpy finished(&splash, &StartupSplash::finishRequested);
        splash.show();
        splash.start({5000, 1200, 6200}, true);
        QCoreApplication::processEvents();
        QTest::keyClick(&splash, Qt::Key_Escape);
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.first().first().toInt(), static_cast<int>(SplashFinishReason::Skipped));
        QCOMPARE(splash.state(), SplashState::Finishing);
        QTest::keyClick(&splash, Qt::Key_Escape);
        QCOMPARE(finished.count(), 1);
        splash.closeForStartup();
        QTest::keyClick(&splash, Qt::Key_Escape);
        QCOMPARE(finished.count(), 1);
    }

    void missingBrandUsesFallbackAndRemainsSkippable()
    {
        StartupSplash splash(QString(), QImage{});
        QVERIFY(!splash.brandAvailable());
        QCOMPARE(splash.text(), QStringLiteral("欢迎使用Orchestrate！"));
        QSignalSpy finished(&splash, &StartupSplash::finishRequested);
        splash.show();
        splash.start({5000, 1200, 6200}, false);
        QVERIFY(!splash.grab().isNull());
        QTest::mouseClick(&splash, Qt::LeftButton, Qt::NoModifier, QPoint(2, 2));
        QCOMPARE(finished.count(), 1);
        splash.closeForStartup();
    }

    void coordinatorConsumesFirstFrameSkip_data()
    {
        QTest::addColumn<bool>("useEscape");
        const int cycles = TestSupport::repetitions(1, 10);
        for (int index = 1; index <= cycles; ++index) {
            QTest::addRow("click-%d", index) << false;
            QTest::addRow("escape-%d", index) << true;
        }
    }

    void coordinatorConsumesFirstFrameSkip()
    {
        QFETCH(bool, useEscape);
        QVERIFY(resetPortableFixture());
        const QString sentence = QString::fromUtf8("明天继续 e\u0301 \U0001F469\u200D\U0001F4BB");
        {
            AppDatabase database;
            QVERIFY(database.open());
            QString error;
            QVERIFY2(database.workspaceRepository().savePersonalNote({sentence, NoteIcon::Idea}, &error),
                     qPrintable(error));
        }
        MainWindow window;
        QVERIFY(window.ready());
        EventCounter counter;
        counter.watch(&window);
        qApp->installEventFilter(&counter);
        const auto remove = qScopeGuard([&] { qApp->removeEventFilter(&counter); });
        StartupCoordinator coordinator;
        QSignalSpy showHome(&coordinator, &StartupCoordinator::showHomeRequested);
        QSignalSpy homeVisible(&coordinator, &StartupCoordinator::homeVisible);
        coordinator.startColdStart(window);
        QPointer<StartupSplash> splash = coordinator.splash();
        QVERIFY(splash);
        QCOMPARE(splash->text(), sentence);
        QVERIFY(window.startupInProgress());
        window.showMainWindow();
        QVERIFY(window.mainWindowVisible());
        QVERIFY(!window.centralWidget()->isVisible());
        QCOMPARE(homeVisible.count(), 0);
        QVERIFY(!splash->isWindow() && splash->window() == &window);
        QCOMPARE(splash->geometry(), window.rect());
        QCOMPARE(window.childAt(window.rect().center()), splash.data());
        coordinator.startColdStart(window);
        QCOMPARE(coordinator.splash(), splash.data());
        QVERIFY(splash->isVisible());
        if (useEscape) {
            if (QApplication::platformName() == QStringLiteral("windows")) {
                QTRY_VERIFY_WITH_TIMEOUT(splash && splash->hasFocus(), 500);
            }
            QTest::keyClick(splash, Qt::Key_Escape);
            QTest::keyClick(splash, Qt::Key_Escape);
        } else {
            QTest::mouseClick(splash, Qt::LeftButton, Qt::NoModifier, splash->rect().center());
        }
        QTRY_COMPARE_WITH_TIMEOUT(showHome.count(), 1, 500);
        QTRY_COMPARE_WITH_TIMEOUT(homeVisible.count(), 1, 500);
        QTRY_VERIFY_WITH_TIMEOUT(splash.isNull(), 500);
        QVERIFY(!coordinator.splash());
        QVERIFY(window.mainWindowVisible());
        QVERIFY(window.centralWidget()->isVisible());
        QCOMPARE(window.currentPage(), WorkspacePage::Home);
        QCOMPARE(counter.escapePresses, 0);
        QCOMPARE(counter.mousePresses, 0);
        QCOMPARE(showHome.count(), 1);
    }

    void coldStartKeepsTheHomeFrame()
    {
        QVERIFY(resetPortableFixture());
        MainWindow window;
        QVERIFY(window.ready());
        StartupCoordinator coordinator;
        QSignalSpy homeVisible(&coordinator, &StartupCoordinator::homeVisible);
        coordinator.startColdStart(window);
        QPointer<StartupSplash> splash = coordinator.splash();
        QVERIFY(splash && splash->isVisible());
        const auto handle = window.effectiveWinId();
        const auto initialSize = window.size();
        window.resize(window.minimumSize());
        QCOMPARE(splash->geometry(), window.rect());
        window.resize(initialSize);
        QTRY_VERIFY_WITH_TIMEOUT(splash && splash->progress_ == 1.0, 2000);
        QCOMPARE(splash->geometry(), window.rect());
        QCOMPARE(window.focusWidget(), splash.data());
        QCOMPARE(homeVisible.count(), 0);
        const QRect frame = window.frameGeometry();
        TestSupport::capture(window, "cold-start");
        QTRY_COMPARE_WITH_TIMEOUT(homeVisible.count(), 1, 3000);
        QTRY_VERIFY(splash.isNull());
        TestSupport::capture(window, "cold-home");
        QCOMPARE(window.effectiveWinId(), handle);
        QCOMPARE(window.frameGeometry(), frame);
        QCOMPARE(window.centralWidget()->geometry(), window.rect());
        QCOMPARE(window.currentPage(), WorkspacePage::Home);
    }

    void hiddenDuringStartupConfirmsHomeOnlyOnRestore_data()
    {
        QTest::addColumn<bool>("minimize");
        QTest::newRow("tray") << false;
        QTest::newRow("minimized") << true;
    }

    void hiddenDuringStartupConfirmsHomeOnlyOnRestore()
    {
        QFETCH(bool, minimize);
        QVERIFY(resetPortableFixture());
        MainWindow window;
        QVERIFY(window.ready());
        StartupCoordinator coordinator;
        QSignalSpy homeVisible(&coordinator, &StartupCoordinator::homeVisible);
        coordinator.startColdStart(window);
        if (minimize) window.showMinimized();
        else window.hide();
        QTRY_VERIFY(!coordinator.splash());
        QVERIFY(!window.mainWindowVisible());
        QCOMPARE(homeVisible.count(), 0);
        window.showMainWindow();
        QTRY_COMPARE(homeVisible.count(), 1);
        QVERIFY(window.centralWidget()->isVisible());
        QVERIFY(!coordinator.splash());
        window.hide();
        window.showMainWindow();
        QCoreApplication::processEvents();
        QCOMPARE(homeVisible.count(), 1);
    }

    void replayTracksThemeWithoutChangingTheCurrentPage()
    {
        QVERIFY(resetPortableFixture());
        MainWindow window;
        const auto sentence = QStringLiteral("你好，明天先核对星盘的颜色。");
        QVERIFY(window.workspaceRepository().savePersonalNote({sentence, NoteIcon::Idea}));
        QVERIFY(window.showHome());
        window.showMainWindow();
        auto *replay = window.findChild<QPushButton *>("replaySplash");
        auto *palette = window.findChild<QComboBox *>("appearancePalette");
        auto *tray = window.findChild<QSystemTrayIcon *>();
        const auto navigation = window.findChildren<QPushButton *>("navButton");
        QVERIFY(replay && palette && tray && navigation.size() == 5);
        QVERIFY(replay->text().isEmpty() && replay->toolTip() == QStringLiteral("重播开场"));
        QCOMPARE(replay->iconSize(), QSize(28, 28));
        const QImage paper = UiTheme::launchArtwork().emblem;
        QCOMPARE(paper, brand());
        for (const auto &id : {QStringLiteral("paper"), QStringLiteral("mist")}) {
            palette->setCurrentIndex(palette->findData(id));
            QCOMPARE(UiTheme::paletteId(), id);
            const auto &art = UiTheme::launchArtwork();
            QCOMPARE(art.emblem == paper, id == "paper");
            if (id == "mist") QVERIFY(art.background.blue() > art.background.red());
            for (auto size : {16, 24, 32, 48, 64, 128, 256})
                QCOMPARE(window.windowIcon().pixmap(QSize(size, size), 1.0).size(), QSize(size, size));
            QCOMPARE(replay->icon().cacheKey(), window.windowIcon().cacheKey());
            QCOMPARE(tray->icon().cacheKey(), window.windowIcon().cacheKey());
            QCOMPARE(QApplication::windowIcon().cacheKey(), window.windowIcon().cacheKey());
            navigation.first()->click();
            if (qEnvironmentVariableIsSet("ORCHESTRATE_TEST_ARTIFACTS")) QTest::qWait(350);
            TestSupport::capture(window, "home-" + id);
            navigation.last()->click();
            replay->setFocus();
            replay->click();
            QPointer<StartupSplash> splash = window.findChild<StartupSplash *>();
            QVERIFY(splash && splash->isVisible() && !window.startupInProgress());
            QVERIFY(!splash->isWindow() && splash->window() == &window);
            QCOMPARE(splash->geometry(), window.rect());
            QCOMPARE(window.focusWidget(), splash.data());
            QTest::keyClick(splash, Qt::Key_Tab);
            QCOMPARE(window.focusWidget(), splash.data());
            QCOMPARE(splash->text(), sentence);
            QCOMPARE(splash->brand_, art.emblem);
            replay->click();
            QCOMPARE(window.findChildren<StartupSplash *>().size(), 1);
            splash->animation_->stop();
            splash->progress_ = 1;
            TestSupport::capture(window, "splash-" + id);
            const auto frame = window.grab().toImage();
            for (auto corner : {frame.rect().topLeft(), frame.rect().topRight(),
                                frame.rect().bottomLeft(), frame.rect().bottomRight()})
                QCOMPARE(frame.pixelColor(corner), art.background);
            const auto size = window.size();
            window.resize(size + QSize(80, 26));
            QCOMPARE(splash->geometry(), window.rect());
            window.resize(size);
            QCOMPARE(splash->geometry(), window.rect());
            if (id == "paper") QTest::keyClick(splash, Qt::Key_Escape);
            else QTest::mouseClick(splash, Qt::LeftButton);
            QTRY_VERIFY(splash.isNull());
            QCOMPARE(window.currentPage(), WorkspacePage::Settings);
            QCOMPARE(window.focusWidget(), replay);
            QVERIFY(navigation.last()->isChecked() && !replay->isChecked());
        }
        window.findChild<QPushButton *>("sidebarToggle")->click();
        QTRY_COMPARE(replay->parentWidget()->width(), 72);
        QVERIFY(replay->text().isEmpty());
        navigation.at(1)->click();
        if (qEnvironmentVariableIsSet("ORCHESTRATE_TEST_ARTIFACTS")) QTest::qWait(350);
        TestSupport::capture(window, "collapsed-mist");
        replay->click();
        QPointer<StartupSplash> last = window.findChild<StartupSplash *>();
        QVERIFY(last);
        QTRY_VERIFY_WITH_TIMEOUT(last.isNull(), 5000);
        QCOMPARE(window.currentPage(), WorkspacePage::Projects);
        replay->click();
        QVERIFY(window.findChild<StartupSplash *>());
        window.hide();
        QTRY_VERIFY(!window.findChild<StartupSplash *>());
        window.showMainWindow();
        QCOMPARE(window.currentPage(), WorkspacePage::Projects);
        QVERIFY(!window.findChild<StartupSplash *>());
    }

    void installedThemeOverridesBothSurfacesAndCanBeRemoved()
    {
        QVERIFY(resetPortableFixture());
        const QDir dir(QCoreApplication::applicationDirPath() + "/data/skins/" + TestSkinFixture::Id);
        auto spec = TestSkinFixture::manifest();
        spec.insert("appIcon", "app-icon.png");
        spec.insert("startupSplash", QJsonObject{{"effect", "fade"}, {"image", "splash.png"}});
        spec.insert("colors", QJsonObject{{"splashBackground", "#22304c"}, {"splashText", "#22304c"}});
        QVERIFY(TestSkinFixture::writeFile(dir.filePath("theme.json"), TestSkinFixture::json(spec)));
        QVERIFY(TestSkinFixture::writeFile(dir.filePath("app-icon.png"), TestSkinFixture::sidebarImage({192, 192})));
        QVERIFY(TestSkinFixture::writeFile(dir.filePath("splash.png"), TestSkinFixture::sidebarImage({680, 520})));
        MainWindow window;
        window.showMainWindow();
        auto *choice = window.findChild<QComboBox *>("appearancePalette");
        QVERIFY(choice && choice->findData(TestSkinFixture::Id) >= 0);
        choice->setCurrentIndex(choice->findData(TestSkinFixture::Id));
        const auto &art = UiTheme::launchArtwork();
        QVERIFY(art.fadeOnly && !art.backdrop.isNull());
        QCOMPARE(art.emblem, QImage(dir.filePath("app-icon.png")));
        QVERIFY(art.text != art.background);
        auto *replay = window.findChild<QPushButton *>("replaySplash");
        replay->click();
        QPointer<StartupSplash> splash = window.findChild<StartupSplash *>();
        QVERIFY(splash);
        QCOMPARE(splash->brand_, art.emblem);
        QCOMPARE(splash->text(), QStringLiteral("欢迎使用Orchestrate！"));
        splash->animation_->stop();
        splash->progress_ = 0.5;
        TestSupport::capture(*splash, "custom-splash");
        splash->requestFinish(SplashFinishReason::Skipped);
        QTRY_VERIFY(splash.isNull());
        auto *library = window.findChild<SkinLibrary *>();
        QVERIFY(library && library->removeTheme(TestSkinFixture::Id));
        QCOMPARE(UiTheme::paletteId(), QStringLiteral("paper"));
        QVERIFY(!art.fadeOnly && art.backdrop.isNull());
        QCOMPARE(art.emblem, brand());
    }

#ifdef Q_OS_WIN
    void portableLauncherRefreshesOnlyItsOwnLink()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("工作 台.exe"));
        const auto shortcut = dir.filePath(QStringLiteral("启动 工作 台.lnk"));
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), path));
        const auto exeDigest = [&] {
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly)) return QByteArray();
            return QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256);
        };
        const auto before = exeDigest();
        QVERIFY(!before.isEmpty());
        const auto restore = qScopeGuard([] { UiTheme::apply(*qApp, "paper", "standard"); });
        UiTheme::apply(*qApp, "paper", "standard");
        QVERIFY(PortableLauncher::sync(path, QApplication::windowIcon()));
        const auto contents = [&] {
            QFile file(shortcut);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        const auto original = contents();
        QVERIFY(!original.isEmpty());
        const auto shellIcon = [&] {
            SHFILEINFOW info{};
            if (!SHGetFileInfoW(QDir::toNativeSeparators(shortcut).toStdWString().c_str(), 0,
                                &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON) || !info.hIcon)
                return QImage();
            const auto image = QImage::fromHICON(info.hIcon);
            DestroyIcon(info.hIcon);
            return image;
        };
        const auto gold = shellIcon();
        QVERIFY(!gold.isNull());
        QVERIFY(PortableLauncher::sync(path, QApplication::windowIcon()));
        QCOMPARE(contents(), original);
        UiTheme::apply(*qApp, "mist", "standard");
        QVERIFY(PortableLauncher::sync(path, QApplication::windowIcon()));
        QCOMPARE(exeDigest(), before);
        QVERIFY(!contents().isEmpty() && contents() != original);
        QImage cloud;
        QTRY_VERIFY_WITH_TIMEOUT((cloud = shellIcon()) != gold && !cloud.isNull(), 2000);
        QCOMPARE(QDir(dir.filePath("data/appearance")).entryList({"*.ico"}, QDir::Files).count(), 2);
        QVERIFY(QFile::remove(shortcut));
        QVERIFY(TestSkinFixture::writeFile(shortcut, "user-owned"));
        QVERIFY(!PortableLauncher::sync(path, QApplication::windowIcon()));
        QCOMPARE(contents(), QByteArray("user-owned"));
        QCOMPARE(exeDigest(), before);
    }
#endif

    void emptyRepositoryUsesWelcomeAndTrayRestoreNeverReplays()
    {
        QVERIFY(resetPortableFixture());
        MainWindow window;
        QVERIFY(window.ready());
        StartupCoordinator coordinator;
        QSignalSpy showHome(&coordinator, &StartupCoordinator::showHomeRequested);
        coordinator.startColdStart(window);
        QVERIFY(coordinator.splash());
        QCOMPARE(coordinator.splash()->text(), QStringLiteral("欢迎使用Orchestrate！"));
        coordinator.splash()->requestFinish(SplashFinishReason::Skipped);
        QTRY_COMPARE_WITH_TIMEOUT(showHome.count(), 1, 500);
        QTRY_VERIFY_WITH_TIMEOUT(!coordinator.splash(), 500);
        QCOMPARE(window.currentPage(), WorkspacePage::Home);

        const auto navigation = window.findChildren<QPushButton *>(QStringLiteral("navButton"));
        QVERIFY(navigation.size() > workspacePageIndex(WorkspacePage::Clipboard));
        navigation.at(workspacePageIndex(WorkspacePage::Clipboard))->click();
        QCoreApplication::processEvents();
        QCOMPARE(window.currentPage(), WorkspacePage::Clipboard);
        auto *tray = window.findChild<QSystemTrayIcon *>();
        QVERIFY(tray);
        if (QSystemTrayIcon::isSystemTrayAvailable()) {
            QVERIFY(tray->isVisible());
            QVERIFY(!window.close());
        } else {
            window.hide();
        }
        QVERIFY(!window.mainWindowVisible());
        tray->activated(QSystemTrayIcon::Trigger);
        QCoreApplication::processEvents();
        QVERIFY(window.mainWindowVisible());
        QCOMPARE(window.currentPage(), WorkspacePage::Clipboard);
        QVERIFY(!coordinator.splash());
        QCOMPARE(showHome.count(), 1);
        coordinator.startColdStart(window);
        QVERIFY(!coordinator.splash());
        QCOMPARE(showHome.count(), 1);
    }
};

QTEST_MAIN(StartupSplashTest)
#include "test_startup_splash.moc"
