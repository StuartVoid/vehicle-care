// Vehicle care (ViceHook plugin): a car keeps its damage and its fuel between deliveries and saves.
//
// It watches the car the player is in, or was last in, keeps a history of its condition over the game's clock in
// mods\vehicle-care.txt, and gives no more than that back when the car returns as a new one. A car brought with an empty tank gets a tenth of it, for a fee.
// The rules are in care.h, the cash in money.h. Settings are in mods\vehicle-care.ini; what it did is in mods\vehicle-care.log.
#include <windows.h>

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>

#include "apphook.h"
#include "care.h"
#include "main.h"
#include "money.h"
#include "natives.h"
#include "probe.h"

namespace {

// Not in the native list by these names; the ids called by worldsmith by worldsmithh (GPL-3.0-or-later).
constexpr uint64_t GET_PETROL_CAPACITY_AND_LEVEL = 0x9D3825FF88C2ACF0ull;
constexpr uint64_t SET_PETROL_LEVEL_FRACTION = 0x27AF2B2CB362AC7Bull;
// Model keys are 64-bit in this game, and the SDK's GET_ENTITY_MODEL keeps only the lower half.
constexpr uint64_t GET_ENTITY_MODEL_KEY = 0x6DEF2C9A2589560Cull;
// The parts fitted to a car, as a mod shop handles them: what is in a slot, take it off, put one on.
constexpr uint64_t GET_VEHICLE_PART_IN_SLOT = 0x5F92584040AFFA8Bull;
constexpr uint64_t REMOVE_VEHICLE_PART = 0xBAF45734DD937C4Eull;
constexpr uint64_t ADD_VEHICLE_PART = 0xF8D9720AB9633C40ull;
constexpr int kHoodSlot = 1704829083;
constexpr int kWithHoodSlot = -1392199551;
// How long the hood stays off: long enough for the game to notice. 1000 worked in game, 0 did not.
constexpr int kHoodOffMs = 100;
constexpr int kOwnCar = 97028177;  // a tag the delivery app reads on the player's own cars

std::string g_dir;
Keep g_keep;
int g_refuel_price = 20;  // for the tenth of a tank a car brought empty gets; 0: free
bool g_record = false;  // the dent and registered-vehicle recordings (probe.h)
std::map<uint64_t, std::vector<Entry>> g_saved;  // by model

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
    unsigned long long model;
    int destroyed;
    Entry e;
    while (fscanf_s(f, "%llu %lld %f %f %f %f %d %u %u %u %llu %llu", &model, &e.when, &e.c.engine, &e.c.body, &e.c.tank,
                    &e.c.fuel, &destroyed, &e.c.windows, &e.c.tyres, &e.c.doors, &e.ref_a, &e.ref_b) == 12) {
        e.c.destroyed = destroyed != 0;
        g_saved[model].push_back(e);
    }
    std::fclose(f);
}

void save() {
    // Written beside and moved over, so a game closed meanwhile leaves the old file whole.
    const std::string path = g_dir + "vehicle-care.txt", next = path + ".new";
    FILE* f = nullptr;
    if (fopen_s(&f, next.c_str(), "w") != 0 || !f) return;
    for (const auto& [model, history] : g_saved) {
        for (const Entry& e : history) {
            std::fprintf(f, "%llu %lld %.4f %.4f %.4f %.3f %d %u %u %u %llu %llu\n", model, e.when, e.c.engine, e.c.body, e.c.tank, e.c.fuel, e.c.destroyed ? 1 : 0,
                         e.c.windows, e.c.tyres, e.c.doors, e.ref_a, e.ref_b);
        }
    }
    std::fclose(f);
    MoveFileExA(next.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

int setting(const char* name, int otherwise) {
    char value[16] = {};
    GetPrivateProfileStringA("vehicle-care", name, "", value, sizeof value, (g_dir + "vehicle-care.ini").c_str());
    return value[0] ? std::atoi(value) : otherwise;
}

Condition look_at(Vehicle car, float level) {
    Condition c;
    c.engine = VEHICLE::GET_VEHICLE_ENGINE_HEALTH(car);
    apphook::ours = true;  // the real value, not what the app is told
    c.body = VEHICLE::GET_VEHICLE_BODY_HEALTH(car);
    apphook::ours = false;
    c.tank = VEHICLE::GET_VEHICLE_PETROL_TANK_HEALTH(car);
    c.fuel = level;
    c.destroyed = c.engine <= 0 || !VEHICLE::IS_VEHICLE_DRIVEABLE(car, FALSE, FALSE);
    for (int i = 0; i < 8; ++i) {
        if (!VEHICLE::IS_VEHICLE_WINDOW_INTACT(car, i)) c.windows |= 1u << i;
        if (VEHICLE::IS_VEHICLE_TYRE_BURST(car, i, FALSE)) c.tyres |= 1u << i;
        if (i < 6 && VEHICLE::_IS_VEHICLE_DOOR_BROKEN(car, i)) c.doors |= 1u << i;
    }
    return c;
}

// `arrived` is the car as it came back: only what was better then than wanted is touched. `damage` holds what was last
// handed to the engine, body and tank setters.
void give(Vehicle car, const Condition& want, const Condition& seen, const Condition& arrived, Trial (&damage)[3], float capacity) {
    const auto health = [&](float wanted, float now, float came, Trial& trial, auto set) {
        if (wanted >= came || std::fabs(wanted - now) <= 0.01f) return;
        set(1 - next_damage(trial, wanted, now));
    };
    health(want.engine, seen.engine, arrived.engine, damage[0], [&](float v) { VEHICLE::SET_VEHICLE_ENGINE_HEALTH(car, v); });
    health(want.body, seen.body, arrived.body, damage[1], [&](float v) { VEHICLE::SET_VEHICLE_BODY_HEALTH(car, v); });
    health(want.tank, seen.tank, arrived.tank, damage[2], [&](float v) { VEHICLE::SET_VEHICLE_PETROL_TANK_HEALTH(car, v); });
    if (std::fabs(want.fuel - seen.fuel) > 0.2f) vh::invoke<void>(SET_PETROL_LEVEL_FRACTION, car, want.fuel / capacity);
    // The game lifts the hood of a badly hurt engine only once it is started. ponytail: 0.4 is a guess at where.
    if (want.engine < 0.4f && arrived.engine > want.engine) VEHICLE::SET_VEHICLE_DOOR_OPEN(car, 4, TRUE, TRUE);
    for (int i = 0; i < 8; ++i) {
        const unsigned bit = 1u << i;
        if (want.windows & ~seen.windows & bit) VEHICLE::REMOVE_VEHICLE_WINDOW(car, i);
        if (want.tyres & ~seen.tyres & bit) VEHICLE::SET_VEHICLE_TYRE_BURST(car, i, FALSE, 1000.0f);
        if (want.doors & ~seen.doors & bit) VEHICLE::SET_VEHICLE_DOOR_BROKEN(car, i, TRUE);
    }
}

// The game's repair leaves a hood that came off undrawn. Taking off the hood the car has and, a moment later, putting
// the same one back, as a mod shop does when another one is looked at, draws it. In one go nothing is drawn.
void refit_hood(Vehicle car) {
    const int hood = vh::invoke<int>(GET_VEHICLE_PART_IN_SLOT, car, kHoodSlot);
    if (!hood) return say("repaired: no hood in its slot");
    const int with_it = vh::invoke<int>(GET_VEHICLE_PART_IN_SLOT, car, kWithHoodSlot);  // comes off along with the hood
    vh::invoke<void>(REMOVE_VEHICLE_PART, car, hood);
    WAIT(kHoodOffMs);
    if (!ENTITY::DOES_ENTITY_EXIST(car)) return;
    if (with_it) vh::invoke<void>(ADD_VEHICLE_PART, car, with_it);
    vh::invoke<void>(ADD_VEHICLE_PART, car, hood);
    say("repaired: hood %d fitted again (with %d)", hood, with_it);
}

void script() {
    g_keep = {setting("keep_damage", 1) != 0, setting("keep_fuel", 1) != 0};
    g_refuel_price = setting("refuel_price", 20);
    const bool find_parked = setting("find_parked", 0) != 0;
    g_record = setting("record", 0) != 0 && getGameVersion() == kBuild;
    load();
    say("vehicle-care: %zu cars remembered; keep damage %d, keep fuel %d, refuel price %d",
        g_saved.size(), g_keep.damage, g_keep.fuel, g_refuel_price);
    // Only with the damage kept: otherwise the app's "Repair" is the way to have a car repaired.
    if (g_keep.damage) {
        say("app: %d of 4 damage checks answered as healthy",
            apphook::install(static_cast<const uint8_t*>(getGameBase())));
    }

    Run run;
    long long clock_before = 0;
    ULONGLONG settling_until = 0;  // the clock may be restored a moment after the loading screen
    bool loading = true;

    Vehicle last{};
    Vector3 last_at{};
    Condition held{}, arrived{}, wanted{}, looked{};  // looked: the car as it was a look ago
    Trial damage[3];
    ULONGLONG holding_until = 0, try_at = 0, save_at = 0;
    bool dirty = false;

    ULONGLONG phone_at = 0;
    std::map<uint64_t, Vector3> left;  // where each car was last seen close by, since the load
    std::set<std::pair<uint64_t, uint64_t>> noticed;  // the cars taken up since the load

    const std::vector<probe::Pattern> patterns = probe::read_patterns(g_dir + "vehicle-care-find.txt");
    ULONGLONG search_at = 0, phone_since = 0;
    bool searched = false;
    int phone_searches = 0;
    probe::Shot shot, crash_from;
    float body_before = 0, crash_body = 0;
    ULONGLONG report_at = 0;
    int reports = 0, ticks = 0;

    for (;;) {
        WAIT(100);  // short, so a repaired car is seen at once
        const ULONGLONG now = GetTickCount64();
        if (dirty && now >= save_at) {
            save();
            dirty = false;
            save_at = now + 2000;
        }

        // A loading screen can leave the same reference on a car made anew.
        if (DLC::GET_IS_LOADING_SCREEN_ACTIVE()) {
            loading = true;
            continue;
        }
        const Ped ped = PLAYER::PLAYER_PED_ID();
        if (!ped.valid()) continue;

        const long long clock = CLOCK::VI_GET_CLOCK_EPOCH_SECONDS();
        if (loading || clock < clock_before - kSlack) {
            loading = false;
            ++run.id;
            run.from = clock;
            settling_until = now + 30000;
            if (!searched) search_at = now + 30000;
            last = {};
            holding_until = 0;
            phone_at = 0;
            left.clear();
            noticed.clear();
            say("play starts at game time %lld", clock);
        } else if (now < settling_until) {
            run.from = clock;
        }
        clock_before = clock;

        // ---- The phone.
        if (PED::IS_PED_RUNNING_MOBILE_PHONE_TASK(ped, FALSE) || PED::IS_PED_RUNNING_MOBILE_PHONE_TASK(ped, TRUE)) {
            phone_at = now;
            if (!phone_since) phone_since = now;
        } else {
            phone_since = 0;
        }
        apphook::phone = phone_at != 0 && now - phone_at < 3000;
        const bool inside = PED::IS_PED_IN_ANY_VEHICLE(ped, FALSE, FALSE, FALSE) != 0;

        // ---- Find where the game keeps the registered cars: once in play, and with the delivery app (any phone use) out.
        const bool on_list = phone_since && now - phone_since >= 8000 && phone_searches < 2;
        if (g_record && !patterns.empty() && ((search_at && now >= search_at) || on_list)) {
            if (on_list) {
                ++phone_searches;
                phone_since = now;
            } else {
                search_at = 0;
                searched = true;
            }
            say("searching memory for %zu patterns (%s)", patterns.size(), on_list ? "phone out" : "in play");
            probe::search(g_dir + "vehicle-care-probe.txt", patterns);
        }

        Vehicle car = inside ? PED::GET_VEHICLE_PED_IS_USING(ped, FALSE) : PLAYER::GET_PLAYERS_LAST_VEHICLE();
        // A car the app brought, or one standing there after a load, is not the last vehicle until it is entered: look
        // for a remembered car not yet noticed. The tag is one the app reads on the player's own cars. Without it only
        // a car close by just after a load is taken.
        // ponytail: the nearest car of each model only, so a stranger's standing nearer hides yours until you are closer.
        if (!inside) {
            const bool no_car = !car.valid() || !ENTITY::DOES_ENTITY_EXIST(car);
            if (now < holding_until && last.valid() && ENTITY::DOES_ENTITY_EXIST(last)) {
                car = last;
            } else if (find_parked && !INTERIOR::GET_INTERIOR_FROM_ENTITY(ped)) {
                // Off unless asked for: GET_CLOSEST_VEHICLE has faulted with a game lock held, and the game then stops
                // itself half a minute later. Off, a delivered car gets its damage back when it is got into.
                const Vector3 me_now = ENTITY::GET_ENTITY_COORDS(ped, TRUE);
                for (const auto& entry : g_saved) {
                    const Vehicle found = vh::invoke<Vehicle>(0xC9BAE7E4AD0BA2FCull, me_now, 200.0f, entry.first, 70);  // GET_CLOSEST_VEHICLE
                    if (!found.valid()) continue;
                    if (noticed.count({found.a, found.b})) {
                        if (no_car) car = found;
                        continue;
                    }
                    const Vector3 there = ENTITY::GET_ENTITY_COORDS(found, TRUE);
                    const float away = std::hypot(there.x - me_now.x, there.y - me_now.y);
                    const bool tagged = DECORATOR::DECOR_EXIST_ON(found, kOwnCar) != 0;
                    if (tagged || (no_car && now < settling_until + 30000 && away < 20.0f)) {
                        say("found a car: model %llx, %.0f m away, tagged %d", entry.first, away, tagged);
                        car = found;
                        break;
                    }
                }
            }
        }
        if (!car.valid() || !ENTITY::DOES_ENTITY_EXIST(car)) {
            last = {};
            continue;
        }

        float capacity = 0, level = 0;
        vh::invoke<void>(GET_PETROL_CAPACITY_AND_LEVEL, car, &capacity, &level);
        // Nothing read: a car still loading. Bikes and boats without a tank report no capacity.
        if (capacity <= 0 || !std::isfinite(level)) continue;
        Condition seen = look_at(car, level);

        const uint64_t key = vh::invoke<uint64_t>(GET_ENTITY_MODEL_KEY, car);
        // What was kept under the lower half of the key is moved to the whole one.
        if (const auto old = g_saved.find(key & 0xFFFFFFFF); key >> 32 && old != g_saved.end()) {
            g_saved[key] = std::move(old->second);
            g_saved.erase(old);
            dirty = true;
        }

        const Vector3 at = ENTITY::GET_ENTITY_COORDS(car, TRUE);
        const float moved = std::hypot(at.x - last_at.x, at.y - last_at.y);
        const bool same = car == last;

        // ---- What a crash changes in the game's records of this car.
        if (g_record && reports < 12) {
            if (!same) {
                shot.clear();
                report_at = 0;
            } else if (!report_at && !shot.empty() && seen.body < body_before - 0.01f) {
                crash_from = shot;
                crash_body = body_before;
                report_at = now + 2000;
            }
            if (report_at && now >= report_at) {
                probe::report(g_dir + "vehicle-care-probe.txt", crash_from, probe::take_shot(car), crash_body, seen.body);
                say("crash recorded (body %.2f -> %.2f)", crash_body, seen.body);
                report_at = 0;
                ++reports;
            }
            if (!report_at && (!same || ++ticks % 4 == 0)) shot = probe::take_shot(car);
            body_before = seen.body;
        }
        const bool back = came_back(same, moved);
        const bool mended = !back && now >= holding_until && repaired(looked, seen);
        looked = seen;
        if (mended) refit_hood(car);
        last = car;
        last_at = at;

        if (back) {
            noticed.insert({car.a, car.b});
            say("car %llx ref %llx:%llx: engine %.2f body %.2f fuel %.1f of %.0f", key, car.a, car.b, seen.engine, seen.body,
                seen.fuel, capacity);
            holding_until = 0;
            const auto found = g_saved.find(key);
            const Entry* had = nullptr;
            if (found != g_saved.end()) {
                had = recall(found->second, run, clock, car.a, car.b, [&](const Entry& e) {
                    const Vehicle other{e.ref_a, e.ref_b};
                    return e.run == run.id && other != car && ENTITY::DOES_ENTITY_EXIST(other);
                });
                say("car %llx at game time %lld: %s", key, clock,
                    had ? "is back" : "nothing to give back (a twin, or a save from before it was seen)");
            }
            if (had) {
                held = had->c;
                // Held for a few seconds: a delivery may repair the car after it has appeared.
                holding_until = now + 5000;
                arrived = seen;
                wanted = restore(seen, held, g_keep);
                damage[0] = damage[1] = damage[2] = {};
                try_at = 0;
                say("had ref %llx:%llx engine %.2f body %.2f tank %.2f fuel %.1f glass %u tyres %u doors %u; comes as engine "
                    "%.2f body %.2f tank %.2f fuel %.1f glass %u tyres %u doors %u",
                    had->ref_a, had->ref_b, held.engine, held.body, held.tank, held.fuel, held.windows, held.tyres, held.doors,
                    seen.engine, seen.body, seen.tank, seen.fuel, seen.windows, seen.tyres, seen.doors);
            }
        }

        if (now < holding_until) {
            // Half a second apart: a setter takes effect after the frame it is called in.
            if (now >= try_at && differs(wanted, seen)) {
                give(car, wanted, seen, arrived, damage, capacity);
                try_at = now + 500;
                say("giving back: engine %.2f (now %.2f) body %.2f (now %.2f) tank %.2f (now %.2f) fuel %.1f glass %u tyres %u "
                    "doors %u (now %u %u %u)", wanted.engine, seen.engine, wanted.body, seen.body, wanted.tank, seen.tank,
                    wanted.fuel, wanted.windows, wanted.tyres, wanted.doors, seen.windows, seen.tyres, seen.doors);
            }
            seen = wanted;
        }

        // ---- A car brought with an empty tank gets a tenth of it, for a fee.
        const Vector3 me = ENTITY::GET_ENTITY_COORDS(ped, TRUE);
        if (std::hypot(me.x - at.x, me.y - at.y) < 50.0f) {
            const auto was = left.find(key);
            const bool known = was != left.end();
            const float away = known ? std::hypot(at.x - was->second.x, at.y - was->second.y) : 0;
            const bool phone_lately = phone_at != 0 && now - phone_at < 5 * 60 * 1000;
            if (empty_tank(seen.fuel, capacity) && brought(known, away, phone_lately)) {
                seen.fuel = wanted.fuel = capacity * 0.1f;
                vh::invoke<void>(SET_PETROL_LEVEL_FRACTION, car, 0.1f);
                Purse cash = read_purse(ped);
                const bool paid = g_refuel_price > 0 && cash.ok;
                if (paid) {
                    take(cash, g_refuel_price, nullptr);
                }
                say("refuel: brought empty, a tenth put in, %d taken", paid ? g_refuel_price : 0);
                char note[64];
                std::snprintf(note, sizeof note, "Refuel: 10%% for $%d", paid ? g_refuel_price : 0);
                showNotification(note);
            }
            left[key] = at;
        }

        if (remember(g_saved[key], {clock, seen, car.a, car.b}, run)) dirty = true;
    }
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        char path[MAX_PATH] = {};
        GetModuleFileNameA(module, path, MAX_PATH);
        g_dir = path;
        g_dir.erase(g_dir.find_last_of("\\/") + 1);
        scriptRegister(module, script);
    } else if (reason == DLL_PROCESS_DETACH) {
        scriptUnregister(module);
        apphook::remove();
    }
    return TRUE;
}
