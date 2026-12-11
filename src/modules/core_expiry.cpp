// core_expiry (prototype, off by default): the monthly check of a country's cores on foreign provinces (0x302EE0)
// without the history walks that cannot change its answer.
//
// For every such core the game takes the latest of four dates, adds a number of years and keeps the core while the
// sum is ahead. One of the dates comes from a recursive walk over the province's whole history (0x9FA230), done
// before anything else. Most of those cores stay for a reason that is a few reads away: a dead country's cores on
// its own culture never expire, and one date in the future is enough.
//
// The module replaces the first instruction of that block (0x302FF2). When core_expiry_core.hpp proves from the
// cheap dates first that the core stays, the game resumes where it goes for a core that stays (0x303ABE);
// otherwise its own code runs. The module never decides that a core is lost, and keeps nothing between calls.
//
// "verify" lets the game's code run every time and counts a difference when it reaches its "the core is lost" code
// (0x3032E9) for a core the module would have kept; it also times the module's proof and the game's scans. "on" does
// that for every 256th kept core and goes back to the game's code for good after a difference. In verify
// core_expiry.tsv gets the counters every 5 s.
#include "modules.hpp"
#include "../file_write.hpp"
#include "core_expiry_core.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = cores, hits = kept by the module, skips = left to the game, verifications = kept cores checked against
// the game's code, mismatches = those the game lost; cacheDisabled = 1 after a difference in "on";
// mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_CoreExpiryStats = SB_STATS_INIT;
}

namespace {

namespace ce = sb::core_expiry;
using ce::Byte;

constexpr DWORD kWriteEveryMs = 5000;
constexpr LONG64 kCheckEvery = 256;

anvil::Change g_block;
anvil::Change g_lost;
anvil::Change g_scanned;  // verify only: the end of the game's scans
void* g_keep = nullptr;   // 0x303ABE
const Byte* const* g_state = nullptr;
const Byte* const* g_countryDb = nullptr;
const Byte* const* g_definitions = nullptr;
const std::int32_t* g_start = nullptr;
const std::int32_t* g_years = nullptr;
const std::int32_t* g_yearsSameGroup = nullptr;
const std::int32_t* g_yearsOwnCulture = nullptr;

// The game runs 0x302EE0 on the main thread (the month) and while a save loads, never twice at once.
bool g_verifyOnly = false;
bool g_checking = false;   // the game's code runs for a core the module would have kept
bool g_timing = false;
LONG64 g_gameStart = 0;
LONG64 g_kept = 0;
LONG64 g_ourTicks = 0, g_gameTicks = 0;
LONG64 g_answers[ce::kAnswers] = {};
std::wstring* g_dir = nullptr;
std::int64_t g_ticksPerSecond = 1;

constexpr const char* kAnswerNames[ce::kAnswers] = {"left_to_game", "never", "war", "start", "added", "owned"};

struct Game {
    std::int32_t Kind(const Byte* entry) {
        const auto* vtable = ce::At<const Byte*>(entry, 0);
        return ce::At<std::int32_t (*)(const void*)>(vtable, 0x80)(entry);
    }
};

ce::Answer Ask(const anvil::Cpu& cpu) {
    const Byte* db = *g_countryDb;
    const Byte* state = *g_state;
    const Byte* definitions = *g_definitions;
    if (db == nullptr || state == nullptr || definitions == nullptr) return ce::Answer::Ask;
    ce::In in;
    in.country = reinterpret_cast<const Byte*>(cpu.r12);
    in.province = reinterpret_cast<const Byte*>(cpu.r13);
    in.countries = ce::At<const Byte* const*>(db, 0x118);
    in.state = state;
    in.today = ce::At<std::int32_t>(reinterpret_cast<const Byte*>(cpu.rbp) - 0x50, 0);
    in.start = *g_start;
    in.years = {*g_years, *g_yearsSameGroup, *g_yearsOwnCulture};
    in.yearsTransformed = ce::At<const void*>(definitions, 0x67C0) != nullptr;
    Game game;
    return ce::Kept(in, game);
}

// 0x302FF2: mov dword ptr [rbp+0x1A0], 0x29C77F8, the first instruction of the scans.
void Scans(anvil::Cpu& cpu) {
    sb::Stats& s = EU4SB_CoreExpiryStats;
    g_checking = false;
    g_timing = false;
    const auto game = [&] {
        const std::int32_t value = ce::kNoDate;
        std::memcpy(reinterpret_cast<void*>(cpu.rbp + 0x1A0), &value, sizeof value);
        if (g_verifyOnly) {
            g_timing = true;
            g_gameStart = sb::Ticks();
        }
    };
    if (s.cacheDisabled != 0) {
        game();
        return;
    }
    ++s.requests;
    const LONG64 start = g_verifyOnly ? sb::Ticks() : 0;
    const ce::Answer answer = Ask(cpu);
    if (g_verifyOnly) g_ourTicks += sb::Ticks() - start;
    ++g_answers[static_cast<int>(answer)];
    if (answer == ce::Answer::Ask) {
        ++s.skips;
        game();
        return;
    }
    if (g_verifyOnly || ++g_kept % kCheckEvery == 0) {
        ++s.verifications;
        g_checking = true;
        game();
        return;
    }
    ++s.hits;
    cpu.rip = reinterpret_cast<std::uintptr_t>(g_keep);
}

// 0x3032E9: the game found that the core is lost.
void Lost(anvil::Cpu& cpu) {
    if (!g_checking) return;
    g_checking = false;
    sb::Stats& s = EU4SB_CoreExpiryStats;
    ++s.mismatches;
    if (s.mismatches <= 8) {
        sb::Log(ANVIL_LOG_WARNING, "core_expiry: the game lost a core the module would have kept (country %d, owner %d)%s",
                ce::Index(ce::At<std::uint64_t>(reinterpret_cast<const Byte*>(cpu.r12), 0x20)),
                ce::Index(ce::At<std::uint64_t>(reinterpret_cast<const Byte*>(cpu.r13), 0x468)),
                g_verifyOnly ? "" : "; back to the game's code");
    }
    if (!g_verifyOnly) InterlockedExchange(&s.cacheDisabled, 1);
}

void Scanned() {
    if (!g_timing) return;
    g_timing = false;
    g_gameTicks += sb::Ticks() - g_gameStart;
}

void WriteFile() {
    const sb::Stats& s = EU4SB_CoreExpiryStats;
    const double us = 1e6 / static_cast<double>(g_ticksPerSecond);
    try {
        std::ostringstream out;
        out << "mode\tcores\tkept\tverifications\tmismatches\tdisabled";
        for (const char* name : kAnswerNames) out << "\t" << name;
        out << "\tmodule_us\tgame_us\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.verifications
            << "\t" << s.mismatches << "\t" << s.cacheDisabled;
        for (LONG64 n : g_answers) out << "\t" << n;
        out << "\t" << static_cast<double>(g_ourTicks) * us << "\t" << static_cast<double>(g_gameTicks) * us << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\core_expiry.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_CoreExpiryStats.requests;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

void Request(anvil::Host& host) {
    g_block = host.replace_block(sym::core_expiry_scans, [](anvil::Cpu& cpu) { Scans(cpu); });
    g_lost = host.mid_hook(sym::core_expiry_lost, [](anvil::Cpu& cpu) { Lost(cpu); });
    if (g_verifyOnly) g_scanned = host.mid_hook(sym::core_expiry_scanned, [] { Scanned(); });
}

}  // namespace

namespace sb {

bool InstallCoreExpiry(anvil::Host& host, Mode mode) {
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
    // The pinned code whose reads core_expiry_core.hpp writes out.
    for (void* a : {host.address(sym::core_expiry), host.address(sym::core_expiry_history),
                    host.address(sym::core_expiry_year), host.address(sym::core_expiry_modifiers)}) {
        if (a == nullptr) return false;
    }
    g_keep = host.address(sym::core_expiry_keep);
    if (g_keep == nullptr) return false;
    g_state = host.data(sym::relation_game_state);
    g_countryDb = host.data(sym::relation_country_db);
    g_definitions = host.data(sym::modifier_definitions);
    g_start = host.data(sym::core_expiry_start);
    g_years = host.data(sym::core_expiry_years);
    g_yearsSameGroup = host.data(sym::core_expiry_years_group);
    g_yearsOwnCulture = host.data(sym::core_expiry_years_own);
    Undo undo;
    undo.add(g_block);
    undo.add(g_lost);
    undo.add(g_scanned);
    Request(host);
    undo.keep();
    InterlockedExchange(&EU4SB_CoreExpiryStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_CoreExpiryStats.initialized, 1);
    if (g_verifyOnly) {
        HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
        if (thread != nullptr) {
            SetThreadDescription(thread, L"bellows core_expiry writer");
            CloseHandle(thread);
        }
    }
    Log(ANVIL_LOG_INFO, "core_expiry: %s the cores on foreign provinces that stay",
        g_verifyOnly ? "checking" : "leaving out the history walks of");
    return true;
}

// The lab's in-process switch (lab_ab.cpp), "on" only. The module keeps nothing between cores, so there is nothing
// to forget; a check that was under way ended with its core.
bool SwitchCoreExpiry(anvil::Host& host, bool on) {
    if (!on) {
        g_block.reset();
        g_lost.reset();
        g_checking = false;
        return true;
    }
    Request(host);
    return true;
}

}  // namespace sb
