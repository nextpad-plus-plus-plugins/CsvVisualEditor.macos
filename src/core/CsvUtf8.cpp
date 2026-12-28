#include "CsvUtf8.h"

#include <CommonCrypto/CommonDigest.h>
#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <cstring>

namespace csv {

uint32_t utf8Next(const std::string &s, size_t &i) {
    const auto *b = reinterpret_cast<const unsigned char *>(s.data());
    const size_t n = s.size();
    unsigned char c = b[i];
    if (c < 0x80) { i += 1; return c; }
    if ((c & 0xE0) == 0xC0 && i + 1 < n && (b[i + 1] & 0xC0) == 0x80) {
        uint32_t cp = ((c & 0x1Fu) << 6) | (b[i + 1] & 0x3Fu);
        i += 2;
        return cp >= 0x80 ? cp : 0xFFFD;
    }
    if ((c & 0xF0) == 0xE0 && i + 2 < n && (b[i + 1] & 0xC0) == 0x80 && (b[i + 2] & 0xC0) == 0x80) {
        uint32_t cp = ((c & 0x0Fu) << 12) | ((b[i + 1] & 0x3Fu) << 6) | (b[i + 2] & 0x3Fu);
        i += 3;
        return cp >= 0x800 && !(cp >= 0xD800 && cp <= 0xDFFF) ? cp : 0xFFFD;
    }
    if ((c & 0xF8) == 0xF0 && i + 3 < n && (b[i + 1] & 0xC0) == 0x80 && (b[i + 2] & 0xC0) == 0x80 &&
        (b[i + 3] & 0xC0) == 0x80) {
        uint32_t cp = ((c & 0x07u) << 18) | ((b[i + 1] & 0x3Fu) << 12) | ((b[i + 2] & 0x3Fu) << 6) |
                      (b[i + 3] & 0x3Fu);
        i += 4;
        return cp >= 0x10000 && cp <= 0x10FFFF ? cp : 0xFFFD;
    }
    i += 1;
    return 0xFFFD;
}

void utf8Append(std::string &out, uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

size_t utf16Length(const std::string &s) {
    size_t i = 0, units = 0;
    while (i < s.size()) units += utf8Next(s, i) >= 0x10000 ? 2 : 1;
    return units;
}

bool isUnicodeWhitespace(uint32_t cp) {
    switch (cp) {
        case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x20:
        case 0x85: case 0xA0: case 0x1680:
        case 0x2000: case 0x2001: case 0x2002: case 0x2003: case 0x2004:
        case 0x2005: case 0x2006: case 0x2007: case 0x2008: case 0x2009: case 0x200A:
        case 0x2028: case 0x2029: case 0x202F: case 0x205F: case 0x3000:
            return true;
        default:
            return false;
    }
}

bool isControl(uint32_t cp) { return cp < 0x20 || (cp >= 0x7F && cp <= 0x9F); }

bool isFormat(uint32_t cp) {
    // UnicodeCategory.Format (Cf), Unicode 15 — complete list.
    if (cp == 0xAD || cp == 0x61C || cp == 0x6DD || cp == 0x70F || cp == 0x890 || cp == 0x891 ||
        cp == 0x8E2 || cp == 0x180E || cp == 0xFEFF || cp == 0x110BD || cp == 0x110CD ||
        cp == 0xE0001)
        return true;
    if (cp >= 0x600 && cp <= 0x605) return true;
    if (cp >= 0x200B && cp <= 0x200F) return true;
    if (cp >= 0x202A && cp <= 0x202E) return true;
    if (cp >= 0x2060 && cp <= 0x2064) return true;
    if (cp >= 0x2066 && cp <= 0x206F) return true;
    if (cp >= 0xFFF9 && cp <= 0xFFFB) return true;
    if (cp >= 0x13430 && cp <= 0x1343F) return true;
    if (cp >= 0x1BCA0 && cp <= 0x1BCA3) return true;
    if (cp >= 0x1D173 && cp <= 0x1D17A) return true;
    if (cp >= 0xE0020 && cp <= 0xE007F) return true;
    return false;
}

bool isWhitespaceOnly(const std::string &s) {
    if (s.empty()) return false;
    size_t i = 0;
    while (i < s.size())
        if (!isUnicodeWhitespace(utf8Next(s, i))) return false;
    return true;
}

bool isNullOrWhitespace(const std::string &s) { return s.empty() || isWhitespaceOnly(s); }

namespace {

bool isAscii(const std::string &s) {
    for (unsigned char c : s)
        if (c >= 0x80) return false;
    return true;
}

std::string cfTransform(const std::string &s, bool upper) {
    CFStringRef immutable = CFStringCreateWithBytes(kCFAllocatorDefault,
                                                    reinterpret_cast<const UInt8 *>(s.data()),
                                                    static_cast<CFIndex>(s.size()),
                                                    kCFStringEncodingUTF8, false);
    if (immutable == nullptr) return s;  // invalid UTF-8: leave unchanged
    CFMutableStringRef m = CFStringCreateMutableCopy(kCFAllocatorDefault, 0, immutable);
    CFRelease(immutable);
    if (upper)
        CFStringUppercase(m, nullptr);
    else
        CFStringLowercase(m, nullptr);
    std::string out;
    const CFIndex length = CFStringGetLength(m);
    CFIndex maxBytes = 0;
    CFStringGetBytes(m, CFRangeMake(0, length), kCFStringEncodingUTF8, '?', false, nullptr, 0,
                     &maxBytes);
    out.resize(static_cast<size_t>(maxBytes));
    CFIndex used = 0;
    CFStringGetBytes(m, CFRangeMake(0, length), kCFStringEncodingUTF8, '?', false,
                     reinterpret_cast<UInt8 *>(out.data()), maxBytes, &used);
    out.resize(static_cast<size_t>(used));
    CFRelease(m);
    return out;
}

}  // namespace

std::string toLowerInvariant(const std::string &s) {
    if (isAscii(s)) {
        std::string out = s;
        std::transform(out.begin(), out.end(), out.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return out;
    }
    return cfTransform(s, false);
}

std::string toUpperInvariant(const std::string &s) {
    if (isAscii(s)) {
        std::string out = s;
        std::transform(out.begin(), out.end(), out.begin(),
                       [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        return out;
    }
    return cfTransform(s, true);
}

std::string foldCase(const std::string &s) { return toLowerInvariant(s); }

bool equalsCI(const std::string &a, const std::string &b) { return foldCase(a) == foldCase(b); }

bool containsCI(const std::string &haystack, const std::string &needle) {
    if (needle.empty()) return true;
    return foldCase(haystack).find(foldCase(needle)) != std::string::npos;
}

bool startsWithCI(const std::string &s, const std::string &prefix) {
    const std::string a = foldCase(s), b = foldCase(prefix);
    return a.size() >= b.size() && a.compare(0, b.size(), b) == 0;
}

bool endsWithCI(const std::string &s, const std::string &suffix) {
    const std::string a = foldCase(s), b = foldCase(suffix);
    return a.size() >= b.size() && a.compare(a.size() - b.size(), b.size(), b) == 0;
}

int compareCI(const std::string &a, const std::string &b) {
    return foldCase(a).compare(foldCase(b));
}

bool containsOrdinal(const std::string &haystack, const std::string &needle) {
    if (needle.empty()) return true;
    return haystack.find(needle) != std::string::npos;
}

std::string sha256HexLower(const std::string &utf8) {
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(utf8.data(), static_cast<CC_LONG>(utf8.size()), digest);
    static const char *hex = "0123456789abcdef";
    std::string out;
    out.reserve(CC_SHA256_DIGEST_LENGTH * 2);
    for (unsigned char b : digest) {
        out.push_back(hex[b >> 4]);
        out.push_back(hex[b & 0xF]);
    }
    return out;
}

// ── CsvDecimal ──────────────────────────────────────────────────────────────

namespace {
// Max .NET decimal coefficient: 2^96 - 1.
const char *kMaxCoefficient = "79228162514264337593543950335";  // 29 digits

bool coefficientFits(const std::string &digits) {
    std::string stripped = digits;
    const size_t firstNonZero = stripped.find_first_not_of('0');
    stripped = firstNonZero == std::string::npos ? "" : stripped.substr(firstNonZero);
    if (stripped.size() < 29) return true;
    if (stripped.size() > 29) return false;
    return stripped.compare(kMaxCoefficient) <= 0;
}
}  // namespace

bool CsvDecimal::tryParse(const std::string &text, CsvDecimal &out) {
    // Trim (ASCII + Unicode whitespace, as string.Trim does).
    size_t begin = 0, end = text.size();
    {
        // Walk code points from the front.
        size_t i = 0;
        while (i < text.size()) {
            size_t next = i;
            if (!isUnicodeWhitespace(utf8Next(text, next))) break;
            i = next;
        }
        begin = i;
        // From the back: re-scan (strings are short).
        size_t lastEnd = text.size();
        while (lastEnd > begin) {
            // Find start of the previous code point.
            size_t p = lastEnd - 1;
            while (p > begin && (static_cast<unsigned char>(text[p]) & 0xC0) == 0x80) p--;
            size_t next = p;
            if (!isUnicodeWhitespace(utf8Next(text, next))) break;
            lastEnd = p;
        }
        end = lastEnd;
    }
    if (begin >= end) return false;
    std::string s = text.substr(begin, end - begin);

    bool negative = false;
    size_t pos = 0;
    if (s[0] == '-' || s[0] == '+') {
        negative = s[0] == '-';
        pos = 1;
    }
    if (pos >= s.size()) return false;

    long dot = -1;
    int digits = 0;
    for (size_t i = pos; i < s.size(); i++) {
        const char c = s[i];
        if (c >= '0' && c <= '9') {
            digits++;
            continue;
        }
        if (c == '.' && dot < 0) {
            dot = static_cast<long>(i);
            continue;
        }
        return false;
    }
    if (digits == 0) return false;

    std::string integer = dot < 0 ? s.substr(pos) : s.substr(pos, static_cast<size_t>(dot) - pos);
    std::string fraction = dot < 0 ? "" : s.substr(static_cast<size_t>(dot) + 1);
    // Strip leading zeros of integer, trailing zeros of fraction.
    {
        const size_t nz = integer.find_first_not_of('0');
        integer = nz == std::string::npos ? "" : integer.substr(nz);
        const size_t lz = fraction.find_last_not_of('0');
        fraction = lz == std::string::npos ? "" : fraction.substr(0, lz + 1);
    }
    if (integer.size() > 29 || fraction.size() > 28) return false;
    if (integer.empty() && fraction.empty()) negative = false;
    // Exact representability in System.Decimal: coefficient fits 96 bits.
    if (!coefficientFits(integer + fraction)) return false;

    out.negative_ = negative && !(integer.empty() && fraction.empty());
    out.integer_ = integer.empty() ? "0" : integer;
    out.fraction_ = fraction;
    return true;
}

int CsvDecimal::compare(const CsvDecimal &other) const {
    const bool zeroA = integer_ == "0" && fraction_.empty();
    const bool zeroB = other.integer_ == "0" && other.fraction_.empty();
    if (zeroA && zeroB) return 0;
    const bool negA = negative_ && !zeroA, negB = other.negative_ && !zeroB;
    if (negA != negB) return negA ? -1 : 1;
    // Compare magnitudes.
    int magnitude;
    if (integer_.size() != other.integer_.size()) {
        magnitude = integer_.size() < other.integer_.size() ? -1 : 1;
    } else if (int c = integer_.compare(other.integer_); c != 0) {
        magnitude = c < 0 ? -1 : 1;
    } else {
        // Fractions: lexicographic with implicit zero padding.
        const size_t n = std::max(fraction_.size(), other.fraction_.size());
        magnitude = 0;
        for (size_t i = 0; i < n; i++) {
            const char a = i < fraction_.size() ? fraction_[i] : '0';
            const char b = i < other.fraction_.size() ? other.fraction_[i] : '0';
            if (a != b) {
                magnitude = a < b ? -1 : 1;
                break;
            }
        }
    }
    return negA ? -magnitude : magnitude;
}

std::string CsvDecimal::toString() const {
    std::string out;
    if (negative_ && !(integer_ == "0" && fraction_.empty())) out.push_back('-');
    out += integer_;
    if (!fraction_.empty()) {
        out.push_back('.');
        out += fraction_;
    }
    return out;
}

}  // namespace csv
