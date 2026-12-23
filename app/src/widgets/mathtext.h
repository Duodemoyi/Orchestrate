#pragma once
#include <QHash>
#include <QImage>
#include <QString>
#include <QVector>
#include <QTextFormat>

class QTextCursor;
class QTextDocument;

namespace MathText {
constexpr int SourceProperty = QTextFormat::UserProperty + 31;
struct Span { qsizetype start, length; QString code; bool display; };
using Images = QHash<QString, QImage>; // Delimited source -> 3x raster, local to one preview.
QImage displayImage(const QImage &raster, const QSize &size);
// Optionally return a byte per UTF-16 position, nonzero inside literal code.
QVector<Span> spans(const QString &source, QByteArray *codeMask = nullptr);
QString selectedText(const QTextCursor &cursor);
int expandedPosition(const QTextDocument &document, int position);
int collapsedPosition(const QTextDocument &document, int position);
}
