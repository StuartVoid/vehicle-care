// The delivery app's card adds a repair charge to the price. The mod never lets the app repair, so the charge is taken
// out for every car but a wreck, which the app does repair and which pays the game's full fee.
//
// The card is in the script gamemodes. Its two changes, made to the script as loaded (build 1.0.2.1):
//  - where it reads the car's wreck flags (f_DB, f_DC), "if wrecked, it is a repair" becomes "if wrecked, it is a
//    repair, else the repair cost (f_120) is 0". The price, the text, the button and the charge all follow from f_120.
//  - its refresh works the cost out again after that; the two steps change places.
#pragma once

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>

#include "refuel_code.h"

namespace price {

// The script's instructions as the game keeps them: what is replaced, and at kRefreshAt from it the refresh, which is
// the 15 bytes of the flags' step followed by the 95 of the cost's.
constexpr uint8_t kFlags[] = {
    0xAB, 0x9D, 0xE0, 0xBC, 0xA2, 0x39, 0xAD, 0xC3, 0xD7, 0x32, 0x39, 0xAB, 0x9D, 0xE0, 0xBC,
    0xA2, 0x39, 0xAD, 0x28, 0x20, 0xA6, 0x08, 0x7A, 0x08, 0x1A, 0x90, 0xE4, 0x37, 0xB1, 0xF1};
constexpr uint8_t kFlagsNew[] = {
    0x7A, 0x08, 0xBE, 0xB8, 0xBA, 0x94, 0xD7, 0x32, 0x03, 0x7A, 0x08, 0xDD, 0x0B, 0xE4, 0x37,
    0xFD, 0xF1, 0x69, 0x19, 0xD2, 0x00, 0x00, 0x7A, 0x08, 0x1A, 0x90, 0xE4, 0x37, 0xB1, 0xF1};
constexpr uint8_t kRefresh[] = {
    0x7A, 0x08, 0x7A, 0x08, 0x40, 0x0F, 0x6D, 0xD4, 0xB1, 0xB3, 0x85, 0x31, 0x67, 0x79, 0xC1,
    0x03, 0x8B, 0x55, 0x7A, 0x08, 0x7D, 0x93, 0x6D, 0x04, 0x64, 0x85, 0x68, 0x40, 0x4F, 0xAC,
    0x4E, 0x26, 0x63, 0x03, 0x85, 0x5E, 0x01, 0xD9, 0x85, 0x5E, 0x63, 0x03, 0xAA, 0x5E, 0x3E,
    0x5D, 0xAA, 0xF8, 0x74, 0x85, 0xC4, 0x3E, 0x5D, 0x7C, 0xD5, 0xBD, 0xD5, 0x94, 0x01, 0xD9,
    0x7C, 0x5E, 0xE2, 0x48, 0x11, 0xDD, 0xD7, 0x32, 0xD5, 0x01, 0xD9, 0xAA, 0x5E, 0x1F, 0xCD,
    0xD5, 0xBD, 0x67, 0x99, 0x0B, 0xB5, 0x69, 0x19, 0xAA, 0xDD, 0x0B, 0x20, 0xA6, 0x2B, 0x7A,
    0x08, 0x01, 0xD9, 0x85, 0x5E, 0x7C, 0xBA, 0x1A, 0x90, 0xB1, 0xB3, 0xE0, 0x76, 0xA1, 0x00,
    0xC1, 0xE4, 0x37, 0xFD, 0xF1};
constexpr size_t kRefreshAt = 0x1151, kStep = 15;

inline std::atomic<int> fueled{0};  // copies given the card's Refuel as well
// The copies given the Refuel card (the start of each copy's code), to take it off when the plugin is unloaded: the card
// asks the plugin's hook for its button and charge, and without the hook it would get the game's own answer to a call it
// never makes. Taken off, a copy is as an earlier version left it (repairs only for wrecks), and is given the card again
// when the plugin is loaded again.
inline uint8_t* laid[8] = {};
inline std::atomic<bool> refuel_ready{false};  // the hooks the card asks are in place: without them no Refuel card is laid

inline bool still_laid(uint8_t* code) {
    __try {
        for (const auto& r : refuel_code::patches) {
            if (std::memcmp(code + r.at, r.new_bytes, r.size) != 0) return false;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The card's Refuel (refuel_code.h) laid over the copy whose flags step is at `p`, when every place it changes is as
// expected (`was` is what the flags step reads there now); otherwise nothing.
inline bool lay_refuel(uint8_t* at, size_t size, uint8_t* p, const uint8_t* was) {
    if (!refuel_ready) return false;
    uint8_t* const code = p - refuel_code::kFlagsAt;
    for (const auto& r : refuel_code::patches) {
        const uint8_t* const expected = r.at == refuel_code::kFlagsAt ? was : r.old_bytes;
        if (code + r.at < at || code + r.at + r.size > at + size || std::memcmp(code + r.at, expected, r.size) != 0) return false;
    }
    for (const auto& r : refuel_code::patches) std::memcpy(code + r.at, r.new_bytes, r.size);
    // A slot of its own, or one whose copy the game has let go of (or a copy loaded anew over it).
    for (auto& slot : laid) {
        if (slot == code || !slot || !still_laid(slot)) {
            slot = code;
            break;
        }
    }
    ++fueled;
    return true;
}

// The Refuel card off every copy it was laid on (see `laid`). A copy the game has let go of is passed over.
inline void unlay() {
    for (auto& code : laid) {
        if (!code) continue;
        if (still_laid(code)) {
            __try {
                // The flags step first: the card stops asking before the rest goes.
                std::memcpy(code + refuel_code::kFlagsAt, kFlagsNew, sizeof kFlagsNew);
                for (const auto& r : refuel_code::patches) {
                    if (r.at != refuel_code::kFlagsAt) std::memcpy(code + r.at, r.old_bytes, r.size);
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
        code = nullptr;
    }
}

// Changes every copy of the script in [at, at + size) and says how many. Both places or neither. A copy changed by an
// earlier version of this plugin (the flags step new, the refresh turned) is given the Refuel card as it is.
inline int patch(uint8_t* at, size_t size) {
    int turned = 0;
    if (size < kRefreshAt + sizeof kRefresh) return 0;
    uint8_t* const last = at + size - kRefreshAt - sizeof kRefresh;
    uint8_t turned_refresh[sizeof kRefresh];
    std::memcpy(turned_refresh, kRefresh, sizeof kRefresh);
    std::rotate(turned_refresh, turned_refresh + kStep, turned_refresh + sizeof kRefresh);
    for (const bool before : {true, false}) {
        const uint8_t* const flags = before ? kFlags : kFlagsNew;
        for (uint8_t* p = at; p <= last; ++p) {
            p = static_cast<uint8_t*>(std::memchr(p, flags[0], last - p + 1));
            if (!p) break;
            uint8_t* const refresh = p + kRefreshAt;
            if (std::memcmp(p, flags, sizeof kFlags) != 0 ||
                std::memcmp(refresh, before ? kRefresh : turned_refresh, sizeof kRefresh) != 0) {
                continue;
            }
            if (before) {
                if (!lay_refuel(at, size, p, kFlags)) std::memcpy(p, kFlagsNew, sizeof kFlagsNew);
                std::rotate(refresh, refresh + kStep, refresh + sizeof kRefresh);
            } else if (!lay_refuel(at, size, p, kFlagsNew)) {
                continue;
            }
            ++turned;
        }
    }
    return turned;
}

// Memory can be given back while it is read.
inline int patch_region(uint8_t* at, size_t size) {
    __try {
        return patch(at, size);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Every loaded copy of the script, wherever the game put it.
inline int patch_all() {
    int turned = 0;
    MEMORY_BASIC_INFORMATION info;
    for (uint8_t* at = nullptr; VirtualQuery(at, &info, sizeof info) == sizeof info;) {
        uint8_t* start = static_cast<uint8_t*>(info.BaseAddress);
        at = start + info.RegionSize;
        // Plain writable data only; write-combined memory (the GPU's) is far too slow to read.
        if (info.State != MEM_COMMIT || info.Type == MEM_IMAGE ||
            (info.Protect & (PAGE_GUARD | PAGE_WRITECOMBINE | PAGE_NOCACHE)) || !(info.Protect & PAGE_READWRITE)) {
            continue;
        }
        turned += patch_region(start, info.RegionSize);
    }
    return turned;
}

inline void (*note)(int turned, unsigned long took) = nullptr;

// On a thread of its own, one search at a time: the game's memory is large. Asked again each time the phone comes out,
// as the script is loaded anew with a save.
inline std::atomic<bool> busy{false};

// The thread holds the plugin loaded until it is through: Insert unloads the plugins, at any moment.
inline DWORD WINAPI run(void* module) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const ULONGLONG from = GetTickCount64();
    const int turned = patch_all();
    if (note) note(turned, static_cast<unsigned long>(GetTickCount64() - from));
    busy = false;
    FreeLibraryAndExitThread(static_cast<HMODULE>(module), 0);
}

inline void search() {
    if (busy.exchange(true)) return;
    HMODULE module = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&run), &module)) {
        if (const HANDLE thread = CreateThread(nullptr, 0, &run, module, 0, nullptr)) {
            CloseHandle(thread);
            return;
        }
        FreeLibrary(module);
    }
    busy = false;
}

}  // namespace price
