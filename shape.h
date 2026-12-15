// A car's shape: its dent (dents.h) and which parts are still on (parts.h), kept together as one blob:
// u32 length of the dent (0: none), the dent, then the part lists.
#pragma once
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "dents.h"
#include "parts.h"

namespace shape {

using Shape = dents::Dent;
using ShapePtr = dents::DentPtr;

struct Reading {
    bool known = false;  // false: the car is not there to be read
    ShapePtr shape;
};

inline Reading read(Vehicle car) {
    Reading r;
    const dents::Reading d = dents::read(car);
    if (!d.known) return r;
    auto s = std::make_shared<Shape>();
    const uint32_t length = d.dent ? static_cast<uint32_t>(d.dent->size()) : 0;
    s->resize(4);
    std::memcpy(s->data(), &length, 4);
    if (d.dent) s->insert(s->end(), d.dent->begin(), d.dent->end());
    r.known = true;
    r.shape = std::move(s);
    return r;
}

// The parts first, then the dent. Wait: the car is not there yet (or the dent could not be written yet).
inline dents::Gave give(Vehicle car, const Shape& s, std::string* what) {
    uint32_t length = 0;
    if (s.size() < 4) return dents::Gave::Failed;
    std::memcpy(&length, s.data(), 4);
    if (size_t{4} + length > s.size()) return dents::Gave::Failed;
    bool wait = false;
    const size_t parts_at = size_t{4} + length;
    if (parts_at < s.size()) {
        const parts::Blob blob(s.begin() + parts_at, s.end());
        if (parts::kGive) {
            const int p = parts::give(car, blob);
            *what += "parts " + std::to_string(p);
            wait |= p == 1;
        }
    }
    if (length) {
        const dents::Dent dent(s.begin() + 4, s.begin() + 4 + length);
        uint32_t count = 0;
        bool had = false;
        const dents::Gave g = dents::give(car, dent, &count, &had);
        *what += std::string(*what == "" ? "" : ", ") + "dent " + (g == dents::Gave::Done ? "done" : g == dents::Gave::Wait ? "not yet" : "failed") +
                 (had ? " (block was there)" : " (block made)");
        wait |= g == dents::Gave::Wait;
    }
    return wait ? dents::Gave::Wait : dents::Gave::Done;
}

}  // namespace shape
