// save_parallel: runs cover every item once in list order, buffers grow as documented, and the pool runs every task
// once across the workers and the caller, with each worker's start and per-job preparation, job after job. The last
// part models the module: items written into per-run buffers on the pool and appended in order give the same bytes
// as one serial pass, also when runs must grow their buffers. A refused file or a failed run leaves the file
// untouched for the game's own loop, which writes the whole loop.
#include "../src/modules/save_parallel_core.hpp"

#include <atomic>
#include <cassert>
#include <cstdio>
#include <functional>
#include <mutex>
#include <new>
#include <set>
#include <string>
#include <thread>
#include <utility>

namespace sp = sb::save_parallel;

namespace {

thread_local int t_started = 0;
thread_local int t_prepared = 0;

// An item's text: its index and a length that varies a lot between items.
std::string Item(std::uint32_t i) {
    std::string s = "-" + std::to_string(i + 1) + "={\n";
    s.append((i * 7919u) % 3000u, static_cast<char>('a' + i % 26));
    s += "\n}\n";
    return s;
}

// A run written into a fixed buffer: false (the "bad" file) when it does not fit.
bool WriteRun(sp::Range r, std::vector<char>& buffer, std::size_t& size) {
    size = 0;
    for (std::uint32_t i = r.begin; i < r.end; ++i) {
        const std::string s = Item(i);
        if (size + s.size() > buffer.size()) return false;
        std::copy(s.begin(), s.end(), buffer.begin() + static_cast<std::ptrdiff_t>(size));
        size += s.size();
    }
    return true;
}

}  // namespace

int main() {
    // Split: contiguous, in order, every item once, sizes within one.
    for (std::uint32_t count : {0u, 1u, 7u, 64u, 1380u, 4942u}) {
        for (std::uint32_t parts : {0u, 1u, 3u, 56u, 64u, 100000u}) {
            const auto runs = sp::Split(count, parts);
            if (count == 0 || parts == 0) {
                assert(runs.empty());
                continue;
            }
            assert(runs.size() == std::min(count, parts));
            std::uint32_t at = 0, least = UINT32_MAX, most = 0;
            for (const auto& r : runs) {
                assert(r.begin == at && r.end > r.begin);
                least = std::min(least, r.end - r.begin);
                most = std::max(most, r.end - r.begin);
                at = r.end;
            }
            assert(at == count && most - least <= 1);
        }
    }

    // Capacities.
    assert(sp::StartCapacity(0) == sp::kFirstCapacity);
    assert(sp::StartCapacity(4'000'000) == 5'000'000);
    assert(sp::StartCapacity(std::size_t{2} << 30) == sp::kMostCapacity);
    assert(sp::GrowCapacity(100) == 2 * sp::kFirstCapacity);
    assert(sp::GrowCapacity(3'000'000) == 6'000'000);
    assert(sp::GrowCapacity(sp::kMostCapacity - 1) == sp::kMostCapacity);
    assert(sp::GrowCapacity(sp::kMostCapacity) == 0);

    // The pool: each task once, the workers' start once each, the preparation once per worker per job.
    {
        std::atomic<int> starts{0};
        sp::Pool pool(7, [&] {
            t_started = 1;
            starts.fetch_add(1);
        });
        assert(pool.workers() == 7);
        for (int job = 0; job < 50; ++job) {
            const std::size_t tasks = static_cast<std::size_t>(job % 7 == 0 ? 0 : 1 + job * 13);
            std::vector<std::atomic<int>> seen(tasks);
            std::atomic<int> prepared{0};
            std::mutex m;
            std::set<std::thread::id> who;
            pool.Run(
                tasks,
                [&] {
                    assert(t_started == 1);
                    t_prepared = job + 1;
                    prepared.fetch_add(1);
                },
                [&](std::size_t i) {
                    seen[i].fetch_add(1);
                    if (std::this_thread::get_id() != std::thread::id{}) {
                        std::lock_guard lock(m);
                        who.insert(std::this_thread::get_id());
                    }
                });
            for (auto& s : seen) assert(s.load() == 1);
            assert(prepared.load() == 7);  // every worker prepares, also for an empty job
        }
        assert(starts.load() == 7);
    }

    // The module's scheme: runs on the pool into their own buffers (growing on "bad"), appended in order, are the
    // serial bytes.
    {
        const std::uint32_t count = 4942;
        std::string serial;
        for (std::uint32_t i = 0; i < count; ++i) serial += Item(i);
        sp::Pool pool(7, nullptr);
        const auto runs = sp::Split(count, 8 * sp::kRunsPerThread);
        std::vector<std::vector<char>> buffers(runs.size());
        std::vector<std::size_t> sizes(runs.size()), grows(runs.size());
        for (auto& b : buffers) b.resize(1024);  // far too small: every run grows
        pool.Run(runs.size(), nullptr, [&](std::size_t r) {
            std::size_t size = 0;
            while (!WriteRun(runs[r], buffers[r], size)) {
                const std::size_t next = sp::GrowCapacity(buffers[r].size());
                assert(next != 0);
                buffers[r].resize(next);
                ++grows[r];
            }
            sizes[r] = size;
        });
        std::string joined;
        for (std::size_t r = 0; r < runs.size(); ++r) joined.append(buffers[r].data(), sizes[r]);
        assert(joined == serial);
        std::size_t grown = 0;
        for (auto g : grows) grown += g;
        std::printf("runs %zu, bytes %zu, grows %zu\n", runs.size(), joined.size(), grown);
    }
    // The loop's start: a file the module refuses (here a data write slot that is not the memory file's data write)
    // or a run it cannot write leaves the file untouched, and the game's own loop then writes every item, so the save
    // is whole either way; with the right slots the module's runs give the same bytes and the game's loop is skipped.
    {
        const std::uint32_t count = 500;
        std::string serial;
        for (std::uint32_t i = 0; i < count; ++i) serial += Item(i);
        int stringWrite = 0, numberWrite = 0, byteWrite = 0, dataWrite = 0, otherWrite = 0;
        const void* memory[8] = {nullptr, nullptr, &stringWrite, &numberWrite, &byteWrite, &dataWrite, nullptr, nullptr};
        const std::size_t slots[4] = {2 * sizeof(void*), 3 * sizeof(void*), 4 * sizeof(void*), 5 * sizeof(void*)};
        const auto save = [&](const void* const* vtable, bool runFails, std::string& file, const char*& reason) {
            std::vector<std::string> runs;
            const auto write = [&]() -> const char* {
                if (runFails) return "run too large";
                for (const sp::Range r : sp::Split(count, 8)) {
                    std::string run;
                    for (std::uint32_t i = r.begin; i < r.end; ++i) run += Item(i);
                    runs.push_back(std::move(run));
                }
                return nullptr;
            };
            const auto finish = [&]() -> const char* {
                for (const std::string& run : runs) file += run;  // the data write, in list order
                return nullptr;
            };
            const bool taken = sp::TakeLoop(sp::FileRefusal(vtable, memory, slots, &dataWrite), reason, write, finish);
            if (!taken) {
                assert(file.empty());  // nothing of the loop reached the file before the game's loop
                for (std::uint32_t i = 0; i < count; ++i) file += Item(i);
            }
            return taken;
        };
        const void* badData[8] = {nullptr, nullptr, &stringWrite, &numberWrite, &byteWrite, &otherWrite, nullptr, nullptr};
        const void* otherFile[8] = {nullptr, nullptr, &otherWrite, &numberWrite, &byteWrite, &dataWrite, nullptr, nullptr};
        const void* memoryOther[8] = {nullptr, nullptr, &stringWrite, &numberWrite, &byteWrite, &otherWrite, nullptr, nullptr};
        assert(sp::FileRefusal(memory, memory, slots, &dataWrite) == nullptr);
        assert(std::string(sp::FileRefusal(badData, memory, slots, &dataWrite)) == "not a memory file");
        assert(std::string(sp::FileRefusal(otherFile, memory, slots, &dataWrite)) == "not a memory file");
        // The memory file itself with another data write: the slot check that install used to make.
        assert(std::string(sp::FileRefusal(memoryOther, memoryOther, slots, &dataWrite)) == "data write slot");
        struct Case {
            const void* const* vtable;
            bool runFails;
            bool taken;
            const char* reason;
        };
        for (const Case c : {Case{memory, false, true, ""}, Case{memoryOther, false, false, "not a memory file"},
                             Case{badData, false, false, "not a memory file"}, Case{memory, true, false, "run too large"}}) {
            std::string file;
            const char* reason = "";
            assert(save(c.vtable, c.runFails, file, reason) == c.taken);
            assert(std::string(reason) == c.reason);
            assert(file == serial);
        }
        // A bad slot on a memory file whose own vtable has it: refused at the loop, written whole by the game.
        {
            std::string file;
            const char* reason = "";
            const bool taken = sp::TakeLoop(sp::FileRefusal(memoryOther, memoryOther, slots, &dataWrite), reason,
                                            [] { return static_cast<const char*>(nullptr); },
                                            [&] { file += "partial"; return static_cast<const char*>(nullptr); });
            assert(!taken && std::string(reason) == "data write slot" && file.empty());
            for (std::uint32_t i = 0; i < count; ++i) file += Item(i);
            assert(file == serial);
        }
    }
    // "Ahead": the pool takes the job while the caller does something else, then helps and waits; and the pieces go
    // out as the game writes them: the provinces, what came between the loops, the countries, the rest.
    {
        struct Text : std::string {
            using std::string::string;
            std::size_t size = 0;
        };
        sp::Pool pool(3, nullptr);
        std::string serial;
        for (std::uint32_t i = 0; i < 200; ++i) serial += Item(i);
        const std::string between = "}\ncountries={\n", after = "}\nrest={ 1 2 3 }\n";
        serial += between;
        for (std::uint32_t i = 200; i < 500; ++i) serial += Item(i);
        serial += after;
        for (int save = 0; save < 20; ++save) {
            const auto a = sp::Split(200, 24), b = sp::Split(300, 24);
            std::vector<Text> provinces(a.size()), countries(b.size());
            const std::function<void()> prepare;
            const std::function<void(std::size_t)> task = [&](std::size_t r) {
                const bool first = r < a.size();
                Text& run = first ? provinces[r] : countries[r - a.size()];
                const sp::Range range = first ? a[r] : b[r - a.size()];
                for (std::uint32_t i = range.begin; i < range.end; ++i) run += Item(i + (first ? 0 : 200));
                run.size = run.length();
            };
            pool.Begin(a.size() + b.size(), prepare, task);
            std::string rest = between;  // the caller's own writing
            const std::size_t split = rest.size();
            rest += after;
            pool.Finish();
            std::string file;
            sp::AppendAhead(provinces, countries, rest.data(), split, rest.size(),
                            [&](const char* data, std::size_t size) { file.append(data, size); });
            assert(file == serial);
        }
        // No thread to be had: the caller runs every task.
        sp::Pool alone(0, nullptr);
        int tasks = 0;
        const std::function<void()> prepare;
        const std::function<void(std::size_t)> task = [&](std::size_t) { ++tasks; };
        alone.Begin(5, prepare, task);
        assert(tasks == 0);
        alone.Finish();
        assert(tasks == 5);
        // Nothing between or behind the loops.
        std::vector<Text> one(1);
        one[0].assign("x");
        one[0].size = 1;
        std::string file;
        sp::AppendAhead(one, one, nullptr, 0, 0, [&](const char* data, std::size_t size) { file.append(data, size); });
        assert(file == "xx");
    }
    // An append that throws midway (the game's file cannot grow) leaves the file as it was, so the game's own pass
    // gives the whole save; one that does not throw keeps every piece.
    {
        std::string serial, file = "head\n";
        const std::string before = file;
        for (std::uint32_t i = 0; i < 50; ++i) serial += Item(i);
        const auto append = [&](std::uint32_t failAt) {
            return sp::AppendOrUndo(
                [&] {
                    for (std::uint32_t i = 0; i < 50; ++i) {
                        if (i == failAt) throw std::bad_alloc();
                        file += Item(i);
                    }
                },
                [&] { file.resize(before.size()); });
        };
        for (const std::uint32_t failAt : {0u, 1u, 49u}) {
            assert(!append(failAt));
            assert(file == before);
        }
        assert(append(50));
        assert(file == before + serial);
    }
    std::puts("save_parallel: ok");
    return 0;
}
