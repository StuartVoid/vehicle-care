// Asking the delivery app for a car, or walking up to a garage, makes a new one: a script makes
// it and deletes the old one, and the game keeps of the old one only its item in the inventory, without its
// damage. Here a car made that way is not deleted when a script is done with it: it is stored (the mod hides it), and
// when that car is asked for again and its new one is ready, the handle the script is about to read is overwritten with
// the stored car's. So the scripts get the same car back as it was.
//
// Which car is asked for: VI_CREATE_VEHICLE_ASYNC does not always say, so the car it
// made is compared with the stored ones by model.
// ponytail: two cars of one model cannot be told apart and the stored one answers for both. The inventory ID the script
// looks up before asking is not it: a car has been made whose ID was not looked up.
//
// VI_CREATE_VEHICLE_ASYNC answers with a task; the script reads the result straight from it, with no native call:
// +0x12 is the state (3 pending, 5 done), +0x28 and +0x30 the two halves of the new car's reference. One function of the
// game (0xBCCB60, build 1.0.2.1) writes that result, on a thread of its own, right after the state. It is hooked, and
// given the stored car's reference to write instead. Nothing may make the script wait: a garage does not take a car
// that was read done any later than the game has it.
#pragma once
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

#include "apphook.h"

namespace hold {

// VI_CREATE_VEHICLE_ASYNC's last number, its low half: a walk-in garage and the delivery app. The first number is not
// the sign of a car of the player's: the app's is always 0x33A36A69, a garage's is as often the car's model.
constexpr uint64_t kGarage = 0x0AFA, kApp = 0xB0FD;
inline bool enabled = true;
inline bool bypass = false;  // the mod's own delete
inline apphook::Handler original_create;
inline std::mutex lock;
inline void (*note)(const char* line) = nullptr;
// Under `lock`. The player's cars the mod follows.
struct Car {
    Entity ref;
    uint64_t model = 0;   // 0 until the mod has read it
    bool stored = false;  // the scripts think it deleted
    ULONGLONG kept_until = 0;  // handed back: not repaired until then
    uint64_t skeleton = 0;     // and its skeleton, for the game's repair
    ULONGLONG new_until = 0;   // just made by the game: its script sets it up until then
    ULONGLONG prepared_at = 0;  // made whole when a car was asked for (the mod's pass keeps what it was)
};
inline std::vector<Car> cars;
// A stored car handed to a script in place of a new one, for the mod's pass to move there.
struct Arrival {
    Entity made, old;
};
inline std::vector<Arrival> arrivals;
inline Entity sat;  // the car the player sits in: never handed over
inline apphook::Handler model_key;  // GET_ENTITY_MODEL_KEY, never hooked

// The tasks of the last cars asked for. The hook looks here for every result the game writes, so no lock.
inline std::atomic<uint64_t> asked[4];
inline std::atomic<unsigned> asks{0};
inline std::atomic<ULONGLONG> asked_at{0};

// The app has the game repair the car it is handed: dents, parts and lights. That repair (0x5DB04C0, build 1.0.2.1; a
// job runs it for each car queued to be fixed) is not run for a followed car (guards). It is told by its skeleton, found
// as the repair itself finds it.
using Fix = void (*)(void*);
using Drawable = uint64_t (*)(uint64_t);
inline Fix original_fix;
inline Drawable drawable_of;

// Under `lock`. A followed car is not repaired by scripts, however long it stands: the app delivers one still in the
// world as it is, moved and repaired, with no create and so no new hand-over. The one the player sits in may be (a gas
// station, a mod shop), and one the game has only just made, which its script sets up; one handed back just now is
// kept even so.
inline bool guards(const Car& car, ULONGLONG now) { return now < car.kept_until || (car.ref != sat && now >= car.new_until); }
inline bool guarded(const Entity& ref, ULONGLONG now) {
    for (const Car& car : cars) {
        if (car.ref == ref && guards(car, now)) return true;
    }
    return false;
}
// Handed back a moment ago (the scripts' set-up of it follows).
inline bool just_handed(const Entity& ref, ULONGLONG now) {
    for (const Car& car : cars) {
        if (car.ref == ref && now < car.kept_until) return true;
    }
    return false;
}
inline bool guarded_skeleton(uint64_t skeleton, ULONGLONG now) {
    for (const Car& car : cars) {
        if (skeleton && car.skeleton == skeleton && guards(car, now)) return true;
    }
    return false;
}

inline uint64_t skeleton_of_fixed(void* self) {
    __try {
        const uint64_t drawable = drawable_of(*reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(self) + 8));
        return drawable ? *reinterpret_cast<uint64_t*>(drawable + 0x170) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

inline void on_fix(void* self) {
    {
        const uint64_t skeleton = skeleton_of_fixed(self);
        std::lock_guard<std::mutex> guard(lock);
        if (guarded_skeleton(skeleton, GetTickCount64())) {
            if (note) note("hold: the game's repair of a followed car skipped");
            return;
        }
    }
    original_fix(self);
}

// The app also sets the car it is handed to full health, mends its tyres and asks the game to repair it (engine,
// tyres, lights), by script natives. Those calls are not made for a followed car (guards), unless it is a wreck, which the
// app repairs for its fee. The mod's own calls are made. A reference is the first two cells of each.
struct Mend {
    uint64_t id;
    const char* name;
    apphook::Handler original;
    uint64_t told;        // the car whose skip was last logged
    uint64_t answer = 0;  // what a skipped call answers (0: nothing)
};
inline Mend mends[] = {{0x74B9AB107423A466ull, "engine health", nullptr, 0},
                       {0x0D73985FAA33551Bull, "body health", nullptr, 0},
                       {0x1C4136B3954D6E71ull, "petrol tank health", nullptr, 0},
                       {0xE96DF8FD94B93678ull, "tyre", nullptr, 0},
                       {0x562E51A9867EED7Dull, "full repair", nullptr, 0},
                       {0xE645C63385285F13ull, "repair request", nullptr, 0},
                       // Fits the car's setup (its parts, its wheels) anew. A car handed back already wears them; fitted again
                       // into a front that is pushed in, a wheel strikes the body (the crash sound) and comes off. Answers "done".
                       {0x0BD67FB8D7739376ull, "setup refit", nullptr, 0, 1}};
constexpr int kMends = 7;

template <int I>
void on_mend(apphook::Call* call) {
    Mend& m = mends[I];
    if (call->argc >= 2 && !bypass && !apphook::ours) {
        const uint64_t car[2] = {call->args[0], call->args[1]};
        bool skip;
        {
            std::lock_guard<std::mutex> guard(lock);
            // The refit only while a car is being handed back: a mechanic's or a shop's fitting is let through.
            skip = m.answer ? just_handed(Entity{car[0], car[1]}, GetTickCount64()) : guarded(Entity{car[0], car[1]}, GetTickCount64());
        }
        // Outside the lock: it calls natives.
        const bool refused = skip && !apphook::wrecked(car);
        if (refused) {
            if (note && m.told != car[1]) {
                char line[120];
                std::snprintf(line, sizeof line, "hold: a script's %s of a followed car skipped: %llx", m.name,
                              static_cast<unsigned long long>(car[1]));
                note(line);
            }
            m.told = car[1];
            if (m.answer && call->ret) *call->ret = m.answer;
            return;
        }
    }
    m.original(call);
}

// How many of them are hooked.
inline int install_mends(const uint8_t* base) {
    void (*const hooks[])(apphook::Call*) = {&on_mend<0>, &on_mend<1>, &on_mend<2>, &on_mend<3>, &on_mend<4>, &on_mend<5>, &on_mend<6>};
    int hooked = 0;
    for (int i = 0; i < kMends; ++i) {
        void* at = apphook::find(base, mends[i].id);
        if (at && MH_CreateHook(at, reinterpret_cast<void*>(hooks[i]), reinterpret_cast<void**>(&mends[i].original)) == MH_OK &&
            MH_EnableHook(at) == MH_OK) {
            ++hooked;
        }
    }
    return hooked;
}

// Only on the build the address is of.
inline bool install_fix(uint8_t* base) {
    const MH_STATUS started = MH_Initialize();
    if (started != MH_OK && started != MH_ERROR_ALREADY_INITIALIZED) return false;
    drawable_of = reinterpret_cast<Drawable>(base + 0x4E98AF0);
    void* at = base + 0x5DB04C0;
    return MH_CreateHook(at, reinterpret_cast<void*>(&on_fix), reinterpret_cast<void**>(&original_fix)) == MH_OK &&
           MH_EnableHook(at) == MH_OK;
}

// The game itself removes a car a garage shows, with no script call: when the player leaves, or a mission starts. Its
// removals are queued by one function (0x9EA7E0, build 1.0.2.1; DELETE_VEHICLE ends there too), which takes the car's
// struct. Not run for a followed car, but for the mod's own deletes and while the game is loading.
inline std::atomic<uintptr_t> kept[64];  // the structs of the followed cars, filled by the mod's pass
inline std::atomic<bool> loading{false};
using Remove = uint64_t (*)(uintptr_t, uint64_t, uint64_t, uint64_t);
inline Remove original_remove;
inline std::atomic<uintptr_t> told_of{0};  // the last car whose removal was logged

inline uint64_t on_remove(uintptr_t car, uint64_t b, uint64_t c, uint64_t d) {
    for (auto& slot : kept) {
        if (!car || bypass || slot.load() != car) continue;
        if (loading) break;
        if (note && told_of.exchange(car) != car) note("hold: the game's removal of a followed car not run");
        return 1;  // as if queued
    }
    return original_remove(car, b, c, d);
}

// A car's struct, found as a native finds it, under the natives' lock; 0 when gone. SEH, so no objects with destructors.
inline uintptr_t struct_of(uint8_t* base, Entity ref) {
    void* natives_lock = base + 0xAAD44E0;
    uintptr_t found = 0;
    reinterpret_cast<void (*)(void*)>(base + 0x4B40)(natives_lock);
    __try {
        __try {
            found = reinterpret_cast<uintptr_t (*)(Entity*)>(base + 0xD35050)(&ref);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    } __finally {
        reinterpret_cast<void (*)(void*)>(base + 0x4D9DAB0)(natives_lock);
    }
    return found;
}

// Only on the build the address is of.
inline bool install_remove(uint8_t* base) {
    const MH_STATUS started = MH_Initialize();
    if (started != MH_OK && started != MH_ERROR_ALREADY_INITIALIZED) return false;
    void* at = base + 0x9EA7E0;
    return MH_CreateHook(at, reinterpret_cast<void*>(&on_remove), reinterpret_cast<void**>(&original_remove)) == MH_OK &&
           MH_EnableHook(at) == MH_OK;
}

// The car to hand back for a request: one of that model, a stored one before one left standing somewhere (the game
// asks a second time for the car it has just put away, to park it). usable(): there, not wrecked, not sat in.
template <class Usable>
Entity pick(const std::vector<Car>& known, uint64_t model, Usable usable) {
    Entity stored{}, parked{};
    for (const Car& car : known) {
        if (!model || car.model != model || !usable(car.ref)) continue;
        (car.stored ? stored : parked) = car.ref;
    }
    return stored.valid() ? stored : parked;
}

// A car the mod has seen is the player's own: kept when a script deletes it.
inline void follow(const Entity& ref) {
    std::lock_guard<std::mutex> guard(lock);
    for (const Car& car : cars) {
        if (car.ref == ref) return;
    }
    cars.push_back({ref});
}

// SEH, so no objects with destructors in these.
inline bool cell_at(uint64_t where, uint64_t* out) {
    __try {
        *out = *reinterpret_cast<const uint64_t*>(where);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
inline bool read_ref(uint64_t where, Entity* out) {
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(where), sizeof *out);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
inline bool write_ref(uint64_t where, const Entity* in) {
    __try {
        std::memcpy(reinterpret_cast<void*>(where), in, sizeof *in);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
inline int task_state(uint64_t task) {
    __try {
        return *reinterpret_cast<volatile const uint8_t*>(task + 0x12);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

inline bool has(uint64_t a, uint64_t b) {
    for (int i = 0; i < apphook::own.kMost; ++i) {
        if (apphook::own.a[i] == a && apphook::own.b[i] == b) return true;
    }
    return false;
}

inline void say(const char* fmt, uint64_t a, uint64_t b) {
    if (!note) return;
    char text[140], line[180];
    std::snprintf(text, sizeof text, fmt, static_cast<unsigned long long>(a), static_cast<unsigned long long>(b));
    std::snprintf(line, sizeof line, "hold: at %llu ms %s", GetTickCount64() % 1000000, text);
    note(line);
}

// The ways a script has of letting a car go. The first two delete it; the others leave it to the game to remove, and
// a car the game has removed is made anew, repaired, the next time. The last is unnamed: the script calls it on a car it
// has just deleted, and it takes the reference itself, not a pointer to the script's variable.
struct Letting {
    uint64_t id;
    const char* name;
    bool deletes, by_value;
    apphook::Handler original;
};
inline Letting lettings[] = {{0x73B58F071DF56F62ull, "DELETE_VEHICLE", true, false, nullptr},
                             {0x42E65B68B32C7387ull, "DELETE_ENTITY", true, false, nullptr},
                             {0xBE729DC69D64058Bull, "SET_VEHICLE_AS_NO_LONGER_NEEDED", false, false, nullptr},
                             {0xE9D4698BB68E2D07ull, "SET_ENTITY_AS_NO_LONGER_NEEDED", false, false, nullptr},
                             {0x1F0EAFD4F24BE2A6ull, "_0x1F0EAFD4F24BE2A6", false, true, nullptr}};
constexpr int kLettings = 5;

template <int I>
void on_let(apphook::Call* call) {
    const Letting& how = lettings[I];
    if (enabled && !bypass && call->argc >= (how.by_value ? 2 : 1)) {
        Entity ref;
        if (how.by_value) ref = Entity{call->args[0], call->args[1]};
        if ((how.by_value || read_ref(call->args[0], &ref)) && ref.valid()) {
            std::lock_guard<std::mutex> guard(lock);
            Car* found = nullptr;
            for (Car& car : cars) {
                if (car.ref == ref) found = &car;
            }
            // One the scripts have tagged as the player's own is kept too, though the mod has not followed it.
            if (!found && has(ref.a, ref.b)) {
                cars.push_back({ref});
                found = &cars.back();
            }
            if (found) {
                if (how.deletes) found->stored = true;
                if (note) {
                    char line[160];
                    std::snprintf(line, sizeof line, "hold: at %llu ms %s of a followed car not run: %llx",
                                  GetTickCount64() % 1000000, how.name, static_cast<unsigned long long>(ref.b));
                    note(line);
                }
                const Entity none{};
                if (!how.by_value) write_ref(call->args[0], &none);  // as the call leaves the script's variable
                return;
            }
        }
    }
    how.original(call);
}

// 0 for a car that is not there. The native takes the game's lock itself, so another of its threads may ask. Never
// called under `lock`: the hooked natives take that one while the game holds its own.
inline uint64_t model_of(const Entity& ref) {
    uint64_t cells[2] = {ref.a, ref.b}, model = 0;
    apphook::Call asking{cells, &model, 2, 1};
    if (model_key) model_key(&asking);
    return model;
}

// The car handed over is made whole, by the setters' own handlers, just before it is written: the game puts its saved damage
// on the car it hands over once more, and an engine taken to nothing that way leaves the car dead for good. Made whole, the
// saved damage lands on a clean car, which is what it was. The mod's pass puts the health to what it was after, to be sure.
// Never under `lock`: the handlers take the game's lock.
inline void make_whole(const Entity& ref) {
    const uint32_t one = 0x3F800000;  // 1.0f
    for (int i = 0; i < 2; ++i) {  // engine, body
        if (!mends[i].original) continue;
        uint64_t args[3] = {ref.a, ref.b, one}, ret = 0;
        apphook::Call call{args, &ret, 3, 0};
        mends[i].original(&call);
    }
}

// The car to write for a car asked for, in place of the one made: a stored one of its model. False: the script gets the
// new car, as the game has it.
inline bool swap_for(const void* from, Entity* old) {
    Entity made{};
    if (!read_ref(reinterpret_cast<uint64_t>(from), &made) || !made.a || !made.b) return false;
    std::vector<Car> known;
    Entity taken;
    {
        std::lock_guard<std::mutex> guard(lock);
        known = cars;
        taken = sat;
    }
    const uint64_t model = model_of(made);
    *old = pick(known, model, [&](const Entity& ref) { return ref != made && ref != taken && model_of(ref) == model; });
    for (const Car& car : known) {  // why none, for the log
        if (old->valid() || car.model != model || car.ref == made) continue;
        say(car.ref == taken ? "not handed over, sat in: %llx, there %llu" : "not handed over: %llx, there %llu", car.ref.b,
            model_of(car.ref) == model);
    }
    std::unique_lock<std::mutex> guard(lock);
    if (!old->valid()) {
        cars.push_back({made});
        cars.back().new_until = GetTickCount64() + 10000;
        say("a car of model %llx is made, none stored like it", model, 0);
        return false;
    }
    const ULONGLONG until = GetTickCount64() + 20000;  // the scripts' repairs of it come after this
    for (Car& car : cars) {
        if (car.ref != *old) continue;
        car.stored = false;
        car.kept_until = until;
        if (mends[0].original && mends[1].original) car.prepared_at = GetTickCount64();  // the mod's pass keeps what it was
    }
    for (auto& m : mends) m.told = 0;
    arrivals.push_back({made, *old});
    apphook::handed[0] = old->a, apphook::handed[1] = old->b, apphook::handed_at = GetTickCount64();
    say("a car of model %llx is asked for: the stored one handed over", model, 0);
    guard.unlock();
    make_whole(*old);
    return true;
}

using Write = uint64_t (*)(uint64_t task, const void* from, uint32_t size);
inline Write original_write;

inline uint64_t on_write(uint64_t task, const void* from, uint32_t size) {
    for (auto& slot : asked) {
        uint64_t wanted = task;
        if (slot.load() == task && slot.compare_exchange_strong(wanted, 0)) {
            Entity old{};
            if (size == sizeof old && task_state(task) == 5 && swap_for(from, &old)) {
                return original_write(task, &old, sizeof old);
            }
            break;
        }
    }
    return original_write(task, from, size);
}

// Only on the build the address is of.
inline bool install_write(uint8_t* base) {
    const MH_STATUS started = MH_Initialize();
    if (started != MH_OK && started != MH_ERROR_ALREADY_INITIALIZED) return false;
    model_key = reinterpret_cast<apphook::Handler>(apphook::find(base, 0x6DEF2C9A2589560Cull));
    if (!model_key) return false;
    void* at = base + 0xBCCB60;
    return MH_CreateHook(at, reinterpret_cast<void*>(&on_write), reinterpret_cast<void**>(&original_write)) == MH_OK &&
           MH_EnableHook(at) == MH_OK;
}

inline void on_create(apphook::Call* call) {
    const uint64_t first = call->argc > 13 ? call->args[0] : 0, last = call->argc > 13 ? call->args[13] : 0;
    original_create(call);
    if (!enabled || !call->ret) return;
    say("a create: %llx, last %llx", first, last);
    if ((last & 0xFFFF) != kGarage && (last & 0xFFFF) != kApp) return;
    asked_at = GetTickCount64();
    asked[asks++ % 4] = *call->ret;
}

inline bool install(const uint8_t* base) {
    const MH_STATUS started = MH_Initialize();
    if (started != MH_OK && started != MH_ERROR_ALREADY_INITIALIZED) return false;
    void (*const hooks[])(apphook::Call*) = {&on_let<0>, &on_let<1>, &on_let<2>, &on_let<3>, &on_let<4>};
    for (int i = 0; i < kLettings; ++i) {
        void* at = apphook::find(base, lettings[i].id);
        if (!at || MH_CreateHook(at, reinterpret_cast<void*>(hooks[i]), reinterpret_cast<void**>(&lettings[i].original)) != MH_OK ||
            MH_EnableHook(at) != MH_OK) {
            return false;
        }
    }
    void* at = apphook::find(base, 0xE964952958DEF7B3ull);  // VI_CREATE_VEHICLE_ASYNC
    if (!at || MH_CreateHook(at, reinterpret_cast<void*>(&on_create), reinterpret_cast<void**>(&original_create)) != MH_OK ||
        MH_EnableHook(at) != MH_OK) {
        return false;
    }
    return true;
}

}  // namespace hold
