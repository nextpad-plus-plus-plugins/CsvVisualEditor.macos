// Core tests, part 1: parser, dialect detector, domain, serializer, projector,
// table builder, view builder, search index, edit session, apply coordinator.
// Ported from CsvVisualEditor.Core.Tests (xUnit). Offsets are UTF-8 bytes here
// (the Windows originals count UTF-16 units), so BOM/Unicode expectations are
// adapted accordingly and noted inline.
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

std::vector<std::string> values(const CsvRecord &record) {
    std::vector<std::string> out;
    for (const auto &cell : record.cells) out.push_back(cell.value);
    return out;
}

std::vector<std::string> columnNames(const CsvTableProjection &projection) {
    std::vector<std::string> out;
    for (const auto &column : projection.columns) out.push_back(column.name);
    return out;
}

std::vector<int> sourceIndexes(const std::vector<CsvTableRow> &rows) {
    std::vector<int> out;
    for (const auto &row : rows) out.push_back(row.sourceRecordIndex);
    return out;
}

bool hasDiagnostic(const std::vector<CsvDiagnostic> &diagnostics, const char *code) {
    for (const auto &d : diagnostics)
        if (d.code == code) return true;
    return false;
}

ActiveDocumentSnapshot makeSnapshot(const std::string &text,
                                    const std::string &path = "/Data/sample.csv",
                                    int codePage = 65001, long long caret = 0,
                                    long long anchor = 0) {
    return ActiveDocumentSnapshot::create(path, text, static_cast<long long>(text.size()),
                                          codePage, caret, anchor, false, 0);
}

struct BuildContext {
    ActiveDocumentSnapshot snapshot;
    CsvParseResult parseResult;
    CsvTableProjection projection;
    std::shared_ptr<CsvEditSession> session;
};

BuildContext makeContext(const std::string &text, char delimiter = ',',
                         CsvHeaderMode headerMode = CsvHeaderMode::FirstRecord,
                         const std::string &path = "/Data/sample.csv", long long caret = 0,
                         long long anchor = 0) {
    BuildContext context{makeSnapshot(text, path, 65001, caret, anchor),
                         CsvParser::parse(text, CsvDialect::create(delimiter, '"', headerMode)),
                         {},
                         nullptr};
    CsvTableProjectionOptions options;
    options.headerMode = headerMode;
    context.projection = CsvTableProjector::create(context.parseResult, options);
    context.session =
        CsvEditSession::create(context.snapshot, context.parseResult, context.projection);
    return context;
}

const std::string kBom = "\xEF\xBB\xBF";

}  // namespace

// ─────────────────────────────── CsvParser ──────────────────────────────────

TEST(parser_simple_comma) {
    auto result = CsvParser::parse("Name,Age\r\nAnna,42", CsvDialect::create(','));
    CHECK(!result.hasErrors());
    CHECK(result.records.size() == 2);
    CHECK((values(result.records[0]) == std::vector<std::string>{"Name", "Age"}));
    CHECK((values(result.records[1]) == std::vector<std::string>{"Anna", "42"}));
    CHECK(result.expectedFieldCount == 2);
}

TEST(parser_alternative_delimiters) {
    for (char delimiter : {';', '\t'}) {
        std::string text = std::string("A") + delimiter + "B\n1" + delimiter + "2";
        auto result = CsvParser::parse(text, CsvDialect::create(delimiter));
        CHECK(!result.hasErrors());
        CHECK((values(result.records[0]) == std::vector<std::string>{"A", "B"}));
        CHECK((values(result.records[1]) == std::vector<std::string>{"1", "2"}));
    }
}

TEST(parser_empty_and_trailing_fields) {
    auto result = CsvParser::parse("a,,c,", CsvDialect::create(','));
    CHECK(result.records.size() == 1);
    CHECK((values(result.records[0]) == std::vector<std::string>{"a", "", "c", ""}));
}

TEST(parser_quoted_delimiter_and_doubled_quote) {
    auto result = CsvParser::parse("Name,Note\nAnna,\"one,two and \"\"quoted\"\"\"",
                                   CsvDialect::create(','));
    CHECK(!result.hasErrors());
    CHECK(result.records[1].cells[1].value == "one,two and \"quoted\"");
    CHECK(result.records[1].cells[1].isQuoted);
}

TEST(parser_linebreak_inside_quoted_field) {
    for (const std::string lineBreak : {std::string("\r\n"), std::string("\n")}) {
        std::string text =
            "Id,Note" + lineBreak + "1,\"first" + lineBreak + "second\"" + lineBreak + "2,end";
        auto result = CsvParser::parse(text, CsvDialect::create(','));
        CHECK(!result.hasErrors());
        CHECK(result.records.size() == 3);
        CHECK(result.records[1].cells[1].value == "first" + lineBreak + "second");
    }
}

TEST(parser_lone_carriage_return_separates_records) {
    auto result = CsvParser::parse("A,B\r1,2\r3,4", CsvDialect::create(','));
    CHECK(!result.hasErrors());
    CHECK(result.records.size() == 3);
    CHECK((values(result.records[2]) == std::vector<std::string>{"3", "4"}));
}

TEST(parser_unicode_content) {
    auto result = CsvParser::parse(
        "Név,Város,Jegyzet\nÁrvíztűrő tükörfúrógép,Budapest,東京🙂", CsvDialect::create(','));
    CHECK(!result.hasErrors());
    CHECK(result.records[1].cells[0].value == "Árvíztűrő tükörfúrógép");
    CHECK(result.records[1].cells[1].value == "Budapest");
    CHECK(result.records[1].cells[2].value == "東京🙂");
}

TEST(parser_blank_record_no_phantom_trailing_record) {
    auto result = CsvParser::parse("a,b\r\n\r\n1,2\r\n", CsvDialect::create(','));
    CHECK(result.records.size() == 3);
    CHECK(result.records[1].isBlank());
    CHECK((values(result.records[2]) == std::vector<std::string>{"1", "2"}));
}

TEST(parser_empty_text) {
    auto result = CsvParser::parse("", CsvDialect::create(','));
    CHECK(result.records.empty());
    CHECK(!result.expectedFieldCount.has_value());
}

TEST(parser_unterminated_quote) {
    auto result = CsvParser::parse("a,\"unfinished", CsvDialect::create(','));
    CHECK(result.hasErrors());
    CHECK(result.records[0].cells[1].value == "unfinished");
    CHECK(hasDiagnostic(result.diagnostics, diag::UnterminatedQuotedField));
}

TEST(parser_quote_in_unquoted_field) {
    auto result = CsvParser::parse("a\"b,c", CsvDialect::create(','));
    CHECK(result.hasErrors());
    CHECK(result.records[0].cells[0].value == "a\"b");
    CHECK(hasDiagnostic(result.diagnostics, diag::UnexpectedQuoteInUnquotedField));
}

TEST(parser_text_after_closing_quote) {
    auto result = CsvParser::parse("\"a\"x,b", CsvDialect::create(','));
    CHECK(result.hasErrors());
    CHECK(result.records[0].cells[0].value == "ax");
    CHECK(hasDiagnostic(result.diagnostics, diag::UnexpectedCharacterAfterClosingQuote));
}

TEST(parser_inconsistent_widths_mode_warning) {
    auto result = CsvParser::parse("a,b\n1,2\n3,4,5", CsvDialect::create(','));
    CHECK(!result.hasErrors());
    CHECK(result.expectedFieldCount == 2);
    int count = 0;
    for (const auto &d : result.diagnostics) {
        if (d.code != diag::InconsistentFieldCount) continue;
        count++;
        CHECK(d.recordIndex == 2);
        CHECK(d.severity == CsvDiagnosticSeverity::Warning);
    }
    CHECK(count == 1);
}

TEST(parser_leading_bom) {
    auto result = CsvParser::parse(kBom + "A,B\n1,2", CsvDialect::create(','));
    CHECK(result.records[0].cells[0].value == "A");
    CHECK(hasDiagnostic(result.diagnostics, diag::LeadingBomRemoved));
    // UTF-8 byte offsets: the BOM is 3 bytes (the UTF-16 original expects 1).
    CHECK(result.records[0].sourceSpan.start == 3);
}

TEST(parser_source_spans) {
    auto result = CsvParser::parse("a,b\r\n\"x,y\",z", CsvDialect::create(','));
    CHECK((result.records[0].sourceSpan == CsvSourceSpan{0, 3}));
    CHECK((result.records[0].cells[0].sourceSpan == CsvSourceSpan{0, 1}));
    CHECK((result.records[0].cells[1].sourceSpan == CsvSourceSpan{2, 1}));
    CHECK((result.records[1].sourceSpan == CsvSourceSpan{5, 7}));
    CHECK((result.records[1].cells[0].sourceSpan == CsvSourceSpan{5, 5}));
    CHECK((result.records[1].cells[1].sourceSpan == CsvSourceSpan{11, 1}));
}

TEST(parser_wide_record) {
    std::string text;
    for (int i = 0; i < 1000; i++) {
        if (i > 0) text.push_back(',');
        text += std::to_string(i);
    }
    auto result = CsvParser::parse(text, CsvDialect::create(','));
    CHECK(result.records.size() == 1);
    CHECK(result.records[0].fieldCount() == 1000);
    CHECK(result.records[0].cells[0].value == "0");
    CHECK(result.records[0].cells[999].value == "999");
}

// ─────────────────────────── CsvDialectDetector ─────────────────────────────

TEST(detector_consistent_data_high_confidence) {
    struct Case {
        char delimiter;
        std::string text;
    };
    for (const auto &c : std::vector<Case>{
             {',', "Name,Age,City\nAnna,42,Budapest\nBela,38,Szeged"},
             {';', "Name;Age;City\nAnna;42;Budapest\nBela;38;Szeged"},
             {'\t', "Name\tAge\tCity\nAnna\t42\tBudapest\nBela\t38\tSzeged"}}) {
        auto result = CsvDialectDetector::detect(c.text);
        CHECK(result.suggestedDialect.has_value());
        CHECK(result.suggestedDialect->delimiter == c.delimiter);
        CHECK(result.confidence == CsvDelimiterConfidence::High);
        CHECK(result.isReliable());
    }
}

TEST(detector_quoted_commas_inside_semicolon_file) {
    auto result = CsvDialectDetector::detect("Name;Note\nAnna;\"one,two\"\nBela;\"three,four\"");
    CHECK(result.suggestedDialect.has_value());
    CHECK(result.suggestedDialect->delimiter == ';');
    CHECK(result.confidence == CsvDelimiterConfidence::High);
}

TEST(detector_multiline_quoted_field) {
    auto result = CsvDialectDetector::detect("Id,Note\n1,\"first\nsecond\"\n2,end");
    CHECK(result.suggestedDialect.has_value());
    CHECK(result.suggestedDialect->delimiter == ',');
    CHECK(result.isReliable());
}

TEST(detector_single_column_no_suggestion) {
    auto result = CsvDialectDetector::detect("alpha\nbeta\ngamma");
    CHECK(!result.suggestedDialect.has_value());
    CHECK(result.confidence == CsvDelimiterConfidence::None);
    CHECK(hasDiagnostic(result.diagnostics, diag::NoReliableDelimiter));
}

TEST(detector_one_record_low_confidence) {
    auto result = CsvDialectDetector::detect("a,b,c");
    CHECK(result.suggestedDialect.has_value());
    CHECK(result.suggestedDialect->delimiter == ',');
    CHECK(result.confidence == CsvDelimiterConfidence::Low);
    CHECK(!result.isReliable());
}

TEST(detector_decimal_comma_prose_not_reliable) {
    auto result = CsvDialectDetector::detect(
        "A homerseklet 12,5 fok.\nA feszultseg 3,3 volt.\nA tavolsag 8,2 meter.");
    CHECK(!result.isReliable());
    CHECK(!result.suggestedDialect.has_value() ||
          result.confidence == CsvDelimiterConfidence::Low);
    for (const auto &candidate : result.candidates)
        if (candidate.delimiter == ',') CHECK(candidate.numericAdjacentDelimiterCount == 3);
}

TEST(detector_semicolon_with_decimal_commas) {
    auto result = CsvDialectDetector::detect("Item;Value\nA;12,5\nB;3,3\nC;8,2");
    CHECK(result.suggestedDialect.has_value());
    CHECK(result.suggestedDialect->delimiter == ';');
    CHECK(result.confidence == CsvDelimiterConfidence::High);
}

TEST(detector_ambiguous_candidates_warn) {
    auto result = CsvDialectDetector::detect("a,b;c\n1,2;3\n4,5;6");
    CHECK(hasDiagnostic(result.diagnostics, diag::AmbiguousDelimiter));
    CHECK(result.confidence != CsvDelimiterConfidence::High);
}

TEST(detector_record_limit_skips_malformed_suffix) {
    CsvDialectDetectionOptions options;
    options.maximumLogicalRecords = 3;
    auto result = CsvDialectDetector::detect("A,B\n1,2\n3,4\n\"unterminated,field", options);
    CHECK(result.suggestedDialect.has_value());
    CHECK(result.suggestedDialect->delimiter == ',');
    for (const auto &candidate : result.candidates)
        if (candidate.delimiter == ',') {
            CHECK(candidate.sampledRecordCount == 3);
            CHECK(candidate.parseErrorCount == 0);
        }
}

TEST(detector_character_limit_skips_truncated_suffix) {
    CsvDialectDetectionOptions options;
    options.maximumLogicalRecords = 20;
    options.maximumSampleCharacters = 12;
    auto result = CsvDialectDetector::detect("A,B\n1,2\n3,4\n\"unterminated,field", options);
    CHECK(result.suggestedDialect.has_value());
    CHECK(result.suggestedDialect->delimiter == ',');
    for (const auto &candidate : result.candidates)
        if (candidate.delimiter == ',') {
            CHECK(candidate.sampledRecordCount == 3);
            CHECK(candidate.parseErrorCount == 0);
        }
}

TEST(detector_exposes_every_candidate) {
    auto result = CsvDialectDetector::detect("a,b\n1,2\n3,4");
    CHECK(result.candidates.size() == 3);
}

TEST(detector_invalid_options_rejected) {
    CsvDialectDetectionOptions zeroRecords;
    zeroRecords.maximumLogicalRecords = 0;
    CHECK_THROWS(CsvDialectDetector::detect("a,b", zeroRecords));
    CsvDialectDetectionOptions zeroCharacters;
    zeroCharacters.maximumSampleCharacters = 0;
    CHECK_THROWS(CsvDialectDetector::detect("a,b", zeroCharacters));
    CsvDialectDetectionOptions badScore;
    badScore.minimumSuggestionScore = 101;
    CHECK_THROWS(CsvDialectDetector::detect("a,b", badScore));
}

// ─────────────────────────────── Domain ─────────────────────────────────────

TEST(dialect_create_validation) {
    for (char delimiter : {',', ';', '\t'}) {
        auto dialect = CsvDialect::create(delimiter);
        CHECK(dialect.delimiter == delimiter);
        CHECK(dialect.quote == '"');
        CHECK(dialect.headerMode == CsvHeaderMode::Unknown);
    }
    CHECK_THROWS(CsvDialect::create('|'));
    CHECK_THROWS(CsvDialect::create(',', ','));
}

// ───────────────────────────── CsvSerializer ────────────────────────────────

TEST(serializer_detect_ignores_quoted_linebreak) {
    auto policy = CsvSerializationPolicy::detect("\"line1\nline2\",Value\r\nx,y\r\n",
                                                 CsvDialect::create(','));
    CHECK(policy.newLine == "\r\n");
    CHECK(policy.hasTerminalNewLine);
    CHECK(!policy.hasLeadingBom);
}

TEST(serializer_detect_bom_and_default_newline) {
    auto policy = CsvSerializationPolicy::detect(kBom + "A,B", CsvDialect::create(','));
    CHECK(policy.newLine == "\r\n");
    CHECK(!policy.hasTerminalNewLine);
    CHECK(policy.hasLeadingBom);
}

TEST(serializer_quotes_structural_and_boundary_whitespace) {
    auto policy = CsvSerializationPolicy::create(CsvDialect::create(','), "\n", false);
    auto text = CsvSerializer::serializeRecords(
        {{"plain", "a,b", "a\"b", " line ", "line\nbreak", ""}}, policy);
    CHECK(text == "plain,\"a,b\",\"a\"\"b\",\" line \",\"line\nbreak\",");
}

TEST(serializer_semicolon_terminal_crlf) {
    auto policy = CsvSerializationPolicy::create(CsvDialect::create(';'), "\r\n", true);
    auto text = CsvSerializer::serializeRecords({{"A", "B"}, {"1", "2;3"}}, policy);
    CHECK(text == "A;B\r\n1;\"2;3\"\r\n");
}

TEST(serializer_tab_quotes_embedded_tab) {
    auto policy = CsvSerializationPolicy::create(CsvDialect::create('\t'), "\n", false);
    auto text = CsvSerializer::serializeRecords({{"A", "B"}, {"1", "two\tparts"}}, policy);
    CHECK(text == "A\tB\n1\t\"two\tparts\"");
}

TEST(serializer_bom_and_unicode) {
    auto policy = CsvSerializationPolicy::create(CsvDialect::create(','), "\n", false, true);
    auto text = CsvSerializer::serializeRecords(
        {{"Név", "Érték"}, {"Árvíztűrő tükörfúrógép", "東京"}}, policy);
    CHECK(text == kBom + "Név,Érték\nÁrvíztűrő tükörfúrógép,東京");
}

TEST(serializer_empty_and_trailing_fields) {
    auto policy = CsvSerializationPolicy::create(CsvDialect::create(','), "\r\n", false);
    CHECK(CsvSerializer::serializeRecord({"", "value", ""}, 3, policy) == ",value,");
}

TEST(serializer_invalid_newline_rejected) {
    for (const std::string newLine : {std::string(""), std::string("\r\n\r\n"), std::string("x")})
        CHECK_THROWS(CsvSerializationPolicy::create(CsvDialect::create(','), newLine, false));
}

TEST(serializer_field_count_beyond_values) {
    auto policy = CsvSerializationPolicy::create(CsvDialect::create(','), "\n", false);
    CHECK_THROWS(CsvSerializer::serializeRecord({"A"}, 2, policy));
}

// ───────────────────────────── CsvTableProjector ────────────────────────────

TEST(projector_first_record_header) {
    auto parseResult = CsvParser::parse("Name,Age\nAnna,42\nBela,38", CsvDialect::create(','));
    auto projection = CsvTableProjector::create(parseResult);
    CHECK((columnNames(projection) == std::vector<std::string>{"Name", "Age"}));
    CHECK(projection.totalDataRecordCount == 2);
    CHECK(projection.displayedRowCount() == 2);
    CHECK(projection.headerSourceRecordIndex == 0);
    CHECK(projection.rows[0].sourceRecordIndex == 1);
    CHECK((projection.rows[0].values == std::vector<std::string>{"Anna", "42"}));
    CHECK(!projection.isRowLimited);
}

TEST(projector_no_header_fallback_names) {
    auto parseResult = CsvParser::parse("Anna,42\nBela,38", CsvDialect::create(','));
    CsvTableProjectionOptions options;
    options.headerMode = CsvHeaderMode::NoHeader;
    auto projection = CsvTableProjector::create(parseResult, options);
    CHECK((columnNames(projection) == std::vector<std::string>{"Column 1", "Column 2"}));
    CHECK(!projection.headerSourceRecordIndex.has_value());
    CHECK(projection.totalDataRecordCount == 2);
    CHECK(projection.rows[0].sourceRecordIndex == 0);
}

TEST(projector_duplicate_empty_multiline_headers) {
    auto parseResult = CsvParser::parse("\" Name \";;Name;\"Multi\nLine\"\nAnna;42;x;y",
                                        CsvDialect::create(';'));
    auto projection = CsvTableProjector::create(parseResult);
    CHECK((columnNames(projection) ==
           std::vector<std::string>{"Name", "Column 2", "Name (2)", "Multi Line"}));
    CHECK((projection.rows[0].values == std::vector<std::string>{"Anna", "42", "x", "y"}));
}

TEST(projector_pads_only_the_view) {
    auto parseResult = CsvParser::parse("A,B,C\n1,2\n3,4,5", CsvDialect::create(','));
    auto projection = CsvTableProjector::create(parseResult);
    CHECK((projection.rows[0].values == std::vector<std::string>{"1", "2", ""}));
    CHECK((projection.rows[1].values == std::vector<std::string>{"3", "4", "5"}));
    CHECK(parseResult.records[1].fieldCount() == 2);
    CHECK(parseResult.records[2].fieldCount() == 3);
}

TEST(projector_row_limit) {
    auto parseResult = CsvParser::parse("1,one\n2,two\n3,three", CsvDialect::create(','));
    CsvTableProjectionOptions options;
    options.headerMode = CsvHeaderMode::NoHeader;
    options.maximumRows = 2;
    auto projection = CsvTableProjector::create(parseResult, options);
    CHECK(projection.isRowLimited);
    CHECK(projection.totalDataRecordCount == 3);
    CHECK(projection.displayedRowCount() == 2);
}

TEST(projector_cell_budget) {
    auto parseResult = CsvParser::parse("1,a,x\n2,b,y\n3,c,z\n4,d,w", CsvDialect::create(','));
    CsvTableProjectionOptions options;
    options.headerMode = CsvHeaderMode::NoHeader;
    options.maximumRows = 10;
    options.maximumCells = 6;
    auto projection = CsvTableProjector::create(parseResult, options);
    CHECK(projection.isRowLimited);
    CHECK(projection.totalDataRecordCount == 4);
    CHECK(projection.displayedRowCount() == 2);
}

TEST(projector_column_limit_rejects) {
    auto parseResult = CsvParser::parse("A,B,C\n1,2,3", CsvDialect::create(','));
    CsvTableProjectionOptions options;
    options.maximumColumns = 2;
    try {
        CsvTableProjector::create(parseResult, options);
        CHECK(false);
    } catch (const CsvError &e) {
        CHECK(e.code == CsvUserError::ProjectionTooManyColumns);
        CHECK(std::string(e.what()).find("No columns were hidden") != std::string::npos);
    }
}

TEST(projector_cell_budget_smaller_than_row_rejects) {
    auto parseResult = CsvParser::parse("A,B,C\n1,2,3", CsvDialect::create(','));
    CsvTableProjectionOptions options;
    options.maximumColumns = 3;
    options.maximumCells = 2;
    try {
        CsvTableProjector::create(parseResult, options);
        CHECK(false);
    } catch (const CsvError &e) {
        CHECK(e.code == CsvUserError::ProjectionTooManyCells);
    }
}

TEST(projector_empty_input) {
    auto projection = CsvTableProjector::create(CsvParser::parse("", CsvDialect::create(',')));
    CHECK(projection.columns.empty());
    CHECK(projection.rows.empty());
    CHECK(projection.totalDataRecordCount == 0);
    CHECK(!projection.headerSourceRecordIndex.has_value());
}

TEST(projector_unknown_header_mode_rejected) {
    auto parseResult = CsvParser::parse("A,B", CsvDialect::create(','));
    CsvTableProjectionOptions options;
    options.headerMode = CsvHeaderMode::Unknown;
    CHECK_THROWS(CsvTableProjector::create(parseResult, options));
    CsvTableProjectionOptions zeroRows;
    zeroRows.maximumRows = 0;
    CHECK_THROWS(CsvTableProjector::create(parseResult, zeroRows));
}

// ───────────────────────────── CsvTableBuilder ──────────────────────────────

TEST(builder_empty_text) {
    auto result = CsvTableBuilder::build("");
    CHECK(result.status == CsvTableBuildStatus::Empty);
    CHECK(!result.detectionResult.has_value());
    CHECK(!result.parseResult.has_value());
    CHECK(!result.delimiterWasAutomatic);
}

TEST(builder_reliable_detection_ready) {
    auto result = CsvTableBuilder::build("Name,Age\nAnna,42\nBela,38");
    CHECK(result.status == CsvTableBuildStatus::Ready);
    CHECK(result.delimiterWasAutomatic);
    CHECK(result.detectionResult.has_value() && result.detectionResult->isReliable());
    CHECK(result.parseResult.has_value() && result.parseResult->dialect.delimiter == ',');
    CHECK(result.projection.has_value() && result.projection->displayedRowCount() == 2);
}

TEST(builder_low_confidence_requires_choice) {
    auto result = CsvTableBuilder::build("a,b,c");
    CHECK(result.status == CsvTableBuildStatus::DelimiterSelectionRequired);
    CHECK(result.delimiterWasAutomatic);
    CHECK(result.detectionResult.has_value() &&
          result.detectionResult->confidence == CsvDelimiterConfidence::Low);
    CHECK(!result.parseResult.has_value());
}

TEST(builder_manual_delimiter_bypasses_gate) {
    CsvTableBuildOptions options;
    options.delimiterOverride = ',';
    options.headerMode = CsvHeaderMode::NoHeader;
    auto result = CsvTableBuilder::build("a,b,c", options);
    CHECK(result.status == CsvTableBuildStatus::Ready);
    CHECK(!result.delimiterWasAutomatic);
    CHECK(!result.detectionResult.has_value());
    CHECK(result.projection.has_value() && result.projection->displayedRowCount() == 1);
    CHECK((columnNames(*result.projection) ==
           std::vector<std::string>{"Column 1", "Column 2", "Column 3"}));
}

TEST(builder_invalid_override_rejected) {
    CsvTableBuildOptions options;
    options.delimiterOverride = '|';
    CHECK_THROWS(CsvTableBuilder::build("a|b", options));
}

// ──────────────────────────── CsvTableViewBuilder ───────────────────────────

namespace {
CsvTableProjection makeViewProjection() {
    CsvTableProjection projection;
    projection.columns = {{0, "Email", false}, {1, "Name", false}, {2, "Group", false}};
    auto makeRow = [](int sourceIndex, std::vector<std::string> values) {
        CsvTableRow row;
        row.sourceRecordIndex = sourceIndex;
        row.values = std::move(values);
        row.sourceSpan = {sourceIndex * 10, 5};
        return row;
    };
    projection.rows = {makeRow(1, {"alpha@example.invalid", "Alpha", "B"}),
                       makeRow(2, {"beta@example.invalid", "Beta", "b"}),
                       makeRow(3, {"gamma@other.invalid", "Gamma", "A"}),
                       makeRow(4, {"delta@example.invalid", "Delta", "B"})};
    projection.totalDataRecordCount = 4;
    projection.headerSourceRecordIndex = 0;
    projection.isRowLimited = false;
    return projection;
}
}  // namespace

TEST(view_blank_search_preserves_order) {
    CsvTableViewOptions options;
    options.searchText = "   ";
    auto result = CsvTableViewBuilder::build(makeViewProjection(), options);
    CHECK(!result.isFiltered());
    CHECK(!result.isSorted());
    CHECK((sourceIndexes(result.rows) == std::vector<int>{1, 2, 3, 4}));
}

TEST(view_all_column_search_case_insensitive) {
    CsvTableViewOptions options;
    options.searchText = "EXAMPLE.INVALID";
    auto result = CsvTableViewBuilder::build(makeViewProjection(), options);
    CHECK(result.isFiltered());
    CHECK(result.visibleRowCount() == 3);
    CHECK((sourceIndexes(result.rows) == std::vector<int>{1, 2, 4}));
}

TEST(view_column_search) {
    CsvTableViewOptions options;
    options.searchText = "beta";
    options.searchColumnIndex = 1;
    auto result = CsvTableViewBuilder::build(makeViewProjection(), options);
    CHECK(result.rows.size() == 1);
    CHECK(result.rows[0].sourceRecordIndex == 2);
}

TEST(view_ascending_sort_stable) {
    CsvTableViewOptions options;
    options.sortColumnIndex = 2;
    options.sortDirection = CsvTableSortDirection::Ascending;
    auto result = CsvTableViewBuilder::build(makeViewProjection(), options);
    CHECK(result.isSorted());
    CHECK((sourceIndexes(result.rows) == std::vector<int>{3, 1, 2, 4}));
}

TEST(view_descending_sort_stable) {
    CsvTableViewOptions options;
    options.sortColumnIndex = 2;
    options.sortDirection = CsvTableSortDirection::Descending;
    auto result = CsvTableViewBuilder::build(makeViewProjection(), options);
    CHECK((sourceIndexes(result.rows) == std::vector<int>{1, 2, 4, 3}));
}

TEST(view_filter_then_sort) {
    CsvTableViewOptions options;
    options.searchText = "example.invalid";
    options.sortColumnIndex = 1;
    options.sortDirection = CsvTableSortDirection::Descending;
    auto result = CsvTableViewBuilder::build(makeViewProjection(), options);
    CHECK((sourceIndexes(result.rows) == std::vector<int>{4, 2, 1}));
    CHECK(result.totalRowCount == 4);
    CHECK(result.visibleRowCount() == 3);
}

TEST(view_invalid_column_indexes) {
    for (int bad : {-1, 3}) {
        CsvTableViewOptions searchOptions;
        searchOptions.searchColumnIndex = bad;
        CHECK_THROWS(CsvTableViewBuilder::build(makeViewProjection(), searchOptions));
        CsvTableViewOptions sortOptions;
        sortOptions.sortColumnIndex = bad;
        CHECK_THROWS(CsvTableViewBuilder::build(makeViewProjection(), sortOptions));
    }
    CsvTableViewOptions directionOnly;
    directionOnly.sortDirection = CsvTableSortDirection::Ascending;
    CHECK_THROWS(CsvTableViewBuilder::build(makeViewProjection(), directionOnly));
}

TEST(view_does_not_mutate_projection) {
    auto projection = makeViewProjection();
    CsvTableViewOptions options;
    options.searchText = "example.invalid";
    options.sortColumnIndex = 1;
    options.sortDirection = CsvTableSortDirection::Descending;
    (void)CsvTableViewBuilder::build(projection, options);
    CHECK((sourceIndexes(projection.rows) == std::vector<int>{1, 2, 3, 4}));
}

// ──────────────────────────── CsvCellSearchIndex ────────────────────────────

namespace {
CsvTableViewResult makeView(const std::string &query, std::optional<int> column,
                            std::vector<std::vector<std::string>> rows) {
    CsvTableViewResult view;
    for (size_t i = 0; i < rows.size(); i++) {
        CsvTableRow row;
        row.sourceRecordIndex = static_cast<int>(i);
        row.values = rows[i];
        row.sourceSpan = {static_cast<int>(i) * 10, 1};
        view.rows.push_back(std::move(row));
    }
    view.totalRowCount = static_cast<int>(rows.size());
    view.effectiveSearchText = query;
    view.searchColumnIndex = column;
    return view;
}
}  // namespace

TEST(search_index_counts_cells_not_occurrences) {
    auto view = makeView("test", std::nullopt, {{"  TEST test  ", "other", "test"}});
    auto index = CsvCellSearchIndex::create(view);
    CHECK((index.cells() ==
           std::vector<CsvSearchCell>{{0, 0}, {0, 2}}));
}

TEST(search_index_column_scope) {
    auto index =
        CsvCellSearchIndex::create(makeView("test", 1, {{"test", "TEST"}, {"test", "no"}}));
    CHECK((index.cells() == std::vector<CsvSearchCell>{{0, 1}}));
}

TEST(search_index_empty_query) {
    CHECK(CsvCellSearchIndex::create(makeView("", std::nullopt, {{"", "value"}})).count() == 0);
}

TEST(search_index_navigation_wraps) {
    auto index = CsvCellSearchIndex::create(
        makeView("x", std::nullopt, {{"x", "x"}, {"no", "no"}, {"x", "no"}}));
    struct Case {
        int row, column;
        bool backwards;
        int expected;
    };
    for (const auto &c : std::vector<Case>{{-1, -1, false, 0},
                                           {-1, -1, true, 2},
                                           {0, 0, false, 1},
                                           {0, 0, true, 2},
                                           {1, 0, false, 2},
                                           {1, 0, true, 1},
                                           {2, 0, false, 0},
                                           {2, 0, true, 1},
                                           {10, 0, false, 0},
                                           {10, 0, true, 2}})
        CHECK(index.moveFrom(c.row, c.column, c.backwards) == c.expected);
}

TEST(search_index_empty_results_safe) {
    auto index = CsvCellSearchIndex::create(makeView("absent", std::nullopt, {{"value"}}));
    CHECK(index.moveFrom(0, 0, false) == -1);
    CHECK(index.moveFrom(-1, -1, true) == -1);
    CHECK(index.findIndex(0, 0) == -1);
}

TEST(search_index_invalid_addresses) {
    auto index = CsvCellSearchIndex::create(makeView("x", std::nullopt, {{"x", "x"}}));
    CHECK(index.findIndex(0, 2) == -1);
    CHECK(index.findIndex(-1, 0) == -1);
    CHECK(index.findIndex(0, -1) == -1);
    CHECK(index.findIndex(1, 0) == -1);
}

TEST(search_index_uses_effective_query_and_visible_rows) {
    CsvTableProjection projection;
    projection.columns = {{0, "Value", false}, {1, "Order", false}};
    auto makeRow = [](int index, std::vector<std::string> values) {
        CsvTableRow row;
        row.sourceRecordIndex = index;
        row.values = std::move(values);
        row.sourceSpan = {index * 10, 1};
        return row;
    };
    projection.rows = {makeRow(1, {"test", "B"}), makeRow(2, {"TEST", "A"}),
                       makeRow(3, {"other", "C"})};
    projection.totalDataRecordCount = 3;
    projection.headerSourceRecordIndex = 0;
    CsvTableViewOptions options;
    options.searchText = "  TeSt  ";
    options.sortColumnIndex = 1;
    options.sortDirection = CsvTableSortDirection::Ascending;
    auto view = CsvTableViewBuilder::build(projection, options);
    auto index = CsvCellSearchIndex::create(view);
    CHECK(view.effectiveSearchText == "TeSt");
    CHECK(view.rows[0].sourceRecordIndex == 2);
    CHECK((index.cells() == std::vector<CsvSearchCell>{{0, 0}, {1, 0}}));
}

TEST(search_index_large_no_reset) {
    CsvTableViewResult view;
    for (int i = 0; i < 10000; i++) {
        CsvTableRow row;
        row.sourceRecordIndex = i;
        row.values = {"match", "match"};
        row.sourceSpan = {i, 1};
        view.rows.push_back(std::move(row));
    }
    view.totalRowCount = 10000;
    view.effectiveSearchText = "match";
    auto index = CsvCellSearchIndex::create(view);
    CHECK(index.count() == 20000);
    CHECK(index.findIndex(9999, 1) == 19999);
    CHECK(index.moveFrom(9999, 1, false) == 0);
}

// ───────────────────────────── CsvEditSession ───────────────────────────────

TEST(session_unchanged_preview_exact) {
    const std::string source = kBom + "\"Name\",Note\r\nAlice,\"line1\nline2\"\nBob,\"x,y\"\r";
    auto context = makeContext(source);
    auto preview = context.session->createPreview();
    CHECK(!context.session->isDirty());
    CHECK(!preview.hasChanges());
    CHECK(preview.text == source);
    CHECK(preview.contentSha256 == context.snapshot.contentSha256);
}

TEST(session_set_cell_value_dirty_tracking) {
    auto context = makeContext("A,B\n1,2");
    auto &session = *context.session;
    CHECK(session.setCellValue(1, 1, "3"));
    CHECK(!session.setCellValue(1, 1, "3"));
    CHECK(session.isDirty());
    CHECK(session.isCellDirty(1, 1));
    CHECK(session.changedCellCount() == 1);
    CHECK(session.changedRecordCount() == 1);
    CHECK(session.getOriginalValue(1, 1) == "2");
    CHECK(session.getValue(1, 1) == "3");
    CHECK(session.revertCell(1, 1));
    CHECK(!session.isDirty());
    CHECK(session.createPreview().text == "A,B\n1,2");
}

TEST(session_revert_all) {
    auto context = makeContext("A,B\n1,2\n3,4");
    auto &session = *context.session;
    session.setCellValue(1, 0, "one");
    session.setCellValue(1, 1, "two");
    session.setCellValue(2, 0, "three");
    CHECK(session.changedCellCount() == 3);
    CHECK(session.changedRecordCount() == 2);
    CHECK(session.revertAll());
    CHECK(!session.revertAll());
    CHECK(session.createPreview().text == "A,B\n1,2\n3,4");
}

TEST(session_preview_rewrites_only_changed_record) {
    auto context = makeContext("Name,Note\r\nAlice,plain\nBob,\"already,quoted\"\r\n");
    context.session->setCellValue(1, 1, "x,y");
    auto preview = context.session->createPreview();
    CHECK(preview.text == "Name,Note\r\nAlice,\"x,y\"\nBob,\"already,quoted\"\r\n");
    CHECK(preview.changedCellCount == 1);
    CHECK(preview.changedRecordCount == 1);
}

TEST(session_padded_cell_extension) {
    auto context = makeContext("A,B\n1\n2,3,4");
    CHECK(context.session->getOriginalFieldCount(1) == 1);
    context.session->setCellValue(1, 1, "x");
    CHECK(context.session->createPreview().text == "A,B\n1,x\n2,3,4");
}

TEST(session_third_padded_cell) {
    auto context = makeContext("A,B\n1\n2,3,4");
    context.session->setCellValue(1, 2, "z");
    CHECK(context.session->createPreview().text == "A,B\n1,,z\n2,3,4");
}

TEST(session_cleared_trailing_field_keeps_field_count) {
    auto context = makeContext("A,B,C\n1,2,3");
    context.session->setCellValue(1, 2, "");
    CHECK(context.session->createPreview().text == "A,B,C\n1,2,");
}

TEST(session_reverting_padded_extension) {
    const std::string source = "A,B\n1\n2,3,4";
    auto context = makeContext(source);
    context.session->setCellValue(1, 2, "z");
    context.session->revertCell(1, 2);
    CHECK(!context.session->isDirty());
    CHECK(context.session->createPreview().text == source);
}

TEST(session_header_record_editable) {
    auto context = makeContext("Name,Age\nAlice,30");
    context.session->setCellValue(0, 0, "Full Name");
    CHECK(context.session->createPreview().text == "Full Name,Age\nAlice,30");
}

TEST(session_unicode_value) {
    auto context = makeContext("Name,City\nAnna,Budapest");
    context.session->setCellValue(1, 1, "東京 🗼");
    CHECK(context.session->createPreview().text == "Name,City\nAnna,東京 🗼");
}

TEST(session_parser_errors_rejected) {
    const std::string source = "A,B\n\"unterminated";
    auto snapshot = makeSnapshot(source);
    auto parseResult =
        CsvParser::parse(source, CsvDialect::create(',', '"', CsvHeaderMode::FirstRecord));
    auto projection = CsvTableProjector::create(parseResult);
    CHECK(parseResult.hasErrors());
    CHECK_THROWS(CsvEditSession::create(snapshot, parseResult, projection));
}

TEST(session_row_limited_rejected) {
    const std::string source = "A,B\n1,2\n3,4\n5,6";
    auto snapshot = makeSnapshot(source);
    auto parseResult =
        CsvParser::parse(source, CsvDialect::create(',', '"', CsvHeaderMode::FirstRecord));
    CsvTableProjectionOptions options;
    options.maximumRows = 1;
    auto projection = CsvTableProjector::create(parseResult, options);
    CHECK(projection.isRowLimited);
    CHECK_THROWS(CsvEditSession::create(snapshot, parseResult, projection));
}

TEST(session_foreign_parse_result_rejected) {
    auto parseResult =
        CsvParser::parse("A,B\n1,2", CsvDialect::create(',', '"', CsvHeaderMode::FirstRecord));
    auto projection = CsvTableProjector::create(parseResult);
    CHECK_THROWS(CsvEditSession::create(makeSnapshot("A,B\n9,9"), parseResult, projection));
}

TEST(session_apply_plan_states) {
    auto context = makeContext("A,B\n1,2");
    auto noChanges = context.session->createApplyPlan(context.snapshot);
    CHECK(noChanges.status == CsvEditApplyStatus::NoChanges);
    CHECK(!noChanges.isReady());

    context.session->setCellValue(1, 1, "3");
    auto ready = context.session->createApplyPlan(context.snapshot);
    CHECK(ready.status == CsvEditApplyStatus::Ready);
    CHECK(ready.preview.has_value() && ready.preview->text == "A,B\n1,3");
    CHECK(ready.changedCellCount == 1);

    auto differentPath = makeSnapshot(context.snapshot.text, "/Data/other.csv");
    CHECK(context.session->createApplyPlan(differentPath).status ==
          CsvEditApplyStatus::DocumentIdentityChanged);
    auto differentCodePage = makeSnapshot(context.snapshot.text, "/Data/sample.csv", 1250);
    CHECK(context.session->createApplyPlan(differentCodePage).status ==
          CsvEditApplyStatus::CodePageChanged);
    auto differentContent = makeSnapshot("A,B\n1,external");
    CHECK(context.session->createApplyPlan(differentContent).status ==
          CsvEditApplyStatus::ContentChanged);
}

TEST(session_path_case_insensitive_identity) {
    auto context = makeContext("A,B\n1,2", ',', CsvHeaderMode::FirstRecord, "/Data/Sample.csv");
    context.session->setCellValue(1, 1, "3");
    auto current = makeSnapshot(context.snapshot.text, "/data/sample.csv");
    CHECK(context.session->createApplyPlan(current).status == CsvEditApplyStatus::Ready);
}

TEST(session_invalid_indexes_rejected) {
    auto context = makeContext("A,B\n1,2");
    CHECK_THROWS(context.session->getValue(99, 0));
    CHECK_THROWS(context.session->getValue(1, -1));
    CHECK_THROWS(context.session->setCellValue(1, 2, "x"));
}

// ────────────────────────── Apply coordinator ───────────────────────────────

namespace {
class RecordingTarget : public IEditorReplacementTarget {
public:
    std::vector<std::string> calls;
    long long replacementByteLength = 9;
    bool throwOnBegin = false;
    bool throwOnReplace = false;
    bool throwOnSelection = false;

    void beginUndoAction() override {
        calls.push_back("BeginUndoAction");
        if (throwOnBegin) throw CsvError("synthetic begin failure");
    }
    long long replaceWholeDocument(const std::string &text) override {
        calls.push_back("ReplaceWholeDocument:" + text);
        if (throwOnReplace) throw CsvError("synthetic replace failure");
        return replacementByteLength;
    }
    void setSelection(long long anchorPosition, long long caretPosition) override {
        calls.push_back("SetSelection:" + std::to_string(anchorPosition) + ":" +
                        std::to_string(caretPosition));
        if (throwOnSelection) throw CsvError("synthetic selection failure");
    }
    void endUndoAction() override { calls.push_back("EndUndoAction"); }
};
}  // namespace

TEST(apply_no_changes_does_not_call_editor) {
    auto context = makeContext("A,B\n1,2");
    RecordingTarget target;
    auto result =
        CsvEditorApplyCoordinator::execute(*context.session, context.snapshot, target);
    CHECK(result.status == CsvEditorApplyStatus::NoChanges);
    CHECK(!result.wasApplied());
    CHECK(target.calls.empty());
}

TEST(apply_conflicts_do_not_call_editor) {
    struct Case {
        std::string path;
        int codePage;
        std::string text;
        CsvEditorApplyStatus expected;
    };
    for (const auto &c : std::vector<Case>{
             {"/Data/other.csv", 65001, "A,B\n1,2", CsvEditorApplyStatus::DocumentIdentityChanged},
             {"/Data/sample.csv", 1250, "A,B\n1,2", CsvEditorApplyStatus::CodePageChanged},
             {"/Data/sample.csv", 65001, "A,B\n1,external",
              CsvEditorApplyStatus::ContentChanged}}) {
        auto context = makeContext("A,B\n1,2");
        context.session->setCellValue(1, 1, "3");
        auto current = makeSnapshot(c.text, c.path, c.codePage);
        RecordingTarget target;
        auto result = CsvEditorApplyCoordinator::execute(*context.session, current, target);
        CHECK(result.status == c.expected);
        CHECK(!result.wasApplied());
        CHECK(result.changedCellCount == 1);
        CHECK(!result.replacementSha256.has_value());
        CHECK(target.calls.empty());
    }
}

TEST(apply_ready_plan_single_undo_order) {
    auto context = makeContext("A,B\n1,2", ',', CsvHeaderMode::FirstRecord, "/Data/sample.csv",
                               /*caret*/ 7, /*anchor*/ 3);
    context.session->setCellValue(1, 1, "three");
    RecordingTarget target;
    target.replacementByteLength = 17;
    auto result =
        CsvEditorApplyCoordinator::execute(*context.session, context.snapshot, target);
    CHECK(result.status == CsvEditorApplyStatus::Applied);
    CHECK(result.selectionRestored);
    CHECK(result.changedCellCount == 1);
    CHECK(result.changedRecordCount == 1);
    CHECK(result.replacementSha256.has_value());
    CHECK((target.calls ==
           std::vector<std::string>{"BeginUndoAction", "ReplaceWholeDocument:A,B\n1,three",
                                    "SetSelection:3:7", "EndUndoAction"}));
}

TEST(apply_selection_clamped) {
    auto context = makeContext("A,B\n1,2", ',', CsvHeaderMode::FirstRecord, "/Data/sample.csv",
                               /*caret*/ 99, /*anchor*/ 88);
    context.session->setCellValue(1, 1, "");
    RecordingTarget target;
    target.replacementByteLength = 5;
    auto result =
        CsvEditorApplyCoordinator::execute(*context.session, context.snapshot, target);
    CHECK(result.selectionRestored);
    bool found = false;
    for (const auto &call : target.calls)
        if (call == "SetSelection:5:5") found = true;
    CHECK(found);
}

TEST(apply_negative_length_throws_and_ends_undo) {
    auto context = makeContext("A,B\n1,2", ',', CsvHeaderMode::FirstRecord, "/Data/sample.csv", 7,
                               3);
    context.session->setCellValue(1, 1, "3");
    RecordingTarget target;
    target.replacementByteLength = -1;
    CHECK_THROWS(CsvEditorApplyCoordinator::execute(*context.session, context.snapshot, target));
    CHECK((target.calls == std::vector<std::string>{"BeginUndoAction",
                                                    "ReplaceWholeDocument:A,B\n1,3",
                                                    "EndUndoAction"}));
}

TEST(apply_replace_failure_still_ends_undo) {
    auto context = makeContext("A,B\n1,2", ',', CsvHeaderMode::FirstRecord, "/Data/sample.csv", 7,
                               3);
    context.session->setCellValue(1, 1, "3");
    RecordingTarget target;
    target.throwOnReplace = true;
    CHECK_THROWS(CsvEditorApplyCoordinator::execute(*context.session, context.snapshot, target));
    CHECK((target.calls == std::vector<std::string>{"BeginUndoAction",
                                                    "ReplaceWholeDocument:A,B\n1,3",
                                                    "EndUndoAction"}));
}

TEST(apply_selection_failure_reports_applied) {
    auto context = makeContext("A,B\n1,2", ',', CsvHeaderMode::FirstRecord, "/Data/sample.csv", 7,
                               3);
    context.session->setCellValue(1, 1, "3");
    RecordingTarget target;
    target.replacementByteLength = 9;
    target.throwOnSelection = true;
    auto result =
        CsvEditorApplyCoordinator::execute(*context.session, context.snapshot, target);
    CHECK(result.status == CsvEditorApplyStatus::Applied);
    CHECK(!result.selectionRestored);
    CHECK(target.calls.size() == 4 && target.calls[3] == "EndUndoAction");
}

TEST(apply_begin_failure_does_not_end_undo) {
    auto context = makeContext("A,B\n1,2", ',', CsvHeaderMode::FirstRecord, "/Data/sample.csv", 7,
                               3);
    context.session->setCellValue(1, 1, "3");
    RecordingTarget target;
    target.throwOnBegin = true;
    CHECK_THROWS(CsvEditorApplyCoordinator::execute(*context.session, context.snapshot, target));
    CHECK((target.calls == std::vector<std::string>{"BeginUndoAction"}));
}

int main() { return minitest::runAll(); }
