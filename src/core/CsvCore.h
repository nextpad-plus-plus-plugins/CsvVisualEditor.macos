// CsvCore — domain model, parser and dialect detector. A faithful C++ port of
// CsvVisualEditor.Core (C#, GPL-3, Zolnai Zsolt): CsvCell/CsvRecord/CsvDialect/
// CsvDiagnostic/CsvParser/CsvDialectDetector. Text is std::string UTF-8; spans
// are byte offsets into the decoded snapshot (the structural characters are all
// ASCII, so byte-wise scanning is exact for UTF-8).
#pragma once

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace csv {

// ── Errors ──────────────────────────────────────────────────────────────────
// Port of CsvUserError + CsvErrorDetails: structured presentation metadata.
enum class CsvUserError {
    None,
    FilterValueTooLong,
    InvalidDecimal,
    TooManyFilters,
    TooManySortLevels,
    DuplicateSortColumn,
    InvalidViewColumn,
    ClipboardTooLarge,
    ClipboardTooManyRows,
    ClipboardTooManyColumns,
    ClipboardNotRectangular,
    ClipboardTooManyCells,
    ClipboardControlCharacter,
    ProjectionTooManyColumns,
    ProjectionTooManyCells,
};

class CsvError : public std::runtime_error {
public:
    explicit CsvError(const std::string &message, CsvUserError code = CsvUserError::None,
                      long long arg0 = 0, long long arg1 = 0)
        : std::runtime_error(message), code(code), arg0(arg0), arg1(arg1) {}
    CsvUserError code;
    long long arg0;
    long long arg1;
};

// ── Spans and cells ─────────────────────────────────────────────────────────
struct CsvSourceSpan {
    int start = 0;
    int length = 0;
    int end() const { return start + length; }
    bool operator==(const CsvSourceSpan &o) const {
        return start == o.start && length == o.length;
    }
    bool operator!=(const CsvSourceSpan &o) const { return !(*this == o); }
};

struct CsvCell {
    std::string value;
    CsvSourceSpan sourceSpan;
    bool isQuoted = false;
};

struct CsvRecord {
    int index = 0;
    std::vector<CsvCell> cells;
    CsvSourceSpan sourceSpan;
    int fieldCount() const { return static_cast<int>(cells.size()); }
    bool isBlank() const {
        return cells.size() == 1 && cells[0].value.empty() && !cells[0].isQuoted;
    }
};

// ── Dialect ─────────────────────────────────────────────────────────────────
enum class CsvHeaderMode { Unknown, FirstRecord, NoHeader };

struct CsvDialect {
    char delimiter = ',';
    char quote = '"';
    CsvHeaderMode headerMode = CsvHeaderMode::Unknown;

    // Throws CsvError for unsupported delimiters (comma, semicolon, tab only).
    static CsvDialect create(char delimiter, char quote = '"',
                             CsvHeaderMode headerMode = CsvHeaderMode::Unknown);
    static const std::vector<char> &supportedDelimiters();
    std::string delimiterDisplayName() const;
    bool operator==(const CsvDialect &o) const {
        return delimiter == o.delimiter && quote == o.quote && headerMode == o.headerMode;
    }
};

// ── Diagnostics ─────────────────────────────────────────────────────────────
enum class CsvDiagnosticSeverity { Information, Warning, Error };

namespace diag {
inline constexpr const char *UnexpectedQuoteInUnquotedField = "CSV001";
inline constexpr const char *UnexpectedCharacterAfterClosingQuote = "CSV002";
inline constexpr const char *UnterminatedQuotedField = "CSV003";
inline constexpr const char *InconsistentFieldCount = "CSV004";
inline constexpr const char *LeadingBomRemoved = "CSV005";
inline constexpr const char *LowDelimiterConfidence = "CSVD001";
inline constexpr const char *NoReliableDelimiter = "CSVD002";
inline constexpr const char *AmbiguousDelimiter = "CSVD003";
}  // namespace diag

struct CsvDiagnostic {
    CsvDiagnosticSeverity severity = CsvDiagnosticSeverity::Information;
    std::string code;
    std::string message;  // English reference text; the UI localizes by code.
    int characterOffset = 0;
    std::optional<int> recordIndex;
    std::optional<int> actualFieldCount;
    std::optional<int> expectedFieldCount;
};

// ── Parser ──────────────────────────────────────────────────────────────────
struct CsvParseOptions {
    bool removeLeadingBom = true;
    bool reportInconsistentFieldCounts = true;
};

struct CsvParseResult {
    CsvDialect dialect;
    std::vector<CsvRecord> records;
    std::vector<CsvDiagnostic> diagnostics;
    std::optional<int> expectedFieldCount;
    bool hasErrors() const {
        for (const auto &d : diagnostics)
            if (d.severity == CsvDiagnosticSeverity::Error) return true;
        return false;
    }
};

class CsvParser {
public:
    static CsvParseResult parse(const std::string &text, const CsvDialect &dialect,
                                const CsvParseOptions &options = {});
    // Bounded sampling parse used by the dialect detector.
    static CsvParseResult parseSample(const std::string &text, const CsvDialect &dialect,
                                      int maximumLogicalRecords, int maximumCharacters);
};

// Verifies that a parse result was produced from exactly this snapshot text.
// Throws CsvError when it was not.
void ensureParseMatchesSnapshot(const std::string &snapshotText, const CsvParseResult &parseResult);

// ── Dialect detection ───────────────────────────────────────────────────────
struct CsvDialectDetectionOptions {
    int maximumLogicalRecords = 20;
    int maximumSampleCharacters = 1048576;
    int minimumSuggestionScore = 35;
};

struct CsvDelimiterCandidateScore {
    char delimiter = ',';
    int score = 0;
    int sampledRecordCount = 0;
    int modeFieldCount = 0;
    int consistentRecordCount = 0;
    int multiFieldRecordCount = 0;
    int delimiterCount = 0;
    int numericAdjacentDelimiterCount = 0;
    int parseErrorCount = 0;
};

enum class CsvDelimiterConfidence { None, Low, Medium, High };

struct CsvDialectDetectionResult {
    std::optional<CsvDialect> suggestedDialect;
    CsvDelimiterConfidence confidence = CsvDelimiterConfidence::None;
    std::vector<CsvDelimiterCandidateScore> candidates;
    std::vector<CsvDiagnostic> diagnostics;
    bool hasSuggestion() const { return suggestedDialect.has_value(); }
    bool isReliable() const {
        return confidence == CsvDelimiterConfidence::Medium ||
               confidence == CsvDelimiterConfidence::High;
    }
};

class CsvDialectDetector {
public:
    static CsvDialectDetectionResult detect(const std::string &text,
                                            const CsvDialectDetectionOptions &options = {});
};

}  // namespace csv
