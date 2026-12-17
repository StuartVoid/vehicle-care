// A wrecked car's repair costs the most it can. The delivery app's card works the fee out from four damage readings,
// which stay low on a burnt car, so with the phone out a wreck reads as wholly damaged. Only a wreck: every other car,
// and the mod's own reads (`ours`), get the truth.
#pragma once
#include <windows.h>

#include <cstdint>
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
// GET_VEHICLE_ENGINE_HEALTH, IS_ENTITY_DEAD and IS_VEHICLE_DRIVEABLE, never hooked.
inline Handler engine_health, dead, driveable;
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
    if (!dead || !engine_health || !driveable) return false;
    if (ask(dead, 2) & 0xFF) return true;
    const uint32_t bits = ask(engine_health, 2);
    float health = 0;
    std::memcpy(&health, &bits, sizeof health);
    return health <= 0 || !(ask(driveable, 4) & 0xFF);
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

// How many of the checks are hooked.
inline int install(const uint8_t* base) {
    const MH_STATUS started = MH_Initialize();  // the tag watcher may have started it already
    if (started != MH_OK && started != MH_ERROR_ALREADY_INITIALIZED) return 0;
    engine_health = reinterpret_cast<Handler>(find(base, 0xBC4DDF7E6F240053ull));
    dead = reinterpret_cast<Handler>(find(base, 0x18AFB44582A4E077ull));
    driveable = reinterpret_cast<Handler>(find(base, 0xF09D8C864792D64Eull));
    return hook_checks(base, std::make_integer_sequence<int, kChecks>{});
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

inline void remove() { MH_Uninitialize(); }  // does nothing when no hook was placed

}  // namespace apphook
