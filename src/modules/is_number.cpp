// is_number (prototype, off by default): answers 0x6A8C90 with one pass over the text instead of the game's
// std::regex, which it builds again on every call (a locale, the pattern's parse and its heap nodes, the matcher's
// vectors). export_to_variable asks it for every value it exports from a country or a province (0x6A9230,
// 0x6A9810), so a mod that exports many values each day, such as Meiou and Taxes, calls it thousands of times a
// day. is_number_core.hpp says why the two answers are the same.
//
// Hooks the entry of 0x6A8C90. A text longer than is_number::kMaxLength goes to the game's function.
//
// "verify" calls the game's function on every call as well, answers with the game's and counts differences. "on"
// does that for every 64th call and answers with the game's function for good after a difference. A background
// thread writes the counters every 5 s to is_number.tsv in the data directory.
#include "is_number_core.hpp"
#include "../file_write.hpp"
#include "modules.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = calls, hits = calls answered by the module, skips = calls left to the game (long texts, or after a
// difference), verifications = calls compared with the game's answer, mismatches = comparisons that differed,
// cacheDisabled = 1 after a difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_IsNumberStats = SB_STATS_INIT;
}

namespace {

using IsNumberFn = bool (*)(const void* text);

anvil::HookOf<sym::is_number_match> g_hook;
IsNumberFn g_game = nullptr;
bool g_verifyOnly = false;
volatile LONG64 g_checkSequence = 0;
std::size_t g_capacityOffset = 0, g_inlineCapacity = 0;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;
constexpr LONG64 kCheckEvery = 64;

// The text as 0x6A8C90 reads it: the inline buffer while the capacity is below 16, else the pointer at +0.
const char* Text(const void* text) noexcept {
    if (sb::Read<std::size_t>(text, g_capacityOffset) < g_inlineCapacity) return static_cast<const char*>(text);
    return sb::Read<const char*>(text, 0);
}

bool IsNumberDetour(const void* text) {
    InterlockedIncrement64(&EU4SB_IsNumberStats.requests);
    const sb::is_number::Answer answer =
        EU4SB_IsNumberStats.cacheDisabled != 0 ? sb::is_number::Answer::Game : sb::is_number::Match(Text(text));
    if (answer == sb::is_number::Answer::Game) {
        InterlockedIncrement64(&EU4SB_IsNumberStats.skips);
        return g_game(text);
    }
    const bool mine = answer == sb::is_number::Answer::Yes;
    if (g_verifyOnly || (InterlockedIncrement64(&g_checkSequence) % kCheckEvery) == 0) {
        InterlockedIncrement64(&EU4SB_IsNumberStats.verifications);
        const bool game = g_game(text);
        if (game != mine) {
            InterlockedIncrement64(&EU4SB_IsNumberStats.mismatches);
            if (!g_verifyOnly && InterlockedExchange(&EU4SB_IsNumberStats.cacheDisabled, 1) == 0)
                sb::Log(ANVIL_LOG_WARNING, "is_number: an answer differed from the game's; back to the game's function");
        }
        return game;
    }
    InterlockedIncrement64(&EU4SB_IsNumberStats.hits);
    return mine;
}

void WriteFile() {
    const sb::Stats& s = EU4SB_IsNumberStats;
    try {
        std::ostringstream out;
        out << "mode\tcalls\tanswered\tleft_to_game\tverifications\tmismatches\tdisabled\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.skips << "\t"
            << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\is_number.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        if (EU4SB_IsNumberStats.requests != written) {
            written = EU4SB_IsNumberStats.requests;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallIsNumber(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_capacityOffset = static_cast<std::size_t>(host.value(sym::is_number_match, "capacity_offset"));
    g_inlineCapacity = static_cast<std::size_t>(host.value(sym::is_number_match, "inline_capacity"));
    Undo undo;
    host.hook(g_hook, sym::is_number_match, &IsNumberDetour);
    undo.add(g_hook);
    g_game = g_hook.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_IsNumberStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_IsNumberStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows is_number writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "is_number: %s the number test of export_to_variable", g_verifyOnly ? "checking" : "answering");
    return true;
}

}  // namespace sb
