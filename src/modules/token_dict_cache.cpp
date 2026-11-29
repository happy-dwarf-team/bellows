// Cache for the script tokenizer's keyword lookups (lab docs:
// docs/startup-phase-profile.md, "Tokenizer").
//
// The tokenizer (0x170E700) looks every word token up in a global
// case-insensitive ternary search tree (object 0x2326720, root at +0x08) via
// 0x6E4880: one CRT tolower and one tree node per character, ~17 nodes per
// successful lookup over ~8.7 M lookups per start. The tokenizer's call site
// is redirected (Anvil redirect_call; the code around the call, including the
// dictionary's address, is declared too) to SB_TokenDictCache, which
// answers from a per-thread open-addressing cache keyed by the token with
// ASCII letters lowercased (other bytes unchanged, so only spellings the tree
// itself treats as equal share an entry). A miss calls the original and
// stores its answer.
//
// The tree only grows: "get or add" (0x170D410) inserts a word and then, in
// the same call, appends it to the run-time token vector (0x242B8A0). Hence:
// - a cached hit (pointer to the word's value) stays valid while the tree is
//   not rebuilt: same root and a run-time token count that did not drop;
// - a cached miss is valid for the run-time token count read before the
//   lookup that produced it, and stays valid while none of the words added
//   since then is its key. The module hooks 0x170D410 and logs each word it
//   added (its lowered hash, and the token count after the call) once the
//   call has returned; a call still running counts as "in flight". A cached
//   miss from an older count is kept when no call is in flight (so every word
//   appended before the count was read is logged) and no logged word after
//   its count has its key's hash; otherwise the tree is asked again.
// "verify" = compute both, return the original's value, count mismatches;
// "on" = return the cache answer, compare every 256th call per thread and
// disable on a mismatch. The module stays on for the whole session (save
// reads use the same tokenizer). Caches are per thread (no locked
// instructions on the hot path), capped in size, and kept until the process
// exits; their counters are summed at the report.
#include "modules.hpp"

#include <vector>

namespace {

using LookupFn = void* (*)(void*, const char*);
using AddFn = int (*)(const void*, bool);

constexpr std::size_t kDictRoot = 0x08;
constexpr std::size_t kMaxKey = 255;     // longer keys go to the original
constexpr std::size_t kInitialSlots = 1024;
constexpr std::size_t kMaxEntries = std::size_t{1} << 20;  // per thread; a full cache starts again
constexpr std::size_t kMaxScan = 4096;   // logged words looked at to keep one miss
constexpr std::size_t kMaxLogged = std::size_t{1} << 23;  // words logged at most (16 bytes each)

LookupFn g_lookup = nullptr;  // the rest of the redirected call's chain
anvil::FunctionHook<void*(void*, const char*)> g_site;
AddFn g_add = nullptr;
anvil::HookOf<sym::token_dict_add> g_addHook;

// The words 0x170D410 added, in the order their calls returned.
struct Added {
    std::uint64_t hash;   // as the cache hashes a key; 0: a word no key can be compared with (a byte >= 0x80)
    std::uint32_t count;  // the run-time token count when it was logged
};
SRWLOCK g_addedLock = SRWLOCK_INIT;
std::vector<Added>* g_added = nullptr;
volatile LONG g_addsInFlight = 0;
volatile LONG g_addedBroken = 0;  // the log is incomplete (no memory, too long): misses are not kept
const void* g_dict = nullptr;
const uintptr_t volatile* g_dynamicBegin = nullptr;
const uintptr_t volatile* g_dynamicEnd = nullptr;
bool g_verifyOnly = false;
volatile LONG g_disabled = 0;

struct Cache {
    struct Slot {
        std::uint64_t hash;    // 0 = empty
        void* value;           // the tree's answer (may be null)
        std::uint32_t count;   // run-time token count the answer was read at (misses only)
        std::uint32_t offset;  // key bytes in `keys`
        std::uint32_t length;
        std::uint32_t pad;
    };
    std::vector<Slot> slots;
    std::vector<char> keys;
    std::size_t mask = 0, used = 0;
    const void* root = nullptr;
    std::uint32_t maxCount = 0;
    // Plain counters, summed at the report. kept: cached misses still valid after words were added.
    std::uint64_t requests = 0, hits = 0, misses = 0, skips = 0, verifications = 0, mismatches = 0, flushes = 0,
                  kept = 0;

    void Reset(std::size_t capacity) {
        slots.assign(capacity, Slot{});
        mask = capacity - 1;
        used = 0;
        keys.clear();
    }
    void Grow() {
        std::vector<Slot> old;
        old.swap(slots);
        slots.assign(old.size() * 2, Slot{});
        mask = slots.size() - 1;
        for (const Slot& s : old) {
            if (s.hash == 0) continue;
            std::size_t i = s.hash & mask;
            while (slots[i].hash != 0) i = (i + 1) & mask;
            slots[i] = s;
        }
    }
};

SRWLOCK g_cachesLock = SRWLOCK_INIT;
std::vector<Cache*>* g_caches = nullptr;
thread_local Cache* t_cache = nullptr;

Cache* ThreadCache() noexcept {
    if (t_cache != nullptr) return t_cache;
    try {
        auto* cache = new Cache();
        cache->Reset(kInitialSlots);
        AcquireSRWLockExclusive(&g_cachesLock);
        try {
            g_caches->push_back(cache);
        } catch (...) {
            ReleaseSRWLockExclusive(&g_cachesLock);
            delete cache;
            return nullptr;
        }
        ReleaseSRWLockExclusive(&g_cachesLock);
        t_cache = cache;
    } catch (...) {
        return nullptr;
    }
    return t_cache;
}

std::uint32_t DynamicCount() noexcept {
    const uintptr_t begin = *g_dynamicBegin;
    const uintptr_t end = *g_dynamicEnd;
    return (begin != 0 && end >= begin) ? static_cast<std::uint32_t>((end - begin) / sizeof(void*)) : 0;
}

bool Disabled() noexcept { return g_disabled != 0; }

// The cache's hash of a key (CachedLookup's loop): ASCII letters lowered, other bytes as they are.
constexpr std::uint64_t kHashSeed = 0x9E3779B97F4A7C15ULL;
inline std::uint64_t HashStep(std::uint64_t h, unsigned char lowered) noexcept { return (h ^ lowered) * 0xff51afd7ed558ccdULL; }
inline std::uint64_t HashEnd(std::uint64_t h) noexcept { return (h ^ (h >> 29)) | 1; }

// The hash of a word 0x170D410 added (its first `size` bytes, up to a NUL as the tree reads it); 0 when a byte
// >= 0x80 is in it, which the tree's case-insensitive compare may treat otherwise than the cache.
std::uint64_t WordHash(const char* word, std::size_t size) noexcept {
    std::uint64_t h = kHashSeed;
    for (std::size_t i = 0; i < size && word[i] != 0; ++i) {
        unsigned char ch = static_cast<unsigned char>(word[i]);
        if (ch >= 0x80) return 0;
        if (ch - 'A' < 26u) ch |= 0x20;
        h = HashStep(h, ch);
    }
    return HashEnd(h);
}

// A miss read at token count `since` and asked for again at `now`: still a miss when every word added in between
// is logged and none can be the key.
bool MissStillValid(std::uint64_t h, bool high, std::uint32_t since, std::uint32_t now) noexcept {
    if (high || g_added == nullptr || g_addedBroken != 0) return false;
    // No call of 0x170D410 in flight: every word appended before `now` was read is in the log.
    if (g_addsInFlight != 0) return false;
    AcquireSRWLockShared(&g_addedLock);
    bool valid = g_addsInFlight == 0;
    std::size_t scanned = 0;
    for (std::size_t i = g_added->size(); valid && i-- > 0;) {
        const Added& a = (*g_added)[i];
        if (a.count <= since) break;  // logged before the miss (counts only grow while the tree is not rebuilt)
        if (++scanned > kMaxScan || a.hash == 0 || a.hash == h) valid = false;
    }
    // A log that does not reach `now` yet (a call returned, its entry not written): ask the tree.
    if (valid && (g_added->empty() || g_added->back().count < now)) valid = false;
    ReleaseSRWLockShared(&g_addedLock);
    return valid;
}

// Cache answer for key; falls back to the original for long keys or when no cache exists.
void* CachedLookup(Cache& c, void* dict, const char* key, bool& fromCache) {
    fromCache = false;
    char lower[kMaxKey];
    std::uint64_t h = kHashSeed;
    std::size_t n = 0;
    bool high = false;
    for (; key[n] != 0; ++n) {
        if (n >= kMaxKey) {
            ++c.skips;
            return g_lookup(dict, key);
        }
        unsigned char ch = static_cast<unsigned char>(key[n]);
        if (ch - 'A' < 26u) ch |= 0x20;
        high |= ch >= 0x80;
        lower[n] = static_cast<char>(ch);
        h = HashStep(h, ch);
    }
    h = HashEnd(h);

    // Tree rebuilt (cleared and refilled): forget everything. A full cache starts again too.
    const void* root = sb::Read<const void*>(g_dict, kDictRoot);
    const std::uint32_t count = DynamicCount();  // read before the lookup that may fill a slot
    if (root != c.root || count < c.maxCount || c.used >= kMaxEntries) {
        if (c.used != 0) ++c.flushes;
        c.Reset(c.slots.size());
        c.root = root;
        c.maxCount = count;
    } else if (count > c.maxCount) {
        c.maxCount = count;
    }

    for (std::size_t i = h & c.mask;; i = (i + 1) & c.mask) {
        Cache::Slot& s = c.slots[i];
        if (s.hash == 0) {
            void* value = g_lookup(dict, key);
            ++c.misses;
            if ((c.used + 1) * 2 > c.slots.size()) {
                try {
                    c.Grow();
                } catch (...) {
                    return value;  // keep working without storing
                }
                // Re-probe in the grown table.
                std::size_t j = h & c.mask;
                while (c.slots[j].hash != 0) j = (j + 1) & c.mask;
                i = j;
            }
            Cache::Slot& t = c.slots[i];
            try {
                t.offset = static_cast<std::uint32_t>(c.keys.size());
                c.keys.insert(c.keys.end(), lower, lower + n);
            } catch (...) {
                return value;
            }
            t.hash = h;
            t.value = value;
            t.count = count;
            t.length = static_cast<std::uint32_t>(n);
            ++c.used;
            return value;
        }
        if (s.hash != h || s.length != n || std::memcmp(c.keys.data() + s.offset, lower, n) != 0) continue;
        if (s.value == nullptr && s.count != count) {
            // A miss from before words were added: still a miss when none of them is this key.
            if (MissStillValid(h, high, s.count, count)) {
                s.count = count;
                ++c.hits;
                ++c.kept;
                fromCache = true;
                return nullptr;
            }
            s.value = g_lookup(dict, key);
            s.count = count;
            ++c.misses;
            return s.value;
        }
        ++c.hits;
        fromCache = true;
        return s.value;
    }
}

}  // namespace

extern "C" {
// requests = calls, hits = cache answers, misses = tree lookups, skips = to the original,
// verifications / mismatches = comparisons, duplicateKeys = cache flushes, mode = 1 on / 2 verify,
// cacheDisabled = disabled after a mismatch.
__declspec(dllexport) sb::Stats EU4SB_TokenDictCacheStats = SB_STATS_INIT;

// 0x170D410 (word: a std::string). The word is logged after the call: by then it is in the tree and appended. A
// call that throws stays "in flight", so from then on no miss is kept.
int SB_TokenDictAdd(const void* word, bool flag) {
    InterlockedIncrement(&g_addsInFlight);
    const int result = g_add(word, flag);
    if (word != nullptr && g_addedBroken == 0) {
        // MSVC's std::string: the characters inline up to 15, else a pointer; size at +0x10, capacity at +0x18.
        const auto size = sb::Read<std::size_t>(word, 0x10);
        const auto capacity = sb::Read<std::size_t>(word, 0x18);
        const char* text = capacity >= 16 ? sb::Read<const char*>(word, 0) : static_cast<const char*>(word);
        const std::uint64_t hash = text != nullptr ? WordHash(text, size) : 0;
        AcquireSRWLockExclusive(&g_addedLock);
        try {
            if (g_added->size() >= kMaxLogged) {
                InterlockedExchange(&g_addedBroken, 1);
            } else {
                g_added->push_back(Added{hash, DynamicCount()});
            }
        } catch (...) {
            InterlockedExchange(&g_addedBroken, 1);
        }
        ReleaseSRWLockExclusive(&g_addedLock);
    }
    InterlockedDecrement(&g_addsInFlight);
    return result;
}

void* SB_TokenDictCache(void* dict, const char* key) {
    if (Disabled() || key == nullptr) return g_lookup(dict, key);
    Cache* c = ThreadCache();
    if (c == nullptr) return g_lookup(dict, key);
    ++c->requests;
    bool fromCache = false;
    void* answer = CachedLookup(*c, dict, key, fromCache);
    if (fromCache && (g_verifyOnly || (c->requests & 255) == 1)) {
        ++c->verifications;
        void* actual = g_lookup(dict, key);
        if (actual != answer) {
            ++c->mismatches;
            if (!g_verifyOnly) InterlockedExchange(&g_disabled, 1);
            return actual;
        }
    }
    return answer;
}
}

namespace sb {

bool InstallTokenDictCache(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    // "mov rdx,rsi; lea rcx,[dict]; call lookup; test rax,rax", all declared.
    try {
        g_caches = new std::vector<Cache*>();
        g_caches->reserve(64);
        g_added = new std::vector<Added>();
        g_added->reserve(4096);
    } catch (...) {
        return false;
    }
    g_dict = host.data(sym::token_dict);
    g_dynamicBegin = host.data(sym::token_dynamic_begin);
    g_dynamicEnd = host.data(sym::token_dynamic_end);
    g_verifyOnly = mode == Mode::Verify;
    // The log of added words first: the cache keeps a miss only by it.
    Undo undo;
    host.hook(g_addHook, sym::token_dict_add, &SB_TokenDictAdd);
    undo.add(g_addHook);
    g_add = g_addHook.next_pointer();
    host.redirect(g_site, sym::token_lookup_tokenizer_call, &SB_TokenDictCache);
    undo.add(g_site);
    g_lookup = g_site.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_TokenDictCacheStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_TokenDictCacheStats.initialized, 1);
    return true;
}

namespace {

void Report(bool benchmark) {
    if (g_caches == nullptr) return;
    // Counters of other threads are read without synchronization: a report is a snapshot.
    std::uint64_t requests = 0, hits = 0, misses = 0, skips = 0, verifications = 0, mismatches = 0, flushes = 0, entries = 0,
                  kept = 0;
    std::size_t caches = 0;
    AcquireSRWLockShared(&g_cachesLock);
    for (const Cache* c : *g_caches) {
        requests += c->requests, hits += c->hits, misses += c->misses, skips += c->skips;
        verifications += c->verifications, mismatches += c->mismatches, flushes += c->flushes, entries += c->used;
        kept += c->kept;
        ++caches;
    }
    ReleaseSRWLockShared(&g_cachesLock);
    std::size_t added = 0;
    AcquireSRWLockShared(&g_addedLock);
    if (g_added != nullptr) added = g_added->size();
    ReleaseSRWLockShared(&g_addedLock);
    auto& s = EU4SB_TokenDictCacheStats;
    InterlockedExchange64(&s.requests, static_cast<LONG64>(requests));
    InterlockedExchange64(&s.hits, static_cast<LONG64>(hits));
    InterlockedExchange64(&s.misses, static_cast<LONG64>(misses));
    InterlockedExchange64(&s.skips, static_cast<LONG64>(skips));
    InterlockedExchange64(&s.verifications, static_cast<LONG64>(verifications));
    InterlockedExchange64(&s.mismatches, static_cast<LONG64>(mismatches));
    InterlockedExchange64(&s.duplicateKeys, static_cast<LONG64>(flushes));
    InterlockedExchange(&s.cacheDisabled, g_disabled == 1 ? 1 : 0);
    LogStats("token_dict_cache", s);
    Log(ANVIL_LOG_INFO, "token_dict_cache: %zu thread caches, %llu entries; %llu misses kept after %zu added words%s",
        caches, static_cast<unsigned long long>(entries), static_cast<unsigned long long>(kept), added,
        g_addedBroken != 0 ? " (log incomplete: misses no longer kept)" : "");
    if (!benchmark) return;
    bench::SetCounters("token_dict_cache", s);
    bench::Get().set("token_dict_cache.thread_caches", caches);
    bench::Get().set("token_dict_cache.entries", entries);
}

}  // namespace

void ReportTokenDictCache() { Report(true); }
void LogTokenDictCache() { Report(false); }

}  // namespace sb
