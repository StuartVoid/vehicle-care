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
#include <excpt.h>
#include <memory>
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
    // Fuel never comes back by itself, not even with a wreck's repair.
    if (keep.fuel && saved.fuel < out.fuel - 0.05f) out.fuel = saved.fuel;
    if (saved.destroyed) return out;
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

// Whether a car was brought to the player: found far from where it was left. With no such place (not seen since
// the load), a recent use of the phone counts.
inline bool brought(bool left_known, float moved_metres, bool phone_lately) {
    return left_known ? moved_metres > 50.0f : phone_lately;
}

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
// the present crash out. ponytail: an older save gets the damage but no dent; a longer reach would need a bigger file.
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

// The condition to give back: the newest one of this very car, else the newest of its model, leaving
// out those of a twin that is still out there. Entries are in the order of their time.
template <class Twin>
const Entry* recall(const std::vector<Entry>& all, Run run, long long now, uint64_t a, uint64_t b, Twin twin) {
    // Of the model: what this start of the game saw (run != 0) before what the file holds, which may be another branch of play
    // that only looks newer by the game's clock.
    const Entry* seen = nullptr;
    const Entry* filed = nullptr;
    for (auto e = all.rbegin(); e != all.rend(); ++e) {
        if (!past(*e, run, now)) continue;
        if (e->ref_a == a && e->ref_b == b) return &*e;
        const Entry*& other = e->run ? seen : filed;
        if (!other && !twin(*e)) other = &*e;
    }
    return seen ? seen : filed;
}

// Takes down a car's condition. True when the history changed.
// ponytail: what another stretch of play wrote inside the time this one has covered is dropped, which is wrong if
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
        if (!differs(o->c, e.c) && same_dent(o->dent, e.dent)) return dropped;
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
