// Diagnostic (off by default): how much of a day the script loops over provinces spend on provinces their
// limit rejects, and whether a flag index could skip them.
//
// Hooked, only to observe (they call the original and count): every_province 0x6367A0, any_province 0xC1F860,
// every_owned_province 0x63C2B0 and the continent and province-group scopes 0x635040 / 0x632B60. Per call:
//   - walked: the provinces the loop went through (every_province: all of them; any_province: up to the first
//     true one; every_owned_province: the country's owned list; the two scopes: not counted);
//   - candidates: those that reach the limit (every_province: template bit 3 of +0x228 set; any_province: also
//     +0x229 bit 3 clear; both from prefix counts built once per province array, as the templates do not
//     change; every_owned_province: all walked);
//   - passes: those that passed the limit (mid hooks where the body starts; any_province: its result);
//   - the limit's shape (province_loop_core.hpp): none, has_province_flag inside it, or as its first trigger;
//   - inclusive time, and exclusive time without the nested loops.
// The mid hooks run inside the timed call, so the times include them: one short callback per body run of the
// two effects, and one per any_province call at its exit (where the slot it stopped at gives the walked count),
// none per candidate. Anvil's mid hook saves the registers and calls the callback, some tens of ns each.
//
// Totals go per loop, limit shape and day class (day_kind.hpp, both conventions) to province_loop_probe.tsv; per
// share of passing candidates to province_loop_ratio.tsv (calls that pass nothing are the ones an index would
// skip almost entirely); the heaviest loops one by one to province_loop_effects.tsv. On days that start on the
// 1st of a month the module also takes a histogram of the provinces' flag-vector lengths (province_flags.tsv),
// which decides how much a faster has_province_flag could gain.
//
// The game is usually closed without a clean exit, so a background thread writes the files every 5 s.
#include "modules.hpp"
#include "../file_write.hpp"
#include "day_kind.hpp"
#include "province_loop_core.hpp"

#include <algorithm>
#include <sstream>
#include <string>
#include <vector>

extern "C" {
// requests = loop calls, hits = body runs (passes), mode = 1 on.
__declspec(dllexport) sb::Stats EU4SB_ProvinceLoopProbeStats = SB_STATS_INIT;
}

namespace {

using EffectFn = void (*)(void* effect, void* scope, int a3);
using TriggerFn = std::uint8_t (*)(void* trigger, void* scope);

constexpr DWORD kWriteEveryMs = 5000;

enum Loop : int { kEvery, kAny, kOwned, kContinent, kGroup, kLoops };
const char* const kLoopNames[kLoops] = {"every_province", "any_province", "every_owned_province", "continent",
                                        "province_group"};

anvil::HookOf<sym::every_province_effect> g_everyHook;
anvil::HookOf<sym::any_province_trigger> g_anyHook;
anvil::HookOf<sym::owned_province_effect> g_ownedHook;
anvil::HookOf<sym::continent_effect> g_continentHook;
anvil::HookOf<sym::province_group_effect> g_groupHook;
EffectFn g_every = nullptr, g_owned = nullptr, g_continent = nullptr, g_group = nullptr;
TriggerFn g_any = nullptr;
anvil::Change g_everyPass, g_anyExit, g_ownedList, g_ownedPass;

volatile LONG g_active = 0;
const unsigned char* const* g_rootGlobal = nullptr;
std::size_t g_allProvinces = 0, g_provinceCount = 0;
std::size_t g_template = 0, g_templateFlags = 0, g_skipFlags = 0;
unsigned char g_templateMask = 0, g_skipMask = 0;
std::size_t g_limit = 0, g_limitCount = 0, g_children = 0, g_childrenCount = 0, g_ownedCount = 0;
std::size_t g_flagsBegin = 0, g_flagsEnd = 0, g_permBegin = 0, g_permEnd = 0;
sb::TriggerLayout g_layout;
std::wstring* g_dir = nullptr;
volatile LONG g_dirty = 0;

// The province pointer array of the game state, or null.
struct Provinces {
    const unsigned char* const* items = nullptr;
    int count = 0;
};

Provinces CurrentProvinces() noexcept {
    const unsigned char* root = *g_rootGlobal;
    if (root == nullptr) return {};
    Provinces p{sb::Read<const unsigned char* const*>(root, g_allProvinces), sb::Read<std::int32_t>(root, g_provinceCount)};
    if (p.items == nullptr || p.count < 0) return {};
    return p;
}

// Prefix counts of the provinces that reach a limit, for the array as it was when built: every[i] = how many of
// the first i have template bit +0x228 set, any[i] = of those, how many have +0x229 clear too.
SRWLOCK g_cacheLock = SRWLOCK_INIT;
const void* g_cacheItems = nullptr;
int g_cacheCount = -1;
std::vector<std::int32_t>* g_prefixEvery = nullptr;
std::vector<std::int32_t>* g_prefixAny = nullptr;

void RebuildCache(const Provinces& p) {
    g_prefixEvery->assign(static_cast<std::size_t>(p.count) + 1, 0);
    g_prefixAny->assign(static_cast<std::size_t>(p.count) + 1, 0);
    int every = 0, any = 0;
    for (int i = 0; i < p.count; ++i) {
        const unsigned char* province = p.items[i];
        const auto* tmpl = province != nullptr ? sb::Read<const unsigned char*>(province, g_template) : nullptr;
        if (tmpl != nullptr && (sb::Read<unsigned char>(tmpl, g_templateFlags) & g_templateMask) != 0) {
            ++every;
            if ((sb::Read<unsigned char>(tmpl, g_skipFlags) & g_skipMask) == 0) ++any;
        }
        (*g_prefixEvery)[static_cast<std::size_t>(i) + 1] = every;
        (*g_prefixAny)[static_cast<std::size_t>(i) + 1] = any;
    }
    g_cacheItems = p.items;
    g_cacheCount = p.count;
}

// Candidates among the first `walked` provinces of the current array (`any`: any_province's test).
std::int64_t Candidates(const Provinces& p, int walked, bool any) noexcept {
    if (p.items == nullptr || walked <= 0) return 0;
    AcquireSRWLockShared(&g_cacheLock);
    bool fresh = g_cacheItems == p.items && g_cacheCount == p.count;
    std::int64_t result = 0;
    if (fresh) result = (any ? *g_prefixAny : *g_prefixEvery)[static_cast<std::size_t>(std::min(walked, p.count))];
    ReleaseSRWLockShared(&g_cacheLock);
    if (fresh) return result;
    AcquireSRWLockExclusive(&g_cacheLock);
    try {
        if (g_cacheItems != p.items || g_cacheCount != p.count) RebuildCache(p);
        result = (any ? *g_prefixAny : *g_prefixEvery)[static_cast<std::size_t>(std::min(walked, p.count))];
    } catch (...) {
        result = 0;
    }
    ReleaseSRWLockExclusive(&g_cacheLock);
    return result;
}

// Flag-vector lengths of every province, taken on days that start on the 1st of a month.
struct FlagSample {
    std::int64_t day = -1;
    std::int64_t provinces = 0, flags = 0, permanent = 0, max_flags = 0, max_permanent = 0;
    std::int64_t hist_flags[sb::kFlagBuckets] = {}, hist_permanent[sb::kFlagBuckets] = {};
};
FlagSample* g_flagSample = nullptr;  // the latest, under g_flagLock
std::int64_t g_flagSamples = 0;
SRWLOCK g_flagLock = SRWLOCK_INIT;

void TakeFlagSample(std::int64_t day) {
    const Provinces p = CurrentProvinces();
    if (p.items == nullptr) return;
    FlagSample s;
    s.day = day;
    for (int i = 0; i < p.count; ++i) {
        const unsigned char* province = p.items[i];
        if (province == nullptr) continue;
        const auto length = [&](std::size_t begin, std::size_t end) {
            const auto b = sb::Read<std::uintptr_t>(province, begin), e = sb::Read<std::uintptr_t>(province, end);
            return e >= b ? static_cast<std::int64_t>((e - b) / 2) : 0;
        };
        const std::int64_t f = length(g_flagsBegin, g_flagsEnd), q = length(g_permBegin, g_permEnd);
        ++s.provinces;
        s.flags += f;
        s.permanent += q;
        s.max_flags = std::max(s.max_flags, f);
        s.max_permanent = std::max(s.max_permanent, q);
        ++s.hist_flags[sb::FlagBucketOf(f)];
        ++s.hist_permanent[sb::FlagBucketOf(q)];
    }
    AcquireSRWLockExclusive(&g_flagLock);
    *g_flagSample = s;
    ++g_flagSamples;
    ReleaseSRWLockExclusive(&g_flagLock);
}

void OnDayStart(int kind, std::int64_t day) {
    if (g_active == 0) return;
    if (kind == sb::kJan1Day || kind == sb::kFeb1Day || kind == sb::kFirstDay) TakeFlagSample(day);
}

// --- counters ---

struct Totals {
    volatile LONG64 calls = 0, walked = 0, candidates = 0, passes = 0, incl = 0, excl = 0;

    void Add(std::int64_t w, std::int64_t c, std::int64_t p, LONG64 in, LONG64 ex) noexcept {
        InterlockedIncrement64(&calls);
        InterlockedExchangeAdd64(&walked, w);
        InterlockedExchangeAdd64(&candidates, c);
        InterlockedExchangeAdd64(&passes, p);
        InterlockedExchangeAdd64(&incl, in);
        InterlockedExchangeAdd64(&excl, ex);
    }
};
Totals g_byDay[kLoops][sb::kLimitKinds][sb::kDayKinds];
Totals g_byRatio[kLoops][sb::kLimitKinds][sb::kPassBuckets];

// One loop object (an effect or trigger of the loaded script), keyed by its address.
struct Site {
    volatile LONG64 key = 0;  // the object's address; 0 = free
    volatile LONG order = 0;  // the order in which the probe first saw it
    LONG loop = 0;
    const void* limit = nullptr;  // the limit array the shape was read from
    LONG limitCount = 0;
    sb::LimitShape shape;
    volatile LONG ready = 0;  // shape written
    Totals all;
    Totals zero;  // the calls that passed no province
};
constexpr int kSites = 16384;
Site* g_sites = nullptr;
volatile LONG g_siteOrder = 0;
volatile LONG64 g_siteOverflow = 0;

Site* SiteOf(const void* object, int loop) noexcept {
    const auto key = static_cast<LONG64>(reinterpret_cast<std::uintptr_t>(object));
    std::uint32_t slot = static_cast<std::uint32_t>((static_cast<std::uint64_t>(key) * 0x9E3779B97F4A7C15ull) >> 50);
    for (int probe = 0; probe < kSites; ++probe, slot = (slot + 1) % kSites) {
        Site& s = g_sites[slot];
        const LONG64 seen = s.key;
        if (seen == key) return &s;
        if (seen == 0) {
            const LONG64 prev = InterlockedCompareExchange64(&s.key, key, 0);
            if (prev == 0) {
                s.loop = loop;
                InterlockedExchange(&s.order, InterlockedIncrement(&g_siteOrder));
                return &s;
            }
            if (prev == key) return &s;
        }
    }
    return nullptr;
}

// The limit's shape, read again when the object's limit array changed (an address reused after a reload).
int ShapeOf(Site* site, const void* object, std::size_t list_offset, std::size_t count_offset) noexcept {
    const auto* list = sb::Read<const void* const*>(object, list_offset);
    const auto count = sb::Read<std::int32_t>(object, count_offset);
    if (site == nullptr) return sb::ShapeOfLimit(g_layout, list, count).kind();
    if (site->ready == 0 || site->limit != list || site->limitCount != count) {
        site->shape = sb::ShapeOfLimit(g_layout, list, count);
        site->limit = list;
        site->limitCount = count;
        InterlockedExchange(&site->ready, 1);
    }
    return site->shape.kind();
}

// The call in progress on this thread: what the mid hooks count, and the time of loops nested in it.
struct Frame {
    std::int64_t passes = 0, owned = -1;
    std::uintptr_t lastSlot = 0;  // any_province: the slot at its exit
    LONG64 child = 0;
};
thread_local Frame t_frame;

struct Result {
    std::int64_t walked = 0, candidates = 0, passes = 0;
};

template <class Call> void Observe(int loop, void* object, std::size_t list_offset, std::size_t count_offset,
                                   Call&& call, Result (*measure)(const Frame&, const Provinces&, bool)) {
    // The whole span of this function, bookkeeping included, is a nested loop's time for the caller's frame.
    const LONG64 entered = sb::Ticks();
    Site* site = SiteOf(object, loop);
    if (site == nullptr) InterlockedIncrement64(&g_siteOverflow);
    const int shape = ShapeOf(site, object, list_offset, count_offset);
    const Provinces provinces = CurrentProvinces();
    const Frame saved = t_frame;
    t_frame = Frame{};
    // Gives the caller its frame back also when the game's code throws through this call.
    struct Restore {
        const Frame& saved;
        LONG64 entered;
        ~Restore() {
            t_frame = saved;
            t_frame.child += sb::Ticks() - entered;
        }
    } restore{saved, entered};
    const LONG64 start = sb::Ticks();
    const bool result = call();
    const LONG64 incl = sb::Ticks() - start;
    const Frame mine = t_frame;
    const LONG64 excl = incl - mine.child;
    const Result r = measure(mine, provinces, result);
    const int kind = sb::CurrentDayKind();
    g_byDay[loop][shape][kind].Add(r.walked, r.candidates, r.passes, incl, excl);
    g_byRatio[loop][shape][sb::PassBucketOf(r.passes, r.candidates)].Add(r.walked, r.candidates, r.passes, incl, excl);
    if (site != nullptr) {
        site->all.Add(r.walked, r.candidates, r.passes, incl, excl);
        if (r.passes == 0) site->zero.Add(r.walked, r.candidates, r.passes, incl, excl);
    }
    InterlockedIncrement64(&EU4SB_ProvinceLoopProbeStats.requests);
    InterlockedExchangeAdd64(&EU4SB_ProvinceLoopProbeStats.hits, r.passes);
    InterlockedExchange(&g_dirty, 1);
}

void EveryDetour(void* effect, void* scope, int a3) {
    Observe(kEvery, effect, g_limit, g_limitCount, [&] { g_every(effect, scope, a3); return false; },
            [](const Frame& f, const Provinces& p, bool) {
                return Result{p.count, Candidates(p, p.count, false), f.passes};
            });
}

std::uint8_t AnyDetour(void* trigger, void* scope) {
    std::uint8_t answer = 0;
    Observe(kAny, trigger, g_children, g_childrenCount, [&] { answer = g_any(trigger, scope); return answer != 0; },
            [](const Frame& f, const Provinces& p, bool result) {
                std::int64_t walked = p.count;
                const auto items = reinterpret_cast<std::uintptr_t>(p.items);
                if (result && p.items != nullptr && f.lastSlot >= items) {
                    walked = std::min<std::int64_t>(static_cast<std::int64_t>((f.lastSlot - items) / 8) + 1, p.count);
                }
                return Result{walked, Candidates(p, static_cast<int>(walked), true), result ? 1 : 0};
            });
    return answer;
}

void OwnedDetour(void* effect, void* scope, int a3) {
    Observe(kOwned, effect, g_limit, g_limitCount, [&] { g_owned(effect, scope, a3); return false; },
            [](const Frame& f, const Provinces&, bool) {
                const std::int64_t walked = f.owned < 0 ? 0 : f.owned;
                return Result{walked, walked, f.passes};
            });
}

// The two scopes: calls, time and the limit's shape only.
Result Unmeasured(const Frame&, const Provinces&, bool) { return Result{}; }

void ContinentDetour(void* effect, void* scope, int a3) {
    Observe(kContinent, effect, g_limit, g_limitCount, [&] { g_continent(effect, scope, a3); return false; }, &Unmeasured);
}

void GroupDetour(void* effect, void* scope, int a3) {
    Observe(kGroup, effect, g_limit, g_limitCount, [&] { g_group(effect, scope, a3); return false; }, &Unmeasured);
}

// --- files ---

void WriteTotals(std::ostream& out, const std::string& head, const Totals& t, double ms) {
    out << head << t.calls << "\t" << t.walked << "\t" << t.candidates << "\t" << t.passes << "\t" << t.incl * ms
        << "\t" << t.excl * ms << "\n";
}

void WriteFiles() {
    const double ms = sb::TicksToMs(1);
    std::vector<std::pair<const wchar_t*, std::string>> files;
    try {
        std::ostringstream day, ratio, effects, flags;
        day << "loop\tlimit\tconvention\tclass\tcalls\twalked\tcandidates\tpasses\tincl_ms\texcl_ms\n";
        ratio << "loop\tlimit\tpassing\tcalls\twalked\tcandidates\tpasses\tincl_ms\texcl_ms\n";
        for (int l = 0; l < kLoops; ++l) {
            for (int s = 0; s < sb::kLimitKinds; ++s) {
                const std::string head = std::string(kLoopNames[l]) + "\t" + sb::LimitKindName(s) + "\t";
                // Per class in both conventions: each kind adds to one class of each.
                Totals entry[sb::kDayClasses], after[sb::kDayClasses];
                auto add = [](Totals& to, const Totals& from) {
                    to.calls += from.calls;
                    to.walked += from.walked;
                    to.candidates += from.candidates;
                    to.passes += from.passes;
                    to.incl += from.incl;
                    to.excl += from.excl;
                };
                for (int k = 0; k < sb::kDayKindsInDay; ++k) {
                    add(entry[sb::EntryClass(k)], g_byDay[l][s][k]);
                    add(after[sb::AfterClass(k)], g_byDay[l][s][k]);
                }
                for (int c = 0; c < sb::kDayClasses; ++c) {
                    if (entry[c].calls != 0) WriteTotals(day, head + "entry\t" + sb::DayClassName(c) + "\t", entry[c], ms);
                }
                for (int c = 0; c < sb::kDayClasses; ++c) {
                    if (after[c].calls != 0) WriteTotals(day, head + "after\t" + sb::DayClassName(c) + "\t", after[c], ms);
                }
                if (g_byDay[l][s][sb::kOutside].calls != 0)
                    WriteTotals(day, head + "outside\t-\t", g_byDay[l][s][sb::kOutside], ms);
                for (int b = 0; b < sb::kPassBuckets; ++b) {
                    if (g_byRatio[l][s][b].calls != 0)
                        WriteTotals(ratio, head + sb::PassBucketName(b) + "\t", g_byRatio[l][s][b], ms);
                }
            }
        }
        // The 500 loop objects with the most exclusive time.
        std::vector<const Site*> sites;
        for (int i = 0; i < kSites; ++i) {
            if (g_sites[i].key != 0 && g_sites[i].ready != 0) sites.push_back(&g_sites[i]);
        }
        std::sort(sites.begin(), sites.end(), [](const Site* a, const Site* b) { return a->all.excl > b->all.excl; });
        if (sites.size() > 500) sites.resize(500);
        effects << "order\tloop\ttriggers\tflags\tlimit\tcalls\twalked\tcandidates\tpasses\tincl_ms\texcl_ms\t"
                   "zero_calls\tzero_candidates\tzero_excl_ms\n";
        for (const Site* s : sites) {
            effects << s->order << "\t" << kLoopNames[s->loop] << "\t" << s->shape.triggers << "\t" << s->shape.flags
                    << "\t" << sb::LimitKindName(s->shape.kind()) << "\t" << s->all.calls << "\t" << s->all.walked << "\t"
                    << s->all.candidates << "\t" << s->all.passes << "\t" << s->all.incl * ms << "\t" << s->all.excl * ms
                    << "\t" << s->zero.calls << "\t" << s->zero.candidates << "\t" << s->zero.excl * ms << "\n";
        }
        effects << "objects\t" << g_siteOrder << "\toverflow\t" << g_siteOverflow << "\n";
        AcquireSRWLockShared(&g_flagLock);
        const FlagSample sample = *g_flagSample;
        const std::int64_t samples = g_flagSamples;
        ReleaseSRWLockShared(&g_flagLock);
        flags << "length_from\tprovinces_flags\tprovinces_permanent\n";
        for (int b = 0; b < sb::kFlagBuckets; ++b) {
            if (sample.hist_flags[b] != 0 || sample.hist_permanent[b] != 0)
                flags << sb::FlagBucketLow(b) << "\t" << sample.hist_flags[b] << "\t" << sample.hist_permanent[b] << "\n";
        }
        char date[48] = "-";
        if (sample.day >= 0) {
            const sb::MonthDay md = sb::MonthDayOf(sample.day);
            std::snprintf(date, sizeof date, "%lld.%d.%d", static_cast<long long>(sample.day / 365), md.month + 1, md.day);
        }
        flags << "sample_date\t" << date << "\t\n"
              << "samples\t" << samples << "\t\n"
              << "provinces\t" << sample.provinces << "\t" << sample.provinces << "\n"
              << "total\t" << sample.flags << "\t" << sample.permanent << "\n"
              << "max\t" << sample.max_flags << "\t" << sample.max_permanent << "\n";
        files.emplace_back(L"province_loop_probe.tsv", day.str());
        files.emplace_back(L"province_loop_ratio.tsv", ratio.str());
        files.emplace_back(L"province_loop_effects.tsv", effects.str());
        files.emplace_back(L"province_flags.tsv", flags.str());
        for (const auto& [name, text] : files) sb::ReplaceFileWith(*g_dir + L"\\" + name, text);
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    for (;;) {
        Sleep(kWriteEveryMs);
        if (InterlockedExchange(&g_dirty, 0) != 0) WriteFiles();
    }
}

}  // namespace

namespace sb {

bool InstallProvinceLoopProbe(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_prefixEvery = new std::vector<std::int32_t>();
        g_prefixAny = new std::vector<std::int32_t>();
        g_flagSample = new FlagSample();
        g_sites = new Site[kSites];
    } catch (...) {
        return false;
    }
    g_rootGlobal = host.data(sym::game_root);
    const auto value = [&](auto symbol, const char* name) { return static_cast<std::size_t>(host.value(symbol, name)); };
    g_allProvinces = value(sym::province_array_read, "all_provinces_offset");
    g_provinceCount = value(sym::province_array_read, "province_count_offset");
    g_template = value(sym::any_province_test, "template_offset");
    g_templateFlags = value(sym::any_province_test, "template_flags_offset");
    g_templateMask = static_cast<unsigned char>(value(sym::any_province_test, "template_mask"));
    g_skipFlags = value(sym::any_province_test, "skip_flags_offset");
    g_skipMask = static_cast<unsigned char>(value(sym::any_province_test, "skip_mask"));
    g_limit = value(sym::every_province_limit, "limit_offset");
    g_limitCount = value(sym::every_province_limit, "limit_count_offset");
    g_children = value(sym::any_province_children, "children_offset");
    g_childrenCount = value(sym::any_province_children, "children_count_offset");
    g_ownedCount = value(sym::owned_province_list, "owned_count_offset");
    g_flagsBegin = value(sym::province_flags_read, "flags_begin_offset");
    g_flagsEnd = value(sym::province_flags_read, "flags_end_offset");
    g_permBegin = value(sym::province_flags_read, "permanent_begin_offset");
    g_permEnd = value(sym::province_flags_read, "permanent_end_offset");
    g_layout.eval_slot = value(sym::every_province_limit, "evaluate_slot");
    g_layout.and_children = value(sym::and_trigger_eval, "and_children_offset");
    g_layout.and_count = value(sym::and_trigger_eval, "and_count_offset");
    g_layout.and_eval = reinterpret_cast<std::uintptr_t>(host.address(sym::and_trigger_eval));
    g_layout.flag_eval = reinterpret_cast<std::uintptr_t>(host.address(sym::province_flag_eval));
    Undo undo;
    host.hook(g_everyHook, sym::every_province_effect, &EveryDetour);
    undo.add(g_everyHook);
    host.hook(g_anyHook, sym::any_province_trigger, &AnyDetour);
    undo.add(g_anyHook);
    host.hook(g_ownedHook, sym::owned_province_effect, &OwnedDetour);
    undo.add(g_ownedHook);
    host.hook(g_continentHook, sym::continent_effect, &ContinentDetour);
    undo.add(g_continentHook);
    host.hook(g_groupHook, sym::province_group_effect, &GroupDetour);
    undo.add(g_groupHook);
    g_everyPass = host.mid_hook(sym::every_province_pass, [] { ++t_frame.passes; });
    undo.add(g_everyPass);
    g_anyExit = host.mid_hook(sym::any_province_exit, [](anvil::Cpu& cpu) { t_frame.lastSlot = cpu.rsi; });
    undo.add(g_anyExit);
    g_ownedList = host.mid_hook(sym::owned_province_list, [](anvil::Cpu& cpu) {
        t_frame.owned = sb::Read<std::int32_t>(reinterpret_cast<const void*>(cpu.rsp), g_ownedCount);
    });
    undo.add(g_ownedList);
    g_ownedPass = host.mid_hook(sym::owned_province_pass, [] { ++t_frame.passes; });
    undo.add(g_ownedPass);
    g_every = g_everyHook.next_pointer();
    g_any = g_anyHook.next_pointer();
    g_owned = g_ownedHook.next_pointer();
    g_continent = g_continentHook.next_pointer();
    g_group = g_groupHook.next_pointer();
    InstallDayClock(host, &OnDayStart);
    undo.keep();
    InterlockedExchange(&g_active, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows province_loop_probe writer");
        CloseHandle(thread);
    }
    InterlockedExchange(&EU4SB_ProvinceLoopProbeStats.mode, 1);
    InterlockedExchange(&EU4SB_ProvinceLoopProbeStats.initialized, 1);
    Log(ANVIL_LOG_INFO, "province_loop_probe: observing the script loops over provinces; counters in "
        "province_loop*.tsv and province_flags.tsv every %u s", kWriteEveryMs / 1000);
    return true;
}

}  // namespace sb
