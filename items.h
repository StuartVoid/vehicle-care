// Vehicle care: which of the player's cars a request is for. Each owned car is an inventory item with an ID of its own;
// two cars of one model share the item's kind. Just before a script asks for a car, the game looks up the item of the car
// it is about to make (INVENTORY_GET_INVENTORY_ITEM), and that is the newest lookup of an item of that model's kind.
#pragma once
#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <vector>

namespace items {

struct Look {
    uint64_t at;   // ms
    uint64_t id;   // the item ID's second half (the first is the same for every car)
    uint32_t kind;
};

// The item a car of `model` was asked for at `when`: the newest lookup in the `window` ms before of an item whose kind
// is that model's, leaving out `out`: the items of cars just made or handed over, which no request is for (a delivery
// sends the car the player had to a garage right after, and the delivered car's item is looked up last). `looks` is
// oldest first. 0: none seen, so the request does not say.
inline uint64_t wanted(const std::vector<Look>& looks, uint64_t when, uint64_t model,
                       const std::map<uint32_t, uint64_t>& kind_model, const std::set<uint64_t>& out = {},
                       uint64_t window = 1500) {
    if (!model) return 0;
    for (auto it = looks.rbegin(); it != looks.rend(); ++it) {
        if (it->at > when) continue;
        if (when - it->at > window) break;
        if (out.count(it->id)) continue;
        const auto found = kind_model.find(it->kind);
        if (found != kind_model.end() && found->second == model) return it->id;
    }
    return 0;
}

// The app's request: the game reads the item it is about to deliver twice at one moment, just before it asks (seen on
// every delivery of two cars of one model; the newest lookup alone was the other car's, four times in ten). The newest
// such pair of an item of `model`'s kind, leaving out `out`; 0: none, so `wanted` decides.
inline uint64_t paired(const std::vector<Look>& looks, uint64_t when, uint64_t model,
                       const std::map<uint32_t, uint64_t>& kind_model, const std::set<uint64_t>& out = {},
                       uint64_t window = 1500) {
    if (!model) return 0;
    for (auto end = looks.rbegin(); end != looks.rend();) {
        auto begin = end;  // the lookups of one moment: [end, begin)
        while (begin != looks.rend() && begin->at == end->at) ++begin;
        const uint64_t at = end->at;
        if (at <= when && when - at > window) break;
        // Only this model's lookups count: the game reads other cars' items in the same moment (16:24:08 log).
        const auto of_model = [&](const Look& o) {
            const auto found = kind_model.find(o.kind);
            return found != kind_model.end() && found->second == model;
        };
        uint64_t id = 0;
        int seen = 0;
        bool one = true;
        for (auto it = end; it != begin; ++it) {
            if (!of_model(*it)) continue;
            if (seen++ && it->id != id) one = false;
            id = it->id;
        }
        if (at <= when && one && seen >= 2 && !out.count(id)) return id;
        end = begin;
    }
    return 0;
}

}  // namespace items
