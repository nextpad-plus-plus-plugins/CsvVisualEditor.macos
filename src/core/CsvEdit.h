// CsvEdit — host-independent editing: ActiveDocumentSnapshot, serialization
// policy/serializer, cell-only CsvEditSession, structural CsvRowEditModel with
// stable row IDs, batch deletion and prevalidated single-cell changes. Port of
// the corresponding CsvVisualEditor.Core types.
#pragma once

#include <map>
#include <unordered_map>

#include "CsvCore.h"
#include "CsvTable.h"

namespace csv {

// ── ActiveDocumentSnapshot ──────────────────────────────────────────────────
struct ActiveDocumentSnapshot {
    std::string documentPath;  // trimmed; empty for untitled
    std::string displayName;   // file name or "Untitled"
    std::string text;          // decoded buffer (UTF-8)
    long long editorByteLength = 0;
    int codePage = 65001;
    long long caretPosition = 0;
    long long anchorPosition = 0;
    bool isModified = false;
    double capturedAtUnixTime = 0;
    std::string contentSha256;  // lowercase hex of UTF-8 text

    static ActiveDocumentSnapshot create(const std::string &documentPath, std::string text,
                                         long long editorByteLength, int codePage,
                                         long long caretPosition, long long anchorPosition,
                                         bool isModified, double capturedAtUnixTime);
    long long selectionLength() const {
        const long long d = caretPosition - anchorPosition;
        return d < 0 ? -d : d;
    }
};

// ── Serialization ───────────────────────────────────────────────────────────
struct CsvSerializationPolicy {
    char delimiter = ',';
    char quote = '"';
    std::string newLine = "\r\n";
    bool hasTerminalNewLine = false;
    bool hasLeadingBom = false;

    static CsvSerializationPolicy create(const CsvDialect &dialect, const std::string &newLine,
                                         bool hasTerminalNewLine, bool hasLeadingBom = false);
    static CsvSerializationPolicy detect(const std::string &sourceText, const CsvDialect &dialect);
};

class CsvSerializer {
public:
    static std::string serializeRecords(const std::vector<std::vector<std::string>> &records,
                                        const CsvSerializationPolicy &policy);
    static std::string serializeRecord(const std::vector<std::string> &values, int fieldCount,
                                       const CsvSerializationPolicy &policy);
};

// ── Baseline / previews / plans ─────────────────────────────────────────────
struct CsvEditSessionBaseline {
    std::string documentPath;
    std::string displayName;
    std::string contentSha256;
    int codePage = 65001;
    double capturedAtUnixTime = 0;
    bool isSameDocument(const ActiveDocumentSnapshot &snapshot) const;
};

enum class CsvEditApplyStatus {
    NoChanges,
    Ready,
    DocumentIdentityChanged,
    CodePageChanged,
    ContentChanged,
};

struct CsvEditPreview {
    std::string text;
    int changedCellCount = 0;
    int changedRecordCount = 0;
    std::string contentSha256;
    bool hasChanges() const { return changedCellCount > 0; }
};

struct CsvEditApplyPlan {
    CsvEditApplyStatus status = CsvEditApplyStatus::NoChanges;
    std::optional<CsvEditPreview> preview;  // Ready only
    int changedCellCount = 0;
    bool isReady() const { return status == CsvEditApplyStatus::Ready; }
};

struct CsvRowEditPreview {
    std::string text;
    int changedCellCount = 0;
    int changedRowCount = 0;
    int insertedRowCount = 0;
    int deletedRowCount = 0;
    std::string contentSha256;
    bool hasChanges() const { return changedRowCount > 0; }
};

// Shared Ready/conflict plan for cell-only and structural edits.
struct CsvEditorReplacementPlan {
    CsvEditApplyStatus status = CsvEditApplyStatus::NoChanges;
    std::optional<std::string> replacementText;
    std::optional<std::string> replacementSha256;
    int changedCellCount = 0;
    int changedRecordCount = 0;
    int insertedRowCount = 0;
    int deletedRowCount = 0;
    bool isReady() const { return status == CsvEditApplyStatus::Ready; }
};

// ── Cell-only edit session ──────────────────────────────────────────────────
class CsvEditSession {
public:
    // Throws CsvError on any inconsistency between snapshot/parse/projection.
    static std::shared_ptr<CsvEditSession> create(const ActiveDocumentSnapshot &snapshot,
                                                  const CsvParseResult &parseResult,
                                                  const CsvTableProjection &projection);

    const CsvEditSessionBaseline &baseline() const { return baseline_; }
    const CsvSerializationPolicy &serializationPolicy() const { return policy_; }
    std::optional<int> headerSourceRecordIndex() const { return headerSourceRecordIndex_; }
    int columnCount() const { return columnCount_; }
    const std::vector<int> &sourceRecordIndexes() const { return sourceRecordIndexes_; }
    int recordCount() const { return static_cast<int>(records_.size()); }
    int changedCellCount() const { return changedCellCount_; }
    int changedRecordCount() const { return changedRecordCount_; }
    bool isDirty() const { return changedCellCount_ > 0; }

    const std::string &getValue(int sourceRecordIndex, int columnIndex) const;
    const std::string &getOriginalValue(int sourceRecordIndex, int columnIndex) const;
    int getOriginalFieldCount(int sourceRecordIndex) const;
    bool isCellDirty(int sourceRecordIndex, int columnIndex) const;
    bool setCellValue(int sourceRecordIndex, int columnIndex, const std::string &value);
    bool revertCell(int sourceRecordIndex, int columnIndex);
    bool revertAll();
    CsvEditPreview createPreview() const;
    CsvEditApplyPlan createApplyPlan(const ActiveDocumentSnapshot &currentSnapshot) const;

private:
    friend class CsvRowEditModel;
    struct EditableRecord {
        int sourceRecordIndex = 0;
        int originalFieldCount = 0;
        std::vector<std::string> originalValues;
        std::vector<std::string> currentValues;
        std::vector<bool> dirtyCells;
        std::string rawRecordText;
        std::string separatorAfter;
        int dirtyCellCount = 0;
        int serializedFieldCount() const;
        void reset();
    };
    CsvEditSession() = default;
    const EditableRecord &record(int sourceRecordIndex) const;
    EditableRecord &record(int sourceRecordIndex);
    void validateColumnIndex(int columnIndex) const;

    std::string originalText_;
    std::string sourcePrefix_;
    std::vector<EditableRecord> records_;
    std::unordered_map<int, size_t> recordsBySourceIndex_;
    CsvEditSessionBaseline baseline_;
    CsvSerializationPolicy policy_;
    std::optional<int> headerSourceRecordIndex_;
    int columnCount_ = 0;
    std::vector<int> sourceRecordIndexes_;
    int changedCellCount_ = 0;
    int changedRecordCount_ = 0;
};

// ── Structural row model ────────────────────────────────────────────────────
struct CsvEditRowId {
    long long value = 0;
    bool isInserted() const { return value < 0; }
    std::optional<int> sourceRecordIndex() const {
        return value >= 0 && value <= 0x7FFFFFFFLL ? std::optional<int>(static_cast<int>(value))
                                                   : std::nullopt;
    }
    static CsvEditRowId fromSourceRecord(int sourceRecordIndex);
    static CsvEditRowId fromInsertedSequence(long long sequence);
    bool operator==(const CsvEditRowId &o) const { return value == o.value; }
    bool operator!=(const CsvEditRowId &o) const { return value != o.value; }
    bool operator<(const CsvEditRowId &o) const { return value < o.value; }
    std::string toString() const;
};

struct CsvEditRowSnapshot {
    CsvEditRowId id;
    std::vector<std::string> values;
    bool isDeleted = false;
    bool isInserted() const { return id.isInserted(); }
    std::optional<int> sourceRecordIndex() const { return id.sourceRecordIndex(); }
};

class CsvRowEditModel {
public:
    // Throws CsvError on any snapshot/session/projection inconsistency.
    static std::shared_ptr<CsvRowEditModel> create(const ActiveDocumentSnapshot &snapshot,
                                                   const CsvParseResult &parseResult,
                                                   std::shared_ptr<CsvEditSession> session,
                                                   const CsvTableProjection &projection);

    int columnCount() const { return columnCount_; }
    int visibleRowCount() const;
    int insertedRowCount() const;
    int deletedRowCount() const;
    int changedCellCount() const { return session_->changedCellCount(); }
    int changedRowCount() const;
    bool isDirty() const { return changedRowCount() > 0; }

    std::vector<CsvEditRowSnapshot> getVisibleRows() const;
    std::vector<CsvEditRowSnapshot> getAllRows() const;
    CsvEditRowSnapshot getRow(const CsvEditRowId &id) const;

    bool setCellValue(const CsvEditRowId &id, int columnIndex, const std::string &value);
    CsvEditRowId appendRow(const std::vector<std::string> *values = nullptr);
    CsvEditRowId insertRowBefore(const CsvEditRowId &anchorId,
                                 const std::vector<std::string> *values = nullptr);
    CsvEditRowId insertRowAfter(const CsvEditRowId &anchorId,
                                const std::vector<std::string> *values = nullptr);
    bool deleteRow(const CsvEditRowId &id);
    bool restoreDeletedRow(const CsvEditRowId &id);
    bool revertAll();
    CsvRowEditPreview createPreview() const;
    CsvEditorReplacementPlan createApplyPlan(const ActiveDocumentSnapshot &currentSnapshot) const;

    const CsvEditSession &session() const { return *session_; }

private:
    struct RowState {
        CsvEditRowId id;
        std::optional<std::vector<std::string>> insertedValues;
        bool isDeleted = false;
    };
    struct SourceRecordState {
        std::string rawRecordText;
        std::string separatorAfter;
    };
    CsvRowEditModel() = default;
    RowState &state(const CsvEditRowId &id);
    const RowState &state(const CsvEditRowId &id) const;
    std::vector<std::string> sourceValues(int sourceRecordIndex) const;
    bool isSourceRowCellDirty(int sourceRecordIndex) const;
    CsvEditRowSnapshot toSnapshot(const RowState &row) const;
    CsvEditRowId insertAt(size_t index, const std::vector<std::string> *values);
    CsvEditorReplacementPlan conflictPlan(CsvEditApplyStatus status) const;

    std::shared_ptr<CsvEditSession> session_;
    std::string sourcePrefix_;
    std::map<int, SourceRecordState> sourceRecordsByIndex_;
    std::string originalTerminalSeparator_;
    std::vector<std::shared_ptr<RowState>> rows_;
    std::map<long long, std::shared_ptr<RowState>> rowsById_;
    std::vector<CsvEditRowId> baselineOrder_;
    long long nextInsertedSequence_ = -1;
    int columnCount_ = 0;
};

// ── Batch deletion ──────────────────────────────────────────────────────────
struct CsvBatchDeleteResult {
    int targetRowCount = 0;
    int deletedSourceRowCount = 0;
    int cancelledInsertedRowCount = 0;
    int remainingVisibleRowCount = 0;
    int affectedRowCount() const { return deletedSourceRowCount + cancelledInsertedRowCount; }
    bool hasChanges() const { return affectedRowCount() > 0; }
};

CsvBatchDeleteResult deleteRows(CsvRowEditModel &model, const std::vector<CsvEditRowId> &rowIds);

// ── Prevalidated single-cell change ─────────────────────────────────────────
class CsvCellValueChange {
public:
    static CsvCellValueChange create(const CsvRowEditModel &model, const CsvEditRowId &rowId,
                                     int columnIndex, const std::string &after);
    bool apply(CsvRowEditModel &model) const;
    const CsvEditRowId &rowId() const { return rowId_; }
    int columnIndex() const { return columnIndex_; }
    const std::string &before() const { return before_; }
    const std::string &after() const { return after_; }

private:
    const CsvRowEditModel *model_ = nullptr;
    CsvEditRowId rowId_;
    int columnIndex_ = 0;
    std::string before_;
    std::string after_;
};

}  // namespace csv
