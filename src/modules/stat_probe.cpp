// Diagnostic (off by default): which file attribute queries still reach the system, with the other modules'
// answers in place.
//
// Hooks PhysFS's platform stat 0x1A061D0 at its entry and replaces eu4.exe's imports of GetFileAttributesExW and
// GetFileAttributesA, only to count and call on. verifypath_listing and listing_lookup answer some stat calls at
// their call sites before they reach 0x1A061D0, and attr_cache (when on) answers attribute queries in its own
// import link, which sits outside this one, so what this probe counts is what the game still pays.
//
// Each stat call is keyed by the three return addresses above it (the stat's caller, its caller, and the next),
// read with a short stack walk (up to 10 frames) before the timed call, so its time does not include the walk.
// When the frames run out or the walk stops (a frame without unwind data), the key is shorter ("-" for the rest).
// An import call is keyed by its own return address when that is in eu4.exe (the game called it, PhysFS's stat
// among them), and walks the stack only when a Bellows link passed it on, so the stat's time holds only a few
// counter updates of the import link nested in it. Per key and phase: calls,
// failures (rc 0) and time. Phases: "start" until the main menu is up, "menu_load" from then until the first
// session starts (the "Continue" or a loaded save), "game" while a session runs, "reload" after a session ended
// until the next one starts. The import calls are counted per phase and return address.
//
// The game is usually closed without a clean exit, so a background thread writes stat_probe*.tsv every 5 s.
#include "modules.hpp"
#include "../file_write.hpp"

#include <intrin.h>

#include <sstream>
#include <string>

extern "C" {
// requests = stat calls, hits = attribute import calls, misses = stat failures, mode = 1 on.
__declspec(dllexport) sb::Stats EU4SB_StatProbeStats = SB_STATS_INIT;
}

namespace {

constexpr DWORD kWriteEveryMs = 5000;
enum Phase : int { kStart, kMenuLoad, kGame, kReload, kPhases };
const char* const kPhaseNames[kPhases] = {"start", "menu_load", "game", "reload"};

using StatFn = int (*)(const char* path, void* stat, int follow);
anvil::HookOf<sym::physfs_platform_stat> g_statHook;
StatFn g_stat = nullptr;
anvil::FunctionHook<BOOL(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID)> g_exWHook;
anvil::FunctionHook<DWORD(LPCSTR)> g_aHook;
BOOL(WINAPI* g_exW)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID) = nullptr;
DWORD(WINAPI* g_a)(LPCSTR) = nullptr;

std::uintptr_t g_imageBase = 0, g_imageEnd = 0;
volatile LONG g_active = 0;
volatile LONG g_session = 0;  // 0 none yet, 1 running, 2 ended
volatile LONG g_dirty = 0;
std::wstring* g_dir = nullptr;

int CurrentPhase() noexcept {
    if (!sb::ReadyReached()) return kStart;
    switch (g_session) {
        case 0: return kMenuLoad;
        case 1: return kGame;
        default: return kReload;
    }
}

std::uint32_t Rva(void* address) noexcept {
    const auto a = reinterpret_cast<std::uintptr_t>(address);
    return a >= g_imageBase && a < g_imageEnd ? static_cast<std::uint32_t>(a - g_imageBase) : 0;
}

// A hash table of up to three return addresses, per phase.
struct Key {
    std::uint32_t r[3];
};
struct Cell {
    volatile LONG64 used = 0;  // 1 once the key is written
    Key key{};
    volatile LONG64 calls[kPhases] = {}, fails[kPhases] = {}, ticks[kPhases] = {};
};
constexpr int kStatCells = 4096;
constexpr int kImportCells = 1024;
Cell* g_statCells = nullptr;
Cell* g_importCells = nullptr;  // r[0] = return address, r[1] = 0 for ExW, 1 for A
volatile LONG64 g_overflow = 0;
volatile LONG64 g_statTotal[kPhases], g_statFails[kPhases], g_importTotal[kPhases][2];

Cell* Find(Cell* cells, int size, const Key& key) noexcept {
    std::uint64_t h = 1469598103934665603ull;
    for (std::uint32_t v : key.r) h = (h ^ v) * 1099511628211ull;
    for (int probe = 0, slot = static_cast<int>(h % static_cast<std::uint64_t>(size)); probe < size;
         ++probe, slot = (slot + 1) % size) {
        Cell& c = cells[slot];
        if (c.used == 2 && std::memcmp(&c.key, &key, sizeof key) == 0) return &c;
        if (c.used == 0 && InterlockedCompareExchange64(&c.used, 1, 0) == 0) {
            c.key = key;
            InterlockedExchange64(&c.used, 2);
            return &c;
        }
        while (c.used == 1) YieldProcessor();  // another thread is writing this key
        if (std::memcmp(&c.key, &key, sizeof key) == 0) return &c;
    }
    return nullptr;
}

// The first `want` return addresses on this thread's stack that are inside eu4.exe. Frames in other modules are
// skipped: this probe's own, and Bellows' links that pass a call on (attr_cache's import link outside this one,
// the call-site redirects of verifypath_listing and listing_lookup), so the key names the game's callers.
void ImageCallers(std::uint32_t* out, int want, void* fallback) noexcept {
    void* frames[10] = {};
    const USHORT n = RtlCaptureStackBackTrace(0, 10, frames, nullptr);
    int k = 0;
    for (USHORT i = 0; i < n && k < want; ++i) {
        if (const std::uint32_t r = Rva(frames[i])) out[k++] = r;
    }
    if (k == 0) out[0] = Rva(fallback);
}

int StatDetour(const char* path, void* stat, int follow) {
    // The hook enters by a jump, so the first frame in the image is the game's call of 0x1A061D0 (or of the
    // Bellows link that passed it on), then its callers.
    Key key{};
    ImageCallers(key.r, 3, _ReturnAddress());
    const LONG64 start = sb::Ticks();
    const int rc = g_stat(path, stat, follow);
    const LONG64 ticks = sb::Ticks() - start;
    const int phase = CurrentPhase();
    InterlockedIncrement64(&g_statTotal[phase]);
    if (rc == 0) InterlockedIncrement64(&g_statFails[phase]);
    if (Cell* c = Find(g_statCells, kStatCells, key)) {
        InterlockedIncrement64(&c->calls[phase]);
        if (rc == 0) InterlockedIncrement64(&c->fails[phase]);
        InterlockedExchangeAdd64(&c->ticks[phase], ticks);
    } else {
        InterlockedIncrement64(&g_overflow);
    }
    InterlockedIncrement64(&EU4SB_StatProbeStats.requests);
    if (rc == 0) InterlockedIncrement64(&EU4SB_StatProbeStats.misses);
    InterlockedExchange(&g_dirty, 1);
    return rc;
}

void NoteImport(int which, void* ret, BOOL ok, LONG64 ticks) noexcept {
    const int phase = CurrentPhase();
    InterlockedIncrement64(&g_importTotal[phase][which]);
    Key key{{Rva(ret), static_cast<std::uint32_t>(which), 0}};
    if (key.r[0] == 0) ImageCallers(key.r, 1, ret);
    if (Cell* c = Find(g_importCells, kImportCells, key)) {
        InterlockedIncrement64(&c->calls[phase]);
        if (!ok) InterlockedIncrement64(&c->fails[phase]);
        InterlockedExchangeAdd64(&c->ticks[phase], ticks);
    } else {
        InterlockedIncrement64(&g_overflow);
    }
    InterlockedIncrement64(&EU4SB_StatProbeStats.hits);
    InterlockedExchange(&g_dirty, 1);
}

BOOL WINAPI ProbeGetFileAttributesExW(LPCWSTR path, GET_FILEEX_INFO_LEVELS level, LPVOID out) {
    void* ret = _ReturnAddress();
    const LONG64 start = sb::Ticks();
    const BOOL ok = g_exW(path, level, out);
    const DWORD error = GetLastError();
    NoteImport(0, ret, ok, sb::Ticks() - start);
    SetLastError(error);
    return ok;
}

DWORD WINAPI ProbeGetFileAttributesA(LPCSTR path) {
    void* ret = _ReturnAddress();
    const LONG64 start = sb::Ticks();
    const DWORD attributes = g_a(path);
    const DWORD error = GetLastError();
    NoteImport(1, ret, attributes != INVALID_FILE_ATTRIBUTES, sb::Ticks() - start);
    SetLastError(error);
    return attributes;
}

std::string Hex(std::uint32_t v) {
    if (v == 0) return "-";
    char text[16];
    std::snprintf(text, sizeof text, "0x%X", v);
    return text;
}

void WriteFiles() {
    try {
        const double ms = sb::TicksToMs(1);
        std::ostringstream stat, imports;
        stat << "phase\tcaller\tcaller2\tcaller3\tcalls\tfails\tms\n";
        for (int p = 0; p < kPhases; ++p) {
            stat << kPhaseNames[p] << "\tall\t\t\t" << g_statTotal[p] << "\t" << g_statFails[p] << "\t\n";
        }
        for (int p = 0; p < kPhases; ++p) {
            for (int i = 0; i < kStatCells; ++i) {
                const Cell& c = g_statCells[i];
                if (c.used != 2 || c.calls[p] == 0) continue;
                stat << kPhaseNames[p] << "\t" << Hex(c.key.r[0]) << "\t" << Hex(c.key.r[1]) << "\t" << Hex(c.key.r[2])
                     << "\t" << c.calls[p] << "\t" << c.fails[p] << "\t" << c.ticks[p] * ms << "\n";
            }
        }
        stat << "overflow\t\t\t\t" << g_overflow << "\t\t\n";
        imports << "phase\tfunction\tcaller\tcalls\tfails\tms\n";
        const char* const kNames[2] = {"GetFileAttributesExW", "GetFileAttributesA"};
        for (int p = 0; p < kPhases; ++p) {
            for (int w = 0; w < 2; ++w) {
                imports << kPhaseNames[p] << "\t" << kNames[w] << "\tall\t" << g_importTotal[p][w] << "\t\t\n";
            }
        }
        for (int p = 0; p < kPhases; ++p) {
            for (int i = 0; i < kImportCells; ++i) {
                const Cell& c = g_importCells[i];
                if (c.used != 2 || c.calls[p] == 0) continue;
                imports << kPhaseNames[p] << "\t" << kNames[c.key.r[1] & 1] << "\t" << Hex(c.key.r[0]) << "\t"
                        << c.calls[p] << "\t" << c.fails[p] << "\t" << c.ticks[p] * ms << "\n";
            }
        }
        sb::ReplaceFileWith(*g_dir + L"\\stat_probe.tsv", stat.str());
        sb::ReplaceFileWith(*g_dir + L"\\stat_probe_imports.tsv", imports.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    for (;;) {
        Sleep(kWriteEveryMs);
        if (InterlockedExchange(&g_dirty, 0) != 0) WriteFiles();
    }
}

}  // namespace

namespace sb {

void NoteStatProbeSession(bool ended) noexcept {
    if (g_active == 0) return;
    InterlockedExchange(&g_session, ended ? 2 : 1);
}

bool InstallStatProbe(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_statCells = new Cell[kStatCells];
        g_importCells = new Cell[kImportCells];
    } catch (...) {
        return false;
    }
    g_imageBase = host.game().image_base;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_imageBase);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_imageBase + dos->e_lfanew);
    g_imageEnd = g_imageBase + nt->OptionalHeader.SizeOfImage;
    Undo undo;
    host.hook(g_statHook, sym::physfs_platform_stat, &StatDetour);
    undo.add(g_statHook);
    host.replace_import(g_exWHook, "KERNEL32.dll", "GetFileAttributesExW", &ProbeGetFileAttributesExW);
    undo.add(g_exWHook);
    g_stat = g_statHook.next_pointer();
    g_exW = g_exWHook.next_pointer();
    try {
        host.replace_import(g_aHook, "KERNEL32.dll", "GetFileAttributesA", &ProbeGetFileAttributesA);
        undo.add(g_aHook);
        g_a = g_aHook.next_pointer();
    } catch (const anvil::Error& e) {
        Log(ANVIL_LOG_WARNING, "stat_probe: GetFileAttributesA not counted (%s)", e.what());
    }
    undo.keep();
    InterlockedExchange(&g_active, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows stat_probe writer");
        CloseHandle(thread);
    }
    InterlockedExchange(&EU4SB_StatProbeStats.mode, 1);
    InterlockedExchange(&EU4SB_StatProbeStats.initialized, 1);
    Log(ANVIL_LOG_INFO, "stat_probe: counting the PhysFS stat calls and attribute imports that reach the system; "
        "counters in stat_probe*.tsv every %u s", kWriteEveryMs / 1000);
    return true;
}

}  // namespace sb
