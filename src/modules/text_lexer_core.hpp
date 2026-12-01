// The script tokenizer 0x170E700 for a lexer that reads the game's memory stream (vtable 0x1DC0358),
// with the stream's buffer read directly instead of two virtual calls per byte. Everything here is a
// function of the lexer's bytes and the stream's reading state, so the module can run it on copies
// (its check) and the tests against a transcription of the game's code (tests/test_text_lexer.cpp).
//
// The game's code, as plugin/symbols.toml verifies it (Steam and GOG alike):
// - the stream's "get" (slot +0x08): a '\n' read last adds a line first; a character put back is
//   returned again; past the end it gives 0xFF and still moves on; "valid" (slot +0x58) is
//   position <= size. The module runs this only on a stream whose base (+0x48), split (+0x50) and
//   closed flag (+0x54) are 0, where "get" reads the buffer's vector at +0x38 at the position.
// - the tokenizer skips bytes the game's wide space test (0x1A5B23C, the byte sign-extended) calls
//   space; a stream no longer valid on 0xFF is the end (0). The first byte picks the token:
//   = { } ( ) , > < (types 1, 3, 4, 5, 6, 8, 0x1D3, 0x1D4), " a quoted string (type 2, then the
//   quoted-string reader 0x170DF00), ! # ; a comment to the end of the line (type 9) after which
//   the tokenizer calls itself through the lexer's vtable, anything else a word.
// - a word ends at a space or at one of !"#(),;<=>{} (which is put back on the stream); it keeps at
//   most 511 bytes. A word that starts with a digit or '-' is a number (0xC) without a lookup;
//   otherwise the keyword lookup answers its type, or the word is a number when every byte is a
//   digit, '-' or '.' (0xC), and else a plain word (0xF). A word ended by the stream's end returns 0.
// - the quoted-string reader notes the position, reads up to the closing quote (escapes \" and \\),
//   goes back and copies the text: for a string without a backslash that closes before the end and
//   is shorter than 511 bytes, that is the bytes between the quotes, type 0xF, quoted flag 1, the
//   stream after the closing quote. Anything else goes to the reader itself (its escapes and logs).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sb::text_lexer {

// The lexer: its stream, the token put back (+0x10 the value it returns, +0x21C the flag), the token.
inline constexpr std::size_t kLexStream = 0x08;
inline constexpr std::size_t kLexSaved = 0x10;
inline constexpr std::size_t kLexType = 0x14;
inline constexpr std::size_t kLexText = 0x18;
inline constexpr std::size_t kLexQuoted = 0x218;
inline constexpr std::size_t kLexUnget = 0x21C;
inline constexpr std::size_t kLexBytes = 0x220;  // what the tokenizer reads or writes ends before this
inline constexpr int kTextMax = 0x200;

// The memory stream.
inline constexpr std::size_t kStLine = 0x08;
inline constexpr std::size_t kStLast = 0x0C;
inline constexpr std::size_t kStPutBack = 0x0D;
inline constexpr std::size_t kStBuffer = 0x38;  // a vector: begin, end
inline constexpr std::size_t kStBase = 0x48;
inline constexpr std::size_t kStPos = 0x4C;
inline constexpr std::size_t kStSplit = 0x50;
inline constexpr std::size_t kStClosed = 0x54;
inline constexpr std::size_t kStBytes = 0x58;  // what the stream's slots used here read or write

// The tokens' types.
inline constexpr int kTypeNumber = 0xC;
inline constexpr int kTypeWord = 0xF;
inline constexpr int kTypeQuoted = 2;
inline constexpr int kTypeComment = 9;

// The stream's reading state: copied from the object, used, written back.
struct Stream {
    const std::uint8_t* data = nullptr;
    std::int32_t size = 0;
    std::int32_t pos = 0;
    std::int32_t line = 0;
    std::uint8_t last = 0;
    std::uint8_t putBack = 0;

    bool operator==(const Stream&) const = default;
};

template <class T> T Field(const void* object, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, static_cast<const std::uint8_t*>(object) + offset, sizeof(T));
    return value;
}
template <class T> void SetField(void* object, std::size_t offset, T value) noexcept {
    std::memcpy(static_cast<std::uint8_t*>(object) + offset, &value, sizeof(T));
}

// False when the stream is not one this file models (then the game's code runs).
inline bool LoadStream(const void* stream, Stream& s) noexcept {
    if (Field<std::int32_t>(stream, kStBase) != 0 || Field<std::int32_t>(stream, kStSplit) != 0 ||
        Field<std::uint8_t>(stream, kStClosed) != 0) {
        return false;
    }
    const auto* vector = Field<const std::uint8_t* const*>(stream, kStBuffer);
    s.data = nullptr;
    s.size = 0;
    if (vector != nullptr) {
        s.data = vector[0];
        // The game's size: the low 32 bits of end minus begin.
        s.size = static_cast<std::int32_t>(static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(vector[1])) -
                                           static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(vector[0])));
    }
    s.pos = Field<std::int32_t>(stream, kStPos);
    s.line = Field<std::int32_t>(stream, kStLine);
    s.last = Field<std::uint8_t>(stream, kStLast);
    s.putBack = Field<std::uint8_t>(stream, kStPutBack);
    // A negative position reads another buffer; a size that does not fit is not a script.
    return s.size >= 0 && s.pos >= 0 && (s.data != nullptr || s.size == 0);
}

inline void StoreStream(void* stream, const Stream& s) noexcept {
    SetField(stream, kStPos, s.pos);
    SetField(stream, kStLine, s.line);
    SetField(stream, kStLast, s.last);
    SetField(stream, kStPutBack, s.putBack);
}

// Slot +0x08 and +0x58.
inline std::uint8_t Get(Stream& s) noexcept {
    if (s.last == '\n') ++s.line;
    if (s.putBack != 0) {
        s.putBack = 0;
        return s.last;
    }
    if (s.pos >= s.size) {
        ++s.pos;
        s.last = 0xFF;
        return 0xFF;
    }
    const std::uint8_t c = s.data[s.pos];
    ++s.pos;
    s.last = c;
    return c;
}
inline bool Valid(const Stream& s) noexcept { return s.pos <= s.size; }

// Byte classes: kSpace from the game's test, the rest from the tokenizer's tables.
inline constexpr std::uint8_t kSpace = 1;
inline constexpr std::uint8_t kStop = 2;  // ends a word and is put back

inline constexpr bool IsStop(std::uint8_t c) noexcept {
    switch (c) {
    case '!': case '"': case '#': case '(': case ')': case ',': case ';':
    case '<': case '=': case '>': case '{': case '}':
        return true;
    default:
        return false;
    }
}

// space(c) is the game's test for the sign-extended byte.
template <class SpaceTest> void BuildClasses(std::uint8_t (&classes)[256], SpaceTest space) {
    for (int b = 0; b < 256; ++b) {
        std::uint8_t k = 0;
        if (space(static_cast<int>(static_cast<std::int8_t>(b))) != 0) k |= kSpace;
        if (IsStop(static_cast<std::uint8_t>(b))) k |= kStop;
        classes[b] = k;
    }
}

enum class Outcome {
    Token,    // done: return `value`
    Comment,  // the comment is skipped; the tokenizer now calls itself through the vtable
    Quoted,   // type 2 written; the quoted-string reader comes next (the stream after the quote)
};

struct Result {
    Outcome outcome = Outcome::Token;
    int value = 0;
};

// A plain quoted string at the stream's position: true with the length up to the closing quote.
inline bool PlainQuoted(const Stream& s, std::int32_t& length) noexcept {
    if (s.putBack != 0) return false;
    for (std::int32_t i = s.pos; i < s.size && i - s.pos < kTextMax - 1; ++i) {
        const std::uint8_t c = s.data[i];
        if (c == '"') {
            length = i - s.pos;
            return true;
        }
        if (c == '\\') return false;
    }
    return false;
}

// What the quoted-string reader will do from here: true when it closes the string before the end and
// keeps it under its limit, so it logs nothing (the module's check runs the reader on copies only then).
inline bool QuotedCloses(const Stream& start) noexcept {
    Stream s = start;
    std::int32_t count = 0, escapes = 0;
    std::uint8_t previous = 0;
    std::uint8_t c = Get(s);
    while (Valid(s)) {
        if (previous == '\\' && (c == '"' || c == '\\')) {
            ++escapes;
            previous = 0;
        } else if (c == '"') {
            return count - escapes < kTextMax - 1;
        } else {
            previous = c;
        }
        ++count;
        c = Get(s);
    }
    return false;
}

// One token of the tokenizer, after its first branch (a token put back) and with the lexer's stream
// in `s`. `classes` from BuildClasses; lookup(text) is the keyword lookup, a pointer to the type or
// null.
template <class Lookup>
Result Lex(std::uint8_t* lexer, Stream& s, const std::uint8_t (&classes)[256], Lookup&& lookup) {
    char* const text = reinterpret_cast<char*>(lexer + kLexText);
    std::uint8_t& quoted = lexer[kLexQuoted];
    const auto setType = [&](int type) { SetField(lexer, kLexType, type); };

    std::uint8_t c = Get(s);
    while (Valid(s) && (classes[c] & kSpace) != 0) c = Get(s);
    if (!Valid(s) && c == 0xFF) return {Outcome::Token, 0};
    text[0] = static_cast<char>(c);
    text[1] = 0;
    const auto single = [&](int type) {
        setType(type);
        quoted = 0;
        return Result{Outcome::Token, 1};
    };
    switch (c) {
    case '=': return single(1);
    case '{': return single(3);
    case '}': return single(4);
    case '(': return single(5);
    case ')': return single(6);
    case ',': return single(8);
    case '>': return single(0x1D3);
    case '<': return single(0x1D4);
    case '"': {
        setType(kTypeQuoted);
        quoted = 0;
        std::int32_t length = 0;
        if (!PlainQuoted(s, length)) return {Outcome::Quoted, 1};
        // The reader's reads up to the closing quote: a line for each '\n' (the one before the quote is
        // counted when the quote is read), then back, the copy, and the position after the quote.
        for (std::int32_t i = 0; i < length; ++i) {
            if (s.data[s.pos + i] == '\n') ++s.line;
        }
        std::memcpy(text, s.data + s.pos, static_cast<std::size_t>(length));
        text[length] = 0;
        s.pos += length + 1;
        s.last = '"';
        setType(kTypeWord);
        quoted = 1;
        return {Outcome::Token, 1};
    }
    case '!':
    case '#':
    case ';': {
        setType(kTypeComment);
        quoted = 0;
        // Get until a '\n' or the end. No put-back is left (the first byte took it), and no '\n' is
        // read before the last one, so no line is added on the way.
        const void* found = s.pos < s.size ? std::memchr(s.data + s.pos, '\n', static_cast<std::size_t>(s.size - s.pos))
                                           : nullptr;
        if (found != nullptr) {
            s.pos = static_cast<std::int32_t>(static_cast<const std::uint8_t*>(found) - s.data) + 1;
            s.last = '\n';
        } else {
            if (s.pos < s.size) s.pos = s.size;
            s.pos += 1;  // the read past the end
            s.last = 0xFF;
        }
        return {Outcome::Comment, 0};
    }
    default:
        break;
    }

    // A word.
    setType(0);
    quoted = 0;
    int n = 1;
    std::uint8_t d = Get(s);
    if (Valid(s)) {
        int i = 1;
        while ((classes[d] & (kSpace | kStop)) == 0) {
            if (i < kTextMax) {
                ++n;
                text[i] = static_cast<char>(d);
                ++i;
            }
            d = Get(s);
            if (!Valid(s)) break;
        }
    }
    if ((classes[d] & kStop) != 0) {
        s.putBack = 1;
        if (s.last == '\n') --s.line;
    }
    if (n < kTextMax) {
        text[n] = 0;
    } else {
        text[kTextMax - 1] = 0;
    }
    int type = kTypeNumber;
    const auto first = static_cast<std::uint8_t>(text[0]);
    if (static_cast<std::uint8_t>(first - '0') > 9 && first != '-') {
        if (const int* value = lookup(text)) {
            type = *value;
        } else {
            for (const char* p = text; *p != 0; ++p) {
                const auto ch = static_cast<std::uint8_t>(*p);
                if (static_cast<std::uint8_t>(ch - '0') > 9 && static_cast<std::uint8_t>(ch - '-') > 1) {
                    type = kTypeWord;
                    break;
                }
            }
        }
    }
    setType(type);
    return {Outcome::Token, d == 0xFF ? 0 : 1};
}

}  // namespace sb::text_lexer
