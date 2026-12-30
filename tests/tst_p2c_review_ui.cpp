#include "ai/ai_client.h"
#include "app/candidate_review_dialog.h"
#include "app/generation_controller.h"
#include "app/main_window.h"
#include "app/p2g_context.h"
#include "app/p2g_workbench.h"
#include "app/review_diff_model.h"
#include "app/review_diff_widget.h"
#include "blueprint/blueprint_document.h"
#include "generation/generation_service.h"
#include "generation/project_scaffolder.h"
#include "generation/review_store.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QGraphicsItem>
#include <QGraphicsView>
#include <QImage>
#include <QItemSelection>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLockFile>
#include <QMessageBox>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QTranslator>
#include <QtTest>

#include <functional>

namespace {

QByteArray readBytes(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return file.readAll();
}

bool writeBytes(const QString &path, const QByteArray &bytes)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        return false;
    }
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

bool waitForCondition(const std::function<bool()> &predicate, int timeoutMs = 20000)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (!predicate() && elapsed.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
    return predicate();
}

void clickTwiceAtSamePosition(QPushButton *action, QPushButton *cancel)
{
    // A second click lands at the original screen position, even if the first
    // click has just changed the set of visible regeneration controls.
    QCoreApplication::processEvents();
    QVERIFY(action && action->isVisible() && action->isEnabled());
    QVERIFY(cancel && !cancel->isVisible());
    QSignalSpy cancelled(cancel, &QPushButton::clicked);
    auto *window = action->window();
    const QRect hitArea(action->mapToGlobal(QPoint()), action->size());
    const QPoint position = hitArea.center();
    QTest::mouseClick(action, Qt::LeftButton);
    QTRY_VERIFY(cancel->isVisible() && cancel->isEnabled());
    QCoreApplication::processEvents();
    QVERIFY(!hitArea.intersects(QRect(cancel->mapToGlobal(QPoint()), cancel->size())));
    if (auto *target = window->childAt(window->mapFromGlobal(position)))
        QTest::mouseClick(target, Qt::LeftButton, Qt::NoModifier, target->mapFromGlobal(position));
    QCOMPARE(cancelled.size(), 0);
}

void answerNextMessageBox(QMessageBox::StandardButton button)
{
    QTimer::singleShot(0, [button] {
        if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
            if (auto *btn = box->button(button)) {
                btn->click();
            }
        }
    });
}

BlueprintDocument makeSchema1Blueprint()
{
    BlueprintDocument doc;
    doc.projectId = QStringLiteral("p2c-review-project");
    doc.projectName = QStringLiteral("P2C Review");
    doc.target = QStringLiteral("qt6-widgets-cpp17-cmake");
    doc.nodes = {
        {QStringLiteral("start"), NodeType::Start, QStringLiteral("Start"), QStringLiteral("Entry point")},
        {QStringLiteral("logic"), NodeType::LogicModule, QStringLiteral("Logic"), QStringLiteral("Compute validated output")},
        {QStringLiteral("end"), NodeType::End, QStringLiteral("End"), QStringLiteral("Finish")},
    };
    doc.edges = {
        {QStringLiteral("e1"), QStringLiteral("start"), QStringLiteral("logic"), {}},
        {QStringLiteral("e2"), QStringLiteral("logic"), QStringLiteral("end"), {}},
    };
    return doc;
}

const QString kWorkerPath = QStringLiteral("src/modules/logic/implementation/worker.cpp");
const QString kTestPath = QStringLiteral("tests/logic/worker.cpp");

GenerationResult makeV1Candidate()
{
    return {
        QStringLiteral("logic"),
        QStringLiteral("Initial candidate v1"),
        {
            {kWorkerPath, {}, QStringLiteral(
                "// v1 worker\n"
                "int compute(int x) {\n"
                "    int raw = x + 1;\n"
                "    return raw;\n"
                "}\n")},
            {kTestPath, {}, QStringLiteral(
                "// v1 test\n"
                "int main() {\n"
                "    return 0;\n"
                "}\n")},
        },
    };
}

GenerationResult makeV2Candidate()
{
    return {
        QStringLiteral("logic"),
        QStringLiteral("Regenerated candidate v2"),
        {
            {kWorkerPath, {}, QStringLiteral(
                "// v2 worker\n"
                "int compute(int x) {\n"
                "    if (x < 0) return 0;\n"
                "    int checked = x * 2;\n"
                "    return checked;\n"
                "}\n")},
            {kTestPath, {}, QStringLiteral(
                "// v2 test\n"
                "int main() {\n"
                "    return compute(2) == 4 ? 0 : 1;\n"
                "}\n")},
        },
    };
}

QString manifestFileState(const QString &workspace, const QString &generationId, const QString &relativePath)
{
    const QJsonObject root = QJsonDocument::fromJson(
        readBytes(workspace + QStringLiteral("/generation-manifest.json"))).object();
    return root.value(QStringLiteral("batches")).toObject()
        .value(generationId).toObject()
        .value(QStringLiteral("files")).toObject()
        .value(relativePath).toObject()
        .value(QStringLiteral("state")).toString();
}

// Keep the active candidate real and build the archived prefix in one metadata
// write. These checks only read the current files, not the old candidate trees.
std::optional<ReviewSession> longReview(const QTemporaryDir &dir, int count, bool submitted = false)
{
    const auto candidate = makeV1Candidate();
    if (!dir.isValid() || !ProjectScaffolder::create(makeSchema1Blueprint(), dir.path())
        || !GenerationService::persistCandidate(dir.path(), "current", candidate, "test", "prompt"))
        return std::nullopt;
    auto session = ReviewStore::openInitial(dir.path(), "current", candidate, "identity");
    if (!session || (submitted && !ReviewStore::submit(dir.path(), *session))) return std::nullopt;
    const auto path = dir.filePath("reviews/logic.json");
    auto metadata = QJsonDocument::fromJson(readBytes(path)).object();
    auto lineage = metadata.value("lineages").toArray().first().toObject();
    auto current = lineage.value("versions").toArray().first().toObject();
    QJsonArray versions;
    for (int i = 1; i < count; ++i) {
        auto old = current;
        old["generationId"] = QStringLiteral("archived_%1").arg(i);
        old["submissionId"] = QStringLiteral("submission_%1").arg(i);
        versions.append(old);
        current["parentGenerationId"] = old.value("generationId");
    }
    versions.append(current);
    lineage["versions"] = versions;
    metadata["lineages"] = QJsonArray{lineage};
    if (!writeBytes(path, QJsonDocument(metadata).toJson())) return std::nullopt;
    return ReviewStore::loadLatest(dir.path(), "logic");
}

QString collectDiffColumnText(QTableWidget *table, int column)
{
    QStringList lines;
    for (int r = 0; r < table->rowCount(); ++r) {
        auto *item = table->item(r, column);
        if (item && !item->text().isEmpty()) {
            lines.append(item->text());
        }
    }
    return lines.join(QLatin1Char('\n'));
}

class DeferredFakeClient final : public IAiClient
{
public:
    using IAiClient::IAiClient;
    AiRequest lastRequest;
    int generateCallCount = 0;

    void generate(const AiRequest &request) override
    {
        lastRequest = request;
        ++generateCallCount;
    }

    void emitJsonResponse(const QJsonObject &obj)
    {
        emit responseReady(lastRequest.requestId,
                           QJsonDocument(obj).toJson(QJsonDocument::Compact));
    }
};


QString v2FixturePath(const QString &relative)
{
    return QDir(QStringLiteral(V2_GENERATION_FIXTURE_DIR)).filePath(relative);
}

void v2SelectSourceIndex(MainWindow &window, int sourceIndex)
{
    auto *view = window.findChild<QGraphicsView *>(QStringLiteral("v2GraphicsView"));
    QVERIFY(view != nullptr);
    view->scene()->clearSelection();
    for (QGraphicsItem *item : view->scene()->items()) {
        if (item->data(0).isValid() && item->data(0).toInt() == sourceIndex) {
            item->setSelected(true);
        }
    }
    QCoreApplication::processEvents();
}

} // namespace

class P2cReviewUiTest final : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_settingsDir;

private slots:
    void initTestCase()
    {
        QVERIFY(m_settingsDir.isValid());
        QCoreApplication::setOrganizationName(QStringLiteral("BlueprintP2cReviewUiTests"));
        QCoreApplication::setApplicationName(QStringLiteral("P2cReviewUi"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settingsDir.path());
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    }

    void init()
    {
        QSettings().clear();
    }

    // 1. Bounded diff algorithm + insert/delete alignment + filler blank line numbers + Unicode + fallback
    void diffBoundedInsertDeleteAndLineNumbers()
    {
        const QString left = QStringLiteral(
            "line1\n"
            "deletedA\n"
            "line3\n"
            "old4\n"
            "line5\n");
        const QString right = QStringLiteral(
            "line1\n"
            "line3\n"
            "new4\n"
            "line5\n"
            "addedA\n"
            "addedB\n");

        const ReviewDiffResult diff = computeReviewDiff(left, right);
        QVERIFY(!diff.boundedFallback);
        QCOMPARE(diff.rows.size(), 7);

        // Verify exact alignment & filler rows
        QCOMPARE(diff.rows[0].kind, ReviewDiffRowKind::Context);
        QCOMPARE(diff.rows[0].leftLine, std::optional<int>(1));
        QCOMPARE(diff.rows[0].rightLine, std::optional<int>(1));

        QCOMPARE(diff.rows[1].kind, ReviewDiffRowKind::Removed);
        QCOMPARE(diff.rows[1].leftLine, std::optional<int>(2));
        QVERIFY(!diff.rows[1].rightLine.has_value());
        QVERIFY(diff.rows[1].rightText.isEmpty());

        QCOMPARE(diff.rows[2].kind, ReviewDiffRowKind::Context);
        QCOMPARE(diff.rows[2].leftLine, std::optional<int>(3));
        QCOMPARE(diff.rows[2].rightLine, std::optional<int>(2));

        QCOMPARE(diff.rows[3].kind, ReviewDiffRowKind::Modified);
        QCOMPARE(diff.rows[3].leftLine, std::optional<int>(4));
        QCOMPARE(diff.rows[3].rightLine, std::optional<int>(3));
        QCOMPARE(diff.rows[3].rightText, QStringLiteral("new4"));

        QCOMPARE(diff.rows[4].kind, ReviewDiffRowKind::Context);
        QCOMPARE(diff.rows[4].leftLine, std::optional<int>(5));
        QCOMPARE(diff.rows[4].rightLine, std::optional<int>(4));

        QCOMPARE(diff.rows[5].kind, ReviewDiffRowKind::Added);
        QVERIFY(!diff.rows[5].leftLine.has_value());
        QCOMPARE(diff.rows[5].rightLine, std::optional<int>(5));
        QCOMPARE(diff.rows[5].rightText, QStringLiteral("addedA"));

        QCOMPARE(diff.rows[6].kind, ReviewDiffRowKind::Added);
        QVERIFY(!diff.rows[6].leftLine.has_value());
        QCOMPARE(diff.rows[6].rightLine, std::optional<int>(6));
        QCOMPARE(diff.rows[6].rightText, QStringLiteral("addedB"));

        // Verify ReviewDiffWidget renders blank line numbers on filler rows and exact 1-based candidate lines
        ReviewDiffWidget widget;
        widget.setDiff(left, right);
        auto *table = widget.findChild<QTableWidget *>(QStringLiteral("reviewDiffTable"));
        auto *notice = widget.findChild<QLabel *>(QStringLiteral("reviewDiffNotice"));
        QVERIFY(table && notice);
        QVERIFY(!notice->isVisible());
        QCOMPARE(table->rowCount(), 7);
        QCOMPARE(widget.candidateLineCount(), 6);
        QCOMPARE(table->item(1, 0)->text(), QStringLiteral("2"));
        QCOMPARE(table->item(1, 2)->text(), QString()); // right filler is blank
        QCOMPARE(table->item(5, 0)->text(), QString()); // left filler is blank
        QCOMPARE(table->item(5, 2)->text(), QStringLiteral("5"));
        QCOMPARE(table->item(6, 2)->text(), QStringLiteral("6"));

        // Verify Unicode U+00A0 (NBSP) and U+2028 (Line Separator) preservation
        const QString nbspLine = QStringLiteral("const char *a = \"x") + QChar(0x00A0) + QStringLiteral("y\";");
        const QString lsLine = QStringLiteral("const char *b = \"p") + QChar(0x2028) + QStringLiteral("q\";");
        const QString leftUni = QStringLiteral("const char *a = \"x y\";\n") + lsLine + QLatin1Char('\n');
        const QString rightUni = nbspLine + QLatin1Char('\n') + lsLine + QLatin1Char('\n');

        const QStringList splitUni = splitReviewLines(rightUni);
        QCOMPARE(splitUni.size(), 2);
        QCOMPARE(splitUni[0], nbspLine);
        QCOMPARE(splitUni[1], lsLine);

        const ReviewDiffResult uniDiff = computeReviewDiff(leftUni, rightUni);
        QCOMPARE(uniDiff.rows.size(), 2);
        QCOMPARE(uniDiff.rows[0].kind, ReviewDiffRowKind::Modified);
        QCOMPARE(uniDiff.rows[0].rightText, nbspLine);
        QCOMPARE(uniDiff.rows[1].kind, ReviewDiffRowKind::Context);
        QCOMPARE(uniDiff.rows[1].rightText, lsLine);

        widget.setDiff(leftUni, rightUni);
        QCOMPARE(widget.candidateLineCount(), 2);
        QCOMPARE(table->item(0, 3)->text(), nbspLine);
        QCOMPARE(table->item(1, 3)->text(), lsLine);

        // Verify bounded fallback triggers cleanly on large diff while preserving exact 1-based line numbers
        QStringList bigLeftLines, bigRightLines;
        bigLeftLines << QStringLiteral("header");
        bigRightLines << QStringLiteral("header");
        for (int i = 0; i < 600; ++i) {
            bigLeftLines << QStringLiteral("left_%1").arg(i);
        }
        for (int i = 0; i < 620; ++i) {
            bigRightLines << QStringLiteral("right_%1").arg(i);
        }
        bigLeftLines << QStringLiteral("footer");
        bigRightLines << QStringLiteral("footer");

        const QString bigLeft = bigLeftLines.join(QLatin1Char('\n')) + QLatin1Char('\n');
        const QString bigRight = bigRightLines.join(QLatin1Char('\n')) + QLatin1Char('\n');

        const ReviewDiffResult bounded = computeReviewDiff(bigLeft, bigRight, /*maxEditDistance=*/16);
        QVERIFY(bounded.boundedFallback);
        int expectedLeft = 1;
        int expectedRight = 1;
        for (const ReviewDiffRow &row : bounded.rows) {
            if (row.leftLine.has_value()) {
                QCOMPARE(*row.leftLine, expectedLeft);
                QCOMPARE(row.leftText, bigLeftLines[expectedLeft - 1]);
                ++expectedLeft;
            }
            if (row.rightLine.has_value()) {
                QCOMPARE(*row.rightLine, expectedRight);
                QCOMPARE(row.rightText, bigRightLines[expectedRight - 1]);
                ++expectedRight;
            }
        }
        QCOMPARE(expectedLeft - 1, bigLeftLines.size());
        QCOMPARE(expectedRight - 1, bigRightLines.size());

        widget.show();
        widget.setDiff(bigLeft, bigRight);
        QVERIFY(widget.diffResult().boundedFallback);
        QVERIFY(notice->isVisible());
        QCOMPARE(widget.candidateLineCount(), bigRightLines.size());
    }

    // 2. Single-line, multi-line spanning fillers, filler-only selection, programmatic selection, counts preservation
    void diffSingleAndMultiLineSelection()
    {
        const QString left = QStringLiteral("a\nremoved1\nremoved2\nb\nc\n");
        const QString right = QStringLiteral("a\nb\ninserted1\nc\n");

        ReviewDiffWidget widget;
        widget.resize(800, 400);
        widget.show();
        widget.setDiff(left, right);

        auto *table = widget.findChild<QTableWidget *>(QStringLiteral("reviewDiffTable"));
        QVERIFY(table != nullptr);
        // Expected rows:
        // 0: Context L1/R1 (a)
        // 1: Removed L2/null (removed1)
        // 2: Removed L3/null (removed2)
        // 3: Context L4/R2 (b)
        // 4: Added   null/R3 (inserted1)
        // 5: Context L5/R4 (c)
        QCOMPARE(widget.rowCount(), 6);
        QCOMPARE(widget.candidateLineCount(), 4);

        QSignalSpy spy(&widget, &ReviewDiffWidget::selectedCandidateLinesChanged);
        auto *selModel = table->selectionModel();
        auto *model = table->model();

        // Single candidate row (row 3 -> rightLine 2)
        selModel->select(QItemSelection(model->index(3, 0), model->index(3, 3)),
                         QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        QCOMPARE(widget.selectedCandidateLines(), std::make_pair(2, 2));
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.last().at(0).toInt(), 2);
        QCOMPARE(spy.last().at(1).toInt(), 2);

        // Multi-row selection spanning filler rows (rows 0..4 -> rightLines 1..3)
        selModel->select(QItemSelection(model->index(0, 0), model->index(4, 3)),
                         QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        QCOMPARE(widget.selectedCandidateLines(), std::make_pair(1, 3));
        QCOMPARE(spy.count(), 2);
        QCOMPARE(spy.last().at(0).toInt(), 1);
        QCOMPARE(spy.last().at(1).toInt(), 3);

        // Filler-only selection (rows 1..2 -> no candidate lines -> {0, 0})
        selModel->select(QItemSelection(model->index(1, 0), model->index(2, 3)),
                         QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        QCOMPARE(widget.selectedCandidateLines(), std::make_pair(0, 0));
        QCOMPARE(spy.count(), 3);
        QCOMPARE(spy.last().at(0).toInt(), 0);
        QCOMPARE(spy.last().at(1).toInt(), 0);

        // Programmatic selectCandidateLines(2, 4)
        widget.selectCandidateLines(2, 4);
        QCOMPARE(widget.selectedCandidateLines(), std::make_pair(2, 4));

        // setLineCommentCounts must preserve selection and update gutter markers
        widget.setLineCommentCounts({{2, 1}, {3, 2}});
        QCOMPARE(widget.selectedCandidateLines(), std::make_pair(2, 4));
        QCOMPARE(table->item(3, 2)->text(), QStringLiteral("2 [1]"));
        QCOMPARE(table->item(4, 2)->text(), QStringLiteral("3 [2]"));
    }

    void diffCandidateOnlyAndLongLines()
    {
        ReviewDiffWidget widget;
        widget.resize(600, 300);
        widget.show();
        auto *table = widget.findChild<QTableWidget *>("reviewDiffTable");
        auto *scroll = widget.findChild<QScrollBar *>("reviewDiffCodeScrollBar");
        QVERIFY(table && scroll);
        const QString code = QStringLiteral("<b>") + QString(400, QLatin1Char('x')) + QStringLiteral("</b>");
        widget.setDiff({}, QStringLiteral("first\n") + code + QStringLiteral("\nlast\n"));
        QCOMPARE(table->columnCount(), 4);
        QVERIFY(table->isColumnHidden(0) && table->isColumnHidden(1));
        QVERIFY(!table->isColumnHidden(2) && !table->isColumnHidden(3));
        QCOMPARE(table->item(1, 3)->text(), code);
        QTRY_VERIFY(scroll->isVisible());
        QTRY_VERIFY(table->columnWidth(3) > table->viewport()->width() / 2);
        const int wideRange = scroll->maximum();
        widget.resize(380, 300);
        QTRY_VERIFY(scroll->maximum() > wideRange);
        QVERIFY(scroll->maximum() + table->columnWidth(3) >= table->fontMetrics().horizontalAdvance(code));
        widget.selectCandidateLines(1, 1);
        QTest::keyClick(table, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(widget.selectedCandidateLines(), std::make_pair(1, 2));
        widget.setLineCommentCounts({{2, 3}});
        const int gutter = table->columnViewportPosition(2);
        QVERIFY(scroll->focusPolicy() & Qt::TabFocus);
        QTest::keyClick(scroll, Qt::Key_End);
        QCOMPARE(scroll->value(), scroll->maximum());
        QCOMPARE(table->columnViewportPosition(2), gutter);
        QCOMPARE(table->item(1, 2)->text(), QStringLiteral("2 [3]"));
        QCOMPARE(widget.selectedCandidateLines(), std::make_pair(1, 2));
        QTest::keyClick(table, Qt::Key_Down);
        QCOMPARE(scroll->value(), scroll->maximum());
        widget.setHighlightedCandidateRange(2, 2);
        QCOMPARE(scroll->value(), 0);
        QCOMPARE(widget.selectedCandidateLines(), std::make_pair(2, 2));

        // A long baseline must remain readable without pushing the candidate off screen.
        widget.setDiff(code, QStringLiteral("short"));
        QVERIFY(!table->isColumnHidden(0) && !table->isColumnHidden(1));
        QCOMPARE(scroll->value(), 0);
        QTRY_VERIFY(qAbs(table->columnWidth(1) - table->columnWidth(3)) <= 1);
        QTRY_VERIFY(scroll->maximum() + table->columnWidth(1) >= table->fontMetrics().horizontalAdvance(code));
        const auto cellImage = [table](int column) {
            const QRect rect = table->visualItemRect(table->item(0, column));
            return table->viewport()->grab(rect).toImage();
        };
        const auto shortText = cellImage(3);
        QVERIFY(!shortText.isNull());
        scroll->setValue(scroll->maximum());
        QCOMPARE(cellImage(3), shortText);
        // Remove only the final glyph at the same offset. A fontless offscreen
        // platform can draw identical fallback glyphs for different letters.
        const auto tail = cellImage(1);
        table->item(0, 1)->setText(code.chopped(1));
        QVERIFY(cellImage(1) != tail);
        table->item(0, 3)->setText(QStringLiteral("shor"));
        QVERIFY(cellImage(3) != shortText);
        widget.setDiff({}, QStringLiteral("short"));
        QTRY_VERIFY(!scroll->isVisible());
        QTRY_VERIFY(table->columnWidth(3) > table->viewport()->width() / 2);
        widget.setDiff(QStringLiteral("\n"), QStringLiteral("short"));
        QVERIFY(!table->isColumnHidden(0) && !table->isColumnHidden(1));
        QCOMPARE(table->item(0, 0)->text(), QStringLiteral("1"));
        widget.setDiff({}, {});
        QVERIFY(!table->isColumnHidden(0) && !table->isColumnHidden(1));
    }

    void invalidDiffSelectionDoesNotReuseACommentRange()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto doc = makeSchema1Blueprint();
        QVERIFY(ProjectScaffolder::create(doc, dir.path()));
        auto candidate = makeV1Candidate();
        candidate.files[0].content = QStringLiteral("one\ntwo\nthree\nfour\n");
        QVERIFY(writeBytes(dir.filePath("generated-project/" + kWorkerPath), "one\nremoved\ntwo\nthree\nfour\n"));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "current", candidate, "fake", "prompt"));
        auto session = ReviewStore::openInitial(dir.path(), "current", candidate, "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration integration;
        integration.session = *session;
        CandidateReviewDialog dialog(doc, dir.path(), std::move(integration));
        dialog.show();

        auto *diff = dialog.findChild<ReviewDiffWidget *>("reviewDiffView");
        auto *table = dialog.findChild<QTableWidget *>("reviewDiffTable");
        auto *input = dialog.findChild<QPlainTextEdit *>("commentTextEdit");
        auto *add = dialog.findChild<QPushButton *>("addCommentButton");
        auto *start = dialog.findChild<QSpinBox *>("commentStartLineSpin");
        auto *end = dialog.findChild<QSpinBox *>("commentEndLineSpin");
        auto *anchor = dialog.findChild<QLabel *>("reviewAnchorLabel");
        auto *refresh = dialog.findChild<QPushButton *>("refreshPreviewButton");
        QVERIFY(diff && table && input && add && start && end && anchor && refresh);
        QCOMPARE(table->rowCount(), 5);
        auto click = [&](int row, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
            table->scrollToItem(table->item(row, 1));
            QTest::mouseClick(table->viewport(), Qt::LeftButton, modifiers,
                              table->visualItemRect(table->item(row, 1)).center());
        };

        // A removal can also be the very first click, before a valid selection.
        click(1);
        QCOMPARE(diff->selectedCandidateLines(), std::make_pair(0, 0));
        QVERIFY(input->isReadOnly() && !add->isEnabled());
        click(4);
        QCOMPARE(start->value(), 4);
        click(1);
        QVERIFY(input->isReadOnly() && !add->isEnabled());
        QVERIFY(!anchor->text().contains("L4"));
        answerNextMessageBox(QMessageBox::Yes);
        refresh->click();
        QVERIFY(input->isReadOnly() && !add->isEnabled());
        QCOMPARE(start->value(), 0);
        QCOMPARE(end->value(), 0);
        QTest::keyClicks(input, "not on line four");
        QVERIFY(input->toPlainText().isEmpty());

        // A single stored range must not include unselected candidate lines.
        click(0);
        click(4, Qt::ControlModifier);
        QCOMPARE(table->selectionModel()->selectedRows().size(), 2);
        QCOMPARE(diff->selectedCandidateLines(), std::make_pair(0, 0));
        QVERIFY(input->isReadOnly() && !add->isEnabled());
        end->setValue(2);
        QCOMPARE(diff->selectedCandidateLines(), std::make_pair(2, 2));
        QVERIFY(!input->isReadOnly() && add->isEnabled());

        // The removed row between candidate lines 1 and 2 is not a gap.
        click(0);
        click(2, Qt::ControlModifier);
        QCOMPARE(diff->selectedCandidateLines(), std::make_pair(1, 2));
        QTest::keyClicks(input, "keep this range");
        click(1);
        QVERIFY(!input->isReadOnly() && add->isEnabled());
        add->click();
        QVERIFY(input->isReadOnly() && !add->isEnabled());
        QVERIFY(dialog.close());
        const auto saved = ReviewStore::loadLatest(dir.path(), "logic");
        QVERIFY(saved);
        QCOMPARE(saved->comments.size(), 1);
        QCOMPARE(saved->comments.first().anchor.firstLine, 1);
        QCOMPARE(saved->comments.first().anchor.lastLine, 2);
        QCOMPARE(saved->comments.first().text, QStringLiteral("keep this range"));
    }

    void workbenchReviewBlocksStaleFiles_data()
    {
        QTest::addColumn<bool>("changeAtCommit");
        QTest::newRow("changed-after-preview") << false;
        QTest::newRow("changed-after-final-check") << true;
    }

    void workbenchReviewBlocksStaleFiles()
    {
        QFETCH(bool, changeAtCommit);
        QTemporaryDir dir;
        const auto session = longReview(dir, 1);
        QVERIFY(session);
        const QString path = dir.filePath("generated-project/" + kWorkerPath);
        const QByteArray external = "// handwritten outside the review\n";
        const QString draft = "// approved local edit\n";
        int snapshots = 0;
        CandidateReviewDialog::ReviewIntegration integration;
        integration.session = *session;
        integration.allowComments = false;
        integration.beforeApply = [&](QString *) {
            ++snapshots;
            return !changeAtCommit || snapshots > 1 || writeBytes(path, external);
        };

        auto *canvas = new QGraphicsView;
        auto *scene = new QGraphicsScene(canvas);
        canvas->setScene(scene);
        auto *node = scene->addRect(0, 0, 40, 20);
        node->setFlag(QGraphicsItem::ItemIsSelectable);
        node->setSelected(true);
        auto *chat = new QPlainTextEdit("Keep this request");
        P2GWorkbench host(canvas, chat, new QWidget);
        QPointer<CandidateReviewDialog> review = new CandidateReviewDialog(
            makeSchema1Blueprint(), dir.path(), std::move(integration), &host);
        review->setAttribute(Qt::WA_DeleteOnClose);
        review->prepareForWorkbench();
        host.showReview(review);
        connect(review, &CandidateReviewDialog::backToCanvasRequested, &host, [&] { host.showReview(nullptr); });
        QSignalSpy decisions(review, &CandidateReviewDialog::fileDecisionRecorded);
        QSignalSpy finished(review, &QDialog::finished);
        host.resize(640, 360);
        host.show();
        QTRY_VERIFY(review->isVisible());
        QVERIFY(!review->isWindow() && !review->isModal());
        auto *files = review->findChild<QListWidget *>("candidateFiles");
        auto *tabs = review->findChild<QTabWidget *>("reviewViewTabs");
        auto *table = review->findChild<QTableWidget *>("reviewDiffTable");
        auto *editor = review->findChild<QPlainTextEdit *>("candidateEditor");
        auto *status = review->findChild<QLabel *>("reviewStatus");
        auto *conflict = review->findChild<QLabel *>("conflictIndicator");
        auto *accept = review->findChild<QPushButton *>("acceptCandidateButton");
        auto *apply = review->findChild<QPushButton *>("editAcceptCandidateButton");
        auto *reject = review->findChild<QPushButton *>("rejectCandidateButton");
        auto *refresh = review->findChild<QPushButton *>("refreshPreviewButton");
        auto *back = review->findChild<QPushButton *>("backToCanvasButton");
        auto *finish = review->findChild<QPushButton *>("finishReviewButton");
        QVERIFY(files && tabs && table && editor && status && conflict);
        QVERIFY(accept && apply && reject && refresh && back && finish);
        QVERIFY(!review->findChild<QPushButton *>("toggleFeedbackButton"));
        tabs->setCurrentIndex(1);
        editor->setPlainText(draft);
        if (!changeAtCommit) QVERIFY(writeBytes(path, external));
        apply->click();
        QCOMPARE(snapshots, int(changeAtCommit));
        QCOMPARE(readBytes(path), external);
        QCOMPARE(manifestFileState(dir.path(), "current", kWorkerPath), "pending");
        QVERIFY(decisions.isEmpty());
        QVERIFY(status->isVisible() && status->text().contains("Refresh"));
        QVERIFY(!accept->isEnabled() && !apply->isEnabled());
        QVERIFY(refresh->isVisible() && refresh->isEnabled());
        QCOMPARE(refresh->property("role").toString(), "primary");
        QCOMPARE(editor->toPlainText(), draft);

        // Neither navigation nor refusing a refresh can turn stale content into approval.
        files->setCurrentRow(1);
        QVERIFY(reject->isEnabled());
        reject->click();
        QCOMPARE(manifestFileState(dir.path(), "current", kTestPath), "rejected");
        QCOMPARE(decisions.size(), 1);
        QCOMPARE(decisions.at(0).at(0).toString(), kTestPath);
        QVERIFY(!decisions.at(0).at(1).toBool());
        files->setCurrentRow(0);
        back->click();
        QVERIFY(canvas->isVisible() && node->isSelected());
        QCOMPARE(chat->toPlainText(), "Keep this request");
        QVERIFY(finished.isEmpty());
        host.showReview(review);
        QCOMPARE(editor->toPlainText(), draft);
        QVERIFY(!accept->isEnabled() && !apply->isEnabled());
        answerNextMessageBox(QMessageBox::No);
        refresh->click();
        QVERIFY(!apply->isEnabled());
        answerNextMessageBox(QMessageBox::Yes);
        refresh->click();
        QCOMPARE(tabs->currentIndex(), 0);
        QVERIFY(collectDiffColumnText(table, 1).contains("handwritten outside the review"));
        QVERIFY(collectDiffColumnText(table, 3).contains("v1 worker"));
        QCOMPARE(editor->toPlainText(), draft);
        QVERIFY(accept->isEnabled() && apply->isEnabled() && conflict->isVisible());
        QCOMPARE(readBytes(path), external);
        answerNextMessageBox(QMessageBox::No);
        apply->click();
        QCOMPARE(readBytes(path), external);
        QCOMPARE(decisions.size(), 1);
        answerNextMessageBox(QMessageBox::Yes);
        apply->click();
        QCOMPARE(readBytes(path), draft.toUtf8());
        QCOMPARE(manifestFileState(dir.path(), "current", kWorkerPath), "accepted");
        QCOMPARE(decisions.size(), 2);
        QCOMPARE(decisions.at(1).at(0).toString(), kWorkerPath);
        QVERIFY(decisions.at(1).at(1).toBool());
        QVERIFY(!review->canContinueGeneration()); // One file was rejected.
        finish->click();
        QCOMPARE(finished.size(), 1);
        QTRY_VERIFY(review.isNull());
        QVERIFY(canvas->isVisible() && node->isSelected());
        QCOMPARE(readBytes(path), draft.toUtf8());
    }

    void closingHiddenWorkbenchReviewProtectsDraft()
    {
        QTemporaryDir dir;
        const auto session = longReview(dir, 1);
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration integration;
        integration.session = *session;
        P2GWorkbench host(new QWidget, new QWidget, new QWidget);
        QPointer<CandidateReviewDialog> dialog = new CandidateReviewDialog(
            makeSchema1Blueprint(), dir.path(), std::move(integration), &host);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->prepareForWorkbench();
        host.showReview(dialog);
        host.show();
        QSignalSpy finished(dialog, &QDialog::finished);
        auto *editor = dialog->findChild<QPlainTextEdit *>("candidateEditor");
        QVERIFY(editor);
        editor->setPlainText("// not yet applied\n");
        host.showReview(nullptr);
        answerNextMessageBox(QMessageBox::No);
        QVERIFY(!dialog->close());
        QVERIFY(dialog && finished.isEmpty());
        host.showReview(dialog);
        QCOMPARE(editor->toPlainText(), "// not yet applied\n");
        host.showReview(nullptr);
        answerNextMessageBox(QMessageBox::Yes);
        QVERIFY(dialog->close());
        // Main-window shutdown also resets its project before deferred deletion.
        QVERIFY(dialog->close());
        QCOMPARE(finished.size(), 1);
        QTRY_VERIFY(dialog.isNull());
        QCOMPARE(manifestFileState(dir.path(), "current", kWorkerPath), "pending");
        QVERIFY(!QFileInfo::exists(dir.filePath("generated-project/" + kWorkerPath)));
    }

    void workbenchReviewBlocksProjectChangeDuringSnapshot()
    {
        QTemporaryDir dir;
        const auto session = longReview(dir, 1);
        QVERIFY(session);
        bool sameProject = true;
        CandidateReviewDialog::ReviewIntegration integration;
        integration.session = *session;
        integration.beforeApply = [&](QString *) {
            sameProject = false;
            return true;
        };
        P2GWorkbench host(new QWidget, new QWidget, new QWidget);
        auto *dialog = new CandidateReviewDialog(makeSchema1Blueprint(), dir.path(), std::move(integration),
            &host, ProjectScaffolder::Mode::ModulesOnly, [&](QString *) { return sameProject; });
        dialog->prepareForWorkbench();
        host.showReview(dialog);
        host.show();
        QSignalSpy decisions(dialog, &CandidateReviewDialog::fileDecisionRecorded);
        auto *accept = dialog->findChild<QPushButton *>("acceptCandidateButton");
        auto *refresh = dialog->findChild<QPushButton *>("refreshPreviewButton");
        QVERIFY(accept && refresh && accept->isEnabled());
        accept->click();
        QVERIFY(!sameProject && decisions.isEmpty());
        QVERIFY(!accept->isEnabled() && !refresh->isEnabled());
        QCOMPARE(manifestFileState(dir.path(), "current", kWorkerPath), "pending");
        QVERIFY(!QFileInfo::exists(dir.filePath("generated-project/" + kWorkerPath)));
    }

    void workbenchFeedbackRetainsConsentAndAnchor()
    {
        QTemporaryDir dir;
        const auto session = longReview(dir, 1);
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration integration;
        integration.session = *session;
        integration.providerModel = "local-test-model";
        integration.providerOrigin = "https://example.invalid";
        integration.requireProviderConfirmation = true;
        int requests = 0;
        integration.regenerate = [&](const ReviewSession &, QString *) { ++requests; return true; };
        P2GWorkbench host(new QWidget, new QWidget, new QWidget);
        auto *dialog = new CandidateReviewDialog(makeSchema1Blueprint(), dir.path(), std::move(integration), &host);
        dialog->prepareForWorkbench();
        host.showReview(dialog);
        host.resize(640, 360);
        host.show();
        auto *toggle = dialog->findChild<QPushButton *>("toggleFeedbackButton");
        auto *diff = dialog->findChild<ReviewDiffWidget *>("reviewDiffView");
        auto *input = dialog->findChild<QPlainTextEdit *>("commentTextEdit");
        auto *add = dialog->findChild<QPushButton *>("addCommentButton");
        auto *submit = dialog->findChild<QPushButton *>("submitReviewButton");
        auto *confirm = dialog->findChild<QCheckBox *>("reviewProviderConfirmation");
        auto *summary = dialog->findChild<QLabel *>("reviewProviderSummary");
        QVERIFY(toggle && diff && input && add && submit && confirm && summary);
        QTRY_VERIFY(toggle->isVisible() && diff->isVisible());
        diff->selectCandidateLines(2, 3);
        toggle->click();
        QVERIFY(input->isVisible() && !diff->isVisible());
        QVERIFY(!dialog->findChild<QPushButton *>("acceptCandidateButton")->isEnabled());
        input->setPlainText("Keep this range");
        toggle->click();
        QVERIFY(diff->isVisible() && !input->isVisible());
        host.resize(1200, 760);
        QTRY_VERIFY(diff->isVisible() && input->isVisible() && !toggle->isVisible());
        QCOMPARE(input->toPlainText(), "Keep this range");
        add->click();
        const auto saved = ReviewStore::loadLatest(dir.path(), "logic");
        QVERIFY(saved && saved->comments.size() == 1);
        QCOMPARE(saved->comments.first().anchor.firstLine, 2);
        QCOMPARE(saved->comments.first().anchor.lastLine, 3);
        QVERIFY(summary->isVisible() && summary->text().contains("local-test-model"));
        QVERIFY(summary->text().contains("logic") && summary->text().contains(P2GContext::reworkScope()));
        QVERIFY(confirm->isVisible() && !confirm->isChecked() && !submit->isEnabled());
        submit->click();
        QCOMPARE(requests, 0);
        confirm->click();
        submit->click();
        QCOMPARE(requests, 1);
        QVERIFY(dialog->isRegenerating());
    }

    void cancellingCommentEditCannotConfirmRegeneration()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto doc = makeSchema1Blueprint();
        const auto candidate = makeV1Candidate();
        QVERIFY(ProjectScaffolder::create(doc, dir.path()));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "current", candidate, "fake", "prompt"));
        auto session = ReviewStore::openInitial(dir.path(), "current", candidate, "identity");
        QVERIFY(session);
        int requests = 0;
        CandidateReviewDialog::ReviewIntegration integration;
        integration.session = *session;
        integration.requireProviderConfirmation = true;
        integration.providerModel = "example";
        integration.providerOrigin = "https://example.invalid";
        integration.regenerate = [&](const ReviewSession &, QString *) { ++requests; return true; };
        integration.cancelRegenerate = [] {};
        CandidateReviewDialog dialog(doc, dir.path(), std::move(integration));
        dialog.show();
        auto *input = dialog.findChild<QPlainTextEdit *>("commentTextEdit");
        auto *comments = dialog.findChild<QListWidget *>("reviewCommentsList");
        auto *add = dialog.findChild<QPushButton *>("addCommentButton");
        auto *edit = dialog.findChild<QPushButton *>("editCommentButton");
        auto *cancel = dialog.findChild<QPushButton *>("cancelCommentEditButton");
        auto *confirm = dialog.findChild<QCheckBox *>("reviewProviderConfirmation");
        auto *submit = dialog.findChild<QPushButton *>("submitReviewButton");
        QVERIFY(input && comments && add && edit && cancel && confirm && submit);
        QVERIFY(!confirm->isVisible());
        input->setPlainText("Please review this line");
        add->click();
        comments->setCurrentRow(0);
        edit->click();
        QCoreApplication::processEvents();
        QVERIFY(cancel->isVisible() && cancel->isEnabled());
        QVERIFY(!confirm->isVisible() || !confirm->isEnabled());
        QSignalSpy toggles(confirm, &QCheckBox::toggled);
        const QRect cancelArea(cancel->mapToGlobal(QPoint()), cancel->size());
        const QPoint position = cancelArea.center();
        QTest::mouseClick(cancel, Qt::LeftButton);
        QCoreApplication::processEvents();
        QVERIFY(confirm->isVisible() && confirm->isEnabled());
        if (auto *target = dialog.childAt(dialog.mapFromGlobal(position)))
            QTest::mouseClick(target, Qt::LeftButton, Qt::NoModifier, target->mapFromGlobal(position));
        QCOMPARE(toggles.size(), 0);
        QVERIFY(!cancelArea.intersects(QRect(confirm->mapToGlobal(QPoint()), confirm->size())));
        QVERIFY(!confirm->isChecked() && !submit->isEnabled());
        QCOMPARE(requests, 0);

        confirm->click();
        QVERIFY(submit->isEnabled());
        submit->click();
        QCOMPARE(requests, 1);
    }

    void unsavedCommentKeepsAnchorAndSurvivesFailedClose()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto doc = makeSchema1Blueprint();
        QString err;
        QVERIFY2(ProjectScaffolder::create(doc, dir.path(), &err), qPrintable(err));
        const auto v1 = makeV1Candidate();
        const auto v2 = makeV2Candidate();
        QVERIFY2(GenerationService::persistCandidate(dir.path(), "gen_v1", v1, "fake", "one", &err), qPrintable(err));
        auto session = ReviewStore::openInitial(dir.path(), "gen_v1", v1, "identity", &err);
        QVERIFY2(session.has_value(), qPrintable(err));
        QVERIFY2(ReviewStore::submit(dir.path(), *session, &err), qPrintable(err));
        QVERIFY2(GenerationService::persistCandidate(dir.path(), "gen_v2", v2, "fake", "two", &err), qPrintable(err));
        QVERIFY2(ReviewStore::appendVersion(dir.path(), *session, "gen_v2", v2, &err), qPrintable(err));

        int requests = 0;
        CandidateReviewDialog::ReviewIntegration integration;
        integration.session = *session;
        integration.regenerate = [&](const ReviewSession &, QString *) { ++requests; return true; };
        CandidateReviewDialog dialog(doc, dir.path(), std::move(integration));
        dialog.show();
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        auto *versions = dialog.findChild<QComboBox *>("reviewVersionCombo");
        auto *diff = dialog.findChild<ReviewDiffWidget *>("reviewDiffView");
        auto *input = dialog.findChild<QPlainTextEdit *>("commentTextEdit");
        auto *add = dialog.findChild<QPushButton *>("addCommentButton");
        auto *submit = dialog.findChild<QPushButton *>("submitReviewButton");
        auto *comments = dialog.findChild<QListWidget *>("reviewCommentsList");
        auto *edit = dialog.findChild<QPushButton *>("editCommentButton");
        auto *status = dialog.findChild<QLabel *>("reviewStatus");
        QVERIFY(files && versions && diff && input && add && submit && comments && edit && status);

        files->setCurrentRow(0);
        input->insertPlainText("Cleared draft");
        input->selectAll();
        QTest::keyClick(input, Qt::Key_Backspace);
        QVERIFY(input->toPlainText().isEmpty());
        diff->selectCandidateLines(2, 3);
        input->undo();
        QVERIFY(input->toPlainText().isEmpty());
        input->setPlainText("Original range");
        diff->selectCandidateLines(4, 4);
        files->setCurrentRow(1);
        diff->selectCandidateLines(1, 1);
        add->click();
        const auto saved = ReviewStore::loadLatest(dir.path(), "logic", &err);
        QVERIFY2(saved.has_value(), qPrintable(err));
        QCOMPARE(saved->comments.size(), 1);
        const auto original = saved->comments.first();
        QCOMPARE(original.anchor.relativePath, kWorkerPath);
        QCOMPARE(original.anchor.firstLine, 2);
        QCOMPARE(original.anchor.lastLine, 3);
        QVERIFY(submit->isEnabled());

        comments->setCurrentRow(0);
        edit->click();
        QCOMPARE(input->toPlainText(), original.text);
        input->setPlainText("Edited range");
        QVERIFY(!submit->isEnabled());
        submit->click();
        QCOMPARE(requests, 0);
        versions->setCurrentIndex(0);
        QCOMPARE(versions->currentIndex(), 0);
        files->setCurrentRow(1);
        diff->selectCandidateLines(1, 1);
        QVERIFY(input->isReadOnly());

        QLockFile lock(dir.filePath("reviews/logic.lock"));
        QVERIFY(lock.tryLock());
        dialog.close();
        QVERIFY(dialog.isVisible());
        QVERIFY(status->isVisible());
        QVERIFY2(status->text().contains("Cannot save review comment"), qPrintable(status->text()));
        QCOMPARE(input->toPlainText(), QStringLiteral("Edited range"));
        lock.unlock();
        dialog.close();
        QVERIFY(!dialog.isVisible());
        const auto restored = ReviewStore::loadLatest(dir.path(), "logic", &err);
        QVERIFY2(restored.has_value(), qPrintable(err));
        QCOMPARE(restored->comments.size(), 1);
        const auto &comment = restored->comments.first();
        QCOMPARE(comment.id, original.id);
        QCOMPARE(comment.text, QStringLiteral("Edited range"));
        QCOMPARE(comment.anchor.generationId, QStringLiteral("gen_v2"));
        QCOMPARE(comment.anchor.relativePath, kWorkerPath);
        QCOMPARE(comment.anchor.candidateSha256, original.anchor.candidateSha256);
        QCOMPARE(comment.anchor.firstLine, 2);
        QCOMPARE(comment.anchor.lastLine, 3);
        QVERIFY(comment.submissionId.isEmpty());

        dialog.show();
        versions->setCurrentIndex(1);
        input->setPlainText("Keep for copying");
        dialog.invalidateContext();
        QVERIFY(!dialog.close());
        QCOMPARE(input->toPlainText(), QStringLiteral("Keep for copying"));
        auto *discard = dialog.findChild<QPushButton *>("cancelCommentEditButton");
        QVERIFY(discard && discard->isEnabled());
        discard->click();
        QVERIFY(dialog.close());
    }

    // 3. Full review dialog workflow: add/edit/delete comments, submit, lock, regenerate to v2,
    //    diff modes, outdated comments, historical read-only, and conflict-protected accept
    void reviewDialogCommentsSubmitRegenerateDiffAndHistoricalReadOnly()
    {
        QTemporaryDir wsDir;
        QVERIFY(wsDir.isValid());
        const BlueprintDocument doc = makeSchema1Blueprint();
        QString err;
        QVERIFY2(ProjectScaffolder::create(doc, wsDir.path(), &err), qPrintable(err));

        // Write an existing workspace file BEFORE persisting v1 so Current vs Candidate has real content
        // AND v2 acceptance exercises conflict overwrite confirmation.
        const QByteArray existingWorkspaceWorker = "// existing workspace\nint orig() { return 0; }\n";
        QVERIFY(writeBytes(wsDir.filePath(QStringLiteral("generated-project/") + kWorkerPath),
                           existingWorkspaceWorker));

        const GenerationResult v1 = makeV1Candidate();
        QVERIFY2(GenerationService::persistCandidate(wsDir.path(), QStringLiteral("gen_v1"), v1,
                                                     QStringLiteral("fake"), QStringLiteral("prompt-v1"), &err),
                 qPrintable(err));

        auto initialSession = ReviewStore::openInitial(
            wsDir.path(), QStringLiteral("gen_v1"), v1, QStringLiteral("schema1-test-id"), &err);
        QVERIFY2(initialSession.has_value(), qPrintable(err));

        int regenCalls = 0;
        ReviewSession capturedSubmitted;
        CandidateReviewDialog::ReviewIntegration integration;
        integration.session = *initialSession;
        integration.regenerate = [&](const ReviewSession &submitted, QString *) {
            ++regenCalls;
            capturedSubmitted = submitted;
            return true;
        };
        integration.cancelRegenerate = [] {};

        CandidateReviewDialog dialog(doc, wsDir.path(), std::move(integration));
        dialog.show();

        auto *filesList = dialog.findChild<QListWidget *>(QStringLiteral("candidateFiles"));
        auto *versionCombo = dialog.findChild<QComboBox *>(QStringLiteral("reviewVersionCombo"));
        auto *diffModeCombo = dialog.findChild<QComboBox *>(QStringLiteral("diffModeCombo"));
        auto *banner = dialog.findChild<QLabel *>(QStringLiteral("reviewBanner"));
        auto *diffView = dialog.findChild<ReviewDiffWidget *>(QStringLiteral("reviewDiffView"));
        auto *diffTable = diffView->findChild<QTableWidget *>(QStringLiteral("reviewDiffTable"));
        auto *startSpin = dialog.findChild<QSpinBox *>(QStringLiteral("commentStartLineSpin"));
        auto *endSpin = dialog.findChild<QSpinBox *>(QStringLiteral("commentEndLineSpin"));
        auto *commentsList = dialog.findChild<QListWidget *>(QStringLiteral("reviewCommentsList"));
        auto *commentEdit = dialog.findChild<QPlainTextEdit *>(QStringLiteral("commentTextEdit"));
        auto *addBtn = dialog.findChild<QPushButton *>(QStringLiteral("addCommentButton"));
        auto *editBtn = dialog.findChild<QPushButton *>(QStringLiteral("editCommentButton"));
        auto *deleteBtn = dialog.findChild<QPushButton *>(QStringLiteral("deleteCommentButton"));
        auto *submitBtn = dialog.findChild<QPushButton *>(QStringLiteral("submitReviewButton"));
        auto *cancelRegenBtn = dialog.findChild<QPushButton *>(QStringLiteral("cancelRegenerationButton"));
        auto *acceptBtn = dialog.findChild<QPushButton *>(QStringLiteral("acceptCandidateButton"));
        auto *editAcceptBtn = dialog.findChild<QPushButton *>(QStringLiteral("editAcceptCandidateButton"));
        auto *rejectBtn = dialog.findChild<QPushButton *>(QStringLiteral("rejectCandidateButton"));
        auto *cancelRemBtn = dialog.findChild<QPushButton *>(QStringLiteral("cancelRemainingButton"));
        auto *conflictLabel = dialog.findChild<QLabel *>(QStringLiteral("conflictIndicator"));

        QVERIFY(filesList && versionCombo && diffModeCombo && banner && diffView && diffTable);
        QVERIFY(startSpin && endSpin && commentsList && commentEdit);
        QVERIFY(addBtn && editBtn && deleteBtn && submitBtn && cancelRegenBtn);
        QVERIFY(acceptBtn && editAcceptBtn && rejectBtn && cancelRemBtn && conflictLabel);

        QCOMPARE(versionCombo->count(), 1);
        QCOMPARE(filesList->count(), 2);
        QVERIFY(!submitBtn->isEnabled());

        // Keep local edits separate from the submitted feedback and its successor.
        filesList->setCurrentRow(0);
        auto *candidateEdit = dialog.findChild<QPlainTextEdit *>(QStringLiteral("candidateEditor"));
        QVERIFY(candidateEdit && !candidateEdit->isReadOnly());
        const QString localDraft = QStringLiteral("// my local edits");
        candidateEdit->setPlainText(localDraft);

        // Add single-line comment on worker.cpp line 2
        diffView->selectCandidateLines(2, 2);
        QCOMPARE(startSpin->value(), 2);
        QCOMPARE(endSpin->value(), 2);
        commentEdit->setPlainText(QStringLiteral("Guard negative inputs"));
        addBtn->click();
        QCOMPARE(commentsList->count(), 1);

        // Add multi-line comment on worker.cpp lines 3..4
        diffView->selectCandidateLines(3, 4);
        commentEdit->setPlainText(QStringLiteral("Use multiplication instead of +1"));
        QVERIFY(!submitBtn->isEnabled());
        submitBtn->click();
        QCOMPARE(regenCalls, 0);
        QCOMPARE(commentEdit->toPlainText(), QStringLiteral("Use multiplication instead of +1"));
        addBtn->click();
        QVERIFY(submitBtn->isEnabled());
        QCOMPARE(commentsList->count(), 2);

        // Edit first draft comment via editCommentButton -> verify atomic in-place update in ReviewStore
        commentsList->setCurrentRow(0);
        const QString originalFirstCommentId = commentsList->item(0)->data(Qt::UserRole).toString();
        QVERIFY(!originalFirstCommentId.isEmpty());
        QVERIFY(editBtn->isEnabled());
        editBtn->click();
        QCOMPARE(commentEdit->toPlainText(), QStringLiteral("Guard negative inputs"));
        commentEdit->setPlainText(QStringLiteral("Guard negative inputs strictly"));
        addBtn->click();

        auto reloadedAfterEdit = ReviewStore::loadLatest(wsDir.path(), QStringLiteral("logic"), &err);
        QVERIFY2(reloadedAfterEdit.has_value(), qPrintable(err));
        QCOMPARE(reloadedAfterEdit->comments.size(), 2);
        bool foundEdited = false;
        bool foundOld = false;
        for (const auto &c : reloadedAfterEdit->comments) {
            if (c.text == QStringLiteral("Guard negative inputs strictly")) {
                foundEdited = true;
                QCOMPARE(c.id, originalFirstCommentId);
                QCOMPARE(c.anchor.firstLine, 2);
                QCOMPARE(c.anchor.lastLine, 2);
            }
            if (c.text == QStringLiteral("Guard negative inputs")) {
                foundOld = true;
            }
        }
        QVERIFY(foundEdited);
        QVERIFY(!foundOld);

        // Delete the second comment ("Use multiplication...") and verify deletion
        int multiRow = -1;
        for (int i = 0; i < commentsList->count(); ++i) {
            if (commentsList->item(i)->text().contains(QStringLiteral("Use multiplication"))) {
                multiRow = i;
                break;
            }
        }
        QVERIFY(multiRow >= 0);
        commentsList->setCurrentRow(multiRow);
        QVERIFY(deleteBtn->isEnabled());
        deleteBtn->click();

        auto reloadedAfterDelete = ReviewStore::loadLatest(wsDir.path(), QStringLiteral("logic"), &err);
        QVERIFY(reloadedAfterDelete.has_value());
        QCOMPARE(reloadedAfterDelete->comments.size(), 1);

        // Select second file and add multi-line comment on lines 2..3
        filesList->setCurrentRow(1);
        QVERIFY(diffTable->isColumnHidden(0) && diffTable->isColumnHidden(1));
        // A draft on worker.cpp protects the entire batch while reviewing the other file.
        QVERIFY(!acceptBtn->isEnabled());
        QVERIFY(!editAcceptBtn->isEnabled());
        QVERIFY(!rejectBtn->isEnabled());
        QVERIFY(!cancelRemBtn->isEnabled());
        diffView->selectCandidateLines(2, 3);
        commentEdit->setPlainText(QStringLiteral("Assert compute result in main"));
        addBtn->click();
        QCOMPARE(commentsList->count(), 2);
        QVERIFY(submitBtn->isEnabled());

        // Submit review -> commits once, invokes regenerate handler once, locks all mutation buttons
        clickTwiceAtSamePosition(submitBtn, cancelRegenBtn);
        QCOMPARE(regenCalls, 1);
        QVERIFY(dialog.isRegenerating());
        QVERIFY(!capturedSubmitted.versions.last().submissionId.isEmpty());

        auto afterSubmit = ReviewStore::loadLatest(wsDir.path(), QStringLiteral("logic"), &err);
        QVERIFY(afterSubmit.has_value());
        QCOMPARE(afterSubmit->versions.last().submissionId, capturedSubmitted.versions.last().submissionId);
        for (const auto &c : afterSubmit->comments) {
            QCOMPARE(c.submissionId, capturedSubmitted.versions.last().submissionId);
        }

        QVERIFY(!acceptBtn->isEnabled());
        QVERIFY(!editAcceptBtn->isEnabled());
        QVERIFY(!rejectBtn->isEnabled());
        QVERIFY(!cancelRemBtn->isEnabled());
        QVERIFY(!submitBtn->isEnabled());
        QVERIFY(!addBtn->isEnabled());
        QVERIFY(!editBtn->isEnabled());
        QVERIFY(!deleteBtn->isEnabled());
        QVERIFY(cancelRegenBtn->isVisible());
        QVERIFY(cancelRegenBtn->isEnabled());

        // Simulate regeneration producing v2
        const GenerationResult v2 = makeV2Candidate();
        QVERIFY2(GenerationService::persistCandidate(wsDir.path(), QStringLiteral("gen_v2"), v2,
                                                     QStringLiteral("fake"), QStringLiteral("prompt-v2"), &err),
                 qPrintable(err));
        ReviewSession sessionForAppend = *afterSubmit;
        QVERIFY2(ReviewStore::appendVersion(wsDir.path(), sessionForAppend,
                                            QStringLiteral("gen_v2"), v2, &err),
                 qPrintable(err));

        CandidateBatch v2Batch{QStringLiteral("gen_v2"), wsDir.path(), v2, ProjectScaffolder::Mode::ModulesOnly};
        dialog.handleRegenerationSucceeded(v2Batch);

        QVERIFY(!dialog.isRegenerating());
        QCOMPARE(versionCombo->count(), 2);
        QCOMPARE(versionCombo->currentIndex(), 1);
        QVERIFY(banner->isVisible());
        QVERIFY(banner->text().contains(QStringLiteral("v1")));
        QVERIFY(banner->text().contains(QStringLiteral("Draft Editor")));

        // Select worker.cpp on v2 and compare Diff modes
        filesList->setCurrentRow(0);
        QCOMPARE(candidateEdit->toPlainText(), v2.files[0].content);
        diffModeCombo->setCurrentIndex(0); // Current vs Candidate
        const QString leftInCurrentMode = collectDiffColumnText(diffTable, 1);
        QVERIFY(leftInCurrentMode.contains(QStringLiteral("// existing workspace")));
        QVERIFY(!leftInCurrentMode.contains(QStringLiteral("// v1 worker")));

        diffModeCombo->setCurrentIndex(1); // Previous vs Selected Candidate
        QVERIFY(!diffTable->isColumnHidden(0) && !diffTable->isColumnHidden(1));
        const QString leftInPreviousMode = collectDiffColumnText(diffTable, 1);
        QVERIFY(leftInPreviousMode.contains(QStringLiteral("// v1 worker")));
        QVERIFY(!leftInPreviousMode.contains(QStringLiteral("// existing workspace")));

        // Verify v1 submitted comments are labeled Outdated with exact original 1-based line numbers
        // and are NOT rebound onto v2 lines
        QCOMPARE(commentsList->count(), 2);
        bool sawWorkerOutdated = false;
        bool sawTestOutdated = false;
        for (int i = 0; i < commentsList->count(); ++i) {
            const QString text = commentsList->item(i)->text();
            QVERIFY(text.contains(QStringLiteral("Outdated")));
            QVERIFY(text.contains(QStringLiteral("v1")));
            if (text.contains(QStringLiteral("Guard negative inputs strictly"))) {
                QVERIFY(text.contains(QStringLiteral("L2")));
                sawWorkerOutdated = true;
            }
            if (text.contains(QStringLiteral("Assert compute result in main"))) {
                QVERIFY(text.contains(QStringLiteral("L2\u2013L3")));
                sawTestOutdated = true;
            }
        }
        QVERIFY(sawWorkerOutdated && sawTestOutdated);
        // v2 worker.cpp right line 2 should NOT display v1's comment count "[1]"
        for (int r = 0; r < diffTable->rowCount(); ++r) {
            QVERIFY(!diffTable->item(r, 2)->text().contains(QStringLiteral("[1]")));
        }

        // Switch to Historical v1 -> verify read-only banner, disabled actions, v1 content & comment badge
        versionCombo->setCurrentIndex(0);
        QVERIFY(banner->isVisible());
        QVERIFY(banner->text().contains(QStringLiteral("read-only"), Qt::CaseInsensitive));
        filesList->setCurrentRow(0);
        QVERIFY(candidateEdit->isReadOnly());
        QCOMPARE(candidateEdit->toPlainText(), localDraft);
        QVERIFY(!acceptBtn->isEnabled());
        QVERIFY(!editAcceptBtn->isEnabled());
        QVERIFY(!rejectBtn->isEnabled());
        QVERIFY(!addBtn->isEnabled());
        QVERIFY(!submitBtn->isEnabled());
        QVERIFY(collectDiffColumnText(diffTable, 3).contains(QStringLiteral("// v1 worker")));
        bool foundV1Line2Badge = false;
        for (int r = 0; r < diffTable->rowCount(); ++r) {
            if (diffTable->item(r, 2)->text() == QStringLiteral("2 [1]")) {
                foundV1Line2Badge = true;
            }
        }
        QVERIFY(foundV1Line2Badge);

        // Switch back to Latest v2 -> verify conflict-protected accept on file 0 and clean accept on file 1
        versionCombo->setCurrentIndex(1);
        filesList->setCurrentRow(0);
        QVERIFY(conflictLabel->isVisible());
        QVERIFY(acceptBtn->isEnabled());

        // Decline overwrite -> file untouched and still pending
        answerNextMessageBox(QMessageBox::No);
        acceptBtn->click();
        QCOMPARE(readBytes(wsDir.filePath(QStringLiteral("generated-project/") + kWorkerPath)),
                 existingWorkspaceWorker);
        QCOMPARE(manifestFileState(wsDir.path(), QStringLiteral("gen_v2"), kWorkerPath),
                 QStringLiteral("pending"));

        // Confirm overwrite -> v2 written
        answerNextMessageBox(QMessageBox::Yes);
        acceptBtn->click();
        QCOMPARE(readBytes(wsDir.filePath(QStringLiteral("generated-project/") + kWorkerPath)),
                 v2.files[0].content.toUtf8());
        QCOMPARE(manifestFileState(wsDir.path(), QStringLiteral("gen_v2"), kWorkerPath),
                 QStringLiteral("accepted"));

        // Clean accept on file 1 (no conflict)
        filesList->setCurrentRow(1);
        // A partially decided batch can still be completed but cannot be regenerated.
        QVERIFY(commentEdit->isReadOnly());
        QVERIFY(!addBtn->isEnabled());
        QVERIFY(!submitBtn->isEnabled());
        QVERIFY(rejectBtn->isEnabled());
        QVERIFY(cancelRemBtn->isEnabled());
        QVERIFY(editAcceptBtn->isEnabled());
        QVERIFY(!conflictLabel->isVisible());
        QVERIFY(acceptBtn->isEnabled());
        acceptBtn->click();
        QCOMPARE(readBytes(wsDir.filePath(QStringLiteral("generated-project/") + kTestPath)),
                 v2.files[1].content.toUtf8());
        QCOMPARE(manifestFileState(wsDir.path(), QStringLiteral("gen_v2"), kTestPath),
                 QStringLiteral("accepted"));
    }

    void reviewDialogStopsAtVersionLimit()
    {
        QTemporaryDir dir;
        auto session = longReview(dir, 63);
        QVERIFY(session);
        QVERIFY(ReviewStore::submit(dir.path(), *session));
        const auto candidate = makeV2Candidate();
        QVERIFY(GenerationService::persistCandidate(dir.path(), "final", candidate, "test", "prompt"));
        QVERIFY(ReviewStore::appendVersion(dir.path(), *session, "final", candidate));
        QVERIFY(GenerationService::cancelCandidate(dir.path(), "current", "logic"));
        QCOMPARE(session->versions.size(), 64);
        CandidateReviewDialog::ReviewIntegration integration;
        integration.session = *session;
        integration.regenerate = [](const ReviewSession &, QString *) { return true; };
        CandidateReviewDialog dialog(makeSchema1Blueprint(), dir.path(), std::move(integration));
        dialog.show();
        auto *versions = dialog.findChild<QComboBox *>("reviewVersionCombo");
        auto *add = dialog.findChild<QPushButton *>("addCommentButton");
        auto *banner = dialog.findChild<QLabel *>("reviewBanner");
        auto *accept = dialog.findChild<QPushButton *>("acceptCandidateButton");
        auto *reject = dialog.findChild<QPushButton *>("rejectCandidateButton");
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        QVERIFY(versions && add && banner && accept && reject && files);
        QVERIFY(!add->isEnabled());
        QVERIFY(banner->text().contains("version limit"));
        versions->setCurrentIndex(62);
        QVERIFY(!accept->isEnabled() && !reject->isEnabled());
        versions->setCurrentIndex(63);
        files->setCurrentRow(0);
        QVERIFY(accept->isEnabled());
        accept->click();
        files->setCurrentRow(1);
        QVERIFY(reject->isEnabled());
        reject->click();
        QCOMPARE(manifestFileState(dir.path(), "final", kWorkerPath), QStringLiteral("accepted"));
        QCOMPARE(manifestFileState(dir.path(), "final", kTestPath), QStringLiteral("rejected"));
    }

    void versionLimitRejectsNewFeedback()
    {
        QTemporaryDir dir;
        auto session = longReview(dir, 64);
        QVERIFY(session);
        const auto path = dir.filePath("reviews/logic.json");
        const auto before = readBytes(path);
        const auto &file = session->versions.last().files.first();
        ReviewAnchor anchor{"current", file.relativePath, file.candidateSha256, 1, 1};
        QVERIFY(!ReviewStore::saveComment(dir.path(), *session, anchor, "one more revision"));
        QVERIFY(!ReviewStore::submit(dir.path(), *session));
        QCOMPARE(readBytes(path), before);
        QVERIFY(ReviewStore::canApply(dir.path(), "logic", "current"));
    }

    void versionLimitBlocksLegacyRetry()
    {
        QTemporaryDir dir;
        const auto session = longReview(dir, 64, true);
        QVERIFY(session && !session->versions.last().submissionId.isEmpty());
        const auto before = readBytes(dir.filePath("reviews/logic.json"));
        const auto manifest = readBytes(dir.filePath("generation-manifest.json"));
        int calls = 0;
        GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
            ++calls;
            return new DeferredFakeClient(parent);
        });
        QVERIFY(!controller.regenerate(makeSchema1Blueprint(), dir.path(), {},
                                       ProjectScaffolder::Mode::ModulesOnly, *session));
        QCOMPARE(calls, 0);
        QVERIFY(controller.errorMessage().contains("version limit"));
        CandidateReviewDialog::ReviewIntegration integration;
        integration.session = *session;
        integration.regenerate = [](const ReviewSession &, QString *) { return true; };
        CandidateReviewDialog dialog(makeSchema1Blueprint(), dir.path(), std::move(integration));
        dialog.show();
        auto *retry = dialog.findChild<QPushButton *>("retryRegenerationButton");
        auto *banner = dialog.findChild<QLabel *>("reviewBanner");
        QVERIFY(retry && banner);
        QVERIFY(!retry->isEnabled());
        QVERIFY(banner->text().contains("new workspace"));
        QCOMPARE(readBytes(dir.filePath("reviews/logic.json")), before);
        QCOMPARE(readBytes(dir.filePath("generation-manifest.json")), manifest);
    }

    void failedRegenerationCannotMixReviews()
    {
        QTemporaryDir dir;
        const auto session = longReview(dir, 1, true);
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration integration;
        integration.session = *session;
        integration.regenerate = [](const ReviewSession &, QString *) { return true; };
        CandidateReviewDialog dialog(makeSchema1Blueprint(), dir.path(), std::move(integration));
        dialog.show();
        auto *versions = dialog.findChild<QComboBox *>("reviewVersionCombo");
        auto *retry = dialog.findChild<QPushButton *>("retryRegenerationButton");
        auto *accept = dialog.findChild<QPushButton *>("acceptCandidateButton");
        auto *banner = dialog.findChild<QLabel *>("reviewBanner");
        QVERIFY(versions && retry && accept && banner);
        retry->click();
        QVERIFY(dialog.isRegenerating());
        const auto other = makeV2Candidate();
        QVERIFY(GenerationService::persistCandidate(dir.path(), "replacement", other, "test", "prompt"));
        QVERIFY(ReviewStore::openInitial(dir.path(), "replacement", other, "identity"));
        dialog.handleRegenerationFailed("stale response");
        QCOMPARE(versions->currentData().toString(), QStringLiteral("current"));
        QVERIFY(!retry->isEnabled() && !accept->isEnabled());
        QVERIFY(banner->text().contains("resume"));
        QCOMPARE(manifestFileState(dir.path(), "replacement", kWorkerPath), QStringLiteral("pending"));
    }

    // 4. Failure, cancellation, retry without re-submitting, close/resume draft persistence, cancelRemaining
    void reviewDialogFailureCancellationRetryAndCloseResume()
    {
        const BlueprintDocument doc = makeSchema1Blueprint();
        QString err;

        // Part A: failure -> Apply blocked -> retry does not re-submit -> cancel -> cancelRemaining
        {
            QTemporaryDir wsDir;
            QVERIFY(wsDir.isValid());
            QVERIFY2(ProjectScaffolder::create(doc, wsDir.path(), &err), qPrintable(err));
            const GenerationResult v1 = makeV1Candidate();
            QVERIFY2(GenerationService::persistCandidate(wsDir.path(), QStringLiteral("gen_fail"), v1,
                                                         QStringLiteral("fake"), QStringLiteral("prompt"), &err),
                     qPrintable(err));
            auto session = ReviewStore::openInitial(wsDir.path(), QStringLiteral("gen_fail"), v1,
                                                    QStringLiteral("id-fail"), &err);
            QVERIFY2(session.has_value(), qPrintable(err));

            int regenCalls = 0;
            int cancelCalls = 0;
            CandidateReviewDialog::ReviewIntegration integration;
            integration.session = *session;
            integration.regenerate = [&](const ReviewSession &, QString *) {
                ++regenCalls;
                return true;
            };
            integration.cancelRegenerate = [&]() {
                ++cancelCalls;
            };

            CandidateReviewDialog dialog(doc, wsDir.path(), std::move(integration));
            dialog.show();

            auto *commentEdit = dialog.findChild<QPlainTextEdit *>(QStringLiteral("commentTextEdit"));
            auto *addBtn = dialog.findChild<QPushButton *>(QStringLiteral("addCommentButton"));
            auto *deleteBtn = dialog.findChild<QPushButton *>(QStringLiteral("deleteCommentButton"));
            auto *submitBtn = dialog.findChild<QPushButton *>(QStringLiteral("submitReviewButton"));
            auto *retryBtn = dialog.findChild<QPushButton *>(QStringLiteral("retryRegenerationButton"));
            auto *cancelRegenBtn = dialog.findChild<QPushButton *>(QStringLiteral("cancelRegenerationButton"));
            auto *acceptBtn = dialog.findChild<QPushButton *>(QStringLiteral("acceptCandidateButton"));
            auto *editAcceptBtn = dialog.findChild<QPushButton *>(QStringLiteral("editAcceptCandidateButton"));
            auto *rejectBtn = dialog.findChild<QPushButton *>(QStringLiteral("rejectCandidateButton"));
            auto *cancelRemBtn = dialog.findChild<QPushButton *>(QStringLiteral("cancelRemainingButton"));
            QVERIFY(rejectBtn && cancelRemBtn);
            auto *candidateEdit = dialog.findChild<QPlainTextEdit *>(QStringLiteral("candidateEditor"));
            auto *statusLabel = dialog.findChild<QLabel *>(QStringLiteral("reviewStatus"));
            auto *banner = dialog.findChild<QLabel *>(QStringLiteral("reviewBanner"));

            commentEdit->setPlainText(QStringLiteral("Fix edge case"));
            addBtn->click();
            QVERIFY(!acceptBtn->isEnabled() && !rejectBtn->isEnabled());
            QVERIFY(banner->isVisible());
            QVERIFY(banner->text().contains(QStringLiteral("Submit review")));
            QVERIFY(banner->text().contains(QStringLiteral("delete"), Qt::CaseInsensitive));
            submitBtn->click();
            QCOMPARE(regenCalls, 1);

            const auto submittedState = ReviewStore::loadLatest(wsDir.path(), QStringLiteral("logic"), &err);
            QVERIFY(submittedState.has_value());
            const QString submissionId = submittedState->versions.last().submissionId;
            const qint64 submittedRevision = submittedState->revision;
            QVERIFY(!submissionId.isEmpty());

            // Simulate provider failure
            dialog.handleRegenerationFailed(QStringLiteral("provider timeout"));
            QVERIFY(!dialog.isRegenerating());
            QVERIFY(statusLabel->text().contains(QStringLiteral("provider timeout")));
            QVERIFY(banner->isVisible());
            QVERIFY(banner->text().contains(QStringLiteral("provider timeout")));
            // Apply & draft edit remain blocked while submission is pending regeneration
            QVERIFY(!acceptBtn->isEnabled());
            QVERIFY(!editAcceptBtn->isEnabled());
            QVERIFY(candidateEdit->isReadOnly());
            QVERIFY(!submitBtn->isEnabled());
            QVERIFY(!deleteBtn->isEnabled());
            QVERIFY(retryBtn->isVisible());
            QVERIFY(retryBtn->isEnabled());
            QVERIFY(!rejectBtn->isEnabled());
            QVERIFY(!cancelRemBtn->isEnabled());

            // Retry regeneration -> must NOT call ReviewStore::submit a second time
            clickTwiceAtSamePosition(retryBtn, cancelRegenBtn);
            QCOMPARE(regenCalls, 2);
            QVERIFY(dialog.isRegenerating());
            const auto afterRetry = ReviewStore::loadLatest(wsDir.path(), QStringLiteral("logic"), &err);
            QVERIFY(afterRetry.has_value());
            QCOMPARE(afterRetry->versions.last().submissionId, submissionId);
            QCOMPARE(afterRetry->revision, submittedRevision);

            // Cancel regeneration
            QVERIFY(cancelRegenBtn->isEnabled());
            QTest::mouseClick(cancelRegenBtn, Qt::LeftButton);
            QCOMPARE(cancelCalls, 1);
            dialog.handleRegenerationCancelled();
            QVERIFY(!dialog.isRegenerating());
            QVERIFY(statusLabel->text().contains(QStringLiteral("cancelled"), Qt::CaseInsensitive));
            QVERIFY(banner->text().contains(QStringLiteral("cancelled"), Qt::CaseInsensitive));
            QVERIFY(retryBtn->isEnabled());
            QVERIFY(!acceptBtn->isEnabled());

            // Cancelling a request must leave both predecessor files available for retry.
            QVERIFY(!editAcceptBtn->isEnabled());
            QVERIFY(!rejectBtn->isEnabled());
            QVERIFY(!cancelRemBtn->isEnabled());
            rejectBtn->click();
            cancelRemBtn->click();
            QCOMPARE(manifestFileState(wsDir.path(), QStringLiteral("gen_fail"), kWorkerPath),
                     QStringLiteral("pending"));
            QCOMPARE(manifestFileState(wsDir.path(), QStringLiteral("gen_fail"), kTestPath),
                     QStringLiteral("pending"));
            retryBtn->click();
            QCOMPARE(regenCalls, 3);
            QVERIFY(dialog.isRegenerating());
            const auto retried = ReviewStore::loadLatest(wsDir.path(), QStringLiteral("logic"), &err);
            QVERIFY(retried.has_value());
            QCOMPARE(retried->versions.last().submissionId, submissionId);
            QCOMPARE(retried->revision, submittedRevision);
            dialog.handleRegenerationCancelled();
        }

        // Part B: Close dialog (reject) saves unsaved draft & keeps pending candidates resumable
        {
            QTemporaryDir wsDir;
            QVERIFY(wsDir.isValid());
            QVERIFY2(ProjectScaffolder::create(doc, wsDir.path(), &err), qPrintable(err));
            const GenerationResult v1 = makeV1Candidate();
            QVERIFY2(GenerationService::persistCandidate(wsDir.path(), QStringLiteral("gen_draft"), v1,
                                                         QStringLiteral("fake"), QStringLiteral("prompt"), &err),
                     qPrintable(err));
            auto session = ReviewStore::openInitial(wsDir.path(), QStringLiteral("gen_draft"), v1,
                                                    QStringLiteral("id-draft"), &err);
            QVERIFY(session.has_value());

            {
                CandidateReviewDialog::ReviewIntegration integration;
                integration.session = *session;
                CandidateReviewDialog dialog(doc, wsDir.path(), std::move(integration));
                dialog.show();

                auto *commentEdit = dialog.findChild<QPlainTextEdit *>(QStringLiteral("commentTextEdit"));
                auto *addBtn = dialog.findChild<QPushButton *>(QStringLiteral("addCommentButton"));
                auto *diffView = dialog.findChild<ReviewDiffWidget *>(QStringLiteral("reviewDiffView"));

                // One explicitly saved draft comment
                diffView->selectCandidateLines(1, 1);
                commentEdit->setPlainText(QStringLiteral("Saved draft comment"));
                addBtn->click();

                // One unsaved draft comment still sitting in composer when dialog closes
                diffView->selectCandidateLines(2, 3);
                commentEdit->setPlainText(QStringLiteral("Unsaved composer draft flushed on close"));
                dialog.reject();
            }

            const auto persisted = ReviewStore::loadLatest(wsDir.path(), QStringLiteral("logic"), &err);
            QVERIFY2(persisted.has_value(), qPrintable(err));
            QCOMPARE(persisted->comments.size(), 2);
            QCOMPARE(persisted->comments[0].text, QStringLiteral("Saved draft comment"));
            QCOMPARE(persisted->comments[1].text, QStringLiteral("Unsaved composer draft flushed on close"));
            QVERIFY(persisted->comments[0].submissionId.isEmpty());
            QVERIFY(persisted->comments[1].submissionId.isEmpty());
            // Candidates remain pending & resumable
            QCOMPARE(manifestFileState(wsDir.path(), QStringLiteral("gen_draft"), kWorkerPath),
                     QStringLiteral("pending"));
            QCOMPARE(manifestFileState(wsDir.path(), QStringLiteral("gen_draft"), kTestPath),
                     QStringLiteral("pending"));

            // Also verify unsaved edit flush on reject replaces existing comment cleanly without duplicate ID error
            {
                CandidateReviewDialog::ReviewIntegration integration;
                integration.session = *persisted;
                CandidateReviewDialog dialog(doc, wsDir.path(), std::move(integration));
                dialog.show();

                auto *banner = dialog.findChild<QLabel *>(QStringLiteral("reviewBanner"));
                QVERIFY(banner && banner->isVisible());
                QVERIFY(banner->text().contains(QStringLiteral("delete"), Qt::CaseInsensitive));
                QVERIFY(!banner->text().contains(QStringLiteral("Submit review")));

                auto *commentsList = dialog.findChild<QListWidget *>(QStringLiteral("reviewCommentsList"));
                auto *editBtn = dialog.findChild<QPushButton *>(QStringLiteral("editCommentButton"));
                auto *commentEdit = dialog.findChild<QPlainTextEdit *>(QStringLiteral("commentTextEdit"));

                commentsList->setCurrentRow(0);
                editBtn->click();
                commentEdit->setPlainText(QStringLiteral("Edited and flushed on close"));
                dialog.reject();
            }

            const auto afterEditFlush = ReviewStore::loadLatest(wsDir.path(), QStringLiteral("logic"), &err);
            QVERIFY(afterEditFlush.has_value());
            QCOMPARE(afterEditFlush->comments.size(), 2);
            bool sawFlushedEdit = false;
            for (const auto &c : afterEditFlush->comments) {
                if (c.text == QStringLiteral("Edited and flushed on close")) {
                    sawFlushedEdit = true;
                }
                QVERIFY(c.text != QStringLiteral("Saved draft comment"));
            }
            QVERIFY(sawFlushedEdit);
        }
    }

    // 5. Language switch retranslates all review UI elements without losing draft text or selection
    void reviewDialogLanguageSwitchRetranslatesReviewUi()
    {
        QTemporaryDir wsDir;
        QVERIFY(wsDir.isValid());
        const BlueprintDocument doc = makeSchema1Blueprint();
        QString err;
        QVERIFY2(ProjectScaffolder::create(doc, wsDir.path(), &err), qPrintable(err));

        const GenerationResult v1 = makeV1Candidate();
        const GenerationResult v2 = makeV2Candidate();
        QVERIFY(GenerationService::persistCandidate(wsDir.path(), QStringLiteral("gen_i18n_1"), v1,
                                                    QStringLiteral("fake"), QStringLiteral("p1"), &err));
        auto session = ReviewStore::openInitial(wsDir.path(), QStringLiteral("gen_i18n_1"), v1,
                                                QStringLiteral("i18n-id"), &err);
        QVERIFY(session.has_value());

        const ReviewAnchor v1Anchor{QStringLiteral("gen_i18n_1"), kWorkerPath,
                                    session->versions[0].files[0].candidateSha256, 2, 2};
        QVERIFY(ReviewStore::saveComment(wsDir.path(), *session, v1Anchor,
                                         QStringLiteral("v1 feedback"), {}, &err));
        QVERIFY(ReviewStore::submit(wsDir.path(), *session, &err));
        QVERIFY(GenerationService::persistCandidate(wsDir.path(), QStringLiteral("gen_i18n_2"), v2,
                                                    QStringLiteral("fake"), QStringLiteral("p2"), &err));
        QVERIFY(ReviewStore::appendVersion(wsDir.path(), *session, QStringLiteral("gen_i18n_2"), v2, &err));
        const ReviewAnchor v2Anchor{QStringLiteral("gen_i18n_2"), kWorkerPath,
                                    session->versions[1].files[0].candidateSha256, 3, 4};
        QVERIFY(ReviewStore::saveComment(wsDir.path(), *session, v2Anchor,
                                         QStringLiteral("v2 draft"), {}, &err));

        CandidateReviewDialog::ReviewIntegration integration;
        integration.session = *session;
        integration.regenerate = [](const ReviewSession &, QString *) { return true; };

        CandidateReviewDialog dialog(doc, wsDir.path(), std::move(integration));
        dialog.show();

        auto *versionCombo = dialog.findChild<QComboBox *>(QStringLiteral("reviewVersionCombo"));
        auto *diffModeCombo = dialog.findChild<QComboBox *>(QStringLiteral("diffModeCombo"));
        auto *viewTabs = dialog.findChild<QTabWidget *>(QStringLiteral("reviewViewTabs"));
        auto *diffView = dialog.findChild<ReviewDiffWidget *>(QStringLiteral("reviewDiffView"));
        auto *commentsList = dialog.findChild<QListWidget *>(QStringLiteral("reviewCommentsList"));
        auto *commentEdit = dialog.findChild<QPlainTextEdit *>(QStringLiteral("commentTextEdit"));
        auto *addBtn = dialog.findChild<QPushButton *>(QStringLiteral("addCommentButton"));
        auto *editBtn = dialog.findChild<QPushButton *>(QStringLiteral("editCommentButton"));
        auto *deleteBtn = dialog.findChild<QPushButton *>(QStringLiteral("deleteCommentButton"));
        auto *submitBtn = dialog.findChild<QPushButton *>(QStringLiteral("submitReviewButton"));
        auto *banner = dialog.findChild<QLabel *>(QStringLiteral("reviewBanner"));

        diffView->selectCandidateLines(2, 3);
        commentEdit->setPlainText(QStringLiteral("Unsaved draft preserved across i18n"));

        QTranslator zhTranslator;
        QVERIFY2(zhTranslator.load(QStringLiteral(":/i18n/BlueprintEditor_zh_CN.qm")),
                 "Failed to load :/i18n/BlueprintEditor_zh_CN.qm");
        QVERIFY(QApplication::installTranslator(&zhTranslator));
        const auto removeTranslator = qScopeGuard([&] {
            QApplication::removeTranslator(&zhTranslator);
        });

        QEvent langChange(QEvent::LanguageChange);
        QApplication::sendEvent(&dialog, &langChange);
        QCoreApplication::processEvents();

        QCOMPARE(diffModeCombo->itemText(0), QStringLiteral("当前文件 vs 候选文件"));
        QCOMPARE(diffModeCombo->itemText(1), QStringLiteral("上一版本 vs 所选候选"));
        QCOMPARE(viewTabs->tabText(0), QStringLiteral("差异与行级审阅"));
        QCOMPARE(viewTabs->tabText(1), QStringLiteral("草稿编辑器"));
        QCOMPARE(addBtn->text(), QStringLiteral("添加批注"));
        QCOMPARE(editBtn->text(), QStringLiteral("编辑批注"));
        QCOMPARE(deleteBtn->text(), QStringLiteral("删除批注"));
        QCOMPARE(submitBtn->text(), QStringLiteral("提交审阅"));

        // Verify comment badges retranslated to Chinese
        QCOMPARE(commentsList->count(), 2);
        QVERIFY(commentsList->item(0)->text().contains(QStringLiteral("已过期")));
        QVERIFY(commentsList->item(0)->text().contains(QStringLiteral("已提交")));
        QVERIFY(commentsList->item(1)->text().contains(QStringLiteral("草稿")));

        // Verify unsaved draft text and line selection survived retranslation
        QCOMPARE(commentEdit->toPlainText(), QStringLiteral("Unsaved draft preserved across i18n"));
        QCOMPARE(diffView->selectedCandidateLines(), std::make_pair(2, 3));

        // Switch to historical v1 and verify Chinese banner text
        auto *next = dialog.findChild<QPushButton *>(QStringLiteral("nextPendingCandidateButton"));
        QVERIFY(next && next->isEnabled());
        const QString latestLabel = next->text();
        versionCombo->setCurrentIndex(0);
        QVERIFY(banner->isVisible());
        QVERIFY(banner->text().contains(QStringLiteral("只读")));
        QVERIFY(!next->isEnabled());
        QCOMPARE(next->text(), QStringLiteral("下一份待审文件"));
        versionCombo->setCurrentIndex(1);
        QCOMPARE(next->text(), latestLabel);
        QVERIFY(next->isEnabled());
    }

    // 7. MainWindow Blueprint v2 smoke: open/compile -> generate -> comment -> submit ->
    //    cancel & retry -> regenerate in place -> restart -> resume -> external disk edit guard -> clean accept
    void mainWindowBlueprintV2ReviewRegenerateAndResumeSmoke()
    {
        const QString nodeExe = QStringLiteral(V2_NODE_EXECUTABLE);
        const QString readerEntry = QStringLiteral(V2_READER_ENTRY);
        const QString fixtureBlueprint = v2FixturePath(QStringLiteral("blueprint.json"));
        const QString fixtureTrust = v2FixturePath(QStringLiteral("trust.json"));
        const QString fixtureCompute = v2FixturePath(QStringLiteral("candidates/compute.cpp"));

        if (nodeExe.isEmpty() || !QFileInfo::exists(nodeExe)) {
            QSKIP("Node executable unavailable for Blueprint v2 test");
        }
        if (!QFileInfo::exists(readerEntry)) {
            QSKIP("Blueprint v2 reader entry point unavailable");
        }
        if (!QFileInfo::exists(fixtureBlueprint) || !QFileInfo::exists(fixtureTrust)
            || !QFileInfo::exists(fixtureCompute)) {
            QSKIP("Blueprint v2 generation fixture files unavailable");
        }

        QTemporaryDir projectDir;
        QTemporaryDir workspaceDir;
        QVERIFY(projectDir.isValid() && workspaceDir.isValid());

        const QByteArray originalBlueprint = readBytes(fixtureBlueprint);
        QVERIFY(!originalBlueprint.isEmpty());
        QVERIFY(writeBytes(projectDir.filePath(QStringLiteral("blueprint.json")), originalBlueprint));

        const QString computeRelPath = QStringLiteral("src/modules/compute/implementation/compute.cpp");
        const QString baseComputeCode = QString::fromUtf8(readBytes(fixtureCompute));
        QVERIFY(!baseComputeCode.isEmpty());
        const QString v1ComputeCode = QStringLiteral("// v2-review candidate v1\n") + baseComputeCode;
        const QString v2ComputeCode = QStringLiteral("// v2-review candidate v2\n") + baseComputeCode;

        auto makeV2Response = [&](const QString &summary, const QString &code) {
            return QJsonObject{
                {QStringLiteral("nodeId"), QStringLiteral("compute")},
                {QStringLiteral("summary"), summary},
                {QStringLiteral("files"), QJsonArray{
                    QJsonObject{
                        {QStringLiteral("path"), computeRelPath},
                        {QStringLiteral("content"), code},
                    },
                }},
            };
        };

        auto openAndCompileV2 = [&](MainWindow &w) -> bool {
            w.setLanguage(QStringLiteral("en"));
            w.setV2ReaderConfiguration(nodeExe, readerEntry, 20000);
            w.show();
            QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
            QSignalSpy compiled(&w, &MainWindow::v2CompileFinished);
            w.openV2Project(projectDir.path(), fixtureTrust);
            if (!waitForCondition([&] { return loaded.size() >= 1; }, 30000)) {
                return false;
            }
            if (!loaded.constFirst().at(0).toBool()) {
                return false;
            }
            w.findChild<QLineEdit *>(QStringLiteral("workspacePathEdit"))->setText(workspaceDir.path());
            if (!waitForCondition([&] { return compiled.size() >= 1; }, 30000)) {
                return false;
            }
            return compiled.constFirst().at(0).toBool() && w.isV2GenerationAvailable();
        };

        // Session 1: Generate v1 -> comment -> submit -> cancel regen -> retry regen -> complete v2 in place -> close
        {
            DeferredFakeClient *activeClient = nullptr;
            MainWindow window([&](const AiProviderSettings &, QObject *parent) {
                activeClient = new DeferredFakeClient(parent);
                return activeClient;
            });
            QVERIFY2(openAndCompileV2(window), qPrintable(window.v2CompileError()));

            v2SelectSourceIndex(window, 1); // compute node
            auto *generateAction = window.findChild<QAction *>(QStringLiteral("generateSelectedNodeAction"));
            QVERIFY(generateAction && generateAction->isEnabled());
            generateAction->trigger();
            QVERIFY(activeClient != nullptr);

            activeClient->emitJsonResponse(makeV2Response(QStringLiteral("v2 compute v1"), v1ComputeCode));
            QVERIFY(waitForCondition([&] { return window.findChild<CandidateReviewDialog *>() != nullptr; }, 10000));

            QPointer<CandidateReviewDialog> dlgPtr = window.findChild<CandidateReviewDialog *>();
            QVERIFY(dlgPtr != nullptr);

            auto *versionCombo = dlgPtr->findChild<QComboBox *>(QStringLiteral("reviewVersionCombo"));
            auto *commentEdit = dlgPtr->findChild<QPlainTextEdit *>(QStringLiteral("commentTextEdit"));
            auto *addBtn = dlgPtr->findChild<QPushButton *>(QStringLiteral("addCommentButton"));
            auto *submitBtn = dlgPtr->findChild<QPushButton *>(QStringLiteral("submitReviewButton"));
            auto *cancelRegenBtn = dlgPtr->findChild<QPushButton *>(QStringLiteral("cancelRegenerationButton"));
            auto *retryBtn = dlgPtr->findChild<QPushButton *>(QStringLiteral("retryRegenerationButton"));
            QVERIFY(versionCombo && commentEdit && addBtn && submitBtn && cancelRegenBtn && retryBtn);

            commentEdit->setPlainText(QStringLiteral("Add v2 marker header comment"));
            addBtn->click();
            QVERIFY(submitBtn->isEnabled());

            DeferredFakeClient *v1Client = activeClient;
            submitBtn->click();
            QVERIFY(dlgPtr->isRegenerating());
            QVERIFY(activeClient != nullptr && activeClient != v1Client);
            QVERIFY(activeClient->lastRequest.prompt.contains(QStringLiteral("Add v2 marker header comment")));

            // Cancel in-flight regeneration -> retry -> succeed in place
            QVERIFY(cancelRegenBtn->isEnabled());
            cancelRegenBtn->click();
            QVERIFY(!dlgPtr->isRegenerating());
            QVERIFY(retryBtn->isVisible() && retryBtn->isEnabled());

            DeferredFakeClient *cancelledClient = activeClient;
            retryBtn->click();
            QVERIFY(dlgPtr->isRegenerating());
            QVERIFY(activeClient != nullptr && activeClient != cancelledClient);

            activeClient->emitJsonResponse(makeV2Response(QStringLiteral("v2 compute v2"), v2ComputeCode));
            QCOMPARE(window.findChild<CandidateReviewDialog *>(), dlgPtr.data());
            QVERIFY(!dlgPtr->isRegenerating());
            QCOMPARE(versionCombo->count(), 2);
            QCOMPARE(versionCombo->currentIndex(), 1);

            // Protected paths intact and formal compute.cpp not written yet
            QCOMPARE(readBytes(projectDir.filePath(QStringLiteral("blueprint.json"))), originalBlueprint);
            QVERIFY(QFileInfo::exists(workspaceDir.filePath(QStringLiteral("generated-project/src/contracts/source-blueprint.json"))));
            QVERIFY(!QFileInfo::exists(workspaceDir.filePath(QStringLiteral("generated-project/") + computeRelPath)));

            // Close without accepting -> v2 stays pending & resumable
            dlgPtr->reject();
            QTRY_VERIFY(!window.findChild<CandidateReviewDialog *>());
        }

        // Session 2: Fresh MainWindow -> resume -> external disk edit to blueprint.json blocks accept
        {
            MainWindow window2;
            QVERIFY2(openAndCompileV2(window2), qPrintable(window2.v2CompileError()));
            v2SelectSourceIndex(window2, 1);

            auto *resumeAction = window2.findChild<QAction *>(QStringLiteral("resumeReviewAction"));
            QVERIFY(resumeAction && resumeAction->isEnabled());
            resumeAction->trigger();

            QPointer<CandidateReviewDialog> resumed = window2.findChild<CandidateReviewDialog *>();
            QVERIFY(resumed != nullptr);
            auto *versionCombo = resumed->findChild<QComboBox *>(QStringLiteral("reviewVersionCombo"));
            auto *commentsList = resumed->findChild<QListWidget *>(QStringLiteral("reviewCommentsList"));
            auto *acceptBtn = resumed->findChild<QPushButton *>(QStringLiteral("acceptCandidateButton"));
            QCOMPARE(versionCombo->count(), 2);
            QCOMPARE(commentsList->count(), 1);
            QVERIFY(commentsList->item(0)->text().contains(QStringLiteral("Outdated")));

            // Mutate blueprint.json on disk -> context guard invalidates and blocks accept
            QVERIFY(writeBytes(projectDir.filePath(QStringLiteral("blueprint.json")), originalBlueprint + "\n"));
            acceptBtn->click();
            QVERIFY(!QFileInfo::exists(workspaceDir.filePath(QStringLiteral("generated-project/") + computeRelPath)));
            QVERIFY(!acceptBtn->isEnabled());

            resumed->reject();
            QTRY_VERIFY(!window2.findChild<CandidateReviewDialog *>());
        }

        // Restore original blueprint.json -> Session 3: Clean resume & accept v2 successfully
        QVERIFY(writeBytes(projectDir.filePath(QStringLiteral("blueprint.json")), originalBlueprint));
        {
            MainWindow window3;
            QVERIFY2(openAndCompileV2(window3), qPrintable(window3.v2CompileError()));
            v2SelectSourceIndex(window3, 1);

            auto *resumeAction = window3.findChild<QAction *>(QStringLiteral("resumeReviewAction"));
            QVERIFY(resumeAction && resumeAction->isEnabled());
            resumeAction->trigger();

            QPointer<CandidateReviewDialog> resumed = window3.findChild<CandidateReviewDialog *>();
            QVERIFY(resumed != nullptr);
            auto *acceptBtn = resumed->findChild<QPushButton *>(QStringLiteral("acceptCandidateButton"));
            QVERIFY(acceptBtn && acceptBtn->isEnabled());
            acceptBtn->click();

            QCOMPARE(readBytes(workspaceDir.filePath(QStringLiteral("generated-project/") + computeRelPath)),
                     v2ComputeCode.toUtf8());

            resumed->reject();
            QTRY_VERIFY(!window3.findChild<CandidateReviewDialog *>());
        }
    }
};

QTEST_MAIN(P2cReviewUiTest)
#include "tst_p2c_review_ui.moc"
