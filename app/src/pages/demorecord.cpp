#include "demorecord.h"
#include "widgets/recordimagestore.h"
#include "widgets/markdowntext.h"
#include "ui/theme.h"
#include <QDir>
#include <QPainter>

namespace {
// The illustration is part of the saved note. Its colors remain fixed when
// moving the note to another installation or changing themes.
QImage rotationDiagram()
{
    QImage diagram(720, 368, QImage::Format_RGB32);
    diagram.fill(UiTheme::Surface);
    QPainter painter(&diagram);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.translate(380, 300);
    painter.scale(1, -1);
    QColor grid = UiTheme::Muted;
    grid.setAlpha(48);
    painter.setPen(QPen(grid, 1));
    for (int x = -5; x <= 5; ++x) painter.drawLine(56*x, -28, 56*x, 268);
    for (int y = 1; y <= 4; ++y) painter.drawLine(-316, 56*y, 280, 56*y);
    painter.setPen(QPen(UiTheme::Muted, 2));
    painter.drawLine(-316, 0, 280, 0);
    painter.drawLine(0, -28, 0, 268);
    painter.drawPolyline(QPolygonF{{18, 24}, {-6, 42}, {-24, 18}});
    auto vector = [&](QPointF end, QColor color, QPointF label, const QString &text) {
        const QPointF unit = end / 280.0;
        const QPointF side(-unit.y(), unit.x());
        painter.setPen(QPen(color, 6, Qt::SolidLine, Qt::RoundCap));
        painter.drawLine(QPointF(), end - unit * 10);
        painter.setBrush(color);
        painter.drawPolygon(QPolygonF{end, end - unit * 23 + side * 9, end - unit * 23 - side * 9});
        painter.save();
        painter.scale(1, -1);
        QFont font = painter.font();
        font.setPixelSize(28);
        painter.setFont(font);
        painter.drawText(label, text);
        painter.restore();
    };
    vector({168, 224}, UiTheme::Accent, {156, -246}, "(3, 4)");
    vector({-224, 168}, UiTheme::Success, {-304, -194}, "(-4, 3)");
    return diagram;
}
}

bool DemoRecord::importRecord(AppDatabase &database, AppDatabase::WorkRecord *record, QString *error)
{
    QString readError;
    const auto projects = database.projects(&readError);
    if (!projects.isEmpty() || !readError.isEmpty()) {
        *error = readError.isEmpty() ? QStringLiteral("已有项目，未重复创建演示笔记。") : readError;
        return false;
    }
    const auto dir = QFileInfo(database.databasePath()).dir().filePath("record-images");
    RecordImageStore store(dir);
    const auto id = store.stageImage(rotationDiagram(), error);
    if (id.isEmpty()) return false;
    const bool fresh = store.hasPending();
    if (!store.commitReferenced({id}, error)) return false;
    record->kind = AppDatabase::FileKind::Note;
    record->title = QStringLiteral("把向量逆时针旋转 90°");
    const QString tips = QStringLiteral("从一张图看懂旋转为什么保持长度。试试选中图片拖动边角，或选中结论调整文字颜色。");
    const QString body = QStringLiteral(
        "# 旋转前后，向量长度会变吗？\n\n"
        "从原点出发，向右 3 格、向上 4 格。逆时针旋转 90° 后，终点从 $x=(3,4)^\\top$ 移到 $y=(-4,3)^\\top$。\n\n"
        "%1\n\n"
        "## 验算长度\n\n"
        "$$\\sqrt{3^2+4^2}=\\sqrt{(-4)^2+3^2}=5$$\n\n"
        "旋转改变了{color:red}方向{/color}，却保持了{color:rainbow}向量的长度{/color}。\n\n"
        "再转 90°，终点会落在哪里？")
        .arg(MarkdownText::formatImageMarkdown(id, QStringLiteral("同一向量旋转前后"), 360,
                                                MarkdownText::ImageAlign::Center));
    record->pages = {{QStringLiteral("旋转与长度"), body}, {QStringLiteral("操作提示"), tips}};
    if (database.createProjectWithRecord(QStringLiteral("线性代数（示例）"), record, error)) return true;
    if (fresh) QFile::remove(QDir(dir).filePath(id));
    return false;
}
