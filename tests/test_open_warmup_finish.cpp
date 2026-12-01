// open_warmup's end of learning at the game-ready event (FinishOpenWarmup), with the module's source
// included so its state is visible: learning stops also when there is no profile to save it to.
#include "../src/modules/open_warmup.cpp"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

int main() {
    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / ("sb-warmup-finish-" + std::to_string(GetCurrentProcessId()) + ".txt");
    {
        HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        assert(h != INVALID_HANDLE_VALUE);
        CloseHandle(h);
    }
    const auto open = [&] {
        HANDLE h = SB_LearnCreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        assert(h != INVALID_HANDLE_VALUE);
        CloseHandle(h);
    };

    // Learning on, as InstallOpenWarmup leaves it; the starter has not set a profile target (no
    // dlc_load.json, or its list is still being built when the game is ready).
    // The table is reserved as InstallOpenWarmup reserves it: a row's pages are committed when it is written.
    const auto state = [](const void* p) {
        MEMORY_BASIC_INFORMATION info{};
        assert(VirtualQuery(p, &info, sizeof(info)) == sizeof(info));
        return info.State;
    };
    g_learn = static_cast<LearnRecord*>(VirtualAlloc(nullptr, sizeof(LearnRecord) * kLearnCapacity, MEM_RESERVE, PAGE_READWRITE));
    assert(g_learn != nullptr && state(g_learn) == MEM_RESERVE);
    g_realCreateFileW = &CreateFileW;
    InterlockedExchange(&EU4SB_OpenWarmupLearn.mode, 1);
    open();
    assert(EU4SB_OpenWarmupLearn.requests == 1 && g_learnNext == 1);
    assert(state(&g_learn[0]) == MEM_COMMIT && g_learn[0].done == 1);
    assert(state(&g_learn[kLearnCapacity / 2]) == MEM_RESERVE);  // rows not written take no memory

    sb::FinishOpenWarmup();
    assert(g_learnStopped == 1 && g_learnWriters == 0);
    // Learning is over: the table's pages went back, its address range stays reserved.
    assert(state(&g_learn[0]) == MEM_RESERVE);
    // Nothing to save to: no profile written, no failure counted.
    assert(EU4SB_OpenWarmupLearn.initialized == 0 && EU4SB_OpenWarmupLearn.cacheDisabled == 0);
    // Opens after ready are forwarded and no longer claim rows.
    open();
    open();
    assert(EU4SB_OpenWarmupLearn.requests == 1 && g_learnNext == 1);

    // With a profile to save to: the rows are read back after the table was only partly committed, a
    // claimed row that was never written (its commit failed) counts as not done, and the profile is saved.
    const fs::path saved = fs::temp_directory_path() / ("sb-warmup-profile-" + std::to_string(GetCurrentProcessId()) + ".txt");
    g_learn = static_cast<LearnRecord*>(VirtualAlloc(nullptr, sizeof(LearnRecord) * kLearnCapacity, MEM_RESERVE, PAGE_READWRITE));
    g_learnStopped = 0;
    g_learnNext = 0;
    g_gameDir = new std::wstring(fs::temp_directory_path().parent_path().wstring() + L"\\sb-no-game-dir");
    g_profileTarget = new std::wstring(saved.wstring());
    open();
    InterlockedIncrement(&g_learnNext);  // claimed, never committed or written
    open();
    assert(g_learnNext == 3 && g_learn[1].done == 0);
    sb::FinishOpenWarmup();
    assert(EU4SB_OpenWarmupLearn.initialized == 1 && EU4SB_OpenWarmupLearn.hits == 1);  // one file, opened twice
    assert(fs::exists(saved) && state(&g_learn[0]) == MEM_RESERVE);

    fs::remove(saved);
    fs::remove(file);
    std::printf("open_warmup finish ok\n");
    return 0;
}
