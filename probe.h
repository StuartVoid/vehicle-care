// Vehicle care: safe reads of the game's memory. A pointer that is none never faults: handlers in the game's process may
// take any fault for a crash.
#pragma once
#include <windows.h>

#include <cstdint>
#include <cstring>

namespace probe {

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

}  // namespace probe
