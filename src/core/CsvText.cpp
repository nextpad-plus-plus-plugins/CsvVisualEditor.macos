#include "CsvText.h"

#include <cstdio>

#include "CsvCore.h"
#include "CsvUtf8.h"

namespace csv {

namespace {

bool needsUnicodeEscape(uint32_t cp) {
    // Mirrors the Windows codec: escape the middle dot itself, whitespace,
    // controls, formatting characters and (there) surrogate units.
    return cp == 0xB7 || isUnicodeWhitespace(cp) || isControl(cp) || isFormat(cp);
}

void appendEscape(std::string &out, uint32_t unit) {
    char buf[8];
    snprintf(buf, sizeof(buf), "\\u%04X", unit);
    out += buf;
}

}  // namespace

std::string CsvCellTextCodec::encode(const std::string &value) {
    if (static_cast<long>(utf16Length(value)) > kMaximumValueLength)
        throw CsvError("The cell value exceeds the editable size limit.");
    std::string result;
    result.reserve(value.size());
    size_t i = 0;
    while (i < value.size()) {
        const uint32_t cp = utf8Next(value, i);
        switch (cp) {
            case ' ': utf8Append(result, 0xB7); break;   // middle dot marker
            case '\\': result += "\\\\"; break;
            case '\t': result += "\\t"; break;
            case '\r': result += "\\r"; break;
            case '\n': result += "\\n"; break;
            default:
                if (needsUnicodeEscape(cp)) {
                    if (cp >= 0x10000) {
                        // Same notation as the UTF-16 build: a surrogate pair.
                        const uint32_t v = cp - 0x10000;
                        appendEscape(result, 0xD800 + (v >> 10));
                        appendEscape(result, 0xDC00 + (v & 0x3FF));
                    } else {
                        appendEscape(result, cp);
                    }
                } else {
                    utf8Append(result, cp);
                }
                break;
        }
    }
    return result;
}

bool CsvCellTextCodec::tryDecode(const std::string &encoded, std::string &value,
                                 long &errorOffset) {
    value.clear();
    errorOffset = -1;
    if (static_cast<long>(utf16Length(encoded)) > kMaximumEditorLength) return false;

    std::string result;
    long produced = 0;  // UTF-16 units produced
    long position = 0;  // UTF-16 offset in the encoded text
    size_t i = 0;
    auto fail = [&](long at) {
        errorOffset = at;
        value.clear();
        return false;
    };
    auto readHex4 = [&](uint32_t &outUnit) -> bool {
        // Exactly four hex digits follow; they are ASCII, so bytes == units here.
        if (i + 4 > encoded.size()) return false;
        uint32_t unit = 0;
        for (int k = 0; k < 4; k++) {
            const char c = encoded[i + static_cast<size_t>(k)];
            unit <<= 4;
            if (c >= '0' && c <= '9')
                unit |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f')
                unit |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                unit |= static_cast<uint32_t>(c - 'A' + 10);
            else
                return false;
        }
        i += 4;
        position += 4;
        outUnit = unit;
        return true;
    };

    while (i < encoded.size()) {
        const long start = position;
        uint32_t cp = utf8Next(encoded, i);
        position += cp >= 0x10000 ? 2 : 1;
        if (cp == 0xB7) {
            cp = ' ';
        } else if (cp == '\\') {
            if (i >= encoded.size()) return fail(start);
            uint32_t next = utf8Next(encoded, i);
            position += next >= 0x10000 ? 2 : 1;
            switch (next) {
                case '\\': cp = '\\'; break;
                case 't': cp = '\t'; break;
                case 'r': cp = '\r'; break;
                case 'n': cp = '\n'; break;
                case 'u': {
                    uint32_t unit = 0;
                    if (!readHex4(unit)) return fail(start);
                    if (unit >= 0xD800 && unit <= 0xDBFF) {
                        // A high surrogate must pair with an immediately
                        // following \uDC00..\uDFFF escape (UTF-8 cannot hold a
                        // lone surrogate — documented divergence: rejected).
                        const long pairStart = position;
                        if (i + 1 < encoded.size() && encoded[i] == '\\' && encoded[i + 1] == 'u') {
                            i += 2;
                            position += 2;
                            uint32_t low = 0;
                            if (!readHex4(low) || low < 0xDC00 || low > 0xDFFF) return fail(start);
                            cp = 0x10000 + ((unit - 0xD800) << 10) + (low - 0xDC00);
                        } else {
                            (void)pairStart;
                            return fail(start);
                        }
                    } else if (unit >= 0xDC00 && unit <= 0xDFFF) {
                        return fail(start);  // lone low surrogate
                    } else {
                        cp = unit;
                    }
                    break;
                }
                default:
                    return fail(start);
            }
        }
        produced += cp >= 0x10000 ? 2 : 1;
        if (produced > kMaximumValueLength) {
            value.clear();
            errorOffset = -1;
            return false;
        }
        utf8Append(result, cp);
    }
    value = std::move(result);
    errorOffset = -1;
    return true;
}

CsvCellTextMetrics CsvCellTextCodec::measure(const std::string &value) {
    CsvCellTextMetrics metrics;
    size_t i = 0;
    while (i < value.size()) {
        const uint32_t cp = utf8Next(value, i);
        metrics.utf16Length += cp >= 0x10000 ? 2 : 1;
        switch (cp) {
            case ' ': metrics.spaces++; break;
            case '\t': metrics.tabs++; break;
            case '\r':
                if (i < value.size() && value[i] == '\n') {
                    metrics.crlf++;
                    metrics.utf16Length++;  // the LF consumed below
                    i++;
                } else {
                    metrics.cr++;
                }
                break;
            case '\n': metrics.lf++; break;
            default: break;
        }
    }
    return metrics;
}

// ── CsvNaturalTextEdit ──────────────────────────────────────────────────────

namespace {

std::string replaceAll(std::string s, const std::string &from, const std::string &to) {
    if (from.empty()) return s;
    std::string out;
    out.reserve(s.size());
    size_t pos = 0;
    while (true) {
        const size_t found = s.find(from, pos);
        if (found == std::string::npos) {
            out.append(s, pos, s.size() - pos);
            return out;
        }
        out.append(s, pos, found - pos);
        out += to;
        pos = found + from.size();
    }
}

std::string normalizeNewlines(const std::string &value) {
    std::string out = replaceAll(value, "\r\n", "\n");
    for (char &c : out)
        if (c == '\r') c = '\n';
    return out;
}

// Maps a normalized offset back to the raw string offset (byte-wise; CR/LF are
// ASCII so byte offsets are exact).
size_t rawOffset(const std::string &raw, size_t normalizedOffset) {
    size_t rawIndex = 0;
    for (size_t count = 0; count < normalizedOffset; count++, rawIndex++)
        if (raw[rawIndex] == '\r' && rawIndex + 1 < raw.size() && raw[rawIndex + 1] == '\n')
            rawIndex++;
    return rawIndex;
}

}  // namespace

std::string CsvNaturalTextEdit::toDisplay(const std::string &value) {
    return replaceAll(normalizeNewlines(value), "\n", "\r\n");
}

std::string CsvNaturalTextEdit::preferredLineEnding(const std::string &value) {
    for (size_t i = 0; i < value.size(); i++) {
        if (value[i] == '\n') return "\n";
        if (value[i] == '\r')
            return i + 1 < value.size() && value[i + 1] == '\n' ? "\r\n" : "\r";
    }
    return "\r\n";
}

bool CsvNaturalTextEdit::tryApply(const std::string &previous, const std::string &editedDisplay,
                                  const std::string &newLineEnding, std::string &value) {
    if (newLineEnding != "\r\n" && newLineEnding != "\n" && newLineEnding != "\r")
        throw CsvError("The record separator must be CRLF, LF, or CR.");
    value.clear();
    if (static_cast<long>(utf16Length(previous)) > CsvCellTextCodec::kMaximumValueLength ||
        static_cast<long>(utf16Length(editedDisplay)) > 2 * CsvCellTextCodec::kMaximumValueLength)
        return false;

    const std::string before = normalizeNewlines(previous);
    const std::string after = normalizeNewlines(editedDisplay);
    if (before == after) {
        value = previous;
        return true;
    }
    size_t prefix = 0;
    while (prefix < before.size() && prefix < after.size() && before[prefix] == after[prefix])
        prefix++;
    size_t suffix = 0;
    while (suffix < before.size() - prefix && suffix < after.size() - prefix &&
           before[before.size() - 1 - suffix] == after[after.size() - 1 - suffix])
        suffix++;

    const size_t start = rawOffset(previous, prefix);
    const size_t end = rawOffset(previous, before.size() - suffix);
    const size_t insertedStart = rawOffset(editedDisplay, prefix);
    const size_t insertedEnd = rawOffset(editedDisplay, after.size() - suffix);
    std::string replacement = editedDisplay.substr(insertedStart, insertedEnd - insertedStart);
    // Explicit LF/CR input (for example a paste) is already exact data. Only
    // ordinary CRLF input from the native editor adopts the preferred convention.
    const std::string withoutPairs = replaceAll(replacement, "\r\n", "");
    if (withoutPairs.find('\r') == std::string::npos &&
        withoutPairs.find('\n') == std::string::npos)
        replacement = replaceAll(replacement, "\r\n", newLineEnding);

    std::string combined = previous.substr(0, start);
    combined += replacement;
    combined += previous.substr(end);
    if (static_cast<long>(utf16Length(combined)) > CsvCellTextCodec::kMaximumValueLength)
        return false;
    value = std::move(combined);
    return true;
}

}  // namespace csv
