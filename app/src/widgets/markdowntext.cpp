#include "markdowntext.h"
#include "recordimagestore.h"
#include "textlayoutguard.h"
#include "ui/theme.h"
#include <QBuffer>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextImageFormat>
#include <QTextTable>
#include <algorithm>
#include <cmath>

namespace {
using namespace MarkdownText;

bool escaped(const QString &s, int i)
{
    int count = 0;
    while (i > 0 && s.at(--i) == '\\') ++count;
    return count % 2;
}

QVector<Cell> cells(const QString &line, int offset)
{
    QVector<Cell> result;
    int first = 0, last = line.size();
    while (first < last && line.at(first).isSpace()) ++first;
    while (last > first && line.at(last - 1).isSpace()) --last;
    if (first < last && line.at(first) == '|') ++first;
    if (last > first && line.at(last - 1) == '|' && !escaped(line, last - 1)) --last;
    int start = first;
    for (int i = first; i <= last; ++i) {
        // GFM requires pipes inside code spans and formulas to be escaped too.
        if (i != last && (line.at(i) != '|' || escaped(line, i))) continue;
        int a = start, b = i;
        while (a < b && line.at(a).isSpace()) ++a;
        while (b > a && line.at(b - 1).isSpace()) --b;
        result.append({offset + a, b - a});
        start = i + 1;
    }
    return result;
}

const QRegularExpression &imageRegex()
{
    static const QRegularExpression re(QStringLiteral(
        "!\\[([^\\]\\r\\n]*)\\]\\(record-image:([0-9a-f]{32}\\.(?:png|jpg|webp))\\)(?:\\{([^}\\r\\n]*)\\})?"));
    return re;
}

ImageToken parseImageMatch(const QRegularExpressionMatch &match)
{
    ImageToken token;
    token.start = int(match.capturedStart());
    token.length = int(match.capturedLength());
    token.alt = match.captured(1);
    token.id = match.captured(2);
    const QString attrs = match.captured(3).trimmed();
    if (!attrs.isEmpty()) {
        for (const QString &part : attrs.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts)) {
            const int eq = part.indexOf(QLatin1Char('='));
            if (eq <= 0) continue;
            const QString key = part.left(eq).trimmed().toLower();
            const QString val = part.mid(eq + 1).trimmed().toLower();
            if (key == QStringLiteral("width") || key == QStringLiteral("w")) {
                bool ok = false;
                QString digits = val;
                if (digits.endsWith(QStringLiteral("px"))) digits.chop(2);
                const int parsed = digits.toInt(&ok);
                if (ok && parsed > 0) token.width = qBound(48, parsed, 2400);
            } else if (key == QStringLiteral("align") || key == QStringLiteral("wrap")) {
                token.align = parseAlignName(val, token.align);
            }
        }
    }
    return token;
}

bool matchColorOpen(const QString &text, int pos, int end, TextColor *color, int *tagLength)
{
    if (pos + 9 >= end || text.at(pos) != QLatin1Char('{')) return false;
    static const QString prefix = QStringLiteral("{color:");
    if (!QStringView(text).mid(pos, prefix.size()).startsWith(prefix)) return false;
    const int closeBrace = text.indexOf(QLatin1Char('}'), pos + prefix.size());
    if (closeBrace < 0 || closeBrace >= end) return false;
    const TextColor parsed = parseColorName(text.mid(pos + prefix.size(), closeBrace - pos - prefix.size()));
    if (parsed == TextColor::Default) return false;
    *color = parsed;
    *tagLength = closeBrace - pos + 1;
    return true;
}

int findMatchingColorClose(const QString &text, int from, int end)
{
    static const QString closeTag = QStringLiteral("{/color}");
    int depth = 1;
    for (int i = from; i < end;) {
        TextColor nested = TextColor::Default;
        int openLen = 0;
        if (matchColorOpen(text, i, end, &nested, &openLen)) {
            ++depth;
            i += openLen;
            continue;
        }
        if (i + closeTag.size() <= end && QStringView(text).mid(i, closeTag.size()) == closeTag) {
            if (--depth == 0) return i;
            i += closeTag.size();
            continue;
        }
        ++i;
    }
    return -1;
}

QColor interpolateColor(const QColor &a, const QColor &b, qreal t)
{
    const auto lerp = [t](int x, int y) { return qRound(x + (y - x) * t); };
    return QColor(lerp(a.red(), b.red()), lerp(a.green(), b.green()), lerp(a.blue(), b.blue()));
}

int countVisibleRainbowChars(const QString &text)
{
    int count = 0;
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (ch.isHighSurrogate() && i + 1 < text.size() && text.at(i + 1).isLowSurrogate()) ++i;
        if (!ch.isSpace()) ++count;
    }
    return count;
}

struct RainbowState {
    bool active = false;
    int index = 0;
    int total = 1;
};

int countRainbowCharsInMarkdown(const QString &part)
{
    // Count visible non-space chars ignoring common inline markdown delimiters for balanced rainbow spread.
    int count = 0;
    for (int i = 0; i < part.size(); ++i) {
        const QChar ch = part.at(i);
        if (ch == QLatin1Char('*') || ch == QLatin1Char('_') || ch == QLatin1Char('~') || ch == QLatin1Char('`'))
            continue;
        if (ch.isHighSurrogate() && i + 1 < part.size() && part.at(i + 1).isLowSurrogate()) ++i;
        if (!ch.isSpace()) ++count;
    }
    return qMax(1, count);
}

struct EditableChar {
    QChar ch;
    TextColor color = TextColor::Default;
    bool selected = false;
};

QString rewriteColoredSlice(const QString &slice, int selStart, int selEnd, TextColor targetColor,
                            int *newSelStart, int *newSelEnd)
{
    if (selEnd <= selStart || slice.isEmpty()) {
        if (newSelStart) *newSelStart = selStart;
        if (newSelEnd) *newSelEnd = selEnd;
        return slice;
    }
    const auto runs = parseColorRuns(slice);
    QVector<EditableChar> chars;
    chars.reserve(slice.size());
    for (const auto &run : runs) {
        for (int i = 0; i < run.text.size(); ++i) {
            const int srcPos = run.sourceStart + i;
            const bool selected = srcPos >= selStart && srcPos < selEnd;
            chars.append({run.text.at(i), selected ? targetColor : run.color, selected});
        }
    }
    QString out;
    out.reserve(slice.size() + 32);
    int firstSel = -1, lastSel = -1;
    for (int i = 0; i < chars.size();) {
        const TextColor color = chars[i].color;
        int j = i + 1;
        while (j < chars.size() && chars[j].color == color) ++j;
        if (color != TextColor::Default) out += QStringLiteral("{color:%1}").arg(colorName(color));
        for (int k = i; k < j; ++k) {
            if (chars[k].selected) {
                if (firstSel < 0) firstSel = out.size();
                lastSel = out.size() + 1;
            }
            out.append(chars[k].ch);
        }
        if (color != TextColor::Default) out += QStringLiteral("{/color}");
        i = j;
    }
    if (firstSel < 0) firstSel = lastSel = qBound(0, selStart, int(out.size()));
    if (newSelStart) *newSelStart = firstSel;
    if (newSelEnd) *newSelEnd = lastSel;
    return out;
}

class Writer {
public:
    QTextDocument document;
    QTextCursor cursor{&document};
    QVector<int> positions;
    const Block &block;
    const MathText::Images &images;
    qreal dpr;
    const RecordImageStore *imageStore;
    qreal viewportWidth;
    Writer(const Block &b, const QFont &font, const MathText::Images &im, qreal ratio,
           const RecordImageStore *store, qreal viewportW)
        : block(b), images(im), dpr(ratio), imageStore(store), viewportWidth(viewportW)
    {
        document.setDefaultFont(font);
        document.setDocumentMargin(0);
        document.setUndoRedoEnabled(false);
        positions.append(0);
    }
    void point(int p, int source)
    {
        while (positions.size() <= p) positions.append(source);
        positions[p] = source;
    }
    void text(int start, int length, const QTextCharFormat &format, RainbowState *rainbow = nullptr)
    {
        if (length <= 0) return;
        if (!rainbow || !rainbow->active) {
            const int pos = cursor.position();
            cursor.insertText(block.text.mid(start, length), format);
            for (int i = 0; i <= length; ++i) point(pos + i, start + i);
            return;
        }
        const int end = start + length;
        for (int i = start; i < end;) {
            int step = 1;
            const QChar ch = block.text.at(i);
            if (ch.isHighSurrogate() && i + 1 < end && block.text.at(i + 1).isLowSurrogate()) step = 2;
            QTextCharFormat charFmt = format;
            if (!ch.isSpace()) {
                charFmt.setForeground(resolvedColor(TextColor::Rainbow, rainbow->index++, rainbow->total));
            }
            const int pos = cursor.position();
            cursor.insertText(block.text.mid(i, step), charFmt);
            for (int k = 0; k <= step; ++k) point(pos + k, i + k);
            i += step;
        }
    }
    void literal(const QString &value, int start, int end, const QTextCharFormat &format)
    {
        const int pos = cursor.position();
        cursor.insertText(value, format);
        for (int i = 0; i < value.size(); ++i) point(pos + i, start);
        point(cursor.position(), end);
    }
    void recordImage(const ImageToken &token)
    {
        const QSize natural = imageStore ? imageStore->imageSize(token.id) : QSize();
        const QSizeF resolved = resolveImageSize(natural, token.width, viewportWidth);
        QTextImageFormat fmt;
        fmt.setObjectType(ImageObjectType);
        fmt.setProperty(ImageIdProperty, token.id);
        fmt.setProperty(ImageAltProperty, token.alt);
        fmt.setProperty(ImageAlignProperty, int(token.align));
        fmt.setProperty(ImageWidthProperty, resolved.width());
        fmt.setProperty(ImageHeightProperty, resolved.height());
        fmt.setProperty(ImageRequestedWidthProperty, token.width);
        fmt.setProperty(ImageSourceStartProperty, block.start + token.start);
        fmt.setProperty(ImageSourceLengthProperty, token.length);
        fmt.setToolTip(token.alt.isEmpty() ? QStringLiteral("图片") : token.alt);

        const int pos = cursor.position();
        cursor.insertText(QString(QChar::ObjectReplacementCharacter), fmt);
        point(pos, token.start);
        point(pos + 1, token.start + token.length);
    }
    void formula(int start, int length, const QTextCharFormat &style)
    {
        const auto raw = block.text.mid(start, length);
        if (!images.contains(raw)) { text(start, length, style); return; }
        const auto original = images.value(raw);
        const qreal base = document.defaultFont().pointSizeF();
        const qreal scale = style.fontPointSize() > 0 && base > 0 ? style.fontPointSize() / base : 1;
        const QSizeF size(original.width() / 3.0 * scale, original.height() / 3.0 * scale);
        const auto image = MathText::displayImage(original, (size * dpr).toSize().expandedTo(QSize(1, 1)));
        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
        QTextImageFormat format;
        format.setName(QStringLiteral("data:image/png;base64,") + QString::fromLatin1(png.toBase64()));
        format.setWidth(size.width()); format.setHeight(size.height());
        format.setVerticalAlignment(QTextCharFormat::AlignMiddle);
        format.setProperty(MathText::SourceProperty, raw);
        format.setProperty(QTextFormat::ImageAltText, raw);
        format.setToolTip(raw);
        const int pos = cursor.position();
        cursor.insertImage(format);
        point(pos, start); point(pos + 1, start + length);
    }
    void activeText(int start, int length, const QTextCharFormat &style, RainbowState *rainbow = nullptr, int depth = 0)
    {
        if (length <= 0) return;
        if (depth > 8) { text(start, length, style, rainbow); return; }
        const int end = start + length;
        const QString part = block.text.mid(start, length);
        QHash<int, ImageToken> inlineImages;
        for (const auto &tok : imageTokens(part)) {
            ImageToken adjusted = tok;
            adjusted.start += start;
            inlineImages.insert(adjusted.start, adjusted);
        }
        int plain = start;
        for (int i = start; i < end;) {
            if (inlineImages.contains(i)) {
                text(plain, i - plain, style, rainbow);
                const auto tok = inlineImages.value(i);
                recordImage(tok);
                i += tok.length;
                plain = i;
                continue;
            }
            TextColor color = TextColor::Default;
            int openLen = 0;
            if (matchColorOpen(block.text, i, end, &color, &openLen)) {
                const int close = findMatchingColorClose(block.text, i + openLen, end);
                if (close >= i + openLen) {
                    text(plain, i - plain, style, rainbow);
                    const int innerStart = i + openLen;
                    const int innerLen = close - innerStart;
                    if (color == TextColor::Rainbow) {
                        RainbowState state{true, 0, qMax(1, countVisibleRainbowChars(block.text.mid(innerStart, innerLen)))};
                        activeText(innerStart, innerLen, style, &state, depth + 1);
                    } else {
                        QTextCharFormat inner = style;
                        inner.setForeground(resolvedColor(color));
                        activeText(innerStart, innerLen, inner, nullptr, depth + 1);
                    }
                    i = close + 8; // "{/color}".size()
                    plain = i;
                    continue;
                }
            }
            ++i;
        }
        text(plain, end - plain, style, rainbow);
    }
    void inlines(int start, int length, QTextCharFormat style, int depth = 0, RainbowState *rainbow = nullptr)
    {
        if (depth > 8) { text(start, length, style, rainbow); return; }
        const int end = start + length;
        const QString part = block.text.mid(start, length);
        QHash<int, int> formulas;
        for (const auto &span : MathText::spans(part)) formulas.insert(start + span.start, span.length);
        QHash<int, ImageToken> inlineImages;
        for (const auto &tok : imageTokens(part)) {
            ImageToken adjusted = tok;
            adjusted.start += start;
            inlineImages.insert(adjusted.start, adjusted);
        }
        int plain = start;
        for (int i = start; i < end;) {
            if (inlineImages.contains(i)) {
                text(plain, i - plain, style, rainbow);
                const auto tok = inlineImages.value(i);
                recordImage(tok);
                i += tok.length;
                plain = i;
                continue;
            }
            if (formulas.contains(i)) {
                text(plain, i - plain, style, rainbow);
                const int size = formulas.value(i);
                formula(i, size, style); i += size; plain = i; continue;
            }
            TextColor color = TextColor::Default;
            int openLen = 0;
            if (matchColorOpen(block.text, i, end, &color, &openLen)) {
                const int close = findMatchingColorClose(block.text, i + openLen, end);
                if (close >= i + openLen) {
                    text(plain, i - plain, style, rainbow);
                    const int innerStart = i + openLen;
                    const int innerLen = close - innerStart;
                    if (color == TextColor::Rainbow) {
                        RainbowState state{true, 0, countRainbowCharsInMarkdown(block.text.mid(innerStart, innerLen))};
                        inlines(innerStart, innerLen, style, depth + 1, &state);
                    } else {
                        QTextCharFormat inner = style;
                        inner.setForeground(resolvedColor(color));
                        inlines(innerStart, innerLen, inner, depth + 1, nullptr);
                    }
                    i = close + 8;
                    plain = i;
                    continue;
                }
            }
            const QChar ch = block.text.at(i);
            if (ch == '\\' && i + 1 < end && QStringLiteral("\\`*_{}[]()#+-.!|>~$").contains(block.text.at(i + 1))) {
                text(plain, i - plain, style, rainbow);
                if (rainbow && rainbow->active && !block.text.at(i + 1).isSpace()) {
                    QTextCharFormat litFmt = style;
                    litFmt.setForeground(resolvedColor(TextColor::Rainbow, rainbow->index++, rainbow->total));
                    literal(block.text.mid(i + 1, 1), i, i + 2, litFmt);
                } else {
                    literal(block.text.mid(i + 1, 1), i, i + 2, style);
                }
                i += 2; plain = i; continue;
            }
            if (ch == '`' || ch == '*' || ch == '_' || ch == '~') {
                int n = 1;
                while (i + n < end && block.text.at(i + n) == ch) ++n;
                if (ch != '`') n = qMin(n, ch == '~' ? 2 : 3);
                const QString marker(n, ch);
                int close = block.text.indexOf(marker, i + n);
                while (close >= 0 && close < end && escaped(block.text, close)) close = block.text.indexOf(marker, close + n);
                const bool wordUnderscore = ch == '_' && i > start && block.text.at(i - 1).isLetterOrNumber();
                if (!wordUnderscore && (ch != '~' || n == 2) && close > i + n && close + n <= end) {
                    text(plain, i - plain, style, rainbow);
                    QTextCharFormat inner = style;
                    if (ch == '`') { inner.setFontFamilies({QFontDatabase::systemFont(QFontDatabase::FixedFont).family()}); inner.setBackground(QColor(UiTheme::Sidebar)); }
                    else if (ch == '~') inner.setFontStrikeOut(true);
                    else { if (n >= 2) inner.setFontWeight(QFont::Bold); if (n % 2) inner.setFontItalic(true); }
                    if (ch == '`') text(i + n, close - i - n, inner, rainbow);
                    else inlines(i + n, close - i - n, inner, depth + 1, rainbow);
                    // Boundaries include the hidden delimiters when copied as source.
                    i = close + n; plain = i; continue;
                }
            }
            // Links remain inert text; external images/HTML are never loaded.
            if (ch == '[' && (i == start || block.text.at(i - 1) != '!')) {
                const int labelEnd = block.text.indexOf(QStringLiteral("]("), i + 1);
                const int urlEnd = labelEnd >= 0 ? block.text.indexOf(')', labelEnd + 2) : -1;
                if (labelEnd > i && urlEnd > labelEnd && urlEnd < end) {
                    text(plain, i - plain, style, rainbow);
                    auto link = style; link.setForeground(QColor(UiTheme::Accent)); link.setFontUnderline(true);
                    link.setToolTip(block.text.mid(labelEnd + 2, urlEnd - labelEnd - 2));
                    inlines(i + 1, labelEnd - i - 1, link, depth + 1, nullptr);
                    i = urlEnd + 1; plain = i; continue;
                }
            }
            ++i;
        }
        text(plain, end - plain, style, rainbow);
    }
};
} // namespace

QString MarkdownText::alignName(ImageAlign align)
{
    switch (align) {
    case ImageAlign::Center: return QStringLiteral("center");
    case ImageAlign::Left: return QStringLiteral("left");
    case ImageAlign::Right: return QStringLiteral("right");
    }
    return QStringLiteral("center");
}

MarkdownText::ImageAlign MarkdownText::parseAlignName(const QString &name, ImageAlign fallback)
{
    const QString lower = name.trimmed().toLower();
    if (lower == QStringLiteral("center")) return ImageAlign::Center;
    if (lower == QStringLiteral("left") || lower == QStringLiteral("block-left") || lower == QStringLiteral("float-left")) {
        return ImageAlign::Left;
    }
    if (lower == QStringLiteral("right") || lower == QStringLiteral("block-right") || lower == QStringLiteral("float-right")) {
        return ImageAlign::Right;
    }
    return fallback;
}

QString MarkdownText::formatImageMarkdown(const QString &id, const QString &alt, int width, ImageAlign align)
{
    QString cleanAlt = alt;
    cleanAlt.remove(QLatin1Char('['));
    cleanAlt.remove(QLatin1Char(']'));
    cleanAlt.remove(QLatin1Char('\r'));
    cleanAlt.remove(QLatin1Char('\n'));
    cleanAlt = cleanAlt.trimmed();
    if (cleanAlt.isEmpty()) cleanAlt = QStringLiteral("图片");

    QStringList attrs;
    if (width > 0) attrs.append(QStringLiteral("width=%1").arg(qBound(48, width, 2400)));
    if (align != ImageAlign::Center) attrs.append(QStringLiteral("align=%1").arg(alignName(align)));

    QString out = QStringLiteral("![%1](record-image:%2)").arg(cleanAlt, id);
    if (!attrs.isEmpty()) out += QStringLiteral("{%1}").arg(attrs.join(QLatin1Char(' ')));
    return out;
}

QVector<MarkdownText::ImageToken> MarkdownText::imageTokens(const QString &text)
{
    QVector<ImageToken> result;
    if (!text.contains(QStringLiteral("record-image:"))) return result;
    auto it = imageRegex().globalMatch(text);
    while (it.hasNext()) {
        const auto match = it.next();
        if (RecordImageStore::isValidId(match.captured(2))) {
            result.append(parseImageMatch(match));
        }
    }
    return result;
}

bool MarkdownText::parseStandaloneImage(const QString &line, ImageToken *token)
{
    if (!line.contains(QStringLiteral("record-image:"))) return false;
    const QString trimmed = line.trimmed();
    const auto match = imageRegex().match(trimmed);
    if (!match.hasMatch() || match.capturedStart() != 0 || match.capturedLength() != trimmed.size()) return false;
    if (!RecordImageStore::isValidId(match.captured(2))) return false;
    if (token) {
        *token = parseImageMatch(match);
        const int leading = int(line.indexOf(trimmed));
        token->start = leading;
        token->length = trimmed.size();
    }
    return true;
}

QSizeF MarkdownText::resolveImageSize(const QSize &naturalSize, int requestedWidth, qreal viewportWidth)
{
    const bool valid = naturalSize.isValid() && naturalSize.width() > 0 && naturalSize.height() > 0;
    const qreal natW = valid ? qreal(naturalSize.width()) : 240.0;
    const qreal natH = valid ? qreal(naturalSize.height()) : 136.0;
    const qreal aspect = natH / natW;
    const qreal safeViewport = viewportWidth > 0 ? viewportWidth : 640.0;
    const qreal maxWidth = qMax(120.0, safeViewport - 32.0);

    qreal width = 0;
    if (requestedWidth > 0) {
        width = qBound(48.0, qreal(requestedWidth), maxWidth);
    } else {
        const qreal autoCap = qMin(520.0, maxWidth * 0.88);
        width = qBound(48.0, qMin(natW, autoCap), maxWidth);
    }
    const qreal height = qMax(24.0, std::round(width * aspect));
    return QSizeF(std::round(width), height);
}

QString MarkdownText::colorName(TextColor color)
{
    switch (color) {
    case TextColor::Default: return {};
    case TextColor::Red: return QStringLiteral("red");
    case TextColor::Yellow: return QStringLiteral("yellow");
    case TextColor::Rainbow: return QStringLiteral("rainbow");
    }
    return {};
}

MarkdownText::TextColor MarkdownText::parseColorName(const QString &name)
{
    const QString lower = name.trimmed().toLower();
    if (lower == QStringLiteral("red")) return TextColor::Red;
    if (lower == QStringLiteral("yellow")) return TextColor::Yellow;
    if (lower == QStringLiteral("rainbow")) return TextColor::Rainbow;
    return TextColor::Default;
}

QColor MarkdownText::resolvedColor(TextColor color, int charIndex, int totalChars)
{
    const bool dark = UiTheme::Surface.lightnessF() < 0.5;
    switch (color) {
    case TextColor::Default:
        return UiTheme::Text;
    case TextColor::Red:
        return dark ? QColor(QStringLiteral("#ff6b6b")) : QColor(QStringLiteral("#d92d20"));
    case TextColor::Yellow:
        return dark ? QColor(QStringLiteral("#ffd43b")) : QColor(QStringLiteral("#c98a00"));
    case TextColor::Rainbow: {
        static const QColor lightStops[] = {
            QColor(QStringLiteral("#e03131")),
            QColor(QStringLiteral("#e8590c")),
            QColor(QStringLiteral("#d49b00")),
            QColor(QStringLiteral("#2b8a3e")),
            QColor(QStringLiteral("#1971c2")),
            QColor(QStringLiteral("#7048e8")),
        };
        static const QColor darkStops[] = {
            QColor(QStringLiteral("#ff6b6b")),
            QColor(QStringLiteral("#ffa94d")),
            QColor(QStringLiteral("#ffd43b")),
            QColor(QStringLiteral("#69db7c")),
            QColor(QStringLiteral("#4dabf7")),
            QColor(QStringLiteral("#b197fc")),
        };
        const QColor *stops = dark ? darkStops : lightStops;
        constexpr int stopCount = 6;
        if (totalChars <= 1) return stops[5];
        if (totalChars <= 18) {
            const qreal scaled = qBound(0.0, qreal(charIndex) / qreal(totalChars - 1), 1.0) * (stopCount - 1);
            const int i = qMin(stopCount - 2, int(scaled));
            return interpolateColor(stops[i], stops[i + 1], scaled - i);
        }
        const qreal wrapped = std::fmod(qMax(0.0, qreal(charIndex)) / 14.0, 1.0) * stopCount;
        const int i = int(wrapped) % stopCount;
        const int next = (i + 1) % stopCount;
        return interpolateColor(stops[i], stops[next], wrapped - int(wrapped));
    }
    }
    return UiTheme::Text;
}

QVector<MarkdownText::ColorRun> MarkdownText::parseColorRuns(const QString &text)
{
    QVector<ColorRun> runs;
    if (!text.contains(QStringLiteral("{color:"))) {
        if (!text.isEmpty()) runs.append({0, int(text.size()), text, TextColor::Default});
        return runs;
    }
    const int end = int(text.size());
    int plain = 0;
    for (int i = 0; i < end;) {
        TextColor color = TextColor::Default;
        int openLen = 0;
        if (matchColorOpen(text, i, end, &color, &openLen)) {
            const int close = findMatchingColorClose(text, i + openLen, end);
            if (close >= i + openLen) {
                if (i > plain) runs.append({plain, i - plain, text.mid(plain, i - plain), TextColor::Default});
                const int innerStart = i + openLen;
                const int innerLen = close - innerStart;
                // Flatten nested color tags cleanly so inner explicit colors win.
                const auto innerRuns = parseColorRuns(text.mid(innerStart, innerLen));
                for (const auto &inner : innerRuns) {
                    runs.append({innerStart + inner.sourceStart, inner.sourceLength,
                                 inner.text, inner.color == TextColor::Default ? color : inner.color});
                }
                i = close + 8;
                plain = i;
                continue;
            }
        }
        ++i;
    }
    if (plain < end) runs.append({plain, end - plain, text.mid(plain, end - plain), TextColor::Default});
    return runs;
}

QString MarkdownText::stripColorMarkup(const QString &text)
{
    if (!text.contains(QStringLiteral("{color:"))) return text;
    QString out;
    out.reserve(text.size());
    for (const auto &run : parseColorRuns(text)) out += run.text;
    return out;
}

QString MarkdownText::cleanupEmptyColorTags(const QString &text)
{
    if (!text.contains(QStringLiteral("{color:"))) return text;
    static const QRegularExpression emptyTag(QStringLiteral("\\{color:(?:red|yellow|rainbow)\\}\\{/color\\}"));
    QString result = text;
    while (true) {
        const QString next = QString(result).remove(emptyTag);
        if (next == result) break;
        result = next;
    }
    return result;
}

MarkdownText::ColorEditResult MarkdownText::applyTextColor(const QString &source, int start, int end,
                                                           TextColor color, bool preserveMarkdownPrefixes)
{
    int low = qBound(0, qMin(start, end), int(source.size()));
    int high = qBound(0, qMax(start, end), int(source.size()));
    if (low == high) return {source, low, high};

    if (!preserveMarkdownPrefixes) {
        int newLow = low, newHigh = high;
        const QString updated = rewriteColoredSlice(source, low, high, color, &newLow, &newHigh);
        return {updated, newLow, newHigh};
    }

    struct Range { int start = 0; int end = 0; };
    QVector<Range> editable;
    const auto blocks = parse(source);
    for (const auto &b : blocks) {
        const int bEnd = b.start + int(b.text.size());
        if (high <= b.start || low >= bEnd) continue;
        if (b.kind == Kind::Code || b.kind == Kind::Formula || b.kind == Kind::Rule || b.kind == Kind::Image) continue;
        if (b.kind == Kind::Table) {
            for (const auto &row : b.rows) {
                for (const auto &cell : row) {
                    const int cStart = b.start + cell.start;
                    const int cEnd = cStart + cell.length;
                    if (high > cStart && low < cEnd) editable.append({cStart, cEnd});
                }
            }
            continue;
        }
        int contentStart = b.start + b.prefix;
        if (contentStart >= bEnd) continue;
        // Split around inline image tokens and inline math formulas so they are never corrupted.
        QVector<Range> protectedRanges;
        for (const auto &tok : imageTokens(b.text)) {
            protectedRanges.append({b.start + tok.start, b.start + tok.start + tok.length});
        }
        for (const auto &span : MathText::spans(b.text)) {
            protectedRanges.append({int(b.start + span.start), int(b.start + span.start + span.length)});
        }
        std::sort(protectedRanges.begin(), protectedRanges.end(),
                  [](const Range &a, const Range &b) { return a.start < b.start; });
        int cursor = contentStart;
        for (const auto &p : protectedRanges) {
            if (p.start > cursor) {
                const int s = cursor, e = qMin(p.start, bEnd);
                if (high > s && low < e) editable.append({s, e});
            }
            cursor = qMax(cursor, p.end);
        }
        if (cursor < bEnd && high > cursor && low < bEnd) editable.append({cursor, bEnd});
    }

    if (editable.isEmpty()) return {source, low, high};

    QString out;
    out.reserve(source.size() + editable.size() * 24);
    int copied = 0;
    int newLow = -1, newHigh = -1;
    for (const auto &range : editable) {
        if (range.start > copied) out += source.mid(copied, range.start - copied);
        const int sliceSelStart = qMax(0, low - range.start);
        const int sliceSelEnd = qMin(range.end - range.start, high - range.start);
        int localStart = 0, localEnd = 0;
        const QString rewritten = rewriteColoredSlice(source.mid(range.start, range.end - range.start),
                                                      sliceSelStart, sliceSelEnd, color, &localStart, &localEnd);
        const int base = int(out.size());
        out += rewritten;
        if (sliceSelEnd > sliceSelStart) {
            if (newLow < 0) newLow = base + localStart;
            newHigh = base + localEnd;
        }
        copied = range.end;
    }
    if (copied < source.size()) out += source.mid(copied);
    if (newLow < 0) { newLow = low; newHigh = high; }
    return {out, newLow, newHigh};
}

MarkdownText::ColorReplaceResult MarkdownText::replacePreservingColorTags(
    const QString &source, int start, int length, const QString &replacement, bool markdownBlocks)
{
    const int total = int(source.size());
    const int s = qBound(0, start, total);
    const int e = qBound(s, start + qMax(0, length), total);
    if (!source.contains(QStringLiteral("{color:"))) {
        return {s, e - s, replacement, s + int(replacement.size())};
    }

    int lineStart = (s > 0) ? source.lastIndexOf(QLatin1Char('\n'), s - 1) : -1;
    lineStart = (lineStart >= 0) ? lineStart + 1 : 0;
    int lineEnd = source.indexOf(QLatin1Char('\n'), e);
    if (lineEnd < 0) lineEnd = total;

    const QString slice = source.mid(lineStart, lineEnd - lineStart);
    if (!slice.contains(QStringLiteral("{color:"))) {
        return {s, e - s, replacement, s + int(replacement.size())};
    }

    QVector<QPair<int, int>> literalRanges;
    if (markdownBlocks) {
        for (const auto &b : parse(source)) {
            if (b.kind == Kind::Code || b.kind == Kind::Formula) {
                const int bEnd = b.start + int(b.text.size());
                if (bEnd > lineStart && b.start < lineEnd) {
                    literalRanges.append({b.start, bEnd});
                }
            }
        }
    }
    const auto isLiteralLine = [&](int absStart, int absEnd) {
        for (const auto &r : literalRanges) {
            if (absStart >= r.first && absEnd <= r.second) return true;
        }
        return false;
    };

    struct Slot {
        QChar ch;
        TextColor color = TextColor::Default;
        int srcPos = -1;
    };
    QVector<Slot> charSlots;
    charSlots.reserve(slice.size());
    bool anyColorParsed = false;
    int pos = 0;
    while (pos <= slice.size()) {
        const int nl = slice.indexOf(QLatin1Char('\n'), pos);
        const bool hasNl = nl >= 0;
        const int segEnd = hasNl ? nl : int(slice.size());
        const QString line = slice.mid(pos, segEnd - pos);
        const bool literal = isLiteralLine(lineStart + pos, lineStart + segEnd);
        if (literal || !line.contains(QStringLiteral("{color:"))) {
            for (int k = 0; k < line.size(); ++k) {
                charSlots.append({line.at(k), TextColor::Default, pos + k});
            }
        } else {
            const auto runs = parseColorRuns(line);
            for (const auto &run : runs) {
                if (run.color != TextColor::Default) anyColorParsed = true;
                for (int k = 0; k < run.text.size(); ++k) {
                    charSlots.append({run.text.at(k), run.color, pos + run.sourceStart + k});
                }
            }
        }
        if (!hasNl) break;
        charSlots.append({QLatin1Char('\n'), TextColor::Default, nl});
        pos = nl + 1;
    }
    if (!anyColorParsed) {
        return {s, e - s, replacement, s + int(replacement.size())};
    }

    const int localStart = s - lineStart;
    const int localEnd = e - lineStart;
    QVector<Slot> before, removed, after;
    before.reserve(charSlots.size());
    after.reserve(charSlots.size());
    for (const auto &sl : charSlots) {
        if (sl.srcPos < localStart) before.append(sl);
        else if (sl.srcPos < localEnd) removed.append(sl);
        else after.append(sl);
    }

    TextColor insertColor = TextColor::Default;
    if (!removed.isEmpty()) {
        TextColor uniform = TextColor::Default;
        bool sawVisible = false;
        bool consistent = true;
        for (const auto &sl : removed) {
            if (sl.ch == QLatin1Char('\n')) continue;
            if (!sawVisible) { uniform = sl.color; sawVisible = true; }
            else if (sl.color != uniform) { consistent = false; break; }
        }
        if (sawVisible && consistent) insertColor = uniform;
    } else {
        const bool hasPrev = !before.isEmpty() && before.last().ch != QLatin1Char('\n');
        const bool hasNext = !after.isEmpty() && after.first().ch != QLatin1Char('\n');
        const TextColor prevColor = hasPrev ? before.last().color : TextColor::Default;
        const TextColor nextColor = hasNext ? after.first().color : TextColor::Default;
        if (prevColor != TextColor::Default) {
            if (prevColor == nextColor) {
                insertColor = prevColor;
            } else if (localStart + 8 <= slice.size()
                       && QStringView(slice).mid(localStart, 8) == QStringLiteral("{/color}")) {
                insertColor = prevColor;
            }
        }
    }

    QVector<Slot> inserted;
    if (!replacement.isEmpty()) {
        inserted.reserve(replacement.size());
        const bool repHasColor = replacement.contains(QStringLiteral("{color:"));
        int rPos = 0;
        while (rPos <= replacement.size()) {
            const int nl = replacement.indexOf(QLatin1Char('\n'), rPos);
            const bool hasNl = nl >= 0;
            const int segEnd = hasNl ? nl : int(replacement.size());
            const QString line = replacement.mid(rPos, segEnd - rPos);
            if (repHasColor && line.contains(QStringLiteral("{color:"))) {
                for (const auto &run : parseColorRuns(line)) {
                    for (int k = 0; k < run.text.size(); ++k) {
                        inserted.append({run.text.at(k), run.color, -1});
                    }
                }
            } else {
                const TextColor lineColor = (markdownBlocks && parseStandaloneImage(line, nullptr))
                    ? TextColor::Default : insertColor;
                for (int k = 0; k < line.size(); ++k) {
                    inserted.append({line.at(k), lineColor, -1});
                }
            }
            if (!hasNl) break;
            inserted.append({QLatin1Char('\n'), TextColor::Default, -1});
            rPos = nl + 1;
        }
    }

    QVector<Slot> merged;
    merged.reserve(before.size() + inserted.size() + after.size());
    merged += before;
    merged += inserted;
    merged += after;

    const int markerSlot = int(before.size() + inserted.size());
    const bool keepInsideTag = (!inserted.isEmpty() && inserted.last().ch != QLatin1Char('\n')
                                && inserted.last().color != TextColor::Default)
        || (inserted.isEmpty() && !removed.isEmpty()
            && markerSlot > 0 && merged[markerSlot - 1].ch != QLatin1Char('\n')
            && merged[markerSlot - 1].color != TextColor::Default);

    QString out;
    out.reserve(slice.size() + replacement.size() + 32);
    int cursorInOut = -1;
    int idx = 0;
    while (idx < merged.size()) {
        if (idx == markerSlot && cursorInOut < 0) cursorInOut = int(out.size());
        if (merged[idx].ch == QLatin1Char('\n')) {
            out.append(QLatin1Char('\n'));
            ++idx;
            continue;
        }
        const TextColor runColor = merged[idx].color;
        int j = idx + 1;
        while (j < merged.size() && merged[j].ch != QLatin1Char('\n') && merged[j].color == runColor) ++j;
        if (runColor != TextColor::Default) out += QStringLiteral("{color:%1}").arg(colorName(runColor));
        for (int k = idx; k < j; ++k) {
            if (k == markerSlot && cursorInOut < 0) cursorInOut = int(out.size());
            out.append(merged[k].ch);
        }
        if (j == markerSlot && cursorInOut < 0 && keepInsideTag && runColor != TextColor::Default) {
            cursorInOut = int(out.size());
        }
        if (runColor != TextColor::Default) out += QStringLiteral("{/color}");
        if (j == markerSlot && cursorInOut < 0) cursorInOut = int(out.size());
        idx = j;
    }
    if (cursorInOut < 0) cursorInOut = int(out.size());

    int cp = 0;
    const int minLen = qMin(int(slice.size()), int(out.size()));
    while (cp < minLen && slice.at(cp) == out.at(cp)) ++cp;
    int cs = 0;
    while (cs < minLen - cp && slice.at(slice.size() - 1 - cs) == out.at(out.size() - 1 - cs)) ++cs;
    return {lineStart + cp, int(slice.size()) - cp - cs,
            out.mid(cp, int(out.size()) - cp - cs), lineStart + cursorInOut};
}

QString MarkdownText::restoreEscapes(const QString &source, int start, int end)
{
    start = qBound(0, start, int(source.size()));
    end = qBound(start, end, int(source.size()));
    const auto text = QStringView(source).first(end);
    if (!text.sliced(start).contains('\\')) return source.mid(start, end - start);

    // A selection can start halfway through a code sample. Keep the original
    // offsets until all pairs have been matched, including bold around code.
    QByteArray literal;
    const auto protect = [&](int pos, int length) {
        std::fill(literal.begin() + pos, literal.begin() + pos + length, 1);
    };
    for (const auto &span : MathText::spans(source, &literal)) protect(span.start, span.length);
    for (const auto &image : imageTokens(source)) protect(image.start, image.length);

    QByteArray drop(end, 0);
    const auto findClose = [&](int from, int limit, QStringView marker) {
        const auto range = text.first(limit);
        for (int at = range.indexOf(marker, from); at >= 0; at = range.indexOf(marker, at + 1)) {
            if (text[at - 1] == '\\') continue;
            // A doubled delimiter must never bridge a code sample or another formula.
            if (QByteArrayView(literal).sliced(from, at - from + 1).contains(char(1))) return -1;
            return at;
        }
        return -1;
    };
    static const QRegularExpression path(QStringLiteral(R"((?:[A-Za-z]:|\.{1,2}|\\\\[\w.-]+)\\)"),
                                         QRegularExpression::UseUnicodePropertiesOption);
    bool continued = false;
    for (int line = start; line < end;) {
        int stop = text.indexOf('\n', line);
        if (stop < 0) stop = end;
        int first = line;
        while (first < stop && text[first] == ' ') ++first;
        int strong = -1;
        bool changed = false;
        for (int i = first; i < stop; ++i) {
            if (text[i] != '\\' || literal.at(i) || (i && text[i - 1] == '\\')) continue;
            const auto rest = text.sliced(i, stop - i);
            if (i == first && (line == 0 || text[line - 1] == '\n') && rest.size() > 2
                && QStringView(u"-+*").contains(rest[1]) && rest[2] == ' ') {
                drop[i] = 1;
                changed = true;
            } else if (rest.startsWith(u"\\`")) {
                const int close = findClose(i + 2, stop, u"\\`");
                if (close > i + 2) {
                    drop[i] = drop[close] = 1;
                    i = close + 1;
                    changed = true;
                }
            } else if (rest.startsWith(u"\\*\\*")) {
                if (strong < 0) strong = i;
                else if (i > strong + 4) {
                    drop[strong] = drop[strong + 2] = drop[i] = drop[i + 2] = 1;
                    strong = -1;
                    changed = true;
                }
                i += 3;
            } else if (rest.startsWith(u"\\\\(") || rest.startsWith(u"\\\\[")) {
                const bool display = rest[2] == '[';
                const int limit = qMin(display ? end : stop, i + 4096 + 6);
                const int close = findClose(i + 3, limit, display ? u"\\\\]" : u"\\\\)");
                if (close <= i + 3) continue;
                drop[i] = drop[close] = 1;
                // Only a braced subscript in doubled delimiters is ambiguous.
                // Leave TeX commands, literal underscores and matrix row breaks alone.
                for (int j = i + 3; j < close; ++j) {
                    if (text[j] != '\\') continue;
                    const int run = j;
                    while (j < close && text[j] == '\\') ++j;
                    if ((j - run == 1 || j - run == 3) && text.sliced(j).startsWith(u"_{"))
                        std::fill(drop.begin() + run, drop.begin() + j, 1);
                }
                i = close + 2;
                if (i >= stop) {
                    stop = text.indexOf('\n', i);
                    if (stop < 0) stop = end;
                    strong = -1;
                }
                changed = true;
            }
        }
        // Strip exported hard breaks only on a repaired line or its blank continuation.
        const bool hardBreak = stop > first && stop < source.size() && source[stop] == '\n'
            && text[stop - 1] == '\\' && !literal.at(stop - 1);
        if (stop == first + 1) continued = continued && hardBreak;
        else continued = changed && hardBreak && text[stop - 2] != '\\'
            && !path.matchView(text.sliced(line, stop - line)).hasMatch();
        if (continued) drop[stop - 1] = 1;
        line = stop + 1;
    }
    QString result;
    result.reserve(end - start);
    for (int i = start; i < end; ++i) if (!drop.at(i)) result += text[i];
    return result;
}

QString MarkdownText::extractSelectionSource(const QString &source, int start, int end, bool markdownBlocks)
{
    const int total = int(source.size());
    const int low = qBound(0, qMin(start, end), total);
    const int high = qBound(low, qMax(start, end), total);
    if (low == high) return {};
    if (!source.contains(QStringLiteral("{color:"))) return source.mid(low, high - low);

    int lineStart = (low > 0) ? source.lastIndexOf(QLatin1Char('\n'), low - 1) : -1;
    lineStart = (lineStart >= 0) ? lineStart + 1 : 0;
    int lineEnd = source.indexOf(QLatin1Char('\n'), high);
    if (lineEnd < 0) lineEnd = total;

    const QString slice = source.mid(lineStart, lineEnd - lineStart);
    if (!slice.contains(QStringLiteral("{color:"))) return source.mid(low, high - low);

    QVector<QPair<int, int>> literalRanges;
    if (markdownBlocks) {
        for (const auto &b : parse(source)) {
            if (b.kind == Kind::Code || b.kind == Kind::Formula) {
                const int bEnd = b.start + int(b.text.size());
                if (bEnd > lineStart && b.start < lineEnd) literalRanges.append({b.start, bEnd});
            }
        }
    }
    const auto isLiteralLine = [&](int absStart, int absEnd) {
        for (const auto &r : literalRanges) {
            if (absStart >= r.first && absEnd <= r.second) return true;
        }
        return false;
    };

    QString out;
    out.reserve(high - low + 24);
    int pos = lineStart;
    while (pos <= lineEnd) {
        int nl = source.indexOf(QLatin1Char('\n'), pos);
        const bool hasNl = nl >= 0 && nl < lineEnd;
        const int segEnd = hasNl ? nl : lineEnd;
        const QString line = source.mid(pos, segEnd - pos);
        const bool literal = isLiteralLine(pos, segEnd);
        if (literal || !line.contains(QStringLiteral("{color:"))) {
            const int a = qMax(low, pos);
            const int b = qMin(high, segEnd);
            if (b > a) out += source.mid(a, b - a);
        } else {
            const auto runs = parseColorRuns(line);
            for (const auto &run : runs) {
                const int runAbsStart = pos + run.sourceStart;
                const int runAbsEnd = runAbsStart + run.sourceLength;
                const int a = qMax(low, runAbsStart);
                const int b = qMin(high, runAbsEnd);
                if (b <= a) continue;
                const QString part = run.text.mid(a - runAbsStart, b - a);
                if (run.color != TextColor::Default) {
                    out += QStringLiteral("{color:%1}%2{/color}").arg(colorName(run.color), part);
                } else {
                    out += part;
                }
            }
        }
        if (!hasNl) break;
        if (nl >= low && nl < high) out.append(QLatin1Char('\n'));
        pos = nl + 1;
    }
    return out;
}

QPair<int, int> MarkdownText::wordDeleteRange(const QString &source, int position, bool backward, bool markdownBlocks)
{
    const int total = int(source.size());
    if (total == 0 || !source.contains(QStringLiteral("{color:"))) return {-1, -1};
    const int pos = adjustCursorPastColorTag(source, qBound(0, position, total), backward);

    int lineStart = (pos > 0) ? source.lastIndexOf(QLatin1Char('\n'), pos - 1) : -1;
    lineStart = (lineStart >= 0) ? lineStart + 1 : 0;
    int lineEnd = source.indexOf(QLatin1Char('\n'), pos);
    if (lineEnd < 0) lineEnd = total;

    if (backward && pos == lineStart) {
        return lineStart > 0 ? QPair<int, int>{lineStart - 1, lineStart} : QPair<int, int>{0, 0};
    }
    if (!backward && pos == lineEnd) {
        return lineEnd < total ? QPair<int, int>{lineEnd, lineEnd + 1} : QPair<int, int>{total, total};
    }

    const QString line = source.mid(lineStart, lineEnd - lineStart);
    if (!line.contains(QStringLiteral("{color:"))) return {-1, -1};
    if (markdownBlocks) {
        for (const auto &b : parse(source)) {
            if ((b.kind == Kind::Code || b.kind == Kind::Formula)
                && lineStart >= b.start && lineEnd <= b.start + int(b.text.size())) {
                return {-1, -1};
            }
        }
    }

    QString visible;
    QVector<int> srcPositions;
    visible.reserve(line.size());
    srcPositions.reserve(line.size() + 1);
    for (const auto &run : parseColorRuns(line)) {
        for (int k = 0; k < run.text.size(); ++k) {
            srcPositions.append(lineStart + run.sourceStart + k);
            visible.append(run.text.at(k));
        }
    }
    srcPositions.append(lineEnd);

    int viewPos = 0;
    while (viewPos < visible.size() && srcPositions.at(viewPos) < pos) ++viewPos;

    QTextDocument doc;
    doc.setPlainText(visible);
    QTextCursor c(&doc);
    c.setPosition(viewPos);
    c.movePosition(backward ? QTextCursor::PreviousWord : QTextCursor::NextWord, QTextCursor::KeepAnchor);
    const int vStart = c.selectionStart();
    const int vEnd = c.selectionEnd();
    if (vStart == vEnd) return {pos, pos};
    return {srcPositions.at(qBound(0, vStart, int(srcPositions.size()) - 1)),
            srcPositions.at(qBound(0, vEnd, int(srcPositions.size()) - 1))};
}

int MarkdownText::adjustCursorPastColorTag(const QString &source, int position, bool backward)
{
    int pos = qBound(0, position, int(source.size()));
    static const QString closeTag = QStringLiteral("{/color}");
    bool moved = true;
    while (moved) {
        moved = false;
        if (backward) {
            if (pos >= closeTag.size() && QStringView(source).mid(pos - closeTag.size(), closeTag.size()) == closeTag) {
                pos -= int(closeTag.size());
                moved = true;
                continue;
            }
            if (pos > 0 && source.at(pos - 1) == QLatin1Char('}')) {
                const int brace = source.lastIndexOf(QStringLiteral("{color:"), pos - 1);
                TextColor c = TextColor::Default;
                int len = 0;
                if (brace >= 0 && matchColorOpen(source, brace, int(source.size()), &c, &len) && brace + len == pos) {
                    pos = brace;
                    moved = true;
                    continue;
                }
            }
        } else {
            TextColor c = TextColor::Default;
            int len = 0;
            if (matchColorOpen(source, pos, int(source.size()), &c, &len)) {
                pos += len;
                moved = true;
                continue;
            }
            if (pos + closeTag.size() <= source.size() && QStringView(source).mid(pos, closeTag.size()) == closeTag) {
                pos += int(closeTag.size());
                moved = true;
                continue;
            }
        }
    }
    return pos;
}

void MarkdownText::renderPlainColoredLine(QTextDocument &document, const QString &source,
                                          const QFont &font, QVector<int> *sourcePositions)
{
    document.clear();
    document.setDefaultFont(font);
    document.setDocumentMargin(0);
    QTextCursor cursor(&document);
    QTextCharFormat base;
    base.setFont(font);
    base.setForeground(UiTheme::Text);

    if (sourcePositions) {
        sourcePositions->clear();
        sourcePositions->append(0);
    }
    const auto setPoint = [&](int viewPos, int srcPos) {
        if (!sourcePositions) return;
        while (sourcePositions->size() <= viewPos) sourcePositions->append(srcPos);
        (*sourcePositions)[viewPos] = srcPos;
    };

    const auto runs = parseColorRuns(source);
    for (const auto &run : runs) {
        if (run.color == TextColor::Rainbow) {
            const int total = qMax(1, countVisibleRainbowChars(run.text));
            int visibleIndex = 0;
            for (int i = 0; i < run.text.size();) {
                int step = 1;
                const QChar ch = run.text.at(i);
                if (ch.isHighSurrogate() && i + 1 < run.text.size() && run.text.at(i + 1).isLowSurrogate()) step = 2;
                QTextCharFormat fmt = base;
                if (!ch.isSpace()) fmt.setForeground(resolvedColor(TextColor::Rainbow, visibleIndex++, total));
                const int pos = cursor.position();
                cursor.insertText(run.text.mid(i, step), fmt);
                for (int k = 0; k <= step; ++k) setPoint(pos + k, run.sourceStart + i + k);
                i += step;
            }
        } else {
            QTextCharFormat fmt = base;
            if (run.color != TextColor::Default) fmt.setForeground(resolvedColor(run.color));
            const int pos = cursor.position();
            cursor.insertText(run.text, fmt);
            for (int k = 0; k <= run.text.size(); ++k) setPoint(pos + k, run.sourceStart + k);
        }
    }
    if (sourcePositions) {
        setPoint(document.characterCount() - 1, int(source.size()));
        for (int i = 1; i < sourcePositions->size(); ++i)
            (*sourcePositions)[i] = qMax((*sourcePositions)[i - 1], (*sourcePositions)[i]);
    }
}

QVector<MarkdownText::Block> MarkdownText::parse(const QString &source)
{
    const auto lines = source.split('\n', Qt::KeepEmptyParts);
    QVector<int> offsets;
    int offset = 0;
    for (const auto &line : lines) { offsets.append(offset); offset += int(line.size()) + 1; }
    QVector<Block> blocks;
    static const QRegularExpression heading(QStringLiteral("^(#{1,6}) +(?=\\S)(.*)$"));
    static const QRegularExpression fence(QStringLiteral("^ {0,3}(`{3,}|~{3,})(.*)$"));
    static const QRegularExpression list(QStringLiteral("^( *)(?:[-+*]|[0-9]+[.)]) +"));
    static const QRegularExpression rule(QStringLiteral("^ {0,3}(?:(?:\\* *){3,}|(?:- *){3,}|(?:_ *){3,})$"));
    static const QRegularExpression separator(QStringLiteral("^:?-{3,}:?$"));
    QHash<int, MathText::Span> display;
    for (const auto &span : MathText::spans(source)) if (span.display) display.insert(span.start, span);
    for (int i = 0; i < lines.size(); ++i) {
        Block b; b.start = offsets[i]; b.text = lines[i];
        const auto f = fence.match(lines[i]);
        ImageToken standalone;
        if (f.hasMatch()) {
            b.kind = Kind::Code; b.prefix = int(lines[i].size()) + 1;
            const QChar marker = f.captured(1).at(0); const int count = int(f.captured(1).size());
            int j = i + 1;
            for (; j < lines.size(); ++j) {
                const auto close = fence.match(lines[j]);
                if (close.hasMatch() && close.captured(1).at(0) == marker
                    && close.captured(1).size() >= count && close.captured(2).trimmed().isEmpty()) break;
            }
            b.level = j < lines.size() ? int(lines[j].size()) + 1 : 0;
            i = qMin(j, int(lines.size()) - 1);
            b.text = source.mid(b.start, offsets[i] + int(lines[i].size()) - b.start);
        } else if (parseStandaloneImage(lines[i], &standalone)) {
            b.kind = Kind::Image;
            b.image = standalone;
        } else if (display.contains(b.start) && source.mid(b.start + display.value(b.start).length, int(lines[i].size())).section('\n', 0, 0).trimmed().isEmpty()) {
            const auto span = display.value(b.start);
            b.kind = Kind::Formula;
            while (i + 1 < lines.size() && offsets[i + 1] < b.start + span.length) ++i;
            b.text = source.mid(b.start, offsets[i] + int(lines[i].size()) - b.start);
        } else if (i + 1 < lines.size() && lines[i].contains('|') && lines[i + 1].contains('|')) {
            const auto header = cells(lines[i], 0);
            const auto divider = cells(lines[i + 1], 0);
            bool valid = header.size() == divider.size() && !header.isEmpty() && header.size() <= 128;
            for (const auto &c : divider) valid = valid && separator.match(lines[i + 1].mid(c.start, c.length)).hasMatch();
            if (valid) {
                b.kind = Kind::Table; b.rows.append(header);
                for (const auto &c : divider) {
                    const auto token = lines[i + 1].mid(c.start, c.length);
                    b.alignments.append(token.endsWith(':') ? (token.startsWith(':') ? Qt::AlignHCenter : Qt::AlignRight) : Qt::AlignLeft);
                }
                i += 1;
                while (i + 1 < lines.size() && !lines[i + 1].trimmed().isEmpty() && lines[i + 1].contains('|')) {
                    const auto row = cells(lines[i + 1], offsets[i + 1] - b.start);
                    // Preserve malformed/uneven tables literally instead of dropping cells.
                    if (row.size() != header.size()) break;
                    ++i; b.rows.append(row);
                }
                b.text = source.mid(b.start, offsets[i] + int(lines[i].size()) - b.start);
            }
        }
        if (b.kind == Kind::Paragraph) {
            const auto h = heading.match(b.text); const auto l = list.match(b.text);
            if (h.hasMatch()) { b.kind = Kind::Heading; b.level = int(h.captured(1).size()); b.prefix = int(h.capturedStart(2)); }
            else if (rule.match(b.text).hasMatch()) b.kind = Kind::Rule;
            else if (l.hasMatch()) { b.kind = Kind::List; b.prefix = int(l.capturedLength()); b.level = int(l.captured(1).size()) / 2; }
            else if (b.text.startsWith(QStringLiteral("> "))) { b.kind = Kind::Quote; b.prefix = 2; }
            else if (b.text.startsWith(QStringLiteral("    ")) || b.text.startsWith('\t')) { b.kind = Kind::Code; b.prefix = b.text.startsWith('\t') ? 1 : 4; }
        }
        blocks.append(b);
    }
    return blocks;
}

QString MarkdownText::cacheKey(const Block &b, int activeStart, int activeEnd, int viewportBucket)
{
    QString key = QString::number(int(b.kind)) + ':' + QString::number(b.text.size()) + ':' + b.text;
    if (b.kind == Kind::Image || b.text.contains(QStringLiteral("record-image:"))) {
        key += QStringLiteral("\nvw:%1").arg(viewportBucket);
    }
    if (b.kind == Kind::Table) {
        for (int r = 0; r < b.rows.size(); ++r) for (int c = 0; c < b.rows[r].size(); ++c) {
            const auto cell = b.rows[r][c];
            if (activeStart <= cell.start + cell.length && activeEnd >= cell.start && activeStart >= 0)
                key += QStringLiteral("\ncell:%1:%2").arg(r).arg(c);
        }
    } else if (activeStart >= 0 && b.kind != Kind::Image) {
        key += QStringLiteral("\nsource");
    }
    return key;
}

MarkdownText::Rendered MarkdownText::render(const Block &b, const QFont &font,
    const MathText::Images &images, int activeStart, int activeEnd, qreal dpr,
    const RecordImageStore *imageStore, qreal viewportWidth)
{
    Writer w(b, font, images, dpr, imageStore, viewportWidth);
    QTextCharFormat style; style.setFont(font);
    QTextBlockFormat paragraph; paragraph.setBottomMargin(4);
    const bool active = activeStart >= 0;
    const int vwBucket = int(std::round(viewportWidth));

    if (b.kind == Kind::Image) {
        paragraph.setAlignment(b.image.align == ImageAlign::Left ? Qt::AlignLeft
                               : b.image.align == ImageAlign::Right ? Qt::AlignRight : Qt::AlignHCenter);
        paragraph.setTopMargin(8);
        paragraph.setBottomMargin(8);
        w.cursor.setBlockFormat(paragraph);
        w.recordImage(b.image);
        w.point(w.document.characterCount() - 1, int(b.text.size()));
        for (int i = 1; i < w.positions.size(); ++i) w.positions[i] = qMax(w.positions[i - 1], w.positions[i]);
        return {QTextDocumentFragment(&w.document), w.positions, cacheKey(b, activeStart, activeEnd, vwBucket), w.document.begin().blockFormat()};
    }

    QString listMarker;
    if (b.kind == Kind::Heading) {
        constexpr qreal scales[]{1, 1.6, 1.35, 1.15, 1.1, 1.05, 1};
        style.setFontPointSize((font.pointSizeF() > 0 ? font.pointSizeF() : 10) * scales[b.level]);
        style.setFontWeight(QFont::Bold); paragraph.setHeadingLevel(b.level);
        paragraph.setTopMargin(8); paragraph.setBottomMargin(4);
    } else if (b.kind == Kind::Code) {
        style.setFontFamilies({QFontDatabase::systemFont(QFontDatabase::FixedFont).family()});
        paragraph.setBackground(QColor(UiTheme::Sidebar)); paragraph.setLeftMargin(8); paragraph.setRightMargin(8);
        paragraph.setNonBreakableLines(true);
    } else if (b.kind == Kind::Quote) {
        paragraph.setLeftMargin(18); style.setForeground(QColor(UiTheme::Muted));
    } else if (b.kind == Kind::List) {
        paragraph.setLeftMargin(12 + b.level * 16);
        if (!active) {
            const auto marker = b.text.left(b.prefix).trimmed();
            listMarker = marker.size() == 1 ? QStringLiteral("• ") : marker + ' ';
            const qreal width = QFontMetricsF(font).horizontalAdvance(listMarker);
            paragraph.setLeftMargin(paragraph.leftMargin() + width);
            paragraph.setTextIndent(-width);
        }
    } else if (b.kind == Kind::Formula && !active) { paragraph.setAlignment(Qt::AlignHCenter); paragraph.setTopMargin(8); paragraph.setBottomMargin(8); }
    w.cursor.setBlockFormat(paragraph);
    if (b.kind == Kind::Table) {
        QTextTableFormat tableFormat;
        tableFormat.setBorder(1); tableFormat.setBorderBrush(QColor(UiTheme::ControlBorder));
        tableFormat.setBorderStyle(QTextFrameFormat::BorderStyle_Solid);
        tableFormat.setCellSpacing(0); tableFormat.setCellPadding(7);
        tableFormat.setHeaderRowCount(1);
        auto *table = w.cursor.insertTable(b.rows.size(), b.rows[0].size(), tableFormat);
        for (int r = 0; r < b.rows.size(); ++r) for (int c = 0; c < b.rows[r].size(); ++c) {
            const Cell cell = b.rows[r][c];
            const auto target = table->cellAt(r, c);
            w.cursor = target.firstCursorPosition();
            QTextBlockFormat cellBlock; cellBlock.setAlignment(b.alignments[c]);
            w.cursor.setBlockFormat(cellBlock);
            auto cellStyle = style;
            if (r == 0) { cellStyle.setFontWeight(QFont::Bold); QTextTableCellFormat format; format.setBackground(QColor(UiTheme::Sidebar)); table->cellAt(r, c).setFormat(format); }
            w.point(w.cursor.position(), cell.start);
            if (active && activeStart <= cell.start + cell.length && activeEnd >= cell.start) w.activeText(cell.start, cell.length, cellStyle);
            else w.inlines(cell.start, cell.length, cellStyle);
        }
        w.cursor = table->lastCursorPosition(); w.cursor.movePosition(QTextCursor::NextBlock);
    } else if (active) {
        if (b.kind == Kind::Code || b.kind == Kind::Formula) w.text(0, int(b.text.size()), style);
        else w.activeText(0, int(b.text.size()), style);
    } else if (b.kind == Kind::Formula) {
        const auto spans = MathText::spans(b.text);
        if (spans.size() == 1) w.formula(0, spans[0].length, style); else w.text(0, int(b.text.size()), style);
    } else if (b.kind == Kind::Code) w.text(qMin(b.prefix, int(b.text.size())), qMax(0, int(b.text.size()) - b.prefix - b.level), style);
    else if (b.kind == Kind::Rule) { w.cursor.setBlockFormat(paragraph); w.literal(QStringLiteral("────────────"), 0, int(b.text.size()), style); }
    else {
        if (!listMarker.isEmpty()) w.literal(listMarker, 0, b.prefix, style);
        w.inlines(b.prefix, int(b.text.size()) - b.prefix, style);
    }
    w.point(w.document.characterCount() - 1, int(b.text.size()));
    // Every frame/cell boundary gets a stable source offset, including empty cells.
    for (int i = 1; i < w.positions.size(); ++i) w.positions[i] = qMax(w.positions[i - 1], w.positions[i]);
    return {QTextDocumentFragment(&w.document), w.positions, cacheKey(b, activeStart, activeEnd, vwBucket), w.document.begin().blockFormat()};
}
