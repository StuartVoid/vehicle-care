// Vehicle care: recording what is not yet understood. Read-only, written to mods\vehicle-care-probe.txt.
//
// Dents: no script function reads or sets them. The game's repair (the handler of SET_VEHICLE_FIXED) throws away
// records kept per vehicle, so dents are in those. A shot of them is taken before and after a crash, and what
// changed is written down.
//
// Registered vehicles: where the phone's delivery app keeps them is not known either. With the app out, memory is
// searched once for the model keys of the cars driven; the list the app keeps shows up as keys at even distances.
//
// Addresses and layouts are of Xbox Series build 1.0.2.1.
#pragma once
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "main.h"
#include "types.h"

namespace probe {

using Shot = std::map<std::string, std::vector<uint8_t>>;

// Asked first, so a pointer that is none never faults: handlers in the game's process may take any fault for a crash.
inline bool readable(const void* from, size_t n) {
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(from, &info, sizeof info) != sizeof info) return false;
    constexpr DWORD kRead = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE;
    return info.State == MEM_COMMIT && (info.Protect & kRead) && !(info.Protect & PAGE_GUARD) &&
           static_cast<const uint8_t*>(from) + n <= static_cast<const uint8_t*>(info.BaseAddress) + info.RegionSize;
}

inline bool copy(const void* from, void* to, size_t n) {
    if (!readable(from, n)) return false;
    __try {
        std::memcpy(to, from, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct Record {
    const uint8_t* at = nullptr;
    size_t size = 0;
};

// The car's three records. SEH, and no objects with destructors in here.
inline void find_records(const Entity* car, Record out[3]) {
    uint8_t* base = static_cast<uint8_t*>(getGameBase());
    void* lock = base + 0xAAD44E0;  // the natives' own lock
    reinterpret_cast<void (*)(void*)>(base + 0x4B40)(lock);
    __try {
        __try {
            Entity ref = *car;
            const uint8_t* vehicle = reinterpret_cast<const uint8_t* (*)(Entity*)>(base + 0xD35050)(&ref);
            if (vehicle) {
                const uint32_t id = *reinterpret_cast<const uint32_t*>(vehicle + 0x9C);
                const uint8_t* manager = *reinterpret_cast<const uint8_t**>(base + 0xABBE000);
                out[0].at = reinterpret_cast<const uint8_t* (*)(uint32_t)>(base + 0x4DB7A10)(id);
                out[0].size = *reinterpret_cast<const size_t*>(manager + 0x18);
                out[1].at = reinterpret_cast<const uint8_t* (*)(uint32_t)>(base + 0x4F1BF10)(id);
                out[1].size = *reinterpret_cast<const size_t*>(manager + 0xF8);
                out[2].at = reinterpret_cast<const uint8_t* (*)(uint32_t)>(base + 0x5049640)(id);
                const uint8_t* kind = base + 0xABBF3B0 + size_t{(id >> 17) & 31} * 0x238;
                const uint8_t* table = *reinterpret_cast<const uint8_t* const*>(kind + 0x30);
                if (out[2].at) out[2].size = *reinterpret_cast<const size_t*>(table + size_t{kind[0x4D]} * 16 + 8);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    } __finally {
        reinterpret_cast<void (*)(void*)>(base + 0x4D9DAB0)(lock);
    }
}

// The records, and what their pointers lead to, as far as dents could be kept.
inline Shot take_shot(Entity car) {
    Record records[3];
    find_records(&car, records);
    Shot shot;
    for (int r = 0; r < 3; ++r) {
        if (!records[r].at || records[r].size == 0 || records[r].size > 0x10000) continue;
        std::vector<uint8_t> bytes(records[r].size);
        if (!copy(records[r].at, bytes.data(), bytes.size())) continue;
        const std::string name(1, static_cast<char>('A' + r));
        int followed = 0;
        for (size_t o = 0; o + 8 <= bytes.size() && followed < 32; o += 8) {
            uint64_t p;
            std::memcpy(&p, &bytes[o], 8);
            if (p < 0x10000 || p > 0x00007FFFFFFFFFFFull || (p & 7)) continue;
            std::vector<uint8_t> pointed(0x200);
            if (!copy(reinterpret_cast<const void*>(p), pointed.data(), pointed.size())) continue;
            char at[24];
            std::snprintf(at, sizeof at, "+%zx>", o);
            shot[name + at] = std::move(pointed);
            ++followed;
        }
        shot[name] = std::move(bytes);
    }
    return shot;
}

inline void report(const std::string& path, const Shot& before, const Shot& after, float body_before, float body_after) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "a") != 0 || !f) return;
    std::fprintf(f, "== crash: body %.0f -> %.0f\n", body_before, body_after);
    for (const auto& [name, now] : after) {
        const auto was = before.find(name);
        if (was == before.end() || was->second.size() != now.size()) {
            std::fprintf(f, "new %s, %zu bytes:", name.c_str(), now.size());
            for (size_t o = 0; o < now.size() && o < 0x400; ++o) std::fprintf(f, "%s%02x", o % 4 ? "" : " ", now[o]);
            std::fputc('\n', f);
            continue;
        }
        int lines = 0;
        for (size_t o = 0; o + 4 <= now.size() && lines < 200; o += 4) {
            if (std::memcmp(&was->second[o], &now[o], 4) == 0) continue;
            uint32_t a, b;
            float x, y;
            std::memcpy(&a, &was->second[o], 4);
            std::memcpy(&b, &now[o], 4);
            std::memcpy(&x, &a, 4);
            std::memcpy(&y, &b, 4);
            std::fprintf(f, "%s %zx: %08x -> %08x (%g -> %g)\n", name.c_str(), o, a, b, x, y);
            ++lines;
        }
    }
    std::fclose(f);
}

// Every place in memory holding one of the keys. Runs on its own thread: it takes seconds.
inline void search(std::string path, std::set<uint64_t> keys) {
    std::thread([path = std::move(path), keys = std::move(keys)] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        std::vector<uint8_t> chunk(1 << 20);
        std::vector<std::pair<uint64_t, uint64_t>> hits;  // address, key
        MEMORY_BASIC_INFORMATION info{};
        for (const uint8_t* at = nullptr; hits.size() < 3000 && VirtualQuery(at, &info, sizeof info) == sizeof info;) {
            const uint8_t* start = static_cast<const uint8_t*>(info.BaseAddress);
            at = start + info.RegionSize;
            const DWORD how = info.Protect;
            // Plain readable data only; write-combined memory (the GPU's) is far too slow to read.
            if (info.State != MEM_COMMIT || (how & (PAGE_GUARD | PAGE_WRITECOMBINE | PAGE_NOCACHE)) ||
                !(how & (PAGE_READWRITE | PAGE_WRITECOPY))) {
                continue;
            }
            for (size_t done = 0; done < info.RegionSize && hits.size() < 3000; done += chunk.size()) {
                const size_t n = info.RegionSize - done < chunk.size() ? info.RegionSize - done : chunk.size();
                if (start + done == chunk.data() || !copy(start + done, chunk.data(), n)) continue;
                for (size_t o = 0; o + 8 <= n; o += 8) {
                    uint64_t value;
                    std::memcpy(&value, &chunk[o], 8);
                    if (keys.count(value)) hits.push_back({reinterpret_cast<uint64_t>(start + done + o), value});
                }
            }
        }
        FILE* f = nullptr;
        if (fopen_s(&f, path.c_str(), "a") != 0 || !f) return;
        std::fprintf(f, "== search: %zu keys, %zu places\n", keys.size(), hits.size());
        for (const auto& [address, key] : hits) {
            uint8_t around[96] = {};
            copy(reinterpret_cast<const void*>(address - 32), around, sizeof around);
            std::fprintf(f, "%llx key %llx:", address, key);
            for (size_t o = 0; o < sizeof around; ++o) std::fprintf(f, "%s%02x", o % 8 ? "" : " ", around[o]);
            std::fputc('\n', f);
        }
        std::fclose(f);
    }).detach();
}

}  // namespace probe
