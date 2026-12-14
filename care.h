// Vehicle care: the rule for what a car's condition may do, kept apart from the game so it can be tested.
//
// While the player stays with a car, whatever happens to it is taken as it comes (damage, a gas station, a body
// shop) and remembered. When the car is come back to as a new one (a delivery, a loaded save, another car in
// between) it gets back no more than what was remembered. A car that was destroyed comes back as the game gives it.
#pragma once

struct Condition {
    float engine = 0, body = 0, tank = 0;  // health, 1000 is new
    float fuel = 0;                        // the game's own units
    bool destroyed = false;
};

struct Keep {
    bool damage = true, fuel = true;
};

// What the car should have now, given what was remembered of it.
inline Condition restore(const Condition& now, const Condition& saved, Keep keep) {
    Condition out = now;
    if (saved.destroyed) return out;
    if (keep.damage) {
        if (saved.engine < out.engine - 0.5f) out.engine = saved.engine;
        if (saved.body < out.body - 0.5f) out.body = saved.body;
        if (saved.tank < out.tank - 0.5f) out.tank = saved.tank;
    }
    if (keep.fuel && saved.fuel < out.fuel - 0.05f) out.fuel = saved.fuel;
    return out;
}

// Whether the car is to be treated as come back to: another one than last time, or moved further than it can
// drive between two looks (a quarter of a second), which is a delivery moving it.
inline bool came_back(bool same_car, float moved_metres) { return !same_car || moved_metres > 50.0f; }
