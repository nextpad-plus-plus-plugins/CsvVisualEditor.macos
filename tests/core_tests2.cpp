// Core tests, part 2: row edit model, batch deletion, structural apply,
// encoding representability/policy, clipboard, transforms, cell codec,
// natural text editing, numeric values, data views, profiles, policies.
#include "../src/core/CsvApply.h"
#include "../src/core/CsvClipboard.h"
#include "../src/core/CsvCore.h"
#include "../src/core/CsvEdit.h"
#include "../src/core/CsvTable.h"
#include "../src/core/CsvText.h"
#include "../src/core/CsvUtf8.h"
#include "minitest.h"

using namespace csv;

namespace {

const std::string kBom2 = "\xEF\xBB\xBF";

ActiveDocumentSnapshot snapshot2(const std::string &text,
                                 const std::string &path = "/Synthetic/rows.csv",
                                 int codePage = 65001, long long caret = 0,
                                 long long anchor = 0) {
    return ActiveDocumentSnapshot::create(path, text, static_cast<long long>(text.size()),
                                          codePage, caret, anchor, false, 0);
}

struct ModelContext {
    ActiveDocumentSnapshot snapshot;
    CsvParseResult parseResult;
    CsvTableProjection projection;
    std::shared_ptr<CsvEditSession> session;
    std::shared_ptr<CsvRowEditModel> model;
    std::string source;
};

ModelContext makeModel(const std::string &text,
                       CsvHeaderMode headerMode = CsvHeaderMode::FirstRecord,
                       const std::string &path = "/Synthetic/rows.csv", long long caret = 0,
                       long long anchor = 0) {
    ModelContext context{snapshot2(text, path, 65001, caret, anchor),
                         CsvParser::parse(text, CsvDialect::create(',', '"', headerMode)),
                         {},
                         nullptr,
                         nullptr,
                         text};
    CsvTableProjectionOptions options;
    options.headerMode = headerMode;
    context.projection = CsvTableProjector::create(context.parseResult, options);
    context.session =
        CsvEditSession::create(context.snapshot, context.parseResult, context.projection);
    context.model = CsvRowEditModel::create(context.snapshot, context.parseResult,
                                            context.session, context.projection);
    return context;
}

std::vector<CsvEditRowId> visibleIds(const CsvRowEditModel &model) {
    std::vector<CsvEditRowId> ids;
    for (const auto &row : model.getVisibleRows()) ids.push_back(row.id);
    return ids;
}

std::vector<int> sourceIndexesOf(const std::vector<CsvTableRow> &rows) {
    std::vector<int> out;
    for (const auto &row : rows) out.push_back(row.sourceRecordIndex);
    return out;
}

}  // namespace

// ───────────────────────────── CsvRowEditModel ──────────────────────────────

TEST(model_header_mode_excludes_header) {
    auto context = makeModel("Name,Age\nAlice,30\nBob,40");
    auto rows = context.model->getVisibleRows();
    CHECK(context.model->visibleRowCount() == 2);
    CHECK(rows[0].sourceRecordIndex() == 1);
    CHECK(rows[1].sourceRecordIndex() == 2);
    CHECK(!rows[0].isInserted());
    CHECK(!context.model->isDirty());
}

TEST(model_no_header_mode_includes_first_record) {
    auto context = makeModel("Alice,30\nBob,40", CsvHeaderMode::NoHeader);
    auto rows = context.model->getVisibleRows();
    CHECK(rows[0].sourceRecordIndex() == 0);
    CHECK(rows[1].sourceRecordIndex() == 1);
}

TEST(model_unchanged_preview_exact) {
    const std::string source = kBom2 + "A,B\r\n1,2\n3,4\r";
    auto context = makeModel(source);
    auto preview = context.model->createPreview();
    CHECK(!preview.hasChanges());
    CHECK(preview.text == source);
    CHECK(preview.contentSha256 == context.snapshot.contentSha256);
}

TEST(model_append_row_padding_and_identity) {
    auto context = makeModel("Name,Age,City\nAlice,30,Budapest");
    std::vector<std::string> bob = {"Bob", "40"};
    auto first = context.model->appendRow(&bob);
    auto second = context.model->appendRow();
    auto rows = context.model->getVisibleRows();
    CHECK(first.isInserted());
    CHECK(second.isInserted());
    CHECK(first != second);
    CHECK(context.model->visibleRowCount() == 3);
    CHECK(context.model->insertedRowCount() == 2);
    CHECK(context.model->changedRowCount() == 2);
    CHECK(context.model->isDirty());
    CHECK((rows[1].values == std::vector<std::string>{"Bob", "40", ""}));
    CHECK((rows[2].values == std::vector<std::string>{"", "", ""}));
}

TEST(model_append_boundary_separators) {
    {
        auto context = makeModel("A,B\n1,2");
        std::vector<std::string> row = {"3", "4"};
        context.model->appendRow(&row);
        CHECK(context.model->createPreview().text == "A,B\n1,2\n3,4");
    }
    {
        auto context = makeModel("A,B\r\n1,2\r\n");
        std::vector<std::string> row = {"3", "4"};
        context.model->appendRow(&row);
        CHECK(context.model->createPreview().text == "A,B\r\n1,2\r\n3,4\r\n");
    }
    {
        auto context = makeModel("A,B");
        std::vector<std::string> row = {"1", "2"};
        context.model->appendRow(&row);
        CHECK(context.model->createPreview().text == "A,B\r\n1,2");
    }
    {
        auto context = makeModel("A,B\n");
        std::vector<std::string> row = {"1", "2"};
        context.model->appendRow(&row);
        CHECK(context.model->createPreview().text == "A,B\n1,2\n");
    }
}

TEST(model_insert_before_after_stable_order) {
    auto context = makeModel("Name\nAlpha\nGamma");
    auto sourceRows = context.model->getVisibleRows();
    std::vector<std::string> beta = {"Beta"};
    std::vector<std::string> delta = {"Delta"};
    auto beforeGamma = context.model->insertRowBefore(sourceRows[1].id, &beta);
    auto afterGamma = context.model->insertRowAfter(sourceRows[1].id, &delta);
    auto rows = context.model->getVisibleRows();
    CHECK(rows.size() == 4);
    CHECK(rows[0].id == sourceRows[0].id);
    CHECK(rows[1].id == beforeGamma);
    CHECK(rows[2].id == sourceRows[1].id);
    CHECK(rows[3].id == afterGamma);
    CHECK(rows[0].values[0] == "Alpha");
    CHECK(rows[1].values[0] == "Beta");
    CHECK(rows[2].values[0] == "Gamma");
    CHECK(rows[3].values[0] == "Delta");
}

TEST(model_insert_mixed_separator_document) {
    auto context = makeModel("Name\r\nAlpha\nOmega\r");
    auto alphaId = context.model->getVisibleRows()[0].id;
    std::vector<std::string> beta = {"Beta"};
    context.model->insertRowAfter(alphaId, &beta);
    CHECK(context.model->createPreview().text == "Name\r\nAlpha\nBeta\r\nOmega\r");
}

TEST(model_inserted_fields_quoted) {
    auto context = makeModel("A,B\n1,2");
    std::vector<std::string> row = {" x ", "a,b"};
    context.model->appendRow(&row);
    CHECK(context.model->createPreview().text == "A,B\n1,2\n\" x \",\"a,b\"");
}

TEST(model_delete_restore_source_row) {
    auto context = makeModel("Name\nAlpha\nBeta");
    auto betaId = context.model->getVisibleRows()[1].id;
    CHECK(context.model->deleteRow(betaId));
    CHECK(!context.model->deleteRow(betaId));
    CHECK(context.model->visibleRowCount() == 1);
    CHECK(context.model->deletedRowCount() == 1);
    CHECK(context.model->getRow(betaId).isDeleted);
    CHECK(context.model->restoreDeletedRow(betaId));
    CHECK(!context.model->restoreDeletedRow(betaId));
    CHECK(context.model->visibleRowCount() == 2);
    CHECK(!context.model->isDirty());
}

TEST(model_delete_preserves_separators) {
    {
        auto context = makeModel("Name\r\nAlpha\nBeta");
        context.model->deleteRow(context.model->getVisibleRows()[0].id);
        CHECK(context.model->createPreview().text == "Name\r\nBeta");
    }
    {
        auto context = makeModel("Name\r\nAlpha\nBeta\rOmega");
        context.model->deleteRow(context.model->getVisibleRows()[1].id);
        CHECK(context.model->createPreview().text == "Name\r\nAlpha\nOmega");
    }
    {
        auto context = makeModel("Name\nAlpha\nBeta");
        context.model->deleteRow(context.model->getVisibleRows()[1].id);
        CHECK(context.model->createPreview().text == "Name\nAlpha");
    }
    {
        auto context = makeModel("Name\r\nAlpha\nBeta\r\n");
        context.model->deleteRow(context.model->getVisibleRows()[1].id);
        CHECK(context.model->createPreview().text == "Name\r\nAlpha\r\n");
    }
}

TEST(model_delete_all_data_rows) {
    struct Case {
        std::string source;
        std::string expected;
    };
    for (const auto &c :
         std::vector<Case>{{"Name\nAlpha", "Name"}, {"Name\nAlpha\n", "Name\n"}}) {
        auto context = makeModel(c.source);
        for (const auto &row : context.model->getVisibleRows()) context.model->deleteRow(row.id);
        CHECK(context.model->createPreview().text == c.expected);
    }
    auto bomContext = makeModel(kBom2 + "Alpha\nBeta\n", CsvHeaderMode::NoHeader);
    for (const auto &row : bomContext.model->getVisibleRows()) bomContext.model->deleteRow(row.id);
    CHECK(bomContext.model->createPreview().text == kBom2);
}

TEST(model_delete_inserted_row_cancels) {
    auto context = makeModel("Name\nAlpha");
    std::vector<std::string> beta = {"Beta"};
    auto insertedId = context.model->appendRow(&beta);
    CHECK(context.model->deleteRow(insertedId));
    CHECK(!context.model->isDirty());
    CHECK(context.model->insertedRowCount() == 0);
    CHECK(context.model->visibleRowCount() == 1);
    CHECK_THROWS(context.model->getRow(insertedId));
    CHECK_THROWS(context.model->restoreDeletedRow(insertedId));
}

TEST(model_set_cell_value_source_and_inserted) {
    auto context = makeModel("A,B\n1,2");
    auto sourceId = context.model->getVisibleRows()[0].id;
    std::vector<std::string> inserted = {"3", "4"};
    auto insertedId = context.model->appendRow(&inserted);
    CHECK(context.model->setCellValue(sourceId, 1, "changed"));
    CHECK(context.model->setCellValue(insertedId, 0, "inserted"));
    CHECK(!context.model->setCellValue(insertedId, 0, "inserted"));
    CHECK(context.model->getRow(sourceId).values[1] == "changed");
    CHECK(context.model->getRow(insertedId).values[0] == "inserted");
    CHECK(context.model->changedCellCount() == 1);
    CHECK(context.model->changedRowCount() == 2);
}

TEST(model_combined_minimal_preview) {
    auto context = makeModel("A,B\n1,2\n3,4");
    auto rows = context.model->getVisibleRows();
    context.model->setCellValue(rows[0].id, 1, "x,y");
    context.model->deleteRow(rows[1].id);
    std::vector<std::string> inserted = {"5", "6"};
    context.model->appendRow(&inserted);
    auto preview = context.model->createPreview();
    CHECK(preview.text == "A,B\n1,\"x,y\"\n5,6");
    CHECK(preview.changedCellCount == 1);
    CHECK(preview.changedRowCount == 3);
    CHECK(preview.insertedRowCount == 1);
    CHECK(preview.deletedRowCount == 1);
}

TEST(model_edited_then_deleted_row_counts_once) {
    auto context = makeModel("A,B\n1,2");
    auto rowId = context.model->getVisibleRows()[0].id;
    context.model->setCellValue(rowId, 1, "changed");
    context.model->deleteRow(rowId);
    CHECK(context.model->changedCellCount() == 1);
    CHECK(context.model->changedRowCount() == 1);
    CHECK(context.model->createPreview().text == "A,B");
}

TEST(model_padded_extension_in_structural_preview) {
    auto context = makeModel("A,B\n1\n2,3,4");
    auto firstDataId = context.model->getVisibleRows()[0].id;
    context.model->setCellValue(firstDataId, 2, "z");
    CHECK(context.model->createPreview().text == "A,B\n1,,z\n2,3,4");
}

TEST(model_revert_all_restores_everything) {
    const std::string source = "Name\r\nAlpha\nBeta\rGamma";
    auto context = makeModel(source);
    auto baseline = context.model->getVisibleRows();
    context.model->setCellValue(baseline[0].id, 0, "Changed");
    std::vector<std::string> inserted = {"Inserted"};
    context.model->insertRowAfter(baseline[0].id, &inserted);
    context.model->deleteRow(baseline[1].id);
    CHECK(context.model->isDirty());
    CHECK(context.model->revertAll());
    CHECK(!context.model->revertAll());
    CHECK(!context.model->isDirty());
    CHECK(context.model->insertedRowCount() == 0);
    CHECK(context.model->deletedRowCount() == 0);
    CHECK(context.model->createPreview().text == source);
    CHECK(visibleIds(*context.model).size() == baseline.size());
}

TEST(model_deleted_row_cannot_anchor_or_edit) {
    auto context = makeModel("Name\nAlpha\nBeta");
    auto betaId = context.model->getVisibleRows()[1].id;
    context.model->deleteRow(betaId);
    std::vector<std::string> row = {"X"};
    CHECK_THROWS(context.model->setCellValue(betaId, 0, "Changed"));
    CHECK_THROWS(context.model->insertRowBefore(betaId, &row));
    CHECK_THROWS(context.model->insertRowAfter(betaId, &row));
}

TEST(model_inserted_values_copied_and_bounded) {
    auto context = makeModel("A,B\n1,2");
    std::vector<std::string> values = {"x", "y"};
    auto insertedId = context.model->appendRow(&values);
    values[0] = "external mutation";
    CHECK(context.model->getRow(insertedId).values[0] == "x");
    std::vector<std::string> tooMany = {"1", "2", "3"};
    CHECK_THROWS(context.model->appendRow(&tooMany));
}

TEST(model_empty_csv_rejects_insertion) {
    auto context = makeModel("", CsvHeaderMode::NoHeader);
    CHECK(context.model->columnCount() == 0);
    CHECK_THROWS(context.model->appendRow());
}

// ───────────────────────────── Batch deletion ───────────────────────────────

TEST(batch_empty_request_is_noop) {
    auto context = makeModel("Name\nAlpha\nBeta");
    auto result = deleteRows(*context.model, {});
    CHECK(!result.hasChanges());
    CHECK(result.targetRowCount == 0);
    CHECK(result.remainingVisibleRowCount == 2);
    CHECK(context.model->createPreview().text == context.source);
}

TEST(batch_duplicates_and_order_do_not_matter) {
    const std::string source = "Name\nAlpha\nBeta\nGamma\nDelta";
    auto first = makeModel(source);
    auto second = makeModel(source);
    auto firstRows = first.model->getVisibleRows();
    auto secondRows = second.model->getVisibleRows();
    auto firstResult =
        deleteRows(*first.model, {firstRows[3].id, firstRows[0].id, firstRows[3].id});
    auto secondResult = deleteRows(*second.model, {secondRows[0].id, secondRows[3].id});
    CHECK(firstResult.targetRowCount == 2);
    CHECK(firstResult.deletedSourceRowCount == 2);
    CHECK(firstResult.cancelledInsertedRowCount == 0);
    CHECK(first.model->createPreview().text == "Name\nBeta\nGamma");
    CHECK(second.model->createPreview().text == first.model->createPreview().text);
    CHECK(secondResult.deletedSourceRowCount == firstResult.deletedSourceRowCount);
}

TEST(batch_mixed_source_and_inserted) {
    auto context = makeModel("Name\nAlpha\nBeta\nGamma");
    auto sourceRows = context.model->getVisibleRows();
    std::vector<std::string> inserted1 = {"Inserted-1"};
    std::vector<std::string> inserted2 = {"Inserted-2"};
    auto insertedAfterAlpha = context.model->insertRowAfter(sourceRows[0].id, &inserted1);
    auto insertedAtEnd = context.model->appendRow(&inserted2);
    auto result = deleteRows(*context.model,
                             {insertedAtEnd, sourceRows[1].id, insertedAfterAlpha});
    CHECK(result.hasChanges());
    CHECK(result.targetRowCount == 3);
    CHECK(result.deletedSourceRowCount == 1);
    CHECK(result.cancelledInsertedRowCount == 2);
    CHECK(result.remainingVisibleRowCount == 2);
    CHECK(context.model->createPreview().text == "Name\nAlpha\nGamma");
}

TEST(batch_invalid_identity_leaves_model_unchanged) {
    const std::string source = "Name\nAlpha\nBeta";
    auto context = makeModel(source);
    auto validId = context.model->getVisibleRows()[0].id;
    auto other = makeModel("Name\nAlpha\nBeta\nGamma");
    auto unknownId = other.model->getVisibleRows()[2].id;
    CHECK_THROWS(deleteRows(*context.model, {validId, unknownId}));
    CHECK(!context.model->isDirty());
    CHECK(context.model->visibleRowCount() == 2);
    CHECK(context.model->createPreview().text == source);
}

TEST(batch_already_deleted_rows_idempotent) {
    auto context = makeModel("Name\nAlpha\nBeta");
    auto rows = context.model->getVisibleRows();
    CHECK(context.model->deleteRow(rows[0].id));
    auto result = deleteRows(*context.model, {rows[0].id, rows[1].id});
    CHECK(result.targetRowCount == 2);
    CHECK(result.deletedSourceRowCount == 1);
    CHECK(result.remainingVisibleRowCount == 0);
    CHECK(context.model->deletedRowCount() == 2);
    CHECK(context.model->createPreview().text == "Name");
}

TEST(batch_revert_all_restores_baseline) {
    const std::string source = "Name\r\nAlpha\nBeta\rGamma\r\n";
    auto context = makeModel(source);
    auto baselineRows = context.model->getVisibleRows();
    std::vector<std::string> inserted = {"Inserted"};
    auto insertedId = context.model->insertRowAfter(baselineRows[0].id, &inserted);
    auto result = deleteRows(*context.model,
                             {baselineRows[0].id, baselineRows[2].id, insertedId});
    CHECK(result.deletedSourceRowCount == 2);
    CHECK(result.cancelledInsertedRowCount == 1);
    CHECK(context.model->revertAll());
    CHECK(context.model->createPreview().text == source);
}

TEST(batch_mixed_separators_remain_stable) {
    auto context = makeModel("Name\r\nAlpha\nBeta\rGamma\r\n");
    auto rows = context.model->getVisibleRows();
    auto result = deleteRows(*context.model, {rows[2].id, rows[0].id});
    CHECK(result.deletedSourceRowCount == 2);
    CHECK(context.model->createPreview().text == "Name\r\nBeta\r\n");
}

// ─────────────────────────── Structural apply ───────────────────────────────

namespace {
class RecordingTarget2 : public IEditorReplacementTarget {
public:
    std::vector<std::string> calls;
    long long replacementByteLength = 13;
    void beginUndoAction() override { calls.push_back("BeginUndoAction"); }
    long long replaceWholeDocument(const std::string &text) override {
        calls.push_back("ReplaceWholeDocument:" + text);
        return replacementByteLength;
    }
    void setSelection(long long anchor, long long caret) override {
        calls.push_back("SetSelection:" + std::to_string(anchor) + ":" + std::to_string(caret));
    }
    void endUndoAction() override { calls.push_back("EndUndoAction"); }
};
}  // namespace

TEST(structural_apply_ready_single_undo) {
    auto context = makeModel("A,B\r\n1,2\n3,4\r\n", CsvHeaderMode::FirstRecord,
                             "/Data/sample.csv", /*caret*/ 99, /*anchor*/ 3);
    auto rows = context.model->getVisibleRows();
    context.model->setCellValue(rows[0].id, 1, "x,y");
    context.model->deleteRow(rows[1].id);
    std::vector<std::string> inserted = {"5", "6"};
    context.model->appendRow(&inserted);
    const std::string expectedText = "A,B\r\n1,\"x,y\"\n5,6\r\n";
    RecordingTarget2 target;
    target.replacementByteLength = static_cast<long long>(expectedText.size());
    auto plan = context.model->createApplyPlan(context.snapshot);
    auto result = CsvEditorApplyCoordinator::execute(*context.model, context.snapshot, target);
    CHECK(plan.isReady());
    CHECK(plan.replacementText == expectedText);
    CHECK(result.status == CsvEditorApplyStatus::Applied);
    CHECK(result.selectionRestored);
    CHECK(result.changedCellCount == 1);
    CHECK(result.changedRecordCount == 3);
    CHECK(result.insertedRowCount == 1);
    CHECK(result.deletedRowCount == 1);
    CHECK((target.calls == std::vector<std::string>{
                               "BeginUndoAction", "ReplaceWholeDocument:" + expectedText,
                               "SetSelection:3:" + std::to_string(expectedText.size()),
                               "EndUndoAction"}));
}

TEST(structural_conflicts_do_not_call_editor) {
    auto context = makeModel("A,B\n1,2\n3,4");
    std::vector<std::string> inserted = {"5", "6"};
    context.model->appendRow(&inserted);
    auto current = snapshot2("A,B\n1,external\n3,4", "/Synthetic/rows.csv");
    RecordingTarget2 target;
    auto result = CsvEditorApplyCoordinator::execute(*context.model, current, target);
    CHECK(result.status == CsvEditorApplyStatus::ContentChanged);
    CHECK(result.insertedRowCount == 1);
    CHECK(result.changedRecordCount == 1);
    CHECK(target.calls.empty());
}

// ───────────────────────────── Encoding ─────────────────────────────────────

TEST(encoding_profiles_explicit) {
    const auto &profiles = CsvEncodingProfiles::supported();
    CHECK(profiles.size() == 4);
    CHECK(profiles[0].codePage == 65001 && profiles[0].webName == "utf-8");
    CHECK(profiles[1].codePage == 20127 && profiles[1].webName == "us-ascii");
    CHECK(profiles[2].codePage == 1250 && profiles[2].webName == "windows-1250");
    CHECK(profiles[3].codePage == 1252 && profiles[3].webName == "windows-1252");
}

TEST(encoding_utf8_roundtrip) {
    const std::string text = "A,B\r\nÁrvíztűrő tükörfúrógép,東京 😀\n";
    auto result = CsvEncodingRepresentability::evaluate(65001, text);
    CHECK(result.status == CsvEncodingRepresentabilityStatus::ExactRoundTrip);
    CHECK(result.isExact());
    CHECK(result.encodingWebName == "utf-8");
    CHECK(result.encodedByteCount == static_cast<long long>(text.size()));
}

TEST(encoding_ascii_roundtrip_and_reject) {
    const std::string ascii = "Name,Value\r\nAlpha,123\n";
    auto ok = CsvEncodingRepresentability::evaluate(20127, ascii);
    CHECK(ok.isExact());
    CHECK(ok.encodedByteCount == static_cast<long long>(ascii.size()));
    auto bad = CsvEncodingRepresentability::evaluate(20127, "Árvíztűrő");
    CHECK(bad.status == CsvEncodingRepresentabilityStatus::TextNotRepresentable);
    CHECK(!bad.encodedByteCount.has_value());
}

TEST(encoding_windows1250_hungarian) {
    const std::string text = "Név;Megjegyzés\r\nÁrvíztűrő tükörfúrógép;\"idézet\"\n";
    auto result = CsvEncodingRepresentability::evaluate(1250, text);
    CHECK(result.isExact());
    CHECK(result.encodingWebName == "windows-1250");
    // One byte per code point in the single-byte encoding.
    CHECK(result.encodedByteCount == static_cast<long long>(utf16Length(text)));
    auto cjk = CsvEncodingRepresentability::evaluate(1250, "東京 😀");
    CHECK(cjk.status == CsvEncodingRepresentabilityStatus::TextNotRepresentable);
}

TEST(encoding_windows1252_western) {
    const std::string text = "Café,€,–,naïve\r\n";
    auto result = CsvEncodingRepresentability::evaluate(1252, text);
    CHECK(result.isExact());
    CHECK(result.encodingWebName == "windows-1252");
    CHECK(result.encodedByteCount == static_cast<long long>(utf16Length(text)));
    auto cjk = CsvEncodingRepresentability::evaluate(1252, "東京");
    CHECK(cjk.status == CsvEncodingRepresentabilityStatus::TextNotRepresentable);
}

TEST(encoding_unsupported_code_pages) {
    for (int codePage : {0, 932}) {
        auto result = CsvEncodingRepresentability::evaluate(codePage, "secret-value");
        CHECK(result.status == CsvEncodingRepresentabilityStatus::UnsupportedCodePage);
        CHECK(result.codePage == codePage);
        CHECK(result.encodingWebName.empty());
        CHECK(!result.encodedByteCount.has_value());
    }
}

TEST(encoding_utf8_rejects_invalid_bytes) {
    // An unpaired-surrogate (CESU-8) byte sequence is invalid UTF-8 input.
    const std::string invalid = std::string("A") + "\xED\xA0\x80" + "B";
    auto result = CsvEncodingRepresentability::evaluate(65001, invalid);
    CHECK(result.status == CsvEncodingRepresentabilityStatus::TextNotRepresentable);
}

TEST(encoding_empty_text_roundtrips) {
    for (int codePage : {65001, 20127, 1250, 1252}) {
        auto result = CsvEncodingRepresentability::evaluate(codePage, "");
        CHECK(result.isExact());
        CHECK(result.encodedByteCount == 0);
    }
}

TEST(encoding_policy_utf8only) {
    auto ready = CsvEncodingApplyPolicy::utf8Only().evaluate(65001, "A,B\nÁrvíztűrő,東京\n");
    CHECK(ready.status == CsvEncodingApplyPreflightStatus::Ready);
    CHECK(ready.isReady());
    CHECK(ready.representability.has_value());
    CHECK(ready.encodedByteCount.value_or(0) > 0);

    struct Case {
        int codePage;
        std::string webName;
    };
    for (const auto &c : std::vector<Case>{{20127, "us-ascii"},
                                           {1250, "windows-1250"},
                                           {1252, "windows-1252"}}) {
        auto result = CsvEncodingApplyPolicy::utf8Only().evaluate(c.codePage, "A,B\n1,2");
        CHECK(result.status == CsvEncodingApplyPreflightStatus::HostWriteNotEnabled);
        CHECK(result.encodingWebName == c.webName);
        CHECK(!result.representability.has_value());
    }
    auto unsupported = CsvEncodingApplyPolicy::utf8Only().evaluate(932, "A,B\n1,2");
    CHECK(unsupported.status == CsvEncodingApplyPreflightStatus::UnsupportedCodePage);
}

TEST(encoding_policy_custom) {
    auto policy = CsvEncodingApplyPolicy::create({65001, 1250});
    auto result = policy.evaluate(1250, "Árvíztűrő tükörfúrógép");
    CHECK(result.isReady());
    CHECK((policy.hostWriteEnabledCodePages() == std::vector<int>{1250, 65001}));
    auto blocked = CsvEncodingApplyPolicy::create({1250}).evaluate(1250, "東京");
    CHECK(blocked.status == CsvEncodingApplyPreflightStatus::TextNotRepresentable);
    CHECK_THROWS(CsvEncodingApplyPolicy::create({65001, 932}));
    auto deduplicated = CsvEncodingApplyPolicy::create({1250, 65001, 1250});
    CHECK((deduplicated.hostWriteEnabledCodePages() == std::vector<int>{1250, 65001}));
}

TEST(encoding_apply_blocks_before_editor) {
    auto context = makeModel("A,B\n1,2", CsvHeaderMode::FirstRecord, "/Synthetic/encoding.csv");
    auto rows = context.model->getVisibleRows();
    context.model->setCellValue(rows[0].id, 1, "Árvíztűrő tükörfúrógép");
    // The snapshot claims code page 1250; the default policy only allows UTF-8.
    auto legacy = ActiveDocumentSnapshot::create("/Synthetic/encoding.csv", context.source,
                                                 static_cast<long long>(context.source.size()),
                                                 1250, 3, 1, false, 0);
    // Rebuild the model against the 1250 snapshot so only the policy differs.
    auto parse = CsvParser::parse(context.source,
                                  CsvDialect::create(',', '"', CsvHeaderMode::FirstRecord));
    CsvTableProjectionOptions options;
    auto projection = CsvTableProjector::create(parse, options);
    auto session = CsvEditSession::create(legacy, parse, projection);
    auto model = CsvRowEditModel::create(legacy, parse, session, projection);
    model->setCellValue(model->getVisibleRows()[0].id, 1, "Árvíztűrő tükörfúrógép");
    RecordingTarget2 target;
    auto result = CsvEditorApplyCoordinator::execute(*model, legacy, target);
    CHECK(result.status == CsvEditorApplyStatus::EncodingWriteNotEnabled);
    CHECK(result.encodingPreflight.has_value() && result.encodingPreflight->codePage == 1250);
    CHECK(target.calls.empty());

    // Enabled 1250 with unrepresentable text blocks before the editor.
    model->setCellValue(model->getVisibleRows()[0].id, 1, "東京");
    auto blocked = CsvEditorApplyCoordinator::execute(*model, legacy, target,
                                                      CsvEncodingApplyPolicy::create({65001, 1250}));
    CHECK(blocked.status == CsvEditorApplyStatus::TextNotRepresentable);
    CHECK(target.calls.empty());

    // Representable Hungarian with 1250 enabled applies through the single-undo path.
    model->setCellValue(model->getVisibleRows()[0].id, 1, "Árvíztűrő");
    auto applied = CsvEditorApplyCoordinator::execute(*model, legacy, target,
                                                      CsvEncodingApplyPolicy::create({1250}));
    CHECK(applied.status == CsvEditorApplyStatus::Applied);
    CHECK(target.calls.size() == 4);
}

// ───────────────────────────── Clipboard ────────────────────────────────────

TEST(clipboard_matrix_parse_rectangle) {
    auto matrix = CsvClipboardMatrix::parse("A\tB\r\nC\tD\nE\tF");
    CHECK(matrix.rowCount() == 3);
    CHECK(matrix.columnCount() == 2);
    CHECK(matrix.at(1, 1) == "D");
    CHECK(matrix.toTabSeparatedText() == "A\tB\r\nC\tD\r\nE\tF");
}

TEST(clipboard_matrix_terminal_newline) {
    auto matrix = CsvClipboardMatrix::parse("A\tB\r\nC\tD\r\n");
    CHECK(matrix.rowCount() == 2);
    CHECK(matrix.columnCount() == 2);
}

TEST(clipboard_matrix_ragged_rejected) {
    try {
        CsvClipboardMatrix::parse("A\tB\nC");
        CHECK(false);
    } catch (const CsvError &e) {
        CHECK(e.code == CsvUserError::ClipboardNotRectangular);
    }
}

TEST(clipboard_matrix_empty_is_single_cell) {
    auto matrix = CsvClipboardMatrix::parse("");
    CHECK(matrix.isSingleCell());
    CHECK(matrix.at(0, 0).empty());
}

TEST(clipboard_matrix_control_characters_rejected) {
    for (const std::string text : {std::string("A\0B", 3), std::string("A\x01")
                                       + "B",
                                   std::string("A\x07") + "B"})
        CHECK_THROWS(CsvClipboardMatrix::parse(text));
}

TEST(clipboard_matrix_too_many_columns_rejected) {
    std::string text;
    for (int i = 0; i < 513; i++) {
        if (i > 0) text.push_back('\t');
        text.push_back('x');
    }
    CHECK_THROWS(CsvClipboardMatrix::parse(text));
}

TEST(clipboard_matrix_empty_row_meanings) {
    CHECK(CsvClipboardMatrix::parse("").rowCount() == 1);
    CHECK(CsvClipboardMatrix::parse("\n").rowCount() == 1);
    CHECK(CsvClipboardMatrix::parse("\n\n").rowCount() == 2);
    CHECK(CsvClipboardMatrix::parse("\r\n\r\n").rowCount() == 2);
}

TEST(clipboard_matrix_column_bounds) {
    std::string tabs(511, '\t');
    CHECK(CsvClipboardMatrix::parse(tabs).columnCount() == 512);
    CHECK(CsvClipboardMatrix::parse(tabs).at(0, 511).empty());
    CHECK_THROWS(CsvClipboardMatrix::parse(std::string(100000, '\t')));
}

TEST(clipboard_plan_exact_rectangle) {
    auto context = makeModel("A,B,C\n1,2,3\n4,5,6");
    auto rows = visibleIds(*context.model);
    auto plan = CsvClipboardPastePlan::create(*context.model, rows, 0, 1, 2, 2,
                                              CsvClipboardMatrix::parse("x\ty\nu\tv"));
    CHECK(plan.isReady());
    CHECK(plan.edits().size() == 4);
    CHECK(plan.apply(*context.model) == 4);
    CHECK(context.model->createPreview().text == "A,B,C\n1,x,y\n4,u,v");
}

TEST(clipboard_plan_broadcast) {
    auto context = makeModel("A,B\n1,2\n3,4");
    auto plan = CsvClipboardPastePlan::create(*context.model, visibleIds(*context.model), 0, 0, 2,
                                              2, CsvClipboardMatrix::parse("same"));
    CHECK(plan.isReady());
    CHECK(plan.apply(*context.model) == 4);
    CHECK(context.model->createPreview().text == "A,B\nsame,same\nsame,same");
}

TEST(clipboard_plan_shape_mismatch) {
    auto context = makeModel("A,B\n1,2\n3,4");
    auto plan = CsvClipboardPastePlan::create(*context.model, visibleIds(*context.model), 0, 0, 2,
                                              2, CsvClipboardMatrix::parse("x\ty"));
    CHECK(plan.status() == CsvClipboardPasteStatus::ShapeMismatch);
    CHECK(plan.edits().empty());
    CHECK(!context.model->isDirty());
    CHECK_THROWS(plan.apply(*context.model));
}

TEST(clipboard_plan_outside_session) {
    auto context = makeModel("A,B\n1,2");
    auto plan = CsvClipboardPastePlan::create(*context.model, visibleIds(*context.model), 0, 1, 1,
                                              2, CsvClipboardMatrix::parse("x\ty"));
    CHECK(plan.status() == CsvClipboardPasteStatus::TargetOutsideSession);
    CHECK(!context.model->isDirty());
}

TEST(clipboard_plan_unchanged_values_counted_precisely) {
    auto context = makeModel("A,B\n1,2");
    auto plan = CsvClipboardPastePlan::create(*context.model, visibleIds(*context.model), 0, 0, 1,
                                              2, CsvClipboardMatrix::parse("1\tx"));
    CHECK(plan.apply(*context.model) == 1);
    CHECK(context.model->changedCellCount() == 1);
    CHECK(context.model->createPreview().text == "A,B\n1,x");
}

TEST(clipboard_plan_inserted_rows_stable_ids) {
    auto context = makeModel("A,B\n1,2");
    std::vector<std::string> oldValues = {"old", "value"};
    auto inserted = context.model->appendRow(&oldValues);
    auto plan = CsvClipboardPastePlan::create(*context.model, visibleIds(*context.model), 1, 0, 1,
                                              2, CsvClipboardMatrix::parse("new\trow"));
    CHECK(plan.isReady());
    CHECK(plan.apply(*context.model) == 2);
    CHECK((context.model->getRow(inserted).values ==
           std::vector<std::string>{"new", "row"}));
}

TEST(clipboard_routing) {
    CHECK(CsvClipboardCommandRouting::resolvePasteTarget(false, "single value") ==
          CsvClipboardPasteRoutingTarget::Grid);
    CHECK(CsvClipboardCommandRouting::resolvePasteTarget(true, "single value") ==
          CsvClipboardPasteRoutingTarget::InCellEditor);
    CHECK(CsvClipboardCommandRouting::resolvePasteTarget(true, "") ==
          CsvClipboardPasteRoutingTarget::InCellEditor);
    for (const std::string text : {std::string("A\tB"), std::string("A\r\nB"), std::string("A\nB")})
        CHECK(CsvClipboardCommandRouting::resolvePasteTarget(true, text) ==
              CsvClipboardPasteRoutingTarget::Grid);
}

// ───────────────────────────── Transformations ──────────────────────────────

namespace {
CsvCellTransformPlan planAllCells(CsvRowEditModel &model, const CsvCellTransform &transform) {
    std::vector<CsvCellAddress> addresses;
    for (const auto &row : model.getVisibleRows())
        for (int column = 0; column < model.columnCount(); column++)
            addresses.push_back({row.id, column});
    return CsvCellTransformPlan::create(model, addresses, transform);
}
}  // namespace

TEST(transform_operations) {
    struct Case {
        CsvCellTransformKind kind;
        std::string before, after;
    };
    for (const auto &c : std::vector<Case>{
             {CsvCellTransformKind::Trim, "  a b \t", "a b"},
             {CsvCellTransformKind::Trim, "\xC2\xA0árvíz\xC2\xA0", "árvíz"},
             {CsvCellTransformKind::Trim, "\r\n\t ", ""},
             {CsvCellTransformKind::Uppercase, "árvíztűrő", "ÁRVÍZTŰRŐ"},
             {CsvCellTransformKind::Lowercase, "ÁRVÍZTŰRŐ", "árvíztűrő"},
             {CsvCellTransformKind::Uppercase, "", ""}}) {
        auto context = makeModel("A,B\nseed,untouched");
        std::vector<std::string> rowValues = {c.before, "untouched"};
        auto id = context.model->appendRow(&rowValues);
        CsvCellTransform transform;
        transform.kind = c.kind;
        auto plan = CsvCellTransformPlan::create(*context.model, {{id, 0}}, transform);
        CHECK(context.model->getRow(id).values[0] == c.before);
        CHECK(plan.apply(*context.model) == (c.before == c.after ? 0 : 1));
        CHECK(context.model->getRow(id).values[0] == c.after);
        CHECK(context.model->getRow(id).values[1] == "untouched");
    }
}

TEST(transform_preview_then_apply) {
    auto context = makeModel("Name,Value\r\n  alpha  ,one\nbeta, two \r\n");
    CsvCellTransform trim;
    trim.kind = CsvCellTransformKind::Trim;
    auto plan = planAllCells(*context.model, trim);
    CHECK(!context.model->isDirty());
    CHECK(plan.targetCellCount() == 4);
    CHECK(plan.changes().size() == 2);
    CHECK(plan.changedRowCount() == 2);
    CHECK(plan.apply(*context.model) == 2);
    CHECK(context.model->createPreview().text == "Name,Value\r\nalpha,one\nbeta,two\r\n");
}

TEST(transform_duplicate_addresses_once) {
    auto context = makeModel("Name,Value\r\n  alpha  ,one\nbeta, two \r\n");
    auto address = CsvCellAddress{context.model->getVisibleRows()[0].id, 0};
    CsvCellTransform replace;
    replace.kind = CsvCellTransformKind::ReplaceText;
    replace.find = "a";
    replace.replacement = "aa";
    auto plan = CsvCellTransformPlan::create(*context.model, {address, address}, replace);
    CHECK(plan.changes().size() == 1);
    CHECK(plan.targetCellCount() == 1);
    plan.apply(*context.model);
    CHECK(context.model->getRow(address.rowId).values[0] == "  aalphaa  ");
}

TEST(transform_match_case_options) {
    struct Case {
        bool matchCase;
        std::string expected;
    };
    for (const auto &c : std::vector<Case>{{true, "xAA"}, {false, "xxx"}}) {
        auto context = makeModel("A,B\naAA,z");
        auto id = context.model->getVisibleRows()[0].id;
        CsvCellTransform replace;
        replace.kind = CsvCellTransformKind::ReplaceText;
        replace.find = "a";
        replace.replacement = "x";
        replace.matchCase = c.matchCase;
        CsvCellTransformPlan::create(*context.model, {{id, 0}}, replace).apply(*context.model);
        CHECK(context.model->getRow(id).values[0] == c.expected);
    }
}

TEST(transform_literal_not_recursive) {
    auto context = makeModel("A,B\na.a.*,b");
    auto id = context.model->getVisibleRows()[0].id;
    CsvCellTransform replace;
    replace.kind = CsvCellTransformKind::ReplaceText;
    replace.find = ".";
    replace.replacement = "..$";
    CsvCellTransformPlan::create(*context.model, {{id, 0}}, replace).apply(*context.model);
    CHECK(context.model->getRow(id).values[0] == "a..$a..$*");
}

TEST(transform_empty_replacement_deletes) {
    auto context = makeModel("A,B\nbanana,x");
    CsvCellTransform replace;
    replace.kind = CsvCellTransformKind::ReplaceText;
    replace.find = "an";
    planAllCells(*context.model, replace).apply(*context.model);
    CHECK(context.model->createPreview().text == "A,B\nba,x");
}

TEST(transform_empty_find_rejected) {
    auto context = makeModel("A,B\nbanana,x");
    CsvCellTransform replace;
    replace.kind = CsvCellTransformKind::ReplaceText;
    CHECK_THROWS(planAllCells(*context.model, replace));
    CHECK(!context.model->isDirty());
}

TEST(transform_changed_target_rejects_preview) {
    auto context = makeModel("Name,Value\r\n  alpha  ,one\nbeta, two \r\n");
    CsvCellTransform trim;
    trim.kind = CsvCellTransformKind::Trim;
    auto plan = planAllCells(*context.model, trim);
    auto rows = context.model->getVisibleRows();
    context.model->setCellValue(rows[1].id, 1, "external pending edit");
    CHECK_THROWS(plan.apply(*context.model));
    CHECK(context.model->getRow(rows[0].id).values[0] == "  alpha  ");
    CHECK(context.model->changedCellCount() == 1);
}

TEST(transform_other_model_rejected) {
    auto context = makeModel("Name,Value\r\n  alpha  ,one\nbeta, two \r\n");
    auto other = makeModel("Name,Value\r\n  alpha  ,one\nbeta, two \r\n");
    CsvCellTransform trim;
    trim.kind = CsvCellTransformKind::Trim;
    auto plan = planAllCells(*context.model, trim);
    CHECK_THROWS(plan.apply(*other.model));
    CHECK(!context.model->isDirty());
    CHECK(!other.model->isDirty());
}

TEST(transform_deleted_target_rejects) {
    auto context = makeModel("Name,Value\r\n  alpha  ,one\nbeta, two \r\n");
    CsvCellTransform trim;
    trim.kind = CsvCellTransformKind::Trim;
    auto plan = planAllCells(*context.model, trim);
    context.model->deleteRow(context.model->getVisibleRows()[1].id);
    CHECK_THROWS(plan.apply(*context.model));
    CHECK(context.model->changedCellCount() == 0);
}

TEST(transform_serializer_integration) {
    auto context = makeModel("A,B\nx,untouched\r\n");
    auto id = context.model->getVisibleRows()[0].id;
    CsvCellTransform replace;
    replace.kind = CsvCellTransformKind::ReplaceText;
    replace.find = "x";
    replace.replacement = "a,\"b\"\nc";
    CsvCellTransformPlan::create(*context.model, {{id, 0}}, replace).apply(*context.model);
    CHECK(context.model->createPreview().text == "A,B\n\"a,\"\"b\"\"\nc\",untouched\r\n");
}

TEST(transform_invalid_column_rejected) {
    auto context = makeModel("Name,Value\r\nalpha,one");
    auto id = context.model->getVisibleRows()[0].id;
    CsvCellTransform trim;
    trim.kind = CsvCellTransformKind::Trim;
    for (int column : {-1, 2})
        CHECK_THROWS(CsvCellTransformPlan::create(
            *context.model, {{id, 0}, {id, column}}, trim));
    CHECK(!context.model->isDirty());
}

// ─────────────────────── CsvCellValueChange / codec ──────────────────────────

TEST(cell_change_preview_then_apply) {
    auto context = makeModel("Value,Note\r\n\"  original  \",untouched\nlast,end\r\n");
    auto before = context.model->createPreview().text;
    auto id = context.model->getVisibleRows()[0].id;
    auto change = CsvCellValueChange::create(*context.model, id, 0, "\"a,b\"\r\nx\nend\r");
    CHECK(context.model->createPreview().text == before);
    CHECK(!context.model->isDirty());
    CHECK(change.apply(*context.model));
    CHECK(context.model->getRow(id).values[0] == change.after());
    auto parsed = CsvParser::parse(context.model->createPreview().text, CsvDialect::create(','));
    CHECK(parsed.records[1].cells[0].value == change.after());
    CHECK(context.model->revertAll());
    CHECK(context.model->createPreview().text == before);
}

TEST(cell_change_noop_preserves_quoting) {
    auto context = makeModel("Value,Note\r\n\"  original  \",untouched\nlast,end\r\n");
    auto source = context.model->createPreview().text;
    auto row = context.model->getVisibleRows()[0];
    CHECK(!CsvCellValueChange::create(*context.model, row.id, 0, row.values[0])
               .apply(*context.model));
    CHECK(!context.model->isDirty());
    CHECK(context.model->createPreview().text == source);
}

TEST(cell_change_stale_rejected) {
    auto context = makeModel("Value,Note\r\noriginal,untouched");
    auto id = context.model->getVisibleRows()[0].id;
    auto change = CsvCellValueChange::create(*context.model, id, 0, "new");
    context.model->setCellValue(id, 0, "external");
    CHECK_THROWS(change.apply(*context.model));
    CHECK(context.model->getRow(id).values[0] == "external");
}

TEST(cell_change_invalid_column) {
    auto context = makeModel("Value,Note\r\noriginal,untouched");
    auto id = context.model->getVisibleRows()[0].id;
    for (int column : {-1, 2})
        CHECK_THROWS(CsvCellValueChange::create(*context.model, id, column, "x"));
}

TEST(codec_roundtrips) {
    for (const std::string value :
         {std::string(""), std::string("   "), std::string("  value  "),
          std::string("x\r\ny\nz\rnext\tlast"), std::string("C:\\new\\test.csv"),
          std::string("literal\\n and \xC2\xB7 and \xC2\xA0 and \xE2\x80\xAE"),
          std::string("árvíztűrő 中文 العربية"), std::string("🙂 and 𝄞"),
          std::string(std::string("\0\x01", 2) + "\xC2\x85\xE2\x80\xA8" + "\xEF\xBB\xBF")}) {
        std::string decoded;
        long errorOffset = 0;
        CHECK(CsvCellTextCodec::tryDecode(CsvCellTextCodec::encode(value), decoded, errorOffset));
        CHECK(decoded == value);
    }
}

TEST(codec_bmp_code_points_roundtrip) {
    // Every assigned BMP code point (excluding surrogates, which cannot occur
    // in UTF-8) round-trips through the exact notation.
    std::string source;
    for (uint32_t cp = 0; cp < 0xD800; cp += 7) utf8Append(source, cp);
    for (uint32_t cp = 0xE000; cp <= 0xFFFF; cp += 7) utf8Append(source, cp);
    std::string decoded;
    long errorOffset = 0;
    CHECK(CsvCellTextCodec::tryDecode(CsvCellTextCodec::encode(source), decoded, errorOffset));
    CHECK(decoded == source);
}

TEST(codec_markers_unambiguous) {
    CHECK(CsvCellTextCodec::encode("  x ") == "\xC2\xB7\xC2\xB7x\xC2\xB7");
    CHECK(CsvCellTextCodec::encode("\xC2\xB7") == "\\u00B7");
    CHECK(CsvCellTextCodec::encode("\\n") == "\\\\n");
    std::string decoded;
    long errorOffset = 0;
    CHECK(CsvCellTextCodec::tryDecode(" a\xC2\xB7\\t\\r\\n\\u00b7\\\\", decoded, errorOffset));
    CHECK(decoded == " a \t\r\n\xC2\xB7\\");
}

TEST(codec_malformed_notation) {
    struct Case {
        std::string input;
        long expectedOffset;
    };
    for (const auto &c : std::vector<Case>{{"\\", 0},
                                           {"a\\x", 1},
                                           {"\\u", 0},
                                           {"x\\u123", 1},
                                           {"x\\u12G4", 1},
                                           {"valid\\nthen\\q", 11}}) {
        std::string value;
        long offset = 0;
        CHECK(!CsvCellTextCodec::tryDecode(c.input, value, offset));
        CHECK(value.empty());
        CHECK(offset == c.expectedOffset);
    }
}

TEST(codec_metrics) {
    auto empty = CsvCellTextCodec::measure("");
    CHECK(empty.utf16Length == 0 && empty.spaces == 0);
    auto metrics = CsvCellTextCodec::measure("  \t\r\n\n\rX\rY");
    CHECK(metrics.utf16Length == 10);
    CHECK(metrics.spaces == 2);
    CHECK(metrics.tabs == 1);
    CHECK(metrics.crlf == 1);
    CHECK(metrics.lf == 1);
    CHECK(metrics.cr == 2);
}

// ─────────────────────────── CsvNaturalTextEdit ─────────────────────────────

TEST(natural_display_roundtrip) {
    for (const std::string raw : {std::string(""), std::string("  a b\\c  "),
                                  std::string("a\nb\rc\r\nd"), std::string("\r\n\r\n\n\r"),
                                  std::string("literal\\n\t\xC2\xB7á🙂")}) {
        std::string actual;
        CHECK(CsvNaturalTextEdit::tryApply(raw, CsvNaturalTextEdit::toDisplay(raw), "\r\n",
                                           actual));
        CHECK(actual == raw);
    }
}

TEST(natural_edits_keep_untouched_endings) {
    struct Case {
        std::string before, display, expected;
    };
    for (const auto &c : std::vector<Case>{
             {"a\nb\rc\r\nd", "X\r\na\r\nb\r\nc\r\nd", "X\r\na\nb\rc\r\nd"},
             {"a\nb\rc\r\nd", "ab\r\nc\r\nd", "ab\rc\r\nd"},
             {"a\nb\rc\r\nd", "a\r\nb\r\nX\r\nc\r\nd", "a\nb\rX\r\nc\r\nd"},
             {"a\nb\rc\r\nd", "a\r\nbc\r\nd", "a\nbc\r\nd"},
             {"a\nb\rc\r\nd", "a\r\nb\r\nc\r\nd\r\nx", "a\nb\rc\r\nd\r\nx"},
             {"a\nb\rc\r\nd", "a\r\nb\r\nZ\r\nd", "a\nb\rZ\r\nd"},
             {"  a b\\c  ", " x y\\z ", " x y\\z "},
             {"a\nb", "", ""}}) {
        std::string actual;
        CHECK(CsvNaturalTextEdit::tryApply(c.before, c.display, "\r\n", actual));
        CHECK(actual == c.expected);
    }
}

TEST(natural_second_edit_uses_latest_value) {
    std::string first, second;
    CHECK(CsvNaturalTextEdit::tryApply("a\nb\rc", "X\r\na\r\nb\r\nc", "\r\n", first));
    CHECK(CsvNaturalTextEdit::tryApply(first, "X\r\na\r\nB\r\nc", "\r\n", second));
    CHECK(second == "X\r\na\nB\rc");
}

TEST(natural_new_breaks_use_convention) {
    for (const std::string ending : {std::string("\n"), std::string("\r"), std::string("\r\n")}) {
        std::string actual;
        CHECK(CsvNaturalTextEdit::tryApply("ab", "a\r\nb", ending, actual));
        CHECK(actual == "a" + ending + "b");
        CHECK(CsvNaturalTextEdit::preferredLineEnding(actual) == ending);
    }
}

TEST(natural_explicit_mixed_input_preserved) {
    std::string actual;
    CHECK(CsvNaturalTextEdit::tryApply("", "a\nb\rc\r\nd", "\r\n", actual));
    CHECK(actual == "a\nb\rc\r\nd");
    CHECK(CsvNaturalTextEdit::preferredLineEnding("no lines") == "\r\n");
}

// ───────────────────────────── CsvNumericValue ──────────────────────────────

TEST(numeric_accepts_lossless) {
    struct Case {
        std::string text, canonical;
    };
    for (const auto &c : std::vector<Case>{
             {"0", "0"},
             {"-0.000", "0"},
             {"+0012.5000", "12.5"},
             {" .25 ", "0.25"},
             {"-12.", "-12"},
             {"\t-1.5\r\n", "-1.5"},
             {"79228162514264337593543950335", "79228162514264337593543950335"},
             {"-79228162514264337593543950335", "-79228162514264337593543950335"},
             {"0.0000000000000000000000000001", "0.0000000000000000000000000001"},
             {"79228162514264337593543950335.000000", "79228162514264337593543950335"},
             {"1.2345678901234567890123456789", "1.2345678901234567890123456789"},
             {"000000000000000000000000000000000000001", "1"}}) {
        CsvDecimal value;
        CHECK(CsvDecimal::tryParse(c.text, value));
        CHECK(value.toString() == c.canonical);
    }
}

TEST(numeric_rejects_invalid) {
    for (const std::string text : {std::string(""), std::string("   "), std::string("."),
                                   std::string("+"), std::string("-."), std::string("1,000"),
                                   std::string("1,5"), std::string("1e3"), std::string("NaN"),
                                   std::string("Infinity"), std::string("$12"),
                                   std::string("12-"), std::string("1 2"), std::string("1.2.3"),
                                   std::string("١"),  // U+0661 Arabic-Indic digit
                                   std::string("79228162514264337593543950336"),
                                   std::string("79228162514264337593543950334.9"),
                                   std::string("0.00000000000000000000000000001"),
                                   std::string("1.23456789012345678901234567891")}) {
        CsvDecimal value;
        CHECK(!CsvDecimal::tryParse(text, value));
    }
}

TEST(numeric_comparisons) {
    auto parse = [](const std::string &text) {
        CsvDecimal value;
        CHECK(CsvDecimal::tryParse(text, value));
        return value;
    };
    CHECK(parse("1.00").compare(parse("+01")) == 0);
    CHECK(parse("10").compare(parse("2")) > 0);
    CHECK(parse("2").compare(parse("2")) == 0);
    CHECK(parse("2.0").compare(parse("2")) == 0);
    CHECK(parse("-2").compare(parse("-1")) < 0);
    CHECK(parse("-0").compare(parse("0")) == 0);
    CHECK(parse("0.1").compare(parse("0.09")) > 0);
}

// ──────────────────────── Data views (filters / sorts) ──────────────────────

namespace {
CsvTableProjection tableOf(std::vector<std::vector<std::string>> rows) {
    CsvTableProjection projection;
    const size_t columns = rows.empty() ? 1 : rows[0].size();
    for (size_t c = 0; c < columns; c++)
        projection.columns.push_back({static_cast<int>(c), "C" + std::to_string(c + 1), false});
    for (size_t i = 0; i < rows.size(); i++) {
        CsvTableRow row;
        row.sourceRecordIndex = static_cast<int>(i) + 1;  // header occupies record 0
        row.values = rows[i];
        row.sourceSpan = {static_cast<int>(i) * 10, 1};
        projection.rows.push_back(std::move(row));
    }
    projection.totalDataRecordCount = static_cast<int>(rows.size());
    projection.headerSourceRecordIndex = 0;
    return projection;
}

CsvTableViewResult viewWith(const CsvTableProjection &projection, CsvColumnFilter filter) {
    CsvTableViewOptions options;
    options.dataView = CsvDataViewDefinition({std::move(filter)}, CsvFilterCombination::All);
    return CsvTableViewBuilder::build(projection, options);
}
}  // namespace

TEST(filters_explicit_semantics) {
    struct Case {
        CsvFilterOperator op;
        std::string operand, value;
        bool matches;
    };
    for (const auto &c : std::vector<Case>{
             {CsvFilterOperator::Contains, "bc", "AbCd", true},
             {CsvFilterOperator::DoesNotContain, "bc", "AbCd", false},
             {CsvFilterOperator::Equals, "ABC", "abc", true},
             {CsvFilterOperator::DoesNotEqual, "ABC", "abc", false},
             {CsvFilterOperator::StartsWith, "ab", "AbCd", true},
             {CsvFilterOperator::EndsWith, "cd", "AbCd", true},
             {CsvFilterOperator::Contains, "  ", "x  y", true},
             {CsvFilterOperator::Contains, "  ", "x y", false},
             {CsvFilterOperator::Equals, " ", "", false},
             {CsvFilterOperator::Equals, " ", " ", true},
             {CsvFilterOperator::Contains, "", "anything", true},
             {CsvFilterOperator::IsEmpty, "ignored", "", true},
             {CsvFilterOperator::IsEmpty, "", " ", false},
             {CsvFilterOperator::IsNotEmpty, "", " ", true},
             {CsvFilterOperator::IsWhitespace, "", " \t\n\xC2\xA0", true},
             {CsvFilterOperator::IsWhitespace, "", "", false},
             {CsvFilterOperator::IsWhitespace, "", " a ", false},
             {CsvFilterOperator::IsNotWhitespace, "", "", true},
             {CsvFilterOperator::IsNotWhitespace, "", "\t", false},
             {CsvFilterOperator::NumberEquals, "1.00", "+01", true},
             {CsvFilterOperator::GreaterThan, "2", "10", true},
             {CsvFilterOperator::GreaterThan, "2", "2", false},
             {CsvFilterOperator::GreaterThanOrEqual, "2", "2.0", true},
             {CsvFilterOperator::LessThan, "-1", "-2", true},
             {CsvFilterOperator::LessThanOrEqual, "2", "2", true},
             {CsvFilterOperator::LessThan, "2", "garbage", false},
             {CsvFilterOperator::LessThan, "2", "", false}}) {
        auto view = viewWith(tableOf({{c.value}}), CsvColumnFilter(0, c.op, c.operand));
        CHECK(view.visibleRowCount() == (c.matches ? 1 : 0));
        CHECK(view.isFiltered());
    }
}

TEST(filters_case_sensitivity_opt_in) {
    for (auto op : {CsvFilterOperator::Contains, CsvFilterOperator::Equals,
                    CsvFilterOperator::StartsWith, CsvFilterOperator::EndsWith}) {
        auto projection = tableOf({{"Alpha"}});
        CHECK(viewWith(projection, CsvColumnFilter(0, op, "alpha")).rows.size() == 1);
        CHECK(viewWith(projection, CsvColumnFilter(0, op, "alpha", true)).rows.empty());
    }
}

TEST(filters_all_any_composition) {
    auto projection =
        tableOf({{"alpha", "10"}, {"beta", "2"}, {"alpha", "1"}, {"gamma", "20"}});
    std::vector<CsvColumnFilter> filters = {
        CsvColumnFilter(0, CsvFilterOperator::Contains, "alpha"),
        CsvColumnFilter(1, CsvFilterOperator::GreaterThan, "5")};
    CsvTableViewOptions allOptions;
    allOptions.dataView = CsvDataViewDefinition(filters, CsvFilterCombination::All);
    CsvTableViewOptions anyOptions;
    anyOptions.dataView = CsvDataViewDefinition(filters, CsvFilterCombination::Any);
    CsvTableViewOptions quickOptions;
    quickOptions.searchText = " ALPHA ";
    quickOptions.searchColumnIndex = 0;
    quickOptions.dataView = CsvDataViewDefinition(filters, CsvFilterCombination::Any);
    auto all = CsvTableViewBuilder::build(projection, allOptions);
    auto any = CsvTableViewBuilder::build(projection, anyOptions);
    auto quick = CsvTableViewBuilder::build(projection, quickOptions);
    CHECK((sourceIndexesOf(all.rows) == std::vector<int>{1}));
    CHECK((sourceIndexesOf(any.rows) == std::vector<int>{1, 3, 4}));
    CHECK((sourceIndexesOf(quick.rows) == std::vector<int>{1, 3}));
    CHECK(quick.totalRowCount == 4);
}

TEST(multisort_numeric_invalid_last_stable_ties) {
    auto projection = tableOf(
        {{"a", "10"}, {"B", "2"}, {"A", "2"}, {"a", "2.0"}, {"a", "oops"}, {"a", ""}});
    CsvTableViewOptions ascOptions;
    ascOptions.dataView = CsvDataViewDefinition(
        {}, CsvFilterCombination::All,
        {CsvSortKey(0, CsvTableSortDirection::Ascending),
         CsvSortKey(1, CsvTableSortDirection::Ascending, CsvSortKind::Number)});
    auto ascending = CsvTableViewBuilder::build(projection, ascOptions);
    CHECK((sourceIndexesOf(ascending.rows) == std::vector<int>{3, 4, 1, 5, 6, 2}));
    CHECK(ascending.isSorted());
    CHECK(!ascending.isFiltered());
    CHECK(ascending.sortColumnIndex == 0);

    CsvTableViewOptions descOptions;
    descOptions.dataView = CsvDataViewDefinition(
        {}, CsvFilterCombination::All,
        {CsvSortKey(1, CsvTableSortDirection::Descending, CsvSortKind::Number),
         CsvSortKey(0, CsvTableSortDirection::Ascending)});
    auto descending = CsvTableViewBuilder::build(projection, descOptions);
    CHECK((sourceIndexesOf(descending.rows) == std::vector<int>{1, 3, 4, 2, 5, 6}));
}

TEST(third_sort_level_applies_to_ties) {
    auto projection =
        tableOf({{"a", "2", "z"}, {"a", "2.0", "b"}, {"a", "10", "a"}, {"b", "1", "a"}});
    CsvTableViewOptions options;
    options.dataView = CsvDataViewDefinition(
        {}, CsvFilterCombination::All,
        {CsvSortKey(0, CsvTableSortDirection::Ascending),
         CsvSortKey(1, CsvTableSortDirection::Ascending, CsvSortKind::Number),
         CsvSortKey(2, CsvTableSortDirection::Ascending)});
    auto result = CsvTableViewBuilder::build(projection, options);
    CHECK((sourceIndexesOf(result.rows) == std::vector<int>{2, 1, 3, 4}));
}

TEST(dataview_validation) {
    auto projection = tableOf({{"alpha"}});
    CHECK_THROWS(CsvDataViewDefinition(
        {}, CsvFilterCombination::All,
        {CsvSortKey(0, CsvTableSortDirection::Ascending),
         CsvSortKey(0, CsvTableSortDirection::Descending)}));
    CHECK_THROWS(CsvColumnFilter(-1, CsvFilterOperator::Contains));
    CHECK_THROWS(CsvSortKey(0, CsvTableSortDirection::None));
    {
        std::vector<CsvColumnFilter> nine;
        for (int i = 0; i < 9; i++) nine.emplace_back(0, CsvFilterOperator::IsEmpty);
        CHECK_THROWS(CsvDataViewDefinition(nine, CsvFilterCombination::All));
    }
    {
        std::vector<CsvSortKey> four;
        for (int i = 0; i < 4; i++) four.emplace_back(i, CsvTableSortDirection::Ascending);
        CHECK_THROWS(CsvDataViewDefinition({}, CsvFilterCombination::All, four));
    }
    CHECK_THROWS(CsvColumnFilter(0, CsvFilterOperator::Contains, std::string(4097, 'x')));
    CHECK_THROWS(CsvColumnFilter(0, CsvFilterOperator::NumberEquals, "1,5"));
    {
        CsvTableViewOptions options;
        options.dataView = CsvDataViewDefinition(
            {CsvColumnFilter(1, CsvFilterOperator::IsEmpty)}, CsvFilterCombination::All);
        CHECK_THROWS(CsvTableViewBuilder::build(projection, options));
    }
    {
        CsvTableViewOptions options;
        options.sortColumnIndex = 0;
        options.sortDirection = CsvTableSortDirection::Ascending;
        options.dataView = CsvDataViewDefinition(
            {}, CsvFilterCombination::All, {CsvSortKey(0, CsvTableSortDirection::Ascending)});
        CHECK_THROWS(CsvTableViewBuilder::build(projection, options));
    }
}

TEST(profile_exact_counts) {
    auto projection = tableOf(
        {{""}, {" "}, {"A"}, {"a"}, {"A"}, {"2"}, {"2.0"}, {"-1"}, {" "}});
    auto view = CsvTableViewBuilder::build(projection);
    auto profile = CsvColumnProfile::build(view, 0, projection.columnCount());
    CHECK(profile.rowCount == 9);
    CHECK(profile.emptyCount == 1);
    CHECK(profile.whitespaceOnlyCount == 2);
    CHECK(profile.distinctCount == 7);
    CHECK(profile.duplicateOccurrenceCount() == 2);
    CHECK(profile.repeatedValueCount == 2);
    CHECK(profile.numericCount == 3);
    CHECK(profile.nonNumericCount() == 6);
    CHECK(profile.minimum.has_value() && profile.minimum->toString() == "-1");
    CHECK(profile.maximum.has_value() && profile.maximum->toString() == "2");
}

// ───────────────────────────── Policies ─────────────────────────────────────

TEST(rendering_policy_thresholds) {
    CHECK(!CsvGridRenderingPolicy::shouldUseVirtualReadOnlyRows(0, 10));
    CHECK(!CsvGridRenderingPolicy::shouldUseVirtualReadOnlyRows(10, 0));
    CHECK(!CsvGridRenderingPolicy::shouldUseVirtualReadOnlyRows(999, 10));
    CHECK(CsvGridRenderingPolicy::shouldUseVirtualReadOnlyRows(1000, 1));
    CHECK(CsvGridRenderingPolicy::shouldUseVirtualReadOnlyRows(100, 400));
    CHECK(!CsvGridRenderingPolicy::shouldUseVirtualReadOnlyRows(100, 399));
}

TEST(dock_sizing_policy) {
    // A user-sized dock (wider than the default bound) is preserved.
    CHECK(DockPanelSizingPolicy::calculateTargetWidth(2000, 400) == 400);
    // A fresh default-width dock grows toward the preferred fraction.
    const int grown = DockPanelSizingPolicy::calculateTargetWidth(2000, 250);
    CHECK(grown >= 520);
    CHECK(grown <= 900);
    // A narrow host cannot push the editor below its minimum.
    CHECK(DockPanelSizingPolicy::calculateTargetWidth(600, 250) == 250);
    CHECK_THROWS(DockPanelSizingPolicy::calculateTargetWidth(0, 250));
}

TEST(fill_weights_bounded) {
    auto parseResult =
        CsvParser::parse("A,B\nshort,"
                         "averyveryveryveryveryveryveryveryveryveryveryveryverylongvalue"
                         "longerthanthecap\nx,y",
                         CsvDialect::create(','));
    auto projection = CsvTableProjector::create(parseResult);
    auto weights = CsvColumnFillWeightCalculator::calculate(projection);
    CHECK(weights.size() == 2);
    CHECK(weights[0] >= CsvColumnFillWeightCalculator::kMinimumFillWeight);
    CHECK(weights[1] == CsvColumnFillWeightCalculator::kMaximumFillWeight);
}

// ─────────────────────────── Source navigation ──────────────────────────────

TEST(navigation_utf8_byte_positions) {
    const std::string text = "Név,City\r\nÁrvíz,Budapest\r\n";
    auto snapshot = snapshot2(text, "/Data/sample.csv");
    auto parse = CsvParser::parse(text, CsvDialect::create(','));
    auto plan = CsvSourceNavigationPlanner::create(snapshot, snapshot, parse, {1, 1});
    CHECK(plan.isReady());
    CHECK(plan.characterSpan.has_value());
    CHECK(*plan.characterSpan == parse.records[1].cells[1].sourceSpan);
    // UTF-8 snapshots: span offsets ARE byte positions.
    CHECK(plan.anchorBytePosition == plan.characterSpan->start);
    CHECK(plan.caretBytePosition == plan.characterSpan->end());
}

TEST(navigation_record_target) {
    const std::string text = "A,B\r\n1,2\r\n3,4\r\n";
    auto snapshot = snapshot2(text, "/Data/sample.csv");
    auto parse = CsvParser::parse(text, CsvDialect::create(','));
    auto plan = CsvSourceNavigationPlanner::create(snapshot, snapshot, parse,
                                                   {2, std::nullopt});
    CHECK(plan.isReady());
    CHECK(text.substr(static_cast<size_t>(plan.characterSpan->start),
                      static_cast<size_t>(plan.characterSpan->length)) == "3,4");
}

TEST(navigation_quoted_multiline_cell) {
    const std::string text = "A,B\r\n1,\"two\r\nlines\"\r\n";
    auto snapshot = snapshot2(text, "/Data/sample.csv");
    auto parse = CsvParser::parse(text, CsvDialect::create(','));
    auto plan = CsvSourceNavigationPlanner::create(snapshot, snapshot, parse, {1, 1});
    CHECK(plan.isReady());
    CHECK(text.substr(static_cast<size_t>(plan.characterSpan->start),
                      static_cast<size_t>(plan.characterSpan->length)) == "\"two\r\nlines\"");
}

TEST(navigation_blocked_states) {
    const std::string text = "A,B,C\n1,2\n";
    auto snapshot = snapshot2(text, "/Data/sample.csv");
    auto parse = CsvParser::parse(text, CsvDialect::create(','));
    CHECK(CsvSourceNavigationPlanner::create(snapshot, snapshot, parse, {1, 2}).status ==
          CsvSourceNavigationStatus::SourceColumnUnavailable);
    CHECK(CsvSourceNavigationPlanner::create(snapshot, snapshot, parse, {99, 0}).status ==
          CsvSourceNavigationStatus::SourceRecordUnavailable);

    auto other = snapshot2(text, "/Data/two.csv");
    CHECK(CsvSourceNavigationPlanner::create(snapshot, other, parse, {1, 0}).status ==
          CsvSourceNavigationStatus::DocumentIdentityChanged);
    auto changedCodePage = snapshot2(text, "/Data/sample.csv", 1250);
    CHECK(CsvSourceNavigationPlanner::create(snapshot, changedCodePage, parse, {1, 0}).status ==
          CsvSourceNavigationStatus::CodePageChanged);
    auto changedContent = snapshot2("A,B,C\n10,2\n", "/Data/sample.csv");
    CHECK(CsvSourceNavigationPlanner::create(snapshot, changedContent, parse, {1, 0}).status ==
          CsvSourceNavigationStatus::ContentChanged);

    auto unsupported = ActiveDocumentSnapshot::create(
        "/Data/sample.csv", text, static_cast<long long>(text.size()), 0, 0, 0, false, 0);
    CHECK(CsvSourceNavigationPlanner::create(unsupported, unsupported, parse, {1, 0}).status ==
          CsvSourceNavigationStatus::UnsupportedCodePage);

    auto badLength = ActiveDocumentSnapshot::create(
        "/Data/sample.csv", text, static_cast<long long>(text.size()) + 1, 65001, 0, 0, false, 0);
    CHECK(CsvSourceNavigationPlanner::create(badLength, badLength, parse, {1, 0}).status ==
          CsvSourceNavigationStatus::EditorByteLengthMismatch);
}

TEST(navigation_offset_inside_sequence_rejected) {
    const std::string text = "A😀B";
    long long bytePosition = 0;
    CHECK(!CsvScintillaPositionMapper::tryMapCharacterOffset(text, 2, 65001, bytePosition));
    CHECK(CsvScintillaPositionMapper::tryMapCharacterOffset(text, 5, 65001, bytePosition));
    CHECK(bytePosition == 5);
}
