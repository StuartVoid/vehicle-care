// Vehicle care: the player's cash.
//
// Story money is an inventory item (currency_cash) and no script function changes it, so its count is written in the
// game's memory. Addresses and layout are of Xbox Series build 1.0.2.1, read out of the game's own count function
// (the handler of _INVENTORY_GET_INVENTORY_ITEM_COUNT_WITH_ITEMID). That function answers 0 for cash, so the
// stacks are read and added up here.
#pragma once
#include <windows.h>

#include "care.h"
#include "main.h"
#include "natives.h"

constexpr uint32_t kBuild = 1794606036;
constexpr Hash kCash = 0x7C407083;  // joaat("currency_cash")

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
                        if (!info || *reinterpret_cast<const uint32_t*>(info + 8) != kCash) return;
                        if (out->n >= Purse::kMost) {
                            out->ok = false;  // more than can be followed
                            return;
                        }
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
    purse.inventory = INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED(ped);
    purse.ok = true;
    purse.ok = walk_purse(purse.inventory, &purse) && purse.ok && purse.n > 0;
    return purse;
}
