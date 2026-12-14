// Vehicle care: the player's cash.
//
// Story money is an inventory item (currency_cash) and no script function changes it, so its count is written in the
// game's memory. Addresses and layout are of Xbox Series build 1.0.2.1, read out of the game's own count function
// (the handler of _INVENTORY_GET_INVENTORY_ITEM_COUNT_WITH_ITEMID). Nothing is written unless what is read here
// adds up to what that function answers.
#pragma once
#include <windows.h>

#include "care.h"
#include "main.h"
#include "natives.h"

constexpr uint32_t kBuild = 1794606036;
constexpr Hash kCash = 0x7C407083;  // joaat("currency_cash")

struct Purse {
    static constexpr int kMost = 8;
    uint8_t* item[kMost] = {};
    long long count[kMost] = {};
    int n = 0;
    long long total = 0;
    bool ok = false;
};

// SEH: a layout that is not the one expected must not take the game down. No objects with destructors in here.
inline bool walk_purse(int inventory, Purse* out) {
    uint8_t* base = static_cast<uint8_t*>(getGameBase());
    void* lock = base + 0xAAD44E0;  // the natives' own lock
    bool done = false;
    reinterpret_cast<void (*)(void*)>(base + 0x4B40)(lock);
    __try {
        __try {
            void* manager = *reinterpret_cast<void**>(base + 0xA922BD8);
            uint8_t* found = manager ? reinterpret_cast<uint8_t* (*)(void*, int)>(base + 0xB44D50)(manager, inventory) : nullptr;
            if (found) {
                const uint8_t* table = reinterpret_cast<const uint8_t* (*)(void*, uint32_t)>(base + 0x2EB75F0)(
                    *reinterpret_cast<void**>(found + 0x10), *reinterpret_cast<uint32_t*>(found + 0x0C));
                if (table) {
                    each_item(table, [out](uint8_t* item) {
                        const uint8_t* info = *reinterpret_cast<uint8_t**>(item + 0x38);
                        if (!info || *reinterpret_cast<const uint32_t*>(info + 8) != kCash || out->n >= Purse::kMost) return;
                        out->item[out->n] = item;
                        out->count[out->n] = *reinterpret_cast<long long*>(item + 0x18);
                        out->total += out->count[out->n];
                        ++out->n;
                    });
                    done = true;
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            done = false;
        }
    } __finally {
        reinterpret_cast<void (*)(void*)>(base + 0x4D9DAB0)(lock);
    }
    return done;
}

// The cash as it stands; `ok` when it can also be written.
inline Purse read_purse(Ped ped) {
    Purse purse;
    if (getGameVersion() != kBuild) return purse;
    const int inventory = INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED(ped);
    const int count = INVENTORY::_INVENTORY_GET_INVENTORY_ITEM_COUNT_WITH_ITEMID(inventory, kCash, TRUE);
    purse.ok = walk_purse(inventory, &purse) && purse.n > 0 && purse.total == count;
    return purse;
}

inline void write_count(uint8_t* item, long long value) {
    __try {
        *reinterpret_cast<long long*>(item + 0x18) = value;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Gives back money just taken: to the items it came out of, any rest to the first.
inline void give_back(const Purse& before, Purse& now, long long amount) {
    for (int i = 0; i < now.n && amount > 0; ++i) {
        for (int j = 0; j < before.n; ++j) {
            if (before.item[j] != now.item[i] || before.count[j] <= now.count[i]) continue;
            const long long back = std::min(before.count[j] - now.count[i], amount);
            now.count[i] += back;
            amount -= back;
            write_count(now.item[i], now.count[i]);
        }
    }
    if (amount > 0 && now.n > 0) write_count(now.item[0], now.count[0] += amount);
}

// Takes money, from the fullest item down. Never below nothing.
inline void take(Purse& now, long long amount) {
    while (amount > 0) {
        int most = -1;
        for (int i = 0; i < now.n; ++i) {
            if (now.count[i] > 0 && (most < 0 || now.count[i] > now.count[most])) most = i;
        }
        if (most < 0) return;
        const long long taken = std::min(now.count[most], amount);
        now.count[most] -= taken;
        amount -= taken;
        write_count(now.item[most], now.count[most]);
    }
}
