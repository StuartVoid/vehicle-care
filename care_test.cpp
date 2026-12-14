#undef NDEBUG
#include <cassert>
#include <cstdio>

#include "care.h"

int main() {
    const Condition saved{400, 500, 900, 12.0f, false};
    const Condition fresh{1000, 1000, 1000, 60.0f, false};
    const Keep both{};

    // Delivered or loaded as new: damage and fuel come back.
    Condition c = restore(fresh, saved, both);
    assert(c.engine == 400 && c.body == 500 && c.tank == 900 && c.fuel == 12.0f);

    // Never more than it has: a car that is worse now stays worse.
    const Condition worse{100, 100, 100, 1.0f, false};
    c = restore(worse, saved, both);
    assert(c.engine == 100 && c.fuel == 1.0f);

    // An empty tank stays empty.
    c = restore(fresh, {400, 500, 900, 0.0f, false}, both);
    assert(c.fuel == 0.0f);

    // Destroyed: it comes back as the game gives it (Scooter Bros repaired it).
    c = restore(fresh, {0, 0, 0, 5.0f, true}, both);
    assert(c.engine == 1000 && c.fuel == 60.0f);

    // Each half can be switched off.
    c = restore(fresh, saved, {false, true});
    assert(c.engine == 1000 && c.fuel == 12.0f);
    c = restore(fresh, saved, {true, false});
    assert(c.engine == 400 && c.fuel == 60.0f);

    // Same car driving on is not a return; a new one or a jump is.
    assert(!came_back(true, 22.0f));
    assert(came_back(true, 300.0f));
    assert(came_back(false, 0.0f));

    std::puts("care_test: ok");
    return 0;
}
