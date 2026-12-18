// Vehicle care: the rules, kept apart from the game so they can be tested.
//
// While the player stays with a car, whatever happens to it is taken as it comes (damage, a gas station, a body
// shop) and remembered, stamped with the game's clock. When the car is come back to as a new one (a delivery, a
// loaded save, another car in between) it gets back no more than what was remembered. A car that was destroyed
// comes back as the game gives it.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <excpt.h>
#include <map>
#include <memory>
#include <string>
#include <vector>

struct Condition {
    float engine = 0, body = 0, tank = 0;  // health as the game measures it: 1 is new, 0 is gone
    float fuel = 0;                        // the game's own units
    bool destroyed = false;
    unsigned windows = 0, tyres = 0, doors = 0;  // one bit each: broken, burst, gone
};

struct Keep {
    bool damage = true, fuel = true;
};

constexpr float kWorse = 0.003f;  // a difference in health that is more than noise

// What the car should have now, given what was remembered of it.
inline Condition restore(const Condition& now, const Condition& saved, Keep keep) {
    Condition out = now;
    // A wreck comes back repaired, with the fuel its repair gave it: its burnt-out empty tank is not given back.
    if (saved.destroyed) return out;
    // The tank as it was, more or less than the game gives (it makes a car anew with three quarters): a save loads
    // with the fuel it was made with.
    if (keep.fuel && std::fabs(saved.fuel - out.fuel) > 0.05f) out.fuel = saved.fuel;
    if (keep.damage) {
        if (saved.engine < out.engine - kWorse) out.engine = saved.engine;
        if (saved.body < out.body - kWorse) out.body = saved.body;
        if (saved.tank < out.tank - kWorse) out.tank = saved.tank;
        out.windows |= saved.windows;
        out.tyres |= saved.tyres;
        out.doors |= saved.doors;
    }
    return out;
}

inline bool differs(const Condition& a, const Condition& b) {
    return std::fabs(a.engine - b.engine) > kWorse || std::fabs(a.body - b.body) > kWorse || std::fabs(a.tank - b.tank) > kWorse ||
           std::fabs(a.fuel - b.fuel) > 0.2f || a.destroyed != b.destroyed || a.windows != b.windows ||
           a.tyres != b.tyres || a.doors != b.doors;
}

// Whether a look shows the car just repaired: a health made whole that was not a look ago, or a door the game no
// longer calls broken. Either part alone counts: a gas station mends the body and leaves the engine hurt.
inline bool repaired(const Condition& before, const Condition& now) {
    const auto mended = [](float was, float is) { return is > 1 - kWorse && was < is - kWorse; };
    return mended(before.engine, now.engine) || mended(before.body, now.body) || (before.doors & ~now.doors) != 0;
}

// The game bends what a health setter is given (the engine reads 0 from a fifth of the damage), not by the same
// for every part, and not in proportion. So: set, look, correct, and never step past what has already been seen to
// be too little or too much. The setter gets 1 - the damage returned here.
struct Trial {
    float given = 0, low = 0, high = 1;  // the damage last handed over; the most seen too little, the least too much
    int waited = 0;                      // looks at a part that still read whole after `given`
};

inline float next_damage(Trial& t, float want, float seen) {
    const float wanted = 1 - want, got = 1 - seen;
    if (wanted <= 0) return t.given = 0;
    if (t.given <= 0) return t.given = wanted * 0.2f;  // a small first try: overshooting destroys the part
    if (std::fabs(got - wanted) <= kWorse) return t.given;  // there
    // A car just made takes a moment to take a setter: still whole is not yet "too little". Hand the same over again.
    if (got <= kWorse && t.waited < 3) return ++t.waited, t.given;
    t.waited = 0;
    if (got < wanted) t.low = std::max(t.low, t.given);
    else t.high = std::min(t.high, t.given);
    // Once overshot, halve between the two bounds: the answer is between them however the game bends it.
    const float next = t.high < 1 ? (t.low + t.high) / 2 : got <= kWorse ? t.given * 2 : t.given * wanted / got;
    return t.given = std::min(1.0f, next);
}

// Whether the car is to be treated as come back to: another one than last time, or moved further than it can
// drive between two looks (a quarter of a second), which is a delivery moving it.
inline bool came_back(bool same_car, float moved_metres) { return !same_car || moved_metres > 50.0f; }

// Under this a tank counts as empty.
inline bool empty_tank(float fuel, float capacity) { return fuel <= capacity * 0.01f; }

// The last cars the game's scripts tagged as the player's own, each once, the oldest giving way.
struct OwnCars {
    static constexpr int kMost = 32;
    uint64_t a[kMost] = {}, b[kMost] = {};  // a script reference, in its two halves
    int next = 0;
    void note(uint64_t car_a, uint64_t car_b) {
        for (int i = 0; i < kMost; ++i) {
            if (a[i] == car_a && b[i] == car_b) return;
        }
        a[next] = car_a;
        b[next] = car_b;
        next = (next + 1) % kMost;
    }
};

// ---- History --------------------------------------------------------------
// One car (model) keeps its conditions over the game's clock, so that an older save gets the condition
// of its own time. A "run" is one stretch of play between two loads.

struct Entry {
    long long when = 0;  // game clock, seconds
    Condition c;
    uint64_t ref_a = 0, ref_b = 0;  // the car's script reference
    int run = 0;                    // 0: read from the file
    std::shared_ptr<const std::vector<uint8_t>> dent;  // the car's dent (see dents.h); null: none
    uint64_t item = 0;  // the car's inventory item (hold.h), which tells two cars of one model apart; 0: not known
};

// The same shape, give or take 2 cm: a standing car's points wander a little, and each wander must not count as a new shape.
inline bool same_dent(const std::shared_ptr<const std::vector<uint8_t>>& a, const std::shared_ptr<const std::vector<uint8_t>>& b) {
    if (a == b) return true;
    if (!a || !b || a->size() != b->size() || a->size() % 4) return false;
    for (size_t i = 0; i < a->size(); i += 4) {
        float x, y;
        std::memcpy(&x, a->data() + i, 4);
        std::memcpy(&y, b->data() + i, 4);
        if (std::fabs(x - y) > 0.02f) return false;
    }
    return true;
}

// A dent is 50 KB: only the newest few different ones of a model are kept (entries with the same one share it). The present
// stretch of play comes first, whatever its game time: entries of another stretch lie later on the clock and must not push
// the present crash out. Note: an older save gets the damage but no dent; a longer reach would need a bigger file.
inline void trim_dents(std::vector<Entry>& all, int run, size_t keep = 6) {
    std::vector<const std::vector<uint8_t>*> kept;
    for (int pass = 0; pass < 2; ++pass) {
        for (auto e = all.rbegin(); e != all.rend(); ++e) {
            if (!e->dent || (e->run == run) != (pass == 0)) continue;
            if (std::find(kept.begin(), kept.end(), e->dent.get()) != kept.end()) continue;
            if (kept.size() < keep) kept.push_back(e->dent.get());
            else e->dent.reset();
        }
    }
}

struct Run {
    int id = 1;
    long long from = 0;  // the game clock when this stretch of play began
};

// The game clock runs fast: a save and the last change before it are this far apart at most.
constexpr long long kSlack = 60;

// Whether an entry lies in the past of the present stretch of play.
inline bool past(const Entry& e, Run run, long long now) {
    return e.run == run.id ? e.when <= now + kSlack : e.when <= run.from + kSlack;
}

// The condition to give back: the newest one of this very car (by its item, or its reference), else the newest of its
// model, leaving out those of a twin that is still out there. Entries are in the order of their time.
// `item`: the car's inventory item, 0 when not known. A car with an item never gets another item's condition, nor one
// without an item once another car of the model has its own: whose that was can no longer be told.
// `twins`: the player owns another car of the model, so an entry without an item may be that one's.
template <class Twin>
const Entry* recall(const std::vector<Entry>& all, Run run, long long now, uint64_t a, uint64_t b, Twin twin, uint64_t item = 0,
                    bool twins = false) {
    // Of the model: what this start of the game saw (run != 0) before what the file holds, which may be another branch of play
    // that only looks newer by the game's clock.
    const Entry* seen = nullptr;
    const Entry* filed = nullptr;
    bool others = false;  // another item of the model has entries
    for (auto e = all.rbegin(); e != all.rend(); ++e) {
        if (!past(*e, run, now)) continue;
        if (item && e->item && e->item != item) {
            others = true;
            continue;
        }
        if ((item && e->item == item) || (e->ref_a == a && e->ref_b == b && (!item || !e->item))) return &*e;
        const Entry*& other = e->run ? seen : filed;
        if (!other && !twin(*e)) other = &*e;
    }
    // A car with an item gets its own entries only: another car's of the model (a stranger's taken for a drive, or the
    // player's other one) is not its past.
    if (item) return nullptr;
    return seen ? seen : filed;
}

// Takes down a car's condition. True when the history changed.
// Note: what another stretch of play wrote inside the time this one has covered is dropped, which is wrong if
// that newer save is loaded again; keeping every branch apart would need the game to say which save this is.
inline bool remember(std::vector<Entry>& all, Entry e, Run run, size_t cap = 200) {
    e.run = run.id;
    if (e.dent) {  // one copy for the entries that hold the same shape
        int looked = 0;
        for (auto o = all.rbegin(); o != all.rend() && looked < 30; ++o, ++looked) {
            if (o->dent && same_dent(o->dent, e.dent)) {
                e.dent = o->dent;
                break;
            }
        }
    }
    const size_t before = all.size();
    all.erase(std::remove_if(all.begin(), all.end(),
                             [&](const Entry& o) { return o.run != run.id && o.when > run.from + kSlack && o.when <= e.when; }),
              all.end());
    const bool dropped = all.size() != before;
    for (auto o = all.rbegin(); o != all.rend(); ++o) {
        if (o->ref_a != e.ref_a || o->ref_b != e.ref_b || !past(*o, run, e.when)) continue;
        bool named = false;  // this car's, from before its item was known
        if (o->run == run.id && !o->item && e.item) o->item = e.item, named = true;
        if (!differs(o->c, e.c) && same_dent(o->dent, e.dent)) return dropped || named;
        if (o->run == run.id && e.when >= o->when && e.when - o->when < kSlack) {
            o->c = e.c;
            o->dent = e.dent;
            return true;
        }
        break;
    }
    all.insert(std::upper_bound(all.begin(), all.end(), e, [](const Entry& x, const Entry& y) { return x.when < y.when; }), e);
    if (all.size() > cap) {
        // Thinned where it is densest, so the history still reaches back to the oldest save.
        size_t drop = 1;
        for (size_t i = 2; i + 1 < all.size(); ++i) {
            if (all[i + 1].when - all[i - 1].when < all[drop + 1].when - all[drop - 1].when) drop = i;
        }
        all.erase(all.begin() + drop);
    }
    return true;
}

// ---- Saves ----------------------------------------------------------------
// Each game save the mod sees written gets the cars as they were then, so a save loads with its own cars and a save the
// mod never saw written (made without it) loads with none of the mod's. The game does not say which save it loads: a
// save is known again by the game clock it carries back and the spot the player is put at.

struct Snap {
    std::string file;  // the game's save it went with: "SARC0000~<hash>\\v18"; empty: not known
    long long clock = 0;
    float x = 0, y = 0, z = 0;  // the player
    std::map<uint64_t, std::vector<Entry>> cars;  // by model, one entry per car
};

constexpr float kSnapNear = 50.0f;      // metres: the player is put back where the save was made (a moving car's second)
constexpr long long kSnapClock = 1800;  // game seconds: the clock the mod reads can stand still while the save's runs on

// The save a load put the player back to: near its spot, its clock the closest (the newest of equals). -1: none.
// `file`: the save the game read, when known: that save's cars, or none if the mod did not see it written.
inline int match(const std::vector<Snap>& snaps, long long clock, float x, float y, float z, const std::string& file = {}) {
    if (!file.empty()) {
        for (int i = static_cast<int>(snaps.size()) - 1; i >= 0; --i) {
            if (snaps[i].file == file) return i;
        }
        return -1;
    }
    int best = -1;
    for (int i = 0; i < static_cast<int>(snaps.size()); ++i) {
        const Snap& s = snaps[i];
        const long long off = std::llabs(s.clock - clock);
        if (off > kSnapClock || std::hypot(std::hypot(s.x - x, s.y - y), s.z - z) > kSnapNear) continue;
        if (best < 0 || off <= std::llabs(snaps[best].clock - clock)) best = i;
    }
    return best;
}

// The cars as they are now: the newest entry of each car (by its item, or its reference without one).
inline Snap snapshot(const std::map<uint64_t, std::vector<Entry>>& saved, Run run, long long clock, float x, float y, float z) {
    Snap s{{}, clock, x, y, z, {}};
    for (const auto& [model, history] : saved) {
        std::vector<Entry>& out = s.cars[model];
        for (auto e = history.rbegin(); e != history.rend(); ++e) {
            if (!past(*e, run, clock)) continue;
            const bool had = std::any_of(out.begin(), out.end(), [&](const Entry& o) {
                return e->item ? o.item == e->item : !o.item && o.ref_a == e->ref_a && o.ref_b == e->ref_b;
            });
            if (!had) out.insert(out.begin(), *e);
        }
        if (out.empty()) s.cars.erase(model);
    }
    return s;
}

// Kept: a save made again at the same moment and spot takes the place of the old one; the oldest go past `cap`.
inline void keep_snap(std::vector<Snap>& snaps, Snap s, size_t cap = 60) {
    snaps.erase(std::remove_if(snaps.begin(), snaps.end(),
                               [&](const Snap& o) {
                                   return s.file.empty() ? o.file.empty() && o.clock == s.clock && std::hypot(o.x - s.x, o.y - s.y) < 5.0f
                                                         : o.file == s.file;
                               }),
                snaps.end());
    snaps.push_back(std::move(s));
    if (snaps.size() > cap) snaps.erase(snaps.begin(), snaps.end() - cap);
}

// What a loaded save starts with: its cars, as of before this stretch of play.
inline std::map<uint64_t, std::vector<Entry>> base_of(const Snap& s, long long from) {
    auto out = s.cars;
    for (auto& [model, history] : out) {
        for (Entry& e : history) e.run = 0, e.when = std::min(e.when, from - kSlack);
    }
    return out;
}

// ---- Money ----------------------------------------------------------------

// The items of an inventory's table, walked as the game's own count function walks them (build 1.0.2.1): a count of
// groups, then the groups of 0x190 bytes, each 16 marks (0x80: empty) and 16 slots of 24 bytes holding the item.
template <class Each>
void each_item(const uint8_t* table, Each each) {
    uint32_t groups;
    const uint8_t* data;
    std::memcpy(&groups, table, 4);
    std::memcpy(&data, table + 8, 8);
    groups &= 0x0FFFFFFF;
    for (uint32_t g = 0; data && g < groups; ++g) {
        const uint8_t* group = data + size_t{g} * 0x190;
        for (int i = 0; i < 16; ++i) {
            if (group[i] == 0x80) continue;
            uint8_t* item;
            std::memcpy(&item, group + 0x10 + i * 24 + 0x10, 8);
            if (item) each(item);
        }
    }
}

// The player's cash: several stacks in the inventory. (The game's own count function answered 0 for it.)
struct Purse {
    static constexpr int kMost = 64;
    uint8_t* item[kMost] = {};
    long long count[kMost] = {};
    int n = 0;
    long long total = 0;  // of all the stacks
    int inventory = 0;    // whose: another character's is not a charge
    bool ok = false;      // all the stacks were read
};

inline void write_count(uint8_t* item, long long value) {
    __try {
        std::memcpy(item + 0x18, &value, sizeof value);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Takes money, from `first` (a stack the game is known to count) and then from the fullest down. Never below nothing.
inline void take(Purse& now, long long amount, const uint8_t* first) {
    while (amount > 0) {
        int from = -1;
        for (int i = 0; i < now.n; ++i) {
            if (now.count[i] <= 0) continue;
            if (now.item[i] == first) {
                from = i;
                break;
            }
            if (from < 0 || now.count[i] > now.count[from]) from = i;
        }
        if (from < 0) return;
        const long long taken = std::min(now.count[from], amount);
        now.count[from] -= taken;
        amount -= taken;
        write_count(now.item[from], now.count[from]);
    }
}
