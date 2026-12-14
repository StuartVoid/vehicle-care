// Vehicle care (ViceHook plugin): a car keeps its damage and its fuel between deliveries and saves.
//
// It watches the car the player is in, or was last in, remembers its engine, body and tank health and its fuel in
// mods\vehicle-care.txt, and gives no more than that back when the car returns as a new one. The rule is in
// care.h. Settings are in mods\vehicle-care.ini (keep_damage, keep_fuel); what it did is in mods\vehicle-care.log.
//
// Limits: a car is known by its model and two colours (this game gives scripts no number plate), and only health
// values come back, not dents or broken glass.
#include <windows.h>

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <map>
#include <string>
#include <tuple>

#include "care.h"
#include "main.h"
#include "natives.h"

namespace {

// Not in the native list by these names; the ids called by worldsmith by worldsmithh (GPL-3.0-or-later).
constexpr uint64_t GET_PETROL_CAPACITY_AND_LEVEL = 0x9D3825FF88C2ACF0ull;
constexpr uint64_t SET_PETROL_LEVEL_FRACTION = 0x27AF2B2CB362AC7Bull;

using Key = std::tuple<Hash, int, int>;  // model, two colours

HMODULE g_module;
std::string g_dir;
Keep g_keep;
std::map<Key, Condition> g_saved;

void say(const char* format, ...) {
    FILE* f = nullptr;
    if (fopen_s(&f, (g_dir + "vehicle-care.log").c_str(), "a") != 0 || !f) return;
    va_list args;
    va_start(args, format);
    std::vfprintf(f, format, args);
    va_end(args);
    std::fputc('\n', f);
    std::fclose(f);
}

void load() {
    FILE* f = nullptr;
    if (fopen_s(&f, (g_dir + "vehicle-care.txt").c_str(), "r") != 0 || !f) return;
    unsigned model;
    int a, b, destroyed;
    Condition c;
    while (fscanf_s(f, "%u %d %d %f %f %f %f %d", &model, &a, &b, &c.engine, &c.body, &c.tank, &c.fuel, &destroyed) == 8) {
        c.destroyed = destroyed != 0;
        g_saved[{model, a, b}] = c;
    }
    std::fclose(f);
}

void save() {
    // Written beside and moved over, so a game closed meanwhile leaves the old file whole.
    const std::string path = g_dir + "vehicle-care.txt", next = path + ".new";
    FILE* f = nullptr;
    if (fopen_s(&f, next.c_str(), "w") != 0 || !f) return;
    for (const auto& [key, c] : g_saved) {
        std::fprintf(f, "%u %d %d %.1f %.1f %.1f %.3f %d\n", std::get<0>(key), std::get<1>(key), std::get<2>(key), c.engine, c.body,
                     c.tank, c.fuel, c.destroyed ? 1 : 0);
    }
    std::fclose(f);
    MoveFileExA(next.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

bool setting(const char* name) {
    return GetPrivateProfileIntA("vehicle-care", name, 1, (g_dir + "vehicle-care.ini").c_str()) != 0;
}

bool differs(const Condition& a, const Condition& b) {
    return std::fabs(a.engine - b.engine) > 1 || std::fabs(a.body - b.body) > 1 || std::fabs(a.tank - b.tank) > 1 ||
           std::fabs(a.fuel - b.fuel) > 0.2f || a.destroyed != b.destroyed;
}

void script() {
    g_keep = {setting("keep_damage"), setting("keep_fuel")};
    load();
    say("vehicle-care: %zu cars remembered; keep damage %d, keep fuel %d", g_saved.size(), g_keep.damage, g_keep.fuel);

    Vehicle last{};
    Vector3 last_at{};
    Condition on_disk_guard{};
    ULONGLONG holding_until = 0, save_at = 0;
    int cash = 0;
    bool dirty = false;

    for (;;) {
        WAIT(250);
        const ULONGLONG now = GetTickCount64();
        if (dirty && now >= save_at) {
            save();
            dirty = false;
            save_at = now + 2000;
        }

        // A loading screen can leave the same reference on a car made anew.
        if (DLC::GET_IS_LOADING_SCREEN_ACTIVE()) {
            last = {};
            continue;
        }

        const Ped ped = PLAYER::PLAYER_PED_ID();
        if (!ped.valid()) continue;
        // Money, written down as it changes: what a delivery costs is not known yet.
        const int money = static_cast<int>(PED::GET_PED_MONEY(ped));
        if (money != cash) {
            say("cash %d -> %d", cash, money);
            cash = money;
        }

        const bool inside = PED::IS_PED_IN_ANY_VEHICLE(ped, FALSE, FALSE, FALSE) != 0;
        const Vehicle car = inside ? PED::GET_VEHICLE_PED_IS_USING(ped, FALSE) : PLAYER::GET_PLAYERS_LAST_VEHICLE();
        if (!car.valid() || !ENTITY::DOES_ENTITY_EXIST(car)) {
            last = {};
            continue;
        }

        float capacity = 0, level = 0;
        vh::invoke<void>(GET_PETROL_CAPACITY_AND_LEVEL, car, &capacity, &level);
        Condition seen;
        seen.engine = VEHICLE::GET_VEHICLE_ENGINE_HEALTH(car);
        seen.body = VEHICLE::GET_VEHICLE_BODY_HEALTH(car);
        seen.tank = VEHICLE::GET_VEHICLE_PETROL_TANK_HEALTH(car);
        seen.fuel = level;
        // Nothing read: a car still loading. Bikes and boats without a tank report no capacity.
        if (capacity <= 0 || !std::isfinite(level)) continue;
        seen.destroyed = seen.engine <= 0 || !VEHICLE::IS_VEHICLE_DRIVEABLE(car, FALSE, FALSE);

        Any first = 0, second = 0;
        VEHICLE::GET_VEHICLE_COLOURS(car, reinterpret_cast<Any>(&first), reinterpret_cast<Any>(&second));
        const Key key{ENTITY::GET_ENTITY_MODEL(car), static_cast<int>(first), static_cast<int>(second)};

        const Vector3 at = ENTITY::GET_ENTITY_COORDS(car, TRUE);
        const float moved = std::sqrt((at.x - last_at.x) * (at.x - last_at.x) + (at.y - last_at.y) * (at.y - last_at.y));
        const bool back = came_back(car == last, moved);
        last = car;
        last_at = at;

        const auto found = g_saved.find(key);
        if (back && found != g_saved.end()) {
            on_disk_guard = found->second;
            // Held for a few seconds: a delivery may repair the car after it has appeared.
            holding_until = now + 5000;
            say("car %u (%d, %d) is back: had engine %.0f body %.0f tank %.0f fuel %.1f; comes as engine %.0f body %.0f tank %.0f fuel %.1f",
                std::get<0>(key), std::get<1>(key), std::get<2>(key), on_disk_guard.engine, on_disk_guard.body, on_disk_guard.tank,
                on_disk_guard.fuel, seen.engine, seen.body, seen.tank, seen.fuel);
        } else if (back) {
            holding_until = 0;
        }

        if (now < holding_until) {
            const Condition want = restore(seen, on_disk_guard, g_keep);
            if (differs(want, seen)) {
                if (want.engine != seen.engine) VEHICLE::SET_VEHICLE_ENGINE_HEALTH(car, want.engine);
                if (want.body != seen.body) VEHICLE::SET_VEHICLE_BODY_HEALTH(car, want.body);
                if (want.tank != seen.tank) VEHICLE::SET_VEHICLE_PETROL_TANK_HEALTH(car, want.tank);
                if (want.fuel != seen.fuel) vh::invoke<void>(SET_PETROL_LEVEL_FRACTION, car, want.fuel / capacity);
                say("given back: engine %.0f body %.0f tank %.0f fuel %.1f", want.engine, want.body, want.tank, want.fuel);
            }
            seen = want;
        }

        Condition& kept = g_saved[key];
        if (differs(kept, seen)) {
            kept = seen;
            dirty = true;
        }
    }
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        char path[MAX_PATH] = {};
        GetModuleFileNameA(module, path, MAX_PATH);
        g_dir = path;
        g_dir.erase(g_dir.find_last_of("\\/") + 1);
        scriptRegister(module, script);
    } else if (reason == DLL_PROCESS_DETACH) {
        scriptUnregister(module);
    }
    return TRUE;
}
