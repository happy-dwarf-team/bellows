// save_inflate (prototype, off by default): a compressed save's members decoded with libdeflate instead of the
// game's zlib 1.2.8 and its CRC-32 a byte at a time.
//
// 0x153BCE0 extracts one member of a save's ZIP archive into a file object. Loading a compressed save goes through
// it for the gamestate (once per load: the loader keeps the result), the save browser for `meta`. For a 110 MB
// Anbennar gamestate the inflate and the byte-at-a-time CRC take about 0.4 s of the load's main thread.
// save_inflate_core.hpp says what the game checks and why libdeflate's output is the game's.
//
// Hooks the entry of 0x153BCE0. For a member it takes (method 8, no data descriptor, at least 1 MiB), the module
// finds the entry by name as the game does, seeks to the local header and reads it, its name and extra field
// through the archive's stream, compares it with the central entry as the game does, reads the compressed bytes,
// decodes them and requires the exact length and the central CRC-32. Then it writes the output to the file object
// through its write slot, as the game does (in 4 MiB pieces), and answers true. Any other member and any failure on
// the way go to the game's function, which seeks to the member again and does all of it itself.
//
// "verify" runs the game's function into a capture first, then the module's decode, and compares the result and
// the bytes; the game's writes go to the file object and its answer is returned. "on" does that on every 16th
// member the module takes (not the first: a game usually loads one save), and goes back to the game's function
// for good after a difference. Each member the module takes adds a row to save_inflate.tsv in the data directory.
#include "save_inflate_core.hpp"
#include "modules.hpp"

#include <algorithm>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

extern "C" {
// requests = calls, hits = members the module wrote, misses = members the module took and left to the game after
// a failure (stream, header, decode), skips = calls left to the game (other members, after a difference),
// verifications = members compared with the game's function, mismatches = comparisons that differed,
// cacheDisabled = 1 after a difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_SaveInflateStats = SB_STATS_INIT;
}

namespace {

namespace si = sb::save_inflate;
using ExtractFn = bool (*)(void* archive, void* out, const void* name);

anvil::HookOf<sym::save_extract_member> g_hook;
ExtractFn g_game = nullptr;
bool g_verifyOnly = false;
volatile LONG64 g_checkSequence = 0;
std::size_t g_entryCount = 0, g_entries = 0, g_entryName = 0, g_nameCapacity = 0, g_nameInline = 0, g_seekSlot = 0,
            g_readSlot = 0, g_writeSlot = 0;
std::wstring* g_dir = nullptr;
std::mutex* g_fileLock = nullptr;
constexpr LONG64 kCheckEvery = 16;
constexpr std::uint32_t kMinSize = 1u << 20;
constexpr std::int64_t kWritePiece = 4 << 20;

void** Vtable(void* object) { return *static_cast<void***>(object); }
void Seek(void* stream, std::uint32_t offset) {
    reinterpret_cast<void (*)(void*, std::uint32_t)>(Vtable(stream)[g_seekSlot / 8])(stream, offset);
}
bool StreamRead(void* stream, void* destination, std::int32_t length) {
    return reinterpret_cast<bool (*)(void*, void*, std::int32_t)>(Vtable(stream)[g_readSlot / 8])(stream, destination, length);
}
void Write(void* out, const std::uint8_t* data, std::int64_t length) {
    reinterpret_cast<void (*)(void*, const std::uint8_t*, std::int64_t)>(Vtable(out)[g_writeSlot / 8])(out, data, length);
}
void WritePieces(void* out, const std::uint8_t* data, std::int64_t length) {
    for (std::int64_t at = 0; at < length; at += kWritePiece) Write(out, data + at, std::min(kWritePiece, length - at));
}

struct FreeVirtual {
    void operator()(std::uint8_t* p) const noexcept { VirtualFree(p, 0, MEM_RELEASE); }
};
using Block = std::unique_ptr<std::uint8_t, FreeVirtual>;
Block Allocate(std::size_t size) {
    return Block(static_cast<std::uint8_t*>(VirtualAlloc(nullptr, std::max<std::size_t>(size, 1), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE)));
}

// The module's buffers need both sizes at once; below 1.5 times that plus 1 GiB of free physical memory the
// member goes to the game's function, which works through its own 50 MB buffer.
bool MemoryFor(std::uint64_t bytes) {
    MEMORYSTATUSEX m{sizeof m};
    return GlobalMemoryStatusEx(&m) && m.ullAvailPhys >= bytes + bytes / 2 + (1ull << 30);
}

// The entry 0x153BCE0 would find for this name: the first with an equal name, the search ending at an entry
// without a name.
const std::uint8_t* FindEntry(void* archive, const void* name) {
    const char* wanted = sb::Read<std::size_t>(name, g_nameCapacity) < g_nameInline ? static_cast<const char*>(name)
                                                                                     : sb::Read<const char*>(name, 0);
    const auto count = sb::Read<std::uint16_t>(archive, g_entryCount);
    const auto entries = sb::Read<const std::uint8_t* const*>(archive, g_entries);
    for (std::uint32_t i = 0; i < count; ++i) {
        const char* entryName = sb::Read<const char*>(entries[i], g_entryName);
        if (entryName == nullptr) return nullptr;
        if (std::strcmp(entryName, wanted) == 0) return entries[i];
    }
    return nullptr;
}

struct Row {
    const char* path = "module";
    std::uint32_t size = 0, compressedSize = 0;
    LONG64 readTicks = 0, decodeTicks = 0, writeTicks = 0, gameTicks = 0;
    bool compared = false, mismatch = false;
};

void AppendRow(const Row& row) {
    try {
        std::lock_guard lock(*g_fileLock);
        const std::wstring path = *g_dir + L"\\save_inflate.tsv";
        const bool fresh = GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
        FILE* file = nullptr;
        if (_wfopen_s(&file, path.c_str(), L"ab") != 0 || file == nullptr) return;
        if (fresh)
            std::fputs("time\tmode\tpath\tsize\tcompressed\tread_ms\tdecode_ms\twrite_ms\tgame_ms\tcompared\tmismatch\n", file);
        SYSTEMTIME t;
        GetLocalTime(&t);
        const double ms = sb::TicksToMs(1);
        std::fprintf(file, "%04u-%02u-%02u %02u:%02u:%02u.%03u\t%s\t%s\t%u\t%u\t%.3f\t%.3f\t%.3f\t%.3f\t%d\t%d\n", t.wYear,
                     t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, g_verifyOnly ? "verify" : "on",
                     row.path, row.size, row.compressedSize, row.readTicks * ms, row.decodeTicks * ms,
                     row.writeTicks * ms, row.gameTicks * ms, row.compared ? 1 : 0, row.mismatch ? 1 : 0);
        std::fclose(file);
    } catch (...) {
    }
}

Block Fail(Row& row, const char* why) {
    row.path = why;
    return nullptr;
}

// The module's way up to the decoded bytes: null (and row.path says why) when the member goes to the game.
Block Decode(void* archive, const si::Central& c, Row& row) {
    if (!MemoryFor(static_cast<std::uint64_t>(c.size) + c.compressedSize)) return Fail(row, "memory");
    void* stream = sb::Read<void*>(archive, 0);
    LONG64 t0 = sb::Ticks();
    Seek(stream, c.localOffset);
    std::uint8_t header[si::kLocalHeaderSize];
    if (!StreamRead(stream, header, static_cast<std::int32_t>(sizeof header))) return Fail(row, "header");
    const si::Local l = si::ReadLocal(header);
    if (l.signature != si::kLocalSignature) return Fail(row, "header");
    std::vector<std::uint8_t> skip(std::max<std::size_t>(l.nameLength, l.extraLength));
    if (l.nameLength != 0 && !StreamRead(stream, skip.data(), l.nameLength)) return Fail(row, "header");
    if (l.extraLength != 0 && !StreamRead(stream, skip.data(), l.extraLength)) return Fail(row, "header");
    if (!si::LocalMatches(c, l)) return Fail(row, "header");
    Block compressed = Allocate(c.compressedSize);
    Block out = Allocate(c.size);
    if (!compressed || !out) return Fail(row, "memory");
    if (!StreamRead(stream, compressed.get(), static_cast<std::int32_t>(c.compressedSize))) return Fail(row, "read");
    LONG64 t1 = sb::Ticks();
    row.readTicks = t1 - t0;
    const si::Decoded d = si::Decode(compressed.get(), c.compressedSize, out.get(), c.size, c.crc);
    row.decodeTicks = sb::Ticks() - t1;
    if (d != si::Decoded::Ok) return Fail(row, si::Name(d));
    return out;
}

// "verify" (and the sampled check of "on"): writes into a capture, so the game's output can be compared.
struct Capture {
    void** vtable;
    std::vector<std::uint8_t> bytes;
    std::vector<std::int64_t> writes;
    bool failed = false;
};
void CaptureWrite(void* self, const std::uint8_t* data, std::int64_t length) {
    auto* capture = static_cast<Capture*>(self);
    try {
        capture->bytes.insert(capture->bytes.end(), data, data + length);
        capture->writes.push_back(length);
    } catch (...) {
        capture->failed = true;
    }
}
void CaptureOther(void* self) { static_cast<Capture*>(self)->failed = true; }
void* g_captureVtable[32] = {};

bool Check(void* archive, void* out, const void* name, const si::Central& c, Row& row) {
    InterlockedIncrement64(&EU4SB_SaveInflateStats.verifications);
    Capture game{g_captureVtable};
    LONG64 t0 = sb::Ticks();
    const bool gameResult = g_game(archive, &game, name);
    row.gameTicks = sb::Ticks() - t0;
    Block mine = Decode(archive, c, row);
    row.compared = true;
    if (game.failed) {
        row.path = "uncompared";
    } else if (!mine) {
        // The module would have left the member to the game: nothing of its own to compare.
        row.compared = false;
    } else if (!gameResult || game.bytes.size() != c.size || std::memcmp(game.bytes.data(), mine.get(), c.size) != 0) {
        row.mismatch = true;
        InterlockedIncrement64(&EU4SB_SaveInflateStats.mismatches);
        if (!g_verifyOnly && InterlockedExchange(&EU4SB_SaveInflateStats.cacheDisabled, 1) == 0)
            sb::Log(ANVIL_LOG_WARNING, "save_inflate: a member differed from the game's; back to the game's function");
    }
    if (row.path == std::string("module")) row.path = "game";
    if (game.failed) return g_game(archive, out, name);  // no capture: the game's function on the real file
    std::int64_t at = 0;
    for (const std::int64_t length : game.writes) {
        Write(out, game.bytes.data() + at, length);
        at += length;
    }
    return gameResult;
}

bool SaveExtractDetour(void* archive, void* out, const void* name) {
    InterlockedIncrement64(&EU4SB_SaveInflateStats.requests);
    const std::uint8_t* entry = EU4SB_SaveInflateStats.cacheDisabled != 0 ? nullptr : FindEntry(archive, name);
    if (entry == nullptr) {
        InterlockedIncrement64(&EU4SB_SaveInflateStats.skips);
        return g_game(archive, out, name);
    }
    const si::Central c = si::ReadCentral(entry);
    if (!si::Takes(c, kMinSize)) {
        InterlockedIncrement64(&EU4SB_SaveInflateStats.skips);
        return g_game(archive, out, name);
    }
    Row row;
    row.size = c.size;
    row.compressedSize = c.compressedSize;
    if (g_verifyOnly || (InterlockedIncrement64(&g_checkSequence) % kCheckEvery) == 0) {
        const bool result = Check(archive, out, name, c, row);
        AppendRow(row);
        return result;
    }
    Block mine = Decode(archive, c, row);
    if (!mine) {
        InterlockedIncrement64(&EU4SB_SaveInflateStats.misses);
        LONG64 t0 = sb::Ticks();
        const bool result = g_game(archive, out, name);
        row.gameTicks = sb::Ticks() - t0;
        AppendRow(row);
        return result;
    }
    LONG64 t0 = sb::Ticks();
    WritePieces(out, mine.get(), c.size);
    row.writeTicks = sb::Ticks() - t0;
    InterlockedIncrement64(&EU4SB_SaveInflateStats.hits);
    AppendRow(row);
    return true;
}

}  // namespace

namespace sb {

bool InstallSaveInflate(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_fileLock = new std::mutex;
    } catch (...) {
        return false;
    }
    auto value = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::save_extract_member, name)); };
    g_entryCount = value("entry_count_offset");
    g_entries = value("entries_offset");
    g_entryName = value("entry_name_offset");
    g_nameCapacity = value("name_capacity_offset");
    g_nameInline = value("name_inline_capacity");
    g_seekSlot = value("seek_slot");
    g_readSlot = value("read_slot");
    g_writeSlot = value("write_slot");
    for (void*& slot : g_captureVtable) slot = reinterpret_cast<void*>(&CaptureOther);
    g_captureVtable[g_writeSlot / 8] = reinterpret_cast<void*>(&CaptureWrite);
    Undo undo;
    host.hook(g_hook, sym::save_extract_member, &SaveExtractDetour);
    undo.add(g_hook);
    g_game = g_hook.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_SaveInflateStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_SaveInflateStats.initialized, 1);
    Log(ANVIL_LOG_INFO, "save_inflate: %s a save's members of 1 MiB and more", g_verifyOnly ? "checking" : "decoding");
    return true;
}

}  // namespace sb
