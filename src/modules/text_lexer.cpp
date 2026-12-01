// text_lexer: the script tokenizer (0x170E700) for files and saves read from the game's memory
// stream, with the buffer read directly (text_lexer_core.hpp says what it does and why it is the
// game's answer). The game's tokenizer makes two virtual calls and a call of the CRT's wide space
// test per byte; this reads the bytes, the space test from a table the game's test filled once (it
// is a function of the byte alone: a fixed table below 0x100, the system's Unicode types above), and
// copies a plain quoted string at once.
//
// Other plugins hook the tokenizer too (a translation plugin rewrites the finished token, a fix answers
// a lexer without a stream). The hook is Anvil's innermost function hook (1.28.0): it sits after every
// other plugin's hook, so they still see each call and its answer, and only the game's own code is
// replaced. Without that host call the module stays off. What it does not model goes to the game's
// code: a lexer without a stream or with another stream, a stream with a base, split or closed flag,
// a call site of the keyword lookup that is not a plain call. The keyword lookup goes through the
// game's call site (0x170EA12) as it stands, so token_dict_cache and any redirect there still answer.
// A comment is skipped here and the tokenizer then calls itself through the lexer's vtable as the
// game's does, which enters the other plugins' hooks again (a run of N comment lines nests N calls, in
// the game's code too: the frame the hook keeps across that call is smaller than the game's, and the
// check's copies are not on that path); a quoted string with a backslash, one that does not close or
// is too long goes to the game's quoted-string reader (0x170DF00), whose exceptions pass through.
// Not modelled, as no plugin does it: another change inside the tokenizer's body or on the stream's
// slots and the reader (they are not called on this path), and a keyword-lookup redirect that reads
// the stream (it is stored after the token).
//
// The check runs the module's tokenizer on copies of the lexer and of the stream's reading state, then
// the game's code on the real ones, and compares the return value, the lexer's bytes +0x10..+0x220
// (the token put back, type, text, quoted flag) and the stream's position, line, last byte and
// put-back. A comment is compared when the game's code calls itself, before the next token; a quoted
// string that goes to the reader is compared after the reader ran on a copy of the stream, unless the
// reader would log (a string that does not close or is too long), which is then left unchecked.
// "verify" checks every call; "on" every 256th per thread, and a difference turns the module off
// (the game's answer is the one returned). The module stays on for the whole session: start-up and
// every save read through the memory stream.
#include "modules.hpp"
#include "text_lexer_core.hpp"

#include <vector>

namespace {

namespace tl = sb::text_lexer;

using GetTokFn = int (*)(void*);
using LookupFn = void* (*)(const void*, const char*);
using ReadQuotedFn = bool (*)(void*, void*);
using SpaceFn = int (*)(int);

// Anvil 1.28.0 appends hook_function_innermost after `module`; the SDK this plugin builds with ends at
// `module`, so the field is read through this view while the host says it has it.
struct HostWithInnermost {
    AnvilHost base;
    AnvilResult (*hook_function_innermost)(AnvilPlugin* self, AnvilSymbol fn, void* detour, void** next,
                                           AnvilChange** out);
};
static_assert(offsetof(HostWithInnermost, hook_function_innermost) == sizeof(AnvilHost));

GetTokFn g_next = nullptr;
anvil::Change g_change;
const void* g_streamVtable = nullptr;
const std::uint8_t* g_lookupSite = nullptr;
const void* g_dict = nullptr;
ReadQuotedFn g_readQuoted = nullptr;
SpaceFn g_space = nullptr;
bool g_verifyOnly = false;
volatile LONG g_disabled = 0;

std::uint8_t g_classes[256];
INIT_ONCE g_classesOnce = INIT_ONCE_STATIC_INIT;
volatile bool g_classesReady = false;

// At the first call, on a game thread: the game's runtime is up by then.
BOOL CALLBACK FillClasses(PINIT_ONCE, PVOID, PVOID*) {
    tl::BuildClasses(g_classes, g_space);
    g_classesReady = true;
    return TRUE;
}

constexpr std::uint64_t kSample = 255;  // "on": every 256th call per thread is checked
constexpr int kLoggedMismatches = 8;

struct Thread {
    std::uint64_t calls = 0, answered = 0, quoted = 0, passed = 0, verifications = 0, mismatches = 0, unchecked = 0;
    // A comment skipped on copies, waiting for the game's code to call itself.
    struct Expect {
        const void* lexer = nullptr;
        tl::Stream stream;
        std::uint8_t bytes[tl::kLexBytes];
    } expect;
};

SRWLOCK g_threadsLock = SRWLOCK_INIT;
std::vector<Thread*>* g_threads = nullptr;
thread_local Thread* t_state = nullptr;
volatile LONG g_logged = 0;

Thread* ThisThread() noexcept {
    if (t_state != nullptr) return t_state;
    try {
        auto* state = new Thread();
        AcquireSRWLockExclusive(&g_threadsLock);
        try {
            g_threads->push_back(state);
        } catch (...) {
            ReleaseSRWLockExclusive(&g_threadsLock);
            delete state;
            return nullptr;
        }
        ReleaseSRWLockExclusive(&g_threadsLock);
        t_state = state;
    } catch (...) {
        return nullptr;
    }
    return t_state;
}

// The keyword lookup the game's call site leads to now: its own callee, or a redirect's chain.
LookupFn LiveLookup() noexcept {
    if (g_lookupSite[0] != 0xE8) return nullptr;
    std::int32_t rel = 0;
    std::memcpy(&rel, g_lookupSite + 1, sizeof(rel));
    return reinterpret_cast<LookupFn>(g_lookupSite + 5 + rel);
}

void Printable(const std::uint8_t* text, char (&out)[48]) noexcept {
    std::size_t n = 0;
    for (; n + 1 < sizeof(out) && text[n] != 0; ++n) out[n] = text[n] >= 0x20 && text[n] < 0x7F ? static_cast<char>(text[n]) : '?';
    out[n] = 0;
}

void Mismatch(Thread& t, const char* what, const std::uint8_t* game, const std::uint8_t* ours, const tl::Stream& gameStream,
              const tl::Stream& ourStream, int gameValue, int ourValue) noexcept {
    ++t.mismatches;
    if (!g_verifyOnly) InterlockedExchange(&g_disabled, 1);
    if (InterlockedIncrement(&g_logged) > kLoggedMismatches) return;
    char a[48], b[48];
    Printable(game + tl::kLexText, a);
    Printable(ours + tl::kLexText, b);
    sb::Log(ANVIL_LOG_WARNING,
            "text_lexer: %s differs from the game's (game: %d type %d \"%s\" at %d line %d; module: %d type %d "
            "\"%s\" at %d line %d)%s",
            what, gameValue, tl::Field<int>(game, tl::kLexType), a, gameStream.pos, gameStream.line, ourValue,
            tl::Field<int>(ours, tl::kLexType), b, ourStream.pos, ourStream.line,
            g_verifyOnly ? "" : "; module off, the game's tokenizer reads on");
}

// The game's code reached the tokenizer again after a comment it skipped: compare with the copy.
void CheckComment(Thread& t, const std::uint8_t* lexer, const void* stream) noexcept {
    t.expect.lexer = nullptr;
    tl::Stream now;
    if (!tl::LoadStream(stream, now)) {
        ++t.unchecked;
        return;
    }
    ++t.verifications;
    if (now != t.expect.stream ||
        std::memcmp(lexer + tl::kLexSaved, t.expect.bytes + tl::kLexSaved, tl::kLexBytes - tl::kLexSaved) != 0) {
        Mismatch(t, "a comment", lexer, t.expect.bytes, now, t.expect.stream, 0, 0);
    }
}

// What SB_TextLexer does once Answer returned. A run of comments nests one call per line, so the
// frame kept across the nested call is SB_TextLexer's alone, without Answer's and Checked's locals.
enum class Then : int { Return, Next, Again, NextComment };
struct Step {
    Then then;
    int value;
};

// The nested call after a comment the check left to the game's code has returned.
void CommentLeft() noexcept {
    Thread* t = t_state;
    // Compared in the nested call; left when another hook answered it without the game's code.
    if (t != nullptr && t->expect.lexer != nullptr) {
        t->expect.lexer = nullptr;
        ++t->unchecked;
    }
}

Step Checked(Thread& t, std::uint8_t* lexer, void* stream, const tl::Stream& start, LookupFn lookup) {
    alignas(16) std::uint8_t shadow[tl::kLexBytes];
    std::memcpy(shadow, lexer, sizeof(shadow));
    tl::Stream ours = start;
    tl::Result r = tl::Lex(shadow, ours, g_classes, [&](const char* key) {
        return static_cast<const int*>(lookup(g_dict, key));
    });
    bool checkable = true;
    if (r.outcome == tl::Outcome::Quoted) {
        if (tl::QuotedCloses(ours)) {
            // The reader on a copy of the stream: it calls the stream's slots on the copy only.
            alignas(16) std::uint8_t copy[tl::kStBytes];
            std::memcpy(copy, stream, sizeof(copy));
            tl::StoreStream(copy, ours);
            g_readQuoted(copy, shadow + tl::kLexType);
            tl::LoadStream(copy, ours);
            r.value = 1;
        } else {
            checkable = false;
        }
    } else if (r.outcome == tl::Outcome::Comment) {
        // The game's code skips it and calls itself: compared there (CheckComment), from SB_TextLexer's frame.
        t.expect.lexer = lexer;
        t.expect.stream = ours;
        std::memcpy(t.expect.bytes, shadow, sizeof(shadow));
        return {Then::NextComment, 0};
    }
    const int actual = g_next(lexer);
    tl::Stream game;
    if (!checkable || !tl::LoadStream(stream, game)) {
        ++t.unchecked;
        return {Then::Return, actual};
    }
    ++t.verifications;
    if (actual != r.value || game != ours ||
        std::memcmp(lexer + tl::kLexSaved, shadow + tl::kLexSaved, tl::kLexBytes - tl::kLexSaved) != 0) {
        Mismatch(t, "a token", lexer, shadow, game, ours, actual, r.value);
    }
    return {Then::Return, actual};
}

__declspec(noinline) Step Answer(std::uint8_t* lexer) {
    if (g_disabled != 0) return {Then::Next, 0};
    Thread* t = ThisThread();
    if (t == nullptr) return {Then::Next, 0};
    void* stream = tl::Field<void*>(lexer, tl::kLexStream);
    if (t->expect.lexer == lexer && stream != nullptr) CheckComment(*t, lexer, stream);
    ++t->calls;
    // The game's first branch: a token put back is returned again.
    if (lexer[tl::kLexUnget] == 1) {
        lexer[tl::kLexUnget] = 0;
        ++t->answered;
        return {Then::Return, tl::Field<int>(lexer, tl::kLexSaved)};
    }
    tl::Stream s;
    LookupFn lookup = nullptr;
    if (stream == nullptr || tl::Field<const void*>(stream, 0) != g_streamVtable || !tl::LoadStream(stream, s) ||
        (lookup = LiveLookup()) == nullptr) {
        ++t->passed;
        return {Then::Next, 0};
    }
    if (!g_classesReady) InitOnceExecuteOnce(&g_classesOnce, FillClasses, nullptr, nullptr);
    if (g_verifyOnly || (t->calls & kSample) == 0) return Checked(*t, lexer, stream, s, lookup);
    const tl::Result r = tl::Lex(lexer, s, g_classes, [&](const char* key) {
        return static_cast<const int*>(lookup(g_dict, key));
    });
    tl::StoreStream(stream, s);
    switch (r.outcome) {
    case tl::Outcome::Token:
        ++t->answered;
        return {Then::Return, r.value};
    case tl::Outcome::Comment:
        ++t->answered;
        return {Then::Again, 0};
    case tl::Outcome::Quoted:
        ++t->quoted;
        g_readQuoted(stream, lexer + tl::kLexType);
        return {Then::Return, 1};
    }
    return {Then::Return, r.value};
}

}  // namespace

extern "C" {
// requests = calls, hits = tokens answered here, misses = quoted strings sent to the game's reader,
// skips = calls sent to the game's tokenizer, verifications / mismatches = checks, duplicateKeys = calls
// left unchecked, mode = 1 on / 2 verify, cacheDisabled = turned off after a difference.
__declspec(dllexport) sb::Stats EU4SB_TextLexerStats = SB_STATS_INIT;

// Not noexcept: the game's reader allocates, and its exception goes to the game's handler as without the module.
int SB_TextLexer(void* raw) {
    if (raw == nullptr) return g_next(raw);
    const Step step = Answer(static_cast<std::uint8_t*>(raw));
    switch (step.then) {
    case Then::Return:
        return step.value;
    case Then::Again:
        // After a comment: the tokenizer again through the lexer's vtable, as the game's code does.
        return (*reinterpret_cast<GetTokFn* const*>(raw))[1](raw);
    case Then::NextComment: {
        const int actual = g_next(raw);
        CommentLeft();
        return actual;
    }
    case Then::Next:
        break;
    }
    return g_next(raw);
}
}

namespace sb {

bool TextLexerAvailable(anvil::Host& host) {
    const AnvilHost& c = host.c_api();
    return c.size >= sizeof(HostWithInnermost) &&
           reinterpret_cast<const HostWithInnermost&>(c).hook_function_innermost != nullptr;
}

bool InstallTextLexer(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off || !TextLexerAvailable(host)) return false;
    const auto& extended = reinterpret_cast<const HostWithInnermost&>(host.c_api());
    try {
        g_threads = new std::vector<Thread*>();
        g_threads->reserve(64);
    } catch (...) {
        return false;
    }
    g_streamVtable = static_cast<const std::uint8_t*>(host.address(sym::text_lexer_stream_get_slot)) - 8;
    g_lookupSite = static_cast<const std::uint8_t*>(host.address(sym::token_lookup_tokenizer_call));
    g_dict = host.data(sym::token_dict);
    g_readQuoted = reinterpret_cast<ReadQuotedFn>(host.address(sym::text_lexer_read_quoted));
    g_space = reinterpret_cast<SpaceFn>(host.address(sym::text_lexer_space));
    g_verifyOnly = mode == Mode::Verify;
    AnvilChange* handle = nullptr;
    GetTokFn next = nullptr;
    const AnvilResult r = extended.hook_function_innermost(host.self(), sym::text_lexer_get_tok.id,
                                                           reinterpret_cast<void*>(&SB_TextLexer),
                                                           reinterpret_cast<void**>(&next), &handle);
    if (r != ANVIL_OK) throw anvil::Error(r, "hook_function_innermost text_lexer_get_tok refused");
    g_next = next;
    g_change = anvil::Change(handle);
    InterlockedExchange(&EU4SB_TextLexerStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_TextLexerStats.initialized, 1);
    Log(ANVIL_LOG_INFO, "text_lexer: %s the script tokenizer for the memory stream (innermost hook)",
        g_verifyOnly ? "checking" : "replacing");
    return true;
}

void ReportTextLexer() {
    if (g_threads == nullptr) return;
    // Counters of other threads are read without synchronization: a report is a snapshot.
    std::uint64_t calls = 0, answered = 0, quoted = 0, passed = 0, verifications = 0, mismatches = 0, unchecked = 0;
    AcquireSRWLockShared(&g_threadsLock);
    for (const Thread* t : *g_threads) {
        calls += t->calls, answered += t->answered, quoted += t->quoted, passed += t->passed;
        verifications += t->verifications, mismatches += t->mismatches, unchecked += t->unchecked;
    }
    ReleaseSRWLockShared(&g_threadsLock);
    auto& s = EU4SB_TextLexerStats;
    InterlockedExchange64(&s.requests, static_cast<LONG64>(calls));
    InterlockedExchange64(&s.hits, static_cast<LONG64>(answered));
    InterlockedExchange64(&s.misses, static_cast<LONG64>(quoted));
    InterlockedExchange64(&s.skips, static_cast<LONG64>(passed));
    InterlockedExchange64(&s.verifications, static_cast<LONG64>(verifications));
    InterlockedExchange64(&s.mismatches, static_cast<LONG64>(mismatches));
    InterlockedExchange64(&s.duplicateKeys, static_cast<LONG64>(unchecked));
    InterlockedExchange(&s.cacheDisabled, g_disabled == 1 ? 1 : 0);
    LogStats("text_lexer", s);
    bench::SetCounters("text_lexer", s);
}

}  // namespace sb
