// CsvClipboard — rectangular tab/newline clipboard payloads, prevalidated
// paste plans, Cmd+V routing and bounded cell transformations. Port of
// CsvClipboardMatrix, CsvClipboardPastePlan, CsvClipboardCommandRouting and
// CsvCellTransformPlan.
#pragma once

#include "CsvEdit.h"

namespace csv {

// ── Clipboard matrix ────────────────────────────────────────────────────────
class CsvClipboardMatrix {
public:
    static constexpr long long kMaximumTextCharacters = 16LL * 1024 * 1024;  // UTF-16 units
    // Throws CsvError with a Clipboard* user error on invalid input.
    static CsvClipboardMatrix parse(const std::string &text);

    int rowCount() const { return static_cast<int>(rows_.size()); }
    int columnCount() const { return columnCount_; }
    bool isSingleCell() const { return rowCount() == 1 && columnCount_ == 1; }
    const std::vector<std::vector<std::string>> &rows() const { return rows_; }
    const std::string &at(int rowIndex, int columnIndex) const;
    std::string toTabSeparatedText() const;

private:
    std::vector<std::vector<std::string>> rows_;
    int columnCount_ = 1;
};

// ── Paste plan ──────────────────────────────────────────────────────────────
struct CsvCellAddress {
    CsvEditRowId rowId;
    int columnIndex = 0;
    bool operator==(const CsvCellAddress &o) const {
        return rowId == o.rowId && columnIndex == o.columnIndex;
    }
    bool operator<(const CsvCellAddress &o) const {
        if (rowId.value != o.rowId.value) return rowId.value < o.rowId.value;
        return columnIndex < o.columnIndex;
    }
};

enum class CsvClipboardPasteStatus { Ready, EmptyTarget, ShapeMismatch, TargetOutsideSession };

struct CsvClipboardCellEdit {
    CsvCellAddress address;
    std::string value;
};

class CsvClipboardPastePlan {
public:
    static CsvClipboardPastePlan create(const CsvRowEditModel &model,
                                        const std::vector<CsvEditRowId> &orderedRowIds,
                                        int startRowOffset, int startColumnIndex,
                                        int targetRowCount, int targetColumnCount,
                                        const CsvClipboardMatrix &matrix);
    CsvClipboardPasteStatus status() const { return status_; }
    bool isReady() const { return status_ == CsvClipboardPasteStatus::Ready; }
    const std::vector<CsvClipboardCellEdit> &edits() const { return edits_; }
    // Applies atomically; restores already-changed cells when an edit throws.
    int apply(CsvRowEditModel &model) const;

private:
    CsvClipboardPasteStatus status_ = CsvClipboardPasteStatus::EmptyTarget;
    std::vector<CsvClipboardCellEdit> edits_;
};

// ── Cmd+V routing ───────────────────────────────────────────────────────────
enum class CsvClipboardPasteRoutingTarget { Grid, InCellEditor };

class CsvClipboardCommandRouting {
public:
    static CsvClipboardPasteRoutingTarget resolvePasteTarget(bool isCellEditorActive,
                                                             const std::string &clipboardText);
};

// ── Transformations ─────────────────────────────────────────────────────────
enum class CsvCellTransformKind { ReplaceText, Trim, Uppercase, Lowercase };
enum class CsvTransformScope { SelectedCells, CurrentColumn, AllDataCells };

struct CsvCellTransform {
    CsvCellTransformKind kind = CsvCellTransformKind::Trim;
    std::string find;
    std::string replacement;
    bool matchCase = true;
};

struct CsvCellTransformChange {
    CsvCellAddress address;
    std::string before;
    std::string after;
};

class CsvCellTransformPlan {
public:
    static constexpr long long kMaximumTargetCells = 250000;
    static constexpr long long kMaximumResultCharacters = 16LL * 1024 * 1024;  // UTF-16 units

    static CsvCellTransformPlan create(const CsvRowEditModel &model,
                                       const std::vector<CsvCellAddress> &addresses,
                                       const CsvCellTransform &transform);
    int targetCellCount() const { return static_cast<int>(targets_.size()); }
    int changedRowCount() const { return changedRowCount_; }
    const std::vector<CsvCellTransformChange> &changes() const { return changes_; }
    // Validates every previewed cell (including no-ops) before changing any.
    int apply(CsvRowEditModel &model) const;

private:
    const CsvRowEditModel *model_ = nullptr;
    std::vector<CsvCellTransformChange> targets_;
    std::vector<CsvCellTransformChange> changes_;
    int changedRowCount_ = 0;
};

}  // namespace csv
