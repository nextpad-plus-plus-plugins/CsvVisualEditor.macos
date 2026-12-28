#include "CsvCore.h"

#include <algorithm>
#include <map>

namespace csv {

// ── CsvDialect ──────────────────────────────────────────────────────────────

const std::vector<char> &CsvDialect::supportedDelimiters() {
    static const std::vector<char> delimiters = {',', ';', '\t'};
    return delimiters;
}

CsvDialect CsvDialect::create(char delimiter, char quote, CsvHeaderMode headerMode) {
    const auto &supported = supportedDelimiters();
    if (std::find(supported.begin(), supported.end(), delimiter) == supported.end())
        throw CsvError("Supported delimiters are comma, semicolon, and tab.");
    if (quote == '\r' || quote == '\n' || quote == delimiter)
        throw CsvError(
            "The quote character must differ from the delimiter and cannot be a line break.");
    CsvDialect d;
    d.delimiter = delimiter;
    d.quote = quote;
    d.headerMode = headerMode;
    return d;
}

std::string CsvDialect::delimiterDisplayName() const {
    switch (delimiter) {
        case ',': return "comma";
        case ';': return "semicolon";
        case '\t': return "tab";
        default: {
            char buf[16];
            snprintf(buf, sizeof(buf), "U+%04X", static_cast<unsigned>(delimiter));
            return buf;
        }
    }
}

// ── CsvParser ───────────────────────────────────────────────────────────────

namespace {

bool isLineBreak(char c) { return c == '\r' || c == '\n'; }

size_t consumeLineBreak(const std::string &text, size_t position, size_t scanEnd) {
    if (text[position] == '\r' && position + 1 < scanEnd && text[position + 1] == '\n')
        return position + 2;
    return position + 1;
}

std::optional<int> determineExpectedFieldCount(const std::vector<CsvRecord> &records) {
    // Mode of non-blank field counts; ties resolved by the earliest record.
    std::map<int, std::pair<int, int>> groups;  // fieldCount -> (count, minIndex)
    for (const auto &record : records) {
        if (record.isBlank()) continue;
        auto it = groups.find(record.fieldCount());
        if (it == groups.end())
            groups.emplace(record.fieldCount(), std::make_pair(1, record.index));
        else {
            it->second.first++;
            it->second.second = std::min(it->second.second, record.index);
        }
    }
    if (groups.empty()) return std::nullopt;
    const std::pair<const int, std::pair<int, int>> *best = nullptr;
    for (const auto &entry : groups) {
        if (best == nullptr || entry.second.first > best->second.first ||
            (entry.second.first == best->second.first &&
             entry.second.second < best->second.second))
            best = &entry;
    }
    return best->first;
}

CsvParseResult parseCore(const std::string &text, const CsvDialect &dialect,
                         const CsvParseOptions &options, std::optional<int> maximumLogicalRecords,
                         std::optional<int> maximumCharacters) {
    std::vector<CsvRecord> records;
    std::vector<CsvDiagnostic> diagnostics;
    std::vector<CsvCell> cells;
    std::string fieldBuilder;

    size_t position = 0;
    // UTF-8 BOM is the 3-byte sequence EF BB BF.
    if (options.removeLeadingBom && text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        diagnostics.push_back({CsvDiagnosticSeverity::Information, diag::LeadingBomRemoved,
                               "A leading Unicode BOM marker was excluded from the first field.", 0,
                               std::nullopt, std::nullopt, std::nullopt});
        position = 3;
    }

    const size_t scanEnd = maximumCharacters.has_value()
                               ? std::min(text.size(), static_cast<size_t>(*maximumCharacters))
                               : text.size();
    bool stoppedAtSampleLimit = false;
    int recordIndex = 0;
    size_t recordStart = position;
    size_t fieldStart = position;
    bool fieldAtStart = true;
    bool fieldIsQuoted = false;
    bool inQuotedField = false;
    bool afterClosingQuote = false;
    bool recordHasData = false;

    auto addCell = [&](size_t endExclusive) {
        cells.push_back({fieldBuilder,
                         {static_cast<int>(fieldStart), static_cast<int>(endExclusive - fieldStart)},
                         fieldIsQuoted});
    };
    auto addRecord = [&](size_t endExclusive) {
        CsvRecord record;
        record.index = recordIndex;
        record.cells = cells;
        record.sourceSpan = {static_cast<int>(recordStart),
                             static_cast<int>(endExclusive - recordStart)};
        records.push_back(std::move(record));
        recordIndex++;
    };
    auto hasReachedRecordLimit = [&]() {
        return maximumLogicalRecords.has_value() &&
               static_cast<int>(records.size()) >= *maximumLogicalRecords;
    };
    auto resetField = [&](size_t start) {
        fieldBuilder.clear();
        fieldStart = start;
        fieldAtStart = true;
        fieldIsQuoted = false;
        inQuotedField = false;
        afterClosingQuote = false;
    };
    auto resetRecord = [&](size_t start) {
        cells.clear();
        recordStart = start;
        recordHasData = false;
        resetField(start);
    };

    while (position < scanEnd) {
        const char current = text[position];

        if (inQuotedField) {
            if (current == dialect.quote) {
                if (position + 1 < scanEnd && text[position + 1] == dialect.quote) {
                    fieldBuilder.push_back(dialect.quote);
                    position += 2;
                    continue;
                }
                inQuotedField = false;
                afterClosingQuote = true;
                position++;
                continue;
            }
            fieldBuilder.push_back(current);
            position++;
            continue;
        }

        if (afterClosingQuote) {
            if (current == dialect.delimiter) {
                addCell(position);
                recordHasData = true;
                position++;
                resetField(position);
                continue;
            }
            if (isLineBreak(current)) {
                addCell(position);
                addRecord(position);
                position = consumeLineBreak(text, position, scanEnd);
                if (hasReachedRecordLimit()) {
                    stoppedAtSampleLimit = true;
                    break;
                }
                resetRecord(position);
                continue;
            }
            diagnostics.push_back(
                {CsvDiagnosticSeverity::Error, diag::UnexpectedCharacterAfterClosingQuote,
                 "Only a delimiter, record separator, or end of text may follow a closing quote.",
                 static_cast<int>(position), recordIndex, std::nullopt, std::nullopt});
            fieldBuilder.push_back(current);
            afterClosingQuote = false;
            fieldAtStart = false;
            recordHasData = true;
            position++;
            continue;
        }

        if (fieldAtStart && current == dialect.quote) {
            fieldIsQuoted = true;
            inQuotedField = true;
            fieldAtStart = false;
            recordHasData = true;
            position++;
            continue;
        }

        if (current == dialect.delimiter) {
            addCell(position);
            recordHasData = true;
            position++;
            resetField(position);
            continue;
        }

        if (isLineBreak(current)) {
            addCell(position);
            addRecord(position);
            position = consumeLineBreak(text, position, scanEnd);
            if (hasReachedRecordLimit()) {
                stoppedAtSampleLimit = true;
                break;
            }
            resetRecord(position);
            continue;
        }

        if (current == dialect.quote) {
            diagnostics.push_back({CsvDiagnosticSeverity::Error,
                                   diag::UnexpectedQuoteInUnquotedField,
                                   "A quote appeared inside an unquoted field.",
                                   static_cast<int>(position), recordIndex, std::nullopt,
                                   std::nullopt});
        }

        fieldBuilder.push_back(current);
        fieldAtStart = false;
        recordHasData = true;
        position++;
    }

    const bool reachedTextEnd = position >= text.size();
    const bool reachedCharacterLimit = !reachedTextEnd && position >= scanEnd;

    if (!stoppedAtSampleLimit && !reachedCharacterLimit) {
        if (inQuotedField) {
            diagnostics.push_back({CsvDiagnosticSeverity::Error, diag::UnterminatedQuotedField,
                                   "The final quoted field was not terminated before the end of "
                                   "text.",
                                   static_cast<int>(text.size()), recordIndex, std::nullopt,
                                   std::nullopt});
        }
        if (recordHasData || fieldStart < text.size() || afterClosingQuote) {
            addCell(text.size());
            addRecord(text.size());
        }
    }

    CsvParseResult result;
    result.dialect = dialect;
    result.expectedFieldCount = determineExpectedFieldCount(records);
    if (options.reportInconsistentFieldCounts && result.expectedFieldCount.has_value()) {
        for (const auto &record : records) {
            if (record.isBlank() || record.fieldCount() == *result.expectedFieldCount) continue;
            CsvDiagnostic d;
            d.severity = CsvDiagnosticSeverity::Warning;
            d.code = diag::InconsistentFieldCount;
            d.message = "Record has " + std::to_string(record.fieldCount()) +
                        " fields; expected " + std::to_string(*result.expectedFieldCount) +
                        " based on the sampled mode.";
            d.characterOffset = record.sourceSpan.start;
            d.recordIndex = record.index;
            d.actualFieldCount = record.fieldCount();
            d.expectedFieldCount = *result.expectedFieldCount;
            diagnostics.push_back(std::move(d));
        }
    }
    result.records = std::move(records);
    result.diagnostics = std::move(diagnostics);
    return result;
}

}  // namespace

CsvParseResult CsvParser::parse(const std::string &text, const CsvDialect &dialect,
                                const CsvParseOptions &options) {
    return parseCore(text, dialect, options, std::nullopt, std::nullopt);
}

CsvParseResult CsvParser::parseSample(const std::string &text, const CsvDialect &dialect,
                                      int maximumLogicalRecords, int maximumCharacters) {
    if (maximumLogicalRecords <= 0)
        throw CsvError("At least one logical record must be sampled.");
    if (maximumCharacters <= 0)
        throw CsvError("At least one character must be available for sampling.");
    CsvParseOptions options;
    options.removeLeadingBom = true;
    options.reportInconsistentFieldCounts = false;
    return parseCore(text, dialect, options, maximumLogicalRecords, maximumCharacters);
}

// ── Parse-result verification ───────────────────────────────────────────────

namespace {
bool diagnosticsEquivalent(const CsvDiagnostic &a, const CsvDiagnostic &b) {
    return a.severity == b.severity && a.code == b.code && a.message == b.message &&
           a.characterOffset == b.characterOffset && a.recordIndex == b.recordIndex;
}
}  // namespace

void ensureParseMatchesSnapshot(const std::string &snapshotText,
                                const CsvParseResult &parseResult) {
    const CsvParseResult reparsed = CsvParser::parse(snapshotText, parseResult.dialect);
    bool equal = parseResult.dialect == reparsed.dialect &&
                 parseResult.expectedFieldCount == reparsed.expectedFieldCount &&
                 parseResult.records.size() == reparsed.records.size() &&
                 parseResult.diagnostics.size() == reparsed.diagnostics.size();
    if (equal) {
        for (size_t r = 0; equal && r < parseResult.records.size(); r++) {
            const auto &e = parseResult.records[r];
            const auto &a = reparsed.records[r];
            equal = e.index == a.index && e.sourceSpan == a.sourceSpan &&
                    e.cells.size() == a.cells.size();
            for (size_t c = 0; equal && c < e.cells.size(); c++)
                equal = e.cells[c].value == a.cells[c].value &&
                        e.cells[c].sourceSpan == a.cells[c].sourceSpan &&
                        e.cells[c].isQuoted == a.cells[c].isQuoted;
        }
        for (size_t d = 0; equal && d < parseResult.diagnostics.size(); d++)
            equal = diagnosticsEquivalent(parseResult.diagnostics[d], reparsed.diagnostics[d]);
    }
    if (!equal)
        throw CsvError("The parser result does not match the active editor snapshot exactly.");
}

// ── CsvDialectDetector ──────────────────────────────────────────────────────

namespace {

int candidateOrder(char delimiter) {
    switch (delimiter) {
        case ',': return 0;
        case ';': return 1;
        case '\t': return 2;
        default: return 3;
    }
}

struct DelimiterStats {
    int delimiterCount = 0;
    int numericAdjacentCount = 0;
};

DelimiterStats countDelimitersOutsideQuotes(const std::string &text, char delimiter, char quote,
                                            size_t maximumExclusive) {
    DelimiterStats stats;
    bool inQuotes = false;
    const size_t scanEnd = std::min(text.size(), maximumExclusive);
    for (size_t index = 0; index < scanEnd; index++) {
        const char current = text[index];
        if (current == quote) {
            if (inQuotes && index + 1 < scanEnd && text[index + 1] == quote) {
                index++;
                continue;
            }
            inQuotes = !inQuotes;
            continue;
        }
        if (inQuotes || current != delimiter) continue;
        stats.delimiterCount++;
        if (delimiter == ',' && index > 0 && index + 1 < scanEnd &&
            isdigit(static_cast<unsigned char>(text[index - 1])) &&
            isdigit(static_cast<unsigned char>(text[index + 1])))
            stats.numericAdjacentCount++;
    }
    return stats;
}

int calculateScore(char delimiter, int sampledRecordCount, int modeFieldCount,
                   int consistentRecordCount, int multiFieldRecordCount, int delimiterCount,
                   int numericAdjacentDelimiterCount, int parseErrorCount) {
    if (sampledRecordCount == 0 || modeFieldCount <= 1 || multiFieldRecordCount == 0) return 0;
    const double consistencyRatio =
        static_cast<double>(consistentRecordCount) / sampledRecordCount;
    const int inconsistentRecordCount = sampledRecordCount - consistentRecordCount;

    // Math.Round(…, MidpointRounding.AwayFromZero) for a non-negative value.
    int score = 20;
    score += static_cast<int>(45 * consistencyRatio + 0.5);
    score += std::min(20, multiFieldRecordCount * 4);
    score += std::min(15, delimiterCount);
    score -= inconsistentRecordCount * 8;
    score -= parseErrorCount * 15;

    if (delimiter == ',' && delimiterCount > 0 &&
        numericAdjacentDelimiterCount * 4 >= delimiterCount * 3 && modeFieldCount <= 2)
        score -= 35;

    if (sampledRecordCount == 1)
        score = std::min(score, 45);
    else if (sampledRecordCount == 2)
        score = std::min(score, 70);

    return std::clamp(score, 0, 100);
}

CsvDelimiterCandidateScore scoreCandidate(const std::string &text, char delimiter,
                                          const CsvDialectDetectionOptions &options) {
    const CsvDialect dialect = CsvDialect::create(delimiter);
    const CsvParseResult parseResult = CsvParser::parseSample(
        text, dialect, options.maximumLogicalRecords, options.maximumSampleCharacters);

    int sampledRecordCount = 0;
    std::map<int, std::pair<int, int>> groups;  // fieldCount -> (count, minIndex)
    int multiFieldRecordCount = 0;
    for (const auto &record : parseResult.records) {
        if (record.isBlank()) continue;
        sampledRecordCount++;
        auto it = groups.find(record.fieldCount());
        if (it == groups.end())
            groups.emplace(record.fieldCount(), std::make_pair(1, record.index));
        else {
            it->second.first++;
            it->second.second = std::min(it->second.second, record.index);
        }
        if (record.fieldCount() > 1) multiFieldRecordCount++;
    }
    int modeFieldCount = 0;
    int consistentRecordCount = 0;
    if (sampledRecordCount > 0) {
        const std::pair<const int, std::pair<int, int>> *best = nullptr;
        for (const auto &entry : groups)
            if (best == nullptr || entry.second.first > best->second.first ||
                (entry.second.first == best->second.first &&
                 entry.second.second < best->second.second))
                best = &entry;
        modeFieldCount = best->first;
        consistentRecordCount = best->second.first;
    }

    const size_t sampledCharacterEnd =
        !parseResult.records.empty()
            ? static_cast<size_t>(parseResult.records.back().sourceSpan.end())
            : std::min(text.size(), static_cast<size_t>(options.maximumSampleCharacters));
    const DelimiterStats stats =
        countDelimitersOutsideQuotes(text, delimiter, dialect.quote, sampledCharacterEnd);
    int parseErrorCount = 0;
    for (const auto &d : parseResult.diagnostics)
        if (d.severity == CsvDiagnosticSeverity::Error) parseErrorCount++;

    CsvDelimiterCandidateScore candidate;
    candidate.delimiter = delimiter;
    candidate.score = calculateScore(delimiter, sampledRecordCount, modeFieldCount,
                                     consistentRecordCount, multiFieldRecordCount,
                                     stats.delimiterCount, stats.numericAdjacentCount,
                                     parseErrorCount);
    candidate.sampledRecordCount = sampledRecordCount;
    candidate.modeFieldCount = modeFieldCount;
    candidate.consistentRecordCount = consistentRecordCount;
    candidate.multiFieldRecordCount = multiFieldRecordCount;
    candidate.delimiterCount = stats.delimiterCount;
    candidate.numericAdjacentDelimiterCount = stats.numericAdjacentCount;
    candidate.parseErrorCount = parseErrorCount;
    return candidate;
}

CsvDelimiterConfidence determineConfidence(const CsvDelimiterCandidateScore &best, int scoreGap) {
    if (best.score >= 80 && scoreGap >= 15 && best.sampledRecordCount >= 3)
        return CsvDelimiterConfidence::High;
    if (best.score >= 60 && scoreGap >= 10 && best.sampledRecordCount >= 2)
        return CsvDelimiterConfidence::Medium;
    return CsvDelimiterConfidence::Low;
}

}  // namespace

CsvDialectDetectionResult CsvDialectDetector::detect(const std::string &text,
                                                     const CsvDialectDetectionOptions &options) {
    if (options.maximumLogicalRecords <= 0)
        throw CsvError("At least one logical record must be sampled.");
    if (options.maximumSampleCharacters <= 0)
        throw CsvError("At least one character must be available for sampling.");
    if (options.minimumSuggestionScore < 0 || options.minimumSuggestionScore > 100)
        throw CsvError("Minimum score must be between 0 and 100.");

    std::vector<CsvDelimiterCandidateScore> candidates;
    for (char delimiter : CsvDialect::supportedDelimiters())
        candidates.push_back(scoreCandidate(text, delimiter, options));
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const CsvDelimiterCandidateScore &a, const CsvDelimiterCandidateScore &b) {
                         if (a.score != b.score) return a.score > b.score;
                         return candidateOrder(a.delimiter) < candidateOrder(b.delimiter);
                     });

    CsvDialectDetectionResult result;
    const auto &best = candidates[0];
    const auto &second = candidates[1];
    const int scoreGap = best.score - second.score;

    if (best.score < options.minimumSuggestionScore) {
        result.diagnostics.push_back(
            {CsvDiagnosticSeverity::Warning, diag::NoReliableDelimiter,
             "No supported delimiter produced a sufficiently reliable multi-field structure.", 0,
             std::nullopt, std::nullopt, std::nullopt});
        result.confidence = CsvDelimiterConfidence::None;
        result.candidates = std::move(candidates);
        return result;
    }

    const CsvDelimiterConfidence confidence = determineConfidence(best, scoreGap);
    if (scoreGap < 10)
        result.diagnostics.push_back(
            {CsvDiagnosticSeverity::Warning, diag::AmbiguousDelimiter,
             "The two highest delimiter scores are close; a user override should remain "
             "available.",
             0, std::nullopt, std::nullopt, std::nullopt});
    if (confidence == CsvDelimiterConfidence::Low)
        result.diagnostics.push_back(
            {CsvDiagnosticSeverity::Warning, diag::LowDelimiterConfidence,
             "A delimiter suggestion is available, but the sampled structure is not strong "
             "enough for automatic trust.",
             0, std::nullopt, std::nullopt, std::nullopt});

    result.suggestedDialect = CsvDialect::create(best.delimiter);
    result.confidence = confidence;
    result.candidates = std::move(candidates);
    return result;
}

}  // namespace csv
