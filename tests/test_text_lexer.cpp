// text_lexer's tokenizer (text_lexer_core.hpp) against a transcription of the game's code: the memory
// stream's slots (get 0x171EE10, valid 0x153D4B0, tell 0x153D4A0, seek 0x171EFB0, read 0x171EED0), the
// tokenizer 0x170E700 with its branch tables, and the quoted-string reader 0x170DF00, written from the
// disassembly instruction by instruction rather than from the module's code. Both read the same bytes
// from the same state; after each token the return value, the lexer's bytes +0x10..+0x220 and the
// stream's position, line, last byte and put-back must be equal.
#include "../src/modules/text_lexer_core.hpp"

#include <cassert>
#include <cstdio>
#include <cwctype>
#include <random>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace tl = sb::text_lexer;
using namespace std::literals;

namespace {

// The CRT's wide space test, as the game's 0x1A5B23C calls it: the sign-extended byte as a wide char.
int GameSpace(int c) { return iswctype(static_cast<wint_t>(static_cast<unsigned short>(c)), _SPACE); }

struct File {
    std::vector<std::uint8_t> data;
    std::int32_t pos = 0, line = 1;
    std::uint8_t last = 0, putBack = 0;

    std::int32_t Size() const { return static_cast<std::int32_t>(data.size()); }
    std::uint8_t Get() {
        const std::uint8_t al = last;
        if (al == 0x0A) ++line;
        if (putBack != 0) {
            putBack = 0;
            return al;
        }
        if (pos >= Size()) {
            ++pos;
            last = 0xFF;
            return 0xFF;
        }
        const std::uint8_t c = data[pos];
        ++pos;
        last = c;
        return c;
    }
    bool Valid() const { return pos <= Size(); }
    std::int32_t Tell() const { return pos; }
    bool Seek(std::int32_t p) {
        if (p > Size() || p < 0) return false;
        pos = p;
        return true;
    }
    bool Read(char* out, std::int32_t n) {
        if (pos + n > Size()) return false;
        if (n > 0) std::memcpy(out, data.data() + pos, static_cast<std::size_t>(n));
        pos += n;
        return true;
    }
    tl::Stream State() const {
        tl::Stream s;
        s.data = data.data();
        s.size = Size();
        s.pos = pos;
        s.line = line;
        s.last = last;
        s.putBack = putBack;
        return s;
    }
    void Set(const tl::Stream& s) {
        pos = s.pos;
        line = s.line;
        last = s.last;
        putBack = s.putBack;
    }
};

struct Lexer {
    alignas(8) std::uint8_t bytes[tl::kLexBytes] = {};
    char* Text() { return reinterpret_cast<char*>(bytes + tl::kLexText); }
    int Type() const { return tl::Field<int>(bytes, tl::kLexType); }
    void SetType(int t) { tl::SetField(bytes, tl::kLexType, t); }
};

std::unordered_map<std::string, int> g_keywords;
int g_readerLogs = 0;

const int* Keyword(const char* key) {
    std::string lower(key);
    for (char& c : lower) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c | 0x20);
    }
    const auto it = g_keywords.find(lower);
    return it == g_keywords.end() ? nullptr : &it->second;
}

// 0x170DF00, its token argument at lexer + 0x14.
bool GameReadQuoted(File& f, std::uint8_t* token) {
    char* const text = reinterpret_cast<char*>(token + 4);
    const std::int32_t pos0 = f.Tell();
    std::uint8_t prev = 0;
    std::int32_t count = 0, lastEscape = 0;
    std::vector<std::int32_t> escapes;
    std::uint8_t c = f.Get();
    if (f.Valid()) {
        for (;;) {
            if (prev == 0x5C) {
                if (c == 0x22 || c == prev) {
                    escapes.push_back(count - lastEscape - 1);
                    lastEscape = count;
                    prev = 0;
                } else {
                    prev = c;
                }
            } else {
                if (c == 0x22) break;
                prev = c;
            }
            ++count;
            c = f.Get();
            if (!f.Valid()) break;
        }
    }
    if (!f.Valid()) {
        ++g_readerLogs;  // "Quoted string doesn't close"
        text[0] = 0;
        return false;
    }
    const std::int32_t pos1 = f.Tell();
    f.Seek(pos0);
    const std::int32_t length = count - static_cast<std::int32_t>(escapes.size());
    bool ok = true;
    if (length >= 0x1FF) {
        ++g_readerLogs;  // "Quoted string longer than max length"
        text[0] = 0;
        ok = false;
    } else if (escapes.empty()) {
        f.Read(text, count);
        text[length] = 0;
    } else {
        std::int32_t out = 0, skipped = 1;
        for (const std::int32_t e : escapes) {
            f.Read(text + out, e);
            out += e;
            f.Seek(pos0 + skipped + out);
            ++skipped;
        }
        f.Read(text + out, length - out);
        text[length] = 0;
    }
    f.Seek(pos1);
    tl::SetField(token, 0, 0xF);
    token[0x204] = 1;
    return ok;
}

// The first byte's table and the word tables (0x170EABC/0x170EA90, 0x170EB24, 0x170EB8C).
int FirstBranch(std::uint8_t c) {
    const int idx = static_cast<int>(static_cast<std::int8_t>(c)) - 0x21;
    if (static_cast<unsigned>(idx) > 0x5C) return 0;
    switch (c) {
    case '=': return 1;
    case '"': return 2;
    case '{': return 3;
    case '}': return 4;
    case '(': return 5;
    case ')': return 6;
    case '!': case '#': case ';': return 9;
    case ',': return 8;
    case '>': return 0x1D3;
    case '<': return 0x1D4;
    default: return 0;
    }
}
bool WordStop(std::uint8_t c) {
    const int idx = static_cast<int>(static_cast<std::int8_t>(c)) - 0x21;
    if (static_cast<unsigned>(idx) > 0x5C) return false;
    return std::string_view("!\"#(),;<=>{}").find(static_cast<char>(c)) != std::string_view::npos;
}

// 0x170E700.
int GameGetTok(Lexer& lx, File& f) {
    std::uint8_t* const L = lx.bytes;
    if (L[0x21C] == 1) {
        L[0x21C] = 0;
        return tl::Field<int>(L, 0x10);
    }
    std::uint8_t bp = f.Get();
    if (f.Valid()) {
        while (GameSpace(static_cast<std::int8_t>(bp)) != 0) {
            bp = f.Get();
            if (!f.Valid()) break;
        }
    }
    if (!f.Valid() && bp == 0xFF) return 0;
    char* const rsi = lx.Text();
    rsi[0] = static_cast<char>(bp);
    L[0x19] = 0;
    int r15 = 1;
    switch (const int branch = FirstBranch(bp)) {
    case 1: case 3: case 4: case 5: case 6: case 8: case 0x1D3: case 0x1D4:
        lx.SetType(branch);
        L[0x218] = 0;
        return 1;
    case 2:
        lx.SetType(2);
        L[0x218] = 0;
        GameReadQuoted(f, L + 0x14);
        return r15;
    case 9: {
        lx.SetType(9);
        L[0x218] = 0;
        std::uint8_t si = f.Get();
        if (f.Valid()) {
            while (si != 0x0A) {
                si = f.Get();
                if (!f.Valid()) break;
            }
        }
        return GameGetTok(lx, f);  // through the vtable
    }
    default:
        break;
    }
    lx.SetType(0);
    L[0x218] = 0;
    std::uint8_t r14 = f.Get();
    if (f.Valid()) {
        int rbp = 1;
        for (;;) {
            if (GameSpace(static_cast<std::int8_t>(r14)) != 0) break;
            if (WordStop(r14)) break;
            if (rbp < 0x200) {
                ++r15;
                rsi[rbp] = static_cast<char>(r14);
                ++rbp;
            }
            r14 = f.Get();
            if (!f.Valid()) break;
        }
    }
    if (WordStop(r14)) {
        const bool newline = f.last == 0x0A;
        f.putBack = 1;
        if (newline) --f.line;
    }
    if (r15 < 0x200) {
        rsi[r15] = 0;
    } else {
        L[0x217] = 0;
    }
    int eax;
    const auto cl0 = static_cast<std::uint8_t>(rsi[0]);
    if (static_cast<std::uint8_t>(cl0 - 0x30) <= 9 || cl0 == 0x2D) {
        eax = 0xC;
    } else if (const int* found = Keyword(rsi)) {
        eax = *found;
    } else {
        eax = 0xC;
        for (const char* p = rsi; *p != 0; ++p) {
            const auto cl = static_cast<std::uint8_t>(*p);
            if (static_cast<std::uint8_t>(cl - 0x30) <= 9) continue;
            if (static_cast<std::uint8_t>(cl - 0x2D) <= 1) continue;
            eax = 0xF;
            break;
        }
    }
    lx.SetType(eax);
    return r14 == 0xFF ? 0 : 1;
}

std::uint8_t g_classes[256];

// The module: its tokenizer, the game's reader for what it sends there, itself again after a comment.
int ModuleGetTok(Lexer& lx, File& f, int& quotedSent) {
    if (lx.bytes[tl::kLexUnget] == 1) {
        lx.bytes[tl::kLexUnget] = 0;
        return tl::Field<int>(lx.bytes, tl::kLexSaved);
    }
    tl::Stream s = f.State();
    const tl::Result r = tl::Lex(lx.bytes, s, g_classes, Keyword);
    f.Set(s);
    switch (r.outcome) {
    case tl::Outcome::Token: return r.value;
    case tl::Outcome::Comment: return ModuleGetTok(lx, f, quotedSent);
    case tl::Outcome::Quoted: {
        // What the module's check relies on: the reader logs nothing exactly when QuotedCloses says so.
        File probe = f;
        Lexer copy = lx;
        const int logs = g_readerLogs;
        GameReadQuoted(probe, copy.bytes + tl::kLexType);
        assert(tl::QuotedCloses(f.State()) == (g_readerLogs == logs));
        g_readerLogs = logs;
        ++quotedSent;
        GameReadQuoted(f, lx.bytes + tl::kLexType);
        return 1;
    }
    }
    return r.value;
}

struct Totals {
    long tokens = 0, quotedSent = 0, files = 0;
};

// Reads the whole file both ways from the same start; every token must agree.
void Compare(const std::vector<std::uint8_t>& data, std::mt19937& rng, Totals& totals, bool randomStart) {
    File game, mod;
    game.data = data;
    if (randomStart) {
        game.pos = data.empty() ? 0 : static_cast<std::int32_t>(rng() % (data.size() + 2));
        game.line = static_cast<std::int32_t>(rng() % 50);
        game.last = static_cast<std::uint8_t>(rng() % 3 == 0 ? '\n' : rng() % 256);
        game.putBack = static_cast<std::uint8_t>(rng() % 4 == 0);
    }
    mod = game;
    Lexer lg, lm;
    for (std::size_t i = 0; i < tl::kLexBytes; ++i) lg.bytes[i] = static_cast<std::uint8_t>(rng());
    lg.bytes[tl::kLexUnget] = 0;
    lm = lg;
    for (int n = 0; n < 1000000; ++n) {
        if (rng() % 64 == 0) {  // a token put back (UnGetTok's flag)
            lg.bytes[tl::kLexUnget] = lm.bytes[tl::kLexUnget] = 1;
        }
        const int a = GameGetTok(lg, game);
        int sent = 0;
        const int b = ModuleGetTok(lm, mod, sent);
        totals.quotedSent += sent;
        ++totals.tokens;
        if (a != b || game.pos != mod.pos || game.line != mod.line || game.last != mod.last ||
            game.putBack != mod.putBack || std::memcmp(lg.bytes, lm.bytes, sizeof(lg.bytes)) != 0) {
            std::printf("FAIL after %d tokens: game %d type %d '%.40s' pos %d line %d; module %d type %d '%.40s' pos %d line %d\n",
                        n, a, lg.Type(), lg.Text(), game.pos, game.line, b, lm.Type(), lm.Text(), mod.pos, mod.line);
            assert(false);
        }
        if (a == 0 && !game.Valid()) break;
    }
    ++totals.files;
}

std::vector<std::uint8_t> Bytes(std::string_view s) { return {s.begin(), s.end()}; }

std::vector<std::uint8_t> RandomScript(std::mt19937& rng) {
    static const std::string pieces[] = {
        "a", "b", "Z", "x_1", "if", "IF", "limit", "set_variable", " ", " ", "\t", "\r\n", "\n", "=", "{", "}", "(",
        ")", ",", "<", ">", "!", "#", ";", "\"", "\\", "\\\"", "\\\\", "0", "12", "-3", "1.5", "-0.25", ".5", "1-2",
        "\xFF", std::string(1, '\0'), "\xA0", "\xE9", "\x80", "~", "\x7F", "$", "%", "@x", "'q'", "# c\n",
        "\"quoted text\"", "\"a\nb\"", "\"\"", "yes", "no", "value=1124.689",
    };
    std::vector<std::uint8_t> out;
    const int n = static_cast<int>(rng() % 200);
    for (int i = 0; i < n; ++i) {
        const int k = static_cast<int>(rng() % 100);
        if (k < 3) {
            out.insert(out.end(), static_cast<std::size_t>(400 + rng() % 300), static_cast<std::uint8_t>('w'));
        } else if (k < 5) {
            out.push_back('"');
            out.insert(out.end(), static_cast<std::size_t>(500 + rng() % 20), static_cast<std::uint8_t>('q'));
            out.push_back('"');
        } else if (k < 8) {
            out.push_back(static_cast<std::uint8_t>(rng()));
        } else {
            const std::string& p = pieces[rng() % std::size(pieces)];
            out.insert(out.end(), p.begin(), p.end());
        }
    }
    return out;
}

}  // namespace

int main() {
    tl::BuildClasses(g_classes, GameSpace);
    // The game's space test: the six ASCII spaces, and nothing else below 0x80.
    for (int b = 0; b < 0x80; ++b) {
        const bool space = b == ' ' || (b >= 0x09 && b <= 0x0D);
        assert(((g_classes[b] & tl::kSpace) != 0) == space);
    }
    assert((g_classes[0xFF] & tl::kSpace) == 0);  // -1 is WEOF
    g_keywords = {{"if", 0x2A}, {"limit", 0x31}, {"set_variable", 0x400}, {"yes", 0x50}, {"no", 0x51}, {"", 0x77}};

    std::mt19937 rng(20261129);
    Totals totals;
    const std::string_view cases[] = {
        ""sv,
        "a"sv,
        "a b"sv,
        "word"sv,
        "a=b"sv,
        "a = { b = c }"sv,
        "key=\"value\""sv,
        "\"unterminated"sv,
        "\"esc\\\"aped\" x"sv,
        "\"back\\\\slash\" y"sv,
        "\"other\\escape\""sv,
        "# comment\nkey"sv,
        "# comment at the end"sv,
        "key # comment\n# two\n\n;three\n!four\nend"sv,
        "123 -4 5.5 1.2.3 -- .. 0x10 1e5"sv,
        "a\"b\"c"sv,
        "x{y}z(w),v<u>t"sv,
        "\r\n\r\n  \t a \n"sv,
        "end\xFF"sv,
        "\xFF" "start"sv,
        "mid\xFF" "dle"sv,
        "nul\0inside"sv,
        "\0lead"sv,
        "\"nul\0in quotes\""sv,
        "\xA0" "nbsp\xA0"sv,
        "\"line\none\" after"sv,
        "\"\" empty"sv,
        "if IF If limit"sv,
        "a\n=\nb"sv,
        "word{"sv,
        "word\"q\""sv,
    };
    for (const std::string_view c : cases) {
        for (int rep = 0; rep < 4; ++rep) Compare(Bytes(c), rng, totals, rep != 0);
    }
    std::string longWord(600, 'w');
    Compare(Bytes(longWord), rng, totals, false);
    Compare(Bytes("x " + std::string(511, 'q') + " y"), rng, totals, false);
    Compare(Bytes("x " + std::string(512, 'q') + "{"), rng, totals, false);
    for (int len : {509, 510, 511, 512, 513}) {
        Compare(Bytes("a \"" + std::string(static_cast<std::size_t>(len), 'q') + "\" b"), rng, totals, false);
    }
    for (int i = 0; i < 20000; ++i) Compare(RandomScript(rng), rng, totals, i % 3 == 0);
    std::printf("text_lexer: %ld files, %ld tokens equal, %ld quoted strings to the game's reader\n", totals.files,
                totals.tokens, totals.quotedSent);
    assert(totals.quotedSent > 0);
    return 0;
}
