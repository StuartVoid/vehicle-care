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
    if (saved.destroyed) return out;
    if (keep.damage) {
        if (saved.engine < out.engine - kWorse) out.engine = saved.engine;
        if (saved.body < out.body - kWorse) out.body = saved.body;
        if (saved.tank < out.tank - kWorse) out.tank = saved.tank;
        out.windows |= saved.windows;
        out.tyres |= saved.tyres;
        out.doors |= saved.doors;
    }
    if (keep.fuel && saved.fuel < out.fuel - 0.05f) out.fuel = saved.fuel;
    return out;
}

inline bool differs(const Condition& a, const Condition& b) {
    return std::fabs(a.engine - b.engine) > kWorse || std::fabs(a.body - b.body) > kWorse || std::fabs(a.tank - b.tank) > kWorse ||
           std::fabs(a.fuel - b.fuel) > 0.2f || a.destroyed != b.destroyed || a.windows != b.windows ||
           a.tyres != b.tyres || a.doors != b.doors;
}

// The game scales what a health setter is given (the engine reads 0 from a fifth of the damage), and not by the
// same factor for every part. So: set, look, correct. `given` is the damage last handed to the setter, which gets
// 1 - the damage returned here.
inline float next_damage(float given, float want, float seen) {
    const float wanted = 1 - want, got = 1 - seen;
    if (wanted <= 0) return 0;
    if (given <= 0) return wanted * 0.2f;  // a small first try: overshooting destroys the part
    if (got <= kWorse) return std::min(1.0f, given * 2);
    if (seen <= 0) return given / 2;
    return std::min(1.0f, given * wanted / got);
}

// Whether the car is to be treated as come back to: another one than last time, or moved further than it can
// drive between two looks (a quarter of a second), which is a delivery moving it.
inline bool came_back(bool same_car, float moved_metres) { return !same_car || moved_metres > 50.0f; }

// Whether someone with this heading (degrees, 0 is +y, turning left) faces a point (dx, dy) away, within 60 degrees.
inline bool facing(float heading, float dx, float dy) {
    const float h = heading * 3.14159265f / 180.0f;
    return -std::sin(h) * dx + std::cos(h) * dy > 0.5f * std::hypot(dx, dy);
}

// ---- History --------------------------------------------------------------
// One car (model) keeps its conditions over the game's clock, so that an older save gets the condition
// of its own time. A "run" is one stretch of play between two loads.

struct Entry {
    long long when = 0;  // game clock, seconds
    Condition c;
    uint64_t ref_a = 0, ref_b = 0;  // the car's script reference
    int run = 0;                    // 0: read from the file
};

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
    const Entry* other = nullptr;
    for (auto e = all.rbegin(); e != all.rend(); ++e) {
        if (!past(*e, run, now)) continue;
        if (e->ref_a == a && e->ref_b == b) return &*e;
        if (!other && !twin(*e)) other = &*e;
    }
    return other;
}

// Takes down a car's condition. True when the history changed.
// ponytail: what another stretch of play wrote inside the time this one has covered is dropped, which is wrong if
// that newer save is loaded again; keeping every branch apart would need the game to say which save this is.
inline bool remember(std::vector<Entry>& all, Entry e, Run run, size_t cap = 200) {
    e.run = run.id;
    const size_t before = all.size();
    all.erase(std::remove_if(all.begin(), all.end(),
                             [&](const Entry& o) { return o.run != run.id && o.when > run.from + kSlack && o.when <= e.when; }),
              all.end());
    const bool dropped = all.size() != before;
    for (auto o = all.rbegin(); o != all.rend(); ++o) {
        if (o->ref_a != e.ref_a || o->ref_b != e.ref_b || !past(*o, run, e.when)) continue;
        if (!differs(o->c, e.c)) return dropped;
        if (o->run == run.id && e.when >= o->when && e.when - o->when < kSlack) {
            o->c = e.c;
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

// How much of a delivery's charge to give back so that only the trip is paid. A price below 0 leaves the game's.
inline long long refund(long long charged, long long price) {
    return price < 0 || charged <= price ? 0 : charged - price;
}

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

// Gives back money just taken: to the stacks it came out of, any rest to the first. Returns the first one given to.
inline uint8_t* give_back(const Purse& before, Purse& now, long long amount) {
    uint8_t* to = nullptr;
    for (int i = 0; i < now.n && amount > 0; ++i) {
        for (int j = 0; j < before.n; ++j) {
            if (before.item[j] != now.item[i] || before.count[j] <= now.count[i]) continue;
            const long long back = std::min(before.count[j] - now.count[i], amount);
            now.count[i] += back;
            amount -= back;
            write_count(now.item[i], now.count[i]);
            if (!to) to = now.item[i];
        }
    }
    if (amount > 0 && now.n > 0) write_count(now.item[0], now.count[0] += amount);
    return to;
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
