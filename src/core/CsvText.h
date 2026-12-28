// CsvText — lossless cell-text notation (CsvCellTextCodec) and natural
// multiline cell editing (CsvNaturalTextEdit). Lengths and limits are measured
// in UTF-16 code units for parity with the Windows build; strings are UTF-8.
#pragma once

#include <string>

namespace csv {

struct CsvCellTextMetrics {
    long utf16Length = 0;
    long spaces = 0;
    long tabs = 0;
    long crlf = 0;
    long lf = 0;
    long cr = 0;
};

class CsvCellTextCodec {
public:
    static constexpr long kMaximumValueLength = 1048576;             // UTF-16 units
    static constexpr long kMaximumEditorLength = kMaximumValueLength * 6;

    // Throws csv::CsvError when the value exceeds kMaximumValueLength.
    static std::string encode(const std::string &value);
    // Decodes the complete editor value or returns false with no partial value.
    // errorOffset is a zero-based UTF-16 offset, or -1 for a size violation.
    static bool tryDecode(const std::string &encoded, std::string &value, long &errorOffset);
    static CsvCellTextMetrics measure(const std::string &value);
};

class CsvNaturalTextEdit {
public:
    static std::string toDisplay(const std::string &value);
    static std::string preferredLineEnding(const std::string &value);
    static bool tryApply(const std::string &previous, const std::string &editedDisplay,
                         const std::string &newLineEnding, std::string &value);
};

}  // namespace csv
