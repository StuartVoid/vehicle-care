# Vehicle Care

A ViceHook plugin for GTA VI: your cars keep their damage and fuel. A car you park, store, call with the delivery
app or load from a save comes back the way you left it, with the same engine, body damage and tank. Dents are kept
within a game session, but not between saves. The delivery app gets a real **Refuel** option for a car with an empty tank.

Made for the Xbox Series build **1.0.2.1** of the game.

## Features

- **Same car back.** When you call a car with the delivery app or take it out of a garage, the game normally builds a
  fresh copy. Vehicle Care hands back your own car instead, with its dents, missing parts, wheels and damage.
- **Damage and fuel are remembered.** Engine, body, fuel tank, broken glass and missing doors are kept between
  deliveries, garages and saves. A car never comes back with more fuel than it had. Dents are not restored after
  loading a save (see Known limits).
- **No free repairs.** The delivery app no longer repairs a car for free on the way. Only a wreck is repaired, and it
  pays the game's full repair fee.
- **Refuel in the delivery app.** A car with an empty tank shows a **Refuel** button instead of Request:
  - Car near you: **$20** for 10% of a tank.
  - Car far away: **$100 base rate + delivery distance + $20**, and the car is brought to you with 10% fuel.
  - The car keeps its damage. Refuel never repairs it.
- **An empty tank never turns the car into a wreck.** The game marks a car as a wreck the first time its tank reads
  exactly zero. Vehicle Care always leaves a tiny amount in the tank, and keeps the engine off while only that is left.
- **Safe teleports.** A parked car that drops through the map while the area around it unloads is put back where it
  stood. When the game hands a car back, it no longer re-fits its parts, which used to knock wheels off a crushed front.
- **Gas stations, body shops and mod shops work as usual.**

## Requirements

- GTA VI, Xbox Series build 1.0.2.1 (PC).
- [ViceHook](https://github.com/0x000NULL/vicehook) installed in the game folder.

## Install

1. Download `vehicle-care.asi` and `vehicle-care.ini` from the [latest release](../../releases/latest).
2. Put both files in the `mods` folder that ViceHook uses.
3. Start the game. The plugin writes what it does to `mods\vehicle-care.log`.

To uninstall, delete `vehicle-care.asi`. To make the plugin forget every car, delete `vehicle-care.txt` and
`vehicle-care-shape.bin` from `mods`.

## Settings

`vehicle-care.ini` is read when the game starts. `1` is on, `0` is off.

| Setting | Default | What it does |
| --- | --- | --- |
| `keep_damage` | 1 | A delivered or loaded car comes with the damage it had. |
| `keep_fuel` | 1 | And with no more fuel than it had. |
| `hold_old_car` | 1 | The game hands back your own car instead of making a new one. |
| `restore_damage` | 1 | A car the game makes anew gets its engine, body, windows, doors and fuel back. |
| `restore_dents` | 0 | And its dents. **Experimental: not reliable and very buggy.** Dents often come out wrong or not at all. Leave it at `0` unless you want to test it. |
| `refuel_price` | 20 | What the Refuel button charges for 10% of a tank. `0` turns the Refuel button off. |

## Known limits

- **Dents are not restored between saves.** After you load a save or restart the game, a car comes back with its
  engine, body damage and fuel, but without its dents and bent parts.
- **One game session.** The same car is handed back only until you load a save or restart the game. After that the
  car is a new one: it gets its damage and fuel back, but not its dents or bent parts (`restore_dents=1` tries, but it is not reliable and very buggy).
- **Two cars of the same model** cannot be told apart, so one stored car answers for both.
- **Stored cars stay in the world** until a load or a restart, and the game's own vehicle limit caps how many.
- **Tyres are not kept.** The game reports burst tyres on cars whose tyres look whole, so each car comes back with the
  tyres the game gives it.
- **Refuel needs the app to have seen the car.** A car far away shows Refuel once the app has shown it close by in
  this session.
- **The car you are sitting in** never shows Refuel: the game does not deliver a car you are in.
- **Opening the phone** starts a short memory search in the background (a few seconds) for the delivery app's script.

## Building from source

You need Visual Studio 2022 with CMake, and ViceHook built from source for its SDK headers and `ViceHook.lib`.

```
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DVICEHOOK_SDK=<vicehook>/sdk/inc -DVICEHOOK_LIB=<vicehook build>/Release/ViceHook.lib
cmake --build build --config Release
build\Release\care_test.exe
```

`care_test.exe` runs the plugin's own checks and prints `care_test: ok`.

## Reporting a problem or contributing

- **Found a bug?** Open an [issue](../../issues/new/choose) and pick **Bug report**. Attach your
  `mods\vehicle-care.log`: it shows what the plugin did, and most problems can be read from it.
- **Have an idea?** Open an issue and pick **Feature request**.
- **Want to change the code?** Read [CONTRIBUTING.md](CONTRIBUTING.md) first, then open a pull request. The template
  asks what you changed and how you tested it in game.

## Licence

GPL-3.0-or-later. Credits are in [NOTICE.md](NOTICE.md).

GTA VI is a trademark of Take-Two Interactive. This project is not affiliated with Rockstar Games or Take-Two, and
includes no game code, data or assets.
