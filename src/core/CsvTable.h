// CsvTable — bounded projection, view building (search/filter/sort), search
// index, column profile and sizing policies. Port of CsvTableProjector,
// CsvTableViewBuilder, CsvDataViewDefinition, CsvCellSearchIndex,
// CsvColumnProfile, CsvColumnFillWeightCalculator, CsvGridRenderingPolicy and
// DockPanelSizingPolicy.
#pragma once

#include "CsvCore.h"
#include "CsvUtf8.h"

namespace csv {

// ── Projection ──────────────────────────────────────────────────────────────
struct CsvTableColumn {
    int index = 0;
    std::string name;
    bool isGeneratedName = false;
};

struct CsvTableRow {
    int sourceRecordIndex = 0;
    std::vector<std::string> values;
    CsvSourceSpan sourceSpan;
};

struct CsvTableProjectionOptions {
    CsvHeaderMode headerMode = CsvHeaderMode::FirstRecord;
    int maximumRows = 10000;
    int maximumColumns = 512;
    int maximumCells = 250000;
};

struct CsvTableProjection {
    std::vector<CsvTableColumn> columns;
    std::vector<CsvTableRow> rows;
    int totalDataRecordCount = 0;
    std::optional<int> headerSourceRecordIndex;
    bool isRowLimited = false;
    int columnCount() const { return static_cast<int>(columns.size()); }
    int displayedRowCount() const { return static_cast<int>(rows.size()); }
};

class CsvTableProjector {
public:
    static CsvTableProjection create(const CsvParseResult &parseResult,
                                     const CsvTableProjectionOptions &options = {});
};

// ── Build (detection + parse + projection) ──────────────────────────────────
struct CsvTableBuildOptions {
    std::optional<char> delimiterOverride;
    CsvHeaderMode headerMode = CsvHeaderMode::FirstRecord;
    int maximumRows = 10000;
    int maximumColumns = 512;
    int maximumCells = 250000;
};

enum class CsvTableBuildStatus { Empty, DelimiterSelectionRequired, Ready };

struct CsvTableBuildResult {
    CsvTableBuildStatus status = CsvTableBuildStatus::Empty;
    std::optional<CsvDialectDetectionResult> detectionResult;
    std::optional<CsvParseResult> parseResult;
    std::optional<CsvTableProjection> projection;
    bool delimiterWasAutomatic = false;
};

class CsvTableBuilder {
public:
    static CsvTableBuildResult build(const std::string &text,
                                     const CsvTableBuildOptions &options = {});
};

// ── View definition: filters and sort keys ──────────────────────────────────
enum class CsvTableSortDirection { None, Ascending, Descending };
enum class CsvFilterCombination { All, Any };
enum class CsvSortKind { Text, Number };

enum class CsvFilterOperator {
    Contains,
    DoesNotContain,
    Equals,
    DoesNotEqual,
    StartsWith,
    EndsWith,
    IsEmpty,
    IsNotEmpty,
    IsWhitespace,
    IsNotWhitespace,
    NumberEquals,
    GreaterThan,
    GreaterThanOrEqual,
    LessThan,
    LessThanOrEqual,
};

class CsvColumnFilter {
public:
    static constexpr int kMaximumValueLength = 4096;
    // Throws CsvError (InvalidDecimal / FilterValueTooLong).
    CsvColumnFilter(int columnIndex, CsvFilterOperator operation, std::string value = "",
                    bool matchCase = false);
    int columnIndex() const { return columnIndex_; }
    CsvFilterOperator operation() const { return operation_; }
    const std::string &value() const { return value_; }
    bool matchCase() const { return matchCase_; }
    bool matches(const std::string &value) const;
    static bool isNumeric(CsvFilterOperator operation);
    static bool requiresValue(CsvFilterOperator operation);

private:
    int columnIndex_;
    CsvFilterOperator operation_;
    std::string value_;
    bool matchCase_;
    std::optional<CsvDecimal> numericOperand_;
};

struct CsvSortKey {
    // Throws CsvError on invalid input.
    CsvSortKey(int columnIndex, CsvTableSortDirection direction,
               CsvSortKind kind = CsvSortKind::Text);
    int columnIndex;
    CsvTableSortDirection direction;
    CsvSortKind kind;
};

class CsvDataViewDefinition {
public:
    static constexpr int kMaximumFilters = 8;
    static constexpr int kMaximumSortKeys = 3;
    CsvDataViewDefinition() = default;
    // Throws CsvError (TooManyFilters / TooManySortLevels / DuplicateSortColumn).
    CsvDataViewDefinition(std::vector<CsvColumnFilter> filters, CsvFilterCombination combination,
                          std::vector<CsvSortKey> sortKeys = {});
    const std::vector<CsvColumnFilter> &filters() const { return filters_; }
    const std::vector<CsvSortKey> &sortKeys() const { return sortKeys_; }
    CsvFilterCombination combination() const { return combination_; }
    bool isActive() const { return !filters_.empty() || !sortKeys_.empty(); }
    void validateColumns(int columnCount) const;  // throws InvalidViewColumn
    bool matchesRow(const CsvTableRow &row) const;

private:
    std::vector<CsvColumnFilter> filters_;
    std::vector<CsvSortKey> sortKeys_;
    CsvFilterCombination combination_ = CsvFilterCombination::All;
};

// ── View builder ────────────────────────────────────────────────────────────
struct CsvTableViewOptions {
    std::string searchText;
    CsvDataViewDefinition dataView;
    std::optional<int> searchColumnIndex;
    std::optional<int> sortColumnIndex;
    CsvTableSortDirection sortDirection = CsvTableSortDirection::None;
};

struct CsvTableViewResult {
    std::vector<CsvTableRow> rows;
    int totalRowCount = 0;
    std::string effectiveSearchText;
    std::optional<int> searchColumnIndex;
    std::optional<int> sortColumnIndex;
    CsvTableSortDirection sortDirection = CsvTableSortDirection::None;
    CsvDataViewDefinition dataView;
    int visibleRowCount() const { return static_cast<int>(rows.size()); }
    bool isFiltered() const {
        return !effectiveSearchText.empty() || !dataView.filters().empty();
    }
    bool isSorted() const {
        return sortColumnIndex.has_value() && sortDirection != CsvTableSortDirection::None;
    }
};

class CsvTableViewBuilder {
public:
    static CsvTableViewResult build(const CsvTableProjection &projection,
                                    const CsvTableViewOptions &options = {});
};

// ── Search index ────────────────────────────────────────────────────────────
struct CsvSearchCell {
    int rowIndex = 0;
    int columnIndex = 0;
    bool operator==(const CsvSearchCell &o) const {
        return rowIndex == o.rowIndex && columnIndex == o.columnIndex;
    }
};

class CsvCellSearchIndex {
public:
    static CsvCellSearchIndex create(const CsvTableViewResult &view);
    const std::vector<CsvSearchCell> &cells() const { return cells_; }
    int count() const { return static_cast<int>(cells_.size()); }
    int findIndex(int row, int column) const;
    // Next/previous match in row-major order, wrapping; -1 when empty.
    int moveFrom(int row, int column, bool backwards) const;

private:
    std::vector<CsvSearchCell> cells_;
    int lowerBound(int row, int column) const;
};

// ── Column profile ──────────────────────────────────────────────────────────
struct CsvValueFrequency {
    std::string value;
    int count = 0;
};

struct CsvColumnProfile {
    int rowCount = 0;
    int emptyCount = 0;
    int whitespaceOnlyCount = 0;
    int numericCount = 0;
    int distinctCount = 0;
    int repeatedValueCount = 0;
    int maximumLength = 0;  // UTF-16 units, as upstream reports
    std::optional<CsvDecimal> minimum;
    std::optional<CsvDecimal> maximum;
    std::vector<CsvValueFrequency> mostFrequent;
    int nonNumericCount() const { return rowCount - numericCount; }
    int duplicateOccurrenceCount() const { return rowCount - distinctCount; }

    static CsvColumnProfile build(const CsvTableViewResult &view, int columnIndex, int columnCount,
                                  int sampleLimit = 20);
};

// ── Sizing / rendering policies ─────────────────────────────────────────────
class CsvColumnFillWeightCalculator {
public:
    static constexpr int kDefaultMaximumSampledRows = 256;
    static constexpr float kMinimumFillWeight = 8.0f;
    static constexpr float kMaximumFillWeight = 60.0f;
    static std::vector<float> calculate(const CsvTableProjection &projection,
                                        int maximumSampledRows = kDefaultMaximumSampledRows);
};

class CsvGridRenderingPolicy {
public:
    static constexpr int kVirtualRowThreshold = 1000;
    static constexpr int kVirtualCellThreshold = 40000;
    static bool shouldUseVirtualReadOnlyRows(int rowCount, int columnCount);
};

class DockPanelSizingPolicy {
public:
    static int calculateTargetWidth(int hostClientWidth, int currentDockWidth, int dpi = 96);
};

}  // namespace csv
