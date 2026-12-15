# vehicle-care

A ViceHook plugin: cars keep their damage and fuel between deliveries and saves.

It watches the car you are in, or were last in, and remembers its condition. When that car comes back as a new one
(delivered by phone, or after loading a save), it gets back no more than what it had. While you stay with a car
nothing is held: damage, gas stations and body shops work as usual.

- **Damage:** engine, body and fuel tank health, broken glass, burst tyres and missing doors.
- **Dents:** the shape of the body is kept too (Xbox Series build 1.0.2.1 only), in `vehicle-care-dents.bin`. It is
  given back a few seconds after the car appears, so the car shows repaired for that moment.
- **The delivery app:** no "Repair". A damaged car is offered as "Request", at the normal price, and comes with the
  condition it was left in. This is so while `keep_damage` is 1.
- **A lost hood:** the game's own repair does not draw it again. The plugin takes the hood off and fits it again
  as soon as it sees the repair.
- **Fuel:** never more than it had. Saves, deliveries and repairs add none; gas stations work as usual.
- **Empty tank:** a car brought to you with an empty tank gets a tenth of it, for `refuel_price` ($20).
- **Older saves:** the history is kept over the game's clock, so an older save gets the car as it was then.

## Limits

- Dents are kept for the newest few conditions of a model only; an older save gets the damage without the dent. Parts
  that came off or were bent (headlights, radiator fan, loose panels) are not put back as they were.
- A burst tyre comes back looking and driving whole: only the game's record of it says burst.
- The app does not say "Refuel" for an empty car; it says "Request".
- A delivered or loaded car gets its condition back as you walk up (within 200 m), once the game has tagged it as
  yours; otherwise once you get into it.
- A car is told apart by its model, and by its in-game reference while that lasts. Two cars of the same model can be
  mixed up after a load.
- The cash is written in the game's memory, on Xbox Series build 1.0.2.1 only. On any other build, or if the balance
  does not read as the game counts it, charges are left as they are.
- Loading an older save and playing on replaces what was recorded after it, so a newer save loaded afterwards may
  get the older branch's condition.
- While a `record` setting is 1, what a crash changes in the game's records of the car is written to
  `vehicle-care-probe.txt`. If `vehicle-care-find.txt` is there too (lines of `name hexbytes`, taken from a save),
  memory is searched for those patterns, once in play and with the phone out. This is for
  working out how to read the delivery app's registered vehicles; that does not work yet.

## Install

Needs [ViceHook](https://github.com/0x000NULL/vicehook) in the game folder. Put `vehicle-care.asi` and
`vehicle-care.ini` in `mods`.

| File in `mods` | What it is |
| --- | --- |
| `vehicle-care.ini` | `keep_damage`, `keep_fuel` (1 or 0), `refuel_price`, `ignore_models` (rentals that keep nothing; the e-scooter by default) |
| `vehicle-care.txt` | What is remembered of each car; delete it to forget |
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
