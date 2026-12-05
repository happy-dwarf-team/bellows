// variable_op (prototype, off by default): change_variable, subtract_variable, multiply_variable and
// divide_variable store their result in the entry their own lookup found, without the store's second lookup.
//
// Each of the four effects (0x6636D0, 0x663C40, 0x6641B0, 0x664740) looks the target up in the scope's variables
// with the game's hash and bucket walk 0x1FD1A0 and keeps the result in its frame, reads the other operand
// (0xD7CE90, a read), computes the value and stores it with 0xD7C450, which hashes the name and walks the bucket
// again (variable_op_core.hpp). Mods that script with variables at scale (MEIOU and Taxes: a census pulse of tens
// of thousands of these effects) pay that second lookup on every one.
//
// The module redirects the four calls of 0xD7C450. When the effect's walk found the node, the module writes the
// value there, which is what 0xD7C450 does with the node it finds; a new variable (no node) and a call that does not
// come straight from one of the four sites go to the game's store. The arithmetic, the operand reads and the
// error.log lines stay the game's. No state: nothing to drop on a clear or a load.
//
// "verify" runs the game's store on every call and checks that it wrote the module's node (the node is marked
// first and restored on a difference). "on" does the same for every 1024th call and goes back to the game's store
// for good after a difference. A background thread writes the counters every 5 s to variable_op.tsv in the data
// directory.
#include "modules.hpp"
#include "../file_write.hpp"
#include "variable_op_core.hpp"

#include <intrin.h>

#include <sstream>
#include <string>

extern "C" {
// requests = stores the four sites made, hits = stores written by the module, misses = stores of a new variable
// (the game's store ran), skips = stores left to the game for another reason (a caller that is not the site's
// own, the module off after a mismatch), verifications = stores checked against the game's, mismatches = checks
// where the game wrote another node, cacheDisabled = 1 after a mismatch in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_VariableOpStats = SB_STATS_INIT;
}

namespace {

using StoreFn = void (*)(void* vars, const void* name, const std::int32_t* value);

constexpr int kSites = 4;
anvil::FunctionHook<void(void*, const void*, const std::int32_t*)> g_sites[kSites];
StoreFn g_next[kSites] = {};
std::uintptr_t g_return[kSites] = {};  // the game's return address of each site (call + 5)
sb::vo::Frame g_frame[kSites];
bool g_verifyOnly = false;
LONG64 g_checkSequence = 0;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

void Bump(volatile LONG64& counter) noexcept { counter = counter + 1; }  // approximate, no lock on the hot path

template <int I> void Store(void* vars, const void* name, const std::int32_t* value) {
    sb::Stats& s = EU4SB_VariableOpStats;
    auto* slot = static_cast<const unsigned char*>(_AddressOfReturnAddress());
    std::uintptr_t ret = 0;
    std::memcpy(&ret, slot, sizeof(ret));
    if (ret != g_return[I] || s.cacheDisabled != 0) {
        Bump(s.skips);
        return g_next[I](vars, name, value);
    }
    Bump(s.requests);
    void* node = sb::vo::FoundNode(slot + 8, g_frame[I], vars);
    if (node == nullptr) {
        Bump(s.misses);
        return g_next[I](vars, name, value);
    }
    if (g_verifyOnly || (++g_checkSequence & 1023) == 0) {
        Bump(s.verifications);
        const std::int32_t before = sb::vo::Value(node);
        sb::vo::Store(node, ~*value);
        g_next[I](vars, name, value);
        if (sb::vo::Value(node) != *value) {
            sb::vo::Store(node, before);
            InterlockedIncrement64(&s.mismatches);
            if (!g_verifyOnly && InterlockedExchange(&s.cacheDisabled, 1) == 0)
                sb::Log(ANVIL_LOG_WARNING, "variable_op: the game's store wrote another entry; back to the game's store");
        }
        return;
    }
    Bump(s.hits);
    sb::vo::Store(node, *value);
}

constexpr StoreFn kTargets[kSites] = {&Store<0>, &Store<1>, &Store<2>, &Store<3>};

void WriteFile() {
    const sb::Stats& s = EU4SB_VariableOpStats;
    try {
        std::ostringstream out;
        out << "mode\trequests\thits\tnew_variable\tskips\tverifications\tmismatches\tdisabled\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.misses << "\t"
            << s.skips << "\t" << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\variable_op.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_VariableOpStats.requests + EU4SB_VariableOpStats.skips;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

template <class Fn, class Call>
void Site(anvil::Host& host, sb::Undo& undo, int i, const Fn& fn, const Call& call) {
    g_frame[i].findOut = static_cast<std::size_t>(host.value(fn, "find_out"));
    g_frame[i].nodeOffset = static_cast<std::size_t>(host.value(fn, "found_node"));
    g_return[i] = reinterpret_cast<std::uintptr_t>(host.address(call)) + 5;
    host.redirect(g_sites[i], call, kTargets[i]);
    undo.add(g_sites[i]);
    g_next[i] = g_sites[i].next_pointer();
}

}  // namespace

namespace sb {

void ReportVariableOp() {
    if (EU4SB_VariableOpStats.initialized != 0) WriteFile();
}

bool InstallVariableOp(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    Undo undo;
    Site(host, undo, 0, sym::variable_op_change, sym::variable_op_change_call);
    Site(host, undo, 1, sym::variable_op_subtract, sym::variable_op_subtract_call);
    Site(host, undo, 2, sym::variable_op_multiply, sym::variable_op_multiply_call);
    Site(host, undo, 3, sym::variable_op_divide, sym::variable_op_divide_call);
    undo.keep();
    InterlockedExchange(&EU4SB_VariableOpStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_VariableOpStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows variable_op writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "variable_op: %s the stores of four variable effects", g_verifyOnly ? "verifying" : "answering");
    return true;
}

}  // namespace sb
