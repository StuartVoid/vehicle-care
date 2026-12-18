// Asking the delivery app for a car, or walking up to a garage, makes a new one: a script makes
// it and deletes the old one, and the game keeps of the old one only its item in the inventory, without its
// damage. Here a car made that way is not deleted when a script is done with it: it is stored (the mod hides it), and
// when that car is asked for again and its new one is ready, the handle the script is about to read is overwritten with
// the stored car's. So the scripts get the same car back as it was.
//
// Which car is asked for: VI_CREATE_VEHICLE_ASYNC does not say. Each owned car is an inventory item with an ID of its own,
// and the game looks up the item of the car it is about to make just before it asks (items.h). So the stored car handed
// over is the one the scripts tagged with that item (_SET_ITEM_FOR_ENTITY), and two cars of one model stay apart. When
// no lookup is seen, the stored car is picked by model, as before.
//
// VI_CREATE_VEHICLE_ASYNC answers with a task; the script reads the result straight from it, with no native call:
// +0x12 is the state (3 pending, 5 done), +0x28 and +0x30 the two halves of the new car's reference. One function of the
// game (0xBCCB60, build 1.0.2.1) writes that result, on a thread of its own, right after the state. It is hooked, and
// given the stored car's reference to write instead. Nothing may make the script wait: a garage does not take a car
// that was read done any later than the game has it.
#pragma once
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "apphook.h"
#include "items.h"
#include "probe.h"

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
    float at[3] = {};           // where it was put away (stored), for a garage that asks for the car parked there
};
inline std::vector<Car> cars;
inline Entity garage_car;  // the car a garage's request was answered with, until its tag (under lock)
inline float garage_spot[2] = {};
inline ULONGLONG garage_until = 0;
// A stored car handed to a script in place of a new one, for the mod's pass to move there.
struct Arrival {
    Entity made, old;
};
inline std::vector<Arrival> arrivals;
inline Entity sat;  // the car the player sits in: never handed over
// Under `lock`: the item each car was last tagged with (its ID's second half).
inline std::map<std::pair<uint64_t, uint64_t>, uint64_t> tags;
// Under `looks_lock`: the item lookups, newest last, and what is learned from them: each tagged item's model, each
// item kind's model.
constexpr unsigned kLooks = 4096;
inline items::Look looks[kLooks];
inline unsigned looked = 0;
inline std::mutex looks_lock;
inline std::map<uint64_t, uint64_t> item_model;
inline std::map<uint32_t, uint64_t> kind_model;
// The item each garage holds, by the spot its car stands at: learned when the game tags the car a garage took out, and kept
// in a file (a garage's request does not say which of two cars of a model it is for). Under looks_lock.
struct Garage {
    float x, y;
    uint64_t item;
};
inline std::vector<Garage> garages;
inline std::string garages_file;
inline void load_garages() {
    std::lock_guard<std::mutex> guard(looks_lock);
    FILE* f = nullptr;
    if (garages_file.empty() || fopen_s(&f, garages_file.c_str(), "r") != 0 || !f) return;
    Garage g{};
    unsigned long long item = 0;
    while (fscanf_s(f, "%f %f %llx", &g.x, &g.y, &item) == 3) g.item = item, garages.push_back(g);
    std::fclose(f);
}
inline uint64_t garage_item(const float* spot) {
    std::lock_guard<std::mutex> guard(looks_lock);
    for (const Garage& g : garages) {
        if (std::hypot(g.x - spot[0], g.y - spot[1]) < 5.0f) return g.item;
    }
    return 0;
}
inline void learn_garage(const float* spot, uint64_t item) {
    std::lock_guard<std::mutex> guard(looks_lock);
    bool found = false;
    for (Garage& g : garages) {
        if (std::hypot(g.x - spot[0], g.y - spot[1]) < 5.0f) {
            if (g.item == item) return;
            g.item = item, found = true;
        }
    }
    if (!found) garages.push_back({spot[0], spot[1], item});
    FILE* f = nullptr;
    if (garages_file.empty() || fopen_s(&f, garages_file.c_str(), "w") != 0 || !f) return;
    for (const Garage& g : garages) std::fprintf(f, "%.1f %.1f %llx\n", g.x, g.y, static_cast<unsigned long long>(g.item));
    std::fclose(f);
}
inline apphook::Handler model_key;  // GET_ENTITY_MODEL_KEY, never hooked
inline void (*on_creating)(const apphook::Call* call) = nullptr;  // log_ids (ids.h)

// The tasks of the last cars asked for. The hook looks here for every result the game writes, so no lock.
inline std::atomic<uint64_t> asked[4];
inline std::vector<items::Look> asked_looks[4];  // under `looks_lock`: the item lookups just before each
inline std::atomic<ULONGLONG> asked_when[4];       // and when each was made
inline std::atomic<bool> asked_app[4];             // and whether by the delivery app
inline float asked_spot[4][3];                      // under `looks_lock`: and where the car is to stand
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

// Whether the player owns two or more cars of the model, by the items seen on cars this session.
// A save loaded: references are given out anew, so what they were tagged with is no longer theirs.
inline void forget_tags() {
    std::lock_guard<std::mutex> guard(lock);
    tags.clear();
}

// An item of the player's known to be a car of `model` (from the mod's saves), before any script tags it this session.
inline void learn(uint64_t id, uint64_t model) {
    std::lock_guard<std::mutex> guard(looks_lock);
    item_model.emplace(id, model);
}

inline bool twins(uint64_t model) {
    std::lock_guard<std::mutex> guard(looks_lock);
    int n = 0;
    for (const auto& [id, m] : item_model) n += m == model;
    return n >= 2;
}

// The same, under `lock`.
inline uint64_t tag_locked(const Entity& ref) {
    const auto found = tags.find({ref.a, ref.b});
    return found == tags.end() ? 0 : found->second;
}

// The inventory item a car was last tagged with; 0: none seen.
inline uint64_t item_of(const Entity& ref) {
    std::lock_guard<std::mutex> guard(lock);
    const auto found = tags.find({ref.a, ref.b});
    return found == tags.end() ? 0 : found->second;
}

// Made by the game for a request a moment ago (its script tags it with its item right after).
inline bool just_made(const Entity& ref) {
    const ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> guard(lock);
    for (const Car& car : cars) {
        if (car.ref == ref) return now < car.new_until && now + 7000 < car.new_until;  // the first 3 s of its 10
    }
    return false;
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
inline bool swap_for(const void* from, Entity* old, const std::vector<items::Look>& before, ULONGLONG when, const float* spot,
                     bool app = false) {
    Entity made{};
    if (!read_ref(reinterpret_cast<uint64_t>(from), &made) || !made.a || !made.b) return false;
    std::vector<Car> known;
    std::map<std::pair<uint64_t, uint64_t>, uint64_t> tagged;
    Entity taken;
    {
        std::lock_guard<std::mutex> guard(lock);
        known = cars;
        tagged = tags;
        taken = sat;
    }
    const uint64_t model = model_of(made);
    const auto tag = [&](const Entity& ref) {
        const auto found = tagged.find({ref.a, ref.b});
        return found == tagged.end() ? uint64_t{0} : found->second;
    };
    // A car made or handed over a moment ago and still out is not what a request is for: not handed over again (two
    // requests at a load, one after the other), and its item is not the one asked for (a delivery, then the garage that
    // takes the car the player had).
    const ULONGLONG now = GetTickCount64();
    const auto just_out = [&](const Car& car) { return !car.stored && (car.kept_until > now || car.new_until > now); };
    const auto out_again = [&](const Entity& ref) {
        for (const Car& car : known) {
            if (car.ref == ref) return just_out(car);
        }
        return false;
    };
    std::set<uint64_t> out;
    for (const Car& car : known) {
        if (just_out(car) && tag(car.ref)) out.insert(tag(car.ref));
    }
    uint64_t item = 0;
    {
        std::lock_guard<std::mutex> guard(looks_lock);
        if (app) item = items::paired(before, when, model, kind_model, out);
        if (!item) item = items::wanted(before, when, model, kind_model, out);
    }
    const auto fits = [&](const Entity& ref) { return ref != made && ref != taken && !out_again(ref) && model_of(ref) == model; };
    bool carried = false;  // a car of the mod's carries the item asked for
    std::set<uint64_t> told_apart;  // the items the model's cars carry
    for (const Car& car : known) {
        const uint64_t t = tag(car.ref);
        if (item && t == item) carried = true;
        if (t && car.model == model) told_apart.insert(t);
    }
    // A garage taking out the car parked there: the car of the model standing at the spot it is asked for, put away or
    // still out (the game removes the car a garage shows and makes it again as the player walks up). Before the item the
    // lookups name, which a garage's are not sure of.
    bool garage_named = false;  // the garage's item is known, and no car of the mod's carries it
    if (!app && (spot[0] || spot[1])) {
        float best = 5.0f;  // m: a car parked by the garage's door is not the one inside
        for (const Car& car : known) {
            if (car.model != model || !fits(car.ref) || (!car.at[0] && !car.at[1])) continue;
            const float d = std::hypot(car.at[0] - spot[0], car.at[1] - spot[1]);
            if (d < best) best = d, *old = car.ref;
        }
        if (old->valid()) say("the garage's spot holds car %llx (%llu m)", old->b, static_cast<uint64_t>(best));
        const uint64_t held = old->valid() ? 0 : garage_item(spot);
        if (held) {
            *old = pick(known, model, [&](const Entity& ref) { return fits(ref) && tag(ref) == held; });
            say(old->valid() ? "the garage holds item %llx: car %llx" : "the garage holds item %llx: none stored, %llx made", held,
                old->valid() ? old->b : made.b);
            garage_named = !old->valid();  // the game's own car, which gets its condition back by its item
        }
    }
    if (old->valid() || garage_named) {
        // chosen above
    } else if (item) {
        *old = pick(known, model, [&](const Entity& ref) { return fits(ref) && tag(ref) == item; });
        // No car carries it: one of the model the scripts have not tagged this session may still be it.
        if (!old->valid() && !carried) *old = pick(known, model, [&](const Entity& ref) { return fits(ref) && !tag(ref); });
        say(old->valid() ? "the request is for item %llx: stored car %llx" : "the request is for item %llx: none stored, %llx made",
            item, old->valid() ? old->b : made.b);
    } else if (told_apart.size() < 2 && !twins(model)) {
        *old = pick(known, model, fits);
        if (model) say("the request names no item of model %llx: picked by model", model, 0);
    } else {
        // The player has two of the model and the request does not say which. If every item of the model is on a car of the
        // mod's and only one of them is put away, a garage asks for that one: the others are out in the world (16:31:05, the
        // red one stored after another car's request, the white one out). Otherwise the game's own car, which gets its
        // condition back by its item (but not its dents).
        size_t learned = 0;
        {
            std::lock_guard<std::mutex> guard(looks_lock);
            for (const auto& [id, m] : item_model) learned += m == model;
        }
        int put_away = 0;
        Entity only;
        for (const Car& car : known) {
            if (car.model == model && car.stored && fits(car.ref) && tag(car.ref)) ++put_away, only = car.ref;
        }
        if (!app && put_away == 1 && told_apart.size() >= learned) {
            *old = only;
            say("the request names no item of model %llx, of which the player has two: the only one put away, %llx", model, only.b);
        } else {
            say("the request names no item of model %llx, of which the player has two: none handed over", model, 0);
        }
    }
    for (const Car& car : known) {  // why none, for the log
        if (old->valid() || car.model != model || car.ref == made) continue;
        say(car.ref == taken ? "not handed over, sat in: %llx, there %llu" : "not handed over: %llx, there %llu", car.ref.b,
            model_of(car.ref) == model);
    }
    std::unique_lock<std::mutex> guard(lock);
    if (!app && (spot[0] || spot[1])) {  // its tag, a moment later, says which item this garage holds
        garage_car = old->valid() ? *old : made;
        std::memcpy(garage_spot, spot, sizeof garage_spot);
        garage_until = GetTickCount64() + 10000;
    }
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
    say("handed over %llx in place of the made %llx", old->b, made.b);
    guard.unlock();
    make_whole(*old);
    return true;
}

using Write = uint64_t (*)(uint64_t task, const void* from, uint32_t size);
inline Write original_write;

inline uint64_t on_write(uint64_t task, const void* from, uint32_t size) {
    for (int i = 0; i < 4; ++i) {
        std::atomic<uint64_t>& slot = asked[i];
        uint64_t wanted = task;
        if (slot.load() == task && slot.compare_exchange_strong(wanted, 0)) {
            Entity old{};
            std::vector<items::Look> before;
            {
                std::lock_guard<std::mutex> guard(looks_lock);
                before.swap(asked_looks[i]);
            }
            float spot[3];
            {
                std::lock_guard<std::mutex> guard(looks_lock);
                std::memcpy(spot, asked_spot[i], sizeof spot);
            }
            if (size == sizeof old && task_state(task) == 5 &&
                swap_for(from, &old, before, asked_when[i].load(), spot, asked_app[i].load())) {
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
    // Cells 4 and 5: where the car is to stand (x, y, z as floats).
    float spot[3] = {};
    if (call->argc > 13) {
        std::memcpy(spot, &call->args[4], 8);
        std::memcpy(spot + 2, &call->args[5], 4);
    }
    if (on_creating) on_creating(call);
    original_create(call);
    if (!enabled || !call->ret) return;
    say("a create: %llx, last %llx", first, last);
    if ((last & 0xFFFF) != kGarage && (last & 0xFFFF) != kApp) return;
    asked_at = GetTickCount64();
    const unsigned slot = asks++ % 4;
    asked_when[slot] = asked_at.load();
    asked_app[slot] = (last & 0xFFFF) == kApp;
    {
        // The lookups of the 1.5 s before, kept with the request: the car is ready only later.
        std::lock_guard<std::mutex> guard(looks_lock);
        std::vector<items::Look>& before = asked_looks[slot];
        before.clear();
        unsigned i = looked, n = 0;
        while (i != 0 && n < kLooks && asked_at - looks[(i - 1) % kLooks].at <= 1500) --i, ++n;
        before.assign(n, {});
        for (unsigned k = 0; k < n; ++k) before[k] = looks[(i + k) % kLooks];
        std::memcpy(asked_spot[slot], spot, sizeof spot);
    }
    asked[slot] = *call->ret;
}

// A car's item, as a script tagged it or as the mod read it: remembered, with the item's model and so its kind's.
// Never under `lock`.
inline void tag(const Entity& ref, uint64_t id, uint64_t model) {
    float learned[2] = {};
    bool from_garage = false;
    {
        std::lock_guard<std::mutex> guard(lock);
        tags[{ref.a, ref.b}] = id;
        if (ref == garage_car && GetTickCount64() < garage_until) {
            from_garage = true, garage_until = 0;
            std::memcpy(learned, garage_spot, sizeof learned);
        }
    }
    if (from_garage) {
        learn_garage(learned, id);
        say("a garage's car is item %llx (car %llx): remembered for its spot", id, ref.b);
    }
    if (!model) return;
    std::lock_guard<std::mutex> guard(looks_lock);
    item_model[id] = model;
    const unsigned n = looked < kLooks ? looked : kLooks;
    for (unsigned i = looked; i != looked - n; --i) {
        const items::Look& l = looks[(i - 1) % kLooks];
        if (l.id == id) {
            kind_model[l.kind] = model;
            break;
        }
    }
}

// _SET_ITEM_FOR_ENTITY (inventory, car, item ID*): a script tags a car with its item. Remembered, then passed on.
inline apphook::Handler original_set_item;
inline void (*on_item_set)(const apphook::Call* call, const uint64_t* id, bool read) = nullptr;  // log_ids (ids.h)
inline void on_set_item(apphook::Call* call) {
    if (enabled && call->argc >= 4) {
        uint64_t id[2] = {};
        const bool read = probe::copy(reinterpret_cast<const void*>(call->args[3]), id, sizeof id);
        if (on_item_set) on_item_set(call, id, read);
        const Entity ref{call->args[1], call->args[2]};
        if (read && id[0] == 0x80000000 && id[1] && ref.valid()) tag(ref, id[1], model_of(ref));
    }
    original_set_item(call);
}

// INVENTORY_GET_INVENTORY_ITEM (inventory, item ID*, out*, flag): the game reading an item. Its answer starts with the
// ID and then the item's kind. Kept, with the kind's model once an item of that kind has been tagged on a car.
inline apphook::Handler original_get_item;
// Called many times a frame: SEH only, no VirtualQuery (which costs about a millisecond here).
inline bool cells_at(uint64_t where, uint64_t* out, int n) {
    for (int i = 0; i < n; ++i) {
        if (!cell_at(where + 8 * i, out + i)) return false;
    }
    return true;
}
inline void on_get_item(apphook::Call* call) {
    uint64_t id[2] = {};
    const bool read = enabled && call->argc >= 3 && call->args[1] && cells_at(call->args[1], id, 2) && id[0] == 0x80000000 && id[1];
    const uint64_t out = read ? call->args[2] : 0;
    original_get_item(call);
    uint64_t got[3] = {};
    if (!read || !out || !cells_at(out, got, 3) || got[1] != id[1]) return;
    const uint32_t kind = static_cast<uint32_t>(got[2]);
    std::lock_guard<std::mutex> guard(looks_lock);
    looks[looked++ % kLooks] = {GetTickCount64(), id[1], kind};
    const auto model = item_model.find(id[1]);
    if (model != item_model.end()) kind_model[kind] = model->second;
}

// Only with the result hook: what tells two cars of one model apart.
inline bool install_items(const uint8_t* base) {
    void* set = apphook::find(base, 0x9B10D2F10DC7C11Eull);  // _SET_ITEM_FOR_ENTITY
    void* get = apphook::find(base, 0x3B546F7668FF1710ull);  // INVENTORY_GET_INVENTORY_ITEM
    return set && get &&
           MH_CreateHook(set, reinterpret_cast<void*>(&on_set_item), reinterpret_cast<void**>(&original_set_item)) == MH_OK &&
           MH_CreateHook(get, reinterpret_cast<void*>(&on_get_item), reinterpret_cast<void**>(&original_get_item)) == MH_OK &&
           MH_EnableHook(set) == MH_OK && MH_EnableHook(get) == MH_OK;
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
