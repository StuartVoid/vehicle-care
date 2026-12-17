# vehicle-care

A ViceHook plugin: cars keep their damage and fuel between deliveries, garages and saves.

It watches the car you are in, or were last in, and remembers its condition. When that car comes back as a new one
(delivered by phone, taken from a garage, or after loading a save), it gets back no more than what it had. While you
sit in a car nothing is held: gas stations and body shops work as usual.

- **The same car back** (`hold_old_car=1`, Xbox Series build 1.0.2.1): a car asked for in the delivery app or taken
  from a garage is the one you left, dents and parts included. The game's own delete of it is not run, and the car is
  handed back in place of the new one. The game's own removal of it (when you leave a garage, or a mission starts)
  is refused too.
  - A script cannot repair it: the app's and the garages' repair calls (engine, body and tank health, tyres, the full
    repair, the repair request) are not run for a car you are not in, except for a wreck, which the app repairs for
    its fee. A wreck is a car with no engine left, or one the game calls dead; a car in water loses its engine there.
  - The handed-back car is made whole for the moment it is handed over and put back to what it was: the game puts the
    car's saved damage on the car it hands over once more, and an engine taken to nothing that way leaves it dead.
  - It is put at the place the game made the new car at. When that place is far from you it waits, hidden, until you
    are within 300 m of it, or of where the car stands.
- **Damage:** engine, body and fuel tank health, broken glass and missing doors are given back to a car
  the game made anew (`restore_damage`). A hood, door or boot that was off is deleted again, not dropped beside the
  car. The hood is never opened by the plugin: the game lifts it a little by itself when the engine is badly hurt.
- **The delivery app's price:** no repair charge, only the base rate and delivery. A damaged car next to you is
  "Currently unavailable", like an undamaged one. A wreck pays the game's full repair fee and is repaired.
- **A lost hood:** the game's own repair does not draw it again. The plugin takes the hood off and fits it again
  as soon as it sees the repair.
- **Fuel:** never more than it had. Saves, deliveries and repairs add none; gas stations work as usual.
- **Empty tank:** a car brought to you with an empty tank gets a tenth of it, for `refuel_price` ($20).
- **Older saves:** the history is kept over the game's clock, so an older save gets the car as it was then.

## Limits

- The same car back is for one game session. After a load or a restart of the game the car is a new one, and gets its
  condition back but not its dents (`restore_dents=1` writes them back, not reliably) or bent parts.
- Two cars of one model cannot be told apart: the held one answers for both.
- Every car held this way stays in the world until a load or a restart; the game's own limit bounds how many.
- Tyres are not kept: the game reports a burst tyre (a mask of 65 or 144) on cars whose tyres look whole, and a burst given back looked whole or took a tyre off. Each new car starts with the tyres the game gives it.
- The app does not say "Refuel" for an empty car; it says "Request".
- A delivered or loaded car gets its condition back as you walk up (within 200 m), once the game has tagged it as
  yours; otherwise once you get into it.
- The cash is written in the game's memory, on Xbox Series build 1.0.2.1 only. On any other build, or if the balance
  does not read as the game counts it, charges are left as they are.
- Loading an older save and playing on replaces what was recorded after it, so a newer save loaded afterwards may
  get the older branch's condition.
- The `delivery_price` and `gas_can` settings some launchers write are not read.
- Every use of the phone searches memory again for the price card's script (a few seconds in the background).
- While a `record` setting is 1, what a crash changes in the game's records of the car is written to
  `vehicle-care-probe.txt`. If `vehicle-care-find.txt` is there too (lines of `name hexbytes`, taken from a save),
  memory is searched for those patterns, once in play and with the phone out.

## Install

Needs [ViceHook](https://github.com/0x000NULL/vicehook) in the game folder. Put `vehicle-care.asi` and
`vehicle-care.ini` in `mods`.

| File in `mods` | What it is |
| --- | --- |
| `vehicle-care.ini` | `keep_damage`, `keep_fuel` (1 or 0), `refuel_price`, `hold_old_car` (0; 1 hands back the same car, see above), `restore_damage` (1: a car made anew gets its engine, windows, doors and fuel back), `restore_dents` (0) |
| `vehicle-care.ini` (test keys) | `fuel_key_0`, `fuel_key_2`, `fuel_key_50`, `fuel_key_100`: keyboard codes in hexadecimal (default 75, 76, 77, 78: F6 to F9) that set the tank of the car in play to 0, 2, 50 or 100 percent; 0 turns one off |
| `vehicle-care.txt`, `vehicle-care-shape.bin` | What is remembered of each car; delete them to forget |
| `vehicle-care.log` | What the plugin did |

## Build

Visual Studio 2022 with CMake, and ViceHook built from source for its SDK headers and `ViceHook.lib`:

```
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DVICEHOOK_SDK=<vicehook>/sdk/inc -DVICEHOOK_LIB=<vicehook build>/Release/ViceHook.lib
cmake --build build --config Release
build\Release\care_test.exe
```

## Licence

GPL-3.0-or-later. Credits in [NOTICE.md](NOTICE.md).
