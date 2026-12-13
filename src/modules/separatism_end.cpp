// separatism_end (prototype, off by default): when a province's separatism ends (0xA08C10) without the walk over its
// owner's history.
//
// The game asks for every province when it computes the province's modifiers, and each January for those with
// separatism. Where the owner has a core, or could have, it walks the owner's whole history for a change of tag.
// The module hooks the place right before that (0xA08E58) and sends the game where the walk would end, when
// separatism_end_core.hpp can tell without it: to the end's computation (0xA08F49) or to "no end" (0xA08FD8).
// What it remembers, whether a country's history has a change of tag, it forgets wherever the game makes such an entry
// (0x766169 and 0x298A35).
//
// "verify" lets the game's code run every time and compares what it answered (an end, or none) with the module's
// choice; it also times the module's choice and the game's code after it. "on" does that for every 256th choice and
// goes back to the game's code for good after a difference. In verify separatism_end.tsv gets the counters every 5 s.
#include "modules.hpp"
#include "../file_write.hpp"
#include "separatism_end_core.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = choices, hits = walks left out, skips = left to the game, verifications = choices compared with the
// game's answer, mismatches = those that differed; cacheDisabled = 1 after a difference in "on"; mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_SeparatismEndStats = SB_STATS_INIT;
}

namespace {

namespace se = sb::separatism_end;
using se::Byte;

constexpr DWORD kWriteEveryMs = 5000;
constexpr LONG64 kCheckEvery = 256;

anvil::HookOf<sym::separatism_end> g_end;
decltype(g_end.next_pointer()) g_next = nullptr;
anvil::Change g_choice;
anvil::Change g_tagChanged;  // the two places that make an entry for a change of tag
anvil::Change g_tagRead;
void* g_years = nullptr;  // 0xA08F49
void* g_noEnd = nullptr;  // 0xA08FD8
sym::Types::separatism_core_added::Pointer g_coreAdded = nullptr;
const Byte* const* g_countryDb = nullptr;
se::Memo g_memo;

bool g_verifyOnly = false;
volatile LONG64 g_sequence = 0;
volatile LONG64 g_forgotten = 0;
volatile LONG64 g_ourTicks = 0, g_gameTicks = 0, g_callTicks = 0;
volatile LONG64 g_answers[se::kAnswers] = {};
std::wstring* g_dir = nullptr;
std::int64_t g_ticksPerSecond = 1;

// The choice the game's code is checked against, between 0xA08E58 and the end of the same call.
thread_local se::Answer t_expected = se::Answer::Ask;
thread_local LONG64 t_gameStart = 0;

constexpr const char* kAnswerNames[se::kAnswers] = {"left_to_game", "no_core", "same_tag", "no_end"};

struct Game {
    std::int32_t Kind(const Byte* entry) {
        const auto* vtable = se::At<const Byte*>(entry, 0);
        return se::At<std::int32_t (*)(const void*)>(vtable, 0x80)(entry);
    }
    std::int32_t CoreAdded(const Byte* province, std::uint64_t tag) {
        std::int32_t day = se::kNoDate;
        g_coreAdded(province, &day, tag);
        return day;
    }
};

// 0xA08E58: r15 = the province, edi = the day its owner got it.
void Choice(anvil::Cpu& cpu) {
    sb::Stats& s = EU4SB_SeparatismEndStats;
    if (s.cacheDisabled != 0) return;
    const Byte* db = *g_countryDb;
    if (db == nullptr) return;
    InterlockedIncrement64(&s.requests);
    const LONG64 start = g_verifyOnly ? sb::Ticks() : 0;
    Game game;
    const se::Answer answer =
        se::Decide(reinterpret_cast<const Byte*>(cpu.r15), se::At<const Byte* const*>(db, 0x118),
                   static_cast<std::int32_t>(cpu.rdi), g_memo, game);
    if (g_verifyOnly) {
        t_gameStart = sb::Ticks();
        InterlockedExchangeAdd64(&g_ourTicks, t_gameStart - start);
    }
    InterlockedIncrement64(&g_answers[static_cast<int>(answer)]);
    if (answer == se::Answer::Ask) {
        InterlockedIncrement64(&s.skips);
        return;
    }
    if (g_verifyOnly || InterlockedIncrement64(&g_sequence) % kCheckEvery == 0) {
        t_expected = answer;
        return;
    }
    InterlockedIncrement64(&s.hits);
    cpu.rip = reinterpret_cast<std::uintptr_t>(answer == se::Answer::NoEnd ? g_noEnd : g_years);
}

int* SB_SeparatismEnd(void* province, int* day, const int* years, bool withSeparatism, bool log) {
    t_expected = se::Answer::Ask;
    t_gameStart = 0;
    const LONG64 start = g_verifyOnly ? sb::Ticks() : 0;
    int* result = g_next(province, day, years, withSeparatism, log);
    if (g_verifyOnly) {
        const LONG64 now = sb::Ticks();
        InterlockedExchangeAdd64(&g_callTicks, now - start);
        if (t_gameStart != 0) InterlockedExchangeAdd64(&g_gameTicks, now - t_gameStart);
    }
    if (t_expected == se::Answer::Ask) return result;
    sb::Stats& s = EU4SB_SeparatismEndStats;
    InterlockedIncrement64(&s.verifications);
    if ((*day == se::kNoDate) == (t_expected == se::Answer::NoEnd)) return result;
    if (InterlockedIncrement64(&s.mismatches) <= 8) {
        const auto* p = static_cast<const Byte*>(province);
        sb::Log(ANVIL_LOG_WARNING, "separatism_end: province %d (owner %d): the game answered %d, the module %s%s",
                se::At<std::int32_t>(p, 0x20), se::Index(se::At<std::uint64_t>(p, 0x468)), *day,
                kAnswerNames[static_cast<int>(t_expected)], g_verifyOnly ? "" : "; back to the game's code");
    }
    if (!g_verifyOnly) InterlockedExchange(&s.cacheDisabled, 1);
    return result;
}

// An entry for a change of tag is being made, and goes into a history right after.
void Forget() {
    g_memo.Forget();
    InterlockedIncrement64(&g_forgotten);
}

void WriteFile() {
    const sb::Stats& s = EU4SB_SeparatismEndStats;
    const double us = 1e6 / static_cast<double>(g_ticksPerSecond);
    try {
        std::ostringstream out;
        out << "mode\tchoices\tleft_out\tverifications\tmismatches\tdisabled";
        for (const char* name : kAnswerNames) out << "\t" << name;
        out << "\thistories_walked\tforgotten\tmodule_us\tgame_us\tcalls_us\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.verifications
            << "\t" << s.mismatches << "\t" << s.cacheDisabled;
        for (const volatile LONG64& n : g_answers) out << "\t" << n;
        out << "\t" << g_memo.Walks() << "\t" << g_forgotten << "\t" << static_cast<double>(g_ourTicks) * us << "\t"
            << static_cast<double>(g_gameTicks) * us << "\t" << static_cast<double>(g_callTicks) * us << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\separatism_end.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_SeparatismEndStats.requests;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

void Request(anvil::Host& host) {
    // The places that make the memo stale first, the one that uses it last.
    g_tagChanged = host.mid_hook(sym::separatism_tag_changed, [] { Forget(); });
    g_tagRead = host.mid_hook(sym::separatism_tag_read, [] { Forget(); });
    host.hook(g_end, sym::separatism_end, &SB_SeparatismEnd);
    g_next = g_end.next_pointer();
    g_choice = host.mid_hook(sym::separatism_choice, [](anvil::Cpu& cpu) { Choice(cpu); });
}

}  // namespace

namespace sb {

bool InstallSeparatismEnd(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    g_ticksPerSecond = frequency.QuadPart;
    g_years = host.address(sym::separatism_years);
    g_noEnd = host.address(sym::separatism_no_end);
    if (g_years == nullptr || g_noEnd == nullptr) return false;
    g_coreAdded = host.function(sym::separatism_core_added);
    g_countryDb = host.data(sym::separatism_country_db);
    Undo undo;
    undo.add(g_choice);
    undo.add(g_end);
    undo.add(g_tagRead);
    undo.add(g_tagChanged);
    Request(host);
    undo.keep();
    InterlockedExchange(&EU4SB_SeparatismEndStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_SeparatismEndStats.initialized, 1);
    if (g_verifyOnly) {
        HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
        if (thread != nullptr) {
            SetThreadDescription(thread, L"bellows separatism_end writer");
            CloseHandle(thread);
        }
    }
    Log(ANVIL_LOG_INFO, "separatism_end: %s the history walks for the end of separatism",
        g_verifyOnly ? "checking" : "leaving out");
    return true;
}

// The lab's in-process switch (lab_ab.cpp), "on" only. While off, the module misses new entries for a change of tag,
// so it forgets everything before it goes on again.
bool SwitchSeparatismEnd(anvil::Host& host, bool on) {
    if (!on) {
        g_choice.reset();
        g_end.remove();
        g_tagChanged.reset();
        g_tagRead.reset();
        return true;
    }
    Forget();
    Request(host);
    return true;
}

}  // namespace sb
