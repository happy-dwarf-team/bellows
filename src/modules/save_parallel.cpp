// save_parallel (prototype, off by default): a save's province blocks and country blocks written on worker threads,
// with the game's bytes.
//
// 0x74FF30 writes the game state into a memory file, among its sections the loop over every province (`-<id>={...}`
// through the province's slot 8) and the loop over every country (`<tag>={...}` through 0x1707A20). The two loops
// are most of a save's stop: on the base game's 1719 bench save about 320 of 533 thread-ms, all on the main thread.
//
// The module replaces the first instructions of each loop (replace_block). When the save may go to the pool (below),
// it cuts the loop's items into runs in list order, writes each run on a worker thread (or the main thread, which
// takes runs too) with a copy of the game's writer into a copy of the game's memory file over the module's own
// buffer, each item through the same calls the loop makes, and once every run succeeded appends the runs to the
// game's file in list order through the file's own data write, sets the registers the loop leaves and resumes at the
// loop's end. save_parallel_core.hpp says why that is the game's bytes. Any failure before the append (a run that
// cannot grow, a writer level that changed, an exception, a sampled check that differs) leaves the loop to the
// game's code: nothing reached the game's file yet.
//
// The item writers store to two statics on every call: the value holders of a date (0x15BF70, and its code inlined
// at five sites the item writers reach) and of a diplomatic status (0x2C59B0). The module hooks both functions and
// replaces the inlined sites; on a worker thread they use the thread's own copy of the holder, on every other thread
// the game's object, as before. The census of what else the item writers store to is in docs/design.md.
//
// The pool is used only when all of these hold, else the game's loop runs: single player (anvil-game's session
// event), a text writer on a memory file with its overflow blob and not bad, the lexer and both holders already set
// up, the null government and the null timed modifier definition already made (both are made on first use without a
// lock), at least 64 items, at least two threads, and no other save in the module at the time.
//
// With the value save_parallel_ahead the pool gets both loops at the first one's start, and the main thread goes on
// with the rest of the game state, into a memory file of the module's own (the game's writer points at it meanwhile).
// Once the last section is written (a mid hook at 0x751BD3) the module waits for the pool, points the writer back at
// the game's file and appends the pieces in the game's order. The game's file changes only then, so when anything
// failed the module resumes at the first loop instead, and the game writes the loops and the rest itself.
//
// "verify" (save_parallel_check) writes the runs as "on" does, then lets the game's loop run and compares its bytes
// with the runs' at the loop's end, keeping the game's. "on" rewrites one run on the main thread in the first loop
// and every 16th loop after it, before the append, and compares it; after a difference the game's loops run for good. Each loop adds a
// row to save_parallel.tsv in the data directory.
#include "save_parallel_core.hpp"
#include "modules.hpp"

#include <immintrin.h>

#include <algorithm>
#include <bit>
#include <charconv>
#include <clocale>
#include <cstdio>
#include <cstring>
#include <memory>
#include <functional>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>

extern "C" {
// requests = loops reached, hits = loops written by the module, skips = loops left to the game's code,
// verifications = runs compared with the game's bytes, mismatches = comparisons that differed,
// cacheDisabled = 1 after a difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_SaveParallelStats = SB_STATS_INIT;
}

namespace {

namespace sp = sb::save_parallel;

using TokenWriteFn = void (*)(void* writer, const void* token);
using KeyWriteFn = void (*)(void* writer, const void* key, void* object);
using ItemWriteFn = void (*)(void* item, void* writer);
using CountFn = int (*)(void* state);
using DataWriteFn = void (*)(void* file, const void* data, std::uint64_t size);
using HolderFn = void* (*)(void* value);

anvil::HookOf<sym::save_date_holder> g_dateHook;
anvil::HookOf<sym::save_status_holder> g_statusHook;
HolderFn g_dateNext = nullptr;
HolderFn g_statusNext = nullptr;
anvil::Change g_provincesBlock, g_countriesBlock, g_provincesEnd, g_countriesEnd, g_join;
anvil::Change g_cooldownStore, g_cooldownObject, g_countryCooldown, g_ideaDatesStore, g_ideaDatesObject;

constexpr std::size_t kHolderSize = 0x20;  // a value holder: vtable, type, the value's address (+0x10), a byte (+0x18)
constexpr std::size_t kHolderValue = 0x10, kHolderByte = 0x18;
constexpr std::size_t kStreamSize = 0x58;  // the memory file (0x171EBC0's object)
constexpr std::size_t kWriterSize = 0x20;  // the writer: vtable, level, file, binary flag, delete flag
constexpr std::size_t kTokenSize = 0x210;  // a token: type, 0x200 bytes of text, its flag (+0x204)
constexpr std::size_t kTokenText = 4;
constexpr std::size_t kTagSize = 8;
constexpr unsigned kCheckEvery = 16;
// "ahead": the rest's first buffer; a page costs memory only once written.
constexpr std::size_t kRestCapacity = std::size_t{64} << 20;

// Offsets and addresses, all from plugin/symbols.toml.
struct Layout {
    std::size_t provincePtrsBegin, provincePtrsEnd, provinceArray, provinceId, provinceSize, provinceSlot;
    std::size_t tokenFlag;  // the token's flag byte, from the token's start
    std::int32_t numberType, equalsType;
    std::size_t countryCountSlot, countryPtrs, countryTag;
    std::size_t writerLevel, writerFile, writerBinary;
    std::size_t fileBlob, fileBuffer, fileSize, filePosition, fileCapacity, fileBad;
    std::size_t lookupEntry;
} g;

TokenWriteFn g_tokenWrite = nullptr;
KeyWriteFn g_keyWrite = nullptr;
DataWriteFn g_dataWrite = nullptr;
bool g_layoutFits = false;           // the pinned offsets fit the module's copies of the token, file and writer
const void* g_dataWriteAt = nullptr;  // the data write's address, which slot 3 must hold
const void* const* g_fileVtable = nullptr;  // the memory file's vtable, from its string-write slot
std::size_t g_fileSlots[4] = {};            // the file's write slots: string, 32-bit, byte, data
void* g_provincesStart = nullptr;
void* g_provincesExit = nullptr;
void* g_countriesExit = nullptr;
unsigned char* g_gameDate = nullptr;
unsigned char* g_gameStatus = nullptr;
const int* g_dateGuard = nullptr;
const int* g_statusGuard = nullptr;
const unsigned char* g_lexerInitialised = nullptr;
const unsigned char* const* g_lexerLookup = nullptr;
const int* g_lexerUsed = nullptr;
void* const* g_nullGovernment = nullptr;
void* const* g_nullTimedModifier = nullptr;

bool g_verifyOnly = false;
bool g_aheadOn = false;  // save_parallel_ahead
unsigned g_threads = 1;
volatile LONG g_session = 0;  // 0 none known, 1 single player, 2 multiplayer
volatile LONG g_busy = 0;
unsigned g_saves = 0;  // loops the module wrote, for the sampled check (main thread under g_busy)
std::wstring* g_dir = nullptr;
std::mutex* g_fileLock = nullptr;
volatile LONG g_loggedReason = 0;

thread_local bool t_worker = false;
thread_local const void* t_runFile = nullptr;  // the private file of the run this thread writes (SaveParallelRunFile)
alignas(16) thread_local unsigned char t_date[kHolderSize];
alignas(16) thread_local unsigned char t_status[kHolderSize];

template <class T>
T At(std::uintptr_t base, std::size_t offset) noexcept {
    return sb::Read<T>(reinterpret_cast<const void*>(base), offset);
}
template <class T>
void Put(void* base, std::size_t offset, T value) noexcept {
    std::memcpy(static_cast<unsigned char*>(base) + offset, &value, sizeof value);
}

// An MSVC thread-safe static: 0 before its first use, -1 while one thread sets it up, its epoch afterwards.
bool Made(const int* guard) noexcept {
    const int v = *guard;
    return v != 0 && v != -1;
}

// --- the value holders ------------------------------------------------------------------------------------------

unsigned char* DateHolder() noexcept { return t_worker ? t_date : g_gameDate; }

void* DateHolderDetour(void* value) {
    if (!t_worker) return g_dateNext(value);
    Put(t_date, kHolderValue, value);
    t_date[kHolderByte] = 0;
    return t_date;
}

void* StatusHolderDetour(void* value) {
    if (!t_worker) return g_statusNext(value);
    Put(t_status, kHolderValue, value);
    return t_status;
}

// The inlined sites, each doing what its replaced instructions do (symbols.toml spells them out).
void CooldownStore(anvil::Cpu& cpu) {
    unsigned char* h = DateHolder();
    h[kHolderByte] = static_cast<unsigned char>(cpu.r12);
    cpu.rax = cpu.r14 + cpu.rbp;
    Put<std::uint64_t>(h, kHolderValue, cpu.rax);
}
void CooldownObject(anvil::Cpu& cpu) {
    unsigned char* h = DateHolder();
    cpu.rax = sb::Read<std::uint64_t>(h, 0);
    cpu.rcx = reinterpret_cast<std::uintptr_t>(h);
}
void CountryCooldown(anvil::Cpu& cpu) {
    unsigned char* h = DateHolder();
    cpu.rax = cpu.rdi + 8;
    h[kHolderByte] = static_cast<unsigned char>(cpu.r15);
    Put<std::uint64_t>(h, kHolderValue, cpu.rax);
    cpu.rcx = reinterpret_cast<std::uintptr_t>(h);
}
void IdeaDatesStore(anvil::Cpu& cpu) {
    unsigned char* h = DateHolder();
    cpu.rax = cpu.rbx + 4;
    Put<std::uint64_t>(h, kHolderValue, cpu.rax);
    h[kHolderByte] = 0;
}
void IdeaDatesObject(anvil::Cpu& cpu) { cpu.rcx = reinterpret_cast<std::uintptr_t>(DateHolder()); }

// --- one loop ---------------------------------------------------------------------------------------------------

enum class Kind { Provinces, Countries, Rest };
const char* KindName(Kind k) {
    return k == Kind::Provinces ? "provinces" : k == Kind::Countries ? "countries" : "rest";
}

// What every run of one loop shares, read on the main thread.
struct Job {
    Kind kind = Kind::Provinces;
    std::uintptr_t items = 0;  // provinces: the array; countries: the pointer array
    alignas(16) unsigned char stream[kStreamSize] = {};
    alignas(16) unsigned char writer[kWriterSize] = {};
    alignas(16) unsigned char date[kHolderSize] = {};
    alignas(16) unsigned char status[kHolderSize] = {};
    std::int32_t level = 0;
    unsigned mxcsr = 0;
    char decimalPoint = '.';
    char equals[0x200] = {};
    std::size_t equalsLength = 0;  // with its terminator
};

// A run's output: pages from VirtualAlloc, made by the worker that writes the run (the system zeroes them on first
// touch, on that worker) and released once the run was appended (or compared), so nothing stays between saves.
class Buffer {
public:
    Buffer() = default;
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    Buffer(Buffer&& o) noexcept : data_(std::exchange(o.data_, nullptr)), size_(std::exchange(o.size_, 0)) {}
    Buffer& operator=(Buffer&& o) noexcept {
        if (this != &o) {
            Release();
            data_ = std::exchange(o.data_, nullptr);
            size_ = std::exchange(o.size_, 0);
        }
        return *this;
    }
    ~Buffer() { Release(); }
    // A buffer of at least `n` bytes with the first `keep` bytes of this one; false leaves this one as it was.
    bool Grow(std::size_t n, std::size_t keep) noexcept {
        Buffer bigger;
        if (!bigger.Reserve(n)) return false;
        if (keep != 0) std::memcpy(bigger.data_, data_, keep);
        *this = std::move(bigger);
        return true;
    }
    // At least `n` bytes (the old contents are not kept); false when the system has none.
    bool Reserve(std::size_t n) noexcept {
        if (size_ >= n) return true;
        Release();
        data_ = static_cast<char*>(VirtualAlloc(nullptr, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        size_ = data_ != nullptr ? n : 0;
        return data_ != nullptr;
    }
    void Release() noexcept {
        if (data_ != nullptr) VirtualFree(data_, 0, MEM_RELEASE);
        data_ = nullptr;
        size_ = 0;
    }
    char* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }

private:
    char* data_ = nullptr;
    std::size_t size_ = 0;
};

struct Run {
    sp::Range range;
    Buffer buffer;
    std::size_t size = 0, last = 0;
    unsigned grows = 0;
    bool ok = false;
    const char* data() const noexcept { return buffer.data(); }
};

// Per loop kind: its runs (their sizes kept from save to save, their buffers only for the save).
std::vector<Run>* g_runs[2] = {nullptr, nullptr};
sp::Pool* g_pool = nullptr;

void WriteProvince(void* writer, std::uintptr_t province, const Job& job) {
    const auto id = At<std::int32_t>(province, g.provinceId);
    if (id == 0) return;
    alignas(16) unsigned char token[kTokenSize] = {};
    Put<std::int32_t>(token, 0, g.numberType);
    char* text = reinterpret_cast<char*>(token + kTokenText);
    const auto negative = static_cast<std::int32_t>(0u - static_cast<std::uint32_t>(id));  // neg r8d
    const auto end = std::to_chars(text, text + 0x1FF, negative).ptr;
    *end = '\0';
    token[g.tokenFlag] = 0;
    g_tokenWrite(writer, token);
    Put<std::int32_t>(token, 0, g.equalsType);
    std::memcpy(text, job.equals, job.equalsLength);
    token[g.tokenFlag] = 0;
    g_tokenWrite(writer, token);
    auto* item = reinterpret_cast<void*>(province);
    (*static_cast<ItemWriteFn* const*>(item))[g.provinceSlot / sizeof(void*)](item, writer);
}

// MSVC's std::string in its short form: 16 bytes of text, the length, the capacity 15.
struct ShortString {
    char text[16];
    std::uint64_t size;
    std::uint64_t capacity;
};
static_assert(sizeof(ShortString) == 0x20);

bool WriteCountry(void* writer, void* country) {
    ShortString key{};
    std::memcpy(key.text, static_cast<const unsigned char*>(country) + g.countryTag, kTagSize);
    const std::size_t length = strnlen(key.text, kTagSize);
    if (length == kTagSize) return false;  // no terminator in the tag: the game's strlen would read on
    key.size = length;
    key.capacity = 15;
    g_keyWrite(writer, &key, country);
    return true;
}

// Makes `stream`, a copy of the game's file, an empty one over `buffer`: no overflow blob, so a write that does not
// fit is dropped and marks it bad.
void SetStream(unsigned char* stream, char* buffer, std::size_t capacity) {
    Put<void*>(stream, g.fileBlob, nullptr);
    Put<void*>(stream, g.fileBuffer, buffer);
    Put<std::int32_t>(stream, g.fileSize, 0);
    Put<std::int32_t>(stream, g.filePosition, 0);
    Put<std::int32_t>(stream, g.fileCapacity, static_cast<std::int32_t>(capacity));
    stream[g.fileBad] = 0;
    stream[g.fileBad + 1] = 0;  // the destructor's flags: the copy is never destroyed, but keep them clear
    stream[g.fileBad + 2] = 0;
}

// Writes one run into its buffer with copies of the writer and the file; false when it failed.
bool WriteRunBody(Run& run, const Job& job) {
    alignas(16) unsigned char stream[kStreamSize];
    alignas(16) unsigned char writer[kWriterSize];
    std::size_t capacity = std::max(run.buffer.size(), sp::StartCapacity(run.last));
    if (!run.buffer.Reserve(capacity)) return false;
    std::memcpy(stream, job.stream, kStreamSize);
    std::memcpy(writer, job.writer, kWriterSize);
    SetStream(stream, run.buffer.data(), capacity);
    Put<void*>(writer, g.writerFile, stream);
    t_runFile = stream;
    for (std::uint32_t i = run.range.begin; i < run.range.end;) {
        const auto before = sb::Read<std::int32_t>(stream, g.filePosition);
        if (job.kind == Kind::Provinces) {
            WriteProvince(writer, job.items + static_cast<std::uintptr_t>(i) * g.provinceSize, job);
        } else {
            void* country = reinterpret_cast<void* const*>(job.items)[i];
            if (!WriteCountry(writer, country)) return false;
        }
        if (sb::Read<std::int32_t>(writer, g.writerLevel) != job.level) return false;
        if (stream[g.fileBad] == 0) {
            ++i;
            continue;
        }
        // This item did not fit: the items before it move into a larger buffer, and it is written again behind them.
        capacity = sp::GrowCapacity(capacity);
        if (capacity == 0 || !run.buffer.Grow(capacity, static_cast<std::size_t>(before))) return false;
        ++run.grows;
        SetStream(stream, run.buffer.data(), capacity);
        Put<std::int32_t>(stream, g.fileSize, before);
        Put<std::int32_t>(stream, g.filePosition, before);
    }
    run.size = static_cast<std::size_t>(sb::Read<std::int32_t>(stream, g.filePosition));
    return run.size <= capacity;
}

// The same behind a structured exception handler: a failure in the game's code (or a C++ exception) fails the run.
bool WriteRun(Run& run, const Job& job) {
    bool ok = false;
    __try {
        ok = WriteRunBody(run, job);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    t_runFile = nullptr;
    return ok;
}

void PrepareThread(const Job& job) {
    std::memcpy(t_date, job.date, kHolderSize);
    std::memcpy(t_status, job.status, kHolderSize);
    _mm_setcsr(job.mxcsr);
}

bool SameDecimalPoint(const Job& job) {
    const lconv* l = std::localeconv();
    return l != nullptr && l->decimal_point != nullptr && l->decimal_point[0] == job.decimalPoint;
}

unsigned Threads() {
    DWORD_PTR process = 0, system = 0;
    const unsigned cpus = GetProcessAffinityMask(GetCurrentProcess(), &process, &system) ? std::popcount(process) : 1;
    return std::clamp(cpus, 1u, 8u);
}

// --- the record -------------------------------------------------------------------------------------------------

struct Row {
    Kind kind = Kind::Provinces;
    const char* path = "game";
    const char* reason = "";
    std::uint32_t items = 0;
    std::size_t runs = 0, bytes = 0;
    unsigned grows = 0;
    LONG64 writeTicks = 0, appendTicks = 0;
    bool compared = false, mismatch = false;
};

void AppendRow(const Row& row) {
    try {
        std::lock_guard lock(*g_fileLock);
        const std::wstring path = *g_dir + L"\\save_parallel.tsv";
        const bool fresh = GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
        FILE* file = nullptr;
        if (_wfopen_s(&file, path.c_str(), L"ab") != 0 || file == nullptr) return;
        if (fresh)
            std::fputs("time\tmode\tloop\tpath\treason\titems\truns\tthreads\tbytes\tgrows\twrite_ms\tappend_ms\tcompared\tmismatch\n",
                       file);
        const char* mode = g_verifyOnly ? (g_aheadOn ? "verify-ahead" : "verify") : (g_aheadOn ? "ahead" : "on");
        SYSTEMTIME t;
        GetLocalTime(&t);
        std::fprintf(file, "%04u-%02u-%02u %02u:%02u:%02u.%03u\t%s\t%s\t%s\t%s\t%u\t%zu\t%u\t%zu\t%u\t%.3f\t%.3f\t%d\t%d\n",
                     t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
                     mode, KindName(row.kind), row.path, row.reason, row.items, row.runs,
                     g_threads, row.bytes, row.grows, sb::TicksToMs(row.writeTicks), sb::TicksToMs(row.appendTicks),
                     row.compared ? 1 : 0, row.mismatch ? 1 : 0);
        std::fclose(file);
    } catch (...) {
    }
}

void LogReasonOnce(const char* reason) {
    if (InterlockedExchange(&g_loggedReason, 1) == 0)
        sb::Log(ANVIL_LOG_INFO, "save_parallel: a loop left to the game's code (%s); later ones only in save_parallel.tsv",
                reason);
}

// --- deciding and writing ---------------------------------------------------------------------------------------

// Why the loop stays the game's, or null when the module may write it. Fills the job's writer and file state.
const char* Refusal(std::uintptr_t writer, Job& job) {
    if (EU4SB_SaveParallelStats.cacheDisabled != 0) return "disabled";
    if (g_session != 1) return g_session == 2 ? "multiplayer" : "session unknown";
    if (g_threads < 2) return "one thread";
    if (!g_layoutFits) return "layout";
    if (At<unsigned char>(writer, g.writerBinary) != 0) return "binary writer";
    const auto file = At<std::uintptr_t>(writer, g.writerFile);
    if (file == 0) return "no file";
    if (const char* why = sp::FileRefusal(At<const void* const*>(file, 0), g_fileVtable, g_fileSlots, g_dataWriteAt))
        return why;
    if (At<void*>(file, g.fileBlob) == nullptr) return "no overflow blob";
    if (At<unsigned char>(file, g.fileBad) != 0) return "file bad";
    if (*g_lexerInitialised == 0 || *g_lexerLookup == nullptr) return "lexer not set up";
    if (!Made(g_dateGuard) || !Made(g_statusGuard)) return "holders not set up";
    if (*g_nullGovernment == nullptr || *g_nullTimedModifier == nullptr) return "null objects not made";
    std::memcpy(job.stream, reinterpret_cast<const void*>(file), kStreamSize);
    std::memcpy(job.writer, reinterpret_cast<const void*>(writer), kWriterSize);
    std::memcpy(job.date, g_gameDate, kHolderSize);
    std::memcpy(job.status, g_gameStatus, kHolderSize);
    job.level = At<std::int32_t>(writer, g.writerLevel);
    job.mxcsr = _mm_getcsr();
    const lconv* l = std::localeconv();
    job.decimalPoint = l != nullptr && l->decimal_point != nullptr ? l->decimal_point[0] : '.';
    // The '=' token's text: lexer lookup entry 1, or 0 with no used entries (a string: text inline below 16 bytes).
    const unsigned char* entry = *g_lexerLookup + (*g_lexerUsed >= 1 ? g.lookupEntry : 0);
    const auto length = sb::Read<std::int32_t>(entry, 0x10);
    const char* text = sb::Read<std::uint64_t>(entry, 0x18) >= 0x10 ? sb::Read<const char*>(entry, 0)
                                                                     : reinterpret_cast<const char*>(entry);
    if (length < 0 || length >= static_cast<std::int32_t>(sizeof job.equals)) return "equals token";
    job.equalsLength = static_cast<std::size_t>(length) + 1;
    std::memcpy(job.equals, text, job.equalsLength);
    return nullptr;
}

std::vector<Run>& RunsOf(Kind kind) {
    std::vector<Run>*& runs = g_runs[kind == Kind::Provinces ? 0 : 1];
    if (runs == nullptr) runs = new std::vector<Run>;
    return *runs;
}

void EnsurePool() {
    if (g_pool != nullptr) return;
    g_pool = new sp::Pool(g_threads - 1, [] { t_worker = true; });
    sb::Log(ANVIL_LOG_INFO, "save_parallel: %u threads write the province and country blocks of saves", g_threads);
}

// The runs of `count` items, not written yet.
std::vector<Run>& PrepareRuns(Kind kind, std::uint32_t count) {
    std::vector<Run>& runs = RunsOf(kind);
    const auto ranges = sp::Split(count, g_threads * sp::kRunsPerThread);
    runs.resize(ranges.size());
    for (std::size_t r = 0; r < ranges.size(); ++r) {
        Run& run = runs[r];
        run.range = ranges[r];
        run.ok = false;
        run.grows = 0;
        run.size = 0;
    }
    return runs;
}

// The written runs' totals into `row`; null when every run was written, else why not.
const char* CollectRuns(std::vector<Run>& runs, Row& row) {
    row.runs = runs.size();
    for (Run& run : runs) {
        row.grows += run.grows;
        if (!run.ok) return "a run failed";
        row.bytes += run.size;
        run.last = run.size;
    }
    return nullptr;
}

// Writes every run of `count` items on the pool; null on success, else why not.
const char* WriteAll(Job& job, std::uint32_t count, Row& row) {
    EnsurePool();
    std::vector<Run>& runs = PrepareRuns(job.kind, count);
    volatile LONG otherLocale = 0;
    const LONG64 t0 = sb::Ticks();
    g_pool->Run(
        runs.size(),
        [&] {
            PrepareThread(job);
            if (!SameDecimalPoint(job)) InterlockedExchange(&otherLocale, 1);
        },
        [&](std::size_t r) { runs[r].ok = WriteRun(runs[r], job); });
    row.writeTicks = sb::Ticks() - t0;
    row.runs = runs.size();
    if (otherLocale != 0) return "worker locale";
    return CollectRuns(runs, row);
}

// Rewrites run `r` on this thread into a fresh buffer; true when its bytes are the pool's.
bool SameAgain(const Job& job, const Run& run) {
    Run again;
    again.range = run.range;
    again.last = run.size;
    if (!WriteRun(again, job)) return false;
    return again.size == run.size && std::memcmp(again.buffer.data(), run.buffer.data(), run.size) == 0;
}

// Where the game's file stands: the position (all its bytes), the bytes of them in its buffer, and those in its blob
// (a vector of bytes: begin, end, end of the storage).
struct FileMark {
    std::int32_t position, size;
    std::ptrdiff_t blob;
};

FileMark MarkFile(std::uintptr_t file) {
    const auto blob = At<std::uintptr_t>(file, g.fileBlob);
    return {At<std::int32_t>(file, g.filePosition), At<std::int32_t>(file, g.fileSize),
            At<const char*>(blob, 8) - At<const char*>(blob, 0)};
}

// Takes the file back to the mark: what was written since is cut off. The blob's storage may have moved meanwhile.
void RewindFile(std::uintptr_t file, const FileMark& mark) {
    auto* const self = reinterpret_cast<void*>(file);
    Put<std::int32_t>(self, g.filePosition, mark.position);
    Put<std::int32_t>(self, g.fileSize, mark.size);
    const auto blob = At<std::uintptr_t>(file, g.fileBlob);
    Put<const char*>(reinterpret_cast<void*>(blob), 8, At<const char*>(blob, 0) + mark.blob);
}

// Runs `append`, whose writes may throw (past its buffer the game's file grows a vector). Null when every byte is in
// the file; else why not, with the file as it was.
template <class Write>
const char* AppendTo(std::uintptr_t file, Write&& append) {
    const FileMark mark = MarkFile(file);
    return sp::AppendOrUndo(append, [&] { RewindFile(file, mark); }) ? nullptr : "file could not grow";
}

void Append(std::uintptr_t file, const std::vector<Run>& runs) {
    for (const Run& run : runs)
        if (run.size != 0) g_dataWrite(reinterpret_cast<void*>(file), run.buffer.data(), run.size);
}

// Gives the runs' pages back (their sizes stay for the next save's first capacity).
void ReleaseRuns(Kind kind) {
    if (std::vector<Run>* runs = g_runs[kind == Kind::Provinces ? 0 : 1])
        for (Run& run : *runs) run.buffer.Release();
}

// "verify": what the game's loop is to be compared with at its end.
struct Pending {
    bool armed = false;
    std::uintptr_t file = 0;
    std::int32_t position = 0;
    Row row;
};
Pending g_pending[2];

// The loop's items into `job`, and how many.
std::uint32_t FindItems(Job& job, std::uintptr_t state) {
    if (job.kind == Kind::Provinces) {
        const auto begin = At<std::int64_t>(state, g.provincePtrsBegin);
        const auto end = At<std::int64_t>(state, g.provincePtrsEnd);
        const auto n = static_cast<std::int32_t>((end - begin) >> 3);
        job.items = At<std::uintptr_t>(state, g.provinceArray);
        return n > 0 ? static_cast<std::uint32_t>(n) : 0;
    }
    void* self = reinterpret_cast<void*>(state);
    const int n = (*static_cast<CountFn* const*>(self))[g.countryCountSlot / sizeof(void*)](self);
    job.items = At<std::uintptr_t>(state, g.countryPtrs);
    return n > 0 ? static_cast<std::uint32_t>(n) : 0;
}

// Every kCheckEvery-th call: one of `runs` written again on this thread and compared. False when it differed, and
// the module is then off for good.
bool SampleAgrees(const Job& job, const std::vector<Run>& runs, Row& row) {
    if (++g_saves % kCheckEvery != 1) return true;
    const Run& sample = runs[(g_saves / kCheckEvery) % runs.size()];
    row.compared = true;
    InterlockedIncrement64(&EU4SB_SaveParallelStats.verifications);
    if (SameAgain(job, sample)) return true;
    row.mismatch = true;
    InterlockedIncrement64(&EU4SB_SaveParallelStats.mismatches);
    if (InterlockedExchange(&EU4SB_SaveParallelStats.cacheDisabled, 1) == 0)
        sb::Log(ANVIL_LOG_WARNING, "save_parallel: a %s run differed when written again; back to the game's loops",
                KindName(job.kind));
    return false;
}

// Called at a loop's start on the main thread; true when the module wrote the loop (the caller resumes at its end).
bool TryLoop(Kind kind, anvil::Cpu& cpu, std::uint32_t& count, Row& row) {
    const std::uintptr_t state = cpu.r14, writer = cpu.rsi;
    if (cpu.r13 != 0) {
        row.reason = "index register";
        return false;
    }
    Job job;
    job.kind = kind;
    // The game's file changes only in Append, the last step, and is taken back when that fails: every answer but the
    // module's leaves the loop to the game.
    const auto write = [&]() -> const char* {
        count = FindItems(job, state);
        row.items = count;
        if (count < sp::kFewestItems || job.items == 0) return "few items";
        try {
            return WriteAll(job, count, row);  // allocates on the main thread: the runs, the pool's threads
        } catch (...) {
            return "out of memory";
        }
    };
    const auto finish = [&]() -> const char* {
        const std::uintptr_t file = At<std::uintptr_t>(writer, g.writerFile);
        std::vector<Run>& runs = RunsOf(kind);
        if (g_verifyOnly) {
            Pending& p = g_pending[kind == Kind::Provinces ? 0 : 1];
            p.armed = true;
            p.file = file;
            p.position = At<std::int32_t>(file, g.filePosition);
            p.row = row;
            return "verify";
        }
        if (!SampleAgrees(job, runs, row)) return "sampled check differed";
        const LONG64 t0 = sb::Ticks();
        if (const char* why = AppendTo(file, [&] { Append(file, runs); })) return why;
        row.appendTicks = sb::Ticks() - t0;
        row.path = "module";
        return nullptr;
    };
    return sp::TakeLoop(Refusal(writer, job), row.reason, write, finish);
}

// The bytes [position, position + size) of the game's memory file: below the capacity in its buffer, above in its blob.
bool ReadBack(std::uintptr_t file, std::int32_t position, std::size_t size, std::vector<char>& out) {
    const auto capacity = At<std::int32_t>(file, g.fileCapacity);
    const auto buffer = At<const char*>(file, g.fileBuffer);
    const auto blob = At<std::uintptr_t>(file, g.fileBlob);
    const char* blobBegin = blob != 0 ? At<const char*>(blob, 0) : nullptr;
    const char* blobEnd = blob != 0 ? At<const char*>(blob, 8) : nullptr;
    out.resize(size);
    std::size_t done = 0;
    std::int64_t at = position;
    if (at < capacity) {
        const std::size_t n = std::min<std::size_t>(size, static_cast<std::size_t>(capacity - at));
        if (buffer == nullptr) return false;
        std::memcpy(out.data(), buffer + at, n);
        done = n;
        at += static_cast<std::int64_t>(n);
    }
    if (done < size) {
        const std::int64_t b = at - capacity;
        if (blobBegin == nullptr || b < 0 || b + static_cast<std::int64_t>(size - done) > blobEnd - blobBegin) return false;
        std::memcpy(out.data() + done, blobBegin + b, size - done);
    }
    return true;
}

// --- the loops ahead of the rest (save_parallel_ahead) ------------------------------------------------------------

// One save's state between the provinces loop's start and the end of the game state, both on the main thread.
struct Ahead {
    bool active = false;  // the pool writes both loops, the game's writer writes into `stream`
    // After a join that could not be used (or under the check): Asked sends the game back to the first loop, Running
    // is that second pass, in which the game writes everything itself.
    enum class Redo { None, Asked, Running } redo = Redo::None;
    bool compare = false;  // the check: the pieces are kept for the comparison at the end of the second pass
    DWORD thread = 0;
    std::uintptr_t writer = 0, file = 0;
    std::int32_t position = 0;  // the game's file's, before the first loop
    Job jobs[2];
    Row rows[2];
    std::uint32_t counts[2] = {};
    std::size_t provinceRuns = 0;
    Buffer rest;
    std::size_t restCapacity = kRestCapacity;
    std::int32_t split = -1, restSize = 0;  // the rest's bytes before the countries, and all of them
    LONG64 started = 0;
    volatile LONG otherLocale = 0;
    alignas(16) unsigned char stream[kStreamSize] = {};
    std::function<void()> prepare;
    std::function<void(std::size_t)> task;
};
Ahead* g_ahead = nullptr;  // made at install, never destroyed (like the pool that reads it)

// When the module's own countries loop ended (0: none), to time the rest of the game state without "ahead".
LONG64 g_restFrom = 0;

// Makes the game resume behind the loop it was about to start, with the registers the loop leaves (r13 is 0): the
// index at the count, the last item.
void SkipLoop(Kind kind, anvil::Cpu& cpu, std::uint32_t count) {
    cpu.rdi = count;
    if (kind == Kind::Provinces) {
        const auto begin = At<std::int64_t>(cpu.r14, g.provincePtrsBegin);
        const auto end = At<std::int64_t>(cpu.r14, g.provincePtrsEnd);
        cpu.rax = static_cast<std::uint64_t>((end - begin) >> 3);
        cpu.rbx = static_cast<std::uint64_t>(count) * g.provinceSize;
        cpu.rip = reinterpret_cast<std::uintptr_t>(g_provincesExit);
    } else {
        cpu.rax = count;
        cpu.rbx = reinterpret_cast<const std::uint64_t*>(At<std::uintptr_t>(cpu.r14, g.countryPtrs))[count - 1];
        cpu.rip = reinterpret_cast<std::uintptr_t>(g_countriesExit);
    }
}

// The replaced instructions: mov edi,r13d, then mov rax,[r14+0x1C98] (provinces) or mov rax,[r14].
void StartGameLoop(Kind kind, anvil::Cpu& cpu) {
    cpu.rdi = static_cast<std::uint32_t>(cpu.r13);
    cpu.rax = kind == Kind::Provinces ? At<std::uint64_t>(cpu.r14, g.provincePtrsEnd) : At<std::uint64_t>(cpu.r14, 0);
}

// At the provinces loop's start: hands both loops to the pool and points the game's writer at the module's file.
// Null when it did; else why not, with nothing changed.
const char* StartAhead(const anvil::Cpu& cpu) {
    Ahead& a = *g_ahead;
    if (cpu.r13 != 0) return "index register";
    if (const char* why = Refusal(cpu.rsi, a.jobs[0])) return why;
    a.jobs[0].kind = Kind::Provinces;
    a.jobs[1] = a.jobs[0];
    a.jobs[1].kind = Kind::Countries;
    for (int k = 0; k < 2; ++k) {
        a.rows[k] = Row{};
        a.rows[k].kind = a.jobs[k].kind;
        a.rows[k].items = a.counts[k] = FindItems(a.jobs[k], cpu.r14);
        if (a.counts[k] < sp::kFewestItems || a.jobs[k].items == 0) return "few items";
    }
    try {
        EnsurePool();
        std::vector<Run>& provinces = PrepareRuns(Kind::Provinces, a.counts[0]);
        std::vector<Run>& countries = PrepareRuns(Kind::Countries, a.counts[1]);
        a.provinceRuns = provinces.size();
        if (!a.rest.Reserve(a.restCapacity)) return "out of memory";
        std::memcpy(a.stream, a.jobs[0].stream, kStreamSize);
        SetStream(a.stream, a.rest.data(), a.rest.size());
        a.otherLocale = 0;
        a.prepare = [&a] {
            PrepareThread(a.jobs[0]);
            if (!SameDecimalPoint(a.jobs[0])) InterlockedExchange(&a.otherLocale, 1);
        };
        a.task = [&a, &provinces, &countries](std::size_t r) {
            const bool province = r < a.provinceRuns;
            Run& run = province ? provinces[r] : countries[r - a.provinceRuns];
            run.ok = WriteRun(run, a.jobs[province ? 0 : 1]);
        };
        a.started = sb::Ticks();
        g_pool->Begin(a.provinceRuns + countries.size(), a.prepare, a.task);
    } catch (...) {
        return "out of memory";  // before the pool got anything
    }
    a.thread = GetCurrentThreadId();
    a.writer = cpu.rsi;
    a.file = At<std::uintptr_t>(cpu.rsi, g.writerFile);
    a.position = At<std::int32_t>(a.file, g.filePosition);
    a.split = -1;
    a.compare = false;
    a.active = true;
    Put<void*>(reinterpret_cast<void*>(cpu.rsi), g.writerFile, a.stream);
    return nullptr;
}

void ReleaseAhead() {
    ReleaseRuns(Kind::Provinces);
    ReleaseRuns(Kind::Countries);
    g_ahead->rest.Release();
}

// A hand-over whose end never came (the game's save ended by an exception): waits for the pool and forgets it.
void AbandonAhead() {
    Ahead& a = *g_ahead;
    if (a.active) {
        g_pool->Finish();
        a.active = false;
        InterlockedExchange(&g_busy, 0);
    }
    a.redo = Ahead::Redo::None;
    a.compare = false;
    ReleaseAhead();
}

// After the last section: waits for the pool, points the writer back at the game's file and appends the pieces. Null
// when the game's file has them all; else why not, with the game's file as it was before the first loop.
const char* JoinAhead(std::uintptr_t writer) {
    Ahead& a = *g_ahead;
    const LONG64 arrived = sb::Ticks();
    g_pool->Finish();
    const LONG64 joined = sb::Ticks();
    Put<void*>(reinterpret_cast<void*>(writer), g.writerFile, reinterpret_cast<void*>(a.file));
    a.active = false;
    std::vector<Run>*const runs[2] = {&RunsOf(Kind::Provinces), &RunsOf(Kind::Countries)};
    const char* why = a.otherLocale != 0 ? "worker locale" : nullptr;
    for (int k = 0; k < 2; ++k) {
        a.rows[k].writeTicks = joined - a.started;
        const char* failed = CollectRuns(*runs[k], a.rows[k]);
        if (why == nullptr) why = failed;
    }
    a.restSize = sb::Read<std::int32_t>(a.stream, g.filePosition);
    if (a.stream[g.fileBad] != 0) {
        if (const std::size_t more = sp::GrowCapacity(a.restCapacity)) a.restCapacity = more;
        if (why == nullptr) why = "rest did not fit";
    }
    if (why == nullptr && (a.split < 0 || a.restSize < a.split)) why = "no countries loop";
    Row rest;
    rest.kind = Kind::Rest;
    rest.bytes = static_cast<std::size_t>(a.restSize);
    rest.writeTicks = arrived - a.started;  // the main thread's own writing
    rest.appendTicks = joined - arrived;    // its wait for the pool, with the runs it wrote meanwhile
    if (why == nullptr && !g_verifyOnly) {
        const int k = static_cast<int>(g_saves / kCheckEvery % 2);
        if (!SampleAgrees(a.jobs[k], *runs[k], a.rows[k])) why = "sampled check differed";
    }
    if (why == nullptr && g_verifyOnly) {
        a.compare = true;
        why = "verify";  // the game writes everything again; the rows follow its end
        a.rows[0].appendTicks = rest.writeTicks;  // kept for the rest's row
        a.rows[1].appendTicks = rest.appendTicks;
        return why;
    }
    if (why == nullptr) {
        const LONG64 t0 = sb::Ticks();
        why = AppendTo(a.file, [&] {
            sp::AppendAhead(*runs[0], *runs[1], a.rest.data(), static_cast<std::size_t>(a.split),
                            static_cast<std::size_t>(a.restSize), [&](const char* data, std::size_t size) {
                                g_dataWrite(reinterpret_cast<void*>(a.file), data, size);
                            });
        });
        a.rows[0].appendTicks = sb::Ticks() - t0;  // all the pieces
    }
    for (Row* row : {&a.rows[0], &a.rows[1], &rest}) {
        row->path = why == nullptr ? "module" : "game";
        row->reason = why == nullptr ? "" : why;
        AppendRow(*row);
    }
    InterlockedAdd64(why == nullptr ? &EU4SB_SaveParallelStats.hits : &EU4SB_SaveParallelStats.skips, 2);
    if (why != nullptr) LogReasonOnce(why);
    ReleaseAhead();
    return why;
}

// The check, at the end of the game's own pass: its bytes from the first loop on against the pieces.
void CompareAhead() {
    Ahead& a = *g_ahead;
    const auto position = At<std::int32_t>(a.file, g.filePosition);
    Row rest;
    rest.kind = Kind::Rest;
    rest.bytes = static_cast<std::size_t>(a.restSize);
    rest.writeTicks = std::exchange(a.rows[0].appendTicks, 0);
    rest.appendTicks = std::exchange(a.rows[1].appendTicks, 0);
    Row* rows[3] = {&a.rows[0], &a.rows[1], &rest};
    for (Row* row : rows) {
        row->path = "verify";
        row->compared = true;
    }
    const std::size_t total = a.rows[0].bytes + a.rows[1].bytes + rest.bytes;
    try {
        std::vector<char> game;
        const bool sized = position - a.position == static_cast<std::int64_t>(total) &&
                           ReadBack(a.file, a.position, total, game);
        if (!sized)
            for (Row* row : rows) row->mismatch = true;
        std::size_t at = 0;
        sp::AppendAhead(RunsOf(Kind::Provinces), RunsOf(Kind::Countries), a.rest.data(),
                        static_cast<std::size_t>(a.split), static_cast<std::size_t>(a.restSize),
                        [&](const char* data, std::size_t size) {
                            const bool mine = data >= a.rest.data() && data < a.rest.data() + a.restSize;
                            Row* row = mine ? &rest : at < a.rows[0].bytes ? &a.rows[0] : &a.rows[1];
                            if (sized && std::memcmp(game.data() + at, data, size) != 0) row->mismatch = true;
                            at += size;
                        });
    } catch (...) {
        for (Row* row : rows) row->mismatch = true;
    }
    for (Row* row : rows) {
        InterlockedIncrement64(&EU4SB_SaveParallelStats.verifications);
        if (row->mismatch) {
            InterlockedIncrement64(&EU4SB_SaveParallelStats.mismatches);
            sb::Log(ANVIL_LOG_WARNING,
                    "save_parallel: the %s written ahead differ from the game's (game %d bytes, module %zu)",
                    KindName(row->kind), position - a.position, total);
        }
        AppendRow(*row);
    }
    ReleaseAhead();
}

// The mid hook after the last section of the game state.
void GameStateEnd(anvil::Cpu& cpu) {
    const LONG64 from = std::exchange(g_restFrom, 0);
    if (g_ahead != nullptr && g_ahead->thread == GetCurrentThreadId()) {
        Ahead& a = *g_ahead;
        if (a.active && a.writer == cpu.rsi) {
            if (JoinAhead(cpu.rsi) != nullptr) {
                // r13 is still 0 and r14, rsi and the frame are the function's: the loop's start needs no other. The
                // writer is at the end of the save, though: with its nesting level there, the second pass would go below
                // 0, where the game writes no braces.
                Put<std::int32_t>(reinterpret_cast<void*>(cpu.rsi), g.writerLevel, a.jobs[0].level);
                a.redo = Ahead::Redo::Asked;
                cpu.rip = reinterpret_cast<std::uintptr_t>(g_provincesStart);
            }
            InterlockedExchange(&g_busy, 0);
            return;
        }
        if (a.redo == Ahead::Redo::Running && a.writer == cpu.rsi) {
            a.redo = Ahead::Redo::None;
            if (std::exchange(a.compare, false)) CompareAhead();
            return;
        }
    }
    if (from != 0) {
        Row row;
        row.kind = Kind::Rest;
        row.writeTicks = sb::Ticks() - from;
        AppendRow(row);
    }
}

// --- the loops' starts --------------------------------------------------------------------------------------------

// True when "ahead" has this loop: handed over now or before, or the game's second pass.
bool AheadLoop(Kind kind, anvil::Cpu& cpu) {
    Ahead& a = *g_ahead;
    const bool mine = a.thread == GetCurrentThreadId();
    if (mine && a.redo == Ahead::Redo::Asked && kind == Kind::Provinces && a.writer == cpu.rsi) {
        a.redo = Ahead::Redo::Running;
        StartGameLoop(kind, cpu);
        return true;
    }
    if (mine && a.redo == Ahead::Redo::Running && kind == Kind::Countries && a.writer == cpu.rsi) {
        StartGameLoop(kind, cpu);
        return true;
    }
    if (mine && a.active && kind == Kind::Countries && a.writer == cpu.rsi &&
        At<const void*>(cpu.rsi, g.writerFile) == a.stream) {
        a.split = sb::Read<std::int32_t>(a.stream, g.filePosition);
        SkipLoop(kind, cpu, a.counts[1]);
        return true;
    }
    if (mine && (a.active || a.redo != Ahead::Redo::None)) AbandonAhead();
    if (kind != Kind::Provinces || InterlockedCompareExchange(&g_busy, 1, 0) != 0) return false;
    if (StartAhead(cpu) != nullptr) {  // the loop's own hand-off then says why, if it refuses too
        InterlockedExchange(&g_busy, 0);
        return false;
    }
    InterlockedAdd64(&EU4SB_SaveParallelStats.requests, 2);
    SkipLoop(kind, cpu, a.counts[0]);  // g_busy stays taken until the end of the game state
    return true;
}

void LoopStart(Kind kind, anvil::Cpu& cpu) {
    g_restFrom = 0;
    if (g_aheadOn && AheadLoop(kind, cpu)) return;
    InterlockedIncrement64(&EU4SB_SaveParallelStats.requests);
    Row row;
    row.kind = kind;
    std::uint32_t count = 0;
    bool done = false;
    if (InterlockedCompareExchange(&g_busy, 1, 0) == 0) {
        done = TryLoop(kind, cpu, count, row);
        if (std::strcmp(row.reason, "verify") != 0) ReleaseRuns(kind);  // "verify" keeps them to the loop's end
        InterlockedExchange(&g_busy, 0);
    } else {
        row.reason = "busy";
    }
    if (!done) {
        InterlockedIncrement64(&EU4SB_SaveParallelStats.skips);
        StartGameLoop(kind, cpu);
        // "verify" adds its row at the loop's end, with the comparison.
        if (std::strcmp(row.reason, "verify") != 0) {
            if (std::strcmp(row.reason, "few items") != 0 && std::strcmp(row.reason, "multiplayer") != 0)
                LogReasonOnce(row.reason);
            AppendRow(row);
        }
        return;
    }
    InterlockedIncrement64(&EU4SB_SaveParallelStats.hits);
    AppendRow(row);
    SkipLoop(kind, cpu, count);
    if (kind == Kind::Countries) g_restFrom = sb::Ticks();
}

// "verify": at the loop's end, the game's bytes against the runs'.
void LoopEnd(Kind kind) {
    Pending& p = g_pending[kind == Kind::Provinces ? 0 : 1];
    if (!p.armed) return;
    p.armed = false;
    Row row = p.row;
    row.path = "verify";
    row.compared = true;
    const std::vector<Run>& runs = *g_runs[kind == Kind::Provinces ? 0 : 1];
    const auto position = At<std::int32_t>(p.file, g.filePosition);
    std::size_t total = 0;
    for (const Run& r : runs) total += r.size;
    InterlockedAdd64(&EU4SB_SaveParallelStats.verifications, static_cast<LONG64>(runs.size()));
    try {
        std::vector<char> game;
        bool same = position - p.position == static_cast<std::int64_t>(total) &&
                    ReadBack(p.file, p.position, total, game);
        std::size_t at = 0, firstDiff = SIZE_MAX;
        for (std::size_t r = 0; same && r < runs.size(); ++r) {
            if (std::memcmp(game.data() + at, runs[r].buffer.data(), runs[r].size) != 0) {
                same = false;
                for (std::size_t i = 0; i < runs[r].size; ++i)
                    if (game[at + i] != runs[r].buffer.data()[i]) {
                        firstDiff = at + i;
                        break;
                    }
            }
            at += runs[r].size;
        }
        if (!same) {
            row.mismatch = true;
            InterlockedIncrement64(&EU4SB_SaveParallelStats.mismatches);
            sb::Log(ANVIL_LOG_WARNING, "save_parallel: the %s differ from the game's (game %d bytes, module %zu, first difference at %zd)",
                    KindName(kind), position - p.position, total, firstDiff == SIZE_MAX ? -1 : static_cast<std::ptrdiff_t>(firstDiff));
        }
    } catch (...) {
        row.mismatch = true;
        InterlockedIncrement64(&EU4SB_SaveParallelStats.mismatches);
    }
    ReleaseRuns(kind);
    AppendRow(row);
}

}  // namespace

namespace sb {

void NoteSaveParallelSession(bool active, bool multiplayer) noexcept {
    InterlockedExchange(&g_session, !active ? 0 : (multiplayer ? 2 : 1));
}

void SetSaveParallelAhead(bool on) { g_aheadOn = on; }

bool InstallSaveParallel(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    g_threads = Threads();
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_fileLock = new std::mutex;
    } catch (...) {
        return false;
    }
    const auto value = [&](const auto& symbol, const char* name) { return static_cast<std::size_t>(host.value(symbol, name)); };
    g.provincePtrsBegin = value(sym::save_parallel_provinces_loop, "province_ptrs_begin_offset");
    g.provincePtrsEnd = value(sym::knowledge_core_lists, "province_ptrs_end_offset");
    g.provinceArray = value(sym::save_parallel_provinces_loop, "province_array_offset");
    g.provinceId = value(sym::save_parallel_provinces_loop, "province_id_offset");
    g.provinceSize = value(sym::save_parallel_provinces_loop, "province_size");
    g.provinceSlot = value(sym::save_parallel_provinces_loop, "province_write_slot");
    const auto tokenAt = static_cast<std::int8_t>(value(sym::save_parallel_provinces_loop, "token_offset"));
    g.tokenFlag = static_cast<std::size_t>(static_cast<std::int64_t>(
        static_cast<std::int32_t>(value(sym::save_parallel_provinces_loop, "token_flag_offset")) - tokenAt));
    g.numberType = static_cast<std::int32_t>(value(sym::save_parallel_provinces_loop, "number_token_type"));
    g.equalsType = static_cast<std::int32_t>(value(sym::save_parallel_provinces_loop, "equals_token_type"));
    g.countryCountSlot = value(sym::save_parallel_countries_loop, "country_count_slot");
    g.countryPtrs = value(sym::save_parallel_countries_loop, "country_ptrs_offset");
    g.countryTag = value(sym::save_parallel_countries_loop, "country_tag_offset");
    g.writerLevel = value(sym::variable_write_indent, "writer_level_offset");
    g.writerBinary = value(sym::variable_write_indent, "writer_binary_offset");
    g.writerFile = value(sym::variable_write_text, "writer_file_offset");
    g.fileBlob = value(sym::variable_write_file_data, "file_blob_offset");
    g.fileBuffer = value(sym::variable_write_file_data, "file_buffer_offset");
    g.fileSize = value(sym::variable_write_file_data, "file_size_offset");
    g.filePosition = value(sym::variable_write_file_data, "file_position_offset");
    g.fileCapacity = value(sym::variable_write_file_data, "file_capacity_offset");
    g.fileBad = value(sym::variable_write_file_data, "file_bad_offset");
    g.lookupEntry = value(sym::variable_write_members, "lookup_entry_size");
    // Offsets that would reach past the copies the module makes: every loop is left to the game (checked at the loop,
    // like the file's slots, so a host with other layouts only loses the module's loops).
    g_layoutFits = g.tokenFlag + 1 <= kTokenSize && g.fileBad + 3 <= kStreamSize && g.writerFile + 8 <= kWriterSize;
    const std::size_t textSlot = value(sym::variable_write_text, "file_text_slot");
    g_fileVtable = reinterpret_cast<const void* const*>(
        static_cast<const unsigned char*>(host.address(sym::variable_write_string_slot)) - textSlot);
    // The four write slots from the string write on (the writer calls the string, byte and data writes): the save's
    // file has them all as the memory file's, the data write last, which the module's copies rely on.
    for (std::size_t i = 0; i < std::size(g_fileSlots); ++i) g_fileSlots[i] = textSlot + i * sizeof(void*);
    g_dataWriteAt = host.address(sym::variable_write_file_data);
    g_tokenWrite = reinterpret_cast<TokenWriteFn>(const_cast<unsigned char*>(host.data(sym::token_write)));
    g_keyWrite = reinterpret_cast<KeyWriteFn>(const_cast<unsigned char*>(host.data(sym::key_write)));
    g_dataWrite = host.function(sym::variable_write_file_data);
    g_provincesStart = host.address(sym::save_parallel_provinces);
    g_provincesExit = host.address(sym::save_parallel_provinces_exit);
    g_countriesExit = host.address(sym::save_parallel_countries_exit);
    g_gameDate = host.data(sym::date_holder);
    g_gameStatus = host.data(sym::status_holder);
    g_dateGuard = host.data(sym::date_holder_guard);
    g_statusGuard = host.data(sym::status_holder_guard);
    g_lexerInitialised = host.data(sym::lexer_initialised);
    g_lexerLookup = host.data(sym::lexer_lookup);
    g_lexerUsed = host.data(sym::lexer_used);
    g_nullGovernment = host.data(sym::null_government);
    g_nullTimedModifier = host.data(sym::null_timed_modifier);
    if (g_provincesStart == nullptr || g_provincesExit == nullptr || g_countriesExit == nullptr) return false;
    if (g_aheadOn) g_ahead = new (std::nothrow) Ahead;
    if (g_ahead == nullptr) g_aheadOn = false;

    Undo undo;
    host.hook(g_dateHook, sym::save_date_holder, &DateHolderDetour);
    undo.add(g_dateHook);
    g_dateNext = g_dateHook.next_pointer();
    host.hook(g_statusHook, sym::save_status_holder, &StatusHolderDetour);
    undo.add(g_statusHook);
    g_statusNext = g_statusHook.next_pointer();
    g_cooldownStore = host.replace_block(sym::save_date_holder_cooldown_store, [](anvil::Cpu& cpu) { CooldownStore(cpu); });
    undo.add(g_cooldownStore);
    g_cooldownObject = host.replace_block(sym::save_date_holder_cooldown_object, [](anvil::Cpu& cpu) { CooldownObject(cpu); });
    undo.add(g_cooldownObject);
    g_countryCooldown = host.replace_block(sym::save_date_holder_country_cooldown, [](anvil::Cpu& cpu) { CountryCooldown(cpu); });
    undo.add(g_countryCooldown);
    g_ideaDatesStore = host.replace_block(sym::save_date_holder_idea_dates_store, [](anvil::Cpu& cpu) { IdeaDatesStore(cpu); });
    undo.add(g_ideaDatesStore);
    g_ideaDatesObject = host.replace_block(sym::save_date_holder_idea_dates_object, [](anvil::Cpu& cpu) { IdeaDatesObject(cpu); });
    undo.add(g_ideaDatesObject);
    g_provincesBlock = host.replace_block(sym::save_parallel_provinces, [](anvil::Cpu& cpu) { LoopStart(Kind::Provinces, cpu); });
    undo.add(g_provincesBlock);
    g_countriesBlock = host.replace_block(sym::save_parallel_countries, [](anvil::Cpu& cpu) { LoopStart(Kind::Countries, cpu); });
    undo.add(g_countriesBlock);
    g_join = host.mid_hook(sym::save_parallel_join, [](anvil::Cpu& cpu) { GameStateEnd(cpu); });
    undo.add(g_join);
    if (g_verifyOnly) {
        g_provincesEnd = host.mid_hook(sym::save_parallel_provinces_exit, [] { LoopEnd(Kind::Provinces); });
        undo.add(g_provincesEnd);
        g_countriesEnd = host.mid_hook(sym::save_parallel_countries_exit, [] { LoopEnd(Kind::Countries); });
        undo.add(g_countriesEnd);
    }
    undo.keep();
    InterlockedExchange(&EU4SB_SaveParallelStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_SaveParallelStats.initialized, 1);
    Log(ANVIL_LOG_INFO, "save_parallel: %s the province and country blocks of single-player saves on up to %u threads%s",
        g_verifyOnly ? "checking" : "writing", g_threads, g_aheadOn ? ", beside the rest of the save" : "");
    return true;
}

const void* SaveParallelRunFile() noexcept { return t_runFile; }

void ReportSaveParallel() { LogStats("save_parallel", EU4SB_SaveParallelStats); }

}  // namespace sb
