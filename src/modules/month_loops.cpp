// month_loops (prototype, off by default): three loops of the monthly update that do nothing on most calls
// (month_loops_core.hpp has what each does).
//
// A mid hook at the start of each loop answers it:
// - n6 (0x2F73C5) and n7 (0x2F60F1), when the list the loop's every call searches is empty: the module writes what
//   the loop would leave (its iterators in their stack slots, rsi, rdi, rbx and the volatile registers as the last
//   helper call leaves them) and resumes after the loop (0x2F75C8, 0x2F614F). A country with a list goes the
//   game's way.
// - post (0x75DD79): the module makes the loop's copies with the second vector's tag indices read once, sets rbx,
//   rdi, r9, r10 and r11 as the loop leaves them (rax, rcx, rdx and r8 are dead there: the next reads of them come
//   after calls of functions that take only `this`) and resumes at 0x75DE0F.
//
// "verify" (month_loops_check) lets the game run every loop it would answer and compares at the loop's end:
// - n6 and n7: every register and stack slot the module would write, with the game's;
// - post: the module's set of copied objects with a copy of the game's loop as it is, and with the game itself:
//   before the game's loop runs, the module sets byte +0x25 of each object of its set to something other than
//   +0x24, and afterwards every one must hold +0x24 again (one the game did not copy gets its old byte back and
//   counts as a mismatch).
// "on" checks every 256th n6 and n7 call it would answer and every 12th post call (once a year) the same way and,
// after a mismatch, leaves all three loops to the game. A background thread writes the counters every 5 s to
// month_loops.tsv in the data directory. The monthly update runs these loops on one thread, so the pending checks
// are plain.
#include "modules.hpp"
#include "month_loops_core.hpp"
#include "../file_write.hpp"

#include <sstream>
#include <string>
#include <vector>

extern "C" {
// requests = loop entries, hits = loops answered by the module, verifications = loops compared,
// mismatches = compared loops that differed, cacheDisabled = 1 after a mismatch in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_MonthLoopsStats = SB_STATS_INIT;
}

namespace {

namespace ml = sb::month_loops;

enum Site { kN6, kN7, kPost, kSites };
constexpr const char* kSiteNames[kSites] = {"n6", "n7", "post"};
constexpr std::uint32_t kCheckEvery[kSites] = {256, 256, 12};
constexpr LONG64 kLogged = 8;
constexpr DWORD kWriteEveryMs = 5000;

struct Counters {
    LONG64 calls = 0, answered = 0, checked = 0, mismatches = 0;
    LONG64 ticks = 0;  // time in the module's answers and checks
};
Counters g_sites[kSites];
std::uint32_t g_turn[kSites] = {};

anvil::Change g_n6, g_n6Exit, g_n7, g_n7Exit, g_post, g_postExit;
std::uintptr_t g_n6After = 0, g_n7After = 0, g_postAfter = 0;
const unsigned char* const* g_countryDb = nullptr;
const unsigned char* const* g_state = nullptr;
ml::Layout g_layout;
bool g_verifyOnly = false;
volatile LONG g_disabled = 0;
std::wstring* g_dir = nullptr;

template <class T> void Put(std::uintptr_t address, T value) noexcept {
    std::memcpy(reinterpret_cast<void*>(address), &value, sizeof(value));
}
template <class T> T Get(std::uintptr_t address) noexcept {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(address), sizeof(v));
    return v;
}

// A register or 8-byte stack slot the module would write, with its value.
struct Expect {
    enum Where : std::uint8_t { kReg, kMem } where;
    const char* name;
    std::size_t reg;  // offset in AnvilCpuContext
    std::uintptr_t address;
    std::uint64_t value;
};
constexpr std::size_t kMaxExpect = 16;

struct Pending {
    bool armed = false;
    std::size_t n = 0;
    Expect e[kMaxExpect];
    void Reg(const char* name, std::size_t offset, std::uint64_t v) noexcept { e[n++] = {Expect::kReg, name, offset, 0, v}; }
    void Mem(const char* name, std::uintptr_t a, std::uint64_t v) noexcept { e[n++] = {Expect::kMem, name, 0, a, v}; }
};
Pending g_pending[2];  // n6, n7

#define ML_REG(field) offsetof(AnvilCpuContext, field)

// The post loop's check: the objects of the module's set, with their byte +0x25 before the game's loop.
struct PostCheck {
    bool armed = false;
    ml::PostExit exit;
    std::vector<unsigned char*> objects;
    std::vector<unsigned char> before;
    std::vector<std::int64_t> index;
};
PostCheck* g_postCheck = nullptr;
ml::PostScratch* g_scratch = nullptr;

void Disable() noexcept {
    if (!g_verifyOnly && InterlockedExchange(&g_disabled, 1) == 0) {
        InterlockedExchange(&EU4SB_MonthLoopsStats.cacheDisabled, 1);
    }
}

void Mismatch(Site site, const char* what) {
    Counters& c = g_sites[site];
    ++c.mismatches;
    InterlockedIncrement64(&EU4SB_MonthLoopsStats.mismatches);
    if (c.mismatches <= kLogged) {
        sb::Log(ANVIL_LOG_WARNING, "month_loops: %s: %s differs from the game's%s", kSiteNames[site], what,
                g_verifyOnly ? "" : "; the loops are the game's from now on");
    }
    Disable();
}

// True when this call is checked rather than answered.
bool CheckThis(Site site) noexcept {
    if (g_verifyOnly) return true;
    if (++g_turn[site] < kCheckEvery[site]) return false;
    g_turn[site] = 0;
    return true;
}

void Answer(anvil::Cpu& cpu, Site site, const Pending& p, std::uintptr_t after) noexcept {
    for (std::size_t i = 0; i < p.n; ++i) {
        const Expect& e = p.e[i];
        if (e.where == Expect::kReg) {
            Put<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&cpu) + e.reg, e.value);
        } else {
            Put<std::uint64_t>(e.address, e.value);
        }
    }
    ++g_sites[site].answered;
    cpu.rip = after;
}

void CompareAtExit(anvil::Cpu& cpu, Site site, Pending& p) {
    if (!p.armed) return;
    p.armed = false;
    sb::ScopedTicks t(&g_sites[site].ticks);
    ++g_sites[site].checked;
    InterlockedIncrement64(&EU4SB_MonthLoopsStats.verifications);
    for (std::size_t i = 0; i < p.n; ++i) {
        const Expect& e = p.e[i];
        const std::uint64_t seen = e.where == Expect::kReg
                                       ? Get<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&cpu) + e.reg)
                                       : Get<std::uint64_t>(e.address);
        if (seen != e.value) {
            Mismatch(site, e.name);
            return;
        }
    }
}

// 0x2F73C5, the start of the n6 loop: r12 = the country, [rbp-0x10] = the country vector.
void AtN6(anvil::Cpu& cpu) {
    Counters& c = g_sites[kN6];
    ++c.calls;
    g_pending[0].armed = false;
    if (g_disabled != 0) return;
    const auto* country = reinterpret_cast<const unsigned char*>(cpu.r12);
    if (!ml::N6Empty(country, g_layout)) return;
    sb::ScopedTicks t(&c.ticks);
    const auto* vec = reinterpret_cast<const unsigned char*>(Get<std::uintptr_t>(cpu.rbp - 0x10));
    const ml::N6Exit x = ml::N6(vec);
    Pending& p = g_pending[0];
    p.n = 0;
    p.Mem("[rbp+0x278]", cpu.rbp + 0x278, x.begin);
    p.Mem("[rbp+0xB0]", cpu.rbp + 0xB0, x.end);
    p.Mem("[rbp+0xB8]", cpu.rbp + 0xB8, x.vec);
    p.Mem("[rbp+0xA0]", cpu.rbp + 0xA0, x.end);
    p.Mem("[rbp+0xA8]", cpu.rbp + 0xA8, x.vec);
    p.Mem("[rbp+0x18]", cpu.rbp + 0x18, x.lastTag);
    p.Reg("rsi", ML_REG(rsi), x.vec);
    p.Reg("rdi", ML_REG(rdi), x.end);
    p.Reg("rax", ML_REG(rax), x.vec);
    p.Reg("rcx", ML_REG(rcx), cpu.rbp + 0xB0);
    p.Reg("rdx", ML_REG(rdx), cpu.rbp + 0xA0);
    if (x.any) {
        p.Mem("[rbp-0x70]", cpu.rbp - 0x70, 0);
        p.Reg("r8", ML_REG(r8), ml::At<std::uint64_t>(country, g_layout.n6List + g_layout.listItems));
    }
    if (CheckThis(kN6)) {
        p.armed = true;
        return;
    }
    Answer(cpu, kN6, p, g_n6After);
}

// 0x2F60F1, the start of the n7 loop: rsi = the country vector, [r13] = the country's tag, [rsp+0x60] = begin.
void AtN7(anvil::Cpu& cpu) {
    Counters& c = g_sites[kN7];
    ++c.calls;
    g_pending[1].armed = false;
    if (g_disabled != 0) return;
    const std::uint64_t tag = Get<std::uint64_t>(cpu.r13);
    const unsigned char* country = ml::N7Country(*g_countryDb, tag, g_layout);
    if (country == nullptr || !ml::N7Empty(country, g_layout)) return;
    sb::ScopedTicks t(&c.ticks);
    const auto* vec = reinterpret_cast<const unsigned char*>(cpu.rsi);
    const ml::N6Exit x = ml::N6(vec);  // the same vector walk
    Pending& p = g_pending[1];
    p.n = 0;
    p.Mem("[rsp+0x60]", cpu.rsp + 0x60, x.end);
    p.Mem("[rsp+0x68]", cpu.rsp + 0x68, x.vec);
    p.Mem("[rsp+0x70]", cpu.rsp + 0x70, x.end);
    p.Mem("[rsp+0x78]", cpu.rsp + 0x78, x.vec);
    p.Reg("rbx", ML_REG(rbx), x.end);
    p.Reg("rax", ML_REG(rax), x.vec);
    p.Reg("rcx", ML_REG(rcx), cpu.rsp + 0x60);
    p.Reg("rdx", ML_REG(rdx), cpu.rsp + 0x70);
    if (x.any) {
        p.Reg("r8", ML_REG(r8), ml::At<std::uint64_t>(country, g_layout.n7Items));
        p.Reg("r9", ML_REG(r9), static_cast<std::uint64_t>(ml::TagIndex(tag)));
        p.Reg("r10", ML_REG(r10), reinterpret_cast<std::uintptr_t>(country));
    }
    if (CheckThis(kN7)) {
        p.armed = true;
        return;
    }
    Answer(cpu, kN7, p, g_n7After);
}

// 0x75DD79, before the post loop: r15 = the game state whose first vector the loop walks.
void AtPost(anvil::Cpu& cpu) {
    Counters& c = g_sites[kPost];
    ++c.calls;
    PostCheck& chk = *g_postCheck;
    chk.armed = false;
    if (g_disabled != 0) return;
    sb::ScopedTicks t(&c.ticks);
    const auto* first = reinterpret_cast<const unsigned char*>(cpu.r15);
    const unsigned char* state = *g_state;
    if (!CheckThis(kPost)) {
        ml::PostExit out;
        if (!ml::Post(first, state, *g_scratch, out, [](unsigned char* o) { o[ml::kTo] = o[ml::kFrom]; })) return;
        cpu.r14 = ml::At<std::uint64_t>(first, ml::kVecEnd);
        cpu.rbx = out.rbx;
        cpu.rdi = reinterpret_cast<std::uintptr_t>(state);
        if (out.ran) {
            cpu.r9 = out.r9;
            cpu.r10 = out.r10;
            cpu.r11 = out.r11;
        }
        ++c.answered;
        cpu.rip = g_postAfter;
        return;
    }
    // The check: the module's set against a copy of the game's loop, then against the game itself.
    ++c.checked;
    InterlockedIncrement64(&EU4SB_MonthLoopsStats.verifications);
    std::vector<unsigned char*> mine, game;
    const bool ok = ml::Post(first, state, *g_scratch, chk.exit, [&](unsigned char* o) { mine.push_back(o); });
    const bool okGame = ml::PostAsGame(first, state, [&](unsigned char* o) { game.push_back(o); });
    if (ok != okGame) {
        Mismatch(kPost, "the end of the loop");
        return;
    }
    if (!ok) return;
    ml::Unique(mine);
    ml::Unique(game);
    if (mine != game) {
        Mismatch(kPost, "the set of copied objects");
        return;
    }
    chk.objects = std::move(mine);
    chk.index = g_scratch->index;
    chk.before.resize(chk.objects.size());
    for (std::size_t i = 0; i < chk.objects.size(); ++i) {
        unsigned char* o = chk.objects[i];
        chk.before[i] = o[ml::kTo];
        o[ml::kTo] = static_cast<unsigned char>(o[ml::kFrom] ^ 0xFF);
    }
    chk.armed = true;
}

// 0x75DE0F, after the post loop.
void AtPostExit(anvil::Cpu& cpu) {
    PostCheck& chk = *g_postCheck;
    if (!chk.armed) return;
    chk.armed = false;
    sb::ScopedTicks t(&g_sites[kPost].ticks);
    bool same = true;
    for (std::size_t i = 0; i < chk.objects.size(); ++i) {
        unsigned char* o = chk.objects[i];
        if (o[ml::kTo] != o[ml::kFrom]) {
            o[ml::kTo] = chk.before[i];  // not the game's copy: its own byte back
            same = false;
        }
    }
    if (!same) {
        Mismatch(kPost, "a copy");
        return;
    }
    if (cpu.rbx != chk.exit.rbx || cpu.rdi != reinterpret_cast<std::uintptr_t>(*g_state)) {
        Mismatch(kPost, "rbx or rdi");
        return;
    }
    if (chk.exit.ran && (cpu.r9 != chk.exit.r9 || cpu.r10 != chk.exit.r10 || cpu.r11 != chk.exit.r11)) {
        Mismatch(kPost, "r9, r10 or r11");
        return;
    }
    // The tag indices the module reads once must not change while the game's loop runs.
    const auto* state = *g_state;
    std::size_t k = 0;
    for (auto b = ml::At<const unsigned char* const*>(state, ml::kVecBegin);
         b != ml::At<const unsigned char* const*>(state, ml::kVecEnd); ++b, ++k) {
        if (k >= chk.index.size() || chk.index[k] != ml::TagIndex(ml::At<std::uint64_t>(*b, ml::kTag))) {
            Mismatch(kPost, "a tag index");
            return;
        }
    }
    if (k != chk.index.size()) Mismatch(kPost, "the second vector");
}

void WriteFile() {
    try {
        const double ms = sb::TicksToMs(1);
        std::ostringstream out;
        out << "mode\tsite\tcalls\tanswered\tchecked\tmismatches\tdisabled\tms\n";
        const char* mode = g_verifyOnly ? "verify" : "on";
        for (int s = 0; s < kSites; ++s) {
            const Counters& c = g_sites[s];
            out << mode << "\t" << kSiteNames[s] << "\t" << c.calls << "\t" << c.answered << "\t" << c.checked << "\t"
                << c.mismatches << "\t" << g_disabled << "\t" << c.ticks * ms << "\n";
        }
        sb::ReplaceFileWith(*g_dir + L"\\month_loops.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        LONG64 calls = 0, answered = 0;
        for (const Counters& c : g_sites) {
            calls += c.calls;
            answered += c.answered;
        }
        if (calls == written) continue;
        written = calls;
        InterlockedExchange64(&EU4SB_MonthLoopsStats.requests, calls);
        InterlockedExchange64(&EU4SB_MonthLoopsStats.hits, answered);
        InterlockedExchange64(&EU4SB_MonthLoopsStats.misses, calls - answered);
        WriteFile();
    }
}

}  // namespace

namespace sb {

bool InstallMonthLoops(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_postCheck = new PostCheck();
        g_scratch = new ml::PostScratch();
    } catch (...) {
        return false;
    }
    const auto value = [&](const auto& symbol, const char* name) {
        return static_cast<std::size_t>(host.value(symbol, name));
    };
    g_layout.n6List = value(sym::month_n6_loop, "list_offset");
    g_layout.listItems = value(sym::month_n6_find, "items_offset");
    g_layout.listCount = value(sym::month_n6_find, "count_offset");
    g_layout.countryList = value(sym::month_n7_lookup, "country_list_offset");
    g_layout.n7Items = value(sym::month_n7_lookup, "items_offset");
    g_layout.n7Count = value(sym::month_n7_lookup, "count_offset");
    g_countryDb = host.data(sym::month_country_db);
    g_state = host.data(sym::month_game_state);
    // The pinned code the module stands for, and where it resumes.
    for (void* a : {host.address(sym::month_n7_setup), host.address(sym::month_n7_loop),
                    host.address(sym::month_n6_loop), host.address(sym::month_post_loop),
                    host.address(sym::month_n7_lookup), host.address(sym::month_n6_find)}) {
        if (a == nullptr) return false;
    }
    g_n6After = reinterpret_cast<std::uintptr_t>(host.address(sym::month_n6_exit));
    g_n7After = reinterpret_cast<std::uintptr_t>(host.address(sym::month_n7_exit));
    g_postAfter = reinterpret_cast<std::uintptr_t>(host.address(sym::month_post_exit));
    if (g_n6After == 0 || g_n7After == 0 || g_postAfter == 0 || g_countryDb == nullptr || g_state == nullptr) {
        return false;
    }
    Undo undo;
    g_n6 = host.mid_hook(sym::month_n6_site, &AtN6);
    undo.add(g_n6);
    g_n6Exit = host.mid_hook(sym::month_n6_exit, [](anvil::Cpu& cpu) { CompareAtExit(cpu, kN6, g_pending[0]); });
    undo.add(g_n6Exit);
    g_n7 = host.mid_hook(sym::month_n7_site, &AtN7);
    undo.add(g_n7);
    g_n7Exit = host.mid_hook(sym::month_n7_exit, [](anvil::Cpu& cpu) { CompareAtExit(cpu, kN7, g_pending[1]); });
    undo.add(g_n7Exit);
    g_post = host.mid_hook(sym::month_post_site, &AtPost);
    undo.add(g_post);
    g_postExit = host.mid_hook(sym::month_post_exit, &AtPostExit);
    undo.add(g_postExit);
    undo.keep();
    InterlockedExchange(&EU4SB_MonthLoopsStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_MonthLoopsStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows month_loops writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "month_loops: %s three monthly loops that do nothing on most calls",
        g_verifyOnly ? "checking" : "answering");
    return true;
}

}  // namespace sb
