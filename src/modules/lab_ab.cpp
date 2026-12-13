// The lab's in-process A/B switch (lab only, no setting): BELLOWS_LAB_AB=<module>:<block days>:<phase> switches one
// module off and on again by blocks of game days inside one game process, so one process measures both arms
// (lab_ab_core.hpp). CONTRIBUTING.md, "The in-process switch", says what its results count for.
//
// It runs only with the Diagnostics module on, like the lab's other tools, and only for a module of the table below
// that the core turned on and that runs "on" (not its check). At the start of a day (the day clock's callback, on
// the main thread, before the game's day runs) the module's own Switch* removes its changes or requests them again;
// Anvil enables or removes them with the game's other threads stopped and outside the changed code. A module whose
// state outlives a block forgets it when it is switched on (parfor_pool's measured costs); a module that cannot be
// switched safely is not in the table, and a module in it refuses while a module that changes the same functions is
// on (the chain order would differ after a switch). "none" switches nothing: an A/A of the design itself.
//
// lab_ab.tsv in anvil/data/bellows has a row for the first day of each session and one per switch: the entry date
// (as tick_profile_days.tsv writes it), the day index in the session, the arm from that day on (on, off, or failed),
// whether the module changed before that day (a switch day, which the lab leaves out of both arms) and the time the
// change took. A refused change stops the switching for the process ("failed"): the lab rejects that run.
#include "modules.hpp"
#include "../file_write.hpp"
#include "lab_ab_core.hpp"

#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string>

namespace {

namespace ab = sb::lab_ab;

bool SwitchNone(anvil::Host&, bool) { return true; }

struct Target {
    const char* name;
    bool (*set)(anvil::Host&, bool on);
    const char* conflicts[3];  // modules whose changes share this module's functions
    const char* part_of = nullptr;  // the module, when the name is of a part of it that switches alone
};

constexpr Target kTargets[] = {
    {"none", &SwitchNone, {}},
    {"ets_lookup", &sb::SwitchEtsLookup, {}},
    {"land_maintenance", &sb::SwitchLandMaintenance, {}},
    {"separatism_end", &sb::SwitchSeparatismEnd, {}},
    {"core_expiry", &sb::SwitchCoreExpiry, {}},
    {"trade_access", &sb::SwitchTradeAccess, {}},
    {"modifier_reset_once", &sb::SwitchModifierResetOnce, {"modifier_reset_in_place"}},
    {"modifier_reset_fresh", &sb::SwitchModifierResetFresh, {"modifier_reset_in_place"}, "modifier_reset_once"},
    {"parfor_pool", &sb::SwitchParforPool, {"parfor_tasks", "parfor_probe"}},
    {"relation_month", &sb::SwitchRelationMonth, {}},
    {"relation_progress", &sb::SwitchRelationProgress, {}, "relation_month"},
};

const Target* g_target = nullptr;
std::optional<anvil::Host> g_host;  // the module's own handle: its changes belong to it
ab::Schedule* g_schedule = nullptr;
std::wstring* g_file = nullptr;
std::string* g_rows = nullptr;
bool g_on = true;
bool g_failed = false;
volatile LONG g_newSession = 0;

void Row(std::int64_t day, std::int64_t index, const char* arm, bool switched, double ms) {
    char line[160];
    std::snprintf(line, sizeof line, "%s\t%lld\t%s\t%d\t%.3f\n", ab::DateOf(day).c_str(),
                  static_cast<long long>(index), arm, switched ? 1 : 0, ms);
    *g_rows += line;
    sb::ReplaceFileWith(*g_file, *g_rows);
}

void OnDayStart(int, std::int64_t day) {
    if (g_failed) return;
    try {
        if (InterlockedExchange(&g_newSession, 0) != 0) g_schedule->Reset();
        const ab::Schedule::Step step = g_schedule->Day(day, g_on);
        if (!step.change) {
            if (step.index == 0) Row(day, 0, g_on ? "on" : "off", false, 0.0);
            return;
        }
        const LONG64 start = sb::Ticks();
        bool ok = false;
        const char* why = "refused";
        try {
            ok = g_target->set(*g_host, step.on);
        } catch (const std::exception& e) {
            sb::Log(ANVIL_LOG_WARNING, "lab_ab: switching %s %s failed: %s", g_target->name, step.on ? "on" : "off",
                    e.what());
            why = "an exception";
        } catch (...) {
            why = "an exception";
        }
        const double ms = sb::TicksToMs(sb::Ticks() - start);
        if (ok) {
            g_on = step.on;
            Row(day, step.index, g_on ? "on" : "off", true, ms);
            return;
        }
        g_failed = true;
        Row(day, step.index, "failed", true, ms);
        sb::Log(ANVIL_LOG_WARNING, "lab_ab: switching %s %s on %s failed (%s); no further switch in this process",
                g_target->name, step.on ? "on" : "off", ab::DateOf(day).c_str(), why);
    } catch (...) {
        g_failed = true;  // no memory for a row: stop rather than run on unrecorded
    }
}

}  // namespace

namespace sb {

void InstallLabAb(anvil::Host& diagnostics, const std::function<LabAbModule(const char*)>& find) {
    char value[96] = {};
    const DWORD length = GetEnvironmentVariableA("BELLOWS_LAB_AB", value, sizeof value);
    if (length == 0) return;  // unset: the usual case
    if (length >= sizeof value) {
        Log(ANVIL_LOG_WARNING, "lab_ab: BELLOWS_LAB_AB is too long; no switch");
        return;
    }
    const ab::Spec spec = ab::ParseSpec(value);
    if (!spec.error.empty()) {
        Log(ANVIL_LOG_WARNING, "lab_ab: BELLOWS_LAB_AB=%s: %s; no switch", value, spec.error.c_str());
        return;
    }
    for (const Target& t : kTargets) {
        if (spec.module == t.name) g_target = &t;
    }
    if (g_target == nullptr) {
        Log(ANVIL_LOG_WARNING, "lab_ab: %s cannot be switched in a running game (none, ets_lookup, trade_access, core_expiry, land_maintenance, separatism_end, modifier_reset_once, modifier_reset_fresh, relation_month, relation_progress, parfor_pool can); "
            "no switch", spec.module.c_str());
        return;
    }
    if (g_target->set != &SwitchNone) {
        const LabAbModule m = find(g_target->part_of != nullptr ? g_target->part_of : g_target->name);
        if (!m.active || m.mode != Mode::On || !m.handle) {
            Log(ANVIL_LOG_WARNING, "lab_ab: %s is not on (or runs its check); no switch", g_target->name);
            g_target = nullptr;
            return;
        }
        for (const char* other : g_target->conflicts) {
            if (other != nullptr && find(other).active) {
                Log(ANVIL_LOG_WARNING, "lab_ab: %s changes the same functions as %s, which is on; no switch",
                    other, g_target->name);
                g_target = nullptr;
                return;
            }
        }
        g_host = m.handle;
    } else {
        g_host = diagnostics;
    }
    try {
        g_schedule = new ab::Schedule(spec.block, spec.phase);
        g_file = new std::wstring(diagnostics.data_dir().wstring() + L"\\lab_ab.tsv");
        g_rows = new std::string("date\tindex\tarm\tswitched\tms\n");
        if (!InstallDayClock(diagnostics, &OnDayStart)) throw std::runtime_error("the day clock has no room for its callback");
    } catch (const std::exception& e) {
        Log(ANVIL_LOG_WARNING, "lab_ab: %s; no switch", e.what());
        g_target = nullptr;
        return;
    }
    sb::ReplaceFileWith(*g_file, *g_rows);
    Log(ANVIL_LOG_INFO, "lab_ab: switching %s every %d days, the first block %s (BELLOWS_LAB_AB, lab only); rows in "
        "lab_ab.tsv", g_target->name, spec.block, spec.phase == 0 ? "on" : "off");
}

void NoteLabAbSession() noexcept {
    if (g_target != nullptr) InterlockedExchange(&g_newSession, 1);
}

}  // namespace sb
