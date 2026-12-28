// CsvUtf8 — small UTF-8 / Unicode / hashing / exact-decimal helpers for the
// CsvVisualEditor core. The core works on std::string UTF-8; "character
// offsets" from the Windows build become byte offsets here (self-consistent,
// and exactly what Scintilla needs). Case-insensitive operations use simple
// invariant folding (ASCII fast path + CoreFoundation for the rest), matching
// the Windows build's OrdinalIgnoreCase for all practical CSV data.
#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace csv {

// ── UTF-8 primitives ────────────────────────────────────────────────────────
// Decodes the code point starting at byte `i`; advances `i`. Invalid bytes
// decode as U+FFFD and advance one byte (never loops).
uint32_t utf8Next(const std::string &s, size_t &i);
void utf8Append(std::string &out, uint32_t cp);
// Number of UTF-16 code units the UTF-8 string would occupy.
size_t utf16Length(const std::string &s);

// ── Unicode classification (invariant, matches .NET for the BMP sets used) ──
bool isUnicodeWhitespace(uint32_t cp);  // char.IsWhiteSpace
bool isControl(uint32_t cp);            // char.IsControl (C0 + C1)
bool isFormat(uint32_t cp);             // UnicodeCategory.Format (Cf)

// True when non-empty and every code point is whitespace (string.IsNullOrWhiteSpace
// on a non-empty string).
bool isWhitespaceOnly(const std::string &s);
// True when the string is empty or all-whitespace.
bool isNullOrWhitespace(const std::string &s);

// ── Invariant case operations ───────────────────────────────────────────────
std::string toLowerInvariant(const std::string &s);
std::string toUpperInvariant(const std::string &s);
std::string foldCase(const std::string &s);  // lowercase fold for CI compare

bool equalsCI(const std::string &a, const std::string &b);
bool containsCI(const std::string &haystack, const std::string &needle);
bool startsWithCI(const std::string &s, const std::string &prefix);
bool endsWithCI(const std::string &s, const std::string &suffix);
// Ordinal comparison of the folded strings (<0, 0, >0).
int compareCI(const std::string &a, const std::string &b);

bool containsOrdinal(const std::string &haystack, const std::string &needle);

// ── Hashing ─────────────────────────────────────────────────────────────────
std::string sha256HexLower(const std::string &utf8);

// ── Exact decimal (System.Decimal parity for compare-only use) ──────────────
// Canonical form: optional '-', integer digits without leading zeros ("0" when
// none), optional '.' + fraction digits without trailing zeros. Accepts exactly
// the values .NET decimal.TryParse round-trips losslessly (<= 96-bit
// coefficient, scale <= 28), per CsvNumericValue's canonical check.
class CsvDecimal {
public:
    static bool tryParse(const std::string &text, CsvDecimal &out);
    int compare(const CsvDecimal &other) const;
    bool operator==(const CsvDecimal &o) const { return compare(o) == 0; }
    std::string toString() const;

private:
    bool negative_ = false;
    std::string integer_ = "0";   // no leading zeros, "0" if empty
    std::string fraction_;        // no trailing zeros
};

}  // namespace csv
