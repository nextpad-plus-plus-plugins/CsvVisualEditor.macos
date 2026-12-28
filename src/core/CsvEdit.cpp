#include "CsvEdit.h"

#include <algorithm>
#include <set>

#include "CsvText.h"
#include "CsvUtf8.h"

namespace csv {

// ── ActiveDocumentSnapshot ──────────────────────────────────────────────────

namespace {
std::string trimWhitespace(const std::string &s) {
    size_t begin = 0;
    while (begin < s.size()) {
        size_t next = begin;
        if (!isUnicodeWhitespace(utf8Next(s, next))) break;
        begin = next;
    }
    size_t end = s.size();
    while (end > begin) {
        size_t p = end - 1;
        while (p > begin && (static_cast<unsigned char>(s[p]) & 0xC0) == 0x80) p--;
        size_t next = p;
        if (!isUnicodeWhitespace(utf8Next(s, next))) break;
        end = p;
    }
    return s.substr(begin, end - begin);
}

std::string displayNameFor(const std::string &documentPath) {
    if (isNullOrWhitespace(documentPath)) return "Untitled";
    const size_t slash = documentPath.find_last_of('/');
    const std::string fileName =
        slash == std::string::npos ? documentPath : documentPath.substr(slash + 1);
    return isNullOrWhitespace(fileName) ? documentPath : fileName;
}
}  // namespace

ActiveDocumentSnapshot ActiveDocumentSnapshot::create(const std::string &documentPath,
                                                      std::string text, long long editorByteLength,
                                                      int codePage, long long caretPosition,
                                                      long long anchorPosition, bool isModified,
                                                      double capturedAtUnixTime) {
    if (editorByteLength < 0) throw CsvError("Editor byte length cannot be negative.");
    if (caretPosition < 0) throw CsvError("Caret position cannot be negative.");
    if (anchorPosition < 0) throw CsvError("Anchor position cannot be negative.");
    ActiveDocumentSnapshot snapshot;
    snapshot.documentPath = trimWhitespace(documentPath);
    snapshot.displayName = displayNameFor(snapshot.documentPath);
    snapshot.contentSha256 = sha256HexLower(text);
    snapshot.text = std::move(text);
    snapshot.editorByteLength = editorByteLength;
    snapshot.codePage = codePage;
    snapshot.caretPosition = caretPosition;
    snapshot.anchorPosition = anchorPosition;
    snapshot.isModified = isModified;
    snapshot.capturedAtUnixTime = capturedAtUnixTime;
    return snapshot;
}

bool CsvEditSessionBaseline::isSameDocument(const ActiveDocumentSnapshot &snapshot) const {
    if (!documentPath.empty() || !snapshot.documentPath.empty())
        return equalsCI(documentPath, snapshot.documentPath);
    return displayName == snapshot.displayName;
}

// ── CsvSerializationPolicy ──────────────────────────────────────────────────

namespace {

std::string readLineBreak(const std::string &text, size_t index) {
    return text[index] == '\r' && index + 1 < text.size() && text[index + 1] == '\n'
               ? "\r\n"
               : std::string(1, text[index]);
}

std::optional<std::string> findFirstRecordSeparator(const std::string &sourceText,
                                                    const CsvDialect &dialect) {
    bool fieldAtStart = true;
    bool inQuotedField = false;
    bool afterClosingQuote = false;
    for (size_t index = 0; index < sourceText.size(); index++) {
        const char current = sourceText[index];
        if (inQuotedField) {
            if (current != dialect.quote) continue;
            if (index + 1 < sourceText.size() && sourceText[index + 1] == dialect.quote) {
                index++;
                continue;
            }
            inQuotedField = false;
            afterClosingQuote = true;
            continue;
        }
        if (afterClosingQuote) {
            if (current == dialect.delimiter) {
                fieldAtStart = true;
                afterClosingQuote = false;
                continue;
            }
            if (current == '\r' || current == '\n') return readLineBreak(sourceText, index);
            fieldAtStart = false;
            afterClosingQuote = false;
            continue;
        }
        if (fieldAtStart && current == dialect.quote) {
            fieldAtStart = false;
            inQuotedField = true;
            continue;
        }
        if (current == dialect.delimiter) {
            fieldAtStart = true;
            continue;
        }
        if (current == '\r' || current == '\n') return readLineBreak(sourceText, index);
        fieldAtStart = false;
    }
    return std::nullopt;
}

bool endsWithLineBreak(const std::string &value) {
    return !value.empty() && (value.back() == '\r' || value.back() == '\n');
}

void validateNewLine(const std::string &newLine) {
    if (newLine != "\r\n" && newLine != "\n" && newLine != "\r")
        throw CsvError("The record separator must be CRLF, LF, or CR.");
}

const std::string kUtf8Bom = "\xEF\xBB\xBF";

}  // namespace

CsvSerializationPolicy CsvSerializationPolicy::create(const CsvDialect &dialect,
                                                      const std::string &newLine,
                                                      bool hasTerminalNewLine,
                                                      bool hasLeadingBom) {
    validateNewLine(newLine);
    CsvSerializationPolicy policy;
    policy.delimiter = dialect.delimiter;
    policy.quote = dialect.quote;
    policy.newLine = newLine;
    policy.hasTerminalNewLine = hasTerminalNewLine;
    policy.hasLeadingBom = hasLeadingBom;
    return policy;
}

CsvSerializationPolicy CsvSerializationPolicy::detect(const std::string &sourceText,
                                                      const CsvDialect &dialect) {
    CsvSerializationPolicy policy;
    policy.delimiter = dialect.delimiter;
    policy.quote = dialect.quote;
    policy.newLine = findFirstRecordSeparator(sourceText, dialect).value_or("\r\n");
    policy.hasTerminalNewLine = endsWithLineBreak(sourceText);
    policy.hasLeadingBom = sourceText.rfind(kUtf8Bom, 0) == 0;
    return policy;
}

// ── CsvSerializer ───────────────────────────────────────────────────────────

namespace {

bool requiresQuotes(const std::string &value, const CsvSerializationPolicy &policy) {
    if (value.find(policy.delimiter) != std::string::npos ||
        value.find(policy.quote) != std::string::npos ||
        value.find('\r') != std::string::npos || value.find('\n') != std::string::npos)
        return true;
    if (value.empty()) return false;
    // Leading/trailing Unicode whitespace forces quoting (char.IsWhiteSpace parity).
    size_t i = 0;
    if (isUnicodeWhitespace(utf8Next(value, i))) return true;
    size_t p = value.size() - 1;
    while (p > 0 && (static_cast<unsigned char>(value[p]) & 0xC0) == 0x80) p--;
    size_t next = p;
    return isUnicodeWhitespace(utf8Next(value, next));
}

void appendField(std::string &builder, const std::string &value,
                 const CsvSerializationPolicy &policy) {
    if (!requiresQuotes(value, policy)) {
        builder += value;
        return;
    }
    builder.push_back(policy.quote);
    for (char character : value) {
        if (character == policy.quote) builder.push_back(policy.quote);
        builder.push_back(character);
    }
    builder.push_back(policy.quote);
}

void appendRecord(std::string &builder, const std::vector<std::string> &values, int fieldCount,
                  const CsvSerializationPolicy &policy) {
    if (fieldCount <= 0)
        throw CsvError("A serialized CSV record must contain at least one field.");
    if (fieldCount > static_cast<int>(values.size()))
        throw CsvError("The field count cannot exceed the supplied value count.");
    for (int fieldIndex = 0; fieldIndex < fieldCount; fieldIndex++) {
        if (fieldIndex > 0) builder.push_back(policy.delimiter);
        appendField(builder, values[static_cast<size_t>(fieldIndex)], policy);
    }
}

}  // namespace

std::string CsvSerializer::serializeRecords(const std::vector<std::vector<std::string>> &records,
                                            const CsvSerializationPolicy &policy) {
    std::string builder;
    if (policy.hasLeadingBom) builder += kUtf8Bom;
    for (size_t recordIndex = 0; recordIndex < records.size(); recordIndex++) {
        const auto &record = records[recordIndex];
        appendRecord(builder, record, static_cast<int>(record.size()), policy);
        if (recordIndex + 1 < records.size() || policy.hasTerminalNewLine)
            builder += policy.newLine;
    }
    return builder;
}

std::string CsvSerializer::serializeRecord(const std::vector<std::string> &values, int fieldCount,
                                           const CsvSerializationPolicy &policy) {
    std::string builder;
    appendRecord(builder, values, fieldCount, policy);
    return builder;
}

// ── CsvEditSession ──────────────────────────────────────────────────────────

int CsvEditSession::EditableRecord::serializedFieldCount() const {
    for (int index = static_cast<int>(currentValues.size()) - 1; index >= originalFieldCount;
         index--) {
        if (!currentValues[static_cast<size_t>(index)].empty()) return index + 1;
    }
    return originalFieldCount;
}

void CsvEditSession::EditableRecord::reset() {
    currentValues = originalValues;
    std::fill(dirtyCells.begin(), dirtyCells.end(), false);
    dirtyCellCount = 0;
}

namespace {

void validateEditableProjection(const ActiveDocumentSnapshot &snapshot,
                                const CsvParseResult &parseResult,
                                const CsvTableProjection &projection) {
    if (parseResult.hasErrors())
        throw CsvError("Editing cannot start while the parsed CSV contains errors.");
    ensureParseMatchesSnapshot(snapshot.text, parseResult);
    if (projection.isRowLimited ||
        projection.displayedRowCount() != projection.totalDataRecordCount)
        throw CsvError("Editing cannot start from a row-limited visual projection.");

    int maximumFieldCount = 0;
    for (const auto &record : parseResult.records)
        maximumFieldCount = std::max(maximumFieldCount, record.fieldCount());
    if (projection.columnCount() != maximumFieldCount)
        throw CsvError("The visual projection does not contain every parsed CSV column.");

    const int headerCount = projection.headerSourceRecordIndex.has_value() ? 1 : 0;
    const int expectedDataRecordCount =
        static_cast<int>(parseResult.records.size()) - headerCount;
    if (projection.totalDataRecordCount != expectedDataRecordCount)
        throw CsvError("The visual projection does not represent every parsed data record.");

    std::vector<int> expected;
    for (const auto &record : parseResult.records)
        if (!projection.headerSourceRecordIndex.has_value() ||
            record.index != *projection.headerSourceRecordIndex)
            expected.push_back(record.index);
    std::vector<int> projected;
    for (const auto &row : projection.rows) projected.push_back(row.sourceRecordIndex);
    if (expected != projected)
        throw CsvError("The visual projection record order differs from the parser source order.");

    for (const auto &record : parseResult.records)
        if (record.sourceSpan.end() > static_cast<int>(snapshot.text.size()))
            throw CsvError("Parser source spans exceed the active editor snapshot.");
}

}  // namespace

std::shared_ptr<CsvEditSession> CsvEditSession::create(const ActiveDocumentSnapshot &snapshot,
                                                       const CsvParseResult &parseResult,
                                                       const CsvTableProjection &projection) {
    validateEditableProjection(snapshot, parseResult, projection);

    auto session = std::shared_ptr<CsvEditSession>(new CsvEditSession());
    session->originalText_ = snapshot.text;
    session->baseline_ = {snapshot.documentPath, snapshot.displayName, snapshot.contentSha256,
                          snapshot.codePage, snapshot.capturedAtUnixTime};
    session->policy_ = CsvSerializationPolicy::detect(snapshot.text, parseResult.dialect);
    session->headerSourceRecordIndex_ = projection.headerSourceRecordIndex;
    session->columnCount_ = projection.columnCount();

    if (parseResult.records.empty()) {
        session->sourcePrefix_ = snapshot.text;
        return session;
    }
    session->sourcePrefix_ =
        snapshot.text.substr(0, static_cast<size_t>(parseResult.records[0].sourceSpan.start));

    std::string rebuilt = session->sourcePrefix_;
    for (size_t index = 0; index < parseResult.records.size(); index++) {
        const CsvRecord &sourceRecord = parseResult.records[index];
        const int nextRecordStart = index + 1 < parseResult.records.size()
                                        ? parseResult.records[index + 1].sourceSpan.start
                                        : static_cast<int>(snapshot.text.size());
        if (sourceRecord.sourceSpan.end() > nextRecordStart ||
            nextRecordStart > static_cast<int>(snapshot.text.size()))
            throw CsvError(
                "Parser source spans do not form a valid ordered view of the editor snapshot.");

        EditableRecord record;
        record.sourceRecordIndex = sourceRecord.index;
        record.originalFieldCount = sourceRecord.fieldCount();
        record.originalValues.assign(static_cast<size_t>(projection.columnCount()), "");
        for (size_t fieldIndex = 0; fieldIndex < sourceRecord.cells.size(); fieldIndex++)
            record.originalValues[fieldIndex] = sourceRecord.cells[fieldIndex].value;
        record.currentValues = record.originalValues;
        record.dirtyCells.assign(record.originalValues.size(), false);
        record.rawRecordText = snapshot.text.substr(
            static_cast<size_t>(sourceRecord.sourceSpan.start),
            static_cast<size_t>(sourceRecord.sourceSpan.length));
        record.separatorAfter = snapshot.text.substr(
            static_cast<size_t>(sourceRecord.sourceSpan.end()),
            static_cast<size_t>(nextRecordStart - sourceRecord.sourceSpan.end()));
        rebuilt += record.rawRecordText;
        rebuilt += record.separatorAfter;

        session->recordsBySourceIndex_[record.sourceRecordIndex] = session->records_.size();
        session->sourceRecordIndexes_.push_back(record.sourceRecordIndex);
        session->records_.push_back(std::move(record));
    }
    if (rebuilt != snapshot.text)
        throw CsvError(
            "Parser source spans do not reconstruct the active editor snapshot exactly.");
    return session;
}

const CsvEditSession::EditableRecord &CsvEditSession::record(int sourceRecordIndex) const {
    const auto it = recordsBySourceIndex_.find(sourceRecordIndex);
    if (it == recordsBySourceIndex_.end())
        throw CsvError("The source record is not part of this edit session.");
    return records_[it->second];
}

CsvEditSession::EditableRecord &CsvEditSession::record(int sourceRecordIndex) {
    const auto it = recordsBySourceIndex_.find(sourceRecordIndex);
    if (it == recordsBySourceIndex_.end())
        throw CsvError("The source record is not part of this edit session.");
    return records_[it->second];
}

void CsvEditSession::validateColumnIndex(int columnIndex) const {
    if (columnIndex < 0 || columnIndex >= columnCount_)
        throw CsvError("The column index must identify an editable CSV column.");
}

const std::string &CsvEditSession::getValue(int sourceRecordIndex, int columnIndex) const {
    validateColumnIndex(columnIndex);
    return record(sourceRecordIndex).currentValues[static_cast<size_t>(columnIndex)];
}

const std::string &CsvEditSession::getOriginalValue(int sourceRecordIndex,
                                                    int columnIndex) const {
    validateColumnIndex(columnIndex);
    return record(sourceRecordIndex).originalValues[static_cast<size_t>(columnIndex)];
}

int CsvEditSession::getOriginalFieldCount(int sourceRecordIndex) const {
    return record(sourceRecordIndex).originalFieldCount;
}

bool CsvEditSession::isCellDirty(int sourceRecordIndex, int columnIndex) const {
    validateColumnIndex(columnIndex);
    return record(sourceRecordIndex).dirtyCells[static_cast<size_t>(columnIndex)];
}

bool CsvEditSession::setCellValue(int sourceRecordIndex, int columnIndex,
                                  const std::string &value) {
    validateColumnIndex(columnIndex);
    EditableRecord &rec = record(sourceRecordIndex);
    if (rec.currentValues[static_cast<size_t>(columnIndex)] == value) return false;

    const bool recordWasDirty = rec.dirtyCellCount > 0;
    const bool cellWasDirty = rec.dirtyCells[static_cast<size_t>(columnIndex)];

    rec.currentValues[static_cast<size_t>(columnIndex)] = value;
    const bool cellIsDirty = rec.originalValues[static_cast<size_t>(columnIndex)] != value;
    rec.dirtyCells[static_cast<size_t>(columnIndex)] = cellIsDirty;

    if (cellWasDirty != cellIsDirty) {
        rec.dirtyCellCount += cellIsDirty ? 1 : -1;
        changedCellCount_ += cellIsDirty ? 1 : -1;
    }
    const bool recordIsDirty = rec.dirtyCellCount > 0;
    if (recordWasDirty != recordIsDirty) changedRecordCount_ += recordIsDirty ? 1 : -1;
    return true;
}

bool CsvEditSession::revertCell(int sourceRecordIndex, int columnIndex) {
    return setCellValue(sourceRecordIndex, columnIndex,
                        getOriginalValue(sourceRecordIndex, columnIndex));
}

bool CsvEditSession::revertAll() {
    if (!isDirty()) return false;
    for (auto &rec : records_) rec.reset();
    changedCellCount_ = 0;
    changedRecordCount_ = 0;
    return true;
}

CsvEditPreview CsvEditSession::createPreview() const {
    CsvEditPreview preview;
    if (!isDirty()) {
        preview.text = originalText_;
        preview.contentSha256 = sha256HexLower(preview.text);
        return preview;
    }
    std::string builder = sourcePrefix_;
    for (const auto &rec : records_) {
        if (rec.dirtyCellCount == 0)
            builder += rec.rawRecordText;
        else
            builder += CsvSerializer::serializeRecord(rec.currentValues,
                                                      rec.serializedFieldCount(), policy_);
        builder += rec.separatorAfter;
    }
    preview.text = std::move(builder);
    preview.changedCellCount = changedCellCount_;
    preview.changedRecordCount = changedRecordCount_;
    preview.contentSha256 = sha256HexLower(preview.text);
    return preview;
}

CsvEditApplyPlan CsvEditSession::createApplyPlan(
    const ActiveDocumentSnapshot &currentSnapshot) const {
    CsvEditApplyPlan plan;
    if (!isDirty()) {
        plan.status = CsvEditApplyStatus::NoChanges;
        return plan;
    }
    plan.changedCellCount = changedCellCount_;
    if (!baseline_.isSameDocument(currentSnapshot)) {
        plan.status = CsvEditApplyStatus::DocumentIdentityChanged;
        return plan;
    }
    if (baseline_.codePage != currentSnapshot.codePage) {
        plan.status = CsvEditApplyStatus::CodePageChanged;
        return plan;
    }
    if (baseline_.contentSha256 != currentSnapshot.contentSha256) {
        plan.status = CsvEditApplyStatus::ContentChanged;
        return plan;
    }
    plan.status = CsvEditApplyStatus::Ready;
    plan.preview = createPreview();
    return plan;
}

// ── CsvEditRowId ────────────────────────────────────────────────────────────

CsvEditRowId CsvEditRowId::fromSourceRecord(int sourceRecordIndex) {
    if (sourceRecordIndex < 0) throw CsvError("Source record index cannot be negative.");
    return {static_cast<long long>(sourceRecordIndex)};
}

CsvEditRowId CsvEditRowId::fromInsertedSequence(long long sequence) {
    if (sequence >= 0) throw CsvError("Inserted sequence values must be negative.");
    return {sequence};
}

std::string CsvEditRowId::toString() const {
    return isInserted() ? "new:" + std::to_string(-value) : "source:" + std::to_string(value);
}

// ── CsvRowEditModel ─────────────────────────────────────────────────────────

std::shared_ptr<CsvRowEditModel> CsvRowEditModel::create(const ActiveDocumentSnapshot &snapshot,
                                                         const CsvParseResult &parseResult,
                                                         std::shared_ptr<CsvEditSession> session,
                                                         const CsvTableProjection &projection) {
    if (session == nullptr) throw CsvError("The structural row model requires an edit session.");
    ensureParseMatchesSnapshot(snapshot.text, parseResult);

    if (!session->baseline().isSameDocument(snapshot) ||
        snapshot.codePage != session->baseline().codePage ||
        snapshot.contentSha256 != session->baseline().contentSha256)
        throw CsvError(
            "The structural row model and edit session must use the same editor snapshot, "
            "document identity, and code page.");
    if (parseResult.dialect.delimiter != session->serializationPolicy().delimiter ||
        parseResult.dialect.quote != session->serializationPolicy().quote)
        throw CsvError("The structural row model and edit session must use the same CSV dialect.");
    {
        std::vector<int> parsed;
        for (const auto &record : parseResult.records) parsed.push_back(record.index);
        if (parsed != session->sourceRecordIndexes())
            throw CsvError(
                "The structural row model and edit session must represent the same source "
                "records.");
    }
    if (projection.headerSourceRecordIndex != session->headerSourceRecordIndex())
        throw CsvError(
            "The structural row model and edit session must use the same header record.");
    if (projection.columnCount() != session->columnCount())
        throw CsvError(
            "The structural row model requires the same complete column set as the edit "
            "session.");
    if (projection.isRowLimited ||
        projection.displayedRowCount() != projection.totalDataRecordCount)
        throw CsvError("Structural row editing cannot start from a row-limited projection.");
    {
        std::vector<int> expected;
        for (int index : session->sourceRecordIndexes())
            if (!session->headerSourceRecordIndex().has_value() ||
                index != *session->headerSourceRecordIndex())
                expected.push_back(index);
        std::vector<int> projected;
        for (const auto &row : projection.rows) projected.push_back(row.sourceRecordIndex);
        if (expected != projected)
            throw CsvError("The structural row model requires complete source-order data rows.");
    }

    auto model = std::shared_ptr<CsvRowEditModel>(new CsvRowEditModel());
    model->session_ = std::move(session);
    model->columnCount_ = model->session_->columnCount();

    model->sourcePrefix_ =
        parseResult.records.empty()
            ? snapshot.text
            : snapshot.text.substr(0, static_cast<size_t>(parseResult.records[0].sourceSpan.start));

    std::string rebuilt = model->sourcePrefix_;
    for (size_t index = 0; index < parseResult.records.size(); index++) {
        const CsvRecord &sourceRecord = parseResult.records[index];
        const int nextRecordStart = index + 1 < parseResult.records.size()
                                        ? parseResult.records[index + 1].sourceSpan.start
                                        : static_cast<int>(snapshot.text.size());
        if (sourceRecord.sourceSpan.end() > nextRecordStart ||
            nextRecordStart > static_cast<int>(snapshot.text.size()))
            throw CsvError(
                "Parser source spans do not form a valid ordered view of the editor snapshot.");
        SourceRecordState state;
        state.rawRecordText = snapshot.text.substr(
            static_cast<size_t>(sourceRecord.sourceSpan.start),
            static_cast<size_t>(sourceRecord.sourceSpan.length));
        state.separatorAfter = snapshot.text.substr(
            static_cast<size_t>(sourceRecord.sourceSpan.end()),
            static_cast<size_t>(nextRecordStart - sourceRecord.sourceSpan.end()));
        rebuilt += state.rawRecordText;
        rebuilt += state.separatorAfter;
        model->sourceRecordsByIndex_[sourceRecord.index] = std::move(state);
    }
    if (rebuilt != snapshot.text)
        throw CsvError(
            "Parser source spans do not reconstruct the active editor snapshot exactly.");

    for (const auto &projectedRow : projection.rows) {
        auto row = std::make_shared<RowState>();
        row->id = CsvEditRowId::fromSourceRecord(projectedRow.sourceRecordIndex);
        model->rows_.push_back(row);
        model->rowsById_[row->id.value] = row;
        model->baselineOrder_.push_back(row->id);
    }
    model->originalTerminalSeparator_ =
        parseResult.records.empty()
            ? ""
            : model->sourceRecordsByIndex_[parseResult.records.back().index].separatorAfter;
    return model;
}

int CsvRowEditModel::visibleRowCount() const {
    int count = 0;
    for (const auto &row : rows_)
        if (!row->isDeleted) count++;
    return count;
}

int CsvRowEditModel::insertedRowCount() const {
    int count = 0;
    for (const auto &row : rows_)
        if (row->id.isInserted()) count++;
    return count;
}

int CsvRowEditModel::deletedRowCount() const {
    int count = 0;
    for (const auto &row : rows_)
        if (!row->id.isInserted() && row->isDeleted) count++;
    return count;
}

int CsvRowEditModel::changedRowCount() const {
    int changedRows = session_->changedRecordCount() + insertedRowCount() + deletedRowCount();
    for (const auto &row : rows_) {
        if (!row->id.isInserted() && row->isDeleted &&
            isSourceRowCellDirty(*row->id.sourceRecordIndex()))
            changedRows--;
    }
    return changedRows;
}

CsvRowEditModel::RowState &CsvRowEditModel::state(const CsvEditRowId &id) {
    const auto it = rowsById_.find(id.value);
    if (it == rowsById_.end())
        throw CsvError("The row ID is not part of this structural edit model.");
    return *it->second;
}

const CsvRowEditModel::RowState &CsvRowEditModel::state(const CsvEditRowId &id) const {
    const auto it = rowsById_.find(id.value);
    if (it == rowsById_.end())
        throw CsvError("The row ID is not part of this structural edit model.");
    return *it->second;
}

std::vector<std::string> CsvRowEditModel::sourceValues(int sourceRecordIndex) const {
    std::vector<std::string> values(static_cast<size_t>(columnCount_));
    for (int columnIndex = 0; columnIndex < columnCount_; columnIndex++)
        values[static_cast<size_t>(columnIndex)] =
            session_->getValue(sourceRecordIndex, columnIndex);
    return values;
}

bool CsvRowEditModel::isSourceRowCellDirty(int sourceRecordIndex) const {
    for (int columnIndex = 0; columnIndex < columnCount_; columnIndex++)
        if (session_->isCellDirty(sourceRecordIndex, columnIndex)) return true;
    return false;
}

CsvEditRowSnapshot CsvRowEditModel::toSnapshot(const RowState &row) const {
    CsvEditRowSnapshot snapshot;
    snapshot.id = row.id;
    snapshot.values =
        row.id.isInserted() ? *row.insertedValues : sourceValues(*row.id.sourceRecordIndex());
    snapshot.isDeleted = row.isDeleted;
    return snapshot;
}

std::vector<CsvEditRowSnapshot> CsvRowEditModel::getVisibleRows() const {
    std::vector<CsvEditRowSnapshot> result;
    for (const auto &row : rows_)
        if (!row->isDeleted) result.push_back(toSnapshot(*row));
    return result;
}

std::vector<CsvEditRowSnapshot> CsvRowEditModel::getAllRows() const {
    std::vector<CsvEditRowSnapshot> result;
    for (const auto &row : rows_) result.push_back(toSnapshot(*row));
    return result;
}

CsvEditRowSnapshot CsvRowEditModel::getRow(const CsvEditRowId &id) const {
    return toSnapshot(state(id));
}

bool CsvRowEditModel::setCellValue(const CsvEditRowId &id, int columnIndex,
                                   const std::string &value) {
    if (columnIndex < 0 || columnIndex >= columnCount_)
        throw CsvError("The column index must identify an editable CSV column.");
    RowState &row = state(id);
    if (row.isDeleted)
        throw CsvError("A deleted row cannot be edited until it is restored.");
    if (!row.id.isInserted())
        return session_->setCellValue(*row.id.sourceRecordIndex(), columnIndex, value);
    if ((*row.insertedValues)[static_cast<size_t>(columnIndex)] == value) return false;
    (*row.insertedValues)[static_cast<size_t>(columnIndex)] = value;
    return true;
}

CsvEditRowId CsvRowEditModel::insertAt(size_t index, const std::vector<std::string> *values) {
    if (columnCount_ <= 0)
        throw CsvError("A row cannot be inserted when the editable CSV has no columns.");
    if (values != nullptr && static_cast<int>(values->size()) > columnCount_)
        throw CsvError(
            "An inserted row cannot contain more values than the editable table has columns.");
    const CsvEditRowId id = CsvEditRowId::fromInsertedSequence(nextInsertedSequence_--);
    auto row = std::make_shared<RowState>();
    row->id = id;
    row->insertedValues = std::vector<std::string>(static_cast<size_t>(columnCount_));
    if (values != nullptr)
        for (size_t i = 0; i < values->size(); i++) (*row->insertedValues)[i] = (*values)[i];
    rows_.insert(rows_.begin() + static_cast<long>(index), row);
    rowsById_[id.value] = row;
    return id;
}

CsvEditRowId CsvRowEditModel::appendRow(const std::vector<std::string> *values) {
    return insertAt(rows_.size(), values);
}

CsvEditRowId CsvRowEditModel::insertRowBefore(const CsvEditRowId &anchorId,
                                              const std::vector<std::string> *values) {
    const RowState &anchor = state(anchorId);
    if (anchor.isDeleted)
        throw CsvError("A deleted row cannot be used as an insertion anchor.");
    for (size_t i = 0; i < rows_.size(); i++)
        if (rows_[i]->id == anchorId) return insertAt(i, values);
    throw CsvError("The row ID is not part of this structural edit model.");
}

CsvEditRowId CsvRowEditModel::insertRowAfter(const CsvEditRowId &anchorId,
                                             const std::vector<std::string> *values) {
    const RowState &anchor = state(anchorId);
    if (anchor.isDeleted)
        throw CsvError("A deleted row cannot be used as an insertion anchor.");
    for (size_t i = 0; i < rows_.size(); i++)
        if (rows_[i]->id == anchorId) return insertAt(i + 1, values);
    throw CsvError("The row ID is not part of this structural edit model.");
}

bool CsvRowEditModel::deleteRow(const CsvEditRowId &id) {
    RowState &row = state(id);
    if (row.id.isInserted()) {
        rows_.erase(std::remove_if(rows_.begin(), rows_.end(),
                                   [&](const auto &r) { return r->id == id; }),
                    rows_.end());
        rowsById_.erase(id.value);
        return true;
    }
    if (row.isDeleted) return false;
    row.isDeleted = true;
    return true;
}

bool CsvRowEditModel::restoreDeletedRow(const CsvEditRowId &id) {
    RowState &row = state(id);
    if (row.id.isInserted())
        throw CsvError(
            "An inserted row that was deleted cancels its insertion and cannot be restored by "
            "ID.");
    if (!row.isDeleted) return false;
    row.isDeleted = false;
    return true;
}

bool CsvRowEditModel::revertAll() {
    if (!isDirty()) return false;
    session_->revertAll();
    std::map<long long, std::shared_ptr<RowState>> sourceRows;
    for (const auto &row : rows_)
        if (!row->id.isInserted()) sourceRows[row->id.value] = row;
    rows_.clear();
    rowsById_.clear();
    for (const auto &id : baselineOrder_) {
        auto row = sourceRows.at(id.value);
        row->isDeleted = false;
        rows_.push_back(row);
        rowsById_[id.value] = row;
    }
    return true;
}

CsvRowEditPreview CsvRowEditModel::createPreview() const {
    struct OutputRow {
        std::optional<int> sourceRecordIndex;
        const std::vector<std::string> *insertedValues = nullptr;
    };
    std::vector<OutputRow> outputRows;
    if (session_->headerSourceRecordIndex().has_value())
        outputRows.push_back({*session_->headerSourceRecordIndex(), nullptr});
    for (const auto &row : rows_) {
        if (row->isDeleted) continue;
        if (row->id.isInserted())
            outputRows.push_back({std::nullopt, &*row->insertedValues});
        else
            outputRows.push_back({*row->id.sourceRecordIndex(), nullptr});
    }

    CsvRowEditPreview preview;
    preview.changedCellCount = changedCellCount();
    preview.changedRowCount = changedRowCount();
    preview.insertedRowCount = insertedRowCount();
    preview.deletedRowCount = deletedRowCount();
    if (outputRows.empty()) {
        preview.text = sourcePrefix_;
        preview.contentSha256 = sha256HexLower(preview.text);
        return preview;
    }

    auto serializedFieldCountFor = [&](int sourceRecordIndex,
                                       const std::vector<std::string> &values) {
        const int originalFieldCount = session_->getOriginalFieldCount(sourceRecordIndex);
        for (int index = static_cast<int>(values.size()) - 1; index >= originalFieldCount; index--)
            if (!values[static_cast<size_t>(index)].empty()) return index + 1;
        return originalFieldCount;
    };

    std::string builder = sourcePrefix_;
    for (size_t index = 0; index < outputRows.size(); index++) {
        const OutputRow &outputRow = outputRows[index];
        if (outputRow.sourceRecordIndex.has_value()) {
            const SourceRecordState &sourceRecord =
                sourceRecordsByIndex_.at(*outputRow.sourceRecordIndex);
            if (!isSourceRowCellDirty(*outputRow.sourceRecordIndex)) {
                builder += sourceRecord.rawRecordText;
            } else {
                const std::vector<std::string> values =
                    sourceValues(*outputRow.sourceRecordIndex);
                builder += CsvSerializer::serializeRecord(
                    values, serializedFieldCountFor(*outputRow.sourceRecordIndex, values),
                    session_->serializationPolicy());
            }
        } else {
            builder += CsvSerializer::serializeRecord(*outputRow.insertedValues, columnCount_,
                                                      session_->serializationPolicy());
        }

        if (index + 1 < outputRows.size()) {
            std::string boundary;
            if (outputRow.sourceRecordIndex.has_value()) {
                const std::string &originalSeparator =
                    sourceRecordsByIndex_.at(*outputRow.sourceRecordIndex).separatorAfter;
                if (!originalSeparator.empty()) boundary = originalSeparator;
            }
            builder += boundary.empty() ? session_->serializationPolicy().newLine : boundary;
        } else {
            builder += originalTerminalSeparator_;
        }
    }
    preview.text = std::move(builder);
    preview.contentSha256 = sha256HexLower(preview.text);
    return preview;
}

CsvEditorReplacementPlan CsvRowEditModel::conflictPlan(CsvEditApplyStatus status) const {
    CsvEditorReplacementPlan plan;
    plan.status = status;
    plan.changedCellCount = changedCellCount();
    plan.changedRecordCount = changedRowCount();
    plan.insertedRowCount = insertedRowCount();
    plan.deletedRowCount = deletedRowCount();
    return plan;
}

CsvEditorReplacementPlan CsvRowEditModel::createApplyPlan(
    const ActiveDocumentSnapshot &currentSnapshot) const {
    if (!isDirty()) {
        CsvEditorReplacementPlan plan;
        plan.status = CsvEditApplyStatus::NoChanges;
        return plan;
    }
    if (!session_->baseline().isSameDocument(currentSnapshot))
        return conflictPlan(CsvEditApplyStatus::DocumentIdentityChanged);
    if (session_->baseline().codePage != currentSnapshot.codePage)
        return conflictPlan(CsvEditApplyStatus::CodePageChanged);
    if (session_->baseline().contentSha256 != currentSnapshot.contentSha256)
        return conflictPlan(CsvEditApplyStatus::ContentChanged);

    const CsvRowEditPreview preview = createPreview();
    CsvEditorReplacementPlan plan;
    plan.status = CsvEditApplyStatus::Ready;
    plan.replacementText = preview.text;
    plan.replacementSha256 = preview.contentSha256;
    plan.changedCellCount = preview.changedCellCount;
    plan.changedRecordCount = preview.changedRowCount;
    plan.insertedRowCount = preview.insertedRowCount;
    plan.deletedRowCount = preview.deletedRowCount;
    return plan;
}

// ── Batch deletion ──────────────────────────────────────────────────────────

CsvBatchDeleteResult deleteRows(CsvRowEditModel &model, const std::vector<CsvEditRowId> &rowIds) {
    std::set<long long> uniqueIds;
    for (const auto &id : rowIds) uniqueIds.insert(id.value);

    CsvBatchDeleteResult result;
    if (uniqueIds.empty()) {
        result.remainingVisibleRowCount = model.visibleRowCount();
        return result;
    }

    const std::vector<CsvEditRowSnapshot> allRows = model.getAllRows();
    std::set<long long> knownIds;
    for (const auto &row : allRows) knownIds.insert(row.id.value);
    for (long long id : uniqueIds)
        if (knownIds.find(id) == knownIds.end())
            throw CsvError(
                "Every batch-delete row ID must belong to the current structural edit model.");

    int deletedSourceRows = 0;
    int cancelledInsertedRows = 0;
    for (const auto &row : allRows) {
        if (uniqueIds.find(row.id.value) == uniqueIds.end()) continue;
        if (row.isInserted()) {
            if (!model.deleteRow(row.id))
                throw CsvError(
                    "A validated inserted row could not be cancelled during batch deletion.");
            cancelledInsertedRows++;
            continue;
        }
        if (row.isDeleted) continue;
        if (!model.deleteRow(row.id))
            throw CsvError(
                "A validated source row could not be marked for deletion during batch deletion.");
        deletedSourceRows++;
    }

    result.targetRowCount = static_cast<int>(uniqueIds.size());
    result.deletedSourceRowCount = deletedSourceRows;
    result.cancelledInsertedRowCount = cancelledInsertedRows;
    result.remainingVisibleRowCount = model.visibleRowCount();
    return result;
}

// ── CsvCellValueChange ──────────────────────────────────────────────────────

CsvCellValueChange CsvCellValueChange::create(const CsvRowEditModel &model,
                                              const CsvEditRowId &rowId, int columnIndex,
                                              const std::string &after) {
    if (static_cast<long>(utf16Length(after)) > CsvCellTextCodec::kMaximumValueLength)
        throw CsvError("The cell value exceeds the editable size limit.");
    if (columnIndex < 0 || columnIndex >= model.columnCount())
        throw CsvError("The column index must identify an editable CSV column.");
    const CsvEditRowSnapshot row = model.getRow(rowId);
    if (row.isDeleted) throw CsvError("The target row is deleted.");
    CsvCellValueChange change;
    change.model_ = &model;
    change.rowId_ = rowId;
    change.columnIndex_ = columnIndex;
    change.before_ = row.values[static_cast<size_t>(columnIndex)];
    change.after_ = after;
    return change;
}

bool CsvCellValueChange::apply(CsvRowEditModel &model) const {
    if (&model != model_) throw CsvError("The cell change belongs to another edit model.");
    const CsvEditRowSnapshot row = model.getRow(rowId_);
    if (row.isDeleted || row.values[static_cast<size_t>(columnIndex_)] != before_)
        throw CsvError("The target cell changed after the preview was opened.");
    return model.setCellValue(rowId_, columnIndex_, after_);
}

}  // namespace csv
