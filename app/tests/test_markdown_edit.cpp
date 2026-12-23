#include "widgets/headingtextedit.h"
#include "widgets/markdownedit.h"
#include "widgets/markdowntext.h"
#include "widgets/mathpreview.h"
#include "widgets/recordimagestore.h"
#include "widgets/styledtitleedit.h"
#include "widgets/textcolortoolbar.h"
#include "widgets/textlayoutguard.h"
#include "ui/theme.h"
#include "test_skin_fixture.h"
#include "test_support.h"
#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QInputMethodEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextLayout>
#include <QTextTable>
#include <QToolButton>
#include <QTest>
#include <QUrl>
#include <QVBoxLayout>

class MarkdownEditTest : public QObject {
    Q_OBJECT
private:
    static int images(QTextDocument *doc) {
        int n = 0; for (auto b = doc->begin(); b.isValid(); b = b.next())
            for (auto i = b.begin(); !i.atEnd(); ++i) if (i.fragment().charFormat().isImageFormat()) ++n;
        return n;
    }
    static bool triggerMenuAction(MarkdownEdit *live, const QString &name) {
        bool found = false;
        QTimer timer;
        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, live, [&] {
            auto *menu = live->findChild<QMenu *>();
            if (!menu) return;
            for (auto *item : menu->actions()) {
                if (item->text() == name && item->isEnabled()) {
                    found = true;
                    item->trigger();
                    break;
                }
            }
            menu->close();
        });
        timer.start(0);
        QContextMenuEvent event(QContextMenuEvent::Keyboard, QPoint(20,20), live->mapToGlobal(QPoint(20,20)));
        QApplication::sendEvent(live->viewport(), &event);
        return found;
    }
private slots:
    void initTestCase() {
        const QDir fonts(QDir(qEnvironmentVariable("WINDIR")).filePath("Fonts"));
        for (const auto &name : {"msyh.ttc", "msyhbd.ttc", "segoeui.ttf", "consola.ttf"}) QFontDatabase::addApplicationFont(fonts.filePath(name));
        UiTheme::install(*qApp);
    }
    void themeSwitchPreservesEditorState_data() {
        QTest::addColumn<bool>("reading");
        QTest::addColumn<bool>("sourceMode");
        QTest::addColumn<qreal>("pointSize");
        QTest::newRow("body-reading") << true << false << qreal(20);
        QTest::newRow("summary-reading") << true << false << qreal(24);
        QTest::newRow("live-editing") << false << false << qreal(19.5);
        QTest::newRow("source-editing") << false << true << qreal(21);
        QTest::newRow("inherited-font") << false << false << qreal(0);
    }
    void themeSwitchPreservesEditorState() {
        QFETCH(bool, reading);
        QFETCH(bool, sourceMode);
        QFETCH(qreal, pointSize);
        UiTheme::setInstalledThemes({TestSkinFixture::theme()});
        const auto restoreTheme = qScopeGuard([] {
            UiTheme::setInstalledThemes({});
            UiTheme::apply(*qApp, "mist", "standard");
        });
        UiTheme::apply(*qApp, "mist", "standard");
        HeadingTextEdit editor;
        editor.resize(640, 480);
        editor.setPlainText(QStringLiteral("# 阅读标题\n\n正文阅读与未保存草稿。\n\n[主题链接](https://example.com)\n\n`行内代码`\n\n- 项目记录"));
        if (pointSize > 0) editor.setTextPointSize(pointSize);
        editor.setPreviewMode(reading);
        editor.setSourceMode(sourceMode);
        editor.show();
        QCoreApplication::processEvents();
        auto *source = editor.findChild<QPlainTextEdit *>(QStringLiteral("headingSource"));
        auto *view = editor.findChild<MarkdownEdit *>(QStringLiteral("headingPreview"));
        QVERIFY(source && view);
        if (pointSize == 0) pointSize = source->font().pointSizeF();
        source->moveCursor(QTextCursor::End);
        source->insertPlainText(QStringLiteral(" 未保存"));
        view->refresh();
        const QString draft = editor.toPlainText();
        const int anchor = draft.indexOf(QStringLiteral("正文阅读"));
        const int position = anchor + 4;
        auto selection = source->textCursor();
        selection.setPosition(anchor);
        selection.setPosition(position, QTextCursor::KeepAnchor);
        source->setTextCursor(selection);
        view->setSourceCursor(position, anchor);
        QSignalSpy zoomChanges(&editor, &HeadingTextEdit::textPointSizeChanged);
        const QList<QPair<QString, QString>> appearances {
            {TestSkinFixture::Id, "compact"}, {"paper", "standard"}
        };
        for (const auto &[palette, layout] : appearances) {
            UiTheme::apply(*qApp, palette, layout);
            QCoreApplication::processEvents();
            QCOMPARE(source->font().pointSizeF(), pointSize);
            QCOMPARE(view->font().pointSizeF(), pointSize);
            QCOMPARE(view->document()->defaultFont().pointSizeF(), pointSize);
            const auto paragraph = view->document()->find(QStringLiteral("正文阅读"));
            QVERIFY(!paragraph.isNull());
            QCOMPARE(paragraph.charFormat().fontPointSize(), pointSize);
            QCOMPARE(view->document()->find(QStringLiteral("主题链接")).charFormat().foreground().color(), QColor(UiTheme::Accent));
            QCOMPARE(view->document()->find(QStringLiteral("行内代码")).charFormat().background().color(), QColor(UiTheme::Sidebar));
            QCOMPARE(editor.toPlainText(), draft);
            QCOMPARE(source->textCursor().position(), position);
            QCOMPARE(source->textCursor().anchor(), anchor);
            QCOMPARE(view->sourcePosition(view->textCursor().position()), position);
            QCOMPARE(view->sourcePosition(view->textCursor().anchor()), anchor);
            QVERIFY(source->document()->isUndoAvailable());
        }
        QCOMPARE(zoomChanges.count(), 0);
        source->undo();
        QVERIFY(!editor.toPlainText().endsWith(QStringLiteral(" 未保存")));
    }
    void firstHeadingUsesRenderingUntilCursorActivation() {
        HeadingTextEdit editor;
        editor.resize(700, 460);
        editor.show();
        const QString original = QStringLiteral("## 标题\n\n正文 **重点**\n\n## 第二节\n这里是内容");
        editor.setPlainText(original);
        auto *live = editor.findChild<MarkdownEdit *>();
        live->setFocus();
        QCoreApplication::processEvents();
        editor.grab().save(QCoreApplication::applicationDirPath() + "/heading-on-open.png");
        QCOMPARE(live->document()->firstBlock().text(), QStringLiteral("标题"));
        QCOMPARE(editor.toPlainText(), original);

        // Clicking the existing visual caret position must also activate it.
        QTextCursor heading(live->document());
        heading.setPosition(0);
        QTest::mouseClick(live->viewport(), Qt::LeftButton, Qt::NoModifier, live->cursorRect(heading).center());
        QCOMPARE(live->document()->firstBlock().text(), QStringLiteral("## 标题"));
        QCOMPARE(live->sourcePosition(live->textCursor().position()), 3);
        editor.grab().save(QCoreApplication::applicationDirPath() + "/heading-active.png");
        QTest::keyClicks(live, "new ");
        QCOMPARE(editor.toPlainText(), QString(original).insert(3, "new "));
        QTest::keyClick(live, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(editor.toPlainText(), original);

        live->setSourceCursor(original.indexOf(QStringLiteral("正文")) + 1);
        QCOMPARE(live->document()->firstBlock().text(), QStringLiteral("标题"));
        QVERIFY(live->toPlainText().contains(QStringLiteral("正文 **重点**")));
        QVERIFY(!live->toPlainText().contains(QStringLiteral("## 第二节")));
        QCOMPARE(editor.toPlainText(), original);

        editor.setPlainText(original);
        QCoreApplication::processEvents();
        QCOMPARE(live->document()->firstBlock().text(), QStringLiteral("标题"));
        editor.resize(420, 380);
        editor.grab().save(QCoreApplication::applicationDirPath() + "/heading-on-open-compact.png");
        QTest::keyClick(live, Qt::Key_Right);
        QCOMPARE(live->document()->firstBlock().text(), QStringLiteral("## 标题"));
        QCOMPARE(editor.toPlainText(), original);
    }
    void sourceAndIncrementalEditing() {
        HeadingTextEdit editor; editor.resize(700, 500); editor.show();
        const QString original = QStringLiteral("# 标题\n\n**粗体** 和 `代码`\n\n最后一段");
        editor.setPlainText(original);
        auto *live = editor.findChild<MarkdownEdit *>();
        live->setSourceCursor(original.size());
        QVERIFY(live->toPlainText().contains(QStringLiteral("粗体 和 代码")));
        QTest::keyClicks(live, " abc");
        QCOMPARE(editor.toPlainText(), original + " abc");
        QVERIFY(live->renderedBlockCount() <= 1);
        QTest::keyClick(live, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(editor.toPlainText(), original);
        QTest::keyClick(live, Qt::Key_Y, Qt::ControlModifier);
        QCOMPARE(editor.toPlainText(), original + " abc");
        editor.setSourceMode(true);
        auto *source = editor.findChild<QPlainTextEdit *>();
        QTest::keyClicks(source, "!"); editor.setSourceMode(false);
        QCOMPARE(editor.toPlainText(), original + " abc!");
        live->selectAll(); live->copy();
        QCOMPARE(QApplication::clipboard()->text(), editor.toPlainText());
        QTest::keyClick(live, Qt::Key_X, Qt::ControlModifier);
        QCOMPARE(editor.toPlainText(), QString());
        QTest::keyClick(live, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(editor.toPlainText(), original + " abc!");
    }
    void verticalArrowsCompleteDocumentEdges() {
        const auto exercise = [](auto *view, auto load, auto canonical) {
            view->setFocus();
            const auto place = [view](QTextCursor::MoveOperation first, QTextCursor::MoveOperation second) {
                auto cursor=view->textCursor(); cursor.movePosition(first); cursor.movePosition(second);
                view->setTextCursor(cursor); QCoreApplication::processEvents();
            };
            load(QStringLiteral("first line\nfinal line text")); QCoreApplication::processEvents();
            place(QTextCursor::Start,QTextCursor::Start);
            QTest::keyClick(view,Qt::Key_Down); QCoreApplication::processEvents();
            QVERIFY(!view->textCursor().atEnd());
            place(QTextCursor::End,QTextCursor::StartOfLine);
            QTest::keyClick(view,Qt::Key_Down); QCoreApplication::processEvents();
            QVERIFY(view->textCursor().atEnd());
            place(QTextCursor::End,QTextCursor::StartOfLine);
            const int anchor=view->textCursor().position();
            QTest::keyClick(view,Qt::Key_Down,Qt::ShiftModifier); QCoreApplication::processEvents();
            QVERIFY(view->textCursor().atEnd()); QCOMPARE(view->textCursor().anchor(),anchor);
            QCOMPARE(canonical(),QStringLiteral("first line\nfinal line text"));

            place(QTextCursor::End,QTextCursor::End);
            QTest::keyClick(view,Qt::Key_Up); QCoreApplication::processEvents();
            QVERIFY(!view->textCursor().atStart());
            place(QTextCursor::Start,QTextCursor::EndOfLine);
            QTest::keyClick(view,Qt::Key_Up); QCoreApplication::processEvents();
            QVERIFY(view->textCursor().atStart());
            place(QTextCursor::Start,QTextCursor::EndOfLine);
            const int startAnchor=view->textCursor().position();
            QTest::keyClick(view,Qt::Key_Up,Qt::ShiftModifier); QCoreApplication::processEvents();
            QVERIFY(view->textCursor().atStart()); QCOMPARE(view->textCursor().anchor(),startAnchor);
            QCOMPARE(canonical(),QStringLiteral("first line\nfinal line text"));

            const QString wrapped=QStringLiteral("自动换行的中文正文与 English text ").repeated(35);
            load(wrapped); QCoreApplication::processEvents();
            place(QTextCursor::Start,QTextCursor::Start);
            QTest::keyClick(view,Qt::Key_Down); QCoreApplication::processEvents();
            QVERIFY(!view->textCursor().atEnd());
            place(QTextCursor::End,QTextCursor::StartOfLine);
            QTest::keyClick(view,Qt::Key_Down); QCoreApplication::processEvents();
            QVERIFY(view->textCursor().atEnd()); QCOMPARE(canonical(),wrapped);
            QTest::keyClick(view,Qt::Key_Up); QCoreApplication::processEvents();
            QVERIFY(!view->textCursor().atStart());
            place(QTextCursor::Start,QTextCursor::EndOfLine);
            QTest::keyClick(view,Qt::Key_Up); QCoreApplication::processEvents();
            QVERIFY(view->textCursor().atStart()); QCOMPARE(canonical(),wrapped);

            load(QStringLiteral("first\n")); QCoreApplication::processEvents();
            place(QTextCursor::End,QTextCursor::End);
            QTest::keyClick(view,Qt::Key_Down); QCOMPARE(canonical(),QStringLiteral("first\n"));
            load(QString()); QTest::keyClick(view,Qt::Key_Down); QVERIFY(canonical().isEmpty());
            load(QStringLiteral("last line")); QCoreApplication::processEvents();
            place(QTextCursor::Start,QTextCursor::Start);
            QTest::keyClick(view,Qt::Key_Down); QTest::keyClicks(view,"!");
            QCOMPARE(canonical(),QStringLiteral("last line!"));
            QTest::keyClick(view,Qt::Key_Z,Qt::ControlModifier); QCOMPARE(canonical(),QStringLiteral("last line"));
            place(QTextCursor::End,QTextCursor::End);
            QTest::keyClick(view,Qt::Key_Up); QTest::keyClicks(view,"!");
            QCOMPARE(canonical(),QStringLiteral("!last line"));
            QTest::keyClick(view,Qt::Key_Z,Qt::ControlModifier); QCOMPARE(canonical(),QStringLiteral("last line"));
        };
        HeadingTextEdit editor; editor.resize(320,240); editor.show();
        auto load=[&](const QString &text){editor.setPlainText(text);};
        auto canonical=[&]{return editor.toPlainText();};
        exercise(editor.findChild<MarkdownEdit *>(),load,canonical);
        editor.setSourceMode(true);
        exercise(editor.findChild<QPlainTextEdit *>("headingSource"),load,canonical);
        TextLayoutGuard::Edit plain; plain.resize(320,240); plain.show();
        exercise(&plain,[&](const QString &text){TextLayoutGuard::setPlainText(&plain,text);},[&]{return plain.toPlainText();});
    }
    void newlinesAndDeletion() {
        HeadingTextEdit editor;
        auto *live = editor.findChild<MarkdownEdit *>();
        for (const auto &value : {"a\nb\nc", "a\n\nb", "# Heading\n\n", ""}) {
            editor.setPlainText(QString::fromUtf8(value));
            live->setSourceCursor(editor.toPlainText().size());
            QTest::keyClick(live, Qt::Key_Return);
            QTest::keyClicks(live, "new");
            QCOMPARE(editor.toPlainText(), QString::fromUtf8(value) + "\nnew");
            QCOMPARE(live->sourcePosition(live->document()->characterCount() - 1), editor.toPlainText().size());
            for (int j = 0; j < 4; ++j) QTest::keyClick(live, Qt::Key_Backspace);
            QCOMPARE(editor.toPlainText(), QString::fromUtf8(value));
        }
    }
    void tablesAndCellEditing() {
        HeadingTextEdit editor; editor.resize(700, 500); editor.show();
        const QString text = QStringLiteral("前言\n\n| 名称 | 结果 |\n| --- | ---: |\n| 原值 | **12** |\n\n后记");
        editor.setPlainText(text);
        auto *live = editor.findChild<MarkdownEdit *>();
        const int start = text.indexOf(QStringLiteral("原值"));
        live->setSourceCursor(start + 2, start);
        QVERIFY(live->textCursor().currentTable());
        QTest::keyClicks(live, "new");
        QCOMPARE(editor.toPlainText(), QString(text).replace(QStringLiteral("原值"), "new"));
        QTest::keyClick(live, Qt::Key_Tab);
        QVERIFY(live->textCursor().currentTable());
        QTest::keyClicks(live, "20");
        QVERIFY(editor.toPlainText().contains("| new | 20 |"));
        QTest::keyClick(live, Qt::Key_Tab);
        QVERIFY(editor.toPlainText().contains("|  |  |"));
        QVERIFY(live->textCursor().currentTable());
        live->selectAll(); live->copy(); QCOMPARE(QApplication::clipboard()->text(), editor.toPlainText());
        editor.setPreviewMode(true); const auto saved = editor.toPlainText();
        QTest::keyClicks(live, "blocked"); QCOMPARE(editor.toPlainText(), saved);
        editor.grab().save(QCoreApplication::applicationDirPath() + "/table-reading.png");
    }
    void imeAndCrossBlockSelection() {
        HeadingTextEdit editor;
        const QString original = QStringLiteral("# 标题\n\n正文\n下一段");
        editor.setPlainText(original);
        auto *live = editor.findChild<MarkdownEdit *>();
        const int pos = original.indexOf(QStringLiteral("正文")) + 2;
        live->setSourceCursor(pos);
        QInputMethodEvent preedit(QStringLiteral("zhong"), {});
        QApplication::sendEvent(live, &preedit);
        QCOMPARE(editor.toPlainText(), original);
        QInputMethodEvent commit; commit.setCommitString(QStringLiteral("中文"));
        QApplication::sendEvent(live, &commit); QCoreApplication::processEvents();
        QCOMPARE(editor.toPlainText(), QString(original).insert(pos, QStringLiteral("中文")));
        QTest::keyClick(live, Qt::Key_Z, Qt::ControlModifier); QCOMPARE(editor.toPlainText(), original);
        live->setSourceCursor(original.size(), original.indexOf(QStringLiteral("正文")));
        QTest::keyClicks(live, "replacement");
        QCOMPARE(editor.toPlainText(), QStringLiteral("# 标题\n\nreplacement"));
    }
    void formulasPersistAndReuse() {
        HeadingTextEdit editor; editor.resize(700, 500); editor.show();
        editor.setPlainText("# Math\n\n$$\\frac{a}{b}$$\n\n| x | y |\n| --- | --- |\n| $x^2$ | 2 |\n\ntext");
        auto *live = editor.findChild<MarkdownEdit *>();
        auto *math = live->math();
        QSignalSpy ready(math, &MathPreview::ready);
        live->setSourceCursor(editor.toPlainText().size());
        QTRY_COMPARE_WITH_TIMEOUT(images(live->document()), 2, 8000);
        const auto completions = ready.size();
        QTest::keyClicks(live, " more");
        QTest::qWait(180);
        QCOMPARE(images(live->document()), 2); QCOMPARE(ready.size(), completions);
        live->setSourceCursor(editor.toPlainText().indexOf("\\frac") + 2);
        QCOMPARE(images(live->document()), 1);
        live->setSourceCursor(editor.toPlainText().size());
        QCOMPARE(images(live->document()), 2); QVERIFY(!math->pending());
        editor.grab().save(QCoreApplication::applicationDirPath() + "/live-math.png");
    }
    void swigluPasteAndRepair() {
        const QString escaped = QString::fromUtf8(R"(Attention 完成跨词信息搬运后，每个 Token 互不干扰，各自进入 \*\*SwiGLU\*\* 前馈网络做非线性变换：\
\
\\(\text{MLP}(x) = \big(\text{SiLU}(x W\\\_{\text{gate}}^T) \odot (x W\\\_{\text{up}}^T)\big) W\\\_{\text{down}}^T\\)\
\
\- \*\*升维摊开（\`up_proj\`：\`1024 → 3072\`）\*\*：把挤在 1024 维残差流里的特征展开到 3 倍宽的高维空间。\
\- \*\*动态门控（\`gate_proj\` + \`SiLU\` + $\odot$）\*\*：由输入自身生成连续开关，逐元素筛选哪些中间特征放大通过、哪些抑制归零，补齐整层最关键的\*\*非线性表达能力\*\*。\
\- \*\*降维写回（\`down_proj\`：\`3072 → 1024\`）\*\*：把加工后的特征压回 1024 维，加回残差流。)");
        const QString clean = QString::fromUtf8(R"(Attention 完成跨词信息搬运后，每个 Token 互不干扰，各自进入 **SwiGLU** 前馈网络做非线性变换：

\(\text{MLP}(x) = \big(\text{SiLU}(x W_{\text{gate}}^T) \odot (x W_{\text{up}}^T)\big) W_{\text{down}}^T\)

- **升维摊开（`up_proj`：`1024 → 3072`）**：把挤在 1024 维残差流里的特征展开到 3 倍宽的高维空间。
- **动态门控（`gate_proj` + `SiLU` + $\odot$）**：由输入自身生成连续开关，逐元素筛选哪些中间特征放大通过、哪些抑制归零，补齐整层最关键的**非线性表达能力**。
- **降维写回（`down_proj`：`3072 → 1024`）**：把加工后的特征压回 1024 维，加回残差流。)");
        HeadingTextEdit editor;
        editor.resize(860, 470);
        editor.setTextPointSize(13);
        editor.show();
        auto *live = editor.findChild<MarkdownEdit *>();
        QApplication::clipboard()->setText(escaped);
        QTest::keyClick(live, Qt::Key_V, Qt::ControlModifier);
        QCOMPARE(editor.toPlainText(), escaped);
        live->selectAll();
        QVERIFY(triggerMenuAction(live, QStringLiteral("还原选区的 Markdown 转义")));
        QCOMPARE(editor.toPlainText(), clean);
        QTest::keyClick(live, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(editor.toPlainText(), escaped);
        QTest::keyClick(live, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(editor.toPlainText(), QString());

        QVERIFY(triggerMenuAction(live, QStringLiteral("粘贴并还原 Markdown 转义")));
        QCOMPARE(editor.toPlainText(), clean);
        QCOMPARE(QApplication::clipboard()->text(), escaped);
        editor.setPreviewMode(true);
        QTRY_COMPARE_WITH_TIMEOUT(images(live->document()), 2, 8000);
        QCOMPARE(live->toPlainText().count(QStringLiteral("• ")), 3);
        QVERIFY(!live->toPlainText().contains('\\'));
        QVERIFY(live->document()->find("SwiGLU").charFormat().fontWeight() >= QFont::Bold);
        QVERIFY(live->document()->find("up_proj").charFormat().hasProperty(QTextFormat::BackgroundBrush));
        TestSupport::capture(editor, "swiglu");
        editor.resize(510, 420);
        TestSupport::capture(editor, "swiglu-compact");
        live->selectAll();
        live->copy();
        QCOMPARE(QApplication::clipboard()->text(), clean);
        editor.setPreviewMode(false);
        QTest::keyClick(live, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(editor.toPlainText(), QString());
    }
    void markdownRepairBoundaries() {
        const auto restore = [](const QString &s) { return MarkdownText::restoreEscapes(s, 0, s.size()); };
        const auto protectedText = QStringLiteral(R"(`\*\*literal\*\*` ``\\(x\\)``
~~~tex
\- \*\*fenced\*\* \\(x\\)
~~~
    \- \*\*indented\*\*
\$5, $10, \*literal\*, \\server\share\, C:\temp\
![\*\*alt\*\*](record-image:0123456789abcdef0123456789abcdef.png)
\(\text{file\_name}\) $\odot$ \[\begin{matrix}a\\[2pt]b\end{matrix}\]
\\(unclosed\) \*\*unfinished \`unclosed)");
        QCOMPARE(restore(protectedText), protectedText);
        const int first = protectedText.indexOf("\\-");
        const int last = protectedText.indexOf('\n', first);
        QCOMPARE(MarkdownText::restoreEscapes(protectedText, first, last), protectedText.mid(first, last - first));
        const auto escaped = QStringLiteral(R"(\*\*路径\*\* C:\work files\notes\
\*\*共享\*\* \\服务器\share\
\- \`\*\*keep\*\*\` 和 \\(W\_{i}+\text{up\_proj}\\)
\\[
\begin{bmatrix}x & y \\ a & b\end{bmatrix}
\\])");
        const auto expected = QStringLiteral(R"(**路径** C:\work files\notes\
**共享** \\服务器\share\
- `\*\*keep\*\*` 和 \(W_{i}+\text{up\_proj}\)
\[
\begin{bmatrix}x & y \\ a & b\end{bmatrix}
\])");
        QCOMPARE(restore(escaped), expected);
        QCOMPARE(restore(expected), expected);
        const QString acrossCode = QStringLiteral(R"(\\[
```tex
W\\\_{i}
```
\\])");
        QCOMPARE(restore(acrossCode), acrossCode);
    }
    void markdownRepairOnlyChangesSelection() {
        HeadingTextEdit editor;
        editor.show();
        auto *live = editor.findChild<MarkdownEdit *>();
        const auto prefix = QStringLiteral("{color:red}{/color}\n\\- before\n{color:yellow}");
        const auto suffix = QStringLiteral("{/color}\n\\- after");
        const auto selection = QStringLiteral(R"(\*\*门控\*\*)");
        const auto original = prefix + selection + suffix;
        const auto expected = prefix + QStringLiteral("**门控**") + suffix;
        editor.setPlainText(original);
        live->setSourceCursor(prefix.size(), prefix.size() + selection.size());
        QVERIFY(triggerMenuAction(live, QStringLiteral("还原选区的 Markdown 转义")));
        QCOMPARE(editor.toPlainText(), expected);
        QTest::keyClick(live, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(editor.toPlainText(), original);
        QTest::keyClick(live, Qt::Key_Y, Qt::ControlModifier);
        QCOMPARE(editor.toPlainText(), expected);

        editor.setPlainText("```md\n\n```");
        live->setSourceCursor(6);
        QApplication::clipboard()->setText(selection);
        QVERIFY(triggerMenuAction(live, QStringLiteral("粘贴并还原 Markdown 转义")));
        QCOMPARE(editor.toPlainText(), "```md\n" + selection + "\n```");
        live->selectAll();
        QVERIFY(!triggerMenuAction(live, QStringLiteral("还原选区的 Markdown 转义")));
    }
    void wrappedMarkdownList() {
        HeadingTextEdit editor;
        editor.resize(390, 310);
        editor.setTextPointSize(13);
        editor.show();
        const auto content = QStringLiteral("动态门控根据输入生成连续开关，逐元素筛选中间特征。");
        editor.setPlainText(QStringLiteral("\\- \\*\\*门控\\*\\* ") + content + "\n12. " + content);
        auto *live = editor.findChild<MarkdownEdit *>();
        live->selectAll();
        QVERIFY(triggerMenuAction(live, QStringLiteral("还原选区的 Markdown 转义")));
        const auto clean = "- **门控** " + content + "\n12. " + content;
        QCOMPARE(editor.toPlainText(), clean);
        editor.setPreviewMode(true);
        QCoreApplication::processEvents();
        for (auto block = live->document()->begin(); block.isValid(); block = block.next()) {
            auto *layout = block.layout();
            QVERIFY(layout->lineCount() > 1);
            const auto first = layout->lineAt(0);
            const auto next = layout->lineAt(1);
            const int afterMarker = block.text().indexOf(' ') + 1;
            QVERIFY(qAbs(first.cursorToX(afterMarker) - next.cursorToX(next.textStart())) < 2);
        }
        editor.setPreviewMode(false);
        live->setSourceCursor(0);
        QCOMPARE(live->document()->firstBlock().blockFormat().textIndent(), 0);
        QCOMPARE(editor.toPlainText(), clean);
    }
    void topFormulaSourceCopyAndLiteralExclusions() {
        const QString top = QStringLiteral(R"(\(A^\top A\))");
        const QString control = QStringLiteral(R"(\(A^{\mathsf{T}} A\))");
        const QString matrix = QStringLiteral(R"(\[
A^\top A=
\begin{bmatrix}
1 & 0\\
0 & 1
\end{bmatrix}
\])");
        const QString unknown = QStringLiteral(R"(\(\unknowncommand{x}\))");
        const QString source = QString::fromUtf8(R"(矩阵转置 \(A^\top A\)，对照 \(A^{\mathsf{T}} A\)。
金额 $5 与 $10，转义美元 \$A^\top A\$，行内代码 `\(A^\top A\)`。

\[
A^\top A=
\begin{bmatrix}
1 & 0\\
0 & 1
\end{bmatrix}
\]

未知命令 \(\unknowncommand{x}\)。
下一段用于移出公式光标。

```tex
\(A^\top A\)
```

    \(A^\top A\))");
        QVector<QString> formulaKeys;
        for (const auto &span : MathText::spans(source)) formulaKeys.push_back(source.mid(span.start, span.length));
        const QVector<QString> expectedKeys {top, control, matrix, unknown};
        QCOMPARE(formulaKeys, expectedKeys);

        HeadingTextEdit editor;
        editor.resize(760, 620);
        editor.show();
        editor.setPlainText(source);
        auto *live = editor.findChild<MarkdownEdit *>(QStringLiteral("headingPreview"));
        QVERIFY(live);
        QSignalSpy changed(&editor, &HeadingTextEdit::textChanged);
        live->setSourceCursor(source.indexOf(top) + 2);
        QVERIFY(live->document()->firstBlock().text().contains(top));
        QVERIFY(live->document()->firstBlock().text().contains(QStringLiteral("矩阵转置")));

        live->setSourceCursor(source.indexOf(QStringLiteral("下一段")) + 2);
        QTRY_COMPARE_WITH_TIMEOUT(images(live->document()), 3, 8000);
        QCOMPARE(editor.toPlainText(), source);
        QCOMPARE(changed.size(), 0);
        QVERIFY(live->math()->images().contains(top));
        QVERIFY(live->math()->images().contains(control));
        QVERIFY(live->math()->images().contains(matrix));
        QVERIFY(!live->math()->images().contains(unknown));
        QVERIFY(live->toPlainText().contains(unknown));
        auto *status = editor.findChild<QLabel *>(QStringLiteral("mathPreviewStatus"));
        QVERIFY(status);
        QTRY_COMPARE_WITH_TIMEOUT(status->text(), QStringLiteral("部分公式暂未渲染，已保留原文"), 2000);

        editor.setPreviewMode(true);
        QVERIFY(live->isReadOnly());
        QApplication::clipboard()->clear();
        live->selectAll();
        live->copy();
        QCOMPARE(QApplication::clipboard()->text(), source);
        QVERIFY(!QApplication::clipboard()->text().contains(QChar::ObjectReplacementCharacter));
        QCOMPARE(editor.toPlainText(), source);
        QCOMPARE(changed.size(), 0);

        const auto selectFormula = [live](const QString &raw) {
            for (auto block = live->document()->begin(); block.isValid(); block = block.next()) {
                for (auto it = block.begin(); !it.atEnd(); ++it) {
                    const auto fragment = it.fragment();
                    if (!fragment.charFormat().isImageFormat()
                        || fragment.charFormat().property(MathText::SourceProperty).toString() != raw) continue;
                    QTextCursor selection(live->document());
                    selection.setPosition(fragment.position());
                    selection.setPosition(fragment.position() + fragment.length(), QTextCursor::KeepAnchor);
                    live->setTextCursor(selection);
                    return true;
                }
            }
            return false;
        };
        QVERIFY(matrix.contains('\n'));
        QVERIFY(selectFormula(matrix));
        live->copy();
        QCOMPARE(QApplication::clipboard()->text(), matrix);
        QCOMPARE(editor.toPlainText(), source);
        QCOMPARE(changed.size(), 0);
    }
    void compositionReplacementAndCancel() {
        HeadingTextEdit editor; const QString original = QStringLiteral("**标题**\n正文内容");
        editor.setPlainText(original); auto *live = editor.findChild<MarkdownEdit *>();
        live->setSourceCursor(original.size(), original.size() - 2);
        QInputMethodEvent preedit(QStringLiteral("zhong"), {}); QApplication::sendEvent(live, &preedit);
        QCOMPARE(editor.toPlainText(), original);
        QInputMethodEvent cancel; QApplication::sendEvent(live, &cancel); QCoreApplication::processEvents();
        QCOMPARE(editor.toPlainText(), original);
        live->setSourceCursor(original.size());
        QInputMethodEvent first(QStringLiteral("wen"), {}); first.setCommitString(QStringLiteral("中"));
        QApplication::sendEvent(live, &first);
        QInputMethodEvent second; second.setCommitString(QStringLiteral("文")); QApplication::sendEvent(live, &second);
        QCoreApplication::processEvents(); QCOMPARE(editor.toPlainText(), original + QStringLiteral("中文"));
    }
    void incrementalProjectionMatchesFresh() {
        HeadingTextEdit editor;
        auto *live = editor.findChild<MarkdownEdit *>();
        QString text = "# Heading\n\n**bold**\n\n| a | b |\n| --- | --- |\n| c | d |\n\nend";
        editor.setPlainText(text);
        quint32 random = 47119;
        for (int i = 0; i < 160; ++i) {
            random = random * 1664525 + 1013904223;
            const int p = random % (text.size() + 1);
            live->setSourceCursor(p);
            if (i % 3 == 0 && p > 0) { QTest::keyClick(live, Qt::Key_Backspace); text.remove(p - 1, 1); }
            else if (i % 5 == 0) { QTest::keyClick(live, Qt::Key_Return); text.insert(p, '\n'); }
            else { QTest::keyClicks(live, "x"); text.insert(p, 'x'); }
            QCOMPARE(editor.toPlainText(), text);
            HeadingTextEdit fresh; fresh.setPlainText(text);
            auto *reference = fresh.findChild<MarkdownEdit *>();
            reference->setSourceCursor(live->sourcePosition(live->textCursor().position()));
            QCOMPARE(live->toPlainText(), reference->toPlainText());
            QCOMPARE(live->sourcePosition(live->document()->characterCount() - 1), text.size());
        }
    }
    void tableActionsUndoAndAlignment() {
        HeadingTextEdit editor; editor.resize(700, 500); editor.show();
        auto *live = editor.findChild<MarkdownEdit *>();
        const QString original = "before\n\n| head | value |\n| :---: | ---: |\n| item | 12 |\n\nafter";
        editor.setPlainText(original); live->setSourceCursor(original.indexOf("item") + 1);
        QVERIFY(triggerMenuAction(live, QStringLiteral("在右侧插入列")));
        QVERIFY(editor.toPlainText().contains("| :---: | --- | ---: |"));
        QCOMPARE(live->textCursor().currentTable()->columns(), 3);
        QVERIFY(triggerMenuAction(live, QStringLiteral("删除当前列"))); QCOMPARE(editor.toPlainText(), original);
        QVERIFY(triggerMenuAction(live, QStringLiteral("在下方插入行")));
        QCOMPARE(live->textCursor().currentTable()->rows(), 3);
        QVERIFY(triggerMenuAction(live, QStringLiteral("删除当前行"))); QCOMPARE(editor.toPlainText(), original);
        QTest::keyClick(live, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(editor.toPlainText().contains("|  |  |"));
        QTest::keyClick(live, Qt::Key_Z, Qt::ControlModifier); QCOMPARE(editor.toPlainText(), original);
    }
    void longNote() {
        HeadingTextEdit editor;
        QString source;
        for (int i = 0; i < 800; ++i) source += QStringLiteral("## 第 %1 节\n中文 **重点** 与 `code`\n\n").arg(i);
        QElapsedTimer timer; timer.start(); editor.setPlainText(source);
        auto *live = editor.findChild<MarkdownEdit *>(); live->setSourceCursor(source.size());
        qInfo() << "load-and-render-ms" << timer.elapsed();
        timer.restart(); QTest::keyClicks(live, "typing");
        qInfo() << "six-keys-ms" << timer.elapsed();
        QVERIFY(live->renderedBlockCount() <= 1);
        QCOMPARE(editor.toPlainText(), source + "typing");
        QVERIFY(timer.elapsed() < 3000);
    }
    void mouseSelectionAndVisualFixture() {
        HeadingTextEdit editor; editor.resize(880, 700); editor.setTextPointSize(12); editor.show();
        const QString source = QStringLiteral(
            "# 注意力计算记录\n"
            "正文中的 **关键结论**、*解释* 与 `KV Cache`。\n\n"
            "$$o_t=\\sum_{j=1}^{t}\\alpha_{t,j}v_j$$\n\n"
            "## 对照结果\n"
            "| 项目 | 表达式 | 结果 |\n| --- | :---: | ---: |\n"
            "| 查询向量 | $q_t$ | 128 |\n| 输出 | $o_t$ | 256 |\n\n"
            "- 公式写完后保持显示\n- 表格内可以继续编辑\n\n"
            "```cpp\nconst auto result = cache.value(key);\n```\n\n"
            "继续编写下一段。");
        editor.setPlainText(source); auto *live = editor.findChild<MarkdownEdit *>();
        live->setSourceCursor(source.size());
        QTRY_COMPARE_WITH_TIMEOUT(images(live->document()), 3, 8000);
        const auto path = QCoreApplication::applicationDirPath();
        QVERIFY(editor.grab().save(path + "/native-markdown-desktop.png"));
        editor.resize(560, 400); QCoreApplication::processEvents();
        QVERIFY(editor.grab().save(path + "/native-markdown-compact.png"));
        editor.setPlainText("# Heading\n\n**first** paragraph\n\nlast paragraph");
        live->setSourceCursor(editor.toPlainText().size());
        auto cursor = live->textCursor(); cursor.setPosition(live->viewPosition(13));
        const QPoint start = live->cursorRect(cursor).center();
        cursor.setPosition(live->viewPosition(29)); const QPoint end = live->cursorRect(cursor).center();
        const QString before = live->toPlainText();
        QTest::mousePress(live->viewport(), Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseMove(live->viewport(), end); QCoreApplication::processEvents();
        QCOMPARE(live->toPlainText(), before);
        QTest::mouseRelease(live->viewport(), Qt::LeftButton, Qt::NoModifier, end);
        QVERIFY(live->textCursor().hasSelection());
        const QString old = editor.toPlainText(); QTest::keyClicks(live, "changed");
        QTest::keyClick(live, Qt::Key_Z, Qt::ControlModifier); QCOMPARE(editor.toPlainText(), old);
    }

    void recordImageStoreStagingCommitExportAndPrune() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString storeDir = dir.filePath(QStringLiteral("record-images"));
        RecordImageStore store(storeDir);

        QImage first(320, 200, QImage::Format_ARGB32);
        first.fill(QColor(QStringLiteral("#3a7bd5")));
        {
            QPainter p(&first);
            p.fillRect(24, 24, 272, 152, QColor(QStringLiteral("#f5a623")));
        }

        QString error;
        const QString id1 = store.stageImage(first, &error);
        QVERIFY2(!id1.isEmpty(), qPrintable(error));
        QVERIFY(RecordImageStore::isValidId(id1));
        QVERIFY(store.hasPending());
        QVERIFY(store.hasImage(id1));
        QCOMPARE(store.imageSize(id1), QSize(320, 200));
        // Staging must NOT write to disk yet.
        QVERIFY(!QFileInfo::exists(QDir(storeDir).filePath(id1)));
        // Deduplication for identical bytes.
        QCOMPARE(store.stageImage(first, &error), id1);

        // Discarding pending removes uncommitted image cleanly.
        store.discardPending();
        QVERIFY(!store.hasPending());
        QVERIFY(!store.hasImage(id1));
        QVERIFY(store.image(id1).isNull());

        // Stage from file & from QMimeData, then commit only one.
        const QString pngPath = dir.filePath(QStringLiteral("drop.png"));
        QVERIFY(first.save(pngPath, "PNG"));
        const QString idFromFile = store.stageFile(pngPath, &error);
        QVERIFY2(!idFromFile.isEmpty(), qPrintable(error));

        QImage second(240, 140, QImage::Format_ARGB32);
        second.fill(QColor(QStringLiteral("#2d9cdb")));
        QMimeData mime;
        mime.setImageData(second);
        const QStringList mimeIds = store.stageMimeData(&mime, &error);
        QCOMPARE(mimeIds.size(), 1);
        const QString id2 = mimeIds.first();
        QVERIFY(id2 != idFromFile);

        // Invalid empty image rejected.
        QVERIFY(store.stageImage(QImage(), &error).isEmpty());

        // Commit only idFromFile -> only idFromFile lands on disk, while id2 remains
        // staged in memory so an editor Undo followed by another Save still persists id2.
        QVERIFY2(store.commitReferenced({idFromFile}, &error), qPrintable(error));
        QVERIFY(QFileInfo::exists(QDir(storeDir).filePath(idFromFile)));
        QVERIFY(!QFileInfo::exists(QDir(storeDir).filePath(id2)));
        QVERIFY(store.hasImage(id2));
        QVERIFY2(store.commitReferenced({id2}, &error), qPrintable(error));
        QVERIFY(QFileInfo::exists(QDir(storeDir).filePath(id2)));
        QVERIFY(QFile::remove(QDir(storeDir).filePath(id2)));

        // Reload from fresh store instance.
        RecordImageStore reloaded(storeDir);
        QVERIFY(reloaded.hasImage(idFromFile));
        QCOMPARE(reloaded.image(idFromFile).size(), QSize(320, 200));

        // Export image to external path.
        const QString exported = dir.filePath(QStringLiteral("exported.png"));
        QVERIFY2(reloaded.exportImage(idFromFile, exported, &error), qPrintable(error));
        QCOMPARE(QImage(exported).size(), QSize(320, 200));

        // Extract IDs from Markdown & prune unreferenced files.
        const QString md = QStringLiteral("![a](record-image:%1){width=220 align=left}\n\ntext").arg(idFromFile);
        const QSet<QString> ids = RecordImageStore::extractIds(md);
        QCOMPARE(ids, QSet<QString>{idFromFile});
        QCOMPARE(RecordImageStore::pruneUnreferenced(storeDir, ids), 0);
        QVERIFY(QFileInfo::exists(QDir(storeDir).filePath(idFromFile)));
        QCOMPARE(RecordImageStore::pruneUnreferenced(storeDir, {}), 1);
        QVERIFY(!QFileInfo::exists(QDir(storeDir).filePath(idFromFile)));
    }

    void recordImagesInsertAlignResizeDragUndoAndCopy() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        RecordImageStore store(dir.filePath(QStringLiteral("record-images")));

        auto makeCardImage = [](const QSize &sz, const QColor &bg, const QColor &accent, const QString &label) {
            QImage img(sz, QImage::Format_ARGB32);
            img.fill(bg);
            QPainter p(&img);
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(Qt::NoPen);
            p.setBrush(accent);
            p.drawRoundedRect(QRectF(14, 14, sz.width() - 28, sz.height() - 28), 10, 10);
            p.setPen(Qt::white);
            QFont f(QStringLiteral("Microsoft YaHei"), 14, QFont::Bold);
            p.setFont(f);
            p.drawText(img.rect(), Qt::AlignCenter, label);
            return img;
        };

        const QImage cardA = makeCardImage(QSize(320, 200), QColor(QStringLiteral("#204969")), QColor(QStringLiteral("#3a7bd5")), QStringLiteral("图 A 320×200"));
        const QImage cardB = makeCardImage(QSize(260, 180), QColor(QStringLiteral("#4a2545")), QColor(QStringLiteral("#b84a62")), QStringLiteral("图 B 260×180"));
        const QString dropFilePath = dir.filePath(QStringLiteral("diagram-b.png"));
        QVERIFY(cardB.save(dropFilePath, "PNG"));

        HeadingTextEdit editor;
        editor.setImageStore(&store);
        editor.setTextPointSize(12);
        editor.resize(780, 620);
        editor.show();
        QCoreApplication::processEvents();
        auto *live = editor.findChild<MarkdownEdit *>();
        QVERIFY(live);
        live->setFocus();

        // 1. Clipboard paste inserts a default Center-aligned standalone image.
        QApplication::clipboard()->setImage(cardA);
        QTest::keyClick(live, Qt::Key_V, Qt::ControlModifier);
        QCoreApplication::processEvents();
        const QSet<QString> pastedIds = RecordImageStore::extractIds(editor.toPlainText());
        QCOMPARE(pastedIds.size(), 1);
        const QString idA = *pastedIds.begin();
        QVERIFY(editor.toPlainText().contains(QStringLiteral("record-image:%1").arg(idA)));
        const auto pastedTokens = MarkdownText::imageTokens(editor.toPlainText());
        QCOMPARE(pastedTokens.size(), 1);
        QCOMPARE(pastedTokens.first().align, MarkdownText::ImageAlign::Center);

        // 2. Drag-and-drop image file inserts second image.
        QMimeData dropMime;
        dropMime.setUrls({QUrl::fromLocalFile(dropFilePath)});
        const QPoint dropPos(live->viewport()->width() / 2, live->viewport()->height() - 40);
        QDragEnterEvent dragEnter(dropPos, Qt::CopyAction, &dropMime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(live->viewport(), &dragEnter);
        QVERIFY(dragEnter.isAccepted());
        QDropEvent dropEvent(dropPos, Qt::CopyAction, &dropMime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(live->viewport(), &dropEvent);
        QCoreApplication::processEvents();
        const QSet<QString> afterDropIds = RecordImageStore::extractIds(editor.toPlainText());
        QCOMPARE(afterDropIds.size(), 2);
        QString idB;
        for (const auto &id : afterDropIds) if (id != idA) idB = id;
        QVERIFY(!idB.isEmpty());

        // 3. Standalone block alignment verification + backward compatibility for legacy wrap=left/right.
        const auto legacyLeft = MarkdownText::imageTokens(QStringLiteral("![旧左](record-image:%1){width=220 wrap=left}").arg(idA));
        const auto legacyRight = MarkdownText::imageTokens(QStringLiteral("![旧右](record-image:%1){width=200 wrap=right}").arg(idB));
        QCOMPARE(legacyLeft.size(), 1);
        QCOMPARE(legacyLeft.first().align, MarkdownText::ImageAlign::Left);
        QCOMPARE(legacyRight.size(), 1);
        QCOMPARE(legacyRight.first().align, MarkdownText::ImageAlign::Right);

        const QString leftPara = QStringLiteral("居左图片下方说明段落：图片独占一行靠左排布，正文段落严格位于图片下方，绝不会与图片重叠或互相挤压。");
        const QString rightPara = QStringLiteral("居右图片下方说明段落：右侧对齐的图片同样独占一行，宽屏和窄屏下都保持干净稳定的纵向节奏。");
        const QString alignDoc = QStringLiteral(
            "## 图文排版效果\n\n"
            "![左图](record-image:%1){width=220 align=left}\n"
            "%2\n\n"
            "![右图](record-image:%3){width=200 align=right}\n"
            "%4\n")
            .arg(idA, leftPara, idB, rightPara);
        editor.setPlainText(alignDoc);
        live->setSourceCursor(alignDoc.size());
        QCoreApplication::processEvents();

        const int leftImgSourceStart = alignDoc.indexOf(QStringLiteral("![左图]"));
        const int rightImgSourceStart = alignDoc.indexOf(QStringLiteral("![右图]"));
        QVERIFY(leftImgSourceStart >= 0 && rightImgSourceStart > leftImgSourceStart);
        const QRectF leftImgRect = live->imageRectInViewport(leftImgSourceStart);
        const QRectF rightImgRect = live->imageRectInViewport(rightImgSourceStart);
        QVERIFY(leftImgRect.isValid() && leftImgRect.width() >= 210 && leftImgRect.height() >= 120);
        QVERIFY(rightImgRect.isValid() && rightImgRect.width() >= 190 && rightImgRect.height() >= 120);
        QVERIFY2(leftImgRect.left() < 32.0, qPrintable(QStringLiteral("Expected left-aligned image near left edge, got %1").arg(leftImgRect.left())));
        QVERIFY2(rightImgRect.right() > live->viewport()->width() - 40.0,
                 qPrintable(QStringLiteral("Expected right-aligned image near right edge, right=%1 vw=%2")
                                .arg(rightImgRect.right()).arg(live->viewport()->width())));

        auto *docLayout = live->document()->documentLayout();
        const qreal scrollY = live->verticalScrollBar()->value();
        QRectF leftParaRect, rightParaRect;
        for (QTextBlock b = live->document()->begin(); b.isValid(); b = b.next()) {
            if (b.text().startsWith(QStringLiteral("居左图片下方说明段落"))) {
                leftParaRect = docLayout->blockBoundingRect(b).translated(0, -scrollY);
            } else if (b.text().startsWith(QStringLiteral("居右图片下方说明段落"))) {
                rightParaRect = docLayout->blockBoundingRect(b).translated(0, -scrollY);
            }
        }
        QVERIFY(leftParaRect.isValid() && rightParaRect.isValid());
        QVERIFY2(leftParaRect.top() >= leftImgRect.bottom() - 1.0,
                 qPrintable(QStringLiteral("Paragraph overlapped left image: paraTop=%1 imgBottom=%2")
                                .arg(leftParaRect.top()).arg(leftImgRect.bottom())));
        QVERIFY2(rightParaRect.top() >= rightImgRect.bottom() - 1.0,
                 qPrintable(QStringLiteral("Paragraph overlapped right image: paraTop=%1 imgBottom=%2")
                                .arg(rightParaRect.top()).arg(rightImgRect.bottom())));

        const QString outDir = QCoreApplication::applicationDirPath();
        QVERIFY(editor.grab().save(outDir + QStringLiteral("/record-images-align.png")));

        // 4. Click image to select (must NOT expose raw Markdown) & floating toolbar offers only 居左/居中/居右/原尺寸/删除.
        QTest::mouseClick(live->viewport(), Qt::LeftButton, Qt::NoModifier, leftImgRect.center().toPoint());
        QCoreApplication::processEvents();
        QVERIFY(live->hasSelectedImage());
        QVERIFY(!live->toPlainText().contains(QStringLiteral("![左图]")));
        auto *imgBar = editor.window()->findChild<ImageActionToolbar *>(QStringLiteral("imageActionToolbar"));
        QVERIFY(imgBar && imgBar->isVisible());
        QVERIFY(editor.grab().save(outDir + QStringLiteral("/record-image-selected-toolbar.png")));

        QStringList btnLabels;
        QToolButton *rightAlignBtn = nullptr;
        for (auto *btn : imgBar->findChildren<QToolButton *>()) {
            btnLabels.append(btn->text());
            if (btn->text() == QStringLiteral("居右")) rightAlignBtn = btn;
        }
        QCOMPARE(btnLabels, QStringList({QStringLiteral("居左"), QStringLiteral("居中"), QStringLiteral("居右"),
                                         QStringLiteral("原尺寸"), QStringLiteral("删除")}));
        QVERIFY(rightAlignBtn);
        rightAlignBtn->click();
        QCoreApplication::processEvents();
        QVERIFY(editor.toPlainText().contains(QStringLiteral("![左图](record-image:%1){width=220 align=right}").arg(idA)));

        // Switch back to Left via API and test interactive corner-handle resize + single Ctrl+Z undo.
        QVERIFY(live->setSelectedImageAlign(MarkdownText::ImageAlign::Left));
        QCoreApplication::processEvents();
        const QString beforeResize = editor.toPlainText();
        const QRectF selRect = live->imageRectInViewport(leftImgSourceStart);
        const QPoint brHandle = selRect.bottomRight().toPoint();
        const QPoint dragTo(brHandle.x() + 72, brHandle.y() + 45);
        QTest::mousePress(live->viewport(), Qt::LeftButton, Qt::NoModifier, brHandle);
        QTest::mouseMove(live->viewport(), dragTo);
        QCoreApplication::processEvents();
        const QRectF liveResizedRect = live->imageRectInViewport(leftImgSourceStart);
        QVERIFY(liveResizedRect.width() > selRect.width() + 40);
        QTest::mouseRelease(live->viewport(), Qt::LeftButton, Qt::NoModifier, dragTo);
        QCoreApplication::processEvents();
        QVERIFY(editor.toPlainText() != beforeResize);
        QVERIFY(!editor.toPlainText().contains(QStringLiteral("width=220")));
        // Single Ctrl+Z must restore exact pre-resize width.
        QTest::keyClick(live, Qt::Key_Z, Qt::ControlModifier);
        QCoreApplication::processEvents();
        QCOMPARE(editor.toPlainText(), beforeResize);

        // 5. Drag-to-reposition image to the bottom -> moves cleanly, preserves alignment, single Ctrl+Z restores.
        const QString beforeMove = editor.toPlainText();
        const QRectF moveStartRect = live->imageRectInViewport(leftImgSourceStart);
        QVERIFY(moveStartRect.isValid());
        const QPoint dragStart = moveStartRect.center().toPoint();
        const QPoint dragEnd(live->viewport()->width() / 2, live->viewport()->height() - 12);
        QTest::mousePress(live->viewport(), Qt::LeftButton, Qt::NoModifier, dragStart);
        QTest::mouseMove(live->viewport(), dragStart + QPoint(24, 24));
        QTest::mouseMove(live->viewport(), dragEnd);
        QCoreApplication::processEvents();
        QTest::mouseRelease(live->viewport(), Qt::LeftButton, Qt::NoModifier, dragEnd);
        QCoreApplication::processEvents();
        QVERIFY(editor.toPlainText() != beforeMove);
        QVERIFY(editor.toPlainText().contains(QStringLiteral("![左图](record-image:%1){width=220 align=left}").arg(idA)));
        QVERIFY(editor.toPlainText().indexOf(QStringLiteral("![左图]")) > editor.toPlainText().indexOf(QStringLiteral("![右图]")));
        QTest::keyClick(live, Qt::Key_Z, Qt::ControlModifier);
        QCoreApplication::processEvents();
        QCOMPARE(editor.toPlainText(), beforeMove);

        // 6. Copy selected image & paste preserves size/align, and Delete + Ctrl+Z works.
        QVERIFY(live->selectImageAtSource(leftImgSourceStart));
        QTest::keyClick(live, Qt::Key_C, Qt::ControlModifier);
        QCoreApplication::processEvents();
        const auto *copiedMime = QApplication::clipboard()->mimeData();
        QVERIFY(copiedMime && copiedMime->hasImage());
        QVERIFY2(copiedMime->hasFormat(QStringLiteral("application/x-orchestrate-record-image-md")),
                 qPrintable(QStringLiteral("hasSel=%1 formats=%2 text=%3")
                                .arg(live->hasSelectedImage())
                                .arg(copiedMime->formats().join(QLatin1Char(',')))
                                .arg(copiedMime->text())));
        live->clearImageSelection();
        live->setSourceCursor(editor.toPlainText().size());
        QTest::keyClick(live, Qt::Key_V, Qt::ControlModifier);
        QCoreApplication::processEvents();
        QCOMPARE(editor.toPlainText().count(QStringLiteral("![左图](record-image:%1){width=220 align=left}").arg(idA)), 2);
        QTest::keyClick(live, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(editor.toPlainText(), beforeMove);

        QVERIFY(live->selectImageAtSource(leftImgSourceStart));
        QTest::keyClick(live, Qt::Key_Delete);
        QCoreApplication::processEvents();
        QVERIFY(!editor.toPlainText().contains(idA));
        QTest::keyClick(live, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(editor.toPlainText(), beforeMove);

        // 7. Missing image ID renders safely with placeholder without crashing.
        editor.setPlainText(QStringLiteral("![缺失](record-image:0123456789abcdef0123456789abcdef.png){width=180}\n\n后续文本"));
        QCoreApplication::processEvents();
        QVERIFY(editor.grab().width() > 0);
    }

    void textColorsOnHeadingsParagraphsAndStyledTitle() {
        UiTheme::setInstalledThemes({TestSkinFixture::theme()});
        const auto restoreTheme = qScopeGuard([] {
            UiTheme::setInstalledThemes({});
            UiTheme::apply(*qApp, "mist", "standard");
        });
        UiTheme::apply(*qApp, "mist", "standard");

        HeadingTextEdit editor;
        editor.setTextPointSize(13);
        editor.resize(740, 520);
        editor.show();
        auto *live = editor.findChild<MarkdownEdit *>();
        QVERIFY(live);

        const QString source = QStringLiteral(
            "## 核心设计标题\n\n"
            "普通正文、重要警告和彩虹高亮效果展示。\n\n"
            "## 彩虹二级标题\n\n"
            "- 列表红色重点项\n");
        editor.setPlainText(source);
        live->setSourceCursor(source.size());
        QCoreApplication::processEvents();

        // Select "核心设计" inside "## 核心设计标题" via view positions and apply Red via floating toolbar!
        live->setFocus();
        const int redStart = source.indexOf(QStringLiteral("核心设计"));
        const int redEnd = redStart + 4;
        live->setSourceCursor(redEnd, redStart);
        QCoreApplication::processEvents();
        auto *colorBar = editor.window()->findChild<TextColorToolbar *>(QStringLiteral("textColorToolbar"));
        QVERIFY(colorBar && colorBar->isVisible());
        QToolButton *redBtn = nullptr;
        for (auto *btn : colorBar->findChildren<QToolButton *>()) {
            if (btn->text() == QStringLiteral("红")) { redBtn = btn; break; }
        }
        QVERIFY(redBtn);
        redBtn->click();
        QCoreApplication::processEvents();
        QVERIFY(editor.toPlainText().startsWith(QStringLiteral("## {color:red}核心设计{/color}标题")));

        // Apply Yellow to "重要警告", Rainbow to "彩虹高亮" and "彩虹二级标题", Red to "列表红色重点项".
        auto colorWord = [&](const QString &word, MarkdownText::TextColor color) {
            const QString cur = editor.toPlainText();
            const int s = cur.indexOf(word);
            QVERIFY2(s >= 0, qPrintable(word));
            live->setSourceCursor(s + word.size(), s);
            live->applyColorToSelection(color);
        };
        colorWord(QStringLiteral("重要警告"), MarkdownText::TextColor::Yellow);
        colorWord(QStringLiteral("彩虹高亮"), MarkdownText::TextColor::Rainbow);
        colorWord(QStringLiteral("彩虹二级标题"), MarkdownText::TextColor::Rainbow);
        colorWord(QStringLiteral("列表红色重点项"), MarkdownText::TextColor::Red);

        // Move caret away from headings so headings render visually.
        live->setSourceCursor(editor.toPlainText().size());
        QCoreApplication::processEvents();

        // Verify "## {color:red}核心设计{/color}标题" keeps heading bold + enlarged font size AND red color!
        const QTextBlock h2Block = live->document()->firstBlock();
        QCOMPARE(h2Block.text(), QStringLiteral("核心设计标题"));
        bool sawRedHeading = false;
        bool sawDefaultHeading = false;
        for (auto it = h2Block.begin(); !it.atEnd(); ++it) {
            const QTextFragment frag = it.fragment();
            if (frag.text().contains(QStringLiteral("核心设计"))) {
                QVERIFY(frag.charFormat().fontWeight() >= QFont::Bold);
                QVERIFY(frag.charFormat().fontPointSize() > 13.0);
                QCOMPARE(frag.charFormat().foreground().color(), MarkdownText::resolvedColor(MarkdownText::TextColor::Red));
                sawRedHeading = true;
            } else if (frag.text().contains(QStringLiteral("标题"))) {
                QVERIFY(frag.charFormat().fontWeight() >= QFont::Bold);
                QVERIFY(frag.charFormat().fontPointSize() > 13.0);
                QVERIFY(!frag.charFormat().hasProperty(QTextFormat::ForegroundBrush)
                        || frag.charFormat().foreground().color() == QColor(UiTheme::Text));
                sawDefaultHeading = true;
            }
        }
        QVERIFY(sawRedHeading && sawDefaultHeading);

        // Verify "## {color:rainbow}彩虹二级标题{/color}" keeps heading bold + enlarged AND distinct per-character rainbow colors!
        QTextBlock rainbowHeadingBlock;
        for (QTextBlock b = live->document()->begin(); b.isValid(); b = b.next()) {
            if (b.text() == QStringLiteral("彩虹二级标题")) { rainbowHeadingBlock = b; break; }
        }
        QVERIFY(rainbowHeadingBlock.isValid());
        QSet<QRgb> rainbowHeadingColors;
        for (auto it = rainbowHeadingBlock.begin(); !it.atEnd(); ++it) {
            const QTextFragment frag = it.fragment();
            QVERIFY(frag.charFormat().fontWeight() >= QFont::Bold);
            QVERIFY(frag.charFormat().fontPointSize() > 13.0);
            rainbowHeadingColors.insert(frag.charFormat().foreground().color().rgb());
        }
        QVERIFY2(rainbowHeadingColors.size() >= 4, qPrintable(QStringLiteral("Expected distinct rainbow colors, got %1").arg(rainbowHeadingColors.size())));

        const QString outDir = QCoreApplication::applicationDirPath();
        QVERIFY(editor.grab().save(outDir + QStringLiteral("/record-colors-light.png")));

        // Verify dark theme updates colors to legible light variants without losing markup.
        UiTheme::apply(*qApp, TestSkinFixture::Id, "standard");
        QCoreApplication::processEvents();
        QVERIFY(MarkdownText::resolvedColor(MarkdownText::TextColor::Red).lightness() > 140);
        QVERIFY(MarkdownText::resolvedColor(MarkdownText::TextColor::Yellow).lightness() > 140);
        QVERIFY(editor.grab().save(outDir + QStringLiteral("/record-colors-dark.png")));
        UiTheme::apply(*qApp, "mist", "standard");
        QCoreApplication::processEvents();

        // Overlapping re-color must NOT produce nested {color:...} tags, and Default clears color cleanly.
        const QString withRed = editor.toPlainText();
        const int overlapStart = withRed.indexOf(QStringLiteral("设计"));
        const int overlapEnd = withRed.indexOf(QStringLiteral("标题")) + 2;
        live->setSourceCursor(overlapEnd, overlapStart);
        live->applyColorToSelection(MarkdownText::TextColor::Yellow);
        const QString afterOverlap = editor.toPlainText();
        QVERIFY(!afterOverlap.contains(QStringLiteral("{color:red}{color:")));
        QVERIFY(!afterOverlap.contains(QStringLiteral("{color:yellow}{color:")));
        QCOMPARE(MarkdownText::stripColorMarkup(afterOverlap.section(QLatin1Char('\n'), 0, 0)),
                 QStringLiteral("## 核心设计标题"));

        const QString line0 = afterOverlap.section(QLatin1Char('\n'), 0, 0);
        live->setSourceCursor(line0.size(), 3);
        live->applyColorToSelection(MarkdownText::TextColor::Default);
        QCOMPARE(editor.toPlainText().section(QLatin1Char('\n'), 0, 0), QStringLiteral("## 核心设计标题"));

        // Verify StyledTitleEdit coloring, plainText stripping, single-line sanitization, and undo/redo.
        StyledTitleEdit title;
        title.resize(460, 44);
        title.show();
        title.setText(QStringLiteral("项目周报与里程碑"));
        auto selectTitle = [&](int from, int to) {
            QTextCursor c = title.textCursor();
            c.setPosition(from);
            c.setPosition(to, QTextCursor::KeepAnchor);
            title.setTextCursor(c);
        };
        selectTitle(2, 4); // "周报"
        title.applyColorToSelection(MarkdownText::TextColor::Red);
        selectTitle(5, 8); // "里程碑"
        title.applyColorToSelection(MarkdownText::TextColor::Rainbow);
        QCOMPARE(title.plainText(), QStringLiteral("项目周报与里程碑"));
        QCOMPARE(title.text(), QStringLiteral("项目{color:red}周报{/color}与{color:rainbow}里程碑{/color}"));
        QVERIFY(title.isUndoAvailable());
        title.undo();
        QCOMPARE(title.text(), QStringLiteral("项目{color:red}周报{/color}与里程碑"));
        title.redo();
        QCOMPARE(title.text(), QStringLiteral("项目{color:red}周报{/color}与{color:rainbow}里程碑{/color}"));
        title.setText(QStringLiteral("第一行\n第二行"));
        QVERIFY(!title.text().contains(QLatin1Char('\n')));
    }

    void recordImagesDoNotCorruptAdjacentTextOrImages() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        RecordImageStore store(dir.filePath(QStringLiteral("record-images")));

        auto makeImg = [](const QColor &c) {
            QImage img(220, 140, QImage::Format_ARGB32);
            img.fill(c);
            return img;
        };
        const QImage imgA = makeImg(QColor(QStringLiteral("#2a6f97")));
        const QImage imgB = makeImg(QColor(QStringLiteral("#9b2226")));
        const QImage imgC = makeImg(QColor(QStringLiteral("#2b9348")));
        QString err;
        const QString idA = store.stageImage(imgA, &err);
        const QString idB = store.stageImage(imgB, &err);
        const QString idC = store.stageImage(imgC, &err);
        QVERIFY(!idA.isEmpty() && !idB.isEmpty() && !idC.isEmpty());

        HeadingTextEdit editor;
        editor.setImageStore(&store);
        editor.setTextPointSize(12);
        editor.resize(760, 560);
        editor.show();
        auto *live = editor.findChild<MarkdownEdit *>();
        QVERIFY(live);
        live->setFocus();

        auto assertMatchesFresh = [&](const char *step) {
            QCoreApplication::processEvents();
            HeadingTextEdit fresh;
            fresh.setImageStore(&store);
            fresh.setTextPointSize(12);
            fresh.resize(760, 560);
            fresh.show();
            fresh.setPlainText(editor.toPlainText());
            auto *freshLive = fresh.findChild<MarkdownEdit *>();
            QVERIFY(freshLive);
            // Match active cursor block so active/rendered state is identical.
            freshLive->setSourceCursor(live->sourcePosition(live->textCursor().position()),
                                       live->sourcePosition(live->textCursor().anchor()));
            QCoreApplication::processEvents();
            QVERIFY2(live->document()->characterCount() == freshLive->document()->characterCount(),
                     qPrintable(QStringLiteral("[%1] charCount mismatch: actual=%2 fresh=%3")
                                    .arg(QLatin1String(step))
                                    .arg(live->document()->characterCount())
                                    .arg(freshLive->document()->characterCount())));
            QVERIFY2(live->toPlainText() == freshLive->toPlainText(),
                     qPrintable(QStringLiteral("[%1] plain text mismatch:\nactual=%2\nfresh=%3")
                                    .arg(QLatin1String(step), live->toPlainText(), freshLive->toPlainText())));
            QTextBlock ab = live->document()->begin();
            QTextBlock fb = freshLive->document()->begin();
            int idx = 0;
            while (ab.isValid() && fb.isValid()) {
                QVERIFY2(ab.text() == fb.text(),
                         qPrintable(QStringLiteral("[%1] block %2 text mismatch: '%3' vs '%4'")
                                        .arg(QLatin1String(step)).arg(idx).arg(ab.text(), fb.text())));
                QVERIFY2(ab.blockFormat().alignment() == fb.blockFormat().alignment(),
                         qPrintable(QStringLiteral("[%1] block %2 alignment mismatch: %3 vs %4")
                                        .arg(QLatin1String(step)).arg(idx)
                                        .arg(int(ab.blockFormat().alignment())).arg(int(fb.blockFormat().alignment()))));
                QVERIFY2(ab.blockFormat().lineHeightType() == fb.blockFormat().lineHeightType()
                             && qFuzzyCompare(ab.blockFormat().lineHeight() + 1.0, fb.blockFormat().lineHeight() + 1.0),
                         qPrintable(QStringLiteral("[%1] block %2 lineHeight mismatch: type %3/%4 val %5/%6")
                                        .arg(QLatin1String(step)).arg(idx)
                                        .arg(ab.blockFormat().lineHeightType()).arg(fb.blockFormat().lineHeightType())
                                        .arg(ab.blockFormat().lineHeight()).arg(fb.blockFormat().lineHeight())));
                ab = ab.next();
                fb = fb.next();
                ++idx;
            }
            QVERIFY2(!ab.isValid() && !fb.isValid(), qPrintable(QStringLiteral("[%1] block count mismatch").arg(QLatin1String(step))));
        };

        // 1. Pasting at end of text & pasting back-to-back images must NOT eat the last char or preceding image.
        editor.setPlainText(QStringLiteral("你好世界"));
        live->setSourceCursor(4);
        QApplication::clipboard()->setImage(imgA);
        QTest::keyClick(live, Qt::Key_V, Qt::ControlModifier);
        QCoreApplication::processEvents();
        QVERIFY(editor.toPlainText().startsWith(QStringLiteral("你好世界\n")));
        QCOMPARE(live->document()->firstBlock().text(), QStringLiteral("你好世界"));
        assertMatchesFresh("paste-tail-after-text");

        // Immediately paste Image B while Image A is selected -> BOTH Image A and Image B must survive!
        QVERIFY(live->hasSelectedImage());
        QApplication::clipboard()->setImage(imgB);
        QTest::keyClick(live, Qt::Key_V, Qt::ControlModifier);
        QCoreApplication::processEvents();
        QVERIFY(editor.toPlainText().contains(idA));
        QVERIFY(editor.toPlainText().contains(idB));
        QCOMPARE(live->document()->firstBlock().text(), QStringLiteral("你好世界"));
        assertMatchesFresh("paste-second-image-while-first-selected");

        // Typing right after pasting an image must start a new line instead of merging into the image token!
        QTest::keyClicks(live, QStringLiteral("abc"));
        QCoreApplication::processEvents();
        QVERIFY(editor.toPlainText().endsWith(QStringLiteral("\nabc")));
        QCOMPARE(MarkdownText::parse(editor.toPlainText()).at(2).kind, MarkdownText::Kind::Image);
        assertMatchesFresh("type-after-selected-image");

        // 2. Pasting/switching/deleting an image above left-aligned text must NOT center or crush adjacent text.
        editor.setPlainText(QStringLiteral("第一段左对齐文字\n第二段左对齐文字"));
        live->setSourceCursor(editor.toPlainText().indexOf(QStringLiteral("第二段")));
        QApplication::clipboard()->setImage(imgA);
        QTest::keyClick(live, Qt::Key_V, Qt::ControlModifier);
        QCoreApplication::processEvents();
        assertMatchesFresh("paste-center-above-paragraph");

        QVERIFY(live->setSelectedImageAlign(MarkdownText::ImageAlign::Left));
        QCoreApplication::processEvents();
        assertMatchesFresh("switch-to-left-above-paragraph");

        QTest::keyClick(live, Qt::Key_Delete);
        QCoreApplication::processEvents();
        QCOMPARE(editor.toPlainText(), QStringLiteral("第一段左对齐文字\n第二段左对齐文字"));
        assertMatchesFresh("delete-left-aligned-above-paragraph");

        // Typing/inserting text above a centered image must keep that image centered.
        editor.setPlainText(QStringLiteral("![图B](record-image:%1)").arg(idB));
        live->setSourceCursor(0);
        QTest::keyClick(live, Qt::Key_Return);
        QTest::keyClicks(live, QStringLiteral("top text"));
        QCoreApplication::processEvents();
        QCOMPARE(editor.toPlainText(), QStringLiteral("top text\n![图B](record-image:%1)").arg(idB));
        assertMatchesFresh("insert-text-above-centered-image");

        // 3. Editing/resizing/aligning above a downstream image must NOT corrupt adjacent text or images when touching the downstream image!
        const QString twoImages = QStringLiteral(
            "前言文字\n"
            "![图A](record-image:%1){width=180}\n"
            "中间说明文字\n"
            "![图B](record-image:%2){width=180}\n"
            "结尾文字").arg(idA, idB);
        editor.setPlainText(twoImages);
        live->setSourceCursor(0);
        QTest::keyClicks(live, QStringLiteral("prefix text shifting all downstream offsets! "));
        QCoreApplication::processEvents();
        assertMatchesFresh("edit-prefix-before-two-images");

        // Click Image A -> switch to Left (changes Image A's Markdown length too!).
        const int posA = editor.toPlainText().indexOf(QStringLiteral("![图A]"));
        QVERIFY(live->selectImageAtSource(posA));
        QVERIFY(live->setSelectedImageAlign(MarkdownText::ImageAlign::Left));
        QCoreApplication::processEvents();
        assertMatchesFresh("align-first-image-with-second-below");

        // Now click Image B visually and switch to Right -> Image A and middle text MUST stay 100% intact!
        const int posB = editor.toPlainText().indexOf(QStringLiteral("![图B]"));
        const QRectF rectB = live->imageRectInViewport(posB);
        QVERIFY(rectB.isValid());
        QTest::mouseClick(live->viewport(), Qt::LeftButton, Qt::NoModifier, rectB.center().toPoint());
        QCoreApplication::processEvents();
        QVERIFY(live->hasSelectedImage());
        QVERIFY(live->setSelectedImageAlign(MarkdownText::ImageAlign::Right));
        QCoreApplication::processEvents();
        QVERIFY(editor.toPlainText().contains(QStringLiteral("![图A](record-image:%1){width=180 align=left}").arg(idA)));
        QVERIFY(editor.toPlainText().contains(QStringLiteral("\n中间说明文字\n")));
        QVERIFY(editor.toPlainText().contains(QStringLiteral("![图B](record-image:%1){width=180 align=right}").arg(idB)));
        QVERIFY(editor.toPlainText().endsWith(QStringLiteral("\n结尾文字")));
        assertMatchesFresh("align-downstream-image-after-upstream-edits");

        // Resize downstream Image B by handle -> adjacent text and Image A stay untouched!
        const int posBAfterAlign = editor.toPlainText().indexOf(QStringLiteral("![图B]"));
        const QRectF rectB2 = live->imageRectInViewport(posBAfterAlign);
        const QPoint blHandle = rectB2.bottomLeft().toPoint();
        QTest::mousePress(live->viewport(), Qt::LeftButton, Qt::NoModifier, blHandle);
        QTest::mouseMove(live->viewport(), blHandle - QPoint(50, -30));
        QTest::mouseRelease(live->viewport(), Qt::LeftButton, Qt::NoModifier, blHandle - QPoint(50, -30));
        QCoreApplication::processEvents();
        QVERIFY(editor.toPlainText().contains(QStringLiteral("![图A](record-image:%1){width=180 align=left}").arg(idA)));
        QVERIFY(editor.toPlainText().contains(QStringLiteral("\n中间说明文字\n")));
        QVERIFY(editor.toPlainText().endsWith(QStringLiteral("\n结尾文字")));
        assertMatchesFresh("resize-downstream-image");

        // 4. Selecting text, clicking an image, and pressing Ctrl+V must NOT delete the previously selected text!
        const int midStart = editor.toPlainText().indexOf(QStringLiteral("中间说明文字"));
        live->setSourceCursor(midStart + 6, midStart);
        QCoreApplication::processEvents();
        const int posA2 = editor.toPlainText().indexOf(QStringLiteral("![图A]"));
        const QRectF rectA2 = live->imageRectInViewport(posA2);
        QVERIFY(rectA2.isValid());
        QTest::mouseClick(live->viewport(), Qt::LeftButton, Qt::NoModifier, rectA2.center().toPoint());
        QApplication::clipboard()->setImage(imgC);
        QTest::keyClick(live, Qt::Key_V, Qt::ControlModifier);
        QCoreApplication::processEvents();
        QVERIFY2(editor.toPlainText().contains(QStringLiteral("中间说明文字")),
                 qPrintable(QStringLiteral("Previously selected text was deleted! md=\n%1").arg(editor.toPlainText())));
        QVERIFY(editor.toPlainText().contains(idC));
        assertMatchesFresh("paste-after-clicking-image-with-prior-text-selection");

        // 5. Dragging an aligned image past a paragraph moves it cleanly while preserving its alignment & text.
        const QString singleImg = QStringLiteral(
            "![图A](record-image:%1){width=200 align=right}\n%2")
            .arg(idA, QStringLiteral("这是一段位于图片下方的正文，用来验证拖动图片到段落下方后，图片对齐方式保持不变且正文一字不差。").repeated(2));
        editor.setPlainText(singleImg);
        live->setSourceCursor(singleImg.size());
        QCoreApplication::processEvents();
        const QRectF imgRect = live->imageRectInViewport(0);
        QVERIFY(imgRect.isValid());
        const QPoint startPt = imgRect.center().toPoint();
        const QPoint bottomPt(live->viewport()->width() / 2, live->viewport()->height() - 12);
        QTest::mousePress(live->viewport(), Qt::LeftButton, Qt::NoModifier, startPt);
        QTest::mouseMove(live->viewport(), startPt + QPoint(0, 24));
        QTest::mouseMove(live->viewport(), bottomPt);
        QTest::mouseRelease(live->viewport(), Qt::LeftButton, Qt::NoModifier, bottomPt);
        QCoreApplication::processEvents();
        QVERIFY2(editor.toPlainText().endsWith(QStringLiteral("\n![图A](record-image:%1){width=200 align=right}").arg(idA)),
                 qPrintable(editor.toPlainText()));
        assertMatchesFresh("drag-aligned-image-below-paragraph");

        // 6. Pasting inside colored text, headings, and tables must NOT break surrounding syntax.
        editor.setPlainText(QStringLiteral("{color:red}重要提示{/color}"));
        live->setSourceCursor(editor.toPlainText().indexOf(QStringLiteral("提示")));
        QApplication::clipboard()->setImage(imgA);
        QTest::keyClick(live, Qt::Key_V, Qt::ControlModifier);
        QCoreApplication::processEvents();
        QVERIFY(editor.toPlainText().contains(QStringLiteral("{color:red}重要{/color}\n")));
        QVERIFY(editor.toPlainText().contains(QStringLiteral("\n{color:red}提示{/color}")));
        QVERIFY(!live->toPlainText().contains(QStringLiteral("{color:")));
        assertMatchesFresh("paste-inside-colored-text");

        editor.setPlainText(QStringLiteral("## 核心标题"));
        live->setSourceCursor(editor.toPlainText().indexOf(QStringLiteral("标题")));
        QTest::keyClick(live, Qt::Key_V, Qt::ControlModifier);
        QCoreApplication::processEvents();
        QVERIFY(editor.toPlainText().startsWith(QStringLiteral("## 核心标题\n")));
        assertMatchesFresh("paste-inside-heading");

        const QString tableMd = QStringLiteral("| A | B |\n| --- | --- |\n| 1 | 2 |");
        editor.setPlainText(tableMd);
        live->setSourceCursor(tableMd.indexOf(QStringLiteral("1")));
        QTest::keyClick(live, Qt::Key_V, Qt::ControlModifier);
        QCoreApplication::processEvents();
        QVERIFY(editor.toPlainText().startsWith(tableMd + QLatin1Char('\n')));
        assertMatchesFresh("paste-inside-table");

        // 7. Replacing selected colored text with a pasted image must not leave orphan {color:...} tags.
        editor.setPlainText(QStringLiteral("前{color:red}重要提示{/color}后"));
        const int selStart = editor.toPlainText().indexOf(QStringLiteral("重要"));
        live->setSourceCursor(selStart + 4, selStart);
        QTest::keyClick(live, Qt::Key_V, Qt::ControlModifier);
        QCoreApplication::processEvents();
        QVERIFY(!editor.toPlainText().contains(QStringLiteral("{color:")));
        QVERIFY(!editor.toPlainText().contains(QStringLiteral("{/color}")));
        QVERIFY(editor.toPlainText().startsWith(QStringLiteral("前\n")));
        QVERIFY(editor.toPlainText().endsWith(QStringLiteral("\n后")));
        assertMatchesFresh("replace-colored-selection-with-image");

        // 8. Backspace at start of text right after an image (or Delete right before an image) selects the image cleanly instead of mangling it.
        const QString aroundImage = QStringLiteral("第一段\n![图A](record-image:%1){width=180}\n第二段").arg(idA);
        editor.setPlainText(aroundImage);
        live->setSourceCursor(aroundImage.indexOf(QStringLiteral("第二段")));
        QTest::keyClick(live, Qt::Key_Backspace);
        QCoreApplication::processEvents();
        QVERIFY(live->hasSelectedImage());
        QCOMPARE(editor.toPlainText(), aroundImage);
        live->clearImageSelection();
        live->setSourceCursor(3); // end of "第一段"
        QTest::keyClick(live, Qt::Key_Delete);
        QCoreApplication::processEvents();
        QVERIFY(live->hasSelectedImage());
        QCOMPARE(editor.toPlainText(), aroundImage);
        assertMatchesFresh("backspace-delete-adjacent-image-selects-cleanly");
    }

    void colorEditingAndUxRegressions() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        RecordImageStore store(dir.filePath(QStringLiteral("record-images")));

        // 1. Color editing: Enter inside & at start of colored text, selection delete/replace/copy, Ctrl+Backspace/Delete.
        {
            HeadingTextEdit editor;
            editor.setImageStore(&store);
            editor.setTextPointSize(12);
            editor.resize(720, 520);
            editor.show();
            auto *live = editor.findChild<MarkdownEdit *>();
            QVERIFY(live);
            live->setFocus();

            // Enter inside colored sentence splits cleanly into two valid colored lines.
            editor.setPlainText(QStringLiteral("{color:red}第一行第二行{/color}"));
            live->setSourceCursor(editor.toPlainText().indexOf(QStringLiteral("第二行")));
            QTest::keyClick(live, Qt::Key_Return);
            QCoreApplication::processEvents();
            QCOMPARE(editor.toPlainText(), QStringLiteral("{color:red}第一行{/color}\n{color:red}第二行{/color}"));
            QVERIFY(!live->toPlainText().contains(QStringLiteral("{color:")));
            QVERIFY(!live->toPlainText().contains(QStringLiteral("{/color}")));

            // Enter at view position 0 of a colored line inserts a blank line above without shattering the tag.
            editor.setPlainText(QStringLiteral("{color:red}整行红色{/color}"));
            {
                QTextCursor c = live->textCursor();
                c.setPosition(0);
                live->setTextCursor(c);
            }
            QTest::keyClick(live, Qt::Key_Return);
            QCoreApplication::processEvents();
            QCOMPARE(editor.toPlainText(), QStringLiteral("\n{color:red}整行红色{/color}"));

            // Typing at view position 0 of a colored line types default-colored text before the colored run.
            editor.setPlainText(QStringLiteral("{color:red}整行红色{/color}"));
            {
                QTextCursor c = live->textCursor();
                c.setPosition(0);
                live->setTextCursor(c);
            }
            QTest::keyClicks(live, QStringLiteral("abc"));
            QCoreApplication::processEvents();
            QCOMPARE(editor.toPlainText(), QStringLiteral("abc{color:red}整行红色{/color}"));

            // Selecting an entire colored word in the middle of a line: Copy, Backspace, and multi-char Replace.
            const QString midColored = QStringLiteral("普通{color:red}重要提示{/color}结束");
            auto selectViewRange = [&](int a, int b) {
                QTextCursor c = live->textCursor();
                c.setPosition(a);
                c.setPosition(b, QTextCursor::KeepAnchor);
                live->setTextCursor(c);
                QCoreApplication::processEvents();
            };

            editor.setPlainText(midColored);
            selectViewRange(2, 6); // "重要提示"
            QTest::keyClick(live, Qt::Key_C, Qt::ControlModifier);
            QCoreApplication::processEvents();
            QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("{color:red}重要提示{/color}"));

            QTest::keyClick(live, Qt::Key_Backspace);
            QCoreApplication::processEvents();
            QCOMPARE(editor.toPlainText(), QStringLiteral("普通结束"));

            editor.setPlainText(midColored);
            selectViewRange(2, 6);
            QTest::keyClicks(live, QStringLiteral("ab"));
            QCoreApplication::processEvents();
            QCOMPARE(editor.toPlainText(), QStringLiteral("普通{color:red}ab{/color}结束"));

            // Cross-boundary selections must never leak orphan opening or closing tags.
            editor.setPlainText(midColored);
            selectViewRange(1, 4); // "通重要"
            QTest::keyClick(live, Qt::Key_Delete);
            QCoreApplication::processEvents();
            QCOMPARE(editor.toPlainText(), QStringLiteral("普{color:red}提示{/color}结束"));

            editor.setPlainText(midColored);
            selectViewRange(4, 7); // "提示结"
            QTest::keyClicks(live, QStringLiteral("X"));
            QCoreApplication::processEvents();
            QCOMPARE(editor.toPlainText(), QStringLiteral("普通{color:red}重要{/color}X束"));

            // Ctrl+Backspace / Ctrl+Delete near color tags must never chew into tag syntax.
            editor.setPlainText(QStringLiteral("hello {color:red}world{/color}test"));
            live->setSourceCursor(editor.toPlainText().size());
            QTest::keyClick(live, Qt::Key_Backspace, Qt::ControlModifier);
            QCoreApplication::processEvents();
            QVERIFY(!live->toPlainText().contains(QStringLiteral("{color:")));
            QVERIFY(!live->toPlainText().contains(QStringLiteral("{/color")));
            QCOMPARE(editor.toPlainText(), QStringLiteral("hello "));

            editor.setPlainText(QStringLiteral("hello {color:red}world{/color} test"));
            live->setSourceCursor(editor.toPlainText().size());
            QTest::keyClick(live, Qt::Key_Backspace, Qt::ControlModifier);
            QCoreApplication::processEvents();
            QCOMPARE(editor.toPlainText(), QStringLiteral("hello {color:red}world{/color} "));

            editor.setPlainText(QStringLiteral("hello{color:red}world{/color} test"));
            live->setSourceCursor(0);
            QTest::keyClick(live, Qt::Key_Delete, Qt::ControlModifier);
            QCoreApplication::processEvents();
            QVERIFY(!live->toPlainText().contains(QStringLiteral("{color:")));
            QVERIFY(!live->toPlainText().contains(QStringLiteral("red}")));
            QCOMPARE(editor.toPlainText(), QStringLiteral("test"));

            editor.setPlainText(QStringLiteral("hello {color:red}world{/color} test"));
            live->setSourceCursor(0);
            QTest::keyClick(live, Qt::Key_Delete, Qt::ControlModifier);
            QCoreApplication::processEvents();
            QCOMPARE(editor.toPlainText(), QStringLiteral("{color:red}world{/color} test"));
        }

        // 2. StyledTitleEdit: color-safe copy/delete, single textChanged emission, and long-title scroll at 0.
        {
            StyledTitleEdit title;
            title.resize(220, 40);
            title.show();
            title.setFocus();
            QSignalSpy spy(&title, &StyledTitleEdit::textChanged);

            title.setText(QStringLiteral("普通{color:red}重要提示{/color}结束"));
            QCOMPARE(spy.count(), 1);
            spy.clear();

            auto selTitle = [&](int a, int b) {
                QTextCursor c = title.textCursor();
                c.setPosition(a);
                c.setPosition(b, QTextCursor::KeepAnchor);
                title.setTextCursor(c);
                QCoreApplication::processEvents();
            };
            selTitle(2, 6);
            QTest::keyClick(&title, Qt::Key_C, Qt::ControlModifier);
            QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("{color:red}重要提示{/color}"));

            QTest::keyClick(&title, Qt::Key_Backspace);
            QCoreApplication::processEvents();
            QCOMPARE(title.text(), QStringLiteral("普通结束"));
            QCOMPARE(spy.count(), 1);

            spy.clear();
            title.setText(QStringLiteral("这是一条非常非常非常非常非常非常非常长的协作记录标题用于检查初始滚动位置"));
            QCoreApplication::processEvents();
            QCOMPARE(spy.count(), 1);
            QCOMPARE(title.horizontalScrollBar()->value(), 0);
        }

        // 3. Typing, IME commit, and pasting plain text at start/end of unselected standalone image never merges into image line.
        QImage sampleImg(240, 140, QImage::Format_ARGB32);
        sampleImg.fill(QColor(QStringLiteral("#3a7bd5")));
        QString err;
        const QString imgId = store.stageImage(sampleImg, &err);
        QVERIFY(!imgId.isEmpty());
        const QString imgLine = QStringLiteral("![图](record-image:%1){width=200}").arg(imgId);
        {
            HeadingTextEdit editor;
            editor.setImageStore(&store);
            editor.resize(700, 480);
            editor.show();
            auto *live = editor.findChild<MarkdownEdit *>();
            QVERIFY(live);
            live->setFocus();

            editor.setPlainText(imgLine);
            live->setSourceCursor(0);
            QTest::keyClicks(live, QStringLiteral("top"));
            QCoreApplication::processEvents();
            QCOMPARE(editor.toPlainText(), QStringLiteral("top\n") + imgLine);
            QCOMPARE(MarkdownText::parse(editor.toPlainText()).at(1).kind, MarkdownText::Kind::Image);

            editor.setPlainText(imgLine);
            live->setSourceCursor(imgLine.size());
            QTest::keyClicks(live, QStringLiteral("bot"));
            QCoreApplication::processEvents();
            QCOMPARE(editor.toPlainText(), imgLine + QStringLiteral("\nbot"));
            QCOMPARE(MarkdownText::parse(editor.toPlainText()).at(0).kind, MarkdownText::Kind::Image);

            editor.setPlainText(imgLine);
            live->setSourceCursor(imgLine.size());
            QApplication::clipboard()->setText(QStringLiteral("pasted"));
            QTest::keyClick(live, Qt::Key_V, Qt::ControlModifier);
            QCoreApplication::processEvents();
            QCOMPARE(editor.toPlainText(), imgLine + QStringLiteral("\npasted"));

            editor.setPlainText(imgLine);
            live->setSourceCursor(0);
            QInputMethodEvent ime;
            ime.setCommitString(QStringLiteral("中文开头"));
            QApplication::sendEvent(live, &ime);
            QCoreApplication::processEvents();
            QCOMPARE(editor.toPlainText(), QStringLiteral("中文开头\n") + imgLine);
        }

        // 4. Focus loss clears image selection & hides floating toolbar; toolbar stays inside editor bounds;
        //    clicking image immediately collapses active "## Heading".
        {
            QWidget host;
            host.resize(760, 560);
            auto *layout = new QVBoxLayout(&host);
            layout->setContentsMargins(16, 16, 16, 16);
            auto *topInput = new QLineEdit(&host);
            topInput->setFixedHeight(36);
            layout->addWidget(topInput);
            auto *editor = new HeadingTextEdit(&host);
            editor->setModeControlsVisible(false);
            editor->setImageStore(&store);
            layout->addWidget(editor, 1);
            host.show();
            QCoreApplication::processEvents();

            auto *live = editor->findChild<MarkdownEdit *>();
            QVERIFY(live);
            const QString doc = QStringLiteral("## 活动标题\n") + imgLine;
            editor->setPlainText(doc);
            live->setFocus();
            live->setSourceCursor(4); // active inside "## 活动标题"
            QCoreApplication::processEvents();
            QCOMPARE(live->document()->firstBlock().text(), QStringLiteral("## 活动标题"));

            const int imgPos = doc.indexOf(imgLine);
            const QRectF imgRect = live->imageRectInViewport(imgPos);
            QVERIFY(imgRect.isValid());
            QTest::mouseClick(live->viewport(), Qt::LeftButton, Qt::NoModifier, imgRect.center().toPoint());
            QCoreApplication::processEvents();
            QVERIFY(live->hasSelectedImage());
            // Active heading must collapse immediately on clicking the image.
            QCOMPARE(live->document()->firstBlock().text(), QStringLiteral("活动标题"));

            auto *imgBar = host.findChild<ImageActionToolbar *>(QStringLiteral("imageActionToolbar"));
            QVERIFY(imgBar && imgBar->isVisible());
            const QPoint editorTopLeftInHost = live->viewport()->mapTo(&host, QPoint(0, 0));
            QVERIFY2(imgBar->geometry().top() >= editorTopLeftInHost.y(),
                     qPrintable(QStringLiteral("Image toolbar spilled above editor: barTop=%1 editorTop=%2")
                                    .arg(imgBar->geometry().top()).arg(editorTopLeftInHost.y())));

            // Moving focus to topInput must hide imageToolbar and keep it hidden after refreshTimer fires.
            topInput->setFocus();
            QCoreApplication::processEvents();
            QTest::qWait(20);
            QCoreApplication::processEvents();
            QVERIFY(!imgBar->isVisible());
            QVERIFY(!live->hasSelectedImage());
        }

        // 5. Wide panoramic image corner resize never inverts on small vertical jitter, and Escape mid-resize restores.
        {
            QImage wideImg(1200, 180, QImage::Format_ARGB32);
            wideImg.fill(QColor(QStringLiteral("#2a6f97")));
            const QString wideId = store.stageImage(wideImg, &err);
            QVERIFY(!wideId.isEmpty());

            HeadingTextEdit editor;
            editor.setImageStore(&store);
            editor.resize(760, 480);
            editor.show();
            auto *live = editor.findChild<MarkdownEdit *>();
            QVERIFY(live);
            const QString wideDoc = QStringLiteral("![宽图](record-image:%1){width=300 align=left}\n说明文字").arg(wideId);
            editor.setPlainText(wideDoc);
            live->setFocus();
            QCoreApplication::processEvents();

            const QRectF initialRect = live->imageRectInViewport(0);
            QVERIFY(initialRect.isValid());
            QTest::mouseClick(live->viewport(), Qt::LeftButton, Qt::NoModifier, initialRect.center().toPoint());
            QCoreApplication::processEvents();

            // Clicking a resize handle without dragging must NOT dirty source or rewrite width=0.
            const QPoint br = initialRect.bottomRight().toPoint();
            QTest::mousePress(live->viewport(), Qt::LeftButton, Qt::NoModifier, br);
            QTest::mouseRelease(live->viewport(), Qt::LeftButton, Qt::NoModifier, br);
            QCoreApplication::processEvents();
            QCOMPARE(editor.toPlainText(), wideDoc);

            const QPoint dragOutWithUpDrift(br.x() + 80, br.y() - 18);
            QTest::mousePress(live->viewport(), Qt::LeftButton, Qt::NoModifier, br);
            QTest::mouseMove(live->viewport(), dragOutWithUpDrift);
            QCoreApplication::processEvents();
            const QRectF resizedRect = live->imageRectInViewport(0);
            QVERIFY2(resizedRect.width() > initialRect.width() + 40,
                     qPrintable(QStringLiteral("Panoramic corner drag inverted/shrank: initial=%1 resized=%2")
                                    .arg(initialRect.width()).arg(resizedRect.width())));

            // Escape mid-resize must cancel and visually restore original width without editing source.
            QTest::keyClick(live, Qt::Key_Escape);
            QCoreApplication::processEvents();
            const QRectF restoredRect = live->imageRectInViewport(0);
            QVERIFY(qAbs(restoredRect.width() - initialRect.width()) < 2.0);
            QCOMPARE(editor.toPlainText(), wideDoc);

            for (const bool top : {false, true}) {
                QVERIFY(live->selectImageAtSource(0));
                const auto rect = live->imageRectInViewport(0);
                const QPoint edge(qRound(rect.center().x()), qRound(top ? rect.top() : rect.bottom()));
                const QPoint end = edge + QPoint(0, top ? -10 : 10);
                QTest::mousePress(live->viewport(), Qt::LeftButton, Qt::NoModifier, edge);
                QTest::mouseMove(live->viewport(), end);
                QTest::mouseRelease(live->viewport(), Qt::LeftButton, Qt::NoModifier, end);
                QVERIFY(live->imageRectInViewport(0).width() > initialRect.width());
                QTest::keyClick(live, Qt::Key_Z, Qt::ControlModifier);
                QCOMPARE(editor.toPlainText(), wideDoc);
            }
        }

        // 6. Comprehensive image <-> text interaction regressions (selections, boundaries, Ctrl+Backspace/Delete,
        //    inline Markdown paste protection, keyboard selection copy/toolbar, arrow navigation, heading reset).
        {
            HeadingTextEdit editor;
            editor.setImageStore(&store);
            editor.setTextPointSize(12);
            editor.resize(740, 560);
            editor.show();
            auto *live = editor.findChild<MarkdownEdit *>();
            QVERIFY(live);
            live->setFocus();
            const QString imgToken = QStringLiteral("![测试图](record-image:%1){width=200}").arg(imgId);

            // 6a. Deleting/replacing/cutting selections across image boundaries never glues text onto the image line.
            {
                const QString doc = QStringLiteral("第一段\n%1\n第二段").arg(imgToken);
                editor.setPlainText(doc);
                const int imgPos = doc.indexOf(imgToken);
                // Select "段\n" before image and delete -> must keep newline before image & leave caret after "第一".
                live->setSourceCursor(imgPos, 2);
                QTest::keyClick(live, Qt::Key_Backspace);
                QCoreApplication::processEvents();
                QCOMPARE(editor.toPlainText(), QStringLiteral("第一\n%1\n第二段").arg(imgToken));
                QInputMethodEvent imeCommit;
                imeCommit.setCommitString(QStringLiteral("改"));
                QApplication::sendEvent(live, &imeCommit);
                QCoreApplication::processEvents();
                QCOMPARE(editor.toPlainText(), QStringLiteral("第一改\n%1\n第二段").arg(imgToken));

                // Select "\n第" after image and Cut -> must keep newline after image.
                editor.setPlainText(doc);
                const int imgEnd = doc.indexOf(imgToken) + int(imgToken.size());
                live->setSourceCursor(imgEnd + 2, imgEnd);
                QTest::keyClick(live, Qt::Key_X, Qt::ControlModifier);
                QCoreApplication::processEvents();
                QCOMPARE(editor.toPlainText(), QStringLiteral("第一段\n%1\n二段").arg(imgToken));

                // Select "\n" between two adjacent images and Backspace -> must keep both on separate lines.
                const QString twoImgs = imgToken + QLatin1Char('\n') + imgToken;
                editor.setPlainText(twoImgs);
                live->setSourceCursor(int(imgToken.size()) + 1, int(imgToken.size()));
                QTest::keyClick(live, Qt::Key_Backspace);
                QCoreApplication::processEvents();
                QCOMPARE(editor.toPlainText(), twoImgs);
            }

            // 6b. Backspace/Delete and Ctrl+Backspace/Delete at boundaries & blank lines adjacent to images.
            {
                const QString doc = QStringLiteral("第一段\n%1\n第二段").arg(imgToken);
                editor.setPlainText(doc);
                const int imgPos = doc.indexOf(imgToken);
                const int imgEnd = imgPos + int(imgToken.size());
                // Backspace right at b.start (left of image) must NOT glue "第一段" onto the image line.
                live->setSourceCursor(imgPos);
                QTest::keyClick(live, Qt::Key_Backspace);
                QCoreApplication::processEvents();
                QCOMPARE(editor.toPlainText(), doc);
                // Delete right at imgEnd (right of image) must NOT glue "第二段" onto the image line.
                live->setSourceCursor(imgEnd);
                QTest::keyClick(live, Qt::Key_Delete);
                QCoreApplication::processEvents();
                QCOMPARE(editor.toPlainText(), doc);

                // Blank line immediately after image: Backspace removes the blank line cleanly without selecting/deleting image.
                editor.setPlainText(QStringLiteral("%1\n\n第二段").arg(imgToken));
                live->setSourceCursor(int(imgToken.size()) + 1);
                QTest::keyClick(live, Qt::Key_Backspace);
                QCoreApplication::processEvents();
                QCOMPARE(editor.toPlainText(), QStringLiteral("%1\n第二段").arg(imgToken));
                QVERIFY(!live->hasSelectedImage());

                // Blank line immediately before image: Delete removes the blank line cleanly without selecting/deleting image.
                editor.setPlainText(QStringLiteral("第一段\n\n%1").arg(imgToken));
                live->setSourceCursor(4);
                QTest::keyClick(live, Qt::Key_Delete);
                QCoreApplication::processEvents();
                QCOMPARE(editor.toPlainText(), QStringLiteral("第一段\n%1").arg(imgToken));
                QVERIFY(!live->hasSelectedImage());

                // Ctrl+Backspace across blank line / spaces after image must NEVER chip off the image token.
                editor.setPlainText(QStringLiteral("%1\n\nhello").arg(imgToken));
                live->setSourceCursor(int(imgToken.size()) + 2);
                QTest::keyClick(live, Qt::Key_Backspace, Qt::ControlModifier);
                QCoreApplication::processEvents();
                QCOMPARE(editor.toPlainText(), QStringLiteral("%1\nhello").arg(imgToken));

                editor.setPlainText(QStringLiteral("%1\n   ").arg(imgToken));
                live->setSourceCursor(editor.toPlainText().size());
                QTest::keyClick(live, Qt::Key_Backspace, Qt::ControlModifier);
                QCoreApplication::processEvents();
                QCOMPARE(editor.toPlainText(), QStringLiteral("%1\n").arg(imgToken));

                // Ctrl+Delete across trailing spaces before image must NEVER chip off "![".
                editor.setPlainText(QStringLiteral("first   \n%1").arg(imgToken));
                live->setSourceCursor(5);
                QTest::keyClick(live, Qt::Key_Delete, Qt::ControlModifier);
                QCoreApplication::processEvents();
                QCOMPARE(editor.toPlainText(), QStringLiteral("first\n%1").arg(imgToken));
            }

            // 6c. Pasting an image inside inline Markdown (**bold**, `code`, [link](url)) or list/quote never rips delimiters.
            {
                QApplication::clipboard()->setImage(sampleImg);
                const QStringList cases = {
                    QStringLiteral("前 **加粗文字** 后"),
                    QStringLiteral("前 `行内代码` 后"),
                    QStringLiteral("前 [链接文字](https://example.com) 后"),
                    QStringLiteral("- 列表条目内容"),
                    QStringLiteral("> 引用说明内容"),
                };
                const QStringList anchors = {
                    QStringLiteral("粗文"),
                    QStringLiteral("内代"),
                    QStringLiteral("接文"),
                    QStringLiteral("条"),
                    QStringLiteral("说"),
                };
                for (int i = 0; i < cases.size(); ++i) {
                    editor.setPlainText(cases[i]);
                    live->setSourceCursor(cases[i].indexOf(anchors[i]));
                    QTest::keyClick(live, Qt::Key_V, Qt::ControlModifier);
                    QCoreApplication::processEvents();
                    const QString result = editor.toPlainText();
                    const QString expectedToken = (i == 0) ? QStringLiteral("**加粗文字**")
                        : (i == 1) ? QStringLiteral("`行内代码`")
                        : (i == 2) ? QStringLiteral("[链接文字](https://example.com)")
                        : cases[i];
                    QVERIFY2(result.contains(expectedToken),
                             qPrintable(QStringLiteral("Inline/block syntax ripped for case %1:\n%2").arg(i).arg(result)));
                    QCOMPARE(MarkdownText::imageTokens(result).size(), 1);
                }
            }

            // 6d. Keyboard selection of a single image copies image MIME, and image-only selection hides TextColorToolbar.
            {
                const QString doc = QStringLiteral("上段\n%1\n下段").arg(imgToken);
                editor.setPlainText(doc);
                const int imgPos = doc.indexOf(imgToken);
                live->setSourceCursor(imgPos + int(imgToken.size()), imgPos);
                QCoreApplication::processEvents();
                auto *colorBar = editor.window()->findChild<TextColorToolbar *>(QStringLiteral("textColorToolbar"));
                QVERIFY(!colorBar || !colorBar->isVisible());
                QTest::keyClick(live, Qt::Key_C, Qt::ControlModifier);
                QCoreApplication::processEvents();
                const auto *mime = QApplication::clipboard()->mimeData();
                QVERIFY(mime && mime->hasImage());
                QVERIFY(mime->hasFormat(QStringLiteral("application/x-orchestrate-record-image-md")));

                // 6e. 4-way arrow keys from a selected image move cleanly to above/below/before/after.
                QVERIFY(live->selectImageAtSource(imgPos));
                QTest::keyClick(live, Qt::Key_Up);
                QCoreApplication::processEvents();
                QVERIFY(!live->hasSelectedImage());
                QCOMPARE(live->sourcePosition(live->textCursor().position()), 2); // end of "上段"

                QVERIFY(live->selectImageAtSource(imgPos));
                QTest::keyClick(live, Qt::Key_Down);
                QCoreApplication::processEvents();
                QVERIFY(!live->hasSelectedImage());
                QCOMPARE(live->sourcePosition(live->textCursor().position()), doc.indexOf(QStringLiteral("下段")));
            }

            // 6f. Deleting a heading above an empty line must not leak bold/enlarged block char format.
            {
                editor.setPlainText(QStringLiteral("## 大标题\n"));
                live->setSourceCursor(6, 0);
                QTest::keyClick(live, Qt::Key_Backspace);
                QCoreApplication::processEvents();
                QCOMPARE(editor.toPlainText(), QStringLiteral("\n"));
                const QTextCharFormat bcf = live->document()->firstBlock().charFormat();
                QVERIFY(bcf.fontWeight() < QFont::Bold);
                QVERIFY(qAbs(bcf.fontPointSize() - live->font().pointSizeF()) < 0.5 || bcf.fontPointSize() <= 0);
            }
        }

        // 7. Excel-style clipboard (text + fallback bitmap) pastes text, while URL + image pastes image.
        {
            HeadingTextEdit editor;
            editor.setImageStore(&store);
            editor.resize(640, 420);
            editor.show();
            auto *live = editor.findChild<MarkdownEdit *>();
            QVERIFY(live);
            live->setFocus();

            auto *excelMime = new QMimeData;
            excelMime->setText(QStringLiteral("列A\t列B\n100\t200"));
            excelMime->setImageData(sampleImg);
            QApplication::clipboard()->setMimeData(excelMime);
            QTest::keyClick(live, Qt::Key_V, Qt::ControlModifier);
            QCoreApplication::processEvents();
            QCOMPARE(editor.toPlainText(), QStringLiteral("列A\t列B\n100\t200"));

            editor.setPlainText(QString());
            auto *browserImgMime = new QMimeData;
            browserImgMime->setText(QStringLiteral("https://example.com/photo.png"));
            browserImgMime->setImageData(sampleImg);
            QApplication::clipboard()->setMimeData(browserImgMime);
            QTest::keyClick(live, Qt::Key_V, Qt::ControlModifier);
            QCoreApplication::processEvents();
            QVERIFY(editor.toPlainText().contains(QStringLiteral("record-image:")));
        }
    }
};
QTEST_MAIN(MarkdownEditTest)
#include "test_markdown_edit.moc"
