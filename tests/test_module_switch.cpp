// One switch per feature (Bellows 2.0, Anvil ADR 0013): what a module runs as, from the core's switch
// and the Diagnostics module; and plugin.toml's [[modules]] against plugin/settings.toml (against the
// ids src/plugin.cpp asks for: tests/test_plugin_load.cpp): every module in
// a group of the plugin page's order (Modules), short names and descriptions, every setting a module's, the checks and
// profiles in Diagnostics, and each mode setting of 1.x retired into its module.
#include "module_switch.hpp"

#include <toml++/toml.hpp>

#include <cassert>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

using sb::Mode;

namespace {

// Words of a name; a number ("speed 5") is not one.
std::size_t Words(const std::string& text) {
    std::size_t words = 0, start = 0;
    while (start < text.size()) {
        std::size_t end = text.find(' ', start);
        if (end == std::string::npos) end = text.size();
        const std::string word = text.substr(start, end - start);
        if (!word.empty() && word.find_first_not_of("0123456789") != std::string::npos) ++words;
        start = end + 1;
    }
    return words;
}

std::set<std::string> Strings(const toml::node_view<const toml::node>& node) {
    std::set<std::string> out;
    if (const auto* array = node.as_array()) {
        for (const auto& value : *array) out.insert(value.value<std::string>().value());
    }
    return out;
}

}  // namespace

int main() {
    // The core's switch decides; a check needs Diagnostics.
    assert(sb::FeatureMode(false, true, true) == Mode::Off);
    assert(sb::FeatureMode(true, false, false) == Mode::On);
    assert(sb::FeatureMode(true, false, true) == Mode::On);  // a check without Diagnostics does nothing
    assert(sb::FeatureMode(true, true, false) == Mode::On);
    assert(sb::FeatureMode(true, true, true) == Mode::Verify);
    assert(sb::MimallocMode(false, true) == Mode::Off);
    assert(sb::MimallocMode(true, false) == Mode::Startup);
    assert(sb::MimallocMode(true, true) == Mode::On);
    assert(sb::ProfileMode(false, true) == Mode::Off);
    assert(sb::ProfileMode(true, false) == Mode::Off);
    assert(sb::ProfileMode(true, true) == Mode::On);

    const toml::table manifest = toml::parse_file(SB_PLUGIN_MANIFEST);
    const toml::table schema = toml::parse_file(SB_SETTINGS_SCHEMA);
    const toml::table& settings = *schema["setting"].as_table();
    const toml::table& retired = *schema["retired"].as_table();
    const toml::array& modules = *manifest["modules"].as_array();
    assert(manifest["affects_gameplay"].value<bool>() == false);

    const std::vector<std::string> order = {"Start-up", "Loading", "Simulation", "Saving", "For testing"};
    std::vector<std::string> groups;  // in the order of their first module
    std::map<std::string, bool> declared;  // id -> default
    std::map<std::string, std::string> names;
    for (const auto& node : modules) {
        const toml::table& m = *node.as_table();
        const std::string id = m["id"].value<std::string>().value();
        const std::string name = m["name"].value<std::string>().value();
        const std::string description = m["description"].value<std::string>().value();
        const std::string group = m["group"].value<std::string>().value();
        const bool on = m["default"].value_or(true);
        assert(declared.emplace(id, on).second);
        names[id] = name;
        if (groups.empty() || groups.back() != group) groups.push_back(group);
        assert(m["affects_gameplay"].value<bool>() == false);
        assert(!m.contains("allow_ironman") && !m.contains("allow_multiplayer"));
        // ui-guidelines §6: two to four words, one sentence of about 100 characters.
        if (Words(name) > 4 || description.size() > 110) std::printf("module %s: name or description too long\n", id.c_str());
        assert(Words(name) <= 4 && description.size() <= 110);
        assert(description.find("Simulation:") == std::string::npos && description.find("Verify") == std::string::npos);
    }
    assert(groups == order);  // each group once, in the plugin page's order
    assert(declared.size() == 73 && declared.size() <= 128);  // Anvil 1.28 allows 128 modules
    assert(declared.at("diagnostics") == false);

    // The settings profile (Anvil ADR 0015): Default for the base game and every mod without a
    // profile, and M&T 3.0 by its Workshop item, the one mod for which a module differs. A profile
    // does not inherit, so each lists its whole set: exactly the modules and prototype values that
    // passed the lab's check. Each differs from its default (off, or another enum value), so the profile
    // changes it, and none is a lab tool (Diagnostics) or a module still waiting for its own checks.
    assert(settings["profile"]["type"].value<std::string>() == "profile");
    const toml::table& profiles = *schema["profile"].as_table();
    assert(profiles.size() == 2);
    const auto expect = [&](const char* id, const char* workshop, const std::set<std::string>& on,
                            const std::set<std::string>& values) {
        const toml::table& p = *profiles[id].as_table();
        if (workshop) {
            assert(p["match"].as_array()->size() == 1 && p["match"][0]["workshop_id"].value<std::string>() == workshop);
        } else {
            assert(!p.contains("match"));
        }
        std::set<std::string> gotOn, gotValues;
        for (const auto& [module, node] : *p["modules"].as_table()) {
            const std::string m(module.str());
            assert(node.value<bool>() == true && declared.at(m) == false);
            gotOn.insert(m);
        }
        for (const auto& [setting, node] : *p["values"].as_table()) {
            const std::string s(setting.str());
            if (node.is_string()) {
                // An enum setting (ADR 0015): one of its declared values, other than its default.
                const std::string v = node.value<std::string>().value();
                assert(settings[s]["type"].value<std::string>() == "enum" && settings[s]["default"].value<std::string>() != v);
                bool declaredValue = false;
                for (const auto& e : *settings[s]["values"].as_array()) {
                    declaredValue = declaredValue || (*e.as_table())["name"].value<std::string>() == v;
                }
                assert(declaredValue);
            } else {
                assert(node.value<bool>() == true && settings[s]["default"].value<bool>() == false);
            }
            assert(settings[s]["module"].value<std::string>() != "diagnostics");
            gotValues.insert(s);
        }
        assert(gotOn == on && gotValues == values);
        assert(!gotOn.contains("diagnostics"));
    };
    const std::set<std::string> base = {"text_lexer", "fixed_read", "conquer_scan", "diplo_scan", "relation_month",
                                        "knowledge_index", "loc_index", "variable_write", "province_view_leak",
                                        "modifier_reset_once", "checksum_defer", "timed_modifier_skip", "modifier_add_calc_once",
                                        "army_power_memo",
                                        "trade_power_skip", "ets_lookup", "month_loops", "is_number", "trade_access", "core_expiry",
                                        "separatism_end",
                                        "land_maintenance",
                                        "country_flag_scan", "never_throttle", "transfer_read", "save_inflate",
                                        "threat_table"};
    const std::set<std::string> baseValues = {"border_distance_pairs", "border_distance_scan", "modifier_merge_dense"};
    const auto with = [&](std::set<std::string> extra) {
        extra.insert(base.begin(), base.end());
        return extra;
    };
    // Default and mt3 also compress saves on several threads (checked on each one's compressed autosaves).
    std::set<std::string> defaultValues = baseValues;
    defaultValues.insert("save_compress_threads");
    // Both run the parallel loops on Bellows' pool (parfor_pool: series on the base game, Ante Bellum, Anbennar and
    // M&T 1570). cannon_merge: Default only, its target was not shown faster on M&T.
    // Default also answers the monthly favor update from favors_scan's list of live countries (a series on the
    // loop's own time on Anbennar, a guard on the tick's work on three saves); on M&T 3.0 it has too little to save.
    // unit_name_index: Default only (its card proposes no other profile).
    // Both sum saves on several threads (save_checksum: series on the autosave's stop on the base game, Anbennar,
    // Ante Bellum and M&T 1570).
    // Both wake the loading screen's helper at the end of a save (save_wake: series on the autosave's stop on the same
    // three and on M&T 1570).
    // Both write their saves' provinces and countries on several threads beside the rest (save_parallel, with
    // save_parallel_ahead: a check and a series on the same three and on M&T 1570).
    defaultValues.insert("save_parallel_ahead");
    std::set<std::string> mt3Values = defaultValues;
    // Both move the main thread off an efficiency core (main_affinity: a series on the whole mask of a hybrid CPU
    // on the same three and on M&T 1570).
    // Both reset a country's modifier object in place and build the daily fleet lists from one copy of the fleets
    // (modifier_reset_in_place, fleet_reach: a check on the same three and M&T 1570, the tick by the in-process
    // switch on the four and in separate processes on the base game).
    expect("default", nullptr,
           with({"parfor_pool", "cannon_merge", "unit_name_index", "favors_scan", "save_checksum",
                 "save_wake", "save_parallel", "main_affinity", "modifier_reset_in_place", "fleet_reach"}),
           defaultValues);
    // M&T 3.0 also answers province flag tests from province_flag_index's bitsets (2 January series on M&T 1512).
    mt3Values.insert("province_flag_test");
    // ...and builds its saves' province variable blocks on worker threads (autosave series on M&T 1512).
    mt3Values.insert("variable_write_threads");
    // ... and keeps mimalloc for the whole session (series on M&T 1512; on the base game it made the year slower).
    mt3Values.insert("mimalloc_scope");
    // ... and walks the fort test's route in place (army_route_walk: its paired timer on the base game, its check
    // on three saves, the tick on M&T 1360; on Ante Bellum the tick was not shown at most 2 % slower).
    mt3Values.insert("army_route_walk");
    assert(profiles["mt3"]["values"]["mimalloc_scope"].value<std::string>() == "session");
    assert(!profiles["default"]["values"].as_table()->contains("mimalloc_scope"));
    // M&T 3.0 (its descriptor's version "v3.0"; 4.x would be another mod): its script variables and flags, its
    // trigger_switch pulse, its province modifier recalculations and its government names.
    // unit_name_index is in Default and, after its own M&T 1570 series, in M&T 3.0 too.
    // variable_op: its check's timer and a switched series on M&T 1570.
    // stage_units: M&T 3.0 only (its tick on Anbennar was not shown at most 2 % slower).
    expect("mt3", "2630437525",
           with({"province_flag_index", "variable_read", "variable_op", "trigger_switch_cache", "province_modifier_heap",
                 "govname_select", "building_modifier_share", "save_wake", "unit_name_index",
                 "parfor_pool", "save_checksum", "save_parallel", "main_affinity", "stage_units",
                 "modifier_reset_in_place", "fleet_reach"}),
           mt3Values);
    assert(profiles["mt3"]["match"][0]["version"].value<std::string>() == ">=3.0, <4");
    for (const auto& [id, node] : profiles) {
        const toml::table& p = *node.as_table();
        assert(p["description"].value<std::string>().value().size() <= 110);
        if (const toml::table* m = p["modules"].as_table()) {
            for (const auto& [module, on] : *m) assert(declared.contains(std::string(module.str())) && on.is_boolean());
        }
        if (const toml::table* v = p["values"].as_table()) {
            for (const auto& [setting, value] : *v) assert(settings.contains(setting.str()) && setting.str() != "profile");
        }
    }

    // Every setting belongs to a declared module and repeats no switch (ADR 0013, point 5).
    std::set<std::string> checks;
    for (const auto& [key, node] : settings) {
        const toml::table& s = *node.as_table();
        const std::string name(key.str());
        if (name == "profile") continue;  // the selector is the plugin's, above
        const std::string module = s["module"].value<std::string>().value_or("");
        if (!declared.contains(module)) std::printf("setting %s: module '%s' not declared\n", name.c_str(), module.c_str());
        assert(declared.contains(module));
        assert(!declared.contains(name));
        assert(s["description"].value<std::string>().value().size() <= 110);
        if (module != "diagnostics") {
            assert(!s["advanced"].value_or(false));
            continue;
        }
        // Diagnostics: bools, off until chosen; the checks are advanced and name a feature module.
        assert(s["type"].value<std::string>() == "bool" && s["default"].value<bool>() == false);
        if (name.ends_with("_check")) {
            const std::string feature = name.substr(0, name.size() - 6);
            assert(declared.contains(feature) && feature != "diagnostics");
            assert(s["advanced"].value_or(false));
            assert(s["label"].value<std::string>() == "Check: " + names.at(feature));
            checks.insert(feature);
        } else {
            assert(!s["advanced"].value_or(false) && s["group"].value<std::string>() == "Profiles");
        }
    }
    // The features that had a "verify" mode in 1.x, and the modules new since 2.0 (each has a check).
    const std::set<std::string> since2 = {"conquer_scan",   "diplo_scan",          "loc_index",
                                          "fixed_read",     "relation_month",      "province_flag_index",
                                          "variable_read",  "knowledge_index", "text_lexer",
                                          "variable_write", "ets_lookup", "province_view_leak",
                                          "modifier_reset_once", "modifier_reset_in_place", "reform_validate", "trigger_switch_cache", "is_number",
                                          "country_flag_scan", "month_loops", "province_modifier_heap",
                                          "timed_modifier_skip", "fleet_reach", "parfor_tasks", "save_checksum",
                                          "parfor_pool", "govname_select", "favors_scan", "trade_power_skip", "save_inflate",
                                          "variable_op",
                                          "same_federation", "building_modifier_share",
                                          "main_affinity", "cannon_merge",
                                          "unit_name_index", "rebel_pick_memo", "transfer_read", "variable_index",
                                          "save_parallel", "threat_table", "modifier_add_calc_once",
                                          "army_power_memo", "trade_access", "core_expiry", "land_maintenance",
                                          "separatism_end", "stage_units"};
    assert(checks.size() == 20 + since2.size());  // 20: frame_pacing_check (the outer cadence) since 3.0
    for (const std::string& id : since2) assert(checks.contains(id) && declared.at(id) == false);

    // Each module but Diagnostics and the modules new since 2.0 was a mode setting of 1.x (verifypath_session
    // an on / off one): its "off" turns the module off, and for a module off by default its "on" turns it on.
    // New since 3.0 without a check: save_wake only shortens a helper thread's sleep (CONTRIBUTING.md).
    const std::set<std::string> since3Unchecked = {"save_wake"};
    for (const std::string& id : since3Unchecked) assert(!checks.contains(id) && declared.at(id) == false);
    for (const auto& [id, on] : declared) {
        if (id == "diagnostics" || since2.contains(id) || since3Unchecked.contains(id)) {
            assert(!retired.contains(id));
            continue;
        }
        const toml::table* r = retired[id].as_table();
        if (r == nullptr) std::printf("module %s: no [retired.%s]\n", id.c_str(), id.c_str());
        assert(r != nullptr);
        assert((*r)["module"].value<std::string>() == id);
        assert(Strings((*r)["off"]) == std::set<std::string>{"off"});
        assert(r->contains("on") == !on);
        if (!on) assert(Strings((*r)["on"]).contains("on"));
    }
    // A module off by default whose 1.x setting had a "verify" mode is turned on by it too, so a
    // player who chose verify keeps the module; never_throttle had no verify mode.
    for (const char* id : {"attr_cache", "checksum_defer"}) {
        assert(Strings(retired[id]["on"]) == (std::set<std::string>{"on", "verify"}));
    }
    assert(Strings(retired["never_throttle"]["on"]) == std::set<std::string>{"on"});
    // Any other retired name is a renamed setting (save_compress_parallel): its entry names the module
    // and only removes the old value.
    for (const auto& [key, node] : retired) {
        assert(!settings.contains(key.str()));
        if (declared.contains(std::string(key.str()))) continue;
        const toml::table& r = *node.as_table();
        assert(declared.contains(r["module"].value_or(std::string())));
        assert(!r.contains("off") && !r.contains("on"));
    }

    std::printf("module_switch ok (%zu modules, %zu checks)\n", declared.size(), checks.size());
    return 0;
}
