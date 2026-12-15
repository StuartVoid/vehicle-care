// The part lists of a car's skeleton instance (build 1.0.2.1): which parts are still on. Four arrays of indexes and numbers,
// no pointers: 24-byte records at +0x158 (count +0x154), 6-byte records at +0x168 (count +0x164), a u16 map at +0x170
// (count +0x178) and one at +0x180 (count +0x188). EXPERIMENT: copy them from a damaged car to a repaired one. It hid the
// broken parts, but the wheels sank and the doors would not open: the game keeps other structures (wheels, door joints,
// collision) indexed by the shortened lists, and only these were written. So kGive is off.
#pragma once
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include "dents.h"

namespace parts {

using Blob = std::vector<uint8_t>;
using BlobPtr = std::shared_ptr<const Blob>;
constexpr uint32_t kMagic = 0x31545250;  // "PRT1"
constexpr uint32_t kMost = 0x400;
constexpr bool kGive = false;

struct Layout {
    uint32_t cap0, n0, cap1, n1, nm0, nm1;
    uint64_t p0, p1, m0, m1;
};

inline bool layout_of(uint64_t skeleton, Layout* l) {
    return dents::read_at(skeleton + 0x150, &l->cap0) && dents::read_at(skeleton + 0x154, &l->n0) &&
           dents::read_at(skeleton + 0x160, &l->cap1) && dents::read_at(skeleton + 0x164, &l->n1) &&
           dents::read_at(skeleton + 0x178, &l->nm0) && dents::read_at(skeleton + 0x188, &l->nm1) &&
           dents::read_at(skeleton + 0x158, &l->p0) && dents::read_at(skeleton + 0x168, &l->p1) &&
           dents::read_at(skeleton + 0x170, &l->m0) && dents::read_at(skeleton + 0x180, &l->m1) && l->n0 <= kMost &&
           l->n1 <= kMost && l->nm0 <= kMost && l->nm1 <= kMost && l->p0 && l->p1 && l->m0 && l->m1;
}

inline BlobPtr read(Vehicle car) {
    const uint64_t skeleton = dents::skeleton_of(car);
    Layout l;
    if (!skeleton || !layout_of(skeleton, &l)) return nullptr;
    auto blob = std::make_shared<Blob>();
    const uint32_t head[5] = {kMagic, l.n0, l.n1, l.nm0, l.nm1};
    blob->resize(sizeof head + size_t{l.n0} * 24 + size_t{l.n1} * 6 + size_t{l.nm0} * 2 + size_t{l.nm1} * 2);
    std::memcpy(blob->data(), head, sizeof head);
    uint8_t* at = blob->data() + sizeof head;
    const struct { uint64_t from; size_t len; } parts[4] = {
        {l.p0, size_t{l.n0} * 24}, {l.p1, size_t{l.n1} * 6}, {l.m0, size_t{l.nm0} * 2}, {l.m1, size_t{l.nm1} * 2}};
    for (const auto& p : parts) {
        if (p.len && !probe::copy(reinterpret_cast<const void*>(p.from), at, p.len)) return nullptr;
        at += p.len;
    }
    return blob;
}

// 0: given; 1: not there yet; 2: does not fit this car
inline int give(Vehicle car, const Blob& blob, uint32_t* now_n0 = nullptr) {
    if (!kGive) return 2;
    const uint64_t skeleton = dents::skeleton_of(car);
    Layout l;
    if (!skeleton || !layout_of(skeleton, &l)) return 1;
    uint32_t head[5];
    if (blob.size() < sizeof head) return 2;
    std::memcpy(head, blob.data(), sizeof head);
    if (head[0] != kMagic || head[3] != l.nm0 || head[4] != l.nm1 || head[1] > l.cap0 || head[2] > l.cap1) return 2;
    if (now_n0) *now_n0 = l.n0;
    const struct { uint64_t to; size_t len; } parts[4] = {
        {l.p0, size_t{head[1]} * 24}, {l.p1, size_t{head[2]} * 6}, {l.m0, size_t{head[3]} * 2}, {l.m1, size_t{head[4]} * 2}};
    const uint8_t* at = blob.data() + sizeof head;
    for (const auto& p : parts) {
        if (p.len && !dents::write_at(p.to, at, p.len)) return 2;
        at += p.len;
    }
    // the counts last
    if (!dents::write_at(skeleton + 0x154, &head[1], 4) || !dents::write_at(skeleton + 0x164, &head[2], 4)) return 2;
    return 0;
}

}  // namespace parts
