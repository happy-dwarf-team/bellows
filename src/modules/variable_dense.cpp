// variable_dense_probe (a prototype value of variable_read, off by default): a probe of a dense store for the
// provinces' script variables. It answers the hot reads from per-province arrays indexed by a name id instead of the
// game's hash and bucket walk 0x1FD1A0, to measure whether such a store makes the variable-heavy days of a mod
// (MEIOU and Taxes' 2 January census) faster. The game's maps stay the record: every value the probe answers is
// also in the game's node.
//
// - Ids: one per distinct name; a script node's name (its std::string member) is mapped to its id once, by the
//   string's address and bytes (variable_dense_core.hpp).
// - Arrays: one per province of the game state's province array, filled from the province's map at the first frame
//   after a save is loaded (and again for a province whose map the game clears), then kept in step with every store
//   of 0xD7C450 into a province's map on the main thread. A store on another thread, a new province array or a session
//   change drops every array.
// - Reads answered: variable_read's read for a scope (0xD7CE90 at trigger depth 0, a province's map) and the seven
//   arithmetic variable effects' walks (0x6636D0, 0x663C40, 0x6641B0, 0x664740, 0x664D30, 0x665340, 0x665B60), whose
//   only use of the found node is its value at +0x30: the redirected walk answers with the array slot as that node.
//   Their stores still go through 0xD7C450. variable_op, which writes the walk's node itself, must be off.
// - Main thread only; other maps (countries, a trigger's local sets) and other threads keep the game's walk.
//
// The check: with variable_read's check on, every answer is compared with the game's walk and the game's answer is
// returned; in "on" every 1024th answer is, and the first difference turns the probe off for good. The counters go to
// variable_dense.tsv in the data directory every 5 s.
#include "modules.hpp"
#include "../file_write.hpp"
#include "variable_dense_core.hpp"

#include <anvil/anvil_game.h>

#include <array>
#include <exception>
#include <sstream>
#include <string>

namespace {

using FindFn = void** (*)(void* map, void** out, const void* name, std::uint64_t hash);
using SetFn = void (*)(void* vars, const void* name, const std::int32_t* value);
using ClearFn = void (*)(void* map);

constexpr int kSites = 7;
const char* const kSiteNames[kSites] = {"change", "subtract", "multiply", "divide", "round", "sqrt", "modulo"};
std::array<anvil::FunctionHook<void**(void*, void**, const void*, std::uint64_t)>, kSites> g_sites;
std::array<FindFn, kSites> g_next{};
anvil::HookOf<sym::variable_set> g_setHook;
SetFn g_set = nullptr;
anvil::HookOf<sym::variable_map_clear> g_clearHook;
ClearFn g_clear = nullptr;

bool g_wanted = false;
bool g_installed = false;
bool g_verifyOnly = false;
volatile LONG g_active = 0;
volatile DWORD g_mainThread = 0;
volatile LONG g_dropAll = 0;  // a session change or another thread's store or clear: every array goes
volatile LONG g_fillAll = 0;  // a session started: fill every province at the next frame

const unsigned char* const* g_gameState = nullptr;
std::size_t g_beginOffset = 0, g_endOffset = 0, g_provinceSize = 0, g_mapOffset = 0;
std::uintptr_t g_begin = 0, g_end = 0;

sb::vd::Names* g_names = nullptr;
sb::vd::StringIds* g_ids = nullptr;
sb::vd::Store* g_store = nullptr;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

// The main thread's counters: plain words, read whole (and racily) by the writer thread.
struct Counters {
    std::uint64_t walks = 0, scopeReads = 0, absent = 0, otherMaps = 0, unsupported = 0, checks = 0, checkSequence = 0,
                  writes = 0, otherWrites = 0, fills = 0, fillTicks = 0, eagerFills = 0, eagerTicks = 0, nameMisses = 0,
                  drops = 0, dropAlls = 0;
    std::array<std::uint64_t, kSites> sites{};
};
Counters g_c;
volatile LONG64 g_differences = 0, g_foreign = 0;
LONG64 g_frequency = 1;

std::uint64_t Ticks() noexcept {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<std::uint64_t>(t.QuadPart);
}

void Difference() {
    InterlockedIncrement64(&g_differences);
    if (!g_verifyOnly && InterlockedExchange(&g_active, 0) == 1)
        sb::Log(ANVIL_LOG_WARNING, "variable_dense_probe: an answer differed from the game's; probe off");
}

// The province array as the game state has it now; a new array, a session change or another thread's store drops
// every copy. False without provinces.
bool Sync() {
    const unsigned char* gs = *g_gameState;
    if (gs == nullptr) return false;
    const auto begin = sb::Read<std::uintptr_t>(gs, g_beginOffset);
    const auto end = sb::Read<std::uintptr_t>(gs, g_endOffset);
    if (begin != g_begin || end != g_end || g_dropAll != 0) {
        InterlockedExchange(&g_dropAll, 0);
        g_begin = begin;
        g_end = end;
        g_store->Reset(end > begin ? (end - begin) / g_provinceSize : 0);
        ++g_c.dropAlls;
    }
    return begin < end;
}

std::int64_t ProvinceOf(const void* map) noexcept {
    return sb::vd::ProvinceOfMap(reinterpret_cast<std::uintptr_t>(map), g_begin, g_end, g_provinceSize, g_mapOffset);
}

bool Filled(std::size_t p, const void* map) {
    const auto state = g_store->StateOf(p);
    if (state == sb::vd::Store::kFilled) return true;
    if (state == sb::vd::Store::kUnsupported) return false;
    const std::uint64_t t0 = Ticks();
    const bool ok = g_store->Fill(p, map, *g_names);
    g_c.fillTicks += Ticks() - t0;
    ++g_c.fills;
    return ok;
}

std::uint32_t NameId(const void* name) {
    std::uint32_t id = g_ids->Find(name);
    if (id == 0) {
        id = g_names->Get(sb::vd::StringView(name));
        g_ids->Put(name, id, g_names->View(id).data());
        ++g_c.nameMisses;
    }
    return id;
}

bool OnMain() noexcept { return g_active != 0 && GetCurrentThreadId() == g_mainThread; }

// A redirected walk of an arithmetic effect: the array slot as the found node (the effect reads only +0x30), null
// when the province has no such variable.
void** Walk(int site, void* map, void** out, const void* name, std::uint64_t hash) {
    const FindFn next = g_next[site];
    if (!OnMain()) return next(map, out, name, hash);
    ++g_c.sites[site];
    const std::int64_t p = Sync() ? ProvinceOf(map) : -1;
    if (p < 0) {
        ++g_c.otherMaps;
        return next(map, out, name, hash);
    }
    if (!Filled(static_cast<std::size_t>(p), map)) {
        ++g_c.unsupported;
        return next(map, out, name, hash);
    }
    const std::int32_t* slot = g_store->Slot(static_cast<std::size_t>(p), NameId(name));
    if (g_verifyOnly || (++g_c.checkSequence & 1023) == 0) {
        ++g_c.checks;
        void** result = next(map, out, name, hash);
        void* node = result[1];
        const void* head = sb::Read<void*>(map, sb::vd::kMapHead);
        const std::int32_t game = node != nullptr && node != head ? sb::Read<std::int32_t>(node, sb::vd::kNodeValue)
                                                                  : sb::vd::kAbsent;
        if (game != (slot != nullptr ? *slot : sb::vd::kAbsent)) Difference();
        return result;
    }
    ++g_c.walks;
    if (slot == nullptr) ++g_c.absent;
    out[0] = nullptr;
    out[1] = slot != nullptr ? const_cast<unsigned char*>(reinterpret_cast<const unsigned char*>(slot) - sb::vd::kNodeValue)
                             : nullptr;
    return out;
}

template <int I> void** SiteDetour(void* map, void** out, const void* name, std::uint64_t hash) {
    return Walk(I, map, out, name, hash);
}

// 0xD7C450, a store by name: the game's first, then the same value into a filled province's array.
void SetDetour(void* vars, const void* name, const std::int32_t* value) {
    g_set(vars, name, value);
    if (g_active == 0 || g_mainThread == 0) return;
    const void* map = static_cast<const unsigned char*>(vars) + sb::vd::kMap;
    if (GetCurrentThreadId() != g_mainThread) {
        if (ProvinceOf(map) >= 0) {
            InterlockedIncrement64(&g_foreign);
            InterlockedExchange(&g_dropAll, 1);
        }
        return;
    }
    if (!Sync()) return;
    const std::int64_t p = ProvinceOf(map);
    if (p < 0) {
        ++g_c.otherWrites;
        return;
    }
    if (g_store->StateOf(static_cast<std::size_t>(p)) != sb::vd::Store::kFilled) return;
    ++g_c.writes;
    g_store->Write(static_cast<std::size_t>(p), NameId(name), *value);
}

// 0x417110, the clear of a string-keyed map (29 map types share it): a province's array goes with its nodes.
void ClearDetour(void* map) {
    if (g_active != 0 && g_mainThread != 0 && ProvinceOf(map) >= 0) {
        if (GetCurrentThreadId() == g_mainThread && Sync()) {
            const std::int64_t p = ProvinceOf(map);
            if (p >= 0) {
                g_store->Drop(static_cast<std::size_t>(p));
                ++g_c.drops;
            }
        } else {
            InterlockedIncrement64(&g_foreign);
            InterlockedExchange(&g_dropAll, 1);
        }
    }
    g_clear(map);
}

// The first frame after a session starts fills every province (outside the days the probe is measured on).
void OnFrame() {
    if (g_mainThread == 0)
        InterlockedExchange(reinterpret_cast<volatile LONG*>(&g_mainThread), static_cast<LONG>(GetCurrentThreadId()));
    if (g_fillAll == 0 || !OnMain()) return;
    InterlockedExchange(&g_fillAll, 0);
    if (!Sync()) return;
    const std::uint64_t t0 = Ticks();
    for (std::size_t p = 0; p < g_store->Provinces(); ++p) {
        const void* map = reinterpret_cast<const void*>(g_begin + p * g_provinceSize + g_mapOffset);
        if (g_store->StateOf(p) == sb::vd::Store::kEmpty) Filled(p, map);
    }
    g_c.eagerTicks += Ticks() - t0;
    ++g_c.eagerFills;
}

double Ms(std::uint64_t ticks) { return static_cast<double>(ticks) * 1000.0 / static_cast<double>(g_frequency); }

void WriteFile() {
    const Counters c = g_c;
    try {
        std::ostringstream out;
        out << "mode\tactive\twalks\tscope_reads\tabsent\tchecks\tdifferences\tother_maps\tunsupported\twrites\t"
               "other_writes\tforeign\tfills\tfill_ms\teager_fills\teager_ms\tnames\tname_misses\tbytes\tdrops\tdrop_alls";
        for (const char* site : kSiteNames) out << "\t" << site;
        out << "\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << g_active << "\t" << c.walks << "\t" << c.scopeReads << "\t"
            << c.absent << "\t" << c.checks << "\t" << g_differences << "\t" << c.otherMaps << "\t" << c.unsupported
            << "\t" << c.writes << "\t" << c.otherWrites << "\t" << g_foreign << "\t" << c.fills << "\t"
            << Ms(c.fillTicks) << "\t" << c.eagerFills << "\t" << Ms(c.eagerTicks) << "\t" << g_names->Count() << "\t"
            << c.nameMisses << "\t" << g_store->Bytes() << "\t" << c.drops << "\t" << c.dropAlls;
        for (const std::uint64_t calls : c.sites) out << "\t" << calls;
        out << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\variable_dense.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    std::uint64_t written = ~std::uint64_t{0};
    for (;;) {
        Sleep(kWriteEveryMs);
        const std::uint64_t now = g_c.walks + g_c.scopeReads + g_c.checks + g_c.writes + g_c.fills;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

void SetVariableDenseProbe(bool on) { g_wanted = on; }
bool VariableDenseProbeWanted() { return g_wanted; }

bool DenseScopeRead(const void* vars, const void* name, std::int32_t* value) {
    if (!OnMain()) return false;
    const void* map = static_cast<const unsigned char*>(vars) + vd::kMap;
    const std::int64_t p = Sync() ? ProvinceOf(map) : -1;
    if (p < 0 || !Filled(static_cast<std::size_t>(p), map)) return false;
    ++g_c.scopeReads;
    const std::int32_t v = g_store->Read(static_cast<std::size_t>(p), NameId(name));
    if (v == vd::kAbsent) ++g_c.absent;
    *value = v == vd::kAbsent ? 0 : v;
    return true;
}

void NoteDenseDifference() { Difference(); }

bool InstallVariableDense(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off || g_installed) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_names = new vd::Names();
        g_ids = new vd::StringIds();
        g_store = new vd::Store();
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        g_frequency = f.QuadPart > 0 ? f.QuadPart : 1;
        g_gameState = host.data(sym::owner_game_state);
        const auto owner = [&](const char* n) { return static_cast<std::size_t>(host.value(sym::variable_read_owner, n)); };
        g_beginOffset = owner("provinces_offset");
        g_provinceSize = owner("province_size");
        g_mapOffset = owner("province_variables_offset") + vd::kMap;
        g_endOffset = static_cast<std::size_t>(host.value(sym::province_range, "provinces_end_offset"));
        Undo undo;
        const auto site = [&](auto call, int i, auto detour) {
            host.redirect(g_sites[i], call, detour);
            undo.add(g_sites[i]);
            g_next[i] = g_sites[i].next_pointer();
        };
        site(sym::variable_find_change, 0, &SiteDetour<0>);
        site(sym::variable_find_subtract, 1, &SiteDetour<1>);
        site(sym::variable_find_multiply, 2, &SiteDetour<2>);
        site(sym::variable_find_divide, 3, &SiteDetour<3>);
        site(sym::variable_find_round, 4, &SiteDetour<4>);
        site(sym::variable_find_sqrt, 5, &SiteDetour<5>);
        site(sym::variable_find_modulo, 6, &SiteDetour<6>);
        host.hook(g_setHook, sym::variable_set, &SetDetour);
        undo.add(g_setHook);
        g_set = g_setHook.next_pointer();
        host.hook(g_clearHook, sym::variable_map_clear, &ClearDetour);
        undo.add(g_clearHook);
        g_clear = g_clearHook.next_pointer();
        host.subscribe(ANVIL_GAME_EVENT_FRAME, [] { OnFrame(); });
        undo.keep();
    } catch (const std::exception& e) {
        Log(ANVIL_LOG_WARNING, "variable_dense_probe: %s; probe off", e.what());
        return false;
    } catch (...) {
        Log(ANVIL_LOG_WARNING, "variable_dense_probe: could not install; probe off");
        return false;
    }
    g_installed = true;
    InterlockedExchange(&g_fillAll, 1);
    InterlockedExchange(&g_active, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows variable_dense writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "variable_dense_probe: %s province variable reads from dense arrays",
        g_verifyOnly ? "checking" : "answering");
    return true;
}

void NoteVariableDenseSession() noexcept {
    if (!g_installed) return;
    InterlockedExchange(&g_dropAll, 1);
    InterlockedExchange(&g_fillAll, 1);
}

void ReportVariableDense() {
    if (g_installed) WriteFile();
}

}  // namespace sb
