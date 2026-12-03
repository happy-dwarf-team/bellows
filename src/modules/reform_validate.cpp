// reform_validate (off by default): 0x7B2940, which takes out the government reforms a country no longer
// qualifies for, evaluates each reform's `potential` block twice in a row, once in 0x7A5880 and again at the start
// of 0x7A5AE0, before 0x7A5AE0 evaluates the `valid` block. The module leaves the second `potential` evaluation out
// for the call from 0x7B2940; the reasoning is in reform_validate_core.hpp.
//
// Two mid hooks: at 0x7B29F4 (the first evaluation answered true; the call of 0x7A5AE0 follows) the reform is
// marked on the thread; at 0x7A5B8E (0x7A5AE0's scope is built, its `potential` walk starts) a mark for this reform
// is consumed and the game resumes at 0x7A5BCE, the `valid` walk. Other callers of 0x7A5AE0 run the game's code.
//
// "verify" runs the second evaluation, with the game's triggers in the game's order on 0x7A5AE0's own scope, and
// keeps the game's code for a reform it answers false for; for such a reform it also evaluates `valid`, to tell
// whether the reforms taken out would differ (the module would keep a reform whose `valid` holds). "on" leaves the
// evaluation out and makes the same check on every 256th call of the thread; after a false answer it runs the
// game's code for good. A background thread writes the counters every 5 s to reform_validate.tsv in the data
// directory.
#include "reform_validate_core.hpp"
#include "../file_write.hpp"
#include "modules.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = calls of 0x7A5AE0 from 0x7B2940, hits = second `potential` evaluations left out, verifications = second
// evaluations run by the check, mismatches = second evaluations that answered false, duplicateKeys ("extra") = of
// those, reforms whose `valid` held (the module would have kept a reform the game took out), cacheDisabled = 1 after
// a mismatch in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_ReformValidateStats = SB_STATS_INIT;
}

namespace {

namespace rv = sb::reform_validate;

anvil::Change g_markSite, g_walkSite;
std::uintptr_t g_validWalk = 0;
bool g_verifyOnly = false;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;
constexpr std::uint32_t kCheckEvery = 256;

thread_local rv::Tracker t_tracker;
thread_local std::uint32_t t_sequence = 0;

// 0x7B29F4: r12 = the reform 0x7B2940 passes to 0x7A5AE0 next.
void AtMark(anvil::Cpu& cpu) noexcept {
    rv::Mark(t_tracker, reinterpret_cast<const void*>(cpu.r12));
}

// 0x7A5B8E: rcx = rsi = the reform, the scope is at rbp - 0x79, rbx and rdi are loaded again at 0x7A5BCE.
void AtPotentialWalk(anvil::Cpu& cpu) noexcept {
    const void* reform = reinterpret_cast<const void*>(cpu.rcx);
    if (!rv::Claim(t_tracker, reform)) return;
    sb::Stats& s = EU4SB_ReformValidateStats;
    InterlockedIncrement64(&s.requests);
    if (s.cacheDisabled != 0) return;
    if (g_verifyOnly || (++t_sequence % kCheckEvery) == 0) {
        void* scope = reinterpret_cast<void*>(cpu.rbp - rv::kScope);
        InterlockedIncrement64(&s.verifications);
        if (!rv::EvaluateBlock(reform, rv::kPotential, rv::kPotentialCount, scope)) {
            InterlockedIncrement64(&s.mismatches);
            if (rv::EvaluateBlock(reform, rv::kValid, rv::kValidCount, scope)) InterlockedIncrement64(&s.duplicateKeys);
            if (!g_verifyOnly && InterlockedExchange(&s.cacheDisabled, 1) == 0)
                sb::Log(ANVIL_LOG_WARNING,
                        "reform_validate: a reform's potential block answered false right after true; back to the "
                        "game's code");
            return;  // the game's walk runs and gives the game's answer
        }
        // The second evaluation ran here, with the game's calls: the game resumes after it either way.
        if (!g_verifyOnly) InterlockedIncrement64(&s.hits);
        cpu.rip = g_validWalk;
        return;
    }
    InterlockedIncrement64(&s.hits);
    cpu.rip = g_validWalk;
}

void WriteFile() {
    const sb::Stats& s = EU4SB_ReformValidateStats;
    try {
        std::ostringstream out;
        out << "mode\tcalls\tleft_out\tverifications\tmismatches\twould_keep\tdisabled\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.verifications
            << "\t" << s.mismatches << "\t" << s.duplicateKeys << "\t" << s.cacheDisabled << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\reform_validate.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        if (EU4SB_ReformValidateStats.requests != written) {
            written = EU4SB_ReformValidateStats.requests;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallReformValidate(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_validWalk = reinterpret_cast<std::uintptr_t>(host.address(sym::reform_validate_valid_walk));
    Undo undo;
    g_walkSite = host.mid_hook(sym::reform_validate_potential_walk, &AtPotentialWalk);
    undo.add(g_walkSite);
    // Last: until it is in place no reform is marked, so every walk stays the game's.
    g_markSite = host.mid_hook(sym::reform_validate_mark, &AtMark);
    undo.add(g_markSite);
    undo.keep();
    InterlockedExchange(&EU4SB_ReformValidateStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_ReformValidateStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows reform_validate writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "reform_validate: %s the second evaluation of a reform's potential block",
        g_verifyOnly ? "verifying" : "leaving out");
    return true;
}

}  // namespace sb
