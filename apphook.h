// The delivery app is told a car has no damage, so it offers its own "Request" (no repair) in place of "Repair": it
// reads body health and three unnamed damage amounts. That script does more than the app (a gas station's repair was
// greyed out), so it is told this only with the phone out. Every other script, and the mod's own reads (`ours`), get the
// truth.
#pragma once
#include <windows.h>

#include <cstdint>
#include <cstring>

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
constexpr uint32_t kApp = 0x5b5eeffe;  // the app script's name hash
inline Handler script_name;  // GET_HASH_OF_THIS_SCRIPT_NAME, never hooked

struct Check {
    uint64_t id;
    float healthy;
    Handler original;
};
inline Check checks[] = {{0xC26C7E69CF94CBB1ull, 0.0f},
                         {0xB682036E53B403BEull, 0.0f},
                         {0xC2A9EC39C422A806ull, 0.0f},
                         {0x81CC3E91BDEEC47Aull, 1.0f}};  // GET_VEHICLE_BODY_HEALTH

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

inline uint32_t asking_script() {
    uint64_t cells[4] = {};
    Call asking{cells, cells, 0, 1};
    if (script_name) script_name(&asking);
    return static_cast<uint32_t>(cells[0]);
}

template <int I>
void answer(Call* call) {
    Check& check = checks[I];
    check.original(call);
    if (ours || !phone || !call->ret) return;
    if (asking_script() != kApp) return;
    uint64_t cell = 0;
    std::memcpy(&cell, &check.healthy, sizeof check.healthy);
    *call->ret = cell;
}

// How many of the four are hooked.
inline int install(const uint8_t* base) {
    const MH_STATUS started = MH_Initialize();  // the tag watcher may have started it already
    if (started != MH_OK && started != MH_ERROR_ALREADY_INITIALIZED) return 0;
    script_name = reinterpret_cast<Handler>(find(base, 0xA3D9B69F43D36D80ull));
    void (*const hooks[])(Call*) = {&answer<0>, &answer<1>, &answer<2>, &answer<3>};
    int hooked = 0;
    for (int i = 0; i < 4; ++i) {
        void* at = find(base, checks[i].id);
        if (at && MH_CreateHook(at, reinterpret_cast<void*>(hooks[i]), reinterpret_cast<void**>(&checks[i].original)) == MH_OK &&
            MH_EnableHook(at) == MH_OK) {
            ++hooked;
        }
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

inline void remove() { MH_Uninitialize(); }  // does nothing when no hook was placed

}  // namespace apphook
