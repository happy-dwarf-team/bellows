#pragma once
// variable_write_threads: a save's province script variable blocks, formatted ahead of the game's calls on worker
// threads.
//
// A save writes every province in id order and calls 0xD7C500 for a province's variables exactly when its map is not
// empty; the countries' blocks come after all provinces. At the first call of a save the module lists the provinces
// with variables in that order; the workers format those blocks in list order, at most `ahead` blocks past the last
// one the main thread took. The main thread takes a finished block, waits for one a worker is formatting, or formats
// a block nobody started itself, so it never waits for a block that is not being worked on.
//
// The workers read the game's maps, so they must stop before the save ends and the game changes a map again. Three
// rules keep every read inside the save:
// - a take of block i first settles every block before it: a pending one is cancelled, one a worker is formatting is
//   waited for;
// - a call for a block the list does not hold (the first country) drains the session: every pending block is
//   cancelled and the main thread waits for the workers' current blocks;
// - a worker starts a block only within `fence` of the main thread's last take (the save keeps calling every few
//   hundred microseconds while it writes provinces, and writes for much longer after the last province).
// The caller ends a session at the next save (another file, or a file position below the last one) and after a time
// limit, so a block is never used in another save.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace sb::vw {

class Prefetch {
public:
    // Formats the block of `vars` into `out`; false when it could not (the main thread then formats it itself).
    using Format = std::function<bool(const void* vars, std::string& out, std::size_t& count)>;
    using Clock = std::chrono::steady_clock;

    enum class Take {
        NotListed,  // not in this save's list: the caller formats it (and the session has drained)
        Ready,      // a worker had finished it
        Waited,     // a worker was formatting it; the main thread waited for it
        Self,       // nobody had started it, or it was taken or cancelled before: the caller formats it
        Failed,     // the worker could not format it: the caller formats it
    };

    Prefetch(std::vector<const void*> order, std::size_t ahead, Clock::duration fence)
        : order_(std::move(order)), ahead_(ahead), fence_(fence) {
        jobs_ = std::make_unique<Job[]>(order_.size());
        index_.reserve(order_.size() * 2);
        for (std::size_t i = 0; i < order_.size(); ++i) index_.emplace(order_[i], i);  // the first of duplicates
        lastTake_.store(Clock::now().time_since_epoch().count(), std::memory_order_relaxed);
    }
    Prefetch(const Prefetch&) = delete;
    Prefetch& operator=(const Prefetch&) = delete;
    ~Prefetch() { Stop(); }

    std::size_t size() const noexcept { return order_.size(); }

    // Starts `threads` workers (none for 0); false when a thread could not start (those that started keep working).
    bool Start(Format format, unsigned threads) {
        format_ = std::move(format);
        try {
            for (unsigned i = 0; i < threads; ++i) threads_.emplace_back([this] { Work(); });
        } catch (...) {
            return false;
        }
        return true;
    }

    // Stops the workers after their current block and waits for them.
    void Stop() noexcept {
        stop_.store(true, std::memory_order_release);
        for (std::thread& t : threads_) {
            if (t.joinable()) t.join();
        }
        threads_.clear();
    }

    // The main thread's call for the block of `vars`. Ready and Waited move the block into `out` with its variable
    // count; for the others the caller formats the block itself.
    Take TakeBlock(const void* vars, std::string& out, std::size_t& count) {
        const auto it = index_.find(vars);
        if (it == index_.end()) {
            if (!drained_) Drain();
            return Take::NotListed;
        }
        const std::size_t i = it->second;
        lastTake_.store(Clock::now().time_since_epoch().count(), std::memory_order_release);
        if (i + 1 > taken_.load(std::memory_order_relaxed)) taken_.store(i + 1, std::memory_order_release);
        for (; settled_ < i; ++settled_) Settle(jobs_[settled_]);
        Job& job = jobs_[i];
        std::uint8_t state = kPending;
        if (job.state.compare_exchange_strong(state, kTaken, std::memory_order_acq_rel)) return Take::Self;
        bool waited = false;
        while (state == kWorking) {
            waited = true;
            std::this_thread::yield();
            state = job.state.load(std::memory_order_acquire);
        }
        if (state == kDone) {
            out.swap(job.text);
            std::string().swap(job.text);
            count = job.count;
            job.state.store(kTaken, std::memory_order_release);
            return waited ? Take::Waited : Take::Ready;
        }
        if (state == kFailed) {
            job.state.store(kTaken, std::memory_order_release);
            return Take::Failed;
        }
        return Take::Self;  // taken or cancelled before
    }

    // Cancels every block nobody started and waits for the workers' current blocks: after it no worker reads a map.
    void Drain() noexcept {
        stop_.store(true, std::memory_order_release);
        for (std::size_t i = 0; i < order_.size(); ++i) Settle(jobs_[i]);
        drained_ = true;
    }

    bool drained() const noexcept { return drained_; }
    // Blocks the workers formatted (finished or failed), and blocks cancelled unformatted.
    std::uint64_t formatted() const noexcept { return formatted_.load(std::memory_order_relaxed); }
    std::uint64_t cancelled() const noexcept { return cancelled_; }

private:
    static constexpr std::uint8_t kPending = 0, kWorking = 1, kDone = 2, kFailed = 3, kTaken = 4;

    struct Job {
        std::atomic<std::uint8_t> state{kPending};
        std::size_t count = 0;
        std::string text;
    };

    // A block the main thread has passed: a pending one is cancelled, one being formatted is waited for, and a
    // finished one is freed.
    void Settle(Job& job) noexcept {
        std::uint8_t state = kPending;
        if (job.state.compare_exchange_strong(state, kTaken, std::memory_order_acq_rel)) {
            ++cancelled_;
            return;
        }
        while (state == kWorking) {
            std::this_thread::yield();
            state = job.state.load(std::memory_order_acquire);
        }
        if (state == kDone || state == kFailed) {
            std::string().swap(job.text);
            job.state.store(kTaken, std::memory_order_release);
        }
    }

    bool Fenced() const noexcept {
        const Clock::rep last = lastTake_.load(std::memory_order_acquire);
        return Clock::now().time_since_epoch().count() - last > fence_.count();
    }

    bool Idle() const noexcept {
        const Clock::rep last = lastTake_.load(std::memory_order_acquire);
        return Clock::now().time_since_epoch().count() - last > 50 * fence_.count();
    }

    void Work() noexcept {
        for (;;) {
            if (stop_.load(std::memory_order_acquire)) return;
            const std::size_t i = next_.fetch_add(1, std::memory_order_relaxed);
            if (i >= order_.size()) return;
            // Stay within `ahead` blocks of the main thread (a bounded number of finished blocks) and start only
            // while the main thread is still taking blocks.
            while (i >= taken_.load(std::memory_order_acquire) + ahead_ || Fenced()) {
                // A save that stopped taking blocks long ago has ended: the thread ends too.
                if (stop_.load(std::memory_order_acquire) || Idle()) return;
                std::this_thread::sleep_for(std::chrono::microseconds(100));
            }
            Job& job = jobs_[i];
            std::uint8_t state = kPending;
            if (!job.state.compare_exchange_strong(state, kWorking, std::memory_order_acq_rel)) continue;
            // The main thread may have drained between the checks above and the claim; then leave the map alone.
            if (stop_.load(std::memory_order_acquire)) {
                job.state.store(kFailed, std::memory_order_release);
                return;
            }
            bool ok = false;
            try {
                ok = format_(order_[i], job.text, job.count);
            } catch (...) {
                ok = false;
            }
            if (!ok) std::string().swap(job.text);
            formatted_.fetch_add(1, std::memory_order_relaxed);
            job.state.store(ok ? kDone : kFailed, std::memory_order_release);
        }
    }

    std::vector<const void*> order_;
    std::unordered_map<const void*, std::size_t> index_;
    std::unique_ptr<Job[]> jobs_;
    std::size_t ahead_;
    Clock::duration fence_;
    Format format_;
    std::vector<std::thread> threads_;
    std::atomic<std::size_t> next_{0};
    std::atomic<std::size_t> taken_{0};  // one past the highest block the main thread took
    std::atomic<Clock::rep> lastTake_{0};
    std::atomic<bool> stop_{false};
    std::atomic<std::uint64_t> formatted_{0};
    std::size_t settled_ = 0;  // main thread only
    std::uint64_t cancelled_ = 0;
    bool drained_ = false;
};

}  // namespace sb::vw
