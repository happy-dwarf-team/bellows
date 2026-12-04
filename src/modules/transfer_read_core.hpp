// transfer_read: the join step of the game's text-block read 0x170B150 without its copy.
//
// The game reads a long text value (a multiplayer save chunk's text) as a run of tokens of at most 510 characters and
// joins them one by one. Each step builds a new string from the joined text so far (up to its first NUL), appends the
// next token, frees the old string and keeps the new one: every step copies everything read so far, so a value of n
// characters costs about n * n / 1020 copied bytes. Take() replaces the first part of that step: it moves the joined
// text's storage into the new string and leaves the old one empty, so the game's append grows one buffer and its free
// of the old string frees nothing.
#pragma once

#include <cstddef>
#include <cstring>

namespace sb::transfer_read {

// A string as eu4.exe lays it out (MSVC): the text inline while the capacity is below 16, else a heap pointer at +0;
// the size at +0x10, the capacity at +0x18. The text is always followed by a NUL.
struct Text {
    union {
        char inline_[16];
        char* heap;
    };
    std::size_t size;
    std::size_t capacity;
};
static_assert(sizeof(Text) == 32);
constexpr std::size_t kInlineCapacity = 15;

inline char* Data(Text& text) noexcept { return text.capacity > kInlineCapacity ? text.heap : text.inline_; }

// Moves `joined`'s storage into `next` (whose bytes the game has not set yet) and leaves `joined` empty and inline.
// The game's step gives `next` the text of `joined` up to its first NUL. A token never holds a NUL (the reader copies
// each one up to its first NUL), so the two are the same; with `cut` Take() also ends `next` at its first NUL, as the
// game's copy would, and returns whether that shortened it.
inline bool Take(Text& joined, Text& next, bool cut) noexcept {
    std::memcpy(&next, &joined, sizeof(Text));
    joined.size = 0;
    joined.capacity = kInlineCapacity;
    joined.inline_[0] = '\0';
    if (!cut) return false;
    char* data = Data(next);
    const std::size_t length = std::strlen(data);
    if (length == next.size) return false;
    next.size = length;
    return true;
}

}  // namespace sb::transfer_read
