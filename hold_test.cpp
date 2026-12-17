// A car asked for is answered, at once, with the stored one of its model.
#include <windows.h>

#include "main.h"
#include "natives.h"

#include "hold.h"
#include "price.h"

#include <cassert>
#include <cstdio>

int main() {
    // The model of a car is its reference's first cell / 0x100; a reference under 0x100 is a car that is gone.
    hold::model_key = [](apphook::Call* c) { *c->ret = c->args[0] >> 8; };
    static Entity written;
    hold::original_write = [](uint64_t, const void* from, uint32_t) -> uint64_t {
        std::memcpy(&written, from, sizeof written);
        return 0;
    };
    alignas(16) static uint8_t task[0x40];
    task[0x12] = 5;
    const uint64_t at = reinterpret_cast<uint64_t>(task);
    const Entity made{0x901, 1}, kept{0x902, 1}, gone{3, 1};
    hold::cars = {{kept, 9, true}};
    hold::on_write(at, &made, sizeof made);  // not asked for
    assert(written == made && hold::arrivals.empty());
    hold::asked[0] = at;
    hold::on_write(at, &made, sizeof made);
    assert(written == kept && !hold::asked[0] && !hold::cars[0].stored);
    assert(hold::arrivals.size() == 1 && hold::arrivals[0].made == made && hold::arrivals[0].old == kept);
    // The one the player sits in is not handed over; nor is one that is gone. The new car is then followed.
    hold::arrivals.clear();
    hold::sat = kept;
    hold::asked[1] = at;
    hold::on_write(at, &made, sizeof made);
    assert(written == made && hold::arrivals.empty() && hold::cars.size() == 2);
    hold::cars = {{gone, 9, true}};
    hold::asked[2] = at;
    hold::on_write(at, &made, sizeof made);
    assert(written == made && hold::arrivals.empty());
    // A garage's create is watched whatever its first number, and the app's; another is not.
    hold::original_create = [](apphook::Call*) {};
    static uint64_t tasked = 0x7777;
    uint64_t args[14] = {0x8ea8fc103c513f9aull};
    apphook::Call create{args, &tasked, 14, 1};
    const auto watched = [&](uint64_t last) {
        for (auto& slot : hold::asked) slot = 0;
        args[13] = last;
        hold::on_create(&create);
        for (auto& slot : hold::asked) {
            if (slot == tasked) return true;
        }
        return false;
    };
    assert(watched(0x8ea8fc1000000afaull) && watched(0xb0fd) && !watched(0x1234));
    // A delete of a followed car is not run and stores it; a release is not run either, and leaves it out.
    static Entity held;
    hold::lettings[0].original = hold::lettings[2].original = [](apphook::Call*) {};
    uint64_t where = reinterpret_cast<uint64_t>(&held);
    apphook::Call let{&where, nullptr, 1, 0};
    hold::cars = {{Entity{0x901, 1}, 9, false}};
    held = Entity{0x901, 1};
    hold::on_let<2>(&let);
    assert(!held.valid() && !hold::cars[0].stored);
    held = Entity{0x901, 1};
    hold::on_let<0>(&let);
    assert(!held.valid() && hold::cars[0].stored);
    // The unnamed one takes the reference itself.
    hold::lettings[4].original = [](apphook::Call*) { assert(false); };
    uint64_t both[2] = {0x901, 1};
    apphook::Call by_value{both, nullptr, 2, 0};
    hold::on_let<4>(&by_value);
    // With the phone out a wreck reads as wholly damaged; a car that runs, and the mod itself, are told the truth.
    static int health = 0x3F800000, died = 0, runs = 1;
    apphook::dead = [](apphook::Call* c) { *c->ret = died; };
    apphook::engine_health = [](apphook::Call* c) { *c->ret = health; };
    apphook::driveable = [](apphook::Call* c) { *c->ret = runs; };
    static uint64_t said, car[2] = {0x901, 1};
    apphook::checks[0].original = [](apphook::Call* c) { *c->ret = 7; };
    apphook::Call read{car, &said, 2, 1};
    const auto reads = [&] { apphook::answer<0>(&read); return said; };
    apphook::phone = true;
    assert(reads() == 7);
    runs = 0;
    assert(reads() == apphook::kWhole);
    runs = 1, died = 1;
    assert(reads() == apphook::kWhole);
    died = 0, health = 0;
    assert(reads() == apphook::kWhole);
    apphook::ours = true;
    assert(reads() == 7);
    apphook::ours = false, apphook::phone = false;
    assert(reads() == 7);
    // Two cars handed back one after the other are both guarded, each for its own time.
    const Entity first{1, 2}, second{3, 4};
    hold::cars = {{first, 0, false, 100, 7}, {second, 0, false, 200, 8}};
    assert(hold::guarded(first, 50) && hold::guarded(second, 50));
    assert(!hold::guarded(first, 150) && hold::guarded(second, 150));
    assert(hold::guarded_skeleton(7, 50) && hold::guarded_skeleton(8, 50) && !hold::guarded_skeleton(0, 50));
    // The game's removal of a followed car is not run; another's is, and the mod's own, and any while loading.
    static int removals = 0;
    hold::original_remove = [](uintptr_t, uint64_t, uint64_t, uint64_t) -> uint64_t { return ++removals, 1; };
    hold::kept[0] = 0x5000;
    hold::on_remove(0x5000, 0, 0, 0);
    assert(removals == 0);
    hold::on_remove(0x6000, 0, 0, 0);
    hold::on_remove(0, 0, 0, 0);
    assert(removals == 2);
    hold::bypass = true;
    hold::on_remove(0x5000, 0, 0, 0);
    hold::bypass = false, hold::loading = true;
    hold::on_remove(0x5000, 0, 0, 0);
    hold::loading = false;
    assert(removals == 4);
    // A stored car of the model is picked before a parked one, a parked one before none.
    const Entity parked{5, 6}, stored{7, 8};
    const std::vector<hold::Car> known = {{stored, 9, true}, {parked, 9, false}};
    const auto all = [](const Entity&) { return true; };
    assert(hold::pick(known, 9, all) == stored);
    assert(hold::pick(known, 9, [&](const Entity& e) { return e != stored; }) == parked);
    assert(!hold::pick(known, 4, all).valid() && !hold::pick(known, 0, all).valid());
    // The card's repair charge: both places are changed, or neither.
    static uint8_t code[price::kRefreshAt + sizeof price::kRefresh + 8];
    std::memcpy(code + 4, price::kFlags, sizeof price::kFlags);
    assert(price::patch(code, sizeof code) == 0 && code[4] == price::kFlags[0]);  // the other place is not there
    uint8_t* const refresh = code + 4 + price::kRefreshAt;
    std::memcpy(refresh, price::kRefresh, sizeof price::kRefresh);
    assert(price::patch(code, sizeof code) == 1);
    assert(std::memcmp(code + 4, price::kFlagsNew, sizeof price::kFlagsNew) == 0);
    assert(std::memcmp(refresh, price::kRefresh + price::kStep, sizeof price::kRefresh - price::kStep) == 0);
    assert(std::memcmp(refresh + sizeof price::kRefresh - price::kStep, price::kRefresh, price::kStep) == 0);
    assert(price::patch(code, sizeof code) == 0 && price::patch(code, 3) == 0);
    std::puts("hold_test: ok");
}
