#pragma once

// parfor_pool: the parts that do not touch the game, so that tests/test_parfor_pool.cpp can run them.
//
// Pool runs the indices [0, count) of one loop at a time on the calling thread and its own worker threads. The
// caller publishes a job and starts on the items at once; every thread claims a chunk of consecutive indices with
// one compare-and-swap on the job's state (its generation in the high half, the next index in the low half), runs
// them, and adds them to the finished count. The caller returns once every claimed index has finished: completion
// by items, so a worker that wakes late finds the job closed and touches nothing of it. Nothing is allocated per
// loop. Workers spin a little after a job, then park on WaitOnAddress; the caller wakes them only when one sleeps.
//
// The claim protocol gives each index to exactly one thread, as the game's `lock xadd` on its next index does; a
// thread runs ascending indices, contiguous within a chunk, which is one of the assignments the game's own claim
// produces. An item may set the abort flag: no index is claimed after a thread sees it, as the game's tasks stop
// after the item that set it, and the caller still waits for the claimed ones.
//
// Costs keeps, per call site, the measured time per item, and from it chooses the way: inline (the whole loop on
// the caller, when it would take less than a wake-up of the workers) or the pool with a chunk of about kChunkNs.

#include <windows.h>

#include <intrin.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <new>

#pragma comment(lib, "Synchronization.lib")

namespace sb::parfor_pool {

// One item: the context the job carries, the index (from 0) and the job's abort flag (an item sets *abort != 0).
using ItemCall = void (*)(void* context, std::int32_t index, volatile long* abort);

constexpr int kMaxWorkers = 31;
constexpr std::uint32_t kClosed = 0xFFFFFFFFu;  // the low half of a closed job's state

inline std::int64_t Now() noexcept {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

inline std::int64_t TicksPerSecond() noexcept {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return f.QuadPart;
}

// What one Run did.
struct RunResult {
    std::int32_t claimed = 0;   // indices claimed (all of them unless an item aborted)
    std::int32_t chunks = 0;    // claims made by all threads
    std::int32_t helped = 0;    // chunks run by workers
    std::int64_t busyTicks = 0; // time all threads spent in claimed chunks
    bool aborted = false;
};

class Pool {
public:
    // Starts `workers` threads (0 to kMaxWorkers). spinTicks: how long a worker spins after a job before it parks.
    Pool(int workers, std::int64_t spinTicks, const wchar_t* name = L"bellows parfor_pool worker") : spinTicks_(spinTicks) {
        workers = std::clamp(workers, 0, kMaxWorkers);
        for (int i = 0; i < workers; ++i) {
            HANDLE h = CreateThread(nullptr, 0, &Pool::WorkerMain, this, 0, nullptr);
            if (h == nullptr) break;
            SetThreadDescription(h, name);
            threads_[count_++] = h;
        }
    }
    ~Pool() {
        InterlockedExchange(&stop_, 1);
        InterlockedIncrement(&generation_);
        WakeByAddressAll(const_cast<long*>(&generation_));
        for (int i = 0; i < count_; ++i) {
            WaitForSingleObject(threads_[i], INFINITE);
            CloseHandle(threads_[i]);
        }
    }
    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;

    int workers() const noexcept { return count_; }

    // Runs call(context, i, abort) for every i in [0, count) once, `chunk` indices per claim; returns after every
    // claimed index has finished. One caller at a time.
    RunResult Run(std::int32_t count, std::int32_t chunk, ItemCall call, void* context) noexcept {
        RunResult r;
        if (count <= 0) return r;
        chunk = std::max<std::int32_t>(chunk, 1);
        const long gen = generation_ + 1;
        // Publish: the job's fields, its open state, then the generation (a full barrier) the workers watch.
        job_.call = call;
        job_.context = context;
        job_.count = count;
        job_.chunk = chunk;
        job_.abort = 0;
        job_.finished = 0;
        job_.chunks = 0;
        job_.helped = 0;
        job_.busy = 0;
        InterlockedExchange64(&job_.state, State(gen, 0));
        InterlockedExchange(&generation_, gen);
        if (sleepers_ != 0) WakeByAddressAll(const_cast<long*>(&generation_));
        Participate(static_cast<std::uint32_t>(gen), false);
        // Close the job: nobody claims after this; the indices claimed so far must finish.
        const std::int64_t last = InterlockedExchange64(&job_.state, State(gen, kClosed));
        const std::uint32_t next = static_cast<std::uint32_t>(last);
        r.claimed = next == kClosed ? count : static_cast<std::int32_t>(std::min<std::uint32_t>(next, count));
        while (job_.finished < r.claimed) _mm_pause();
        _ReadWriteBarrier();
        MemoryBarrier();  // the items' writes before their finished counts happen before the caller goes on
        r.chunks = job_.chunks;
        r.helped = job_.helped;
        r.busyTicks = job_.busy;
        r.aborted = job_.abort != 0;
        return r;
    }

private:
    struct alignas(64) Job {
        volatile std::int64_t state = 0;  // generation << 32 | next index (kClosed once closed)
        ItemCall call = nullptr;
        void* context = nullptr;
        std::int32_t count = 0;
        std::int32_t chunk = 1;
        alignas(64) volatile long abort = 0;
        alignas(64) volatile long finished = 0;
        volatile long chunks = 0;
        volatile long helped = 0;
        volatile std::int64_t busy = 0;
    };

    static std::int64_t State(long gen, std::uint32_t next) noexcept {
        return static_cast<std::int64_t>((static_cast<std::uint64_t>(static_cast<std::uint32_t>(gen)) << 32) | next);
    }

    // Claims and runs chunks of the job of generation `gen` until none is left, the job is closed or replaced, or
    // an item aborted.
    void Participate(std::uint32_t gen, bool worker) noexcept {
        // Read the fields once the generation is seen; a claim succeeds only while the job of `gen` is open, and
        // the caller rewrites them only after closing it, so a successful claim used this job's fields.
        const ItemCall call = job_.call;
        void* const context = job_.context;
        const std::int32_t count = job_.count;
        const std::int32_t chunk = job_.chunk;
        for (;;) {
            if (job_.abort != 0) return;
            const std::int64_t s = job_.state;
            if (static_cast<std::uint32_t>(static_cast<std::uint64_t>(s) >> 32) != gen) return;
            const std::uint32_t next = static_cast<std::uint32_t>(s);
            if (next >= static_cast<std::uint32_t>(count)) return;  // all claimed, or closed
            const std::uint32_t take = std::min<std::uint32_t>(chunk, count - next);
            if (InterlockedCompareExchange64(&job_.state, s + take, s) != s) continue;
            const std::int64_t begin = Now();
            std::uint32_t i = next;
            for (; i < next + take; ++i) {
                if (job_.abort != 0) break;  // claimed but not run: the game's tasks stop after an abort too
                call(context, static_cast<std::int32_t>(i), &job_.abort);
            }
            InterlockedExchangeAdd64(&job_.busy, Now() - begin);
            InterlockedIncrement(&job_.chunks);
            if (worker) InterlockedIncrement(&job_.helped);
            InterlockedExchangeAdd(&job_.finished, static_cast<long>(take));  // last: the caller may go on after it
        }
    }

    static DWORD WINAPI WorkerMain(void* self) {
        static_cast<Pool*>(self)->Work();
        return 0;
    }

    void Work() noexcept {
        // The generation the pool was built with, not the current one: a thread that starts late (after a Run or
        // after the destructor's bump) must not take a newer generation as already seen, or it parks for good.
        long seen = 0;
        for (;;) {
            // Spin a little for the next job, then park until the generation changes.
            const std::int64_t until = Now() + spinTicks_;
            while (generation_ == seen && Now() < until) _mm_pause();
            while (generation_ == seen) {
                InterlockedIncrement(&sleepers_);
                long expected = seen;
                if (generation_ == seen) WaitOnAddress(const_cast<long*>(&generation_), &expected, sizeof(long), INFINITE);
                InterlockedDecrement(&sleepers_);
            }
            if (stop_ != 0) return;
            seen = generation_;
            Participate(static_cast<std::uint32_t>(seen), true);
        }
    }

    Job job_;
    alignas(64) volatile long generation_ = 0;
    alignas(64) volatile long sleepers_ = 0;
    volatile long stop_ = 0;
    std::int64_t spinTicks_;
    HANDLE threads_[kMaxWorkers] = {};
    int count_ = 0;
};

// The way a loop runs.
struct Way {
    bool inlined = false;     // the whole loop on the caller
    std::int32_t chunk = 1;   // indices per claim in the pool
};

// Per call site: the time per item measured so far. Written by the one thread that runs loops; read by others only
// through Snapshot under the caller's lock.
class Costs {
public:
    static constexpr int kSlots = 256;
    static constexpr double kInlineNs = 4000.0;  // below this a loop runs inline: about one wake-up of the workers
    static constexpr double kChunkNs = 3000.0;   // the work one claim aims at
    static constexpr std::int32_t kMaxChunk = 64;

    struct Site {
        std::uintptr_t site = 0;
        double nsPerItem = 0.0;  // 0: not measured yet
        std::int64_t calls = 0, inlined = 0, pooled = 0, items = 0, chunks = 0, helped = 0;
    };

    // The slot of `site`, or null when the table is full.
    Site* Find(std::uintptr_t site) noexcept {
        std::size_t i = Hash(site);
        for (int probe = 0; probe < kSlots; ++probe, i = (i + 1) % kSlots) {
            if (sites_[i].site == site) return &sites_[i];
            if (sites_[i].site == 0) {
                sites_[i].site = site;
                ++used_;
                return &sites_[i];
            }
        }
        return nullptr;
    }

    static Way Choose(const Site* s, std::int32_t count, int workers) noexcept {
        Way w;
        if (workers <= 0 || count <= 1) {
            w.inlined = true;
            return w;
        }
        if (s == nullptr || s->nsPerItem <= 0.0) return w;  // not measured: one index per claim, as the game
        if (s->nsPerItem * count <= kInlineNs) {
            w.inlined = true;
            return w;
        }
        const double byCost = kChunkNs / s->nsPerItem;
        const std::int32_t byBalance = std::max<std::int32_t>(1, count / (4 * (workers + 1)));
        w.chunk = std::clamp<std::int32_t>(static_cast<std::int32_t>(byCost), 1, std::min(kMaxChunk, byBalance));
        return w;
    }

    // A loop's measured time per item: an average that follows changes (a quarter of each new value).
    static void Record(Site* s, std::int32_t count, double busyNs) noexcept {
        if (s == nullptr || count <= 0 || busyNs <= 0.0) return;
        const double per = busyNs / count;
        s->nsPerItem = s->nsPerItem <= 0.0 ? per : s->nsPerItem + (per - s->nsPerItem) * 0.25;
    }

    int used() const noexcept { return used_; }
    // Every site's measured cost forgotten (the lab's in-process switch, lab_ab.cpp): the next loop of a site
    // measures again, as in a new process. The counters stay.
    void Forget() noexcept {
        for (Site& s : sites_) s.nsPerItem = 0.0;
    }
    const Site* begin() const noexcept { return sites_; }
    const Site* end() const noexcept { return sites_ + kSlots; }

private:
    static std::size_t Hash(std::uintptr_t site) noexcept {
        return static_cast<std::size_t>((site * 0x9E3779B97F4A7C15ull) >> 56) % kSlots;
    }
    Site sites_[kSlots];
    int used_ = 0;
};

}  // namespace sb::parfor_pool
