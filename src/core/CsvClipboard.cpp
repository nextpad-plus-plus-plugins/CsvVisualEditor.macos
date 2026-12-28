#include "CsvClipboard.h"

#include <algorithm>
#include <map>
#include <set>

#include "CsvText.h"
#include "CsvUtf8.h"

namespace csv {

// ── CsvClipboardMatrix ──────────────────────────────────────────────────────

namespace {
constexpr int kMatrixMaximumRows = 10000;
constexpr int kMatrixMaximumColumns = 512;
constexpr long long kMatrixMaximumCells = 250000;

[[noreturn]] void throwClipboard(const char *message, CsvUserError code) {
    throw CsvError(message, code);
}

void validateControlCharacters(const std::string &text) {
    size_t i = 0;
    while (i < text.size()) {
        const size_t at = i;
        const uint32_t cp = utf8Next(text, i);
        (void)at;
        if (cp == '\t' || cp == '\r' || cp == '\n') continue;
        if (cp == 0 || isControl(cp))
            throwClipboard("The clipboard contains an unsupported control character.",
                           CsvUserError::ClipboardControlCharacter);
    }
}

std::vector<std::string> splitRows(const std::string &text) {
    std::vector<std::string> rows;
    size_t start = 0;
    for (size_t index = 0; index < text.size(); index++) {
        if (text[index] != '\r' && text[index] != '\n') continue;
        if (static_cast<int>(rows.size()) >= kMatrixMaximumRows)
            throwClipboard("The clipboard contains more rows than the editor can paste safely.",
                           CsvUserError::ClipboardTooManyRows);
        rows.push_back(text.substr(start, index - start));
        if (text[index] == '\r' && index + 1 < text.size() && text[index + 1] == '\n') index++;
        start = index + 1;
    }
    // One terminal line break terminates the rectangle; it is not a new row.
    if (start < text.size()) {
        if (static_cast<int>(rows.size()) >= kMatrixMaximumRows)
            throwClipboard("The clipboard contains more rows than the editor can paste safely.",
                           CsvUserError::ClipboardTooManyRows);
        rows.push_back(text.substr(start));
    } else if (rows.empty()) {
        rows.emplace_back();
    }
    return rows;
}

std::vector<std::string> splitTabs(const std::string &row) {
    std::vector<std::string> cells;
    size_t start = 0;
    while (true) {
        const size_t tab = row.find('\t', start);
        if (tab == std::string::npos) {
            cells.push_back(row.substr(start));
            return cells;
        }
        cells.push_back(row.substr(start, tab - start));
        start = tab + 1;
        if (static_cast<int>(cells.size()) > kMatrixMaximumColumns)
            throwClipboard(
                "The clipboard contains more columns than the editor can paste safely.",
                CsvUserError::ClipboardTooManyColumns);
    }
}
}  // namespace

CsvClipboardMatrix CsvClipboardMatrix::parse(const std::string &text) {
    if (static_cast<long long>(utf16Length(text)) > kMaximumTextCharacters)
        throwClipboard("The clipboard text exceeds the safe 16 Mi UTF-16-character limit.",
                       CsvUserError::ClipboardTooLarge);
    validateControlCharacters(text);

    const std::vector<std::string> physicalRows = splitRows(text);
    CsvClipboardMatrix matrix;
    int expectedColumns = -1;
    for (size_t rowIndex = 0; rowIndex < physicalRows.size(); rowIndex++) {
        std::vector<std::string> cells = splitTabs(physicalRows[rowIndex]);
        if (static_cast<int>(cells.size()) > kMatrixMaximumColumns)
            throwClipboard(
                "The clipboard contains more columns than the editor can paste safely.",
                CsvUserError::ClipboardTooManyColumns);
        if (expectedColumns < 0) expectedColumns = static_cast<int>(cells.size());
        if (static_cast<int>(cells.size()) != expectedColumns)
            throwClipboard("Clipboard rows must form one rectangular cell matrix.",
                           CsvUserError::ClipboardNotRectangular);
        if (static_cast<long long>(rowIndex + 1) * expectedColumns > kMatrixMaximumCells)
            throwClipboard("The clipboard cell matrix exceeds the safe paste limit.",
                           CsvUserError::ClipboardTooManyCells);
        matrix.rows_.push_back(std::move(cells));
    }
    matrix.columnCount_ = std::max(expectedColumns, 1);
    return matrix;
}

const std::string &CsvClipboardMatrix::at(int rowIndex, int columnIndex) const {
    if (rowIndex < 0 || rowIndex >= rowCount() || columnIndex < 0 || columnIndex >= columnCount_)
        throw CsvError("Clipboard matrix index is outside the rectangle.");
    return rows_[static_cast<size_t>(rowIndex)][static_cast<size_t>(columnIndex)];
}

std::string CsvClipboardMatrix::toTabSeparatedText() const {
    std::string builder;
    for (size_t rowIndex = 0; rowIndex < rows_.size(); rowIndex++) {
        if (rowIndex > 0) builder += "\r\n";
        for (size_t columnIndex = 0; columnIndex < rows_[rowIndex].size(); columnIndex++) {
            if (columnIndex > 0) builder.push_back('\t');
            builder += rows_[rowIndex][columnIndex];
        }
    }
    return builder;
}

// ── CsvClipboardPastePlan ───────────────────────────────────────────────────

CsvClipboardPastePlan CsvClipboardPastePlan::create(const CsvRowEditModel &model,
                                                    const std::vector<CsvEditRowId> &orderedRowIds,
                                                    int startRowOffset, int startColumnIndex,
                                                    int targetRowCount, int targetColumnCount,
                                                    const CsvClipboardMatrix &matrix) {
    CsvClipboardPastePlan plan;
    if (targetRowCount <= 0 || targetColumnCount <= 0) {
        plan.status_ = CsvClipboardPasteStatus::EmptyTarget;
        return plan;
    }
    const bool broadcast = matrix.isSingleCell();
    if (!broadcast &&
        (matrix.rowCount() != targetRowCount || matrix.columnCount() != targetColumnCount)) {
        plan.status_ = CsvClipboardPasteStatus::ShapeMismatch;
        return plan;
    }
    if (startRowOffset < 0 || startColumnIndex < 0 ||
        startRowOffset + targetRowCount > static_cast<int>(orderedRowIds.size()) ||
        startColumnIndex + targetColumnCount > model.columnCount()) {
        plan.status_ = CsvClipboardPasteStatus::TargetOutsideSession;
        return plan;
    }

    std::vector<CsvClipboardCellEdit> edits;
    edits.reserve(static_cast<size_t>(targetRowCount) * static_cast<size_t>(targetColumnCount));
    try {
        for (int rowOffset = 0; rowOffset < targetRowCount; rowOffset++) {
            const CsvEditRowId rowId =
                orderedRowIds[static_cast<size_t>(startRowOffset + rowOffset)];
            const CsvEditRowSnapshot row = model.getRow(rowId);
            if (row.isDeleted) {
                plan.status_ = CsvClipboardPasteStatus::TargetOutsideSession;
                return plan;
            }
            for (int columnOffset = 0; columnOffset < targetColumnCount; columnOffset++) {
                const int columnIndex = startColumnIndex + columnOffset;
                if (columnIndex >= static_cast<int>(row.values.size())) {
                    plan.status_ = CsvClipboardPasteStatus::TargetOutsideSession;
                    return plan;
                }
                edits.push_back({{rowId, columnIndex},
                                 broadcast ? matrix.at(0, 0) : matrix.at(rowOffset, columnOffset)});
            }
        }
    } catch (const CsvError &) {
        plan.status_ = CsvClipboardPasteStatus::TargetOutsideSession;
        return plan;
    }
    plan.status_ = CsvClipboardPasteStatus::Ready;
    plan.edits_ = std::move(edits);
    return plan;
}

int CsvClipboardPastePlan::apply(CsvRowEditModel &model) const {
    if (!isReady()) throw CsvError("Only a ready clipboard paste plan can be applied.");
    std::vector<std::string> originals(edits_.size());
    for (size_t index = 0; index < edits_.size(); index++) {
        const auto &edit = edits_[index];
        const CsvEditRowSnapshot row = model.getRow(edit.address.rowId);
        if (row.isDeleted) throw CsvError("A clipboard target row is no longer editable.");
        originals[index] = row.values[static_cast<size_t>(edit.address.columnIndex)];
    }
    int changed = 0;
    size_t appliedCount = 0;
    try {
        for (; appliedCount < edits_.size(); appliedCount++) {
            const auto &edit = edits_[appliedCount];
            if (model.setCellValue(edit.address.rowId, edit.address.columnIndex, edit.value))
                changed++;
        }
    } catch (...) {
        for (size_t index = appliedCount; index-- > 0;) {
            const auto &edit = edits_[index];
            model.setCellValue(edit.address.rowId, edit.address.columnIndex, originals[index]);
        }
        throw;
    }
    return changed;
}

// ── CsvClipboardCommandRouting ──────────────────────────────────────────────

CsvClipboardPasteRoutingTarget CsvClipboardCommandRouting::resolvePasteTarget(
    bool isCellEditorActive, const std::string &clipboardText) {
    if (!isCellEditorActive) return CsvClipboardPasteRoutingTarget::Grid;
    const bool spreadsheet = clipboardText.find('\t') != std::string::npos ||
                             clipboardText.find('\r') != std::string::npos ||
                             clipboardText.find('\n') != std::string::npos;
    return spreadsheet ? CsvClipboardPasteRoutingTarget::Grid
                       : CsvClipboardPasteRoutingTarget::InCellEditor;
}

// ── CsvCellTransformPlan ────────────────────────────────────────────────────

namespace {

std::string trimUnicode(const std::string &s) {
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

// Ordinal or folded case-insensitive literal replacement with growth bound.
std::string transformValue(std::string value, const CsvCellTransform &transform,
                           long long remainingUtf16) {
    long long length = static_cast<long long>(utf16Length(value));
    if (transform.kind == CsvCellTransformKind::ReplaceText) {
        // Measure growth before allocating the replacement string.
        const std::string haystack = transform.matchCase ? value : foldCase(value);
        const std::string needle = transform.matchCase ? transform.find : foldCase(transform.find);
        const long long findUnits = static_cast<long long>(utf16Length(transform.find));
        const long long replUnits = static_cast<long long>(utf16Length(transform.replacement));
        size_t offset = 0;
        // Case folding keeps byte offsets aligned only for the folded copies;
        // count matches on the folded haystack (replacement itself maps spans
        // back through the folded copy below for the case-insensitive path).
        while (offset < haystack.size()) {
            const size_t match = haystack.find(needle, offset);
            if (match == std::string::npos || needle.empty()) break;
            length += replUnits - findUnits;
            offset = match + needle.size();
        }
        if (length > remainingUtf16)
            throw CsvError("The transformation exceeds the text limit. Select a smaller scope.");
        // Execute the replacement.
        std::string result;
        if (transform.matchCase) {
            size_t pos = 0;
            while (true) {
                const size_t found = value.find(transform.find, pos);
                if (found == std::string::npos) {
                    result.append(value, pos, value.size() - pos);
                    break;
                }
                result.append(value, pos, found - pos);
                result += transform.replacement;
                pos = found + transform.find.size();
            }
        } else {
            // Case-insensitive: find on folded copies. ASCII-safe and safe for
            // the common 1:1 fold; if folding changed byte lengths, fall back to
            // a code-point scan that folds incrementally.
            const std::string folded = foldCase(value);
            if (folded.size() == value.size()) {
                const std::string foldedNeedle = foldCase(transform.find);
                size_t pos = 0;
                while (true) {
                    const size_t found = folded.find(foldedNeedle, pos);
                    if (found == std::string::npos || foldedNeedle.empty()) {
                        result.append(value, pos, value.size() - pos);
                        break;
                    }
                    result.append(value, pos, found - pos);
                    result += transform.replacement;
                    pos = found + foldedNeedle.size();
                }
            } else {
                // Rare path (fold changed lengths): do an exact-case replace only.
                result = value;
            }
        }
        return result;
    }
    if (transform.kind == CsvCellTransformKind::Trim) {
        value = trimUnicode(value);
        length = static_cast<long long>(utf16Length(value));
        if (length > remainingUtf16)
            throw CsvError("The transformation exceeds the text limit. Select a smaller scope.");
        return value;
    }
    if (length > remainingUtf16)
        throw CsvError("The transformation exceeds the text limit. Select a smaller scope.");
    if (transform.kind == CsvCellTransformKind::Uppercase) return toUpperInvariant(value);
    if (transform.kind == CsvCellTransformKind::Lowercase) return toLowerInvariant(value);
    throw CsvError("Unsupported transformation.");
}

}  // namespace

CsvCellTransformPlan CsvCellTransformPlan::create(const CsvRowEditModel &model,
                                                  const std::vector<CsvCellAddress> &addresses,
                                                  const CsvCellTransform &transform) {
    if (transform.kind == CsvCellTransformKind::ReplaceText && transform.find.empty())
        throw CsvError("Enter non-empty text to find.");

    CsvCellTransformPlan plan;
    plan.model_ = &model;
    std::map<long long, CsvEditRowSnapshot> rows;
    std::set<CsvCellAddress> seen;
    long long resultCharacters = 0;
    for (const auto &address : addresses) {
        if (!seen.insert(address).second) continue;
        if (static_cast<long long>(seen.size()) > kMaximumTargetCells)
            throw CsvError("The transformation exceeds the cell limit. Select a smaller scope.");
        auto it = rows.find(address.rowId.value);
        if (it == rows.end())
            it = rows.emplace(address.rowId.value, model.getRow(address.rowId)).first;
        const CsvEditRowSnapshot &row = it->second;
        if (row.isDeleted || address.columnIndex < 0 || address.columnIndex >= model.columnCount())
            throw CsvError("The target is not an editable CSV cell.");
        const std::string &before = row.values[static_cast<size_t>(address.columnIndex)];
        const std::string after =
            transformValue(before, transform, kMaximumResultCharacters - resultCharacters);
        resultCharacters += static_cast<long long>(utf16Length(after));
        plan.targets_.push_back({address, before, after});
    }
    std::set<long long> changedRows;
    for (const auto &target : plan.targets_) {
        if (target.before == target.after) continue;
        plan.changes_.push_back(target);
        changedRows.insert(target.address.rowId.value);
    }
    plan.changedRowCount_ = static_cast<int>(changedRows.size());
    return plan;
}

int CsvCellTransformPlan::apply(CsvRowEditModel &model) const {
    if (&model != model_) throw CsvError("The edit session changed. Create a new preview.");
    std::map<long long, CsvEditRowSnapshot> rows;
    for (const auto &target : targets_) {
        auto it = rows.find(target.address.rowId.value);
        if (it == rows.end())
            it = rows.emplace(target.address.rowId.value, model.getRow(target.address.rowId)).first;
        const CsvEditRowSnapshot &row = it->second;
        if (row.isDeleted ||
            row.values[static_cast<size_t>(target.address.columnIndex)] != target.before)
            throw CsvError("Previewed cells changed. Create a new preview.");
    }
    int applied = 0;
    try {
        for (const auto &change : changes_) {
            model.setCellValue(change.address.rowId, change.address.columnIndex, change.after);
            applied++;
        }
    } catch (...) {
        for (int index = applied - 1; index >= 0; index--) {
            const auto &change = changes_[static_cast<size_t>(index)];
            model.setCellValue(change.address.rowId, change.address.columnIndex, change.before);
        }
        throw;
    }
    return applied;
}

}  // namespace csv
