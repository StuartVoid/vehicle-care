// A wrecked car's repair costs the most it can. The delivery app's card works the fee out from four damage readings,
// which stay low on a burnt car, so with the phone out a wreck reads as wholly damaged. Only a wreck: every other car,
// and the mod's own reads (`ours`), get the truth.
#pragma once
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>

#include "MinHook.h"
#include "care.h"

namespace apphook {

struct Call {
    uint64_t* args;
    uint64_t* ret;
    int32_t argc, retc;
};
using Handler = void (*)(Call*);

inline bool ours = false;
inline bool phone = false;  // the player has the phone out, or had it a moment ago
// GET_VEHICLE_ENGINE_HEALTH and IS_ENTITY_DEAD, never hooked. (A car in water loses its engine there: no rule of its own.)
inline Handler engine_health, dead;
inline void (*note)(const char* line) = nullptr;

constexpr uint64_t kWhole = 0x3F800000;  // 1.0f
struct Check {
    uint64_t id;
    Handler original;
};
inline Check checks[] = {{0xC26C7E69CF94CBB1ull, nullptr},   // _GET_VEHICLE_ENGINE_DAMAGE_LEVEL
                         {0xC2A9EC39C422A806ull, nullptr},   // _GET_VEHICLE_BODY_DAMAGE_LEVEL
                         {0xB682036E53B403BEull, nullptr},   // an unnamed damage amount, the one that weighs most
                         {0x93C629215C54A852ull, nullptr}};  // _GET_VEHICLE_PART_GROUP_DAMAGE
constexpr int kChecks = static_cast<int>(sizeof checks / sizeof checks[0]);

template <class T>
T read(const uint8_t* at) {
    T value;
    std::memcpy(&value, at, sizeof value);
    return value;
}

// The handler of a native, found by how the game registers each: a function that tests a flag and, on one branch,
// loads the native's id. The same search as prone-firing's. SEH, so no objects with destructors in here.
inline void* find(const uint8_t* base, uint64_t wanted) {
    void* out = nullptr;
    int found = 0;
    __try {
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + read<uint32_t>(base + 0x3c));
        const uint32_t image = nt->OptionalHeader.SizeOfImage;
        const IMAGE_DATA_DIRECTORY functions = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
        for (uint32_t e = 0; e + 12 <= functions.Size; e += 12) {
            const uint32_t begin = read<uint32_t>(base + functions.VirtualAddress + e);
            const uint32_t end = read<uint32_t>(base + functions.VirtualAddress + e + 4);
            if (end > image || end < begin + 0x10) continue;
            const uint8_t* f = base + begin;
            const uint32_t size = end - begin < 0x50 ? end - begin : 0x50;
            uint32_t q = 0;
            while (q + 4 <= size && read<uint32_t>(f + q) != 0x00107983) ++q;  // cmp dword [rcx+10h], 0
            if (q + 4 > size) continue;
            int64_t target = -1;
            for (uint32_t k = q + 4; k < q + 16 && k + 6 < size; ++k) {
                if (f[k] == 0x78) {  // js rel8
                    target = static_cast<int64_t>(begin) + k + 2 + static_cast<int8_t>(f[k + 1]);
                    break;
                }
                if (f[k] == 0x0f && f[k + 1] == 0x88) {  // js rel32
                    target = static_cast<int64_t>(begin) + k + 6 + read<int32_t>(f + k + 2);
                    break;
                }
            }
            if (target < 0 || target + 24 > image) continue;
            const uint8_t* t = base + target;
            for (int k = 0; k < 14; ++k) {
                if ((t[k] != 0x48 && t[k] != 0x49) || t[k + 1] < 0xb8 || t[k + 1] > 0xbf) continue;
                if (read<uint64_t>(t + k + 2) == wanted) out = found++ ? nullptr : const_cast<uint8_t*>(f);
                break;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out = nullptr;
    }
    return out;
}

// A car's reference is the two cells at `car`.
inline bool wrecked(const uint64_t* car) {
    uint64_t args[4] = {car[0], car[1], 0, 0}, said[4] = {};
    const auto ask = [&](Handler native, int argc) {
        args[0] = car[0], args[1] = car[1], args[2] = args[3] = 0, said[0] = 0;
        Call asking{args, said, argc, 1};
        native(&asking);
        return static_cast<uint32_t>(said[0]);
    };
    if (!dead || !engine_health) return false;
    if (ask(dead, 2) & 0xFF) return true;
    const uint32_t bits = ask(engine_health, 2);
    float health = 0;
    std::memcpy(&health, &bits, sizeof health);
    return health <= 0;
}

template <int I>
void answer(Call* call) {
    // Read before the call: a native may answer into its own arguments.
    const bool asked = !ours && phone && call->argc >= 2;
    const uint64_t car[2] = {asked ? call->args[0] : 0, asked ? call->args[1] : 0};
    checks[I].original(call);
    if (!asked || !car[0] || !call->ret || !wrecked(car)) return;
    *call->ret = kWhole;
    static uint64_t told = 0;
    if (note && told != car[1]) {
        told = car[1];
        note("price: a wreck reads as wholly damaged");
    }
}

// ---- An empty tank is no wreck ----------------------------------------------
// The game says a car with no fuel is not driveable, and the app and the map take that for a wreck (a repair at the
// full fee, and the mark stays after the tank is filled). A car whose engine and body are whole, and whose only fault is
// the empty tank, is driveable as far as every script is concerned; it still does not start without fuel.
inline Handler petrol;  // _GET_VEHICLE_PETROL_CAPACITY_AND_LEVEL
inline Handler driveable_original;

// -1: the tank cannot be read (the car is not loaded, as one far away is not); 0: not empty; 1: empty.
inline int tank_read(const uint64_t* car) {
    if (!petrol) return -1;
    float capacity = 0, level = 1;
    uint64_t args[4] = {car[0], car[1], reinterpret_cast<uint64_t>(&capacity), reinterpret_cast<uint64_t>(&level)}, said[4] = {};
    Call asking{args, said, 4, 0};
    petrol(&asking);
    if (capacity <= 0) return -1;
    return level <= capacity * 0.01f ? 1 : 0;  // as care.h empty_tank: the mod keeps a sliver, never nothing
}
inline bool tank_empty(const uint64_t* car) { return tank_read(car) == 1; }

inline void driveable(Call* call) {
    // Read before the call: a native may answer into its own arguments.
    // Only while the phone is out: the app asks (car, true, true), other scripts have their own reasons to ask.
    const bool plain = !ours && phone && call->argc >= 4 && call->ret;
    const uint64_t car[2] = {plain ? call->args[0] : 0, plain ? call->args[1] : 0};
    const uint64_t second = plain ? call->args[2] : 0, third = plain ? call->args[3] : 0;
    driveable_original(call);
    if (!plain || !car[0] || (second & 0xFF) != 1 || (third & 0xFF) != 1 || (*call->ret & 0xFF) != 0) return;
    const bool broken = wrecked(car), empty = tank_empty(car);
    if (broken || !empty) return;
    *call->ret = 1;
}

template <int... I>
int hook_checks(const uint8_t* base, std::integer_sequence<int, I...>) {
    void (*const hooks[])(Call*) = {&answer<I>...};
    int hooked = 0;
    for (int i = 0; i < kChecks; ++i) {
        void* at = find(base, checks[i].id);
        if (at && MH_CreateHook(at, reinterpret_cast<void*>(hooks[i]), reinterpret_cast<void**>(&checks[i].original)) == MH_OK &&
            MH_EnableHook(at) == MH_OK) {
            ++hooked;
        }
    }
    return hooked;
}

// ---- The card's Refuel ---------------------------------------------------------------
// The card script (see refuel_code.h) is laid so that its button label and its fuel charge are asked of this plugin: a call
// of a native the script never uses that way (_SUBMIT_SCRIPT_EVENT), with a fourth argument that marks it. The answers are
// the game's own: a label hash its text table holds ("Refuel"), and a charge the card adds to the price as it does a repair.
inline Handler submit_original;
inline int refuel_price = 10;  // what the card charges for a tenth of a tank (an empty one, or a wreck's); 0: nothing
constexpr uint32_t kMagicLabel = 0x56434C42, kMagicPrice = 0x56435052;
constexpr uint32_t kRepair = 0xFD836D68, kRequest = 0x1A1A818D, kRetrieve = 0x71B37D8B, kRefuel = 0xE809FC38;

inline bool copy_bytes(const void* from, uint8_t* to, size_t n) {
    __try {
        std::memcpy(to, from, n);
        return true;
    } __except (1) {
        return false;
    }
}

// An empty tank that is the car's only fault: the app offers to fill it.
// The car the player sits in is not offered the app's fuel (the game does not deliver a car you are in), set by the mod's pass.
inline volatile uint64_t seated[2] = {};
// The mod's pass notes whether the car it follows has an empty tank, so the card can still say Refuel for it once it is far away
// and not loaded (its tank cannot be read then).
struct Known {
    volatile uint64_t a = 0, b = 0;
    volatile bool empty = false;
};
inline Known known[8];
inline void know(uint64_t a, uint64_t b, bool empty) {
    int spare = -1;
    for (int i = 0; i < 8; ++i) {
        if (known[i].a == a && known[i].b == b) {
            known[i].empty = empty;
            return;
        }
        if (!known[i].a && spare < 0) spare = i;
    }
    static int next = 0;
    const int at = spare >= 0 ? spare : next++ % 8;
    known[at].empty = empty, known[at].a = a, known[at].b = b;
}
// The car whose Refuel card was last shown, and until when a request for fuel is waiting to be filled (the mod's pass does it).
inline volatile uint64_t refuel_ref[2] = {};
inline volatile ULONGLONG fuel_due = 0;
// A stored car handed to a script (hold.h): it is the same car, yet the game has a hand in its tank again, so the mod's pass treats it as come back.
inline volatile uint64_t handed[2] = {};
inline volatile ULONGLONG handed_at = 0;
inline Handler exists;  // DOES_ENTITY_EXIST, never hooked
inline bool there(const uint64_t* car) {
    if (!exists || !car[0]) return false;
    uint64_t args[2] = {car[0], car[1]}, said[2] = {};
    Call asking{args, said, 2, 1};
    exists(&asking);
    return (said[0] & 0xFF) != 0;
}
inline bool wants_fuel(const uint64_t* car) {
    // A car the game has deleted is not read at all: its natives do not all bear a reference that is no longer there.
    if (!there(car) || (car[0] == seated[0] && car[1] == seated[1]) || wrecked(car)) return false;
    const int read = tank_read(car);
    if (read >= 0) return read == 1;
    bool remembered = false;
    for (const Known& k : known) remembered = remembered || (k.a == car[0] && k.b == car[1] && k.empty);
    return remembered;
}

// A refuel near the player costs only the fuel: the card's base rate ($100 for the trip) is left out while the delivery fee is
// nothing. The script sets the rate when the card starts and never again, so what was there is kept and put back as soon as the card
// is anything else (or the car is far). `self` is the card object, its rate at +0x15C, its delivery fee at +0x128.
inline bool put_i32(uint8_t* at, int32_t value) {
    __try {
        std::memcpy(at, &value, 4);
        return true;
    } __except (1) {
        return false;
    }
}
inline void tune_rate(uint8_t* self, bool refuel) {
    static struct {
        const uint8_t* card;
        int32_t rate;
    } kept[16];
    int32_t rate = 0, fee = 1;
    if (!copy_bytes(self + 0x15C, reinterpret_cast<uint8_t*>(&rate), 4) || !copy_bytes(self + 0x128, reinterpret_cast<uint8_t*>(&fee), 4)) return;
    int slot = -1, spare = -1;
    for (int i = 0; i < 16; ++i) {
        if (kept[i].card == self) slot = i;
        if (!kept[i].card && spare < 0) spare = i;
    }
    if (refuel && fee == 0) {
        if (rate == 0) return;
        if (slot < 0) slot = spare;
        if (slot < 0) return;  // no room to remember it: leave the price as the game has it
        kept[slot] = {self, rate};
        put_i32(self + 0x15C, 0);
    } else if (slot >= 0) {
        if (rate == 0) put_i32(self + 0x15C, kept[slot].rate);
        kept[slot].card = nullptr;
    }
}

// Far away the card has no car (the mod keeps it hidden in storage, the game thinks it gone). The card's entry (its first number,
// at +0xD0) is linked to the car while the card has it, and the link answers when it does not.
struct Link {
    int32_t entry;
    uint64_t a, b;
};
inline Link links[16];
inline void card_car(const uint64_t* given, const uint8_t* self, uint64_t* car) {
    car[0] = given[0], car[1] = given[1];
    int32_t entry = 0;
    if (!copy_bytes(self + 0xD0, reinterpret_cast<uint8_t*>(&entry), 4) || entry == 0 || entry == -1) return;
    static int next = 0;
    if (car[0]) {
        for (auto& l : links) {
            if (l.entry == entry) {
                l.a = car[0], l.b = car[1];
                return;
            }
        }
        links[next++ % 16] = {entry, car[0], car[1]};
        return;
    }
    for (const auto& l : links) {
        if (l.entry == entry && l.a) {
            const uint64_t linked[2] = {l.a, l.b};
            if (!there(linked)) return;
            car[0] = l.a, car[1] = l.b;
            static int told = 0;
            if (note && told < 6) {
                ++told;
                char line[96];
                std::snprintf(line, sizeof line, "app: the card has no car; its entry %d is car %llx", entry, l.b);
                note(line);
            }
            return;
        }
    }
}

// The card is a wreck's (its record's wreck flags), which the game repairs.
inline bool card_broken(const uint8_t* self) {
    uint8_t rec[0x10];
    return copy_bytes(self + 0xD0, rec, sizeof rec) && (rec[0xB] || rec[0xC]);
}

// The card's label for the button (the card object `self`: its record at +0xD0, its cost at +0x120, its distance at +0x124).
inline uint32_t label(const uint64_t* car, const uint8_t* self) {
    uint8_t rec[0x40];
    int32_t cost = 0, within = 0;
    if (!copy_bytes(self + 0xD0, rec, sizeof rec) || !copy_bytes(self + 0x120, reinterpret_cast<uint8_t*>(&cost), 4) ||
        !copy_bytes(self + 0x124, reinterpret_cast<uint8_t*>(&within), 4)) {
        return kRequest;
    }
    if (rec[0x14]) return kRetrieve;
    const bool broken = rec[0xB] || rec[0xC];
    if (!broken && cost > 0 && wants_fuel(car)) return kRefuel;
    return within < 100 && (broken || cost > 0) ? kRepair : kRequest;
}

// The card's line under the price says "for repairs". For a fuel charge it must say fuel, and no label of the game's says that,
// so two labels nothing shows (placeholders: "Robbery Tip TBD", a magazine's "BODY COPY") are given the wording: the live text
// table's entry for each label points at a string, and that pointer is turned to one of ours. The card's text call is then made
// with these labels in place of its own while the card is a refuel one.
struct Words {
    uint32_t label, record;  // the label's hash; its record's offset in the text table
    const char* was;         // how its text begins, to be sure it is the right entry
    const char* now;         // the wording the entry holds: `fuel` or `wreck`
    uint64_t* pointer;       // where the entry holds its string's address, once found
    uint64_t kept;
    const char* fuel;        // an empty tank's card
    const char* wreck;       // a wreck's card: its repair brings a tenth of a tank too
};
// A wreck's near line: the game gives it the repairs only, so the base rate (read off the card) is written in when the card asks
// for its label.
inline char near_wreck[96] = "~2$~ for repairs, 10% of fuel included, plus the base rate.";
inline Words words[2] = {{0xB116B71D, 0xE45A0, "Robbery Tip TBD", "~2$~ for 10% of fuel.", nullptr, 0, "~2$~ for 10% of fuel.",
                          near_wreck},
                         {0xE12FBBE2, 0x106F00, "AMERICA'S FITTEST", "~1$~ base rate, plus ~2$~ for 10% of fuel and delivery distance.",
                          nullptr, 0, "~1$~ base rate, plus ~2$~ for 10% of fuel and delivery distance.",
                          "~1$~ base rate, plus ~2$~ for repairs and delivery distance, 10% of fuel included."}};
constexpr uintptr_t kTextTable = 0x1840400000;
constexpr uint32_t kNearText = 0xB116B71D, kFarText = 0xE12FBBE2, kNearRepairs = 0xA0CD84EE, kFarRepairs = 0x4B9876E3;
inline bool refuel_card = false;  // the card whose button was last asked for is a refuel one
inline bool wreck_card = false;   // or a wreck's, whose repair brings a tenth of a tank
inline Handler text_original;

inline bool lay_words(Words& w) {
    if (w.pointer) {
        uint64_t holds = 0;
        if (copy_bytes(w.pointer, reinterpret_cast<uint8_t*>(&holds), 8) && holds == reinterpret_cast<uint64_t>(w.now)) return true;
        w.pointer = nullptr;  // the table was made anew: found again below
    }
    uint64_t record[2] = {}, entry[2] = {};
    char text[32] = {};
    if (!copy_bytes(reinterpret_cast<const void*>(kTextTable + w.record), reinterpret_cast<uint8_t*>(record), 16)) return false;
    if (static_cast<uint32_t>(record[0]) != w.label || !record[1]) return false;
    if (!copy_bytes(reinterpret_cast<const void*>(record[1]), reinterpret_cast<uint8_t*>(entry), 16) || !entry[1]) return false;
    if (!copy_bytes(reinterpret_cast<const void*>(entry[1]), reinterpret_cast<uint8_t*>(text), sizeof text - 1)) return false;
    if (std::strncmp(text, w.was, std::strlen(w.was)) != 0) return false;
    auto* at = reinterpret_cast<uint64_t*>(record[1] + 8);
    DWORD old = 0;
    if (!VirtualProtect(at, 8, PAGE_READWRITE, &old)) return false;
    w.kept = *at;
    *at = reinterpret_cast<uint64_t>(w.now);
    VirtualProtect(at, 8, old, &old);
    w.pointer = at;
    return true;
}
inline bool lay_all_words() {
    static int tries = 0;
    if (lay_words(words[0]) & lay_words(words[1])) return true;
    if (tries >= 5) return false;  // the table may not be there yet, so a few tries; then the card keeps its own text
    ++tries;
    const bool ok = lay_words(words[0]) & lay_words(words[1]);
    if (note) note(ok ? "app: the card's fuel wording is in the text table" : "app: the text table's entries were not found (the card keeps its own wording)");
    return ok;
}
// The wording the two entries hold: a wreck's card or an empty tank's.
inline void use_words(bool wreck) {
    for (Words& w : words) {
        const char* want = wreck ? w.wreck : w.fuel;
        DWORD old = 0;
        if (!w.pointer || w.now == want || !VirtualProtect(w.pointer, 8, PAGE_READWRITE, &old)) continue;
        *w.pointer = reinterpret_cast<uint64_t>(want);
        VirtualProtect(w.pointer, 8, old, &old);
        w.now = want;
    }
}

inline void put_back_words() {
    for (Words& w : words) {
        if (!w.pointer) continue;
        // Only an entry that still holds ours: the game may have made its text table anew (a save loaded) and the place be
        // something else now.
        uint64_t holds = 0;
        DWORD old = 0;
        if (copy_bytes(w.pointer, reinterpret_cast<uint8_t*>(&holds), 8) && holds == reinterpret_cast<uint64_t>(w.now) &&
            VirtualProtect(w.pointer, 8, PAGE_READWRITE, &old)) {
            *w.pointer = w.kept;
            VirtualProtect(w.pointer, 8, old, &old);
        }
        w.pointer = nullptr;
    }
}

// _CREATE_LOCALIZED_TEXT (table, label, arguments): every text a script shows. The card's two lines for a repair become ours.
inline void text(Call* call) {
    if ((refuel_card || wreck_card) && words[0].pointer && words[1].pointer) {
        for (int i = 0; i < call->argc && i < 3; ++i) {
            const uint32_t label = static_cast<uint32_t>(call->args[i]);
            const uint32_t swap = label == kNearRepairs ? kNearText : label == kFarRepairs ? kFarText : 0;
            if (!swap) continue;
            call->args[i] = (call->args[i] & ~0xFFFFFFFFull) | swap;
            static int told = 0;
            if (note && told < 6) {
                ++told;
                char line[96];
                std::snprintf(line, sizeof line, "app: the card's line is the fuel wording (%s, argument %d)", swap == kNearText ? "near" : "far", i);
                note(line);
            }
            break;
        }
    }
    text_original(call);
}

// The card's request to the game (a 32-byte event: +0x10 retrieve, +0x11 wreck, +0x14 repair, +0x18 the price). The card marks it
// "repair" whenever its charge is above nothing, and the game then brings the car back repaired (with a fifth of a tank). A fuel
// charge on a car that is not a wreck must not mend it: the mark is taken off, and the car comes as it is, to be given its tenth.
inline void fuel_only(const uint64_t event) {
    uint8_t b[0x20];
    if (!event || !copy_bytes(reinterpret_cast<const void*>(event), b, sizeof b)) return;
    int32_t charge = 0;
    std::memcpy(&charge, b + 0x18, 4);
    // The card's event only: no retrieve, no wreck, marked repair, a flag byte at +0x1C and a charge that is a price.
    int32_t entry = 0;
    std::memcpy(&entry, b, 4);
    uint64_t car[2] = {};
    for (const Link& l : links) {
        if (l.entry == entry && l.a) car[0] = l.a, car[1] = l.b;
    }
    // A wreck's repair: it keeps its mark (the game repairs it), and the car brings a tenth of a tank, paid for with it. The
    // car the game makes anew is the one the mod's pass gives it to, when this one is gone.
    if (!b[0x10] && b[0x11] && refuel_price > 0 && charge > 0 && charge <= 1000000) {
        refuel_ref[0] = car[0], refuel_ref[1] = car[1];
        fuel_due = GetTickCount64() + 180000;
        if (note) note("app: a wreck's repair, with a tenth of a tank");
        return;
    }
    if (b[0x10] || b[0x11] || b[0x14] != 1 || b[0x1C] > 1 || charge <= 0 || charge > 100000) return;
    // The pressed card: its entry is the event's first number. Only a car that wants fuel has its mark taken off.
    if (!car[0] || !wants_fuel(car)) return;
    uint8_t* mark = reinterpret_cast<uint8_t*>(event) + 0x14;
    __try {
        *mark = 0;
    } __except (1) {
        return;
    }
    refuel_ref[0] = car[0], refuel_ref[1] = car[1];
    fuel_due = GetTickCount64() + 180000;
    if (note) note("app: the request for fuel is not a repair");
}

inline void submit(Call* call) {
    if (call->argc == 4 && call->ret && static_cast<uint32_t>(call->args[3]) == kMagicLabel) {
        uint64_t car[2];
        card_car(call->args, reinterpret_cast<const uint8_t*>(call->args[2]), car);
        const uint32_t hash = label(car, reinterpret_cast<const uint8_t*>(call->args[2]));
        const bool broken = card_broken(reinterpret_cast<const uint8_t*>(call->args[2]));
        refuel_card = hash == kRefuel && lay_all_words();
        wreck_card = broken && refuel_price > 0 && lay_all_words();
        int32_t rate = 0;
        if (wreck_card && copy_bytes(reinterpret_cast<const uint8_t*>(call->args[2]) + 0x15C, reinterpret_cast<uint8_t*>(&rate), 4) &&
            rate > 0 && rate < 1000000) {
            // The card holds the plain rate ($100) and the game charges a wreck $125 for it, read as a quarter more;
            // read the game's own sum if a car ever shows otherwise.
            rate += rate / 4;
            if (rate >= 1000) std::snprintf(near_wreck, sizeof near_wreck, "$%d,%03d base rate, plus ~2$~ for repairs, 10%% of fuel included.", rate / 1000, rate % 1000);
            else std::snprintf(near_wreck, sizeof near_wreck, "$%d base rate, plus ~2$~ for repairs, 10%% of fuel included.", rate);
        }
        if (refuel_card || wreck_card) use_words(wreck_card);
        tune_rate(reinterpret_cast<uint8_t*>(call->args[2]), hash == kRefuel);
        static uint32_t last = 0;
        static int told = 0;
        if (note && told < 40 && hash != last) {
            ++told;
            last = hash;
            char line[96];
            std::snprintf(line, sizeof line, "app: the card's button reads %s", hash == kRefuel ? "Refuel" : hash == kRepair ? "Repair" : hash == kRetrieve ? "Retrieve" : "Request");
            note(line);
        }
        *call->ret = hash;
        return;
    }
    if (call->argc == 4 && call->ret && static_cast<uint32_t>(call->args[3]) == kMagicPrice) {
        uint64_t car[2];
        card_car(call->args, reinterpret_cast<const uint8_t*>(call->args[2]), car);
        static int told = 0;
        const bool empty = refuel_price > 0 && wants_fuel(car);
        const bool wreck = refuel_price > 0 && card_broken(reinterpret_cast<const uint8_t*>(call->args[2]));
        const bool fuel = empty || wreck;
        tune_rate(reinterpret_cast<uint8_t*>(call->args[2]), empty);
        if (note && fuel && told < 20) {
            ++told;
            int32_t rate = -1, fee = -1;
            copy_bytes(reinterpret_cast<const uint8_t*>(call->args[2]) + 0x15C, reinterpret_cast<uint8_t*>(&rate), 4);
            copy_bytes(reinterpret_cast<const uint8_t*>(call->args[2]) + 0x128, reinterpret_cast<uint8_t*>(&fee), 4);
            char line[128];
            std::snprintf(line, sizeof line, "app: the card charges %d for %s; base rate %d, delivery fee %d", refuel_price,
                          wreck ? "a wreck's tenth of a tank" : "fuel", rate, fee);
            note(line);
        }
        *call->ret = fuel ? static_cast<uint64_t>(refuel_price) : 0;
        return;
    }
    if (call->argc == 3) fuel_only(call->args[0]);
    submit_original(call);
}

// How many of the checks are hooked.
inline int install(const uint8_t* base) {
    const MH_STATUS started = MH_Initialize();  // the tag watcher may have started it already
    if (started != MH_OK && started != MH_ERROR_ALREADY_INITIALIZED) return 0;
    engine_health = reinterpret_cast<Handler>(find(base, 0xBC4DDF7E6F240053ull));
    dead = reinterpret_cast<Handler>(find(base, 0x18AFB44582A4E077ull));
    petrol = reinterpret_cast<Handler>(find(base, 0x9D3825FF88C2ACF0ull));
    exists = reinterpret_cast<Handler>(find(base, 0xD1F0E9882BD42914ull));
    int hooked = hook_checks(base, std::make_integer_sequence<int, kChecks>{});
    void* at = find(base, 0xF09D8C864792D64Eull);  // IS_VEHICLE_DRIVEABLE
    if (at && petrol && MH_CreateHook(at, reinterpret_cast<void*>(&driveable), reinterpret_cast<void**>(&driveable_original)) == MH_OK &&
        MH_EnableHook(at) == MH_OK) {
        ++hooked;
    }
    void* ev = find(base, 0xE220C2324E227F3Cull);  // _SUBMIT_SCRIPT_EVENT
    if (ev && MH_CreateHook(ev, reinterpret_cast<void*>(&submit), reinterpret_cast<void**>(&submit_original)) == MH_OK &&
        MH_EnableHook(ev) == MH_OK) {
        ++hooked;
    }
    void* lt = find(base, 0x2383CE86E9D52467ull);  // _CREATE_LOCALIZED_TEXT
    if (lt && MH_CreateHook(lt, reinterpret_cast<void*>(&text), reinterpret_cast<void**>(&text_original)) == MH_OK && MH_EnableHook(lt) == MH_OK) {
        ++hooked;
    }
    return hooked;
}

// ---- The player's own cars -------------------------------------------------
// The game's scripts tag them (a delivery, a load) and ask for the tag; each such car is noted. Nothing is searched for.
inline OwnCars own;
inline Handler tags[3];  // DECOR_SET_BOOL, DECOR_GET_BOOL, DECOR_EXIST_ON
constexpr uint32_t kOwnTag = 97028177;

template <int I>
void tag(Call* call) {
    // Read before the call: a native may answer into its own arguments.
    const bool wanted = call->argc >= 3 && static_cast<uint32_t>(call->args[2]) == kOwnTag;
    const uint64_t a = wanted ? call->args[0] : 0, b = wanted ? call->args[1] : 0;
    const bool set = I == 0 && wanted && (call->args[3] & 0xFF) != 0;
    tags[I](call);
    if (wanted && (I == 0 ? set : call->ret && (*call->ret & 0xFF) != 0)) own.note(a, b);
}

// How many of the three are hooked.
inline int watch_tags(const uint8_t* base) {
    const MH_STATUS started = MH_Initialize();
    if (started != MH_OK && started != MH_ERROR_ALREADY_INITIALIZED) return 0;
    const uint64_t ids[] = {0x64E3C88D01D91B9Full, 0x8E544E68210C0E4Full, 0xCB9B2320262E3240ull};
    void (*const hooks[])(Call*) = {&tag<0>, &tag<1>, &tag<2>};
    int hooked = 0;
    for (int i = 0; i < 3; ++i) {
        void* at = find(base, ids[i]);
        if (at && MH_CreateHook(at, reinterpret_cast<void*>(hooks[i]), reinterpret_cast<void**>(&tags[i])) == MH_OK &&
            MH_EnableHook(at) == MH_OK) {
            ++hooked;
        }
    }
    return hooked;
}

inline void remove() {
    put_back_words();
    MH_Uninitialize();
}  // does nothing when no hook was placed

}  // namespace apphook
