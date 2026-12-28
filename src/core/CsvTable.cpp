#include "CsvTable.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace csv {

// ── CsvTableProjector ───────────────────────────────────────────────────────

namespace {

void validateProjectionOptions(const CsvTableProjectionOptions &options) {
    if (options.headerMode != CsvHeaderMode::FirstRecord &&
        options.headerMode != CsvHeaderMode::NoHeader)
        throw CsvError("The visual table requires an explicit FirstRecord or NoHeader mode.");
    if (options.maximumRows <= 0)
        throw CsvError("At least one data row must be allowed for display.");
    if (options.maximumColumns <= 0)
        throw CsvError("At least one column must be allowed for display.");
    if (options.maximumCells <= 0)
        throw CsvError("At least one visual table cell must be allowed for display.");
}

std::string normalizeHeader(const std::string &value) {
    if (isNullOrWhitespace(value)) return "";
    std::string out;
    out.reserve(value.size());
    bool previousWasWhitespace = false;
    size_t i = 0;
    while (i < value.size()) {
        const size_t start = i;
        const uint32_t cp = utf8Next(value, i);
        if (isUnicodeWhitespace(cp)) {
            if (!previousWasWhitespace && !out.empty()) out.push_back(' ');
            previousWasWhitespace = true;
            continue;
        }
        out.append(value, start, i - start);
        previousWasWhitespace = false;
    }
    // Trim the one possible trailing space added above.
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::string makeUnique(const std::string &baseName, std::set<std::string> &usedFolded) {
    if (usedFolded.insert(foldCase(baseName)).second) return baseName;
    for (int suffix = 2;; suffix++) {
        const std::string candidate = baseName + " (" + std::to_string(suffix) + ")";
        if (usedFolded.insert(foldCase(candidate)).second) return candidate;
    }
}

std::vector<std::string> createColumnNames(const CsvRecord *headerRecord, int columnCount) {
    std::vector<std::string> fallback(static_cast<size_t>(columnCount));
    for (int i = 0; i < columnCount; i++) fallback[i] = "Column " + std::to_string(i + 1);
    if (headerRecord == nullptr) return fallback;

    std::vector<std::string> names(static_cast<size_t>(columnCount));
    std::set<std::string> used;
    for (int index = 0; index < columnCount; index++) {
        const std::string raw = index < headerRecord->fieldCount()
                                    ? headerRecord->cells[static_cast<size_t>(index)].value
                                    : "";
        std::string base = normalizeHeader(raw);
        if (base.empty()) base = fallback[static_cast<size_t>(index)];
        names[static_cast<size_t>(index)] = makeUnique(base, used);
    }
    return names;
}

}  // namespace

CsvTableProjection CsvTableProjector::create(const CsvParseResult &parseResult,
                                             const CsvTableProjectionOptions &options) {
    validateProjectionOptions(options);

    const CsvRecord *headerRecord =
        options.headerMode == CsvHeaderMode::FirstRecord && !parseResult.records.empty()
            ? &parseResult.records[0]
            : nullptr;
    const int dataRecordStart = headerRecord == nullptr ? 0 : 1;
    const int totalDataRecordCount =
        static_cast<int>(parseResult.records.size()) - dataRecordStart;
    int columnCount = 0;
    for (const auto &record : parseResult.records)
        columnCount = std::max(columnCount, record.fieldCount());

    if (columnCount > options.maximumColumns)
        throw CsvError("The parsed document contains " + std::to_string(columnCount) +
                           " columns, which exceeds the current visual-table limit of " +
                           std::to_string(options.maximumColumns) + ". No columns were hidden.",
                       CsvUserError::ProjectionTooManyColumns, columnCount,
                       options.maximumColumns);
    if (columnCount > options.maximumCells)
        throw CsvError("One visual row would require " + std::to_string(columnCount) +
                           " cells, which exceeds the current aggregate cell limit of " +
                           std::to_string(options.maximumCells) + ". No columns were hidden.",
                       CsvUserError::ProjectionTooManyCells, columnCount, options.maximumCells);

    const std::vector<std::string> columnNames = createColumnNames(headerRecord, columnCount);
    CsvTableProjection projection;
    projection.columns.reserve(static_cast<size_t>(columnCount));
    for (int index = 0; index < columnCount; index++) {
        const bool generated = headerRecord == nullptr || index >= headerRecord->fieldCount() ||
                               isNullOrWhitespace(
                                   headerRecord->cells[static_cast<size_t>(index)].value);
        projection.columns.push_back(
            {index, columnNames[static_cast<size_t>(index)], generated});
    }

    const int rowsAllowedByCellBudget =
        columnCount == 0 ? options.maximumRows : options.maximumCells / columnCount;
    const int rowsToDisplay =
        std::min(totalDataRecordCount, std::min(options.maximumRows, rowsAllowedByCellBudget));
    projection.rows.reserve(static_cast<size_t>(rowsToDisplay));
    for (int displayIndex = 0; displayIndex < rowsToDisplay; displayIndex++) {
        const CsvRecord &sourceRecord =
            parseResult.records[static_cast<size_t>(dataRecordStart + displayIndex)];
        CsvTableRow row;
        row.sourceRecordIndex = sourceRecord.index;
        row.sourceSpan = sourceRecord.sourceSpan;
        row.values.assign(static_cast<size_t>(columnCount), "");
        for (size_t c = 0; c < sourceRecord.cells.size(); c++)
            row.values[c] = sourceRecord.cells[c].value;
        projection.rows.push_back(std::move(row));
    }

    projection.totalDataRecordCount = totalDataRecordCount;
    if (headerRecord != nullptr) projection.headerSourceRecordIndex = headerRecord->index;
    projection.isRowLimited = totalDataRecordCount > rowsToDisplay;
    return projection;
}

// ── CsvTableBuilder ─────────────────────────────────────────────────────────

CsvTableBuildResult CsvTableBuilder::build(const std::string &text,
                                           const CsvTableBuildOptions &options) {
    if (options.delimiterOverride.has_value()) {
        const auto &supported = CsvDialect::supportedDelimiters();
        if (std::find(supported.begin(), supported.end(), *options.delimiterOverride) ==
            supported.end())
            throw CsvError("Supported delimiter overrides are comma, semicolon, and tab.");
    }
    CsvTableProjectionOptions projectionOptions;
    projectionOptions.headerMode = options.headerMode;
    projectionOptions.maximumRows = options.maximumRows;
    projectionOptions.maximumColumns = options.maximumColumns;
    projectionOptions.maximumCells = options.maximumCells;
    validateProjectionOptions(projectionOptions);

    CsvTableBuildResult result;
    if (text.empty()) {
        result.status = CsvTableBuildStatus::Empty;
        return result;
    }

    CsvDialect dialect;
    if (options.delimiterOverride.has_value()) {
        result.delimiterWasAutomatic = false;
        dialect = CsvDialect::create(*options.delimiterOverride, '"', options.headerMode);
    } else {
        result.delimiterWasAutomatic = true;
        result.detectionResult = CsvDialectDetector::detect(text);
        if (!result.detectionResult->isReliable() ||
            !result.detectionResult->suggestedDialect.has_value()) {
            result.status = CsvTableBuildStatus::DelimiterSelectionRequired;
            return result;
        }
        dialect = CsvDialect::create(result.detectionResult->suggestedDialect->delimiter, '"',
                                     options.headerMode);
    }

    result.parseResult = CsvParser::parse(text, dialect);
    result.projection = CsvTableProjector::create(*result.parseResult, projectionOptions);
    result.status = CsvTableBuildStatus::Ready;
    return result;
}

// ── Filters / sort keys / data view ─────────────────────────────────────────

bool CsvColumnFilter::isNumeric(CsvFilterOperator operation) {
    switch (operation) {
        case CsvFilterOperator::NumberEquals:
        case CsvFilterOperator::GreaterThan:
        case CsvFilterOperator::GreaterThanOrEqual:
        case CsvFilterOperator::LessThan:
        case CsvFilterOperator::LessThanOrEqual:
            return true;
        default:
            return false;
    }
}

bool CsvColumnFilter::requiresValue(CsvFilterOperator operation) {
    switch (operation) {
        case CsvFilterOperator::IsEmpty:
        case CsvFilterOperator::IsNotEmpty:
        case CsvFilterOperator::IsWhitespace:
        case CsvFilterOperator::IsNotWhitespace:
            return false;
        default:
            return true;
    }
}

CsvColumnFilter::CsvColumnFilter(int columnIndex, CsvFilterOperator operation, std::string value,
                                 bool matchCase)
    : columnIndex_(columnIndex), operation_(operation), matchCase_(matchCase) {
    if (columnIndex < 0) throw CsvError("Column index cannot be negative.");
    if (utf16Length(value) > kMaximumValueLength)
        throw CsvError("A filter value may contain at most 4,096 characters.",
                       CsvUserError::FilterValueTooLong);
    value_ = requiresValue(operation) ? value : std::string();
    if (isNumeric(operation)) {
        CsvDecimal number;
        if (!CsvDecimal::tryParse(value, number))
            throw CsvError(
                "Use an exact decimal number with a dot, such as -12.5. Grouping, exponents and "
                "rounded values are not supported.",
                CsvUserError::InvalidDecimal);
        numericOperand_ = number;
    }
}

bool CsvColumnFilter::matches(const std::string &value) const {
    if (isNumeric(operation_)) {
        CsvDecimal number;
        if (!CsvDecimal::tryParse(value, number)) return false;
        const int result = number.compare(*numericOperand_);
        switch (operation_) {
            case CsvFilterOperator::NumberEquals: return result == 0;
            case CsvFilterOperator::GreaterThan: return result > 0;
            case CsvFilterOperator::GreaterThanOrEqual: return result >= 0;
            case CsvFilterOperator::LessThan: return result < 0;
            case CsvFilterOperator::LessThanOrEqual: return result <= 0;
            default: return false;
        }
    }
    auto contains = [&](const std::string &h, const std::string &n) {
        return matchCase_ ? containsOrdinal(h, n) : containsCI(h, n);
    };
    auto equals = [&](const std::string &a, const std::string &b) {
        return matchCase_ ? a == b : equalsCI(a, b);
    };
    switch (operation_) {
        case CsvFilterOperator::Contains: return contains(value, value_);
        case CsvFilterOperator::DoesNotContain: return !contains(value, value_);
        case CsvFilterOperator::Equals: return equals(value, value_);
        case CsvFilterOperator::DoesNotEqual: return !equals(value, value_);
        case CsvFilterOperator::StartsWith:
            return matchCase_ ? value.rfind(value_, 0) == 0 : startsWithCI(value, value_);
        case CsvFilterOperator::EndsWith:
            return matchCase_ ? (value.size() >= value_.size() &&
                                 value.compare(value.size() - value_.size(), value_.size(),
                                               value_) == 0)
                              : endsWithCI(value, value_);
        case CsvFilterOperator::IsEmpty: return value.empty();
        case CsvFilterOperator::IsNotEmpty: return !value.empty();
        case CsvFilterOperator::IsWhitespace: return isWhitespaceOnly(value);
        case CsvFilterOperator::IsNotWhitespace: return value.empty() || !isWhitespaceOnly(value);
        default: throw CsvError("Unsupported column predicate.");
    }
}

CsvSortKey::CsvSortKey(int columnIndexIn, CsvTableSortDirection directionIn, CsvSortKind kindIn)
    : columnIndex(columnIndexIn), direction(directionIn), kind(kindIn) {
    if (columnIndexIn < 0) throw CsvError("Column index cannot be negative.");
    if (directionIn != CsvTableSortDirection::Ascending &&
        directionIn != CsvTableSortDirection::Descending)
        throw CsvError("A sort key requires an ascending or descending direction.");
}

CsvDataViewDefinition::CsvDataViewDefinition(std::vector<CsvColumnFilter> filters,
                                             CsvFilterCombination combination,
                                             std::vector<CsvSortKey> sortKeys)
    : filters_(std::move(filters)), sortKeys_(std::move(sortKeys)), combination_(combination) {
    if (filters_.size() > kMaximumFilters)
        throw CsvError("Use at most eight non-null filter conditions.",
                       CsvUserError::TooManyFilters);
    if (sortKeys_.size() > kMaximumSortKeys)
        throw CsvError("Use at most three non-null sort levels.", CsvUserError::TooManySortLevels);
    std::set<int> sortColumns;
    for (const auto &key : sortKeys_)
        if (!sortColumns.insert(key.columnIndex).second)
            throw CsvError("Each sort level must use a different column.",
                           CsvUserError::DuplicateSortColumn);
}

void CsvDataViewDefinition::validateColumns(int columnCount) const {
    for (const auto &filter : filters_)
        if (filter.columnIndex() >= columnCount)
            throw CsvError("View rules refer to a column outside the current table.",
                           CsvUserError::InvalidViewColumn);
    for (const auto &key : sortKeys_)
        if (key.columnIndex >= columnCount)
            throw CsvError("View rules refer to a column outside the current table.",
                           CsvUserError::InvalidViewColumn);
}

bool CsvDataViewDefinition::matchesRow(const CsvTableRow &row) const {
    if (filters_.empty()) return true;
    for (const auto &filter : filters_) {
        const bool matches = filter.matches(row.values[static_cast<size_t>(filter.columnIndex())]);
        if (combination_ == CsvFilterCombination::All && !matches) return false;
        if (combination_ == CsvFilterCombination::Any && matches) return true;
    }
    return combination_ == CsvFilterCombination::All;
}

// ── CsvTableViewBuilder ─────────────────────────────────────────────────────

namespace {

struct IndexedRow {
    const CsvTableRow *row;
    int originalIndex;
};

std::string trimAsciiAndUnicode(const std::string &s) {
    // string.Trim(): Unicode whitespace from both ends.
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

bool matchesSearch(const CsvTableRow &row, const std::string &searchText,
                   std::optional<int> columnIndex) {
    if (columnIndex.has_value())
        return containsCI(row.values[static_cast<size_t>(*columnIndex)], searchText);
    for (const auto &value : row.values)
        if (containsCI(value, searchText)) return true;
    return false;
}

void validateViewColumnIndex(std::optional<int> index, int columnCount) {
    if (!index.has_value()) return;
    if (*index < 0 || *index >= columnCount)
        throw CsvError("The column index must identify an existing projected column.");
}

void applyAdvancedSort(std::vector<IndexedRow> &rows, const std::vector<CsvSortKey> &keys) {
    // Parse each numeric key once per surviving row; original index is the tie key.
    std::vector<std::unordered_map<int, std::optional<CsvDecimal>>> numbers(keys.size());
    for (size_t k = 0; k < keys.size(); k++) {
        if (keys[k].kind != CsvSortKind::Number) continue;
        for (const auto &entry : rows) {
            CsvDecimal n;
            numbers[k][entry.originalIndex] =
                CsvDecimal::tryParse(entry.row->values[static_cast<size_t>(keys[k].columnIndex)],
                                     n)
                    ? std::optional<CsvDecimal>(n)
                    : std::nullopt;
        }
    }
    std::stable_sort(rows.begin(), rows.end(), [&](const IndexedRow &left, const IndexedRow &right) {
        for (size_t k = 0; k < keys.size(); k++) {
            const auto &key = keys[k];
            int comparison;
            if (key.kind == CsvSortKind::Number) {
                const auto &a = numbers[k].at(left.originalIndex);
                const auto &b = numbers[k].at(right.originalIndex);
                // Missing/invalid numbers stay LAST in either direction.
                if (a.has_value() != b.has_value()) return a.has_value();
                comparison = a.has_value() ? a->compare(*b) : 0;
            } else {
                comparison = compareCI(left.row->values[static_cast<size_t>(key.columnIndex)],
                                       right.row->values[static_cast<size_t>(key.columnIndex)]);
            }
            if (comparison != 0)
                return key.direction == CsvTableSortDirection::Ascending ? comparison < 0
                                                                         : comparison > 0;
        }
        return left.originalIndex < right.originalIndex;
    });
}

void applySimpleSort(std::vector<IndexedRow> &rows, std::optional<int> columnIndex,
                     CsvTableSortDirection direction) {
    if (!columnIndex.has_value() || direction == CsvTableSortDirection::None) return;
    std::stable_sort(rows.begin(), rows.end(), [&](const IndexedRow &a, const IndexedRow &b) {
        const int c = compareCI(a.row->values[static_cast<size_t>(*columnIndex)],
                                b.row->values[static_cast<size_t>(*columnIndex)]);
        if (c != 0) return direction == CsvTableSortDirection::Ascending ? c < 0 : c > 0;
        return a.originalIndex < b.originalIndex;
    });
}

}  // namespace

CsvTableViewResult CsvTableViewBuilder::build(const CsvTableProjection &projection,
                                              const CsvTableViewOptions &options) {
    options.dataView.validateColumns(projection.columnCount());
    if (!options.dataView.sortKeys().empty() &&
        (options.sortColumnIndex.has_value() ||
         options.sortDirection != CsvTableSortDirection::None))
        throw CsvError("Use either advanced sort levels or the single-column sort, not both.");
    validateViewColumnIndex(options.searchColumnIndex, projection.columnCount());
    validateViewColumnIndex(options.sortColumnIndex, projection.columnCount());
    if (options.sortDirection != CsvTableSortDirection::None && !options.sortColumnIndex.has_value())
        throw CsvError("A sort column is required when a sort direction is selected.");

    const std::string effectiveSearchText = trimAsciiAndUnicode(options.searchText);
    std::vector<IndexedRow> indexed;
    indexed.reserve(projection.rows.size());
    for (size_t i = 0; i < projection.rows.size(); i++) {
        const CsvTableRow &row = projection.rows[i];
        if (!effectiveSearchText.empty() &&
            !matchesSearch(row, effectiveSearchText, options.searchColumnIndex))
            continue;
        if (!options.dataView.filters().empty() && !options.dataView.matchesRow(row)) continue;
        indexed.push_back({&row, static_cast<int>(i)});
    }

    if (!options.dataView.sortKeys().empty())
        applyAdvancedSort(indexed, options.dataView.sortKeys());
    else
        applySimpleSort(indexed, options.sortColumnIndex, options.sortDirection);

    CsvTableViewResult result;
    result.rows.reserve(indexed.size());
    for (const auto &entry : indexed) result.rows.push_back(*entry.row);
    result.totalRowCount = projection.displayedRowCount();
    result.effectiveSearchText = effectiveSearchText;
    result.searchColumnIndex = options.searchColumnIndex;
    if (!options.dataView.sortKeys().empty()) {
        result.sortColumnIndex = options.dataView.sortKeys().front().columnIndex;
        result.sortDirection = options.dataView.sortKeys().front().direction;
    } else {
        result.sortColumnIndex = options.sortColumnIndex;
        result.sortDirection = options.sortDirection;
    }
    result.dataView = options.dataView;
    return result;
}

// ── CsvCellSearchIndex ──────────────────────────────────────────────────────

CsvCellSearchIndex CsvCellSearchIndex::create(const CsvTableViewResult &view) {
    CsvCellSearchIndex index;
    if (view.effectiveSearchText.empty()) return index;
    for (size_t row = 0; row < view.rows.size(); row++) {
        const auto &values = view.rows[row].values;
        const int first = view.searchColumnIndex.value_or(0);
        const int last =
            view.searchColumnIndex.has_value() ? first + 1 : static_cast<int>(values.size());
        for (int column = first; column < last; column++) {
            if (column < 0 || column >= static_cast<int>(values.size())) continue;
            if (containsCI(values[static_cast<size_t>(column)], view.effectiveSearchText))
                index.cells_.push_back({static_cast<int>(row), column});
        }
    }
    return index;
}

int CsvCellSearchIndex::lowerBound(int row, int column) const {
    int low = 0, high = count();
    while (low < high) {
        const int middle = low + (high - low) / 2;
        const CsvSearchCell &cell = cells_[static_cast<size_t>(middle)];
        if (cell.rowIndex < row || (cell.rowIndex == row && cell.columnIndex < column))
            low = middle + 1;
        else
            high = middle;
    }
    return low;
}

int CsvCellSearchIndex::findIndex(int row, int column) const {
    const int position = lowerBound(row, column);
    return position < count() && cells_[static_cast<size_t>(position)] == CsvSearchCell{row, column}
               ? position
               : -1;
}

int CsvCellSearchIndex::moveFrom(int row, int column, bool backwards) const {
    if (count() == 0) return -1;
    if (row < 0 || column < 0) return backwards ? count() - 1 : 0;
    int position = lowerBound(row, column);
    const bool exact = position < count() &&
                       cells_[static_cast<size_t>(position)] == CsvSearchCell{row, column};
    if (backwards) return position == 0 ? count() - 1 : position - 1;
    if (exact) position++;
    return position == count() ? 0 : position;
}

// ── CsvColumnProfile ────────────────────────────────────────────────────────

CsvColumnProfile CsvColumnProfile::build(const CsvTableViewResult &view, int columnIndex,
                                         int columnCount, int sampleLimit) {
    if (columnCount < 0) throw CsvError("Column count cannot be negative.");
    if (columnIndex < 0 || columnIndex >= columnCount)
        throw CsvError("The column index must identify an existing projected column.");
    if (sampleLimit < 0 || sampleLimit > 100) throw CsvError("Sample limit must be 0..100.");

    std::map<std::string, int> frequencies;  // ordinal order (ties deterministic)
    CsvColumnProfile profile;
    for (const auto &row : view.rows) {
        if (columnIndex >= static_cast<int>(row.values.size()))
            throw CsvError("The column index must identify an existing projected column.");
        const std::string &value = row.values[static_cast<size_t>(columnIndex)];
        if (value.empty())
            profile.emptyCount++;
        else if (isWhitespaceOnly(value))
            profile.whitespaceOnlyCount++;
        profile.maximumLength =
            std::max(profile.maximumLength, static_cast<int>(utf16Length(value)));
        frequencies[value]++;
        CsvDecimal number;
        if (CsvDecimal::tryParse(value, number)) {
            profile.numericCount++;
            if (!profile.minimum.has_value() || number.compare(*profile.minimum) < 0)
                profile.minimum = number;
            if (!profile.maximum.has_value() || number.compare(*profile.maximum) > 0)
                profile.maximum = number;
        }
    }
    profile.rowCount = static_cast<int>(view.rows.size());
    profile.distinctCount = static_cast<int>(frequencies.size());
    for (const auto &entry : frequencies)
        if (entry.second > 1) profile.repeatedValueCount++;

    // Most frequent, ties by ordinal value order (the map is already ordinal-ordered).
    std::vector<std::pair<std::string, int>> sorted(frequencies.begin(), frequencies.end());
    std::stable_sort(sorted.begin(), sorted.end(),
                     [](const auto &a, const auto &b) { return a.second > b.second; });
    const size_t take = std::min(sorted.size(), static_cast<size_t>(sampleLimit));
    profile.mostFrequent.reserve(take);
    for (size_t i = 0; i < take; i++)
        profile.mostFrequent.push_back({sorted[i].first, sorted[i].second});
    return profile;
}

// ── Sizing policies ─────────────────────────────────────────────────────────

namespace {
int measureLongestLine(const std::string &value) {
    // Longest physical line measured in UTF-16 units (upstream counts chars).
    int longest = 0, current = 0;
    size_t i = 0;
    while (i < value.size()) {
        const uint32_t cp = utf8Next(value, i);
        if (cp == '\r' || cp == '\n') {
            longest = std::max(longest, current);
            current = 0;
            continue;
        }
        current += cp >= 0x10000 ? 2 : 1;
    }
    return std::max(longest, current);
}
}  // namespace

std::vector<float> CsvColumnFillWeightCalculator::calculate(const CsvTableProjection &projection,
                                                            int maximumSampledRows) {
    if (maximumSampledRows <= 0)
        throw CsvError("The maximum sampled-row count must be positive.");
    std::vector<int> extents;
    extents.reserve(projection.columns.size());
    for (const auto &column : projection.columns) extents.push_back(measureLongestLine(column.name));

    std::vector<int> sampleIndexes;
    const int rowCount = projection.displayedRowCount();
    if (rowCount <= maximumSampledRows) {
        for (int i = 0; i < rowCount; i++) sampleIndexes.push_back(i);
    } else if (maximumSampledRows == 1) {
        sampleIndexes.push_back(0);
    } else {
        const int lastIndex = rowCount - 1;
        const double denominator = maximumSampledRows - 1.0;
        for (int s = 0; s < maximumSampledRows; s++)
            sampleIndexes.push_back(
                static_cast<int>(std::llround(s * lastIndex / denominator)));
    }

    for (int rowIndex : sampleIndexes) {
        const auto &row = projection.rows[static_cast<size_t>(rowIndex)];
        for (size_t c = 0; c < extents.size(); c++)
            extents[c] = std::max(extents[c], measureLongestLine(row.values[c]));
    }

    std::vector<float> weights;
    weights.reserve(extents.size());
    for (int extent : extents)
        weights.push_back(std::clamp(static_cast<float>(extent), kMinimumFillWeight,
                                     kMaximumFillWeight));
    return weights;
}

bool CsvGridRenderingPolicy::shouldUseVirtualReadOnlyRows(int rowCount, int columnCount) {
    if (rowCount < 0 || columnCount < 0) throw CsvError("Counts cannot be negative.");
    if (rowCount == 0 || columnCount == 0) return false;
    return rowCount >= kVirtualRowThreshold ||
           static_cast<long long>(rowCount) * columnCount >= kVirtualCellThreshold;
}

int DockPanelSizingPolicy::calculateTargetWidth(int hostClientWidth, int currentDockWidth,
                                                int dpi) {
    if (hostClientWidth <= 0) throw CsvError("The host client width must be positive.");
    if (currentDockWidth <= 0) throw CsvError("The current dock width must be positive.");
    if (dpi <= 0) throw CsvError("DPI must be positive.");

    auto scale = [dpi](int logicalPixels) {
        return static_cast<int>(std::llround(logicalPixels * (dpi / 96.0)));
    };
    const int defaultWidthUpperBound = scale(280);
    if (currentDockWidth > defaultWidthUpperBound) return currentDockWidth;
    const int minimumUsableWidth = scale(520);
    const int minimumEditorWidth = scale(420);
    const int maximumPreferredWidth = scale(900);
    const int maximumAllowedWidth = hostClientWidth - minimumEditorWidth;
    if (maximumAllowedWidth <= currentDockWidth) return currentDockWidth;
    const int proportionalWidth = static_cast<int>(std::llround(hostClientWidth * 0.44));
    int preferredWidth = std::max(minimumUsableWidth, proportionalWidth);
    preferredWidth = std::min(preferredWidth, maximumPreferredWidth);
    preferredWidth = std::min(preferredWidth, maximumAllowedWidth);
    return std::max(currentDockWidth, preferredWidth);
}

}  // namespace csv
