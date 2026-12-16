#include "test_skin_fixture.h"
#include "ui/workspacebackground.h"
#include <QPaintEvent>
#include <QTemporaryDir>
#include "ui/theme.h"
#include "widgets/mathtext.h"

#include <QApplication>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QItemSelectionModel>
#include <QPainter>
#include <QSet>
#include <QListWidget>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtTest>
#include <cmath>

namespace {
const auto DayId = QStringLiteral("test-day");
const auto DayAccent = QStringLiteral("#195c66");
const auto DaySelection = QStringLiteral("#cce9e5");
const auto DaySelectionText = QStringLiteral("#142f39");
const auto DayControl = QStringLiteral("#f0f6ec");
const auto DayIcon = QStringLiteral("#204462");
const auto StandardLayout = QStringLiteral("standard");

SkinTheme dayTheme()
{
    return {DayId, QStringLiteral("Test day"), QStringLiteral("light"),
            {{QStringLiteral("accent"), DayAccent},
             {QStringLiteral("selection"), DaySelection},
             {QStringLiteral("selectionText"), DaySelectionText},
             {QStringLiteral("controlSurface"), DayControl},
             {QStringLiteral("icon"), DayIcon}}, {}};
}

qreal luminance(const QColor &color)
{
    const auto linear = [](qreal channel) {
        return channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) + 0.0722 * linear(color.blueF());
}

qreal contrast(const QColor &first, const QColor &second)
{
    const auto a = luminance(first);
    const auto b = luminance(second);
    return (qMax(a, b) + 0.05) / (qMin(a, b) + 0.05);
}

QColor buttonFill(QPushButton &button)
{
    // Sample well inside the button, away from its outline and centered label.
    button.setAttribute(Qt::WA_UnderMouse, false);
    const auto image = button.grab().toImage();
    if (image.isNull()) return {};
    return image.pixelColor(image.width() / 8, image.height() / 2);
}

QColor iconInk(const QIcon &icon)
{
    const auto image = icon.pixmap(QSize(32, 32)).toImage();
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const auto color = image.pixelColor(x, y);
            if (color.alpha() == 255) return color;
        }
    }
    return {};
}

QDir brandDirectory()
{
    return QDir(QDir(QStringLiteral(ORCHESTRATE_SOURCE_DIR)).filePath(QStringLiteral("app/resources/app-icon")));
}

bool effectiveAlpha(const QImage &source)
{
    if (!source.hasAlphaChannel()) return false;
    const QImage image = source.convertToFormat(QImage::Format_ARGB32);
    bool transparent = false;
    bool opaque = false;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const int alpha = image.pixelColor(x, y).alpha();
            transparent |= alpha == 0;
            // Lanczos at 24 px can legitimately peak below 255 (currently 246)
            // even though both transparent and substantially painted pixels exist.
            opaque |= alpha >= 240;
            if (transparent && opaque) return true;
        }
    }
    return false;
}

bool transparentCorners(const QImage &image)
{
    if (image.isNull()) return false;
    return image.pixelColor(0, 0).alpha() == 0
        && image.pixelColor(image.width() - 1, 0).alpha() == 0
        && image.pixelColor(0, image.height() - 1).alpha() == 0
        && image.pixelColor(image.width() - 1, image.height() - 1).alpha() == 0;
}

quint16 littleEndian16(const uchar *data)
{
    return quint16(data[0]) | quint16(data[1]) << 8;
}

quint32 littleEndian32(const uchar *data)
{
    return quint32(data[0]) | quint32(data[1]) << 8 | quint32(data[2]) << 16 | quint32(data[3]) << 24;
}

bool containsGoldAndBlue(const QImage &image, const QColor &background)
{
    bool gold = false;
    bool blue = false;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QColor color = image.pixelColor(x, y);
            gold |= color != background && color.red() > color.green()
                && color.green() > color.blue() + 15 && color.red() > 100;
            blue |= color.blue() > color.red() + 25 && color.blue() > 100 && color.green() > color.red();
        }
    }
    return gold && blue;
}
} // namespace

class ThemeRenderingTest : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        qApp->setStyle(QStringLiteral("Fusion"));
    }

    void init()
    {
        UiTheme::setInstalledThemes({TestSkinFixture::theme(), dayTheme()});
        UiTheme::apply(*qApp, QStringLiteral("mist"), StandardLayout);
    }

    void appliesReadableBaseAndSelectionColors()
    {
        const auto mistBackground = qApp->palette().color(QPalette::Window);
        UiTheme::apply(*qApp, TestSkinFixture::Id, StandardLayout);
        const auto dark = qApp->palette();
        QVERIFY(luminance(dark.color(QPalette::Window)) < luminance(mistBackground));
        QVERIFY(contrast(dark.color(QPalette::Window), dark.color(QPalette::WindowText)) >= 4.5);
        QVERIFY(contrast(dark.color(QPalette::Highlight), dark.color(QPalette::HighlightedText)) >= 4.5);

        UiTheme::apply(*qApp, DayId, StandardLayout);
        const auto light = qApp->palette();
        QCOMPARE(light.color(QPalette::Window), mistBackground);
        QCOMPARE(light.color(QPalette::Link), QColor(DayAccent));
        QCOMPARE(light.color(QPalette::Highlight), QColor(DaySelection));
        QCOMPARE(light.color(QPalette::HighlightedText), QColor(DaySelectionText));
    }

    void atomGitThemes()
    {
        if (!qEnvironmentVariableIsSet("ORCHESTRATE_TEST_LIVE_SKINS")) return;
        QTemporaryDir root;
        QVERIFY(root.isValid());
        SkinLibrary library(root.path());
        QSignalSpy listed(&library, &SkinLibrary::catalogFinished);
        library.refreshCatalog();
        QTRY_COMPARE_WITH_TIMEOUT(listed.size(), 1, 30000);
        const auto error = listed.first().first().toString();
        QVERIFY2(error.isEmpty(), qPrintable(error));
        for (const auto &id : {QStringLiteral("mamba"), QStringLiteral("tidal-lighthouse")}) {
            QSignalSpy installed(&library, &SkinLibrary::installFinished);
            library.installTheme(id);
            QTRY_COMPARE_WITH_TIMEOUT(installed.size(), 1, 60000);
            const auto failure = installed.first().at(1).toString();
            QVERIFY2(failure.isEmpty(), qPrintable(failure));
        }
        SkinLibrary offline(root.path());
        UiTheme::setInstalledThemes(offline.installedThemes());
        QCOMPARE(UiTheme::installedThemes().size(), 2);
        QImage previous;
        for (const auto &theme : UiTheme::installedThemes()) {
            UiTheme::apply(*qApp, theme.id, StandardLayout);
            QCOMPARE(UiTheme::paletteId(), theme.id);
            const auto &art = UiTheme::launchArtwork();
            QVERIFY(!art.emblem.isNull() && art.emblem != previous);
            previous = art.emblem;
            QCOMPARE(art.background, QColor(theme.colors.value("splashBackground")));
            QVERIFY(contrast(art.background, art.text) >= 4.5);
            QVERIFY(contrast(UiTheme::Background, UiTheme::Text) >= 4.5);
            QVERIFY(contrast(UiTheme::Selection, UiTheme::SelectionText) >= 4.5);
            if (theme.id == "mamba") {
                QVERIFY(!art.fadeOnly && QFile::exists(UiTheme::sidebarImagePath()));
            } else {
                QVERIFY(art.fadeOnly && QFile::exists(UiTheme::workspaceBackground().animation));
                QVERIFY(QFile::exists(UiTheme::workspaceBackground().poster));
            }
            qInfo() << theme.name << UiTheme::Accent << art.background << art.text;
        }
        UiTheme::apply(*qApp, UiTheme::defaultPalette().id, StandardLayout);
    }

    void backgroundUsesEncodedFrameTiming()
    {
        // Alternate a brief flash with a longer hold, including across loop boundaries.
        auto gif = QByteArray::fromBase64(
            "R0lGODlhAgACAIEAADJabgAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQAAgAAACwAAAAAAgACAAAIBgAB"
            "CAQQEAAh+QQBAgACACwBAAEAAQABAIEyWm7/3HgAAAAAAAAIBAADBAQAOw==");
        gif.replace(QByteArray::fromHex("21f904000200"), QByteArray::fromHex("21f904000100"));
        gif.replace(QByteArray::fromHex("21f904010200"), QByteArray::fromHex("21f904010c00"));
        QTemporaryDir dir;
        SkinBackground skin{dir.filePath("poster.png"), dir.filePath("fast.gif")};
        QVERIFY(TestSkinFixture::writeFile(skin.animation, gif));
        QVERIFY(QImage::fromData(gif, "gif").save(skin.poster, "png"));
        WorkspaceBackground canvas(nullptr);
        canvas.resize(32, 32);
        canvas.setBackground(skin);
        canvas.show();
        QVERIFY(QTest::qWaitForWindowExposed(&canvas));
        auto *timer = canvas.findChild<QTimer *>(Qt::FindDirectChildrenOnly);
        QVERIFY(timer);
        QTRY_VERIFY(timer->isActive());
        QList<int> intervals;
        connect(timer, &QTimer::timeout, &canvas, [&] { intervals.append(timer->interval()); });
        QTRY_VERIFY(intervals.size() >= 6);
        for (int i = 0; i < 6; ++i) {
            const bool brief = (i % 2 == 0) == (intervals.first() <= 10);
            QVERIFY2(brief ? intervals[i] <= 10 : intervals[i] >= 100 && intervals[i] <= 120,
                     qPrintable(QString::number(intervals[i])));
        }
        canvas.setBackground({});
        QVERIFY(!timer->isActive());
    }

    void backgroundAdaptivePacingAvoidsZeroDelayLoop()
    {
        QCOMPARE(WorkspaceBackground::nextFrameDelay(10, 0, 0), 10);
        QCOMPARE(WorkspaceBackground::nextFrameDelay(120, 3, 2), 117);
        QCOMPARE(WorkspaceBackground::nextFrameDelay(10, 14, 10), 24);
        QCOMPARE(WorkspaceBackground::nextFrameDelay(20, 8, 15), 23);
        QCOMPARE(WorkspaceBackground::nextFrameDelay(10, 10, 0), 16);
        QCOMPARE(WorkspaceBackground::nextFrameDelay(10, 300, 100), 250);
        QCOMPARE(WorkspaceBackground::nextFrameDelay(0, 0, 0), 100);
    }

    void backgroundOnlyRepaintsChangedTilesWhileVisible()
    {
        // 128x80 canvas: a three-pixel light moves inside the upper left tile.
        const auto gif = QByteArray::fromBase64(
            "R0lGODlhgABQAIEAAKDayhoxOgAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACQAAACwAAAAAgABQAAAI"
            "rQADCBxIsKDBgwgTKlzIsKHDhxAjSpxIsaLFixgzatzIsaPHjyBDihxJsqTJkyhTqlzJsqXLlzBjypxJUyWA"
            "mzVzSrwJQKdPhzx/Ch1KtKjRo0iTKl3KtKnTp1CjSp1KtarVq1izat3KtavXr2DDih1LtqzZs2jTql3Ltq3b"
            "t3Djyp1Lt67du3jz6t3Lt6/fv4ADCx5MuLDhw4gTK17MuLHjx5AjS55MubJlggEBACH5BAEJAAIALAwACwAH"
            "AAMAgaDayhoxOgAAAAAAAAgQAAMIFACgoMAABA0OLAggIAA7");
        QTemporaryDir dir;
        SkinBackground skin{dir.filePath("background.png"), dir.filePath("background.gif")};
        QVERIFY(TestSkinFixture::writeFile(skin.animation, gif));
        QVERIFY(QImage::fromData(gif, "gif").save(skin.poster, "png"));
        struct Paints final : QObject {
            QList<QRegion> regions;
            bool eventFilter(QObject *, QEvent *event) override {
                if (event->type() == QEvent::Paint) regions.append(static_cast<QPaintEvent *>(event)->region());
                return false;
            }
        } paints;
        WorkspaceBackground canvas(nullptr);
        canvas.resize(256, 160);
        canvas.installEventFilter(&paints);
        canvas.setBackground(skin);
        canvas.show();
        QVERIFY(QTest::qWaitForWindowExposed(&canvas));
        QTRY_VERIFY(paints.regions.size() >= 4);
        QCOMPARE(paints.regions.last().boundingRect(), QRect(0, 0, 64, 64));
        // Both changed pixels now lie outside the centered cover crop.
        canvas.resize(40, 160);
        QTest::qWait(120);
        paints.regions.clear();
        QTest::qWait(225);
        QVERIFY(paints.regions.isEmpty());
        canvas.resize(256, 160);
        QTRY_VERIFY(paints.regions.size() >= 3);
        canvas.hide();
        paints.regions.clear();
        QTest::qWait(225);
        QVERIFY(paints.regions.isEmpty());
        canvas.show();
        QTRY_VERIFY(paints.regions.size() >= 3);
        canvas.showMinimized();
        QTest::qWait(150);
        paints.regions.clear();
        QTest::qWait(225);
        QVERIFY(paints.regions.isEmpty());
        canvas.showNormal();
        QTRY_VERIFY(paints.regions.size() >= 3);
        skin.animation.clear();
        canvas.setBackground(skin);
        QTRY_VERIFY(!paints.regions.isEmpty());
        QTest::qWait(60);
        paints.regions.clear();
        QTest::qWait(225);
        QVERIFY(paints.regions.isEmpty());
        canvas.setBackground({});
        QVERIFY(!canvas.property("workspaceBackgroundActive").toBool());
    }

    void updatesExistingButtonsAndListSelection()
    {
        QWidget window;
        auto *layout = new QVBoxLayout(&window);
        auto *normal = new QPushButton(QStringLiteral("Browse"), &window);
        auto *primary = new QPushButton(QStringLiteral("Run"), &window);
        UiTheme::setRole(primary, "primary");
        layout->addWidget(normal);
        layout->addWidget(primary);
        auto *list = new QListWidget(&window);
        list->addItems({QStringLiteral("First"), QStringLiteral("Second")});
        list->setProperty("themeForegroundColumn", 0);
        UiTheme::setItemForeground(list->model(), list->model()->index(0, 0), "accent");
        list->setCurrentRow(1, QItemSelectionModel::ClearAndSelect);
        auto *const selected = list->currentItem();
        layout->addWidget(list);
        window.resize(320, 200);
        window.show();

        for (const auto &id : {TestSkinFixture::Id, DayId}) {
            UiTheme::apply(*qApp, id, StandardLayout);
            QCoreApplication::processEvents();
            const bool dark = id == TestSkinFixture::Id;
            const QColor normalColor = buttonFill(*normal);
            const QColor primaryColor = buttonFill(*primary);
            QCOMPARE(normalColor, dark ? UiTheme::Surface : QColor(DayControl));
            QCOMPARE(primaryColor, dark ? UiTheme::Accent : UiTheme::Selection);
            QVERIFY(contrast(normalColor, normal->palette().color(QPalette::ButtonText)) >= 4.5);
            QVERIFY(contrast(primaryColor, primary->palette().color(QPalette::ButtonText)) >= 4.5);

            QCOMPARE(list->item(0)->foreground().color(), QColor(dark ? TestSkinFixture::Accent : DayAccent));
            const QRect rect = list->visualItemRect(selected);
            QVERIFY(!rect.isEmpty());
            const auto viewport = list->viewport()->grab();
            const QPoint sample = (QPointF(rect.center()) * viewport.devicePixelRatio()).toPoint();
            const auto image = viewport.toImage();
            QVERIFY(image.rect().contains(sample));
            QCOMPARE(image.pixelColor(sample), UiTheme::Selection);
        }
    }

    void retintsRetainedIcons()
    {
        const auto statusIcon = UiTheme::icon(QStringLiteral("project-active"));
        const auto folderIcon = UiTheme::icon(QStringLiteral("folder"));
        const auto recentIcon = UiTheme::accentIcon(QStringLiteral("folder"));
        const auto leftIcon = UiTheme::icon(QStringLiteral("chevron-left"));
        QCOMPARE(iconInk(statusIcon), UiTheme::Accent);

        for (const auto &id : {TestSkinFixture::Id, DayId}) {
            UiTheme::apply(*qApp, id, StandardLayout);
            QCOMPARE(iconInk(statusIcon), QColor(id == DayId ? DayAccent : TestSkinFixture::Accent));
            QCOMPARE(iconInk(recentIcon), UiTheme::Accent);
            const auto ink = iconInk(folderIcon);
            QVERIFY(ink.isValid());
            QCOMPARE(iconInk(leftIcon), ink);
            QVERIFY(contrast(ink, UiTheme::IndexSurface) >= 4.5);
            if (id == DayId) QCOMPARE(ink, QColor(DayIcon));
        }
    }

    void recolorsCachedMathRaster()
    {
        QImage raster(3, 1, QImage::Format_ARGB32);
        raster.fill(Qt::transparent);
        raster.setPixelColor(0, 0, Qt::black);
        raster.setPixelColor(1, 0, QColor(0, 0, 0, 128));
        const auto cached = raster.copy();

        QColor previousInk;
        for (const auto &id : {TestSkinFixture::Id, DayId}) {
            UiTheme::apply(*qApp, id, StandardLayout);
            const auto image = MathText::displayImage(raster, raster.size());
            const auto ink = image.pixelColor(0, 0);
            QCOMPARE(ink, UiTheme::Text);
            QVERIFY(ink != previousInk);
            QCOMPARE(image.pixelColor(1, 0).alpha(), 128);
            QCOMPARE(image.pixelColor(2, 0).alpha(), 0);
            previousInk = ink;
        }
        QCOMPARE(raster, cached);
    }

    void brandMasterAndDerivedPngsHaveRealAlphaAndExpectedSizes()
    {
        const QDir resources = brandDirectory();
        const QImage raw(resources.filePath(QStringLiteral("astrolabe-user-master-2048.png")));
        QVERIFY2(!raw.isNull(), qPrintable(resources.path()));
        QCOMPARE(raw.size(), QSize(2048, 2048));
        QVERIFY(raw.hasAlphaChannel());
        QVERIFY(effectiveAlpha(raw));
        // The supplied source has alpha=3 at the lower-right corner. Keep that
        // fact visible; the canonical source removes only this near-zero noise.
        QVERIFY(raw.pixelColor(2047, 2047).alpha() <= 3);

        const QImage master(resources.filePath(QStringLiteral("astrolabe-master-2048.png")));
        QCOMPARE(master.size(), QSize(2048, 2048));
        QVERIFY(master.hasAlphaChannel());
        QVERIFY(effectiveAlpha(master));
        QVERIFY(transparentCorners(master));

        for (const int size : {16, 24, 32, 48, 64, 128, 256}) {
            const QImage derived(resources.filePath(QStringLiteral("app-%1.png").arg(size)));
            QVERIFY2(!derived.isNull(), qPrintable(QString::number(size)));
            QCOMPARE(derived.size(), QSize(size, size));
            QVERIFY(effectiveAlpha(derived));
            QVERIFY(transparentCorners(derived));
        }
        const QImage large(resources.filePath(QStringLiteral("orchestrate-512.png")));
        QCOMPARE(large.size(), QSize(512, 512));
        QVERIFY(effectiveAlpha(large));
        QVERIFY(transparentCorners(large));

        QCOMPARE(QImage(resources.filePath(QStringLiteral("app-16.png"))),
                 QImage(resources.filePath(QStringLiteral("app-16-simplified.png"))));
        for (const int size : {24, 32}) {
            const QImage working(resources.filePath(QStringLiteral("app-%1.png").arg(size)));
            const QImage detailed(resources.filePath(QStringLiteral("app-%1-detailed.png").arg(size)));
            const QImage simplified(resources.filePath(QStringLiteral("app-%1-simplified.png").arg(size)));
            // Verify the working resource and both candidates exist. Do not turn
            // an unverified 24/32 detailed choice into the final visual answer.
            QVERIFY(!working.isNull() && !detailed.isNull() && !simplified.isNull());
            QVERIFY(working == detailed || working == simplified);
            QVERIFY(detailed != simplified);
            QVERIFY(transparentCorners(detailed));
            QVERIFY(transparentCorners(simplified));
        }
    }

    void icoContainsTheSameSevenWorkingSizes()
    {
        QFile file(brandDirectory().filePath(QStringLiteral("app.ico")));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray bytes = file.readAll();
        QVERIFY(bytes.size() >= 6);
        const auto *data = reinterpret_cast<const uchar *>(bytes.constData());
        QCOMPARE(littleEndian16(data), quint16(0));
        QCOMPARE(littleEndian16(data + 2), quint16(1));
        const int count = littleEndian16(data + 4);
        QCOMPARE(count, 7);
        QSet<int> actualSizes;
        for (int index = 0; index < count; ++index) {
            const uchar *entry = data + 6 + index * 16;
            QVERIFY(entry + 16 <= reinterpret_cast<const uchar *>(bytes.constData()) + bytes.size());
            const int width = entry[0] == 0 ? 256 : entry[0];
            const int height = entry[1] == 0 ? 256 : entry[1];
            QCOMPARE(width, height);
            QCOMPARE(littleEndian16(entry + 4), quint16(1));
            QCOMPARE(littleEndian16(entry + 6), quint16(32));
            const quint32 length = littleEndian32(entry + 8);
            const quint32 offset = littleEndian32(entry + 12);
            QVERIFY(quint64(offset) + length <= quint64(bytes.size()));
            const QByteArray payload(reinterpret_cast<const char *>(data + offset), int(length));
            QVERIFY(payload.startsWith(QByteArray::fromHex("89504e470d0a1a0a")));
            const QImage image = QImage::fromData(payload, "PNG");
            QCOMPARE(image.size(), QSize(width, height));
            QCOMPARE(image, QImage(brandDirectory().filePath(QStringLiteral("app-%1.png").arg(width))));
            QVERIFY(effectiveAlpha(image));
            QVERIFY(transparentCorners(image));
            actualSizes.insert(width);
        }
        QCOMPARE(actualSizes, QSet<int>({16, 24, 32, 48, 64, 128, 256}));
    }

    void qrcBrandLoadsAndCompositesOnLightAndDarkPixels()
    {
        for (const int size : {16, 24, 32, 48, 64, 128, 256, 512}) {
            const QImage image(QStringLiteral(":/app-icon/%1.png").arg(size));
            QVERIFY2(!image.isNull(), qPrintable(QString::number(size)));
            QCOMPARE(image.size(), QSize(size, size));
            QVERIFY(effectiveAlpha(image));
            QVERIFY(transparentCorners(image));
        }
        for (const QString &name : {QStringLiteral("16-simplified"), QStringLiteral("24-detailed"),
                                    QStringLiteral("24-simplified"), QStringLiteral("32-detailed"),
                                    QStringLiteral("32-simplified")}) {
            QVERIFY(!QImage(QStringLiteral(":/app-icon/%1.png").arg(name)).isNull());
        }

        const QImage icon(QStringLiteral(":/app-icon/256.png"));
        for (const QColor background : {QColor(246, 243, 235), QColor(16, 24, 39)}) {
            QImage canvas(320, 320, QImage::Format_ARGB32_Premultiplied);
            canvas.fill(background);
            {
                QPainter painter(&canvas);
                painter.drawImage(QRect(32, 32, 256, 256), icon);
            }
            QCOMPARE(canvas.pixelColor(0, 0), background);
            QCOMPARE(canvas.pixelColor(32, 32), background);
            QCOMPARE(canvas.pixelColor(319, 319), background);
            QVERIFY(containsGoldAndBlue(canvas, background));
        }
    }
};

QTEST_MAIN(ThemeRenderingTest)
#include "test_theme_rendering.moc"
