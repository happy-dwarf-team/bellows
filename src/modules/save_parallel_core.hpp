#pragma once
// save_parallel's parts that need no game: how a loop's items are cut into runs, how a run's buffer grows, and the
// small pool of worker threads that writes the runs.
//
// Why the runs give the game's bytes. The game writes a loop's items one after another through one writer into one
// memory file; the file's data write (0x171F290) puts each write's bytes at the file's position and moves the
// position on, so two writes of a and b leave the same bytes as one write of a + b. The module writes each run of
// consecutive items with a copy of the game's writer into a copy of the game's memory file over its own buffer
// (each item through the same calls the loop makes), and appends the runs to the game's file in list order with
// that same data write. Each item's bytes depend only on the item, the writer's level and form (text or binary),
// which the copy shares, and the few statics the item writers store to (the value holders, made per thread by the
// module; docs/design.md lists the census). When an item does not fit a run's buffer (the copy has no overflow blob,
// so the data write drops the write and marks the file bad), the items before it move into a buffer twice as large
// and that item is written again behind them.
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace sb::save_parallel {

constexpr std::uint32_t kFewestItems = 64;          // below this the game's loop is cheaper than the hand-off
constexpr std::uint32_t kRunsPerThread = 8;          // small runs even out items of different sizes
constexpr std::size_t kFirstCapacity = 1024 * 1024;  // a run's first buffer, before any save was seen
constexpr std::size_t kMostCapacity = std::size_t{1} << 30;  // a run that needs more is left to the game's loop

struct Range {
    std::uint32_t begin = 0, end = 0;  // items [begin, end)
};

// `count` items in at most `parts` contiguous runs, in list order, sizes differing by at most one.
inline std::vector<Range> Split(std::uint32_t count, std::uint32_t parts) {
    std::vector<Range> out;
    if (count == 0 || parts == 0) return out;
    parts = std::min(parts, count);
    const std::uint32_t base = count / parts, extra = count % parts;
    std::uint32_t at = 0;
    for (std::uint32_t i = 0; i < parts; ++i) {
        const std::uint32_t n = base + (i < extra ? 1u : 0u);
        out.push_back({at, at + n});
        at += n;
    }
    return out;
}

// The buffer for a run that wrote `last` bytes in the previous save (0: none yet): a quarter more, at least the
// first capacity, at most kMostCapacity.
inline std::size_t StartCapacity(std::size_t last) {
    const std::size_t want = last + last / 4;
    return std::clamp(want, kFirstCapacity, kMostCapacity);
}

// The next buffer after a run did not fit `current`; 0 when it may not grow any further.
inline std::size_t GrowCapacity(std::size_t current) {
    if (current >= kMostCapacity) return 0;
    return std::min(std::max(current, kFirstCapacity) * 2, kMostCapacity);
}

// Worker threads that run one job at a time together with the calling thread. A job is `tasks` indices, each run
// once by whichever thread claims it first; `prepare` runs on each worker before it claims any (the caller does its
// own). Run returns when every task has finished; Begin returns at once and Finish runs what is left on the calling
// thread and waits (both functions must live until then). One caller at a time.
class Pool {
public:
    using Start = std::function<void()>;

    // `start` runs once on each worker thread when it begins (its thread-local state).
    Pool(unsigned workers, Start start) {
        threads_.reserve(workers);
        try {
            for (unsigned i = 0; i < workers; ++i) threads_.emplace_back([this, start] { Loop(start); });
        } catch (...) {
            // No more threads or no memory for one: the pool works with those it got (none: the caller runs every
            // task). Letting it out would destroy the threads already running.
        }
    }
    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;
    ~Pool() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        for (auto& t : threads_) t.join();
    }

    unsigned workers() const noexcept { return static_cast<unsigned>(threads_.size()); }

    void Run(std::size_t tasks, const std::function<void()>& prepare, const std::function<void(std::size_t)>& task) {
        Begin(tasks, prepare, task);
        Finish();
    }

    void Begin(std::size_t tasks, const std::function<void()>& prepare, const std::function<void(std::size_t)>& task) {
        {
            std::lock_guard lock(mutex_);
            prepare_ = &prepare;
            task_ = &task;
            tasks_ = tasks;
            next_.store(0, std::memory_order_relaxed);
            busy_ = static_cast<unsigned>(threads_.size());
            ++generation_;
        }
        wake_.notify_all();
    }

    void Finish() {
        if (task_ != nullptr) Claim(*task_, tasks_);  // only the calling thread changes these two
        std::unique_lock lock(mutex_);
        done_.wait(lock, [this] { return busy_ == 0; });
        prepare_ = nullptr;
        task_ = nullptr;
    }

private:
    void Claim(const std::function<void(std::size_t)>& task, std::size_t tasks) {
        for (;;) {
            const std::size_t i = next_.fetch_add(1, std::memory_order_relaxed);
            if (i >= tasks) return;
            task(i);
        }
    }

    void Loop(const Start& start) {
        if (start) start();
        std::uint64_t seen = 0;
        for (;;) {
            const std::function<void()>* prepare = nullptr;
            const std::function<void(std::size_t)>* task = nullptr;
            std::size_t tasks = 0;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [&] { return stop_ || generation_ != seen; });
                if (stop_) return;
                seen = generation_;
                prepare = prepare_;
                task = task_;
                tasks = tasks_;
            }
            if (prepare != nullptr && *prepare) (*prepare)();
            if (task != nullptr) Claim(*task, tasks);
            {
                std::lock_guard lock(mutex_);
                if (--busy_ == 0) done_.notify_one();
            }
        }
    }

    std::vector<std::thread> threads_;
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::atomic<std::size_t> next_{0};
    const std::function<void()>* prepare_ = nullptr;
    const std::function<void(std::size_t)>* task_ = nullptr;
    std::size_t tasks_ = 0;
    unsigned busy_ = 0;
    std::uint64_t generation_ = 0;
    bool stop_ = false;
};

// Why the save's file is not one the module can write for (null: it is). `vtable` is the file's, `memory` the memory
// file's; `slots` are the byte offsets of the four write slots (string, 32-bit, byte, data). The file must have the
// memory file's in all four, and the last must be `dataWrite`, which appends the runs. Checked at each loop, not at
// install, so a host whose memory file differs only loses the module's loops.
inline const char* FileRefusal(const void* const* vtable, const void* const* memory, const std::size_t (&slots)[4],
                               const void* dataWrite) {
    for (const std::size_t slot : slots)
        if (vtable[slot / sizeof(void*)] != memory[slot / sizeof(void*)]) return "not a memory file";
    if (vtable[slots[3] / sizeof(void*)] != dataWrite) return "data write slot";
    return nullptr;
}

// One loop at its start, on the main thread. Nothing reaches the save's file before the module has every run: a
// refusal, a run that could not be written (`write` answers why, null when every run is ready) or a finish that does
// not append (`finish` appends the runs in list order and answers null, or appends nothing and answers why) leaves
// the file as it was, and the game's own loop then writes the whole loop. True when the module wrote the loop;
// otherwise `reason` says why.
template <class Write, class Finish>
bool TakeLoop(const char* refusal, const char*& reason, Write&& write, Finish&& finish) {
    const char* why = refusal;
    if (why == nullptr) why = write();
    if (why == nullptr) why = finish();
    if (why == nullptr) return true;
    reason = why;
    return false;
}

// "Ahead": the pool writes both loops' runs while the game writes the rest of the game state into the module's own
// file (`rest`, `restSize` bytes, of which the first `split` came between the two loops). Passes the pieces to
// `append` (pointer, size) in the order the game writes them.
template <class Runs, class Append>
void AppendAhead(const Runs& provinces, const Runs& countries, const char* rest, std::size_t split,
                 std::size_t restSize, Append&& append) {
    for (const auto& run : provinces)
        if (run.size != 0) append(run.data(), run.size);
    if (split != 0) append(rest, split);
    for (const auto& run : countries)
        if (run.size != 0) append(run.data(), run.size);
    if (restSize > split) append(rest + split, restSize - split);
}

// The append to the game's file: `append` writes the pieces, and when it throws (the game's file could not grow),
// `undo` takes the file back to where it was. False then, and the game writes the same part itself.
template <class Append, class Undo>
bool AppendOrUndo(Append&& append, Undo&& undo) {
    try {
        append();
        return true;
    } catch (...) {
        undo();
        return false;
    }
}

}  // namespace sb::save_parallel
