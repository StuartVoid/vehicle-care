#undef NDEBUG
#include <cassert>
#include <cstdio>

#include "care.h"
#include "items.h"

int main() {
    const Condition saved{0.4f, 0.95f, 0.9f, 12.0f, false};
    const Condition fresh{1, 1, 1, 60.0f, false};
    const Keep both{};

    // Delivered or loaded as new: damage and fuel come back.
    Condition c = restore(fresh, saved, both);
    assert(c.engine == 0.4f && c.body == 0.95f && c.tank == 0.9f && c.fuel == 12.0f);

    // Never healthier than it is: a car that is worse now stays worse. Its tank is the one remembered.
    const Condition worse{0.1f, 0.1f, 0.1f, 1.0f, false};
    c = restore(worse, saved, both);
    assert(c.engine == 0.1f && c.fuel == 12.0f);
    // A full tank saved: the game's three quarters on a car made anew is filled back up (the game's log, 15:19:52).
    c = restore({1, 1, 1, 37.5f, false}, {0.2f, 0.69f, 1, 49.95f, false}, both);
    assert(c.fuel == 49.95f && c.engine == 0.2f);

    // An empty tank stays empty.
    c = restore(fresh, {0.4f, 0.5f, 0.9f, 0.0f, false}, both);
    assert(c.fuel == 0.0f);

    // Destroyed: it comes back as the game gives it, fuel included (its burnt tank is not given back).
    c = restore(fresh, {0, 0, 0, 5.0f, true}, both);
    assert(c.engine == 1 && c.fuel == fresh.fuel);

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

    // Another car of the model: what this start of the game saw beats a newer-looking record read from the file (another branch).
    std::vector<Entry> mixed;
    mixed.push_back({100, saved, 5, 5, 0});   // from the file
    mixed.push_back({150, fresh, 6, 6, 3});   // seen since this start
    mixed.push_back({180, saved, 7, 7, 0});   // from the file, newer
    assert(recall(mixed, Run{3, 200}, 200, 9, 9, none)->c.engine == 1);  // fresh's engine
    assert(recall(mixed, Run{4, 50}, 50, 9, 9, none)->c.engine == 0.4f);  // before it was seen: the file's
    assert(recall(mixed, Run{3, 200}, 200, 7, 7, none)->c.engine == 0.4f);  // the very car still finds its own

    // The history stays short and keeps its oldest and newest.
    std::vector<Entry> long_drive;
    for (int i = 0; i < 500; ++i) {
        remember(long_drive, {i * 100, {1, 1, 1, 500.0f - i, false}, 1, 1}, first, 50);
    }
    assert(long_drive.size() == 50 && long_drive.front().when == 0 && long_drive.back().when == 49900);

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

    // A charge is taken from the named stack first, then the fullest.
    uint8_t stacks[2][0x20] = {};
    const auto held = [&](int i) {
        long long v;
        std::memcpy(&v, stacks[i] + 0x18, 8);
        return v;
    };
    Purse purse;
    purse.n = 2;
    purse.item[0] = stacks[0], purse.item[1] = stacks[1];
    purse.count[0] = 9000, purse.count[1] = 900;
    write_count(stacks[0], 9000);
    write_count(stacks[1], 900);
    take(purse, 1000, stacks[1]);
    assert(held(1) == 0 && held(0) == 8900);

    // Health is set by trial: the game bends the damage handed to it (engine gone at a fifth, body about 1.17).
    for (const float scale : {0.2f, 1.17f, 1.0f}) {
        for (const float want : {0.97f, 0.73f, 0.2f}) {
            Trial trial;
            float seen = 1;
            for (int i = 0; i < 6; ++i) seen = std::max(0.0f, 1 - next_damage(trial, want, seen) / scale);
            assert(std::fabs(seen - want) <= 0.01f);
        }
    }
    // Not in proportion, as the body was in game: proportion alone swings between 0.73 and 0.88 for ever.
    Trial bent;
    float body = 1;
    for (int i = 0; i < 16; ++i) body = 1 - std::min(1.0f, std::max(0.0f, (next_damage(bent, 0.82f, body) - 0.086f) * 2.08f));
    assert(std::fabs(body - 0.82f) <= 0.01f);
    // A car just delivered ignores the setter for a moment: that is not "too little", and doubling on it once took an
    // engine wanted at 0.53 down to 0.06.
    Trial early;
    float engine = 1, lowest = 1;
    for (int i = 0; i < 9; ++i) {
        const float given = next_damage(early, 0.53f, engine);
        if (i >= 2) engine = std::max(0.0f, 1 - given * 2.5f);
        lowest = std::min(lowest, engine);
    }
    assert(std::fabs(engine - 0.53f) <= 0.01f && lowest >= 0.52f);
    // Raised: a car the game hurt a second time is put back to what it was, from reading nothing (engine 0) or a little.
    for (const float scale : {0.2f, 1.17f, 1.0f}) {
        for (const float from : {0.0f, 0.3f}) {
            for (const float want : {0.19f, 0.6f, 0.9f}) {
                Trial raise;
                float now = from;
                for (int i = 0; i < 12; ++i) now = std::max(0.0f, 1 - next_damage(raise, want, now) / scale);
                assert(std::fabs(now - want) <= 0.01f);
            }
        }
    }
    Trial whole{0.05f};
    assert(next_damage(whole, 1.0f, 0.75f) == 0.0f);  // wanted whole again

    // Brought: far from where it was left, or unseen since the load and the phone just used.
    assert(empty_tank(0.0f, 50) && !empty_tank(5.0f, 50));

    // Repaired: whole where it was not a look ago, or broken doors the game has cleared.
    const Condition after_repair{1, 1, 1, 30.0f, false};
    Condition hurt = after_repair;
    hurt.engine = 0.7f;
    assert(repaired(hurt, after_repair) && !repaired(after_repair, after_repair) && !repaired(after_repair, hurt) && !repaired(hurt, hurt));
    Condition no_hood = after_repair;
    no_hood.doors = 16;
    assert(repaired(no_hood, after_repair) && !repaired(after_repair, no_hood));

    // A gas station's repair, as seen in game: the body whole and the hood no longer "broken", the engine still hurt.
    Condition gas_before = after_repair;
    gas_before.engine = 0.85f;
    gas_before.body = 0.75f;
    gas_before.doors = 16;
    Condition gas_after = gas_before;
    gas_after.body = 1;
    gas_after.doors = 0;
    assert(repaired(gas_before, gas_after) && !repaired(gas_after, gas_after));

    // The player's own cars: each once, the oldest giving way.
    OwnCars own;
    own.note(7, 1);
    own.note(7, 1);
    assert(own.a[0] == 7 && own.b[0] == 1 && own.a[1] == 0 && own.next == 1);
    for (int i = 0; i < OwnCars::kMost; ++i) own.note(100 + i, 1);
    assert(own.a[0] == 100 + OwnCars::kMost - 1 && own.a[1] == 100);

    // A dent alone makes a new entry; a wander of a centimetre does not; the newest few different ones are kept.
    {
        const auto shape = [](float v) {
            auto bytes = std::make_shared<std::vector<uint8_t>>(16);
            for (int i = 0; i < 4; ++i) std::memcpy(bytes->data() + i * 4, &v, 4);
            return std::shared_ptr<const std::vector<uint8_t>>(bytes);
        };
        std::vector<Entry> h;
        Run r;
        Entry e{1000, Condition{}, 5, 5};
        assert(remember(h, e, r) && h.size() == 1);
        e.dent = shape(1.0f);
        assert(remember(h, e, r) && h.size() == 1 && h[0].dent);  // same minute: updated in place
        e.when = 5000;
        e.dent = shape(1.01f);
        assert(!remember(h, e, r));  // a wander: nothing changed
        e.dent = shape(2.0f);
        assert(remember(h, e, r) && h.size() == 2);
        for (int i = 0; i < 8; ++i) h.push_back(Entry{6000 + i, Condition{}, 5, 5, 0, shape(10.0f + i)});
        for (Entry& x : h) x.run = r.id;
        trim_dents(h, r.id);
        size_t kept = 0;
        for (const Entry& x : h) kept += x.dent != nullptr;
        assert(kept == 6 && h.back().dent && !h[0].dent);
        // entries holding the same shape share it, and count once
        std::vector<Entry> g;
        const auto one = shape(3.0f);
        for (int i = 0; i < 20; ++i) g.push_back(Entry{7000 + i, Condition{}, 5, 5, 0, one});
        for (Entry& x : g) x.run = r.id;
        trim_dents(g, r.id);
        assert(g[0].dent && g[19].dent);
        // another stretch of play, later on the clock, does not push the present one out
        std::vector<Entry> o;
        for (int i = 0; i < 8; ++i) o.push_back(Entry{9000 + i, Condition{}, 5, 5, r.id + 1, shape(20.0f + i)});
        o.push_back(Entry{100, Condition{}, 5, 5, r.id, shape(40.0f)});
        trim_dents(o, r.id);
        assert(o.back().dent);
    }

    // Two cars of one model, told apart by their items: each gets its own condition, never the other's.
    {
        const auto none = [](const Entry&) { return false; };
        const Run now{5, 100};
        std::vector<Entry> paragons;
        Entry old_one{50, Condition{0.9f, 0.9f, 1, 30, false}, 1, 1};  // from before items were kept
        Entry crashed{60, Condition{0.14f, 0.35f, 1, 36, false}, 2, 2};
        crashed.item = 0xf4db;
        paragons.push_back(old_one);
        paragons.push_back(crashed);
        // The crashed one, made anew with another reference, finds its own by its item.
        assert(recall(paragons, now, 100, 7, 7, none, 0xf4db)->c.engine == 0.14f);
        // The other gets nothing: not the crashed one's, and not the old entry, which may have been either car's.
        assert(recall(paragons, now, 100, 8, 8, none, 0x6bbb) == nullptr);
        // Once the other has one of its own, that is what it gets.
        Entry other{70, Condition{1, 0.8f, 1, 20, false}, 3, 3};
        other.item = 0x6bbb;
        paragons.push_back(other);
        assert(recall(paragons, now, 100, 8, 8, none, 0x6bbb)->c.body == 0.8f);
        assert(recall(paragons, now, 100, 7, 7, none, 0xf4db)->c.engine == 0.14f);
        // An entry without an item is not a car with one's: it may be a stranger's car of the model, taken for a drive.
        std::vector<Entry> single{old_one};
        assert(recall(single, now, 100, 9, 9, none, 0x1234) == nullptr);
        assert(recall(single, now, 100, 9, 9, none, 0x1234, true) == nullptr);
        // Its item not known yet: as before, by reference, else the model's newest.
        assert(recall(paragons, now, 100, 2, 2, none)->c.engine == 0.14f);
        // remember() gives an entry of this run its car's item once known.
        std::vector<Entry> h;
        remember(h, Entry{80, Condition{0.5f, 0.5f, 1, 10, false}, 4, 4}, now);
        Entry named{81, Condition{0.5f, 0.5f, 1, 10, false}, 4, 4};
        named.item = 0xabc;
        assert(remember(h, named, now) && h.size() == 1 && h[0].item == 0xabc);
    }

    // Which of two Paragons a request is for: the newest lookup of a Paragon-kind item before it (from the game's log).
    {
        const uint64_t paragon = 0xd97cb42a0c5cc67dull, other = 0x10b562dec1e138aaull;
        const uint64_t p1 = 0xf4db57d457aadc7full, p2 = 0x6bbb1a9104a14b72ull;
        const std::map<uint32_t, uint64_t> kinds{{0xb96cacea, paragon}, {0x8c1c772f, other}};
        // The app's list (both, the other last), the car pressed, then the parts and other cars.
        const std::vector<items::Look> asked_p1{{1000, p2, 0xb96cacea}, {1900, p1, 0xb96cacea}, {1950, 0x90fb1d6557aadc7full, 0x01c675fb},
                                                {2000, p1, 0xb96cacea}, {2010, 0xdaa51a0257aadc7full, 0x8c1c772f}};
        assert(items::wanted(asked_p1, 2050, paragon, kinds) == p1);
        const std::vector<items::Look> asked_p2{{1500, p1, 0xb96cacea}, {1990, p2, 0xb96cacea}, {2010, 0xdaa51a0257aadc7full, 0x8c1c772f}};
        assert(items::wanted(asked_p2, 2050, paragon, kinds) == p2);
        // Another model's request is not taken for a Paragon, nor a lookup too old, nor one after the request.
        assert(items::wanted(asked_p2, 2050, other, kinds) == 0xdaa51a0257aadc7full);
        assert(items::wanted(asked_p2, 5000, paragon, kinds) == 0);
        assert(items::wanted(asked_p2, 1000, paragon, kinds) == 0);
        // A delivery of p1, then the garage taking p2, the car the player had: p1 was looked up last, but it is the car
        // just delivered, so the garage's request is for p2 (from the game's log, 13:01:43).
        const std::vector<items::Look> garage{{1500, p2, 0xb96cacea}, {1900, p1, 0xb96cacea}, {1990, p1, 0xb96cacea}};
        assert(items::wanted(garage, 2050, paragon, kinds) == p1);
        assert(items::wanted(garage, 2050, paragon, kinds, {p1}) == p2);
        // A model whose kind is not known yet: the request does not say.
        assert(items::wanted(asked_p2, 2050, 0x1234, kinds) == 0);
    }

    // Saves: each loads with its own cars; one the mod never saw written loads with none.
    {
        const auto none = [](const Entry&) { return false; };
        const uint64_t blue = 0x6bbb1a9104a14b72ull, brown = 0xf4db57d457aadc7full, paragon = 0xd97cb42a0c5cc67dull;
        std::map<uint64_t, std::vector<Entry>> hist;
        Run r{2, 1000};
        Entry e{1000, fresh, 1, 1, 0, nullptr, blue};
        remember(hist[paragon], e, r);
        Entry b{1010, saved, 2, 2, 0, nullptr, brown};
        remember(hist[paragon], b, r);
        std::vector<Snap> snaps;
        keep_snap(snaps, snapshot(hist, r, 1020, 100, 100, 10));  // "10 AM": blue whole, brown hurt
        Entry crashed{4600, {0.1f, 0.3f, 0.9f, 20.0f, false}, 1, 1, 0, nullptr, blue};
        remember(hist[paragon], crashed, r);
        keep_snap(snaps, snapshot(hist, r, 4620, 100, 100, 10));  // "11 AM", same spot: blue crashed
        assert(snaps.size() == 2 && snaps[1].cars[paragon].size() == 2);

        // The 10 AM save: blue comes whole, brown hurt.
        const int ten = match(snaps, 1020, 101, 100, 10);
        assert(ten == 0);
        auto base = base_of(snaps[ten], 1020);
        Run loaded{3, 1020};
        assert(recall(base[paragon], loaded, 1020, 7, 7, none, blue)->c.engine == 1);
        assert(recall(base[paragon], loaded, 1020, 8, 8, none, brown)->c.engine == 0.4f);
        // The 11 AM save: blue crashed. The clock may run on a little before the load is seen.
        const int eleven = match(snaps, 4700, 100, 100, 10);
        assert(eleven == 1);
        base = base_of(snaps[eleven], 4700);
        assert(recall(base[paragon], Run{4, 4700}, 4700, 7, 7, none, blue)->c.engine == 0.1f);
        // A save made elsewhere, or at another time (made without the mod): nothing.
        assert(match(snaps, 1020, 900, 100, 10) == -1);
        assert(match(snaps, 9000, 100, 100, 10) == -1);
        // The same save made again: one kept, the newer.
        keep_snap(snaps, snapshot(hist, r, 4620, 102, 100, 10));
        assert(snaps.size() == 2);
        // A later stretch of play's entries are not in a save made before them.
        Entry later{9000, worse, 1, 1, 9, nullptr, blue};
        hist[paragon].push_back(later);
        assert(snapshot(hist, Run{2, 1000}, 4620, 0, 0, 0).cars[paragon].size() == 2);
        for (const Entry& x : snapshot(hist, Run{2, 1000}, 4620, 0, 0, 0).cars[paragon]) assert(x.when != 9000);
    }

    // Known by the save file the game read: that save's, even when the game puts the player elsewhere; a file the mod
    // never saw written gets nothing, whatever the spot.
    {
        std::vector<Snap> snaps;
        Snap a;
        a.file = "SARC0000~f3\\v17", a.clock = 100, a.x = 0;
        keep_snap(snaps, a);
        Snap b = a;
        b.file = "SARC0000~f3\\v18", b.x = 200;
        keep_snap(snaps, b);
        assert(match(snaps, 100, 90, 0, 0, "SARC0000~f3\\v18") == 1);
        assert(match(snaps, 100, 0, 0, 0, "SARC0000~f3\\v19") == -1);
        assert(match(snaps, 100, 0, 0, 0) == 0);
        keep_snap(snaps, b);  // the same file again: one kept
        assert(snaps.size() == 2);
    }

    // The app's request names its car by reading it twice at one moment (the game's log, 14:15:07: brown asked for, blue
    // read last). R brown, B blue, o another model's car.
    {
        const uint64_t paragon = 0xd97cb42a0c5cc67dull, R = 0xf4db57d457aadc7full, B = 0x6bbb1a9104a14b72ull, o = 0x15d622ed57aadc7full;
        const std::map<uint32_t, uint64_t> kinds{{0xb96cacea, paragon}, {0xeef17f72, 0xab50f48174204e80ull}};
        std::vector<items::Look> l;
        const auto at = [&](uint64_t t, std::initializer_list<uint64_t> ids) {
            for (uint64_t id : ids) l.push_back({t, id, id == o ? 0xeef17f72u : 0xb96cacea});
        };
        at(937, {o, B, R, o, B, R, R});
        at(969, {R, R});
        at(1000, {R, o, B, R, R, R, o, B, B, B});
        assert(items::wanted(l, 1000, paragon, kinds) == B);  // the newest: wrong
        assert(items::paired(l, 1000, paragon, kinds) == R);
        l.clear();
        at(922, {R, B});
        at(953, {B, B});
        at(985, {B, R, B, B, B, R, R});
        at(1000, {R});
        assert(items::paired(l, 1000, paragon, kinds) == B);
        assert(items::paired(l, 1000, paragon, kinds, {B}) == 0);
        l.clear();
        at(1000, {B, B, R, B});  // no pair: not told
        assert(items::paired(l, 1000, paragon, kinds) == 0);
        l.clear();  // 16:24:08: the asked-for car read twice with another model's item in the same moment
        at(968, {R, R});
        at(990, {R, o, B});
        at(1000, {B, B, o});
        assert(items::paired(l, 1000, paragon, kinds) == B);
    }

    std::puts("care_test: ok");
    return 0;
}
