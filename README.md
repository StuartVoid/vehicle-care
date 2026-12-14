# vehicle-care

A ViceHook plugin: cars keep their damage and fuel between deliveries and saves.

It watches the car you are in, or were last in, and remembers its engine, body and fuel tank health and its fuel.
When that car comes back as a new one (delivered by phone, or after loading a save), it gets back no more than what
it had. While you stay with a car nothing is held: damage, gas stations and body shops work as usual.

A car that was destroyed comes back as the game gives it, repaired.

## Limits

- A car is told apart by its model and two colours; the game gives scripts no number plate. Two cars alike in all
  three share one record.
- Only health values and fuel come back. Dents, broken glass and flat tyres are not kept.
- The price of a delivery is not changed. Changes to your cash are written to the log.
- Loading an older save does not undo damage recorded since.

## Install

Needs [ViceHook](https://github.com/0x000NULL/vicehook) in the game folder. Put `vehicle-care.asi` and
`vehicle-care.ini` in `mods`.

| File in `mods` | What it is |
| --- | --- |
| `vehicle-care.ini` | `keep_damage` and `keep_fuel`, 1 or 0 |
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
