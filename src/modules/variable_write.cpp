// variable_write (prototype, off by default): a save's script variable blocks (0xD7C500) with the game's bytes and
// one write per block.
//
// A province's and a country's script variables go into a save as `variables={ ... }`, one `name=value` line each,
// in name order. 0xD7C500 copies each into a (string, fixed) pair, sorts the pairs and writes every line in five
// calls to the file (indent, name, '=', the value formatted with snprintf, newline), each a strlen and a copy into
// the memory file. Mods that keep thousands of variables per scope (MEIOU and Taxes: 12 M in a save of 1361) spend
// most of a save there.
//
// For a text writer on the memory file the module collects small entries that point at the game's own names, sorts
// them in the game's order (variable_write_core.hpp), formats each value as 0x246BC0 does and passes the block's text
// to the file's data write (0x171F290) once. That write puts its bytes at the file's position as the game's ~5 writes
// per line would. The pieces around each name are the game's: the tab string's first byte times the writer's level,
// the lexer's '=' text and the newline token's text, read on every call. A binary writer, another file, a file
// without its overflow blob (where a write past the buffer is dropped), a lexer or a static token the game has not
// set up yet, and any failure of the module's own allocation go to the game's function.
//
// "verify" never writes: the game's function runs, and the module rebuilds the block and compares it with the bytes
// the game wrote. "on" does the same for every 1024th block and goes back to the game's function for good after a
// difference. A background thread writes the counters every 5 s to variable_write.tsv in the data directory.
//
// With the value variable_write_threads, the provinces' blocks (nine tenths of a M&T save's variable text) are
// formatted ahead on worker threads (variable_write_prefetch.hpp): at the first block of a save the module lists the
// provinces whose maps are not empty, in id order, the order and the set of the game's calls; the main thread then
// takes each finished block instead of building it. The pieces around each line are those of the session's first
// call; a call with other pieces builds its block itself. "verify" and the sampled check compare the taken blocks with
// the game's bytes as before.
#include "modules.hpp"
#include "../file_write.hpp"
#include "variable_write_core.hpp"
#include "variable_write_prefetch.hpp"

#include <algorithm>
#include <bit>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

extern "C" {
// requests = blocks the module wrote or checked, hits = their variables, misses = blocks left to the game because
// it was not ready (binary writer, another file, no blob, lexer or tokens not set up), skips = all blocks left to the
// game, verifications = blocks compared with the game's bytes, mismatches = comparisons that differed,
// cacheDisabled = 1 after a mismatch in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_VariableWriteStats = SB_STATS_INIT;
}

namespace {

using MembersFn = void (*)(void* vars, void* writer);
using WriteDataFn = void (*)(void* file, const void* data, std::uint64_t size);

anvil::HookOf<sym::variable_write_members> g_hook;
MembersFn g_game = nullptr;
WriteDataFn g_writeData = nullptr;
const void* g_fileVtable = nullptr;

struct Layout {
    std::size_t listHead, nodeKey, keyValue, entrySize;
    std::size_t writerBinary, writerLevel, writerFile;
    std::size_t fileType, fileBlob, fileCapacity, filePosition, fileBuffer, fileBad;
    std::int32_t maxIndent;
} g_layout;

const unsigned char* g_lexerInitialised = nullptr;
const unsigned char* const* g_lexerLookup = nullptr;
const int* g_lexerUsed = nullptr;
const unsigned char* g_tabString = nullptr;
const int* g_tabGuard = nullptr;
const int* g_newlineGuard = nullptr;
const char* g_newlineText = nullptr;

bool g_verifyOnly = false;
volatile LONG64 g_checkSequence = 0;
volatile LONG64 g_bytes = 0, g_moduleTicks = 0, g_gameTicks = 0, g_gameBlocks = 0, g_failures = 0;
volatile LONG64 g_runBlocks = 0;  // blocks written into a run of save_parallel
volatile LONG g_firstMismatchLogged = 0;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

// variable_write_threads: the world the provinces come from, the session of the save being written and its counters.
bool g_threadsWanted = false;
unsigned g_threads = 0;
const unsigned char* const* g_gameState = nullptr;
std::size_t g_provincePtrsBegin = 0, g_provincePtrsEnd = 0, g_provinceVars = 0;
constexpr std::size_t kMapSize = 0x20;            // the map's element count inside the variables object
constexpr std::size_t kAhead = 512;               // blocks the workers may finish past the main thread's last take
constexpr std::size_t kMaxProvinces = 1u << 20;   // a sanity bound on the province list
constexpr double kSessionSeconds = 60.0;          // a session never outlives this, whatever the file positions say
constexpr auto kFence = std::chrono::milliseconds(100);  // a run of provinces without variables takes tens of ms
struct Session {
    std::unique_ptr<sb::vw::Prefetch> prefetch;
    const void* file = nullptr;
    std::int32_t lastPosition = 0;
    std::int64_t started = 0;
    DWORD thread = 0;
    sb::vw::Pieces pieces;
};
Session* g_session = nullptr;
volatile LONG g_sessionBusy = 0;
volatile LONG64 g_sessions = 0, g_listed = 0, g_ready = 0, g_waited = 0, g_self = 0, g_failed = 0, g_notListed = 0;
volatile LONG64 g_otherPieces = 0, g_waitTicks = 0, g_startTicks = 0, g_cancelled = 0;

template <class T>
T At(const void* base, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(base) + offset, sizeof value);
    return value;
}

// An MSVC thread-safe static: 0 before its first use, -1 while one thread sets it up, its epoch afterwards.
bool Initialised(const int* guard) noexcept {
    const int g = *guard;
    return g != 0 && g != -1;
}

std::int64_t Ticks() noexcept {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

// The file the module can write to, with the pieces around each line; null to leave the block to the game.
void* Prepare(const void* writer, sb::vw::Pieces& pieces) {
    const Layout& l = g_layout;
    if (At<unsigned char>(writer, l.writerBinary) != 0) return nullptr;
    void* file = At<void*>(writer, l.writerFile);
    if (file == nullptr || At<const void*>(file, 0) != g_fileVtable) return nullptr;
    if (At<std::int32_t>(file, l.fileType) == 2) return nullptr;
    // Without a blob a write past the buffer is dropped. A run of save_parallel has none, but there the item is then
    // written again in a larger buffer.
    if (At<void*>(file, l.fileBlob) == nullptr && file != sb::SaveParallelRunFile()) return nullptr;
    if (*g_lexerInitialised == 0 || !Initialised(g_tabGuard) || !Initialised(g_newlineGuard)) return nullptr;
    const unsigned char* lookup = *g_lexerLookup;
    if (lookup == nullptr) return nullptr;
    const unsigned char* equals = lookup + (*g_lexerUsed >= 1 ? l.entrySize : 0);
    const std::int32_t level = At<std::int32_t>(writer, l.writerLevel);
    pieces.indent = sb::vw::Indent(level < l.maxIndent ? level : l.maxIndent, sb::vw::StringText(g_tabString)[0]);
    pieces.equals = sb::vw::CText(sb::vw::StringText(equals));
    pieces.newline = sb::vw::CText(g_newlineText);
    return file;
}

// The node list of the map in `vars`, in list order, as entries.
void Collect(const void* vars, std::vector<sb::vw::Entry>& entries) {
    const Layout& l = g_layout;
    entries.clear();
    const unsigned char* head = At<const unsigned char*>(vars, l.listHead);
    for (const unsigned char* node = At<const unsigned char*>(head, 0); node != head; node = At<const unsigned char*>(node, 0)) {
        const unsigned char* key = node + l.nodeKey;
        entries.push_back(sb::vw::MakeEntry(sb::vw::StringText(key), At<std::int32_t>(key, l.keyValue)));
    }
}

double Seconds(std::int64_t ticks) noexcept {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return static_cast<double>(ticks) / static_cast<double>(f.QuadPart);
}

bool SamePieces(const sb::vw::Pieces& a, const sb::vw::Pieces& b) noexcept {
    return a.indent == b.indent && a.equals == b.equals && a.newline == b.newline;
}

// A new session for the save that writes to `file`: the provinces with variables, in id order, and the workers.
Session* StartSession(const void* file, const sb::vw::Pieces& pieces, std::int64_t now) {
    const unsigned char* state = *g_gameState;
    if (state == nullptr) return nullptr;
    const auto begin = At<const unsigned char* const*>(state, g_provincePtrsBegin);
    const auto end = At<const unsigned char* const*>(state, g_provincePtrsEnd);
    if (begin == nullptr || end < begin || static_cast<std::size_t>(end - begin) > kMaxProvinces) return nullptr;
    std::vector<const void*> order;
    order.reserve(static_cast<std::size_t>(end - begin));
    for (auto p = begin; p != end; ++p) {
        if (*p == nullptr) continue;
        const unsigned char* vars = *p + g_provinceVars;
        if (At<std::uint64_t>(vars, kMapSize) != 0) order.push_back(vars);
    }
    auto session = std::make_unique<Session>();
    session->file = file;
    session->started = now;
    session->thread = GetCurrentThreadId();
    session->pieces = pieces;
    session->prefetch = std::make_unique<sb::vw::Prefetch>(std::move(order), kAhead, kFence);
    const sb::vw::Pieces shared = pieces;
    session->prefetch->Start(
        [shared](const void* vars, std::string& out, std::size_t& count) {
            thread_local std::vector<sb::vw::Entry> entries;
            Collect(vars, entries);
            sb::vw::Sort(entries);
            sb::vw::Emit(entries, shared, out);
            count = entries.size();
            return true;
        },
        g_threads);
    InterlockedIncrement64(&g_sessions);
    InterlockedAdd64(&g_listed, static_cast<LONG64>(session->prefetch->size()));
    return session.release();
}

void EndSession() {
    if (g_session == nullptr) return;
    InterlockedAdd64(&g_cancelled, static_cast<LONG64>(g_session->prefetch->cancelled()));
    delete g_session;  // stops and joins the workers
    g_session = nullptr;
}

// The block of `vars` from the save's session, true with `text` and `count` filled; false to build it here.
bool TakePrefetched(const void* vars, const void* file, const sb::vw::Pieces& pieces, std::string& text, std::size_t& count) {
    if (InterlockedCompareExchange(&g_sessionBusy, 1, 0) != 0) return false;  // another thread is in a save
    bool taken = false;
    try {
        const std::int64_t now = Ticks();
        const std::int32_t position = At<std::int32_t>(file, g_layout.filePosition);
        Session* s = g_session;
        if (s != nullptr && (s->file != file || position < s->lastPosition || s->thread != GetCurrentThreadId() ||
                             Seconds(now - s->started) > kSessionSeconds)) {
            EndSession();
            s = nullptr;
        }
        if (s == nullptr) {
            g_session = s = StartSession(file, pieces, now);
            InterlockedAdd64(&g_startTicks, Ticks() - now);
        }
        if (s != nullptr) {
            s->lastPosition = position;
            if (!SamePieces(s->pieces, pieces)) {
                InterlockedIncrement64(&g_otherPieces);
            } else {
                const std::int64_t t0 = Ticks();
                switch (s->prefetch->TakeBlock(vars, text, count)) {
                    case sb::vw::Prefetch::Take::Ready: InterlockedIncrement64(&g_ready); taken = true; break;
                    case sb::vw::Prefetch::Take::Waited:
                        InterlockedIncrement64(&g_waited);
                        InterlockedAdd64(&g_waitTicks, Ticks() - t0);
                        taken = true;
                        break;
                    case sb::vw::Prefetch::Take::Self: InterlockedIncrement64(&g_self); break;
                    case sb::vw::Prefetch::Take::Failed: InterlockedIncrement64(&g_failed); break;
                    case sb::vw::Prefetch::Take::NotListed: InterlockedIncrement64(&g_notListed); break;
                }
            }
        }
    } catch (...) {
        InterlockedIncrement64(&g_failures);
        taken = false;
    }
    InterlockedExchange(&g_sessionBusy, 0);
    return taken;
}

// The bytes [position, position + size) of the memory file: below the capacity in its buffer, above it in its blob.
bool ReadBack(const void* file, std::int32_t position, std::size_t size, std::string& out) {
    const Layout& l = g_layout;
    const std::int32_t capacity = At<std::int32_t>(file, l.fileCapacity);
    const char* buffer = At<const char*>(file, l.fileBuffer);
    const void* blob = At<const void*>(file, l.fileBlob);
    const char* blobBegin = blob != nullptr ? At<const char*>(blob, 0) : nullptr;
    const char* blobEnd = blob != nullptr ? At<const char*>(blob, 8) : nullptr;
    out.resize(size);
    for (std::size_t i = 0; i < size; ++i) {
        const std::int64_t at = static_cast<std::int64_t>(position) + static_cast<std::int64_t>(i);
        if (at < capacity) {
            if (buffer == nullptr) return false;
            out[i] = buffer[at];
        } else {
            const std::int64_t b = at - capacity;
            if (b >= blobEnd - blobBegin) return false;
            out[i] = blobBegin[b];
        }
    }
    return true;
}

void LogMismatch(std::int32_t position, const std::string& game, const std::string& ours) {
    if (InterlockedExchange(&g_firstMismatchLogged, 1) != 0) return;
    std::size_t at = 0;
    while (at < game.size() && at < ours.size() && game[at] == ours[at]) ++at;
    const auto slice = [at](const std::string& s) {
        std::string out;
        for (std::size_t i = at; i < s.size() && i < at + 40; ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (c >= 0x20 && c < 0x7F) out += static_cast<char>(c);
            else {
                char hex[8];
                std::snprintf(hex, sizeof hex, "\\x%02X", c);
                out += hex;
            }
        }
        return out;
    };
    sb::Log(ANVIL_LOG_WARNING, "variable_write: a block at file offset %d differs from the game's at byte %zu (%zu and %zu bytes): game '%s', module '%s'",
            position, at, game.size(), ours.size(), slice(game).c_str(), slice(ours).c_str());
}

void WriteMembersDetour(void* vars, void* writer) {
    sb::Stats& s = EU4SB_VariableWriteStats;
    thread_local std::vector<sb::vw::Entry> entries;
    thread_local std::string text;
    thread_local std::string game;
    sb::vw::Pieces pieces;
    void* file = nullptr;
    if (s.cacheDisabled == 0) {
        try {
            file = Prepare(writer, pieces);
            if (file == nullptr) InterlockedIncrement64(&s.misses);
        } catch (...) {
            file = nullptr;
            InterlockedIncrement64(&g_failures);
        }
    }
    if (file == nullptr) {
        InterlockedIncrement64(&s.skips);
        return g_game(vars, writer);
    }
    // A run of save_parallel: its blocks are built here, since the blocks prepared ahead follow the save's own file.
    const bool inRun = file == sb::SaveParallelRunFile();
    const bool check = g_verifyOnly || (InterlockedIncrement64(&g_checkSequence) & 1023) == 0;
    const std::int64_t t0 = Ticks();
    std::size_t count = 0;
    try {
        if (inRun || !g_threadsWanted || !TakePrefetched(vars, file, pieces, text, count)) {
            Collect(vars, entries);
            sb::vw::Sort(entries);
            sb::vw::Emit(entries, pieces, text);
            count = entries.size();
        }
    } catch (...) {
        InterlockedIncrement64(&g_failures);
        InterlockedIncrement64(&s.skips);
        return g_game(vars, writer);
    }
    const std::int64_t t1 = Ticks();
    InterlockedIncrement64(&s.requests);
    InterlockedAdd64(&s.hits, static_cast<LONG64>(count));
    InterlockedAdd64(&g_bytes, static_cast<LONG64>(text.size()));
    InterlockedAdd64(&g_moduleTicks, t1 - t0);
    if (inRun) InterlockedIncrement64(&g_runBlocks);
    if (!check) {
        if (!text.empty()) g_writeData(file, text.data(), text.size());
        return;
    }
    // The game's block, then its bytes read back and compared with the module's.
    const std::int32_t before = At<std::int32_t>(file, g_layout.filePosition);
    g_game(vars, writer);
    InterlockedAdd64(&g_gameTicks, Ticks() - t1);
    InterlockedIncrement64(&g_gameBlocks);
    if (inRun && At<unsigned char>(file, g_layout.fileBad) != 0) return;  // it did not fit: written again, and checked then
    const std::int32_t after = At<std::int32_t>(file, g_layout.filePosition);
    InterlockedIncrement64(&s.verifications);
    bool same = false;
    try {
        same = after - before == static_cast<std::int64_t>(text.size()) &&
               ReadBack(file, before, text.size(), game) && game == text;
        if (!same) {
            if (after > before) ReadBack(file, before, static_cast<std::size_t>(after - before), game);
            LogMismatch(before, game, text);
        }
    } catch (...) {
        InterlockedIncrement64(&g_failures);
    }
    if (!same) {
        InterlockedIncrement64(&s.mismatches);
        if (!g_verifyOnly && InterlockedExchange(&s.cacheDisabled, 1) == 0)
            sb::Log(ANVIL_LOG_WARNING, "variable_write: a block differed from the game's; back to the game's function");
    }
}

void WriteFile() {
    const sb::Stats& s = EU4SB_VariableWriteStats;
    try {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        const auto ms = [&f](LONG64 ticks) { return static_cast<double>(ticks) * 1000.0 / static_cast<double>(f.QuadPart); };
        std::ostringstream out;
        // threads..start_ms: variable_write_threads (0 threads = the value is off). listed = province blocks the
        // sessions listed; ready/waited = blocks taken from a worker (waited: the main thread waited for it, wait_ms in
        // all); self = listed blocks the main thread built; not_listed = blocks of a session outside its list
        // (countries); other_pieces = calls whose indent or tokens differed from the session's first call.
        // run_blocks = blocks written into a run of save_parallel (module_ms is then the sum over its threads).
        out << "mode\tblocks\tvariables\tbytes\tmodule_ms\tgame_blocks\tgame_ms\tnot_ready\tleft_to_game\tverifications\tmismatches\tdisabled\tfailures"
            << "\tthreads\tsessions\tlisted\tready\twaited\tself\tworker_failed\tnot_listed\tother_pieces\tcancelled\twait_ms\tstart_ms\trun_blocks\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << g_bytes << "\t" << ms(g_moduleTicks)
            << "\t" << g_gameBlocks << "\t" << ms(g_gameTicks) << "\t" << s.misses << "\t" << s.skips << "\t" << s.verifications << "\t"
            << s.mismatches << "\t" << s.cacheDisabled << "\t" << g_failures << "\t" << (g_threadsWanted ? g_threads : 0) << "\t"
            << g_sessions << "\t" << g_listed << "\t" << g_ready << "\t" << g_waited << "\t" << g_self << "\t" << g_failed << "\t"
            << g_notListed << "\t" << g_otherPieces << "\t" << g_cancelled << "\t" << ms(g_waitTicks) << "\t" << ms(g_startTicks) << "\t" << g_runBlocks << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\variable_write.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_VariableWriteStats.requests + EU4SB_VariableWriteStats.skips;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

void SetVariableWriteThreads(bool on) { g_threadsWanted = on; }

bool InstallVariableWrite(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    const auto value = [&](const auto& symbol, const char* name) { return static_cast<std::size_t>(host.value(symbol, name)); };
    Layout& l = g_layout;
    l.listHead = value(sym::variable_write_members, "list_head_offset");
    l.nodeKey = value(sym::variable_write_members, "node_key_offset");
    l.keyValue = value(sym::variable_write_members, "key_value_offset");
    l.entrySize = value(sym::variable_write_members, "lookup_entry_size");
    l.writerBinary = value(sym::variable_write_indent, "writer_binary_offset");
    l.writerLevel = value(sym::variable_write_indent, "writer_level_offset");
    l.maxIndent = static_cast<std::int32_t>(value(sym::variable_write_indent, "max_indent"));
    l.writerFile = value(sym::variable_write_text, "writer_file_offset");
    l.fileType = value(sym::variable_write_file_string, "file_type_offset");
    l.fileBlob = value(sym::variable_write_file_data, "file_blob_offset");
    l.fileCapacity = value(sym::variable_write_file_data, "file_capacity_offset");
    l.filePosition = value(sym::variable_write_file_data, "file_position_offset");
    l.fileBuffer = value(sym::variable_write_file_data, "file_buffer_offset");
    l.fileBad = value(sym::variable_write_file_data, "file_bad_offset");
    const std::size_t textSlot = value(sym::variable_write_text, "file_text_slot");
    g_fileVtable = static_cast<const unsigned char*>(host.address(sym::variable_write_string_slot)) - textSlot;
    g_lexerInitialised = host.data(sym::lexer_initialised);
    g_lexerLookup = host.data(sym::lexer_lookup);
    g_lexerUsed = host.data(sym::lexer_used);
    g_tabString = host.data(sym::tab_string);
    g_tabGuard = host.data(sym::tab_guard);
    g_newlineGuard = host.data(sym::newline_guard);
    g_newlineText = host.data(sym::newline_text);
    g_writeData = host.function(sym::variable_write_file_data);
    if (g_threadsWanted) {
        // The game state's province pointers (+0x1C90..+0x1C98) and a province's variables object (+0x238); without
        // them the module still writes every block on the main thread.
        try {
            g_gameState = host.data(sym::game_root);
            g_provincePtrsBegin = static_cast<std::size_t>(host.value(sym::knowledge_core_lists, "province_ptrs_begin_offset"));
            g_provincePtrsEnd = static_cast<std::size_t>(host.value(sym::knowledge_core_lists, "province_ptrs_end_offset"));
            g_provinceVars = static_cast<std::size_t>(host.value(sym::variable_read_owner, "province_variables_offset"));
        } catch (...) {
            g_threadsWanted = false;
            Log(ANVIL_LOG_WARNING, "variable_write: the province list is not available; variable_write_threads off");
        }
        // One CPU of the process mask stays the main thread's; at most seven workers.
        DWORD_PTR process = 0, system = 0;
        const unsigned cpus = GetProcessAffinityMask(GetCurrentProcess(), &process, &system) ? std::popcount(process) : 1;
        g_threads = std::clamp(cpus, 1u, 8u) - 1;
        if (g_threads == 0) g_threadsWanted = false;
    }
    Undo undo;
    host.hook(g_hook, sym::variable_write_members, &WriteMembersDetour);
    undo.add(g_hook);
    g_game = g_hook.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_VariableWriteStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_VariableWriteStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows variable_write writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "variable_write: %s the script variable blocks of saves%s", g_verifyOnly ? "verifying" : "writing",
        g_threadsWanted ? (", province blocks ahead on " + std::to_string(g_threads) + " threads").c_str() : "");
    return true;
}

}  // namespace sb
