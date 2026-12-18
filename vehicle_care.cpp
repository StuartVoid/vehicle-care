// Vehicle care (ViceHook plugin): a car keeps its damage and its fuel between deliveries and saves.
//
// It watches the car the player is in, or was last in, keeps a history of its condition over the game's clock in
// mods\vehicle-care.txt, and gives no more than that back when the car returns as a new one. A car brought with an empty tank gets a tenth of it, for a fee.
// The rules are in care.h, the cash in money.h. Settings are in mods\vehicle-care.ini; what it did is in mods\vehicle-care.log.
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cwchar>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>

#include "apphook.h"
#include "care.h"
#include "dents.h"
#include "shape.h"
#include "hold.h"
#include "ids.h"
#include "main.h"
#include "natives.h"
#include "price.h"

namespace {

// Past chapter 1 of the story? There the player has no garages and no delivery app (Joey brings and repairs the car), so the
// mod stays off. Read from ViceHook's story flow (its console's `flow finished`): Discharge Time (553AED00, the last mission
// of chapter 1) or What's in the Bag? (A03CE927, the first of chapter 2) done. -1: not known (no flowRun in this ViceHook, or
// the flow not found), and the mod works as before. Script thread only.
int past_chapter1() {
    using FlowRun = int (*)(const char*, char*, int);
    static const FlowRun run = [] {
        const HMODULE vh = GetModuleHandleA("ViceHook.dll");
        return vh ? reinterpret_cast<FlowRun>(GetProcAddress(vh, "flowRun")) : nullptr;
    }();
    if (!run) return -1;
    static std::string out(1 << 18, '\0');
    out[0] = 0;
    run("finished 100000", out.data(), static_cast<int>(out.size()));
    const char* text = out.c_str();
    if (!std::strstr(text, "finished nodes")) return -1;
    return std::strstr(text, "553AED00") || std::strstr(text, "A03CE927") ? 1 : 0;
}

// Not in the native list by these names; the ids called by worldsmith by worldsmithh (GPL-3.0-or-later).
constexpr uint64_t GET_PETROL_CAPACITY_AND_LEVEL = 0x9D3825FF88C2ACF0ull;
constexpr uint64_t SET_PETROL_LEVEL_FRACTION = 0x27AF2B2CB362AC7Bull;
// Model keys are 64-bit in this game, and the SDK's GET_ENTITY_MODEL keeps only the lower half.
constexpr uint64_t GET_ENTITY_MODEL_KEY = 0x6DEF2C9A2589560Cull;
constexpr uint64_t GET_ITEM_OF_ENTITY = 0x55B7A478431ADA8Full;  // (entity, int* inventory, item ID*), as the scripts read it
// The parts fitted to a car, as a mod shop handles them: what is in a slot, take it off, put one on.
constexpr uint64_t GET_VEHICLE_PART_IN_SLOT = 0x5F92584040AFFA8Bull;
constexpr uint64_t REMOVE_VEHICLE_PART = 0xBAF45734DD937C4Eull;
constexpr uint64_t ADD_VEHICLE_PART = 0xF8D9720AB9633C40ull;
constexpr int kHoodSlot = 1704829083;
constexpr int kWithHoodSlot = -1392199551;
// How long the hood stays off: long enough for the game to notice. 1000 worked in game, 0 did not.
constexpr int kHoodOffMs = 100;

std::string g_dir;
Keep g_keep;
// Xbox Series build 1.0.2.1, the one every address and script byte here is of.
constexpr uint32_t kBuild = 1794606036;
constexpr float kLeastTank = 0.004f;  // of the tank: what is always left, so the game never sees an empty one
int g_refuel_price = 10;  // what the app's Refuel card charges for a tenth of a tank; 0: no Refuel card
std::map<uint64_t, std::vector<Entry>> g_saved;  // by model: the present stretch of play, and what its save started it with
std::vector<Snap> g_snaps;                       // the cars of each save the mod saw written (care.h); under g_snap_lock
// The game writes a save from its pause menu, where the mod's script does not run: a wait of the system's keeps the cars
// as the script last saw them (g_now) with each save written.
std::mutex g_snap_lock;
Snap g_now;
bool g_now_ok = false;  // false while a load is under way: what the script saw is not the save's
std::map<std::string, int> g_slots;
HANDLE g_saves_changed = INVALID_HANDLE_VALUE, g_saves_wait = nullptr;
// The save the game last read: "SARC0000~<hash>\\v18", and when (GetTickCount64). Under g_snap_lock.
std::string g_read_save;
ULONGLONG g_read_at = 0;
std::vector<std::string> g_skipped;  // saves written while a load was being matched: given the cars once it is

void say(const char* format, ...) {
    FILE* f = nullptr;
    if (fopen_s(&f, (g_dir + "vehicle-care.log").c_str(), "a") != 0 || !f) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fprintf(f, "[%02d:%02d:%02d] ", t.wHour, t.wMinute, t.wSecond);
    va_list args;
    va_start(args, format);
    std::vfprintf(f, format, args);
    va_end(args);
    std::fputc('\n', f);
    std::fclose(f);
}

// Logs a stretch of work that took long (the game stutters when a script holds a frame): `what`, in milliseconds.
struct Slow {
    const char* what;
    LARGE_INTEGER from;
    explicit Slow(const char* w) : what(w) { QueryPerformanceCounter(&from); }
    ~Slow() {
        static int logged = 0;
        LARGE_INTEGER to, hz;
        QueryPerformanceCounter(&to);
        QueryPerformanceFrequency(&hz);
        const double ms = 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) / static_cast<double>(hz.QuadPart);
        if (ms > 15.0 && logged < 300) {
            ++logged;
            say("slow: %s took %.0f ms", what, ms);
        }
    }
};

// A save: a line "save clock x y z", then a line per car of it.
void load() {
    FILE* f = nullptr;
    if (fopen_s(&f, (g_dir + "vehicle-care-saves.txt").c_str(), "r") != 0 || !f) return;
    unsigned long long model;
    int destroyed;
    char line[256];
    while (std::fgets(line, sizeof line, f)) {
        Snap s;
        char file[128] = {};
        if (sscanf_s(line, "save %lld %f %f %f %127s", &s.clock, &s.x, &s.y, &s.z, file, static_cast<unsigned>(sizeof file)) >= 4) {
            s.file = file;
            g_snaps.push_back(std::move(s));
            continue;
        }
        Entry e;
        const int got = sscanf_s(line, "%llu %lld %f %f %f %f %d %u %u %u %llu %llu %llu", &model, &e.when, &e.c.engine, &e.c.body,
                                 &e.c.tank, &e.c.fuel, &destroyed, &e.c.windows, &e.c.tyres, &e.c.doors, &e.ref_a, &e.ref_b, &e.item);
        if (got < 13 || g_snaps.empty()) continue;
        e.c.destroyed = destroyed != 0;
        g_snaps.back().cars[model].push_back(e);
    }
    std::fclose(f);
}

// Every entry of every save, with its model.
template <class Each>
void each_entry(Each each) {
    for (Snap& s : g_snaps) {
        for (auto& [model, cars] : s.cars) {
            for (Entry& e : cars) each(model, e);
        }
    }
}

// The shapes, beside the conditions: each different shape once, then one record per entry that has one, found again by
// model, time and car. "VCS2", u32 shapes {u32 size, bytes}, then {u64 model, i64 when, u64 ref_a, u64 ref_b, u32 shape}.
constexpr uint32_t kShapeFile = 0x32534356;

void load_dents() {
    FILE* f = nullptr;
    if (fopen_s(&f, (g_dir + "vehicle-care-shape.bin").c_str(), "rb") != 0 || !f) return;
    uint32_t magic = 0, count = 0;
    std::vector<std::shared_ptr<const dents::Dent>> shapes;
    if (std::fread(&magic, 4, 1, f) == 1 && magic == kShapeFile && std::fread(&count, 4, 1, f) == 1 && count < 1000) {
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t size = 0;
            if (std::fread(&size, 4, 1, f) != 1 || !size || size > 0x200000) break;
            auto shape = std::make_shared<dents::Dent>(size);
            if (std::fread(shape->data(), 1, size, f) != size) break;
            shapes.push_back(std::move(shape));
        }
        uint64_t model, a, b;
        long long when;
        uint32_t id;
        while (shapes.size() == count && std::fread(&model, 8, 1, f) == 1 && std::fread(&when, 8, 1, f) == 1 &&
               std::fread(&a, 8, 1, f) == 1 && std::fread(&b, 8, 1, f) == 1 && std::fread(&id, 4, 1, f) == 1 && id < count) {
            each_entry([&](uint64_t m, Entry& e) {
                if (m == model && e.when == when && e.ref_a == a && e.ref_b == b) e.dent = shapes[id];
            });
        }
    }
    std::fclose(f);
}

void save_dents() {
    const std::string path = g_dir + "vehicle-care-shape.bin", next = path + ".new";
    std::vector<const dents::Dent*> shapes;  // each different one, as the entries share them
    each_entry([&](uint64_t, const Entry& e) {
        if (e.dent && std::find(shapes.begin(), shapes.end(), e.dent.get()) == shapes.end()) shapes.push_back(e.dent.get());
    });
    // Written only when what it holds changed: it is big, and the history is saved every few seconds.
    static std::string written;
    std::string now;
    each_entry([&](uint64_t model, const Entry& e) {
        if (!e.dent) return;
        const uint64_t key[5] = {model, static_cast<uint64_t>(e.when), e.ref_a, e.ref_b, reinterpret_cast<uint64_t>(e.dent.get())};
        now.append(reinterpret_cast<const char*>(key), sizeof key);
    });
    if (now == written) return;
    FILE* f = nullptr;
    if (fopen_s(&f, next.c_str(), "wb") != 0 || !f) return;
    written = std::move(now);
    const uint32_t count = static_cast<uint32_t>(shapes.size());
    std::fwrite(&kShapeFile, 4, 1, f);
    std::fwrite(&count, 4, 1, f);
    for (const dents::Dent* shape : shapes) {
        const uint32_t size = static_cast<uint32_t>(shape->size());
        std::fwrite(&size, 4, 1, f);
        std::fwrite(shape->data(), 1, size, f);
    }
    each_entry([&](uint64_t model, const Entry& e) {
        if (!e.dent) return;
        const uint32_t id = static_cast<uint32_t>(std::find(shapes.begin(), shapes.end(), e.dent.get()) - shapes.begin());
        std::fwrite(&model, 8, 1, f);
        std::fwrite(&e.when, 8, 1, f);
        std::fwrite(&e.ref_a, 8, 1, f);
        std::fwrite(&e.ref_b, 8, 1, f);
        std::fwrite(&id, 4, 1, f);
    });
    std::fclose(f);
    MoveFileExA(next.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

void save() {
    Slow slow("save");
    save_dents();
    // Written beside and moved over, so a game closed meanwhile leaves the old file whole.
    const std::string path = g_dir + "vehicle-care-saves.txt", next = path + ".new";
    FILE* f = nullptr;
    if (fopen_s(&f, next.c_str(), "w") != 0 || !f) return;
    for (const Snap& s : g_snaps) {
        std::fprintf(f, "save %lld %.2f %.2f %.2f %s\n", s.clock, s.x, s.y, s.z, s.file.c_str());
        for (const auto& [model, cars] : s.cars) {
            for (const Entry& e : cars) {
                std::fprintf(f, "%llu %lld %.4f %.4f %.4f %.3f %d %u %u %u %llu %llu %llu\n", model, e.when, e.c.engine, e.c.body, e.c.tank, e.c.fuel, e.c.destroyed ? 1 : 0,
                             e.c.windows, e.c.tyres, e.c.doors, e.ref_a, e.ref_b, e.item);
            }
        }
    }
    std::fclose(f);
    MoveFileExA(next.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

// The folders under a folder whose names fit `pattern`.
std::vector<std::string> folders(const std::string& under, const char* pattern) {
    std::vector<std::string> out;
    WIN32_FIND_DATAA d;
    const HANDLE h = FindFirstFileA((under + "\\" + pattern).c_str(), &d);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if ((d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && d.cFileName[0] != '.') out.push_back(under + "\\" + d.cFileName);
    } while (FindNextFileA(h, &d));
    FindClose(h);
    return out;
}

// The newest version of each of the game's save slots (data\<title>\saves\<user>\<container>\SARC...\v<n>, beside the mods
// folder): one more is a save written.
std::map<std::string, int> save_slots() {
    std::map<std::string, int> out;
    for (const std::string& title : folders(g_dir + "..\\data", "*")) {
        for (const std::string& user : folders(title + "\\saves", "*")) {
            for (const std::string& box : folders(user, "*")) {
                for (const std::string& slot : folders(box, "SARC*")) {
                    int& newest = out[slot];
                    for (const std::string& v : folders(slot, "v*")) newest = std::max(newest, std::atoi(v.c_str() + v.find_last_of('\\') + 2));
                }
            }
        }
    }
    return out;
}

// A save written: the cars as the script last saw them go with it.
void CALLBACK on_saves_changed(void*, BOOLEAN) {
    FindNextChangeNotification(g_saves_changed);
    std::map<std::string, int> now_slots = save_slots();
    std::lock_guard<std::mutex> guard(g_snap_lock);
    for (const auto& [slot, version] : now_slots) {
        if (version <= g_slots[slot]) continue;
        const char* name = slot.c_str() + slot.find_last_of('\\') + 1;
        if (!g_now_ok) {
            g_skipped.push_back(std::string(name) + "\\v" + std::to_string(version));
            say("saves: %s v%d written while a save is being loaded: kept once the load is known", name, version);
            continue;
        }
        Snap s = g_now;
        s.file = std::string(name) + "\\v" + std::to_string(version);
        keep_snap(g_snaps, std::move(s));
        save();
        say("saves: %s v%d written at game time %lld (%.0f,%.0f,%.0f): %zu models of cars kept with it", name, version, g_now.clock,
            g_now.x, g_now.y, g_now.z, g_now.cars.size());
    }
    g_slots = std::move(now_slots);
}

// The game reading a file of a save slot (SARC...\\v<n>\\...): which save it loads. The game names no save it loads.
using CreateFileW_t = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
CreateFileW_t g_create_file = nullptr;
HANDLE WINAPI on_create_file(LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security, DWORD how, DWORD flags,
                             HANDLE like) {
    const wchar_t* at = name && (access & GENERIC_READ) && !(access & GENERIC_WRITE) ? std::wcsstr(name, L"SARC") : nullptr;
    if (at && at != name && (at[-1] == L'\\' || at[-1] == L'/')) {
        std::string file;
        int separators = 0;
        for (const wchar_t* c = at; *c && separators < 2 && file.size() < 120; ++c) {
            if (*c == L'\\' || *c == L'/') {
                if (++separators == 2) break;
                file += '\\';
            } else {
                file += static_cast<char>(*c);
            }
        }
        const size_t v = file.find("\\v");
        // The file within the save: the game reads every save's "manifest", "blobs" and "1" over and over, in menus and in
        // play; only a load reads its data, "0".
        std::string rest;
        const wchar_t* tail = at + std::wcscspn(at, L"\\/");
        if (*tail) tail += 1 + std::wcscspn(tail + 1, L"\\/");
        if (*tail) ++tail;
        for (int i = 0; tail[i] && i < 95; ++i) rest += static_cast<char>(tail[i]);
        if (separators == 2 && v != std::string::npos && v + 2 < file.size() && std::isdigit(static_cast<unsigned char>(file[v + 2])) &&
            rest == "0") {
            {
                std::lock_guard<std::mutex> guard(g_snap_lock);
                g_read_save = file;
                g_read_at = GetTickCount64();
            }
            say("saves: the game reads %s (%s)", file.c_str(), rest.c_str());
        }
    }
    return g_create_file(name, access, share, security, how, flags, like);
}

bool watch_reads() {
    const MH_STATUS started = MH_Initialize();
    if (started != MH_OK && started != MH_ERROR_ALREADY_INITIALIZED) return false;
    void* at = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("kernelbase.dll"), "CreateFileW"));
    return at && MH_CreateHook(at, reinterpret_cast<void*>(&on_create_file), reinterpret_cast<void**>(&g_create_file)) == MH_OK &&
           MH_EnableHook(at) == MH_OK;
}

int setting(const char* name, int otherwise, int base = 10) {
    char value[16] = {};
    GetPrivateProfileStringA("vehicle-care", name, "", value, sizeof value, (g_dir + "vehicle-care.ini").c_str());
    return value[0] ? static_cast<int>(std::strtol(value, nullptr, base)) : otherwise;
}

// The player's car's inventory item (its ID's second half), which tells it from another car of its model; 0: none.
// Remembered by hold.h for the hand-overs.
uint64_t item_read(Vehicle car, uint64_t model) {
    uint64_t inventory = 0, id[2] = {};
    vh::invoke<void>(GET_ITEM_OF_ENTITY, car, &inventory, id);
    if (id[0] != 0x80000000 || !id[1]) return hold::item_of(car);
    if (hold::item_of(car) != id[1]) hold::tag(car, id[1], model);
    return id[1];
}

Condition look_at(Vehicle car, float level) {
    Condition c;
    c.engine = VEHICLE::GET_VEHICLE_ENGINE_HEALTH(car);
    c.body = VEHICLE::GET_VEHICLE_BODY_HEALTH(car);
    c.tank = VEHICLE::GET_VEHICLE_PETROL_TANK_HEALTH(car);
    c.fuel = level;
    c.destroyed = c.engine <= 0 || ENTITY::IS_ENTITY_DEAD(car);  // as apphook::wrecked
    for (int i = 0; i < 8; ++i) {
        if (!VEHICLE::IS_VEHICLE_WINDOW_INTACT(car, i)) c.windows |= 1u << i;
        // Tyres are not read: the game reports one burst (a mask of 65, 144) on cars whose tyres look whole, and the
        // restored burst then showed nothing, or took a tyre off a car that had them.
        if (i < 6 && VEHICLE::_IS_VEHICLE_DOOR_BROKEN(car, i)) c.doors |= 1u << i;
    }
    return c;
}

// `arrived` is the car as it came back: only what was better then than wanted is touched. `damage` holds what was last
// handed to the engine, body and tank setters.
void give(Vehicle car, const Condition& want, const Condition& seen, const Condition& arrived, Trial (&damage)[3], float capacity) {
    const auto health = [&](float wanted, float now, float came, Trial& trial, auto set) {
        if (wanted >= came || std::fabs(wanted - now) <= 0.01f) return;
        set(1 - next_damage(trial, wanted, now));
    };
    health(want.engine, seen.engine, arrived.engine, damage[0], [&](float v) { VEHICLE::SET_VEHICLE_ENGINE_HEALTH(car, v); });
    health(want.body, seen.body, arrived.body, damage[1], [&](float v) { VEHICLE::SET_VEHICLE_BODY_HEALTH(car, v); });
    health(want.tank, seen.tank, arrived.tank, damage[2], [&](float v) { VEHICLE::SET_VEHICLE_PETROL_TANK_HEALTH(car, v); });
    if (std::fabs(want.fuel - seen.fuel) > 0.2f) vh::invoke<void>(SET_PETROL_LEVEL_FRACTION, car, std::max(want.fuel / capacity, kLeastTank));
    // The hood is left to the game: it lifts it a little by itself when the engine is badly hurt.
    for (int i = 0; i < 8; ++i) {
        const unsigned bit = 1u << i;
        if (want.windows & ~seen.windows & bit) VEHICLE::REMOVE_VEHICLE_WINDOW(car, i);
        // A door, hood or boot that was off is deleted (the flag), not dropped: nothing is left lying beside the car.
        if (want.doors & ~seen.doors & bit) VEHICLE::SET_VEHICLE_DOOR_BROKEN(car, i, TRUE);
    }
}

// The game's repair leaves a hood that came off undrawn. Taking off the hood the car has and, a moment later, putting
// the same one back, as a mod shop does when another one is looked at, draws it. In one go nothing is drawn.
void refit_hood(Vehicle car) {
    // The pass runs with `ours` set (the mod reads real values); while it waits here the scripts run, and must be filtered.
    const auto wait = [](int ms) {
        apphook::ours = false;
        WAIT(ms);
        apphook::ours = true;
    };
    const int hood = vh::invoke<int>(GET_VEHICLE_PART_IN_SLOT, car, kHoodSlot);
    if (!hood) return say("repaired: no hood in its slot");
    const int with_it = vh::invoke<int>(GET_VEHICLE_PART_IN_SLOT, car, kWithHoodSlot);  // comes off along with the hood
    vh::invoke<void>(REMOVE_VEHICLE_PART, car, hood);
    wait(kHoodOffMs);
    if (!ENTITY::DOES_ENTITY_EXIST(car)) return;
    if (with_it) vh::invoke<void>(ADD_VEHICLE_PART, car, with_it);
    vh::invoke<void>(ADD_VEHICLE_PART, car, hood);
    // The hood comes back ajar and swings shut: shut it at once, and keep it shut for a few frames, so a repaired car
    // shows it closed and not slightly raised.
    for (int frame = 0; frame < 20 && ENTITY::DOES_ENTITY_EXIST(car); ++frame) {
        VEHICLE::SET_VEHICLE_DOOR_SHUT(car, 4, TRUE);
        wait(0);
    }
    say("repaired: hood %d fitted again (with %d), shut", hood, with_it);
}

// The mod's own delete of a car: the hold lets it through.
void remove_car(Vehicle car) {
    hold::bypass = true;
    ENTITY::SET_ENTITY_AS_MISSION_ENTITY(car, TRUE, TRUE);  // only the script that owns a car can delete it
    vh::invoke<void>(0x73B58F071DF56F62ull, &car);          // DELETE_VEHICLE
    if (ENTITY::DOES_ENTITY_EXIST(car)) vh::invoke<void>(0x42E65B68B32C7387ull, &car);  // DELETE_ENTITY
    hold::bypass = false;
}

void script() {
    g_keep = {setting("keep_damage", 1) != 0, setting("keep_fuel", 1) != 0};
    g_refuel_price = setting("refuel_price", 10);
    apphook::refuel_price = g_refuel_price;
    load();
    load_dents();
    hold::garages_file = g_dir + "vehicle-care-garages.txt";
    hold::load_garages();
    // The player's cars of each model, so two of one model are known for two before the game names them this session.
    each_entry([](uint64_t model, const Entry& e) {
        if (e.item) hold::learn(e.item, model);
    });
    say("vehicle-care: %zu saves remembered; keep damage %d, keep fuel %d, refuel price %d",
        g_snaps.size(), g_keep.damage, g_keep.fuel, g_refuel_price);
    say("own cars: %d of 3 tag calls watched", apphook::watch_tags(static_cast<const uint8_t*>(getGameBase())));
    // Only with the damage kept: otherwise the app's "Repair" is the way to have a car repaired.
    if (g_keep.damage) {
        apphook::note = [](const char* line) { say("%s", line); };
        say("app: %d of %d hooks placed (the damage readings for wrecks, and the driveable check for an empty tank)",
            apphook::install(static_cast<const uint8_t*>(getGameBase())), apphook::kChecks + 3);
        price::refuel_ready = apphook::submit_original && apphook::text_original;
    }

    // The game hands back the player's own car in place of the one it makes (hold.h).
    hold::enabled = setting("hold_old_car", 1) != 0;
    const bool hold_wanted = hold::enabled;
    int chapter = -1;            // past_chapter1()
    ULONGLONG chapter_at = 0;    // when to read it again
    // A car the game made anew gets its engine, tyres, windows, doors and fuel back. Its dents only with
    // restore_dents: written into a new car they do not come out reliably.
    const bool restore_damage = setting("restore_damage", 1) != 0;
    const bool restore_dents = setting("restore_dents", 0) != 0;
    hold::note = [](const char* line) { say("%s", line); };
    say("hold: hooks %s, old car %s", hold::install(static_cast<const uint8_t*>(getGameBase())) ? "placed" : "NOT placed",
        hold::enabled ? "held" : "off");
    if (getGameVersion() == kBuild && hold::enabled) {
        say("hold: repair hook %s", hold::install_fix(static_cast<uint8_t*>(getGameBase())) ? "placed" : "NOT placed");
        say("hold: %d of %d mending calls watched", hold::install_mends(static_cast<const uint8_t*>(getGameBase())), hold::kMends);
        say("hold: result hook %s", hold::install_write(static_cast<uint8_t*>(getGameBase())) ? "placed" : "NOT placed");
        say("hold: item hooks %s (two cars of one model told apart)",
            hold::install_items(static_cast<const uint8_t*>(getGameBase())) ? "placed" : "NOT placed");
        say("hold: removal hook %s", hold::install_remove(static_cast<uint8_t*>(getGameBase())) ? "placed" : "NOT placed");
    }
    // log_ids=1: what the scripts say of each car they make and tag, to tell two cars of one model apart. Logs only.
    if (setting("log_ids", 0)) {
        ids::note = [](const char* line) { say("%s", line); };
        ids::install();
        say("ids: logging on");
    }

    // The app repairs only wrecks here, so its card is made to ask nothing for repairs but theirs.
    const bool free_repairs = getGameVersion() == kBuild && g_keep.damage && restore_damage;
    price::note = [](int turned, unsigned long took) {
        // Later searches find nothing new, as they should: said once when there is nothing from the start.
        static bool told = false;
        if (turned || !told) say("price: card script changed in %d copies (%d with the Refuel card), only wrecks pay repairs (searched %lu ms)", turned, price::fueled.load(), took);
        told = true;
    };

    Run run;
    long long clock_before = 0;
    // The game's saves: a save written gets the cars as they are; a save loaded gets the cars of its own (care.h).
    g_slots = save_slots();
    g_saves_changed = FindFirstChangeNotificationA((g_dir + "..\\data").c_str(), TRUE, FILE_NOTIFY_CHANGE_DIR_NAME);
    const bool watched = g_saves_changed != INVALID_HANDLE_VALUE &&
                         RegisterWaitForSingleObject(&g_saves_wait, g_saves_changed, on_saves_changed, nullptr, INFINITE, WT_EXECUTEDEFAULT);
    say("saves: %zu game save slots seen, %s; reads %s", g_slots.size(), watched ? "watched" : "NOT watched",
        watch_reads() ? "watched" : "NOT watched (a save is known by its spot only)");
    Entity ped_was{};
    std::string load_file;  // the save file the game read for the load being matched
    ULONGLONG match_until = 0;  // a save was loaded: which one is looked for until then
    ULONGLONG settling_until = 0;  // the clock may be restored a moment after the loading screen
    bool loading = true;

    Vehicle last{};
    bool was_faded = false;  // what the player is put through, for the log
    Vector3 was_at{};
    Vector3 last_at{};
    Condition held{}, arrived{}, wanted{}, looked{};  // looked: the car as it was a look ago
    Trial damage[3];
    std::map<std::pair<uint64_t, uint64_t>, float> fuel_kept;  // each car's tank as last seen, for a hand-back from storage
    ULONGLONG holding_until = 0, try_at = 0;
    Vehicle engine_held{};  // the car whose engine is kept off on its sliver of fuel
    // The dent: what the car shows now (for the history), what is to be given back, and the pace of looking.
    shape::ShapePtr dent_seen, dent_to_give;
    ULONGLONG dent_until = 0, dent_at = 0, dent_read_at = 0, dent_early_at = 0;
    const bool dents_on = getGameVersion() == kBuild && g_keep.damage;

    ULONGLONG phone_at = 0, phone_since = 0;
    std::set<std::pair<uint64_t, uint64_t>> noticed;  // the cars taken up since the load

    Vehicle doomed{};  // the new car that is to go; asked again until it is gone
    ULONGLONG doomed_until = 0;
    std::set<std::pair<uint64_t, uint64_t>> hidden;  // stored cars (hold.h) put out of sight
    // A car handed to a script whose place is far from the player stays put away until the player is near: put down there
    // at once, cars (the game's own too) lose most of their engine to something not found yet.
    struct Waiting {
        Entity car;
        Vector3 where, turned;
        ULONGLONG told = 0;
    };
    std::vector<Waiting> waiting;
    std::vector<std::pair<Entity, ULONGLONG>> settling;  // cars brought back, kept still until the ground under them is loaded
    constexpr float kNearby = 300.0f;
    struct Pending {
        Entity old, made;
        Vector3 where, turned;
        ULONGLONG at;
    };
    std::vector<Pending> pending;  // a stored car handed over, waiting for the new car at its place to be gone
    // Which tyres are burst, and which are off the rim altogether, as two masks in a line of the log.
    const auto tyres_of = [](Vehicle car) {
        char text[48];
        unsigned burst = 0, off = 0;
        for (int w = 0; w < 8; ++w) {
            burst |= VEHICLE::IS_VEHICLE_TYRE_BURST(car, w, FALSE) ? 1u << w : 0;
            off |= VEHICLE::IS_VEHICLE_TYRE_BURST(car, w, TRUE) ? 1u << w : 0;
        }
        std::snprintf(text, sizeof text, "tyres burst %u, off the rim %u", burst, off);
        return std::string(text);
    };
    const auto place = [&](const Entity& old, const Vector3& where, const Vector3& turned, ULONGLONG at) {
        {
            const Vector3 was = ENTITY::GET_ENTITY_COORDS(old, TRUE);
            const Vector3 r = ENTITY::GET_ENTITY_ROTATION(old, 2);
            say("place: from %.2f,%.2f,%.2f turned %.1f,%.1f,%.1f to %.2f,%.2f,%.2f turned %.1f,%.1f,%.1f; %s", was.x, was.y, was.z, r.x, r.y, r.z,
                where.x, where.y, where.z, turned.x, turned.y, turned.z, tyres_of(old).c_str());
        }
        ENTITY::SET_ENTITY_COORDS_NO_OFFSET(old, where, FALSE, FALSE, TRUE, 0.0f);
        ENTITY::SET_ENTITY_ROTATION(old, turned, 2, TRUE);
        ENTITY::SET_ENTITY_VELOCITY(old, Vector3{});
        ENTITY::SET_ENTITY_COLLISION(old, TRUE, TRUE, FALSE);
        ENTITY::SET_ENTITY_VISIBLE(old, TRUE);
        // Kept still until the ground under it is loaded.
        ENTITY::SET_ENTITY_LOAD_COLLISION_FLAG(old, TRUE);
        ENTITY::FREEZE_ENTITY_POSITION(old, TRUE);
        settling.push_back({old, at + 60000});
        hidden.erase({old.a, old.b});
        say("hold: the stored car brought back, ground %s", ENTITY::HAS_COLLISION_LOADED_AROUND_ENTITY(old) ? "there" : "not loaded yet");
    };
    std::map<uint64_t, float> height_of;  // and its height
    // Where each followed car last stood still on loaded ground. When the player is moved far off, the ground under a car can
    // go before the car is put away, and the car falls through the world; it is put back here before it is frozen, or its
    // place would be under the map and the game would push it up through the ground when it comes back (a crash, a wheel off).
    struct Spot {
        Vector3 at, turned;
    };
    std::map<uint64_t, Spot> good_spot;
    std::map<uint64_t, std::pair<float, float>> health_of;  // each followed car's engine and body, to say when one is hurt
    // A car handed to a script is hurt a second time by the game: its saved damage is put on it again (the engine's damage
    // exactly doubled, 18 of 18 times), and an engine taken to nothing leaves the car dead for good. So a stored car is
    // made whole just before a car is asked for (`prepped`, what it was kept), the game's second hurt then lands on the
    // damage it should have, and what is left over is put right by trial (`undoing`), like the damage given back.
    struct Prep {
        float engine, body;
        ULONGLONG at;
    };
    std::map<uint64_t, Prep> prepped;
    struct Undo {
        Entity car;
        float engine = 0, body = 0;
        Trial trial[2];
        ULONGLONG until = 0, try_at = 0;
    };
    std::map<uint64_t, Undo> undoing;
    struct Followed {
        Entity car;
        ULONGLONG until, next;
    };
    std::vector<Followed> followed_after;  // a car just handed over, told in the log once a second for a while
    constexpr ULONGLONG kUndoMs = 6000;  // short: it must not undo a crash that comes after

    for (;;) {
        bool swapping, asking;
        {
            std::lock_guard<std::mutex> guard(hold::lock);
            asking = GetTickCount64() - hold::asked_at < 3000;
            swapping = !hold::arrivals.empty() || asking;
        }
        apphook::ours = false;
        WAIT(swapping ? 0 : 100);  // short, so a repaired car is seen at once; every frame while a car is being swapped
        apphook::ours = true;  // the mod reads the real values, not what the app is told
        Slow whole("one pass");
        const ULONGLONG now = GetTickCount64();
        if (doomed.valid()) {
            if (!ENTITY::DOES_ENTITY_EXIST(doomed)) {
                say("hold: the new car is gone");
                doomed = {};
            } else if (now < doomed_until) {
                remove_car(doomed);
            } else {
                say("hold: the new car would not go");
                doomed = {};
            }
        }

        // A loading screen can leave the same reference on a car made anew.
        hold::loading = DLC::GET_IS_LOADING_SCREEN_ACTIVE() != 0;
        if (hold::loading) {
            {
                std::lock_guard<std::mutex> guard(g_snap_lock);
                g_now_ok = false;
            }
            loading = true;
            continue;
        }
        const Ped ped = PLAYER::PLAYER_PED_ID();
        if (!ped.valid()) continue;
        {
            const bool faded = CAM::IS_SCREEN_FADED_OUT() != 0;
            if (faded != was_faded) say("event: the screen %s", faded ? "fades out" : "is back");
            was_faded = faded;
            const Vector3 here = ENTITY::GET_ENTITY_COORDS(ped, TRUE);
            if (std::hypot(here.x - was_at.x, here.y - was_at.y) > 300.0f && (was_at.x || was_at.y)) {
                say("event: you are moved %.0f m", std::hypot(here.x - was_at.x, here.y - was_at.y));
            }
            was_at = here;
        }
        const long long clock = CLOCK::VI_GET_CLOCK_EPOCH_SECONDS();
        if (loading || clock < clock_before - kSlack) {
            if (loading) {
                // A loading screen: the cars of before are gone. (A clock that jumps back, a mission quit, keeps the cars that wait.)
                waiting.clear(), pending.clear(), settling.clear(), undoing.clear(), prepped.clear();
                health_of.clear(), height_of.clear();
                // The player made anew, or the clock gone back: a save loaded (a loading screen within play keeps both). It
                // starts with the cars of its own save, once that is known, or with none.
                // A save loaded: the game read a save's data ("0"), the mod has just started, or the clock went back. Another
                // loading screen (a mission, a character switch, a death) keeps the cars. Without the game's saves found, the
                // cars are kept as well: no save would ever be known again.
                bool read_save, saves_known;
                {
                    std::lock_guard<std::mutex> guard(g_snap_lock);
                    read_save = g_read_at && now - g_read_at < 300000;
                    load_file = read_save ? g_read_save : std::string();
                    g_read_at = 0;
                    saves_known = !g_slots.empty();
                }
                const bool started = !ped_was.a && !ped_was.b;
                if (saves_known && (read_save || started || clock < clock_before - kSlack)) {
                    g_saved.clear();
                    fuel_kept.clear();
                    hold::forget_tags();
                    match_until = now + 8000;
                    chapter_at = 0;  // a save of another chapter
                    say("saves: a save is loaded (%s)", read_save ? load_file.c_str() : started ? "the mod just started" : "the clock gone back");
                } else {
                    say("saves: a loading screen within play: the cars go on as they were");
                }
            }
            loading = false;
            if (free_repairs) price::search();
            ++run.id;
            run.from = clock;
            settling_until = now + 30000;
            last = {};
            holding_until = 0;
            phone_at = 0;
            noticed.clear();
            say("play starts at game time %lld", clock);
        } else if (now < settling_until) {
            run.from = clock;
        }
        clock_before = clock;
        ped_was = ped;

        // Which save was loaded: known by its clock and the player's spot, which may both be set a moment after the loading.
        if (match_until) {
            const Vector3 me = ENTITY::GET_ENTITY_COORDS(ped, TRUE);
            std::lock_guard<std::mutex> guard(g_snap_lock);
            // The save file the game read for this load, else its spot.
            const std::string& file = load_file;
            const int found = match(g_snaps, clock, me.x, me.y, me.z, file);
            if (found >= 0) {
                const Snap& s = g_snaps[found];
                g_saved = base_of(s, clock);
                run.from = clock;
                last = {};  // the car the player is in comes back again, with its own
                noticed.clear();
                match_until = 0;
                say("saves: the save %s of game time %lld (%zu models) is loaded; game time %lld, %.0f m off", s.file.c_str(), s.clock,
                    s.cars.size(), clock, std::hypot(std::hypot(s.x - me.x, s.y - me.y), s.z - me.z));
            } else if (now >= match_until) {
                match_until = 0;
                say("saves: the save loaded (%s) at game time %lld (%.0f,%.0f,%.0f) is not one the mod saw written: no car gets "
                    "anything back from it", file.empty() ? "file not seen" : file.c_str(), clock, me.x, me.y, me.z);
            }
        }
        // The cars as they are now, for a save written meanwhile (on_saves_changed).
        {
            const Vector3 me = ENTITY::GET_ENTITY_COORDS(ped, TRUE);
            Snap now_snap = snapshot(g_saved, run, clock, me.x, me.y, me.z);
            std::lock_guard<std::mutex> guard(g_snap_lock);
            g_now = std::move(now_snap);
            g_now_ok = !match_until;
            if (g_now_ok && !g_skipped.empty()) {
                for (const std::string& file : g_skipped) {
                    Snap s = g_now;
                    s.file = file;
                    keep_snap(g_snaps, std::move(s));
                    say("saves: %s, written during the load, kept with the cars as they are now", file.c_str());
                }
                g_skipped.clear();
                save();
            }
        }

        // Cars the scripts think deleted are kept out of sight until they are asked for again (hold.h).
        {
            std::vector<hold::Car> known;
            {
                std::lock_guard<std::mutex> guard(hold::lock);
                known = hold::cars;
            }
            // A car not looked at yet: its model, and an earlier one of the same model has had its day.
            for (hold::Car& car : known) {
                if (car.model || !ENTITY::DOES_ENTITY_EXIST(car.ref)) continue;
                const uint64_t model = vh::invoke<uint64_t>(GET_ENTITY_MODEL_KEY, car.ref);
                // Another car of the model with an item of its own is another of the player's cars, not this one's past.
                const uint64_t mine = item_read(car.ref, model);
                // A car just made is tagged with its item a moment later: until then it could be taken for a new copy of
                // the player's other car of the model, which would go (the stored car its garage asks for next).
                if (!mine && hold::just_made(car.ref)) continue;
                std::vector<Entity> old;
                {
                    std::lock_guard<std::mutex> guard(hold::lock);
                    for (auto it = hold::cars.begin(); it != hold::cars.end();) {
                        if (it->ref == car.ref) it->model = model;
                        const uint64_t theirs = it->ref == car.ref ? 0 : hold::tag_locked(it->ref);
                        if (it->ref != car.ref && it->model == model && (!mine || !theirs || mine == theirs)) {
                            if (it->stored) old.push_back(it->ref);
                            it = hold::cars.erase(it);
                        } else {
                            ++it;
                        }
                    }
                }
                car.model = model;  // for the lines below
                for (const Entity& ref : old) remove_car(ref);
                say("hold: car %llx:%llx is model %llx, item %llx", car.ref.a, car.ref.b, model, mine);
            }
            for (const hold::Car& car : known) {
                const bool there = ENTITY::DOES_ENTITY_EXIST(car.ref) != 0;
                if (!car.stored && there) {
                    // The script has it again (handed over): shown unless it waits to be put at its place. A script may switch
                    // its collision back on while it is still invisible: a car that is there to bump into, and not to be seen.
                    bool held_back = false;
                    for (const auto& w : waiting) held_back |= w.car == car.ref;
                    for (const auto& p : pending) held_back |= p.old == car.ref;
                    {
                        std::lock_guard<std::mutex> guard(hold::lock);  // just handed over, not yet seen to
                        for (const hold::Arrival& a : hold::arrivals) held_back |= a.old == car.ref;
                    }
                    if (!held_back && hidden.erase({car.ref.a, car.ref.b})) {
                        ENTITY::SET_ENTITY_VISIBLE(car.ref, TRUE);
                        ENTITY::SET_ENTITY_COLLISION(car.ref, TRUE, TRUE, FALSE);
                        ENTITY::SET_ENTITY_LOAD_COLLISION_FLAG(car.ref, TRUE);
                        ENTITY::FREEZE_ENTITY_POSITION(car.ref, TRUE);  // until the ground is there
                        settling.push_back({car.ref, now + 60000});
                        say("hold: car %llx is the script's again and not waiting: shown", car.ref.b);
                    }
                    continue;
                }
                if (!there || look_at(car.ref, 0).destroyed) {
                    // A wreck is not handed back: the game's new, repaired car is what comes then.
                    say("hold: %s car of model %llx, %llx, is %s", car.stored ? "stored" : "followed", car.model, car.ref.b,
                        there ? "a wreck: let go" : "gone");
                    {
                        std::lock_guard<std::mutex> guard(hold::lock);
                        for (auto it = hold::cars.begin(); it != hold::cars.end(); ++it) {
                            if (it->ref == car.ref) {
                                hold::cars.erase(it);
                                break;
                            }
                        }
                    }
                    if (there) remove_car(car.ref);
                } else if (hidden.insert({car.ref.a, car.ref.b}).second) {
                    // Made the mod's own: left to the script that made it, the game takes it away when that script ends.
                    ENTITY::SET_ENTITY_AS_MISSION_ENTITY(car.ref, TRUE, TRUE);
                    ENTITY::FREEZE_ENTITY_POSITION(car.ref, TRUE);
                    const Vector3 now_at = ENTITY::GET_ENTITY_COORDS(car.ref, TRUE);
                    if (const auto spot = good_spot.find(car.ref.b); spot != good_spot.end() && now_at.z < spot->second.at.z - 2.0f &&
                                                       std::hypot(now_at.x - spot->second.at.x, now_at.y - spot->second.at.y) < 5.0f) {
                        ENTITY::SET_ENTITY_COORDS_NO_OFFSET(car.ref, spot->second.at, FALSE, FALSE, TRUE, 0.0f);
                        ENTITY::SET_ENTITY_ROTATION(car.ref, spot->second.turned, 2, TRUE);
                        say("hold: car %llx had fallen to height %.1f: put back where it stood (%.1f)", car.ref.b, now_at.z, spot->second.at.z);
                    }
                    ENTITY::SET_ENTITY_VISIBLE(car.ref, FALSE);
                    ENTITY::SET_ENTITY_COLLISION(car.ref, FALSE, FALSE, FALSE);
                    const Vector3 stands = ENTITY::GET_ENTITY_COORDS(car.ref, TRUE);
                    {
                        std::lock_guard<std::mutex> guard(hold::lock);
                        for (hold::Car& c : hold::cars) {
                            if (c.ref == car.ref) c.at[0] = stands.x, c.at[1] = stands.y, c.at[2] = stands.z;
                        }
                    }
                    say("hold: car of model %llx put away at %.0f,%.0f; %s", car.model, stands.x, stands.y, tyres_of(car.ref).c_str());
                }
            }
        }
        // The game's own removal of the followed cars is not run (hold.h).
        if (getGameVersion() == kBuild && hold::enabled) {
            std::vector<hold::Car> followed;
            {
                std::lock_guard<std::mutex> guard(hold::lock);
                followed = hold::cars;
            }
            size_t n = 0;
            for (const hold::Car& car : followed) {
                if (!ENTITY::DOES_ENTITY_EXIST(car.ref)) {
                    health_of.erase(car.ref.b), height_of.erase(car.ref.b), good_spot.erase(car.ref.b), prepped.erase(car.ref.b), undoing.erase(car.ref.b);
                    continue;
                }
                if (n < std::size(hold::kept)) hold::kept[n++] = hold::struct_of(static_cast<uint8_t*>(getGameBase()), car.ref);
                // Who hurts a car the mod is not looking at is not known: say when, and where it stands.
                const float engine = VEHICLE::GET_VEHICLE_ENGINE_HEALTH(car.ref), body = VEHICLE::GET_VEHICLE_BODY_HEALTH(car.ref);
                auto& was = health_of.try_emplace(car.ref.b, engine, body).first->second;
                const Vector3 there = ENTITY::GET_ENTITY_COORDS(car.ref, TRUE);
                if (!car.stored) {  // where it stands, for a garage asking for the car parked there (hold.h)
                    std::lock_guard<std::mutex> guard(hold::lock);
                    for (hold::Car& c : hold::cars) {
                        if (c.ref == car.ref) c.at[0] = there.x, c.at[1] = there.y, c.at[2] = there.z;
                    }
                }
                float& was_z = height_of.try_emplace(car.ref.b, there.z).first->second;
                if (car.prepared_at) {  // made whole by hold.h when a car was asked for: `was` is what it was
                    {
                        std::lock_guard<std::mutex> guard(hold::lock);
                        for (hold::Car& one : hold::cars) {
                            if (one.ref == car.ref) one.prepared_at = 0;
                        }
                    }
                    if (!undoing.count(car.ref.b)) {
                        prepped[car.ref.b] = {was.first, was.second, car.prepared_at};
                        say("hold: car %llx made whole when a car was asked for (it was engine %.2f, body %.2f)", car.ref.b, was.first, was.second);
                    }
                }
                const bool ours_now = prepped.count(car.ref.b) || undoing.count(car.ref.b);  // not hurt, put so
                if (const auto p = prepped.find(car.ref.b); p != prepped.end()) {
                    if (!car.stored && car.kept_until > now) {  // handed over: the game's second hurt follows
                        Undo& u = undoing[car.ref.b];
                        u.car = car.ref;
                        u.engine = p->second.engine;
                        u.body = p->second.body;
                        u.until = now + kUndoMs;
                        u.try_at = now + 1500;  // after the game's hurt
                        followed_after.push_back({car.ref, now + 45000, now});
                        say("hold: car %llx handed over: to be put to engine %.2f, body %.2f; %s", car.ref.b, u.engine, u.body, tyres_of(car.ref).c_str());
                        prepped.erase(p);
                    } else if (!asking && now - p->second.at > 4000) {  // not the one asked for
                        Undo& u = undoing[car.ref.b];
                        u.car = car.ref;
                        u.engine = p->second.engine;
                        u.body = p->second.body;
                        u.until = now + kUndoMs;
                        say("hold: car %llx not asked for: put back to engine %.2f, body %.2f", car.ref.b, u.engine, u.body);
                        prepped.erase(p);
                    }
                }
                const bool hurt_now = !ours_now && (engine < was.first - 0.05f || body < was.second - 0.05f);
                if (hurt_now) {
                    const Vector3 me = ENTITY::GET_ENTITY_COORDS(ped, TRUE);
                    say("hold: followed car %llx of model %llx hurt: engine %.2f -> %.2f, body %.2f -> %.2f; %s, %.0f m from you",
                        car.ref.b, car.model, was.first, engine, was.second, body,
                        hidden.count({car.ref.a, car.ref.b}) ? "put away" : "standing", std::hypot(there.x - me.x, there.y - me.y));
                    float nearest = 1e9f;
                    for (const hold::Car& other : followed) {
                        if (other.ref == car.ref || !ENTITY::DOES_ENTITY_EXIST(other.ref)) continue;
                        const Vector3 o = ENTITY::GET_ENTITY_COORDS(other.ref, TRUE);
                        nearest = std::min(nearest, std::hypot(std::hypot(there.x - o.x, there.y - o.y), there.z - o.z));
                    }
                    say("hold:   height %.1f -> %.1f, speed %.1f, in the air %d, %.1f m above ground, ground %s, nearest other followed car %.1f m",
                        was_z, there.z, ENTITY::GET_ENTITY_SPEED(car.ref), ENTITY::IS_ENTITY_IN_AIR(car.ref) != 0,
                        ENTITY::GET_ENTITY_HEIGHT_ABOVE_GROUND(car.ref, TRUE),
                        ENTITY::HAS_COLLISION_LOADED_AROUND_ENTITY(car.ref) ? "loaded" : "not loaded", nearest);
                    say("hold:   on fire %d, in water %d (%.2f under), visible %d, tank %.2f, entity health %d",
                        FIRE::IS_ENTITY_ON_FIRE(car.ref) != 0, ENTITY::IS_ENTITY_IN_WATER(car.ref) != 0,
                        ENTITY::GET_ENTITY_SUBMERGED_LEVEL(car.ref), ENTITY::IS_ENTITY_VISIBLE(car.ref) != 0,
                        VEHICLE::GET_VEHICLE_PETROL_TANK_HEALTH(car.ref), ENTITY::GET_ENTITY_HEALTH(car.ref));
                }
                was_z = there.z;
                if (!hidden.count({car.ref.a, car.ref.b}) && ENTITY::GET_ENTITY_SPEED(car.ref) < 0.3f && !ENTITY::IS_ENTITY_IN_AIR(car.ref) &&
                    ENTITY::HAS_COLLISION_LOADED_AROUND_ENTITY(car.ref)) {
                    good_spot[car.ref.b] = {there, ENTITY::GET_ENTITY_ROTATION(car.ref, 2)};
                }
                if (!prepped.count(car.ref.b)) was = {engine, body};
                // The game's repair job knows a car by its skeleton. A wreck has none here: the app's repair of it is run.
                const uint64_t cells[2] = {car.ref.a, car.ref.b};
                const uint64_t skeleton = dents_on && !apphook::wrecked(cells) ? dents::skeleton_of(car.ref) : 0;
                std::lock_guard<std::mutex> guard(hold::lock);
                for (hold::Car& one : hold::cars) {
                    if (one.ref == car.ref) one.skeleton = skeleton;
                }
            }
            while (n < std::size(hold::kept)) hold::kept[n++] = 0;
        }
        for (auto it = undoing.begin(); it != undoing.end();) {
            Undo& u = it->second;
            if (!ENTITY::DOES_ENTITY_EXIST(u.car) || now >= u.until) {
                it = undoing.erase(it);
                continue;
            }
            // Not before the setters have taken effect and the game has done its part: right at the hand-over the car still reads
            // as it was, and a car found so then would be let go just before it is made whole.
            if (now < u.try_at) {
                ++it;
                continue;
            }
            const float engine = VEHICLE::GET_VEHICLE_ENGINE_HEALTH(u.car), body = VEHICLE::GET_VEHICLE_BODY_HEALTH(u.car);
            const bool engine_low = std::fabs(u.engine - engine) > 0.02f, body_low = std::fabs(u.body - body) > 0.02f;
            if (!engine_low && !body_low) {
                say("hold: the car's health is as it was: engine %.2f, body %.2f", engine, body);
                it = undoing.erase(it);
                continue;
            }
            if (now >= u.try_at) {
                if (engine_low) VEHICLE::SET_VEHICLE_ENGINE_HEALTH(u.car, 1 - next_damage(u.trial[0], u.engine, engine));
                if (body_low) VEHICLE::SET_VEHICLE_BODY_HEALTH(u.car, 1 - next_damage(u.trial[1], u.body, body));
                u.try_at = now + 300;  // a setter takes effect after the frame it is called in
                say("hold: putting the car's health back: engine %.2f (now %.2f), body %.2f (now %.2f)", u.engine, engine, u.body, body);
            }
            ++it;
        }

        for (auto it = waiting.begin(); it != waiting.end();) {
            bool stored = false;
            {
                std::lock_guard<std::mutex> guard(hold::lock);
                for (const hold::Car& car : hold::cars) stored |= car.ref == it->car && car.stored;
            }
            if (!ENTITY::DOES_ENTITY_EXIST(it->car) || stored) {
                it = waiting.erase(it);  // gone, or put away again by the script
                continue;
            }
            const Vector3 me = ENTITY::GET_ENTITY_COORDS(ped, TRUE);
            const Vector3 here = ENTITY::GET_ENTITY_COORDS(it->car, TRUE);
            const bool near_place = std::hypot(it->where.x - me.x, it->where.y - me.y) < kNearby;
            // The car stands where it was left, which need not be the place the game made its new car at: near it, it is shown
            // where it stands (the ground there is loaded, the player is there).
            const bool near_car = std::hypot(here.x - me.x, here.y - me.y) < kNearby;
            if (!near_place && !near_car) {
                if (now >= it->told + 5000) {
                    it->told = now;
                    say("hold: a car waits: place %.0f,%.0f, it stands at %.0f,%.0f, you at %.0f,%.0f", it->where.x, it->where.y, here.x, here.y, me.x, me.y);
                }
                ++it;
                continue;
            }
            if (near_place) {
                say("hold: you are near the place of a waiting car: put there");
                place(it->car, it->where, it->turned, now);
            } else {
                say("hold: you are near a waiting car, not near its place: shown where it stands");
                place(it->car, here, ENTITY::GET_ENTITY_ROTATION(it->car, 2), now);
            }
            it = waiting.erase(it);
        }
        for (auto it = followed_after.begin(); it != followed_after.end();) {
            if (now >= it->until || !ENTITY::DOES_ENTITY_EXIST(it->car)) {
                it = followed_after.erase(it);
                continue;
            }
            if (now >= it->next) {
                it->next = now + 1000;
                const Vector3 p = ENTITY::GET_ENTITY_COORDS(it->car, TRUE), me = ENTITY::GET_ENTITY_COORDS(ped, TRUE);
                say("after: car %llx at %.1f,%.1f,%.1f (%.0f m from you), visible %d, frozen %d, doors lock %d, driveable %d, mission entity %d, alpha %d",
                    it->car.b, p.x, p.y, p.z, std::hypot(p.x - me.x, p.y - me.y), ENTITY::IS_ENTITY_VISIBLE(it->car) != 0,
                    ENTITY::_IS_ENTITY_FROZEN(it->car) != 0, VEHICLE::GET_VEHICLE_DOOR_LOCK_STATUS(it->car),
                    VEHICLE::IS_VEHICLE_DRIVEABLE(it->car, FALSE, FALSE) != 0, ENTITY::IS_ENTITY_A_MISSION_ENTITY(it->car) != 0,
                    ENTITY::GET_ENTITY_ALPHA(it->car));
            }
            ++it;
        }
        for (auto it = settling.begin(); it != settling.end();) {
            const bool exists = ENTITY::DOES_ENTITY_EXIST(it->first) != 0;
            if (exists && !ENTITY::HAS_COLLISION_LOADED_AROUND_ENTITY(it->first) && now < it->second) {
                ++it;
                continue;
            }
            if (exists) {
                ENTITY::FREEZE_ENTITY_POSITION(it->first, FALSE);
                say("hold: the ground is there, a car let go");
            }
            it = settling.erase(it);
        }
        // A script was handed a stored car in place of a new one (hold.h): it is moved there, and the new one goes.
        {
            std::vector<hold::Arrival> swaps;
            {
                std::lock_guard<std::mutex> guard(hold::lock);
                swaps.swap(hold::arrivals);
            }
            for (const hold::Arrival& a : swaps) {
                const Entity old = a.old;
                if (!ENTITY::DOES_ENTITY_EXIST(a.made) || !ENTITY::DOES_ENTITY_EXIST(old)) {
                    say("hold: a car is gone before the swap");
                    continue;
                }
                const Vector3 where = ENTITY::GET_ENTITY_COORDS(a.made, TRUE);
                const Vector3 turned = ENTITY::GET_ENTITY_ROTATION(a.made, 2);
                remove_car(a.made);  // first, so the two are never inside each other
                doomed = a.made;
                doomed_until = now + 10000;
                pending.push_back({old, a.made, where, turned, now});
            }
        }
        // The stored car is put there only once the new car is gone: it is made at that very spot, and two cars in one place
        // is a crash (the sound, the glass).
        for (auto it = pending.begin(); it != pending.end();) {
            if (ENTITY::DOES_ENTITY_EXIST(it->made) && now < it->at + 3000) {
                ++it;
                continue;
            }
            const Entity old = it->old;
            Vector3 where = it->where, turned = it->turned;
            it = pending.erase(it);
            if (!ENTITY::DOES_ENTITY_EXIST(old)) continue;
            // The new car's spot can be far below or above the street (30 m under it, in the sea, in one run): the stored car
            // would come back out of reach and drowned. Then it is shown where it stands.
            const Vector3 stands = ENTITY::GET_ENTITY_COORDS(old, TRUE);
            if (std::fabs(where.z - stands.z) > 15.0f && std::hypot(where.x - stands.x, where.y - stands.y) < kNearby) {
                say("hold: the stored car's place is %.0f m off in height: shown where it stands", where.z - stands.z);
                where = stands;
                turned = ENTITY::GET_ENTITY_ROTATION(old, 2);
            }
            for (auto w = waiting.begin(); w != waiting.end();) w = w->car == old ? waiting.erase(w) : w + 1;
            const Vector3 me = ENTITY::GET_ENTITY_COORDS(ped, TRUE);
            const float away = std::hypot(where.x - me.x, where.y - me.y);
            if (away >= kNearby) {
                waiting.push_back({old, where, turned});
                say("hold: the stored car's place (%.0f,%.0f) is %.0f m from you: it waits, put away", where.x, where.y, away);
                continue;
            }
            place(old, where, turned, now);
        }

        // ---- The phone.
        if (PED::IS_PED_RUNNING_MOBILE_PHONE_TASK(ped, FALSE) || PED::IS_PED_RUNNING_MOBILE_PHONE_TASK(ped, TRUE)) {
            phone_at = now;
            if (!phone_since) {
                phone_since = now;
                if (free_repairs) price::search();  // the card's script may have been loaded anew
            }
        } else {
            phone_since = 0;
        }
        apphook::phone = phone_at != 0 && now - phone_at < 3000;
        if (now >= chapter_at) {
            Slow read("chapter");
            const int was = chapter;
            chapter = past_chapter1();
            // In chapter 1 read again each minute (it may end); past it, only after a save is loaded; not known, now and then.
            chapter_at = chapter == 1 ? ~0ull : now + (chapter == 0 ? 60000 : 600000);
            if (chapter != was) {
                say(chapter == 0 ? "story: chapter 1 (no garages, no app): the mod is off"
                    : chapter == 1 ? "story: past chapter 1: the mod is on" : "story: the chapter is not known: the mod is on");
            }
            hold::enabled = hold_wanted && chapter != 0;
        }
        if (chapter == 0) continue;
        if (match_until) continue;  // the car waits until its save is known
        const bool inside = PED::IS_PED_IN_ANY_VEHICLE(ped, FALSE, FALSE, FALSE) != 0;
        {
            const Entity in = inside ? PED::GET_VEHICLE_PED_IS_USING(ped, FALSE) : Entity{};
            std::lock_guard<std::mutex> guard(hold::lock);
            hold::sat = in;
            apphook::seated[0] = in.a, apphook::seated[1] = in.b;
        }

        Vehicle car = inside ? PED::GET_VEHICLE_PED_IS_USING(ped, FALSE) : PLAYER::GET_PLAYERS_LAST_VEHICLE();
        // A car the app brought, or one standing there after a load, is not the last vehicle until it is entered: look
        // through the cars the game has tagged as the player's for one of a remembered model not yet noticed.
        // (GET_CLOSEST_VEHICLE did this before, and faulted with a game lock held.)
        if (!inside) {
            const bool no_car = !car.valid() || !ENTITY::DOES_ENTITY_EXIST(car);
            if (now < holding_until && last.valid() && ENTITY::DOES_ENTITY_EXIST(last)) {
                car = last;
            } else {
                const Vector3 me_now = ENTITY::GET_ENTITY_COORDS(ped, TRUE);
                bool picked = false;
                for (int i = 0; i < OwnCars::kMost; ++i) {
                    const Vehicle found{apphook::own.a[i], apphook::own.b[i]};
                    if (!found.valid() || !ENTITY::DOES_ENTITY_EXIST(found)) continue;
                    if (noticed.count({found.a, found.b})) {
                        if (no_car) car = found;
                        continue;
                    }
                    const Vector3 there = ENTITY::GET_ENTITY_COORDS(found, TRUE);
                    const float away = std::hypot(there.x - me_now.x, there.y - me_now.y);
                    const uint64_t model = vh::invoke<uint64_t>(GET_ENTITY_MODEL_KEY, found);
                    if (away > 200.0f || !g_saved.count(model)) continue;
                    say("found a car: model %llx, %.0f m away", model, away);
                    car = found;
                    picked = true;
                    break;
                }
                // A car the game has named as one of the player's (hold.h), out in the world: a delivery the tag calls did
                // not mark. Given its condition as it arrives, not when it is entered.
                if (!picked) {
                    std::vector<hold::Car> mine;
                    {
                        std::lock_guard<std::mutex> guard(hold::lock);
                        mine = hold::cars;
                    }
                    for (const hold::Car& one : mine) {
                        if (one.stored || noticed.count({one.ref.a, one.ref.b}) || !hold::item_of(one.ref) ||
                            !ENTITY::DOES_ENTITY_EXIST(one.ref)) {
                            continue;
                        }
                        const Vector3 there = ENTITY::GET_ENTITY_COORDS(one.ref, TRUE);
                        const float away = std::hypot(there.x - me_now.x, there.y - me_now.y);
                        if (away > 200.0f || (!g_saved.count(one.model) && !apphook::fuel_due)) continue;
                        say("found a car by its item: model %llx, %.0f m away", one.model, away);
                        car = one.ref;
                        break;
                    }
                }
            }
        }
        if (!car.valid() || !ENTITY::DOES_ENTITY_EXIST(car)) {
            last = {};
            continue;
        }

        float capacity = 0, level = 0;
        vh::invoke<void>(GET_PETROL_CAPACITY_AND_LEVEL, car, &capacity, &level);
        // Nothing read: a car still loading. Bikes and boats without a tank report no capacity.
        if (capacity <= 0 || !std::isfinite(level)) continue;
        apphook::know(car.a, car.b, level <= capacity * 0.01f);
        // The game flags a car as a wreck the first time its tank reads exactly nothing, and only a repair takes the flag off.
        // So the tank never reaches nothing: a sliver stays, and the engine is kept off while only the sliver is left.
        if (level < capacity * kLeastTank * 0.99f) {
            vh::invoke<void>(SET_PETROL_LEVEL_FRACTION, car, kLeastTank);
            level = capacity * kLeastTank;
        }
        if (level <= capacity * kLeastTank * 1.5f && inside) {
            const Entity in = PED::GET_VEHICLE_PED_IS_USING(ped, FALSE);
            if (in.a == car.a && in.b == car.b) {
                VEHICLE::SET_VEHICLE_ENGINE_ON(car, FALSE, TRUE, TRUE);
                engine_held = car;
            }
        } else if (engine_held == car) {
            // Fuel again: the engine may be started as usual (the hold above also kept it from starting by itself).
            VEHICLE::SET_VEHICLE_ENGINE_ON(car, FALSE, TRUE, FALSE);
            engine_held = {};
        }
        // Its health is being put right (hold.h made it whole as it was handed over): that is no repair, and not its condition.
        if (prepped.count(car.b) || undoing.count(car.b)) continue;
        Condition seen = look_at(car, level);

        const uint64_t key = vh::invoke<uint64_t>(GET_ENTITY_MODEL_KEY, car);
        // Its inventory item, which tells it from another car of its model. A car the game has just made is tagged with it
        // a moment later: until then it is not looked at, or it could be given another car's condition.
        const uint64_t item = item_read(car, key);
        // Nor is one of a model whose cars the mod tells apart by item, until its own is known: after a load the game makes
        // the player's cars and names them a moment later, and until then one could take the other's condition.
        if (!item && hold::just_made(car)) continue;
        if (!item) {
            const auto had = g_saved.find(key);
            if (had != g_saved.end() && std::any_of(had->second.begin(), had->second.end(), [](const Entry& e) { return e.item != 0; })) continue;
        }
        // What was kept under the lower half of the key is moved to the whole one.
        if (const auto old = g_saved.find(key & 0xFFFFFFFF); key >> 32 && old != g_saved.end()) {
            g_saved[key] = std::move(old->second);
            g_saved.erase(old);
        }

        const Vector3 at = ENTITY::GET_ENTITY_COORDS(car, TRUE);
        const float moved = std::hypot(at.x - last_at.x, at.y - last_at.y);
        const bool same = car == last;

        // A stored car handed over stays where it was and is the same car, but the game sets its tank again: as good as come back.
        const bool handed = apphook::handed_at && now - apphook::handed_at < 20000 && car.a == apphook::handed[0] && car.b == apphook::handed[1];
        if (handed) apphook::handed_at = 0;  // the 5 s hold below keeps the tank as it was against the game's later setting
        const bool back = came_back(same, moved);
        const bool mended = !back && now >= holding_until && repaired(looked, seen);
        const bool hood_was_off = (looked.doors & 16) != 0;
        looked = seen;
        // Only a hood that came off needs fitting again; taking off a hood that is on a repaired car undoes its cage.
        if (mended && hood_was_off) refit_hood(car);
        if (!same) dent_seen = dent_to_give = nullptr;
        last = car;
        last_at = at;
        // A car with an inventory item is one of the player's own.
        if (hold::enabled && inside && (hold::has(car.a, car.b) || item)) hold::follow(car);

        if (back && apphook::fuel_due) {
            const uint64_t paid[2] = {apphook::refuel_ref[0], apphook::refuel_ref[1]};
            if (!(paid[0] == car.a && paid[1] == car.b) && !apphook::there(paid)) {
                apphook::refuel_ref[0] = car.a, apphook::refuel_ref[1] = car.b;  // the car paid for was made anew: this is it
            }
        }
        if (back) {
            noticed.insert({car.a, car.b});
            say("car %llx ref %llx:%llx: engine %.2f body %.2f fuel %.1f of %.0f", key, car.a, car.b, seen.engine, seen.body,
                seen.fuel, capacity);
            holding_until = 0;
            const auto found = g_saved.find(key);
            const Entry* had = nullptr;
            if (found != g_saved.end()) {
                had = recall(found->second, run, clock, car.a, car.b, [&](const Entry& e) {
                    const Vehicle other{e.ref_a, e.ref_b};
                    return e.run == run.id && other != car && ENTITY::DOES_ENTITY_EXIST(other);
                }, item, hold::twins(key));
                say("car %llx at game time %lld: %s", key, clock,
                    had ? "is back" : "nothing to give back (a twin, or a save from before it was seen)");
            }
            // Kept per car. Another car of the same model gets it only when the game calls it the player's own (a
            // delivery of that car): a rental or a stranger's car starts as it is.
            if (had && Vehicle{had->ref_a, had->ref_b} != car && !hold::has(car.a, car.b) && !item) {
                say("another car of this model, not the player's own: nothing given back");
                had = nullptr;
            }
            if (had || item) {
                if (hold::enabled) hold::follow(car);
            }
            if (had) {
                held = had->c;
                held.tyres = 0;  // see look_at: old records of the file may still hold some
                // Held for a few seconds: a delivery may repair the car after it has appeared.
                holding_until = now + 5000;
                arrived = seen;
                wanted = restore(seen, held, Keep{g_keep.damage && restore_damage, g_keep.fuel});
                // A wreck's repair: the game gives a fifth of a tank, the card says a tenth. With the Refuel card off (price 0) the game's fifth stays.
                if (had->c.destroyed && apphook::refuel_price > 0 && capacity > 0) wanted.fuel = capacity * 0.1f;
                damage[0] = damage[1] = damage[2] = {};
                try_at = 0;
                // A destroyed car comes back repaired by the game, and with it no dents.
                const bool keeps_shape = !had->c.destroyed;
                dent_seen = keeps_shape ? had->dent : nullptr;
                dent_to_give = restore_dents && dents_on && keeps_shape ? had->dent : nullptr;
                dent_until = now + 20000;
                dent_at = now + 5500;  // after the damage has been given back
                dent_early_at = now + 1000;  // and once at once, so the dent shows early; the later one makes sure
                say("shape: %s", had->dent ? "one is kept for this car" : "none kept for this car");
                say("had ref %llx:%llx engine %.2f body %.2f tank %.2f fuel %.1f glass %u tyres %u doors %u; comes as engine "
                    "%.2f body %.2f tank %.2f fuel %.1f glass %u tyres %u doors %u",
                    had->ref_a, had->ref_b, held.engine, held.body, held.tank, held.fuel, held.windows, held.tyres, held.doors,
                    seen.engine, seen.body, seen.tank, seen.fuel, seen.windows, seen.tyres, seen.doors);
            }
        }

        // Handed back from storage: only its tank is put back as it was when it was put away (the game sets it anew).
        if (handed && !back && g_keep.fuel) {
            const auto kept = fuel_kept.find({car.a, car.b});
            if (kept != fuel_kept.end()) {
                arrived = wanted = seen;
                wanted.fuel = kept->second;
                damage[0] = damage[1] = damage[2] = {};
                try_at = 0;
                holding_until = now + 5000;
                say("handed back: fuel %.1f put back (the game gave %.1f)", kept->second, seen.fuel);
            }
        }
        if (now >= holding_until && !handed) fuel_kept[{car.a, car.b}] = seen.fuel;

        if (now < holding_until) {
            // Half a second apart: a setter takes effect after the frame it is called in.
            if (now >= try_at && differs(wanted, seen)) {
                give(car, wanted, seen, arrived, damage, capacity);
                try_at = now + 500;
                say("giving back: engine %.2f (now %.2f) body %.2f (now %.2f) tank %.2f (now %.2f) fuel %.1f glass %u tyres %u "
                    "doors %u (now %u %u %u)", wanted.engine, seen.engine, wanted.body, seen.body, wanted.tank, seen.tank,
                    wanted.fuel, wanted.windows, wanted.tyres, wanted.doors, seen.windows, seen.tyres, seen.doors);
            }
            seen = wanted;
        }

        // ---- A paid request for fuel: the car it was for gets its tenth as soon as the mod sees it (near, or when it arrives).
        if (apphook::fuel_due && now >= apphook::fuel_due) apphook::fuel_due = 0;
        if (apphook::fuel_due && car.a == apphook::refuel_ref[0] && car.b == apphook::refuel_ref[1]) {
            // Exactly a tenth, held for a while: the game's delivery adds fuel of its own a moment after the press.
            apphook::fuel_due = 0;
            if (now >= holding_until) arrived = wanted = seen, damage[0] = damage[1] = damage[2] = {};
            wanted.fuel = capacity * 0.1f;
            try_at = 0;
            holding_until = std::max<ULONGLONG>(holding_until, now + 10000);
            apphook::know(car.a, car.b, false);
            fuel_kept[{car.a, car.b}] = wanted.fuel;  // a hand-back now puts back the tenth, not the empty tank
            say("refuel: paid for, a tenth put in (it read %.1f)", seen.fuel);
        }


        // ---- The dent: given back to a car that came back, and kept from the car as it is.
        if (dent_to_give && now >= dent_until) dent_to_give = nullptr;
        if (dent_to_give && dent_early_at && now >= dent_early_at) {
            dent_early_at = 0;
            std::string what;
            const dents::Gave gave = shape::give(car, *dent_to_give, &what);
            say("shape: early give, %s: %s", gave == dents::Gave::Wait ? "not yet" : "given", what.c_str());
        }
        if (dent_to_give && now >= dent_at) {
            // Every half second until the car is there to be given it.
            dent_at = now + 500;
            Slow slow("shape give");
            std::string what;
            const dents::Gave gave = shape::give(car, *dent_to_give, &what);
            say("shape: %zu bytes, %s: %s", dent_to_give->size(), gave == dents::Gave::Wait ? "not yet" : "given", what.c_str());
            if (gave != dents::Gave::Wait) {
                dent_seen = dent_to_give;
                dent_to_give = nullptr;
            }
        } else if (dents_on && !dent_to_give && now >= dent_read_at) {
            dent_read_at = now + 1000;
            Slow slow("shape read");
            const shape::Reading r = shape::read(car);
            if (dents::ms_lookup + dents::ms_rest > 15) say("slow detail: lookup %.0f ms, the rest %.0f ms", dents::ms_lookup, dents::ms_rest);
            if (r.known && !same_dent(dent_seen, r.shape)) dent_seen = r.shape;
        }
        Entry now_entry{clock, seen, car.a, car.b};
        now_entry.dent = dent_seen;
        now_entry.item = item;
        if (remember(g_saved[key], now_entry, run)) trim_dents(g_saved[key], run.id);
    }
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        char path[MAX_PATH] = {};
        GetModuleFileNameA(module, path, MAX_PATH);
        g_dir = path;
        g_dir.erase(g_dir.find_last_of("\\/") + 1);
        scriptRegister(module, script);
    } else if (reason == DLL_PROCESS_DETACH) {
        scriptUnregister(module);
        price::unlay();  // before the hook it asks goes
        apphook::remove();
        if (g_saves_wait) UnregisterWaitEx(g_saves_wait, INVALID_HANDLE_VALUE);  // a call under way finishes first
        if (g_saves_changed != INVALID_HANDLE_VALUE) FindCloseChangeNotification(g_saves_changed);
    }
    return TRUE;
}
