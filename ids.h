// Vehicle care: log_ids=1 logs what tells the player's cars apart: the cells of each car request, the car items the
// game looked up just before it, and each item a script tags a car with. Only logs.
#pragma once
#include <windows.h>

#include <cstdio>
#include <vector>

#include "apphook.h"
#include "hold.h"

namespace ids {

inline void (*note)(const char* line) = nullptr;

// Each car request: its cells, then the lookups of the 1.5 s before it of items of a kind seen on a car.
inline void on_create(const apphook::Call* call) {
    if (!note || call->argc < 14) return;
    char line[400];
    int n = std::snprintf(line, sizeof line, "ids: create cells");
    for (int i = 0; i < 14 && n < static_cast<int>(sizeof line); ++i) {
        n += std::snprintf(line + n, sizeof line - n, " %llx", static_cast<unsigned long long>(call->args[i]));
    }
    note(line);
    std::vector<items::Look> recent;
    std::map<uint32_t, uint64_t> kinds;
    const ULONGLONG now = GetTickCount64();
    {
        std::lock_guard<std::mutex> guard(hold::looks_lock);
        const unsigned count = hold::looked < hold::kLooks ? hold::looked : hold::kLooks;
        for (unsigned i = hold::looked - count; i != hold::looked; ++i) {
            const items::Look& l = hold::looks[i % hold::kLooks];
            if (now - l.at <= 1500) recent.push_back(l);
        }
        kinds = hold::kind_model;
    }
    for (const items::Look& l : recent) {
        const auto model = kinds.find(l.kind);
        if (model == kinds.end()) continue;
        std::snprintf(line, sizeof line, "ids:   -%llu ms item %llx, kind %x of model %llx",
                      static_cast<unsigned long long>(now - l.at), static_cast<unsigned long long>(l.id), l.kind,
                      static_cast<unsigned long long>(model->second));
        note(line);
    }
}

inline void on_item_set(const apphook::Call* call, const uint64_t* id, bool read) {
    if (!note) return;
    char line[200];
    std::snprintf(line, sizeof line, "ids: item set: inventory %llx car %llx item %s%llx %llx",
                  static_cast<unsigned long long>(call->args[0]), static_cast<unsigned long long>(call->args[2]),
                  read ? "" : "(unread) ", static_cast<unsigned long long>(id[0]), static_cast<unsigned long long>(id[1]));
    note(line);
}

inline void install() {
    hold::on_creating = &on_create;
    hold::on_item_set = &on_item_set;
}

}  // namespace ids
