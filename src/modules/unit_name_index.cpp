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
// The module replaces the two walks (replace_block). The first walk of a call reads every unit's name once (the
// same virtual call, in list order) into a hash set that maps a name to its first node; that and every later walk
// of the same call answer from the set and leave the registers as the game's walk leaves them on the same answer.
// A hook on 0x2CE9D0 starts a new set at every call: nothing is kept between calls, so units created,
// renamed or removed between calls need no invalidation; within a call the game changes no unit. If the set cannot
// be built (out of memory), the game's walk answers.
//
// "verify" also walks the list as the game does, uses the walk's answer, and counts the calls where the set
// differs (found or not, or a different first node). unit_name_index.tsv: calls, walks, units read into the
// sets, units the game's walks would have read (verify only), the largest walk count of one call, mismatches;
// every 5 s and at exit.
#include "modules.hpp"
#include "../file_write.hpp"

#include <cstring>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>

extern "C" {
// requests = calls of 0x2CE9D0, hits = walks answered, misses = sets built, verifications / mismatches (verify).
__declspec(dllexport) sb::Stats EU4SB_UnitNameIndexStats = SB_STATS_INIT;
}

namespace {

using NameFn = const unsigned char* (*)(void* unit);

anvil::FunctionHook<void*(void*, void*, bool, const void*)> g_generate;
anvil::Change g_walk1, g_walk2;
std::uintptr_t g_walk1None = 0, g_walk2Found = 0, g_walk2Empty = 0;
bool g_verifyOnly = false;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;
constexpr std::size_t kUnitList = 0xD18;
volatile LONG64 g_unitsRead = 0;    // units read into sets
volatile LONG64 g_unitsWalked = 0;  // units the game's walks would have read (verify)
volatile LONG64 g_maxWalks = 0;     // the most walks of one call

struct State {
    int depth = 0;  // calls of 0x2CE9D0 in progress on this thread
    bool built = false;
    const void* country = nullptr;
    LONG64 walks = 0;
    std::unordered_map<std::string_view, void*> names;  // name -> first node holding it
};
thread_local State* t_state = nullptr;

State* GetState() {
    if (t_state == nullptr) t_state = new State();
    return t_state;
}

// A std::string as the game lays it out: data (or inline text), size at +0x10, capacity at +0x18.
std::string_view View(const unsigned char* s) {
    const auto size = *reinterpret_cast<const std::size_t*>(s + 0x10);
    const auto cap = *reinterpret_cast<const std::size_t*>(s + 0x18);
    const char* text = cap >= 16 ? *reinterpret_cast<const char* const*>(s) : reinterpret_cast<const char*>(s);
    return {text, size};
}

const unsigned char* UnitName(void* node) {
    void* unit = *static_cast<void**>(node);
    const auto fn = reinterpret_cast<NameFn>((*reinterpret_cast<void* const* const*>(unit))[8]);  // +0x40
    return fn(unit);
}

void* NextNode(void* node) { return *reinterpret_cast<void**>(static_cast<unsigned char*>(node) + 0x10); }

void Build(State& st, const unsigned char* country) {
    st.names.clear();
    LONG64 n = 0;
    for (void* node = *reinterpret_cast<void* const*>(country + kUnitList); node != nullptr; node = NextNode(node)) {
        st.names.emplace(View(UnitName(node)), node);  // keeps the first node of a name
        ++n;
    }
    st.built = true;
    st.country = country;
    InterlockedAdd64(&g_unitsRead, n);
    InterlockedIncrement64(&EU4SB_UnitNameIndexStats.misses);
}

struct Answer {
    void* node;                  // the first unit node with the candidate's name, or nullptr
    const unsigned char* last;   // the name the walk read last (its registers point at it)
    bool empty;                  // the country has no unit
};

// The game's walk, for verify.
Answer Walk(const unsigned char* country, std::string_view candidate) {
    Answer a{nullptr, nullptr, true};
    LONG64 n = 0;
    for (void* node = *reinterpret_cast<void* const*>(country + kUnitList); node != nullptr; node = NextNode(node)) {
        a.empty = false;
        a.last = UnitName(node);
        ++n;
        if (View(a.last) == candidate) {
            a.node = node;
            break;
        }
    }
    InterlockedAdd64(&g_unitsWalked, n);
    return a;
}

Answer Lookup(const unsigned char* country, std::string_view candidate) {
    State& st = *GetState();
    if (!st.built || st.country != country) Build(st, country);
    ++st.walks;
    InterlockedIncrement64(&EU4SB_UnitNameIndexStats.hits);
    Answer a{nullptr, nullptr, st.names.empty()};
    const auto it = st.names.find(candidate);
    if (it != st.names.end()) {
        a.node = it->second;
        a.last = UnitName(it->second);
    }
    if (g_verifyOnly) {
        InterlockedIncrement64(&EU4SB_UnitNameIndexStats.verifications);
        const Answer game = Walk(country, candidate);
        if (game.node != a.node || game.empty != a.empty) InterlockedIncrement64(&EU4SB_UnitNameIndexStats.mismatches);
        return game;
    }
    return a;
}

// Out of memory while building the set: the game's walk answers, and the next walk tries the set again.
Answer Find(const unsigned char* country, std::string_view candidate) {
    try {
        return Lookup(country, candidate);
    } catch (...) {
        State& st = *GetState();
        st.built = false;
        st.names.clear();
        InterlockedIncrement64(&EU4SB_UnitNameIndexStats.skips);
        return Walk(country, candidate);
    }
}

std::uint64_t Get(std::uintptr_t at) { return *reinterpret_cast<const std::uint64_t*>(at); }

// 0x2CEB63..0x2CEBB2: is the candidate at [rbp-0x71] a unit's name? Found: on to 0x2CEBB2 (the next name of the
// list) with rbx = the node, rax = 0 (memcmp's answer), rcx = that name's text, r8 = its size, rdx = the
// candidate's text. Not found: 0x2CEBBF (the candidate is the result) with rbx = rax = 0.
void Walk1(anvil::Cpu& cpu) {
    const auto* country = reinterpret_cast<const unsigned char*>(cpu.r15);
    const auto* candidate = reinterpret_cast<const unsigned char*>(cpu.rbp - 0x71);
    const Answer a = Find(country, View(candidate));
    if (a.node != nullptr) {
        const std::string_view name = View(a.last);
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
    const Answer a = Find(country, View(candidate));
    cpu.rbx = 0;
    if (a.empty) {
        cpu.rip = g_walk2Empty;
        return;
    }
    cpu.r14 = Get(cpu.rbp - 0x71);
    cpu.r15 = Get(cpu.rbp - 0x59);
    cpu.rdi = Get(cpu.rbp - 0x61);
    if (a.node != nullptr) {
        const std::string_view name = View(a.last);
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

void* SB_GenerateUnitName(void* country, void* result, bool navy, const void* province) {
    State* st = GetState();
    if (st->depth == 0) {  // a new call: no set from an earlier one
        st->built = false;
        st->country = nullptr;
        st->walks = 0;
        st->names.clear();
    }
    struct Depth {
        State* st;
        explicit Depth(State* s) : st(s) { ++st->depth; }
        ~Depth() { --st->depth; }
    } depth(st);
    void* r = g_generate.next_pointer()(country, result, navy, province);
    if (st->depth == 1) {
        const LONG64 walks = st->walks;
        for (LONG64 seen = g_maxWalks; walks > seen;) {
            const LONG64 before = InterlockedCompareExchange64(&g_maxWalks, walks, seen);
            if (before == seen) break;
            seen = before;
        }
    }
    InterlockedIncrement64(&EU4SB_UnitNameIndexStats.requests);
    return r;
}

void WriteFile() {
    const sb::Stats& s = EU4SB_UnitNameIndexStats;
    try {
        std::ostringstream out;
        out << "calls\twalks\tsets_built\tunits_read\tunits_walked_by_game\tmax_walks_per_call\tverifications\tmismatches\n"
            << s.requests << "\t" << s.hits << "\t" << s.misses << "\t" << g_unitsRead << "\t" << g_unitsWalked << "\t"
            << g_maxWalks << "\t" << s.verifications << "\t" << s.mismatches << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\unit_name_index.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_UnitNameIndexStats.requests;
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
    g_walk1 = host.replace_block(sym::unit_name_walk1, [](anvil::Cpu& cpu) { Walk1(cpu); });
    undo.add(g_walk1);
    g_walk2 = host.replace_block(sym::unit_name_walk2, [](anvil::Cpu& cpu) { Walk2(cpu); });
    undo.add(g_walk2);
    undo.keep();
    InterlockedExchange(&EU4SB_UnitNameIndexStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_UnitNameIndexStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows unit_name_index writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "unit_name_index: %s the unit walks of 0x2CE9D0 with a set of names per call",
        g_verifyOnly ? "checking" : "replacing");
    return true;
}

void ReportUnitNameIndex() {
    if (g_dir != nullptr) WriteFile();
}

}  // namespace sb
