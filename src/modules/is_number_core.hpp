// is_number, the part without the game: the answer of 0x6A8C90 for a text, without a regular expression.
//
// 0x6A8C90 (from export_to_variable's country and province values, 0x6A9230 and 0x6A9810) builds an std::regex of
// the pattern \-?[0-9]+(\.[0-9]*)? with the ECMAScript grammar and no other flag (no icase, no collate) on every call
// and answers regex_match over the text up to its first NUL. That is: an optional '-', one or more ASCII digits, then
// optionally a '.' and any number of ASCII digits, and nothing else. Every other character, a byte >= 0x80 included,
// is not in [0-9]. Match() answers that with one pass over the text.
//
// A text longer than kMaxLength characters is left to the game: its matcher has stack and complexity limits, and the
// tests compare the two answers only up to that length.
#pragma once

#include <cstddef>

namespace sb::is_number {

constexpr std::size_t kMaxLength = 128;

enum class Answer { No = 0, Yes = 1, Game = 2 };

inline bool Digit(char c) noexcept { return c >= '0' && c <= '9'; }

// The answer for the NUL-terminated text s, or Game when it is longer than kMaxLength.
inline Answer Match(const char* s) noexcept {
    std::size_t n = 0;
    while (s[n] != '\0') {
        if (++n > kMaxLength) return Answer::Game;
    }
    std::size_t i = 0;
    if (s[i] == '-') ++i;
    const std::size_t digits = i;
    while (Digit(s[i])) ++i;
    if (i == digits) return Answer::No;
    if (s[i] == '.') {
        ++i;
        while (Digit(s[i])) ++i;
    }
    return i == n ? Answer::Yes : Answer::No;
}

}  // namespace sb::is_number
