// Vehicle care (ViceHook plugin): a car keeps its damage and its fuel between deliveries and saves.
//
// It watches the car the player is in, or was last in, keeps a history of its condition over the game's clock in
// mods\vehicle-care.txt, and gives no more than that back when the car returns as a new one. A payment made from the
// phone is cut down to the price of the trip, and a gas can refuels if the game's own does not. The rules are in
// care.h, the cash in money.h. Settings are in mods\vehicle-care.ini; what it did is in mods\vehicle-care.log.
#include <windows.h>

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>

#include "care.h"
#include "main.h"
#include "money.h"
#include "natives.h"
#include "probe.h"

namespace {

// Not in the native list by these names; the ids called by worldsmith by worldsmithh (GPL-3.0-or-later).
constexpr uint64_t GET_PETROL_CAPACITY_AND_LEVEL = 0x9D3825FF88C2ACF0ull;
constexpr uint64_t SET_PETROL_LEVEL_FRACTION = 0x27AF2B2CB362AC7Bull;
constexpr Hash kGasCan = 0xA2FB1CAE;


std::string g_dir;
Keep g_keep;
int g_price = 100;  // a delivery's trip; below 0 the game's charge stands
bool g_gas_can = true;
bool g_record = false;  // the dent and registered-vehicle recordings (probe.h)
std::map<Hash, std::vector<Entry>> g_saved;  // by model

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
    int destroyed;
    Entry e;
    while (fscanf_s(f, "%u %lld %f %f %f %f %d %u %u %u %llu %llu", &model, &e.when, &e.c.engine, &e.c.body, &e.c.tank,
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
            std::fprintf(f, "%u %lld %.4f %.4f %.4f %.3f %d %u %u %u %llu %llu\n", model, e.when, e.c.engine, e.c.body, e.c.tank, e.c.fuel, e.c.destroyed ? 1 : 0,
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
    c.body = VEHICLE::GET_VEHICLE_BODY_HEALTH(car);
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
void give(Vehicle car, const Condition& want, const Condition& seen, const Condition& arrived, float (&damage)[3], float capacity) {
    const auto health = [&](float wanted, float now, float came, float& given, auto set) {
        if (wanted >= came || std::fabs(wanted - now) <= 0.01f) return;
        given = next_damage(given, wanted, now);
        set(1 - given);
    };
    health(want.engine, seen.engine, arrived.engine, damage[0], [&](float v) { VEHICLE::SET_VEHICLE_ENGINE_HEALTH(car, v); });
    health(want.body, seen.body, arrived.body, damage[1], [&](float v) { VEHICLE::SET_VEHICLE_BODY_HEALTH(car, v); });
    health(want.tank, seen.tank, arrived.tank, damage[2], [&](float v) { VEHICLE::SET_VEHICLE_PETROL_TANK_HEALTH(car, v); });
    if (std::fabs(want.fuel - seen.fuel) > 0.2f) vh::invoke<void>(SET_PETROL_LEVEL_FRACTION, car, want.fuel / capacity);
    for (int i = 0; i < 8; ++i) {
        const unsigned bit = 1u << i;
        if (want.windows & ~seen.windows & bit) VEHICLE::REMOVE_VEHICLE_WINDOW(car, i);
        if (want.tyres & ~seen.tyres & bit) VEHICLE::SET_VEHICLE_TYRE_BURST(car, i, FALSE, 1000.0f);
        if (want.doors & ~seen.doors & bit) VEHICLE::SET_VEHICLE_DOOR_BROKEN(car, i, TRUE);
    }
}

void script() {
    g_keep = {setting("keep_damage", 1) != 0, setting("keep_fuel", 1) != 0};
    g_price = setting("delivery_price", 100);
    g_gas_can = setting("gas_can", 1) != 0;
    g_record = setting("record", 0) != 0 && getGameVersion() == kBuild;
    load();
    say("vehicle-care: %zu cars remembered; keep damage %d, keep fuel %d, delivery price %d, gas can %d", g_saved.size(),
        g_keep.damage, g_keep.fuel, g_price, g_gas_can);

    Run run;
    long long clock_before = 0;
    ULONGLONG settling_until = 0;  // the clock may be restored a moment after the loading screen
    bool loading = true;

    Vehicle last{};
    Vector3 last_at{};
    Condition held{}, arrived{}, wanted{};
    float damage[3] = {};
    ULONGLONG holding_until = 0, try_at = 0, save_at = 0;
    bool dirty = false;

    Purse purse;
    bool purse_warned = false, purse_told = false;
    uint8_t* refunded_to = nullptr;
    ULONGLONG phone_at = 0, refunded_at = 0;
    long long refunded = 0;  // given back for a delivery whose car has not turned up yet

    uint64_t weapon = 0;
    int pouring = 0;
    float level_before = 0;
    bool poured = false, game_pours = false, shoots = false;

    const std::vector<probe::Pattern> patterns = probe::read_patterns(g_dir + "vehicle-care-find.txt");
    ULONGLONG search_at = 0, phone_since = 0;
    bool searched = false;
    int phone_searches = 0;
    probe::Shot shot, crash_from;
    float body_before = 0, crash_body = 0;
    ULONGLONG report_at = 0;
    int reports = 0, ticks = 0;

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
            purse = {};
            phone_at = 0;
            refunded = 0;
            say("play starts at game time %lld", clock);
        } else if (now < settling_until) {
            run.from = clock;
        }
        clock_before = clock;

        // ---- Cash: a payment made from the phone is cut down to the trip.
        if (PED::IS_PED_RUNNING_MOBILE_PHONE_TASK(ped, FALSE) || PED::IS_PED_RUNNING_MOBILE_PHONE_TASK(ped, TRUE)) {
            phone_at = now;
            if (!phone_since) phone_since = now;
        } else {
            phone_since = 0;
        }
        Purse cash = read_purse(ped);
        if (!cash.ok && !purse_warned) {
            purse_warned = true;
            say("cash: cannot be read; delivery prices are left alone");
        }
        if (cash.ok && !purse_told) {
            purse_told = true;
            say("cash: %d stacks hold %lld", cash.n, cash.total);
        }
        if (cash.ok && purse.ok && cash.inventory == purse.inventory && cash.total != purse.total) {
            const bool on_phone = phone_at != 0 && now - phone_at < 15000;
            const long long charged = purse.total - cash.total;
            say("cash %lld -> %lld (%s)", purse.total, cash.total, on_phone ? "phone out" : "no phone");
            const long long back = on_phone ? refund(charged, g_price) : 0;
            if (back > 0) {
                refunded_to = give_back(purse, cash, back);
                cash = read_purse(ped);
                refunded += back;
                refunded_at = now;
                say("delivery: charged %lld, trip %d, gave back %lld; cash now %lld", charged, g_price, back, cash.total);
                char note[96];
                std::snprintf(note, sizeof note, "Delivery: $%d for the trip ($%lld returned)", g_price, back);
                showNotification(note);
            }
        }
        purse = cash;
        if (refunded && now - refunded_at > 15 * 60 * 1000) refunded = 0;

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

        // ---- The weapon in hand, for the gas can.
        uint64_t held_weapon[4] = {};  // room for more than the hash, should the game write it
        WEAPON::GET_CURRENT_PED_WEAPON(ped, reinterpret_cast<Any>(held_weapon), 0, TRUE);
        if (held_weapon[0] != weapon) {
            weapon = held_weapon[0];
            say("weapon in hand %llu", weapon);
        }

        const Vehicle car = inside ? PED::GET_VEHICLE_PED_IS_USING(ped, FALSE) : PLAYER::GET_PLAYERS_LAST_VEHICLE();
        if (!car.valid() || !ENTITY::DOES_ENTITY_EXIST(car)) {
            last = {};
            continue;
        }

        float capacity = 0, level = 0;
        vh::invoke<void>(GET_PETROL_CAPACITY_AND_LEVEL, car, &capacity, &level);
        // Nothing read: a car still loading. Bikes and boats without a tank report no capacity.
        if (capacity <= 0 || !std::isfinite(level)) continue;
        Condition seen = look_at(car, level);

        const Hash key = ENTITY::GET_ENTITY_MODEL(car);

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
        last = car;
        last_at = at;

        if (back) {
            say("car %u ref %llx:%llx: engine %.2f body %.2f fuel %.1f of %.0f", key, car.a, car.b, seen.engine, seen.body,
                seen.fuel, capacity);
            holding_until = 0;
            const auto found = g_saved.find(key);
            const Entry* had = nullptr;
            if (found != g_saved.end()) {
                had = recall(found->second, run, clock, car.a, car.b, [&](const Entry& e) {
                    const Vehicle other{e.ref_a, e.ref_b};
                    return e.run == run.id && other != car && ENTITY::DOES_ENTITY_EXIST(other);
                });
                say("car %u at game time %lld: %s", key, clock,
                    had ? "is back" : "nothing to give back (a twin, or a save from before it was seen)");
            }
            if (had) {
                held = had->c;
                // Held for a few seconds: a delivery may repair the car after it has appeared.
                holding_until = now + 5000;
                arrived = seen;
                wanted = restore(seen, held, g_keep);
                damage[0] = damage[1] = damage[2] = 0;
                try_at = 0;
                say("had ref %llx:%llx engine %.2f body %.2f tank %.2f fuel %.1f glass %u tyres %u doors %u; comes as engine "
                    "%.2f body %.2f tank %.2f fuel %.1f glass %u tyres %u doors %u",
                    had->ref_a, had->ref_b, held.engine, held.body, held.tank, held.fuel, held.windows, held.tyres, held.doors,
                    seen.engine, seen.body, seen.tank, seen.fuel, seen.windows, seen.tyres, seen.doors);
                // A wreck comes back repaired, and that repair is paid for in full.
                if (refunded && held.destroyed && cash.ok) {
                    take(cash, refunded, refunded_to);
                    purse = read_purse(ped);
                    say("delivery: it was destroyed, so the repair is charged: %lld", refunded);
                }
                refunded = 0;
            }
        }

        if (now < holding_until) {
            // Half a second apart: a setter takes effect after the frame it is called in.
            if (now >= try_at && differs(wanted, seen)) {
                give(car, wanted, seen, arrived, damage, capacity);
                try_at = now + 500;
                say("giving back: engine %.2f (now %.2f) body %.2f (now %.2f) tank %.2f (now %.2f) fuel %.1f glass %u tyres %u "
                    "doors %u", wanted.engine, seen.engine, wanted.body, seen.body, wanted.tank, seen.tank, wanted.fuel,
                    wanted.windows, wanted.tyres, wanted.doors);
            }
            seen = wanted;
        }

        // ---- The gas can: only fills what the game's own has not filled.
        VhPad pad{};
        const bool trigger = (getPadState(&pad) && pad.rightTrigger > 128) || (GetAsyncKeyState(VK_LBUTTON) & 0x8000);
        const Vector3 me = ENTITY::GET_ENTITY_COORDS(ped, TRUE);
        const bool at_the_car = !inside && std::hypot(me.x - at.x, me.y - at.y) < 4.0f &&
                                facing(ENTITY::GET_ENTITY_HEADING(ped), at.x - me.x, at.y - me.y);
        const bool can_out = g_gas_can && static_cast<Hash>(weapon) == kGasCan && trigger && at_the_car;
        // The pouring is the game's own animation. Once it is known to show as shooting, fill only while it plays.
        const bool shooting = can_out && PED::IS_PED_SHOOTING(ped) != 0;
        if (shooting && !shoots) say("gas can: pouring shows as shooting");
        shoots = shoots || shooting;
        const bool pour = can_out && (shooting || !shoots);
        if (pouring && same && !poured && !game_pours && seen.fuel > level_before + 0.2f) {
            game_pours = true;
            say("gas can: the game fills the tank itself");
        }
        pouring = pour ? pouring + 1 : 0;
        poured = false;
        // Two seconds of grace for the game to fill first. ponytail: the can does not run down.
        if (pouring > 8 && !game_pours && seen.fuel < capacity) {
            seen.fuel = std::min(capacity, seen.fuel + capacity * 0.02f);
            vh::invoke<void>(SET_PETROL_LEVEL_FRACTION, car, seen.fuel / capacity);
            holding_until = 0;
            poured = true;
        }
        level_before = seen.fuel;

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
    }
    return TRUE;
}
