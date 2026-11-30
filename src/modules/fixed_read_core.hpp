#pragma once

// fixed_read: the game's reading of a script or save token as a fixed-point number (value x 1000), without the
// C runtime's sscanf.
//
// 0x170F620 (rcx = the token, its text at +4; rdx = a 32-bit out value; returns bool) reads the text with
// sscanf "%i" into a whole part and fails when nothing matched. Without a '.' anywhere in the text the value is
// whole * 1000 and trailing text is ignored. With one, it copies at most three characters after the first '.' over
// "000", skips that buffer's leading '0's and reads the rest with sscanf "%i" as the fraction; the fraction is
// negated for a negative whole part, the value is whole * 1000 + fraction (32-bit), and negated once more when the
// text starts with '-' and the whole part is 0 ("-0.5"). Every call costs two sscanf calls under the CRT's locale,
// and a save holds millions of such values.
//
// Parse answers only texts of the form -?D{1,6}(\.D*)? (D a decimal digit, the whole text) whose first digit is no
// '0' followed by another digit; everything else goes to the game. On that subset the two agree:
// - "%i" reads a leading 0 as octal and "0x" as hex: "010" (8) and "0x10" (16) stay with the game, while "0",
//   "0.5" and "-0.5" read the same in both bases;
// - the game drops the fraction buffer's leading zeros before "%i", so ".08" is 80 there too and never octal;
// - six digits keep whole * 1000 + 999 inside int32 (999,999,999): no wrap to copy;
// - a '-' with a whole part of 0 is negated as the game does it: "-0.5" is -500, "-0" is 0.
// A pure function of the text: no state, safe on every thread.

#include <cstddef>
#include <cstdint>

namespace sb::fixed_read {

inline constexpr std::size_t kTokenText = 4;  // the text's offset in the token
inline constexpr int kMaxWholeDigits = 6;

inline bool IsDigit(char c) noexcept { return c >= '0' && c <= '9'; }

// true: `text` is in the subset and `value` holds what the game reads; false: `value` is untouched.
inline bool Parse(const char* text, std::int32_t& value) noexcept {
    const char* p = text;
    const bool negative = *p == '-';
    if (negative) ++p;
    if (!IsDigit(*p)) return false;
    if (*p == '0' && IsDigit(p[1])) return false;  // octal for "%i"
    std::int32_t whole = 0;
    int digits = 0;
    for (; IsDigit(*p); ++p) {
        if (++digits > kMaxWholeDigits) return false;
        whole = whole * 10 + (*p - '0');
    }
    std::int32_t fraction = 0;
    if (*p == '.') {
        ++p;
        int read = 0;
        for (; IsDigit(*p); ++p, ++read) {
            if (read < 3) fraction = fraction * 10 + (*p - '0');  // the game copies three, later ones count for nothing
        }
        for (; read < 3; ++read) fraction *= 10;  // "000" under fewer digits
    }
    if (*p != '\0') return false;
    const std::int32_t magnitude = whole * 1000 + fraction;
    value = negative ? -magnitude : magnitude;
    return true;
}

}  // namespace sb::fixed_read
