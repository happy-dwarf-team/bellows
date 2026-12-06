// unit_name_index (prototype, off by default): one set of a country's unit names per name generation instead of a
// walk over all of the country's units for every candidate name.
//
// 0x2CE9D0 makes the name of a new army or navy unit of a country. It tries the names of the country's list (army
// +0x1140 or navy +0x1158, $PROVINCE$ replaced), then, once all are taken, numbered names (the ORDER key with an
// ordinal 1, 2, 3, ...). For every candidate it walks the country's whole unit list (head at +0xD18; a node holds
// the unit at +0x0 and the next node at +0x10), asks each unit for its name (virtual +0x40) and compares it with
// the candidate (size, then memcmp): 0x2CEB63 for a name of the list, 0x2CED71 for a numbered name. A country with
// N units whose numbered names are all taken up to k pays k walks of N units for one new unit, so the cost grows
// with the square of the army. On a played Russia of 2,000 regiments this was most of the daily serial province
// loop (0x9F52E0 -> 0x251690 -> 0x251DF0 -> 0x2CE9D0).
//
// "on" replaces the two walks (replace_block). The first walk of a call is the plain walk, so a call that takes
// the first candidate reads no more names than the game; the second walk of a call reads every unit's name once
// (the same virtual call, in list order) into a set that maps a name to its first node, and that walk and every
// later one of the call answer from it, leaving the registers as the game's walk leaves them on the same answer
// (unit_name_index_core.hpp). A hook on 0x2CE9D0 starts each call without a set: nothing is kept between calls,
// so units created, renamed or removed between calls need no invalidation; within a call the game changes no
// unit. Out of memory, the plain walk answers.
//
// "verify" replaces nothing: mid hooks at the two walks' starts record whether the set finds the candidate, the
// game's own walk runs, and what the game does next tells what its walk found (another walk follows a found
// candidate, the function returns after a free one); the walks where the two differ are mismatches. It also
// compares the set with the plain walk "on" uses for a call's first walk. unit_name_index.tsv: calls entered and
// returned, walks, sets built, units read into the sets, units the plain walks read (verify), the largest walk
// count of one call, the walks checked against the game and the mismatches; every 5 s and at exit.
#include "modules.hpp"
#include "unit_name_index_core.hpp"
#include "../file_write.hpp"

#include <sstream>
#include <string>
#include <string_view>

extern "C" {
// requests = calls of 0x2CE9D0 returned, hits = walks answered from a set, misses = sets built, skips = sets that
// could not be built (out of memory), verifications / mismatches (verify).
__declspec(dllexport) sb::Stats EU4SB_UnitNameIndexStats = SB_STATS_INIT;
}

namespace {

namespace un = sb::unit_name_index;

using NameFn = const unsigned char* (*)(void* unit);

anvil::FunctionHook<void*(void*, void*, bool, const void*)> g_generate;
anvil::Change g_walk1, g_walk2;
std::uintptr_t g_walk1None = 0, g_walk2Found = 0, g_walk2Empty = 0;
bool g_verifyOnly = false;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;
volatile LONG64 g_entered = 0;      // calls of 0x2CE9D0 entered (requests counts the returns)
volatile LONG64 g_walks = 0;        // walks seen
volatile LONG64 g_unitsRead = 0;    // units read into sets
volatile LONG64 g_unitsWalked = 0;  // units the plain walks read
volatile LONG64 g_maxWalks = 0;     // the most walks of one call

struct State {
    int depth = 0;                   // calls of 0x2CE9D0 in progress on this thread
    const void* country = nullptr;   // the country the set was built for
    LONG64 walks = 0;                // walks of the current call
    un::NameSet set;
    un::Checker checker;             // verify
};
thread_local State* t_state = nullptr;

// nullptr when the state cannot be allocated (MSVC's unordered_map allocates in its constructor): the caller then
// leaves the call to the game, or answers with the plain walk. Nothing here throws into the game's frames.
State* GetState() noexcept {
    if (t_state == nullptr) {
        try {
            t_state = new State();
        } catch (...) {
            return nullptr;
        }
    }
    return t_state;
}

// The game's virtual +0x40 of a unit: its name string.
const unsigned char* GameName(void* unit) {
    const auto fn = reinterpret_cast<NameFn>((*reinterpret_cast<void* const* const*>(unit))[8]);
    return fn(unit);
}

std::uint64_t Get(std::uintptr_t at) { return *reinterpret_cast<const std::uint64_t*>(at); }

// The set of this call for the country, built if needed. false: no set (out of memory).
bool EnsureSet(State& st, const unsigned char* country) {
    if (st.set.built() && st.country == country) return true;
    if (!st.set.Build(un::Head(country), GameName)) {
        st.country = nullptr;
        InterlockedIncrement64(&EU4SB_UnitNameIndexStats.skips);
        return false;
    }
    st.country = country;
    InterlockedAdd64(&g_unitsRead, static_cast<LONG64>(st.set.read()));
    InterlockedIncrement64(&EU4SB_UnitNameIndexStats.misses);
    return true;
}

un::WalkAnswer PlainWalk(const unsigned char* country, std::string_view candidate) {
    const un::WalkAnswer a = un::Walk(un::Head(country), candidate, GameName);
    InterlockedAdd64(&g_unitsWalked, static_cast<LONG64>(a.read));
    return a;
}

// "on": the answer of one walk.
un::WalkAnswer Answer(const unsigned char* country, std::string_view candidate) {
    InterlockedIncrement64(&g_walks);
    State* st = GetState();
    if (st == nullptr || st->depth == 0) return PlainWalk(country, candidate);
    const LONG64 before = st->walks++;
    if (!un::UseSet(before) || !EnsureSet(*st, country)) return PlainWalk(country, candidate);
    InterlockedIncrement64(&EU4SB_UnitNameIndexStats.hits);
    un::WalkAnswer a;
    a.empty = st->set.empty();
    a.node = st->set.Find(candidate);
    if (a.node != nullptr) a.name = GameName(un::UnitOf(a.node));
    return a;
}

// 0x2CEB63..0x2CEBB2: is the candidate at [rbp-0x71] a unit's name? Found: on to 0x2CEBB2 (the next name of the
// list) with rbx = the node, rax = 0 (memcmp's answer), rcx = that name's text, r8 = its size, rdx = the
// candidate's text. Not found: 0x2CEBBF (the candidate is the result) with rbx = 0, and rax = 0 unless the list
// is empty.
void Walk1(anvil::Cpu& cpu) {
    const auto* country = reinterpret_cast<const unsigned char*>(cpu.r15);
    const auto* candidate = reinterpret_cast<const unsigned char*>(cpu.rbp - 0x71);
    const un::WalkAnswer a = Answer(country, un::View(candidate));
    if (a.node != nullptr) {
        const std::string_view name = un::View(a.name);
        cpu.rbx = reinterpret_cast<std::uintptr_t>(a.node);
        cpu.rax = 0;  // memcmp's answer
        cpu.rcx = reinterpret_cast<std::uintptr_t>(name.data());
        cpu.r8 = name.size();
        cpu.rdx = Get(cpu.rbp - 0x59) >= 0x10 ? Get(cpu.rbp - 0x71) : cpu.rbp - 0x71;
        return;  // the block's end, 0x2CEBB2
    }
    cpu.rbx = 0;
    if (!a.empty) cpu.rax = 0;
    cpu.rip = g_walk1None;
}

// 0x2CED71..0x2CEDD5: the same for a numbered candidate at [rbp-0x71]. The walk loads r13 = [rbp-0x39] and
// rsi = [rbp-0x51] (the key string) first, and in every step r14 = [rbp-0x71], r15 = [rbp-0x59], rdi =
// [rbp-0x61]. Found: 0x2CEE87 (try the next ordinal) with rbx = the node, rax = 0, rcx = its name's text, r8 =
// its size, rdx = the candidate's text. Not found: the block's end 0x2CEDD5 with rbx = rax = 0; no unit:
// 0x2CEDDB.
void Walk2(anvil::Cpu& cpu) {
    const auto* country = reinterpret_cast<const unsigned char*>(cpu.r15);
    const auto* candidate = reinterpret_cast<const unsigned char*>(cpu.rbp - 0x71);
    cpu.r13 = Get(cpu.rbp - 0x39);
    cpu.rsi = Get(cpu.rbp - 0x51);
    const un::WalkAnswer a = Answer(country, un::View(candidate));
    cpu.rbx = 0;
    if (a.empty) {
        cpu.rip = g_walk2Empty;
        return;
    }
    cpu.r14 = Get(cpu.rbp - 0x71);
    cpu.r15 = Get(cpu.rbp - 0x59);
    cpu.rdi = Get(cpu.rbp - 0x61);
    if (a.node != nullptr) {
        const std::string_view name = un::View(a.name);
        cpu.rbx = reinterpret_cast<std::uintptr_t>(a.node);
        cpu.rax = 0;  // memcmp's answer
        cpu.rcx = reinterpret_cast<std::uintptr_t>(name.data());
        cpu.r8 = name.size();
        cpu.rdx = cpu.r15 >= 0x10 ? cpu.r14 : cpu.rbp - 0x71;
        cpu.rip = g_walk2Found;
        return;
    }
    cpu.rax = 0;  // the block's end, 0x2CEDD5
}

void AddChecks(State& st, std::int64_t before, int mismatches) {
    InterlockedAdd64(&EU4SB_UnitNameIndexStats.verifications, st.checker.checked() - before);
    if (mismatches != 0) InterlockedAdd64(&EU4SB_UnitNameIndexStats.mismatches, mismatches);
}

// "verify", a mid hook at a walk's start (the game's walk runs after it). A numbered candidate equal to the key
// string at [rbp-0x51] cannot be checked (the game returns whatever its walk finds).
void CheckWalk(const anvil::Cpu& cpu, bool numbered) {
    InterlockedIncrement64(&g_walks);
    State* st = GetState();
    if (st == nullptr || st->depth != 1) return;
    ++st->walks;
    const auto* country = reinterpret_cast<const unsigned char*>(cpu.r15);
    const std::string_view candidate = un::View(reinterpret_cast<const unsigned char*>(cpu.rbp - 0x71));
    const std::int64_t before = st->checker.checked();
    int mismatches = 0;
    bool decidable = !numbered || candidate != un::View(reinterpret_cast<const unsigned char*>(cpu.rbp - 0x51));
    bool setFound = false;
    if (EnsureSet(*st, country)) {
        void* node = st->set.Find(candidate);
        setFound = node != nullptr;
        const un::WalkAnswer plain = PlainWalk(country, candidate);
        if (plain.node != node || plain.empty != st->set.empty()) ++mismatches;  // the set against the plain walk
    } else {
        decidable = false;
    }
    mismatches += st->checker.WalkStarts(setFound, decidable);  // resolves the walk before this one
    AddChecks(*st, before, mismatches);
}

void* SB_GenerateUnitName(void* country, void* result, bool navy, const void* province) {
    InterlockedIncrement64(&g_entered);
    State* st = GetState();
    if (st == nullptr) {
        void* r = g_generate.next_pointer()(country, result, navy, province);
        InterlockedIncrement64(&EU4SB_UnitNameIndexStats.requests);
        return r;
    }
    if (st->depth == 0) {  // a new call: no set and no pending check from an earlier one
        st->set.Reset();
        st->country = nullptr;
        st->walks = 0;
        st->checker = un::Checker();
    }
    // The set's keys are views of the units' names: it is emptied before the call ends, while they are valid
    // (also when the game's code throws through the hook).
    struct Depth {
        State* st;
        explicit Depth(State* s) : st(s) { ++st->depth; }
        ~Depth() {
            if (--st->depth == 0) {
                st->set.Reset();
                st->country = nullptr;
            }
        }
    } depth(st);
    void* r = g_generate.next_pointer()(country, result, navy, province);
    if (st->depth == 1) {
        if (g_verifyOnly) {
            const std::int64_t before = st->checker.checked();
            AddChecks(*st, before, st->checker.Returns());
        }
        const LONG64 walks = st->walks;
        for (LONG64 seen = g_maxWalks; walks > seen;) {
            const LONG64 prior = InterlockedCompareExchange64(&g_maxWalks, walks, seen);
            if (prior == seen) break;
            seen = prior;
        }
    }
    InterlockedIncrement64(&EU4SB_UnitNameIndexStats.requests);
    return r;
}

void WriteFile() {
    const sb::Stats& s = EU4SB_UnitNameIndexStats;
    try {
        std::ostringstream out;
        out << "entered\tcalls\twalks\twalks_from_set\tsets_built\tsets_failed\tunits_read\tunits_walked\t"
               "max_walks_per_call\tverifications\tmismatches\n"
            << g_entered << "\t" << s.requests << "\t" << g_walks << "\t" << s.hits << "\t" << s.misses << "\t"
            << s.skips << "\t" << g_unitsRead << "\t" << g_unitsWalked << "\t" << g_maxWalks << "\t"
            << s.verifications << "\t" << s.mismatches << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\unit_name_index.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = g_entered + g_walks;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallUnitNameIndex(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_walk1None = reinterpret_cast<std::uintptr_t>(host.address(sym::unit_name_walk1_none));
    g_walk2Found = reinterpret_cast<std::uintptr_t>(host.address(sym::unit_name_walk2_found));
    g_walk2Empty = reinterpret_cast<std::uintptr_t>(host.address(sym::unit_name_walk2_empty));
    if (g_walk1None == 0 || g_walk2Found == 0 || g_walk2Empty == 0) return false;
    Undo undo;
    host.hook(g_generate, sym::unit_name_generate, &SB_GenerateUnitName);
    undo.add(g_generate);
    if (g_verifyOnly) {
        g_walk1 = host.mid_hook(sym::unit_name_walk1, [](anvil::Cpu& cpu) { CheckWalk(cpu, false); });
        undo.add(g_walk1);
        g_walk2 = host.mid_hook(sym::unit_name_walk2, [](anvil::Cpu& cpu) { CheckWalk(cpu, true); });
        undo.add(g_walk2);
    } else {
        g_walk1 = host.replace_block(sym::unit_name_walk1, [](anvil::Cpu& cpu) { Walk1(cpu); });
        undo.add(g_walk1);
        g_walk2 = host.replace_block(sym::unit_name_walk2, [](anvil::Cpu& cpu) { Walk2(cpu); });
        undo.add(g_walk2);
    }
    undo.keep();
    InterlockedExchange(&EU4SB_UnitNameIndexStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_UnitNameIndexStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows unit_name_index writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "unit_name_index: %s",
        g_verifyOnly ? "checking a set of names per call against the unit walks of 0x2CE9D0"
                     : "answering the unit walks of 0x2CE9D0 from a set of names per call");
    return true;
}

void ReportUnitNameIndex() {
    if (g_dir != nullptr) WriteFile();
}

}  // namespace sb
