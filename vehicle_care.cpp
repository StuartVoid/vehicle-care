// Vehicle care (ViceHook plugin): a car keeps its damage and its fuel between deliveries and saves.
//
// It watches the car the player is in, or was last in, keeps a history of its condition over the game's clock in
// mods\vehicle-care.txt, and gives no more than that back when the car returns as a new one. A car brought with an empty tank gets a tenth of it, for a fee.
// The rules are in care.h, the cash in money.h. Settings are in mods\vehicle-care.ini; what it did is in mods\vehicle-care.log.
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <set>
#include <string>

#include "apphook.h"
#include "care.h"
#include "dents.h"
#include "shape.h"
#include "hold.h"
#include "main.h"
#include "money.h"
#include "natives.h"
#include "price.h"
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

// Logs a stretch of work that took long (the game stutters when a script holds a frame): `what`, in milliseconds.
struct Slow {
    const char* what;
    LARGE_INTEGER from;
    explicit Slow(const char* w) : what(w) { QueryPerformanceCounter(&from); }
    ~Slow() {
        static int logged = 0;
        LARGE_INTEGER to, hz;
        QueryPerformanceCounter(&to);
        QueryPerformanceFrequency(&hz);
        const double ms = 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) / static_cast<double>(hz.QuadPart);
        if (ms > 15.0 && logged < 300) {
            ++logged;
            say("slow: %s took %.0f ms", what, ms);
        }
    }
};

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

// The shapes, beside the conditions: each different shape once, then one record per entry that has one, found again by
// model, time and car. "VCS2", u32 shapes {u32 size, bytes}, then {u64 model, i64 when, u64 ref_a, u64 ref_b, u32 shape}.
constexpr uint32_t kShapeFile = 0x32534356;

void load_dents() {
    FILE* f = nullptr;
    if (fopen_s(&f, (g_dir + "vehicle-care-shape.bin").c_str(), "rb") != 0 || !f) return;
    uint32_t magic = 0, count = 0;
    std::vector<std::shared_ptr<const dents::Dent>> shapes;
    if (std::fread(&magic, 4, 1, f) == 1 && magic == kShapeFile && std::fread(&count, 4, 1, f) == 1 && count < 1000) {
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t size = 0;
            if (std::fread(&size, 4, 1, f) != 1 || !size || size > 0x200000) break;
            auto shape = std::make_shared<dents::Dent>(size);
            if (std::fread(shape->data(), 1, size, f) != size) break;
            shapes.push_back(std::move(shape));
        }
        uint64_t model, a, b;
        long long when;
        uint32_t id;
        while (shapes.size() == count && std::fread(&model, 8, 1, f) == 1 && std::fread(&when, 8, 1, f) == 1 &&
               std::fread(&a, 8, 1, f) == 1 && std::fread(&b, 8, 1, f) == 1 && std::fread(&id, 4, 1, f) == 1 && id < count) {
            const auto found = g_saved.find(model);
            if (found == g_saved.end()) continue;
            for (Entry& e : found->second) {
                if (e.when == when && e.ref_a == a && e.ref_b == b) e.dent = shapes[id];
            }
        }
    }
    std::fclose(f);
}

void save_dents() {
    const std::string path = g_dir + "vehicle-care-shape.bin", next = path + ".new";
    std::vector<const dents::Dent*> shapes;  // each different one, as the entries share them
    for (const auto& [model, history] : g_saved) {
        for (const Entry& e : history) {
            if (e.dent && std::find(shapes.begin(), shapes.end(), e.dent.get()) == shapes.end()) shapes.push_back(e.dent.get());
        }
    }
    // Written only when what it holds changed: it is big, and the history is saved every few seconds.
    static std::string written;
    std::string now;
    for (const auto& [model, history] : g_saved) {
        for (const Entry& e : history) {
            if (!e.dent) continue;
            const uint64_t key[5] = {model, static_cast<uint64_t>(e.when), e.ref_a, e.ref_b, reinterpret_cast<uint64_t>(e.dent.get())};
            now.append(reinterpret_cast<const char*>(key), sizeof key);
        }
    }
    if (now == written) return;
    FILE* f = nullptr;
    if (fopen_s(&f, next.c_str(), "wb") != 0 || !f) return;
    written = std::move(now);
    const uint32_t count = static_cast<uint32_t>(shapes.size());
    std::fwrite(&kShapeFile, 4, 1, f);
    std::fwrite(&count, 4, 1, f);
    for (const dents::Dent* shape : shapes) {
        const uint32_t size = static_cast<uint32_t>(shape->size());
        std::fwrite(&size, 4, 1, f);
        std::fwrite(shape->data(), 1, size, f);
    }
    for (const auto& [model, history] : g_saved) {
        for (const Entry& e : history) {
            if (!e.dent) continue;
            const uint32_t id = static_cast<uint32_t>(std::find(shapes.begin(), shapes.end(), e.dent.get()) - shapes.begin());
            std::fwrite(&model, 8, 1, f);
            std::fwrite(&e.when, 8, 1, f);
            std::fwrite(&e.ref_a, 8, 1, f);
            std::fwrite(&e.ref_b, 8, 1, f);
            std::fwrite(&id, 4, 1, f);
        }
    }
    std::fclose(f);
    MoveFileExA(next.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

void save() {
    Slow slow("save");
    save_dents();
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
    // The hood comes back ajar and swings shut: shut it at once, and keep it shut for a few frames, so a repaired car
    // shows it closed and not slightly raised.
    for (int frame = 0; frame < 20 && ENTITY::DOES_ENTITY_EXIST(car); ++frame) {
        VEHICLE::SET_VEHICLE_DOOR_SHUT(car, 4, TRUE);
        WAIT(0);
    }
    say("repaired: hood %d fitted again (with %d), shut", hood, with_it);
}

// The mod's own delete of a car: the hold lets it through.
void remove_car(Vehicle car) {
    hold::bypass = true;
    ENTITY::SET_ENTITY_AS_MISSION_ENTITY(car, TRUE, TRUE);  // only the script that owns a car can delete it
    vh::invoke<void>(0x73B58F071DF56F62ull, &car);          // DELETE_VEHICLE
    if (ENTITY::DOES_ENTITY_EXIST(car)) vh::invoke<void>(0x42E65B68B32C7387ull, &car);  // DELETE_ENTITY
    hold::bypass = false;
}

void script() {
    g_keep = {setting("keep_damage", 1) != 0, setting("keep_fuel", 1) != 0};
    g_refuel_price = setting("refuel_price", 20);
    g_record = setting("record", 0) != 0 && getGameVersion() == kBuild;
    load();
    load_dents();
    say("vehicle-care: %zu cars remembered; keep damage %d, keep fuel %d, refuel price %d",
        g_saved.size(), g_keep.damage, g_keep.fuel, g_refuel_price);
    say("own cars: %d of 3 tag calls watched", apphook::watch_tags(static_cast<const uint8_t*>(getGameBase())));
    // Only with the damage kept: otherwise the app's "Repair" is the way to have a car repaired.
    if (g_keep.damage) {
        apphook::note = [](const char* line) { say("%s", line); };
        say("app: %d of %d damage readings watched for wrecks",
            apphook::install(static_cast<const uint8_t*>(getGameBase())), apphook::kChecks);
    }

    // Off until the car being made can be told apart: the number matched is not the car's own, and another car asked
    // for was answered with the old one.
    hold::enabled = setting("hold_old_car", 0) != 0;
    // A car the game made anew gets its engine, tyres, windows, doors and fuel back. Its dents only with
    // restore_dents: written into a new car they do not come out reliably.
    const bool restore_damage = setting("restore_damage", 1) != 0;
    const bool restore_dents = setting("restore_dents", 0) != 0;
    hold::note = [](const char* line) { say("%s", line); };
    say("hold: hooks %s, old car %s", hold::install(static_cast<const uint8_t*>(getGameBase())) ? "placed" : "NOT placed",
        hold::enabled ? "held" : "off");
    if (getGameVersion() == kBuild && hold::enabled) {
        say("hold: repair hook %s", hold::install_fix(static_cast<uint8_t*>(getGameBase())) ? "placed" : "NOT placed");
        say("hold: %d of 6 mending calls watched", hold::install_mends(static_cast<const uint8_t*>(getGameBase())));
        say("hold: result hook %s", hold::install_write(static_cast<uint8_t*>(getGameBase())) ? "placed" : "NOT placed");
    }

    // The app repairs only wrecks here, so its card is made to ask nothing for repairs but theirs.
    const bool free_repairs = getGameVersion() == kBuild && g_keep.damage && restore_damage;
    price::note = [](int turned, unsigned long took) {
        // Later searches find nothing new, as they should: said once when there is nothing from the start.
        static bool told = false;
        if (turned || !told) say("price: card script changed in %d copies, only wrecks pay repairs (searched %lu ms)", turned, took);
        told = true;
    };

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
    // The dent: what the car shows now (for the history), what is to be given back, and the pace of looking.
    shape::ShapePtr dent_seen, dent_to_give;
    ULONGLONG dent_until = 0, dent_at = 0, dent_read_at = 0, dent_early_at = 0;
    const bool dents_on = getGameVersion() == kBuild && g_keep.damage;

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
    Vehicle doomed{};  // the new car that is to go; asked again until it is gone
    ULONGLONG doomed_until = 0;
    std::set<std::pair<uint64_t, uint64_t>> hidden;  // stored cars (hold.h) put out of sight
    std::map<std::pair<uint64_t, uint64_t>, Hash> owners;  // the script each followed car was last seen to belong to

    for (;;) {
        bool swapping;
        {
            std::lock_guard<std::mutex> guard(hold::lock);
            swapping = !hold::arrivals.empty() || GetTickCount64() - hold::asked_at < 3000;
        }
        apphook::ours = false;
        WAIT(swapping ? 0 : 100);  // short, so a repaired car is seen at once; every frame while a car is being swapped
        apphook::ours = true;  // the mod reads the real values, not what the app is told
        Slow whole("one pass");
        const ULONGLONG now = GetTickCount64();
        if (doomed.valid()) {
            if (!ENTITY::DOES_ENTITY_EXIST(doomed)) {
                say("hold: the new car is gone");
                doomed = {};
            } else if (now < doomed_until) {
                remove_car(doomed);
            } else {
                say("hold: the new car would not go");
                doomed = {};
            }
        }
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
            if (free_repairs) price::search();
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

        // Cars the scripts think deleted are kept out of sight until they are asked for again (hold.h).
        {
            std::vector<hold::Car> known;
            {
                std::lock_guard<std::mutex> guard(hold::lock);
                known = hold::cars;
            }
            // A car not looked at yet: its model, and an earlier one of the same model has had its day.
            for (hold::Car& car : known) {
                if (car.model || !ENTITY::DOES_ENTITY_EXIST(car.ref)) continue;
                const uint64_t model = vh::invoke<uint64_t>(GET_ENTITY_MODEL_KEY, car.ref);
                std::vector<Entity> old;
                {
                    std::lock_guard<std::mutex> guard(hold::lock);
                    for (auto it = hold::cars.begin(); it != hold::cars.end();) {
                        if (it->ref == car.ref) it->model = model;
                        if (it->ref != car.ref && it->model == model) {
                            if (it->stored) old.push_back(it->ref);
                            it = hold::cars.erase(it);
                        } else {
                            ++it;
                        }
                    }
                }
                car.model = model;  // for the lines below
                for (const Entity& ref : old) remove_car(ref);
                say("hold: car %llx:%llx is model %llx", car.ref.a, car.ref.b, model);
            }
            for (const hold::Car& car : known) {
                const bool there = ENTITY::DOES_ENTITY_EXIST(car.ref) != 0;
                if (there) {
                    // Logged when it changes, to tell whose a car was if it vanishes.
                    const Hash owner = ENTITY::GET_ENTITY_SCRIPT(car.ref);
                    Hash& was = owners[{car.ref.a, car.ref.b}];
                    if (owner != was) say("hold: car %llx is the script %x's", car.ref.b, static_cast<unsigned>(owner));
                    was = owner;
                    // The game's repair job knows a car by its skeleton.
                    if (dents_on) {
                        const uint64_t skeleton = dents::skeleton_of(car.ref);
                        std::lock_guard<std::mutex> guard(hold::lock);
                        for (hold::Car& kept : hold::cars) {
                            if (kept.ref == car.ref) kept.skeleton = skeleton;
                        }
                    }
                    // A car a garage only shows is never put away, and left to the garage's script it goes with it when a
                    // mission starts. Not the one sat in: that one the game looks after.
                    if (!car.stored && car.ref != hold::sat && !ENTITY::DOES_ENTITY_BELONG_TO_THIS_SCRIPT(car.ref)) {
                        ENTITY::SET_ENTITY_AS_MISSION_ENTITY(car.ref, TRUE, TRUE);
                    }
                }
                const bool wreck = there && car.ref != hold::sat && look_at(car.ref, 0).destroyed;
                if (!car.stored && there && !wreck) continue;
                if (!there || wreck) {
                    // A wreck is not handed back: the game's new, repaired car is what comes then.
                    say("hold: %s car of model %llx, %llx, is %s", car.stored ? "stored" : "followed", car.model, car.ref.b,
                        there ? "a wreck: let go" : "gone");
                    {
                        std::lock_guard<std::mutex> guard(hold::lock);
                        for (auto it = hold::cars.begin(); it != hold::cars.end(); ++it) {
                            if (it->ref == car.ref) {
                                hold::cars.erase(it);
                                break;
                            }
                        }
                    }
                    // A stored one is out of sight and goes; one left standing stays, the game's to clear away.
                    if (there && car.stored) {
                        remove_car(car.ref);
                    } else if (there) {
                        Vehicle left_behind = car.ref;
                        hold::bypass = true;
                        vh::invoke<void>(0xE9D4698BB68E2D07ull, &left_behind);  // SET_ENTITY_AS_NO_LONGER_NEEDED
                        hold::bypass = false;
                    }
                } else if (hidden.insert({car.ref.a, car.ref.b}).second) {
                    // Made the mod's own: left to the script that made it, the game takes it away when that script ends.
                    ENTITY::SET_ENTITY_AS_MISSION_ENTITY(car.ref, TRUE, TRUE);
                    ENTITY::FREEZE_ENTITY_POSITION(car.ref, TRUE);
                    ENTITY::SET_ENTITY_VISIBLE(car.ref, FALSE);
                    ENTITY::SET_ENTITY_COLLISION(car.ref, FALSE, FALSE, FALSE);
                    say("hold: car of model %llx put away", car.model);
                }
            }
        }
        // A script was handed a stored car in place of a new one (hold.h): it is moved there, and the new one goes.
        {
            std::vector<hold::Arrival> swaps;
            {
                std::lock_guard<std::mutex> guard(hold::lock);
                swaps.swap(hold::arrivals);
            }
            for (const hold::Arrival& a : swaps) {
                const Entity old = a.old;
                if (!ENTITY::DOES_ENTITY_EXIST(a.made) || !ENTITY::DOES_ENTITY_EXIST(old)) {
                    say("hold: a car is gone before the swap");
                    continue;
                }
                const Vector3 where = ENTITY::GET_ENTITY_COORDS(a.made, TRUE);
                const Vector3 turned = ENTITY::GET_ENTITY_ROTATION(a.made, 2);
                remove_car(a.made);  // first, so the two are never inside each other
                doomed = a.made;
                doomed_until = now + 10000;
                ENTITY::SET_ENTITY_COORDS_NO_OFFSET(old, where, FALSE, FALSE, TRUE, 0.0f);
                ENTITY::SET_ENTITY_ROTATION(old, turned, 2, TRUE);
                ENTITY::SET_ENTITY_VELOCITY(old, Vector3{});
                ENTITY::SET_ENTITY_COLLISION(old, TRUE, TRUE, FALSE);
                ENTITY::SET_ENTITY_VISIBLE(old, TRUE);
                ENTITY::FREEZE_ENTITY_POSITION(old, FALSE);
                hidden.erase({old.a, old.b});
                say("hold: the stored car brought back");
            }
        }

        // ---- The phone.
        if (PED::IS_PED_RUNNING_MOBILE_PHONE_TASK(ped, FALSE) || PED::IS_PED_RUNNING_MOBILE_PHONE_TASK(ped, TRUE)) {
            phone_at = now;
            if (!phone_since) {
                phone_since = now;
                if (free_repairs) price::search();  // the card's script may have been loaded anew
            }
        } else {
            phone_since = 0;
        }
        apphook::phone = phone_at != 0 && now - phone_at < 3000;
        const bool inside = PED::IS_PED_IN_ANY_VEHICLE(ped, FALSE, FALSE, FALSE) != 0;
        {
            const Entity in = inside ? PED::GET_VEHICLE_PED_IS_USING(ped, FALSE) : Entity{};
            std::lock_guard<std::mutex> guard(hold::lock);
            hold::sat = in;
        }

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
        // through the cars the game has tagged as the player's for one of a remembered model not yet noticed.
        // (GET_CLOSEST_VEHICLE did this before, and faulted with a game lock held.)
        if (!inside) {
            const bool no_car = !car.valid() || !ENTITY::DOES_ENTITY_EXIST(car);
            if (now < holding_until && last.valid() && ENTITY::DOES_ENTITY_EXIST(last)) {
                car = last;
            } else {
                const Vector3 me_now = ENTITY::GET_ENTITY_COORDS(ped, TRUE);
                for (int i = 0; i < OwnCars::kMost; ++i) {
                    const Vehicle found{apphook::own.a[i], apphook::own.b[i]};
                    if (!found.valid() || !ENTITY::DOES_ENTITY_EXIST(found)) continue;
                    if (noticed.count({found.a, found.b})) {
                        if (no_car) car = found;
                        continue;
                    }
                    const Vector3 there = ENTITY::GET_ENTITY_COORDS(found, TRUE);
                    const float away = std::hypot(there.x - me_now.x, there.y - me_now.y);
                    const uint64_t model = vh::invoke<uint64_t>(GET_ENTITY_MODEL_KEY, found);
                    if (away > 200.0f || !g_saved.count(model)) continue;
                    say("found a car: model %llx, %.0f m away", model, away);
                    car = found;
                    break;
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
        const bool hood_was_off = (looked.doors & 16) != 0;
        looked = seen;
        // Only a hood that came off needs fitting again; taking off a hood that is on a repaired car undoes its cage.
        if (mended && hood_was_off) refit_hood(car);
        if (!same) dent_seen = dent_to_give = nullptr;
        last = car;
        last_at = at;
        if (hold::enabled && inside && hold::has(car.a, car.b)) hold::follow(car);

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
            // Kept per car. Another car of the same model gets it only when the game calls it the player's own (a
            // delivery of that car): a rental or a stranger's car starts as it is.
            if (had && Vehicle{had->ref_a, had->ref_b} != car && !hold::has(car.a, car.b)) {
                say("another car of this model, not the player's own: nothing given back");
                had = nullptr;
            }
            if (had) {
                if (hold::enabled) hold::follow(car);
                held = had->c;
                // Held for a few seconds: a delivery may repair the car after it has appeared.
                holding_until = now + 5000;
                arrived = seen;
                wanted = restore(seen, held, Keep{g_keep.damage && restore_damage, g_keep.fuel});
                damage[0] = damage[1] = damage[2] = {};
                try_at = 0;
                // A destroyed car comes back repaired by the game, and with it no dents.
                const bool keeps_shape = !had->c.destroyed;
                dent_seen = keeps_shape ? had->dent : nullptr;
                dent_to_give = restore_dents && dents_on && keeps_shape ? had->dent : nullptr;
                dent_until = now + 20000;
                dent_at = now + 5500;  // after the damage has been given back
                dent_early_at = now + 1000;  // and once at once, so the dent shows early; the later one makes sure
                say("shape: %s", had->dent ? "one is kept for this car" : "none kept for this car");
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

        // ---- The dent: given back to a car that came back, and kept from the car as it is.
        if (dent_to_give && now >= dent_until) dent_to_give = nullptr;
        if (dent_to_give && dent_early_at && now >= dent_early_at) {
            dent_early_at = 0;
            std::string what;
            const dents::Gave gave = shape::give(car, *dent_to_give, &what);
            say("shape: early give, %s: %s", gave == dents::Gave::Wait ? "not yet" : "given", what.c_str());
        }
        if (dent_to_give && now >= dent_at) {
            // Every half second until the car is there to be given it.
            dent_at = now + 500;
            Slow slow("shape give");
            std::string what;
            const dents::Gave gave = shape::give(car, *dent_to_give, &what);
            say("shape: %zu bytes, %s: %s", dent_to_give->size(), gave == dents::Gave::Wait ? "not yet" : "given", what.c_str());
            if (gave != dents::Gave::Wait) {
                dent_seen = dent_to_give;
                dent_to_give = nullptr;
            }
        } else if (dents_on && !dent_to_give && now >= dent_read_at) {
            dent_read_at = now + 1000;
            Slow slow("shape read");
            const shape::Reading r = shape::read(car);
            if (dents::ms_lookup + dents::ms_rest > 15) say("slow detail: lookup %.0f ms, the rest %.0f ms", dents::ms_lookup, dents::ms_rest);
            if (r.known && !same_dent(dent_seen, r.shape)) dent_seen = r.shape;
        }
        Entry now_entry{clock, seen, car.a, car.b};
        now_entry.dent = dent_seen;
        if (remember(g_saved[key], now_entry, run)) {
            trim_dents(g_saved[key], run.id);
            dirty = true;
        }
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
