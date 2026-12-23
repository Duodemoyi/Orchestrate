#pragma once

#include "mathtext.h"
#include <QColor>
#include <QFont>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QTextBlockFormat>
#include <QTextDocumentFragment>
#include <QTextFormat>

class RecordImageStore;

// A source-preserving presentation. Offsets are UTF-16, as in QTextCursor.
// No HTML import or Markdown serialization is used on the save path.
namespace MarkdownText {
enum class Kind { Paragraph, Heading, List, Quote, Code, Formula, Table, Rule, Image };
enum class ImageAlign { Center, Left, Right };
enum class TextColor { Default, Red, Yellow, Rainbow };

constexpr int ImageObjectType = QTextFormat::UserObject + 1;
constexpr int ImageIdProperty = QTextFormat::UserProperty + 101;
constexpr int ImageAltProperty = QTextFormat::UserProperty + 102;
constexpr int ImageAlignProperty = QTextFormat::UserProperty + 103;
constexpr int ImageWidthProperty = QTextFormat::UserProperty + 104;
constexpr int ImageHeightProperty = QTextFormat::UserProperty + 105;
constexpr int ImageSourceStartProperty = QTextFormat::UserProperty + 106;
constexpr int ImageSourceLengthProperty = QTextFormat::UserProperty + 107;
constexpr int ImageRequestedWidthProperty = QTextFormat::UserProperty + 108;

struct ImageToken {
    int start = 0;
    int length = 0;
    QString alt;
    QString id;
    int width = 0; // 0 = auto fit
    ImageAlign align = ImageAlign::Center;
};

struct ColorRun {
    int sourceStart = 0;
    int sourceLength = 0;
    QString text;
    TextColor color = TextColor::Default;
};

struct ColorEditResult {
    QString text;
    int selectionStart = 0;
    int selectionEnd = 0;
};

struct ColorReplaceResult {
    int replaceStart = 0;
    int replaceLength = 0;
    QString replacement;
    int cursorPosition = 0;
};

struct Cell { int start = 0, length = 0; };
struct Block {
    int start = 0;
    QString text;
    Kind kind = Kind::Paragraph;
    int level = 0, prefix = 0;
    QVector<QVector<Cell>> rows;
    QVector<Qt::Alignment> alignments;
    ImageToken image;
};
struct Rendered {
    QTextDocumentFragment fragment;
    QVector<int> sourcePositions;
    QString key;
    QTextBlockFormat firstBlockFormat;
    int length() const { return sourcePositions.size() - 1; }
};

QString alignName(ImageAlign align);
ImageAlign parseAlignName(const QString &name, ImageAlign fallback = ImageAlign::Center);
QString formatImageMarkdown(const QString &id, const QString &alt = {},
                            int width = 0, ImageAlign align = ImageAlign::Center);
QVector<ImageToken> imageTokens(const QString &text);
bool parseStandaloneImage(const QString &line, ImageToken *token);
QSizeF resolveImageSize(const QSize &naturalSize, int requestedWidth, qreal viewportWidth);

QString colorName(TextColor color);
TextColor parseColorName(const QString &name);
QColor resolvedColor(TextColor color, int charIndex = 0, int totalChars = 1);
QString stripColorMarkup(const QString &text);
QString cleanupEmptyColorTags(const QString &text);
QVector<ColorRun> parseColorRuns(const QString &text);
ColorEditResult applyTextColor(const QString &source, int start, int end,
                               TextColor color, bool preserveMarkdownPrefixes = true);
ColorReplaceResult replacePreservingColorTags(const QString &source, int start, int length,
                                              const QString &replacement, bool markdownBlocks = true);
QString extractSelectionSource(const QString &source, int start, int end, bool markdownBlocks = true);
// Return only [start, end), using the surrounding document to protect code and formulas.
QString restoreEscapes(const QString &source, int start, int end);
QPair<int, int> wordDeleteRange(const QString &source, int position, bool backward, bool markdownBlocks = true);
int adjustCursorPastColorTag(const QString &source, int position, bool backward);
void renderPlainColoredLine(QTextDocument &document, const QString &source,
                            const QFont &font, QVector<int> *sourcePositions = nullptr);

QVector<Block> parse(const QString &source);
Rendered render(const Block &block, const QFont &font, const MathText::Images &images,
                int activeStart = -1, int activeEnd = -1, qreal devicePixelRatio = 1,
                const RecordImageStore *imageStore = nullptr, qreal viewportWidth = 640);
QString cacheKey(const Block &block, int activeStart, int activeEnd, int viewportBucket = 0);
}
