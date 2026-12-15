// A car's dents: the game keeps them as a cage of control points in a block on the car's skeleton instance, and sends them
// to the GPU only while a flag on the block is set. Read the points to keep a dent, make a block and write them to give it
// back. Addresses are of Xbox Series build 1.0.2.1 (the caller checks the build).
#pragma once
#include <windows.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include "main.h"
#include "natives.h"
#include "probe.h"

namespace dents {

// What a block holds: six arrays of float4 at +0x110 + 0x10 k (count at +0x108 + 0x10 k): the nodes (twice), a table,
// and three sets of the 826 points (now, target, before). The points alone spring back when the car is touched. Kept as
// a magic word, then per array its count and its bytes.
using Dent = std::vector<uint8_t>;
constexpr uint32_t kMagic = 0x32544E44;  // "DNT2"
constexpr int kArrays = 6;
// Written back: the nodes (0, 1) and the points (3: now, 4: target, 5: before). Not the table (2), full of 0xC0C0C0C0 fill:
// writing all six into a new block crashed the game.
constexpr bool written(int k) { return k != 2; }
using DentPtr = std::shared_ptr<const Dent>;

constexpr uint32_t kMostPoints = 0x1000;

// probe::copy asks the system about the address every time, and in the game's process that takes about a millisecond: a
// read of the dent made 36 of them and held the frame for 30 to 70 ms. Here a region found readable is remembered for 20 s.
// ponytail: a region unmapped within those 20 s would fault; the game's pools stay mapped.
struct Verified {
    uint64_t from, to;
    ULONGLONG at;
};
inline std::vector<Verified> verified;

inline bool known_readable(uint64_t from, size_t n) {
    const ULONGLONG now = GetTickCount64();
    for (size_t i = 0; i < verified.size();) {
        if (now - verified[i].at > 20000) {
            verified.erase(verified.begin() + i);
            continue;
        }
        if (from >= verified[i].from && from + n <= verified[i].to) return true;
        ++i;
    }
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(reinterpret_cast<const void*>(from), &info, sizeof info) != sizeof info) return false;
    constexpr DWORD kRead = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE;
    if (info.State != MEM_COMMIT || !(info.Protect & kRead) || (info.Protect & PAGE_GUARD)) return false;
    const uint64_t start = reinterpret_cast<uint64_t>(info.BaseAddress), end = start + info.RegionSize;
    if (from + n > end) return false;
    if (verified.size() > 64) verified.clear();
    verified.push_back({start, end, now});
    return true;
}

inline bool copy_from(uint64_t from, void* to, size_t n) {
    if (from < 0x10000 || !known_readable(from, n)) return false;
    __try {
        std::memcpy(to, reinterpret_cast<const void*>(from), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <class T>
inline bool read_at(uint64_t at, T* out) {
    return copy_from(at, out, sizeof(T));
}

inline bool write_at(uint64_t at, const void* data, size_t n) {
    __try {
        std::memcpy(reinterpret_cast<void*>(at), data, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool call_create(void* fn, uint64_t skeleton) {
    __try {
        return reinterpret_cast<bool (*)(uint64_t, uint64_t, uint32_t)>(fn)(skeleton, 0, 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The skeleton instance of the car's drawable; 0 while the car has none (not streamed in).
inline uint64_t skeleton_of(Vehicle car) {
    uint8_t* base = static_cast<uint8_t*>(getGameBase());
    void* lock = base + 0xAAD44E0;
    uint64_t drawable = 0;
    reinterpret_cast<void (*)(void*)>(base + 0x4B40)(lock);
    __try {
        __try {
            Entity ref = car;
            const uint8_t* vehicle = reinterpret_cast<const uint8_t* (*)(Entity*)>(base + 0xD35050)(&ref);
            if (vehicle) drawable = reinterpret_cast<uint64_t>(reinterpret_cast<const uint8_t* (*)(const void*)>(base + 0x4E258F0)(vehicle));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    } __finally {
        reinterpret_cast<void (*)(void*)>(base + 0x4D9DAB0)(lock);
    }
    uint64_t skeleton = 0;
    return drawable && read_at(drawable + 0x170, &skeleton) ? skeleton : 0;
}

inline double ms_lookup = 0, ms_rest = 0;  // where the last read spent its time
inline double now_ms() {
    LARGE_INTEGER t, hz;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&hz);
    return 1000.0 * static_cast<double>(t.QuadPart) / static_cast<double>(hz.QuadPart);
}

struct Reading {
    bool known = false;  // false: the car is not there to be read
    DentPtr dent;        // null: no block, the car has no dent
};

inline Reading read(Vehicle car) {
    Reading r;
    const double t0 = now_ms();
    const uint64_t skeleton = skeleton_of(car);
    ms_lookup = now_ms() - t0;
    struct Rest { double t0; ~Rest() { ms_rest = now_ms() - t0; } } rest{now_ms()};
    if (!skeleton) return r;
    uint64_t block = 0;
    if (!read_at(skeleton + 0x118, &block)) return r;
    if (!block) {
        r.known = true;
        return r;
    }
    uint16_t valid = 0;
    if (!read_at(block + 0x98, &valid) || valid == 0xFFFF) return r;
    auto dent = std::make_shared<Dent>();
    dent->insert(dent->end(), reinterpret_cast<const uint8_t*>(&kMagic), reinterpret_cast<const uint8_t*>(&kMagic) + 4);
    for (int k = 0; k < kArrays; ++k) {
        uint32_t count = 0;
        uint64_t array = 0;
        if (!read_at(block + 0x108 + 0x10 * k, &count) || !read_at(block + 0x110 + 0x10 * k, &array)) return r;
        if (count > kMostPoints || (count && !array)) return r;
        const size_t at = dent->size();
        dent->resize(at + 4 + size_t{count} * 16);
        std::memcpy(dent->data() + at, &count, 4);
        if (count && !copy_from(array, dent->data() + at + 4, size_t{count} * 16)) return r;
    }
    r.known = true;
    r.dent = std::move(dent);
    return r;
}

inline bool same(const DentPtr& a, const DentPtr& b) {
    if (a == b) return true;
    return a && b && a->size() == b->size() && std::memcmp(a->data(), b->data(), a->size()) == 0;
}

enum class Gave { Done, Wait, Failed };

// Writes the dent into the car's block, making the block first (the game's own creator, as at a first damage) if it has
// none. Wait: the car is not there yet.
inline Gave give(Vehicle car, const Dent& dent, uint32_t* count_found = nullptr, bool* had_block = nullptr) {
    const uint64_t skeleton = skeleton_of(car);
    uint64_t block = 0;
    if (!skeleton || !read_at(skeleton + 0x118, &block)) return Gave::Wait;
    if (had_block) *had_block = block != 0;
    if (!block && !call_create(static_cast<uint8_t*>(getGameBase()) + 0x1A44350, skeleton)) return Gave::Wait;
    uint32_t version = 0;
    if (!read_at(skeleton + 0x118, &block) || !block || !read_at(block + 0xFC, &version)) return Gave::Wait;
    // Every array of the new block must match the kept ones in size: another model's cage is left alone.
    if (dent.size() < 4 || std::memcmp(dent.data(), &kMagic, 4) != 0) return Gave::Failed;
    uint64_t arrays[kArrays];
    size_t at = 4;
    for (int k = 0; k < kArrays; ++k) {
        uint32_t kept = 0, now = 0;
        if (at + 4 > dent.size()) return Gave::Failed;
        std::memcpy(&kept, dent.data() + at, 4);
        if (!read_at(block + 0x108 + 0x10 * k, &now) || !read_at(block + 0x110 + 0x10 * k, &arrays[k])) return Gave::Wait;
        if (k == 3 && count_found) *count_found = now;
        if (written(k) && (now != kept || at + 4 + size_t{kept} * 16 > dent.size() || (kept && !arrays[k]))) return Gave::Failed;
        at += 4 + size_t{kept} * 16;
    }
    at = 4;
    for (int k = 0; k < kArrays; ++k) {
        uint32_t kept = 0;
        std::memcpy(&kept, dent.data() + at, 4);
        if (written(k) && kept && !write_at(arrays[k], dent.data() + at + 4, size_t{kept} * 16)) return Gave::Failed;
        at += 4 + size_t{kept} * 16;
    }
    ++version;
    const uint32_t flag = 4;  // what a block that has been hurt holds; while it is 0 the updater sends nothing
    if (!write_at(block + 0xFC, &version, 4) || !write_at(block + 0xF4, &flag, 4)) return Gave::Failed;
    return Gave::Done;
}

}  // namespace dents
