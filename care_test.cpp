#undef NDEBUG
#include <cassert>
#include <cstdio>

#include "care.h"

int main() {
    const Condition saved{0.4f, 0.95f, 0.9f, 12.0f, false};
    const Condition fresh{1, 1, 1, 60.0f, false};
    const Keep both{};

    // Delivered or loaded as new: damage and fuel come back.
    Condition c = restore(fresh, saved, both);
    assert(c.engine == 0.4f && c.body == 0.95f && c.tank == 0.9f && c.fuel == 12.0f);

    // Never more than it has: a car that is worse now stays worse.
    const Condition worse{0.1f, 0.1f, 0.1f, 1.0f, false};
    c = restore(worse, saved, both);
    assert(c.engine == 0.1f && c.fuel == 1.0f);

    // An empty tank stays empty.
    c = restore(fresh, {0.4f, 0.5f, 0.9f, 0.0f, false}, both);
    assert(c.fuel == 0.0f);

    // Destroyed: it comes back as the game gives it (Scooter Bros repaired it).
    c = restore(fresh, {0, 0, 0, 5.0f, true}, both);
    assert(c.engine == 1 && c.fuel == 60.0f);

    // Each half can be switched off.
    c = restore(fresh, saved, {false, true});
    assert(c.engine == 1 && c.fuel == 12.0f);
    c = restore(fresh, saved, {true, false});
    assert(c.engine == 0.4f && c.fuel == 60.0f);

    // Same car driving on is not a return; a new one or a jump is.
    assert(!came_back(true, 22.0f));
    assert(came_back(true, 300.0f));
    assert(came_back(false, 0.0f));

    // Glass, tyres and doors stay broken; the game may break more.
    Condition broken = saved;
    broken.windows = 3, broken.tyres = 2, broken.doors = 1;
    Condition mended = fresh;
    mended.windows = 4;
    c = restore(mended, broken, both);
    assert(c.windows == 7 && c.tyres == 2 && c.doors == 1);
    assert(differs(c, mended));

    // History over the game's clock: an older save gets the condition of its own time.
    const auto none = [](const Entry&) { return false; };
    std::vector<Entry> cars;
    const Run first{1, 0};
    assert(remember(cars, {1000, fresh, 1, 1}, first));
    assert(remember(cars, {5000, saved, 1, 1}, first));
    assert(!remember(cars, {6000, saved, 1, 1}, first));  // nothing new
    const Run older{2, 1200};                              // loaded a save from before the crash
    assert(recall(cars, older, 1200, 9, 9, none)->c.engine == 1);
    const Run newer{3, 7000};
    assert(recall(cars, newer, 7000, 9, 9, none)->c.engine == 0.4f);
    assert(recall(cars, Run{4, 10}, 10, 9, 9, none) == nullptr);  // a save from before the car was ever seen

    // Reload and play on: what the abandoned stretch wrote does not come back.
    assert(remember(cars, {5500, fresh, 1, 1}, older));
    assert(recall(cars, older, 5600, 1, 1, none)->c.engine == 1);

    // Two alike: each car's reference finds its own, and a twin still out there is not borrowed from.
    std::vector<Entry> twins;
    remember(twins, {100, saved, 1, 1}, first);
    remember(twins, {200, fresh, 2, 2}, first);
    assert(recall(twins, first, 300, 1, 1, none)->c.engine == 0.4f);
    assert(recall(twins, first, 300, 3, 3, [](const Entry& e) { return e.ref_a == 2; })->c.engine == 0.4f);
    assert(recall(twins, first, 300, 3, 3, [](const Entry&) { return true; }) == nullptr);

    // The history stays short and keeps its oldest and newest.
    std::vector<Entry> long_drive;
    for (int i = 0; i < 500; ++i) {
        remember(long_drive, {i * 100, {1, 1, 1, 500.0f - i, false}, 1, 1}, first, 50);
    }
    assert(long_drive.size() == 50 && long_drive.front().when == 0 && long_drive.back().when == 49900);

    // Only the trip is paid; a cheaper charge and an unset price are left alone.
    assert(refund(900, 100) == 800);
    assert(refund(60, 100) == 0);
    assert(refund(900, -1) == 0);
    assert(refund(900, 0) == 900);

    // The item table is walked over its groups, skipping empty slots.
    uint8_t items[3][8] = {};
    std::vector<uint8_t> groups(2 * 0x190, 0x80);
    const auto put = [&](int group, int slot, uint8_t* item) {
        groups[group * 0x190 + slot] = 0x11;
        std::memcpy(&groups[group * 0x190 + 0x10 + slot * 24 + 0x10], &item, 8);
    };
    put(0, 0, items[0]);
    put(0, 15, items[1]);
    put(1, 7, items[2]);
    uint8_t table[16] = {};
    const uint32_t count = 2;
    const uint8_t* data = groups.data();
    std::memcpy(table, &count, 4);
    std::memcpy(table + 8, &data, 8);
    std::vector<uint8_t*> found;
    each_item(table, [&](uint8_t* item) { found.push_back(item); });
    assert(found.size() == 3 && found[0] == items[0] && found[1] == items[1] && found[2] == items[2]);

    // A charge goes back to the stacks it came out of; a later bill is taken from the same one first.
    uint8_t stacks[2][0x20] = {};
    const auto held = [&](int i) {
        long long v;
        std::memcpy(&v, stacks[i] + 0x18, 8);
        return v;
    };
    Purse before;
    before.n = 2;
    before.item[0] = stacks[0], before.item[1] = stacks[1];
    before.count[0] = 9000, before.count[1] = 1000;
    Purse after = before;
    after.count[1] = 100;  // 900 paid out of the small stack
    write_count(stacks[0], 9000);
    write_count(stacks[1], 100);
    assert(give_back(before, after, 800) == stacks[1] && held(1) == 900 && held(0) == 9000);
    take(after, 1000, stacks[1]);
    assert(held(1) == 0 && held(0) == 8900);

    // Health is set by trial: the game scales the damage handed to it (engine gone at a fifth, body about 1.17).
    for (const float scale : {0.2f, 1.17f, 1.0f}) {
        for (const float want : {0.97f, 0.73f, 0.2f}) {
            float given = 0, seen = 1;
            for (int i = 0; i < 3; ++i) {
                given = next_damage(given, want, seen);
                seen = std::max(0.0f, 1 - given / scale);
                assert(seen >= want - kWorse);  // never worse than wanted on the way there
            }
            assert(std::fabs(seen - want) <= 0.01f);
        }
    }
    assert(next_damage(0.1f, 0.5f, 1.0f) == 0.2f);   // nothing happened: more
    assert(next_damage(0.4f, 0.5f, 0.0f) == 0.2f);   // destroyed: less
    assert(next_damage(0.05f, 1.0f, 0.75f) == 0.0f);  // wanted whole again

    // Pouring needs the car in front.
    assert(facing(0, 0, 2) && !facing(0, 0, -2) && !facing(0, 2, 0));
    assert(facing(90, -2, 0) && facing(180, 0, -2) && facing(270, 2, 0.5f));

    std::puts("care_test: ok");
    return 0;
}
