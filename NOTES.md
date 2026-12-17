# How the game keeps a car's damage (notes from working it out)

Xbox Series build 1.0.2.1 (`game_scarlett_master.exe`). Addresses are offsets from the game's base. The SDK has no
natives for deformation, so everything below was read from game memory and code.

## Dents: kept (see `dents.h`)

- The dent is a CPU-side control-point cage, not a GPU-only thing. The car's skeleton instance is `*(drawable + 0x170)`
  (drawable: function `0x4E258F0` on the vehicle struct; the vehicle struct comes from `0xD35050` with the natives lock
  `base+0xAAD44E0`, lock `0x4B40`, unlock `0x4D9DAB0` held).
- `skeleton + 0x118` points to a *deformation block*, made at the first damage by `0x1A44350(skeleton, 0, 1)` and freed
  when the car is repaired. Fields: `+0x98` (0xFFFF: not valid), `+0xF4` (dirty flag, 4 on a hurt car), `+0xFC`
  (version), then nine arrays, each as (count, count) at `+0x108 + 0x10k` and a pointer at `+0x110 + 0x10k`:
  0, 1: 353 float4 nodes (two copies: now / before); 2: 43 float4 of 0xC0C0C0C0 fill (do not write); 3, 4, 5: the 826
  points (now, target, before); 6..8: scratch.
- The per-frame updater (`0xB1B1D0`) sends the points to a GPU slot only while `+0xF4` is set (or other blocks exist).
  A restore that leaves the flag at 0 shows nothing.
- Writing only the points: the game's simulation pulls them back toward rest when the car moves. Writing arrays 0, 1 and
  3..5 (not 2) holds the dent through driving, a delivery request and a save/reload. Writing all six crashed the game.
- After a delivery the game's own body-health setter already makes a block, so the dent is written into the block that is
  there, five seconds after arrival (after the damage setters are done).
- The GPU side: a table of 256 slots of 16 bytes at `[base+0x909EC18]` (`{u32 offset, u32 key, u64 object}`), allocator
  `0xB1BDC0`, freer `0xBE4DE0`, shader set-up `0xCBF1F0` ("vehicle_deform").

## Parts: not kept (what is known)

- Parts that broke off are counted by the game as the total minus the intact: `skeleton + 0x154` (word) holds the intact
  count, the total is at the type's `+0x34` (handler of GET_VEHICLE_NUM_OF_BROKEN_OFF_PARTS, `0x4A97D30`).
- `skeleton + 0x150/0x154` and `+0x160/0x164` are (capacity, count) of two arrays; the map at `+0x170` (u16 per child,
  count at `+0x178`) holds the child's slot, 0xFFFF for a child that is gone. A crash took the counts from 57 to 54 and
  put 0xFFFF in the map.
- The writers of those counts, caught with write breakpoints, go through `0x107F4C3` (inside the large `0x107E2E0`,
  which takes a damage context of more than 0x1090 bytes) and `0x2680800`, which rebuilds the part lists. There is no
  simple "break child n" call, and no native for it.
- A part that is loose is a separate physics body with a joint; glass and bits that fly off are many small objects of one
  type. None of this is plain data to copy back like the dent. A cracked bulb's state was not found.
- Natives that exist: REMOVE_VEHICLE_PART / ADD_VEHICLE_PART / GET_VEHICLE_PART_IN_SLOT (mod-shop parts: the hood is
  slot 1704829083), SET_VEHICLE_DOOR_BROKEN, SET_VEHICLE_TYRE_BURST, REMOVE_VEHICLE_WINDOW.

## What did not work (so it is not tried again)

- Scanning everything reachable from the vehicle struct for the dent: found only physics and damage numbers.
- Writing back "words that changed in a crash": broke the engine, stuck the car, crashed the game.
- Restoring only the 826 points, or fewer: partial dent, then springs back.
- A recording of the skeleton and what it points to: mostly noise and effect objects.

## Method

- Snapshot and diff of the car's memory before and after a crash, with a second snapshot of each state to throw out noise.
- Hardware write breakpoints (debug registers on every thread plus a vectored exception handler, which must be removed
  when the plugin unloads) to find who writes a field; the call chain is mapped to functions by the exe's unwind table.
- The game's script watchdog kills a long synchronous scan (about 30 s): do long work in slices.

## How the game removes a car

Removals are queued by the function at `0x9EA7E0` (build 1.0.2.1; `DELETE_VEHICLE` reaches it through `0x1D291E0`)
and carried out later (`0xC89C20` empties a list), so a breakpoint on the car only shows the late step. Refusing the
first for the cars followed keeps the ones a garage shows. Seen asking: engine cleanup jobs and the script native
`0x696CF6284BD35199`.

## What happens when a stored car is handed over

The create task's result is written by `0xBCCB60`; the plugin writes the stored car's reference there in place of the
new car's. The game then puts the saved damage of the car on the car the script got, a second time: the engine's damage
came out exactly doubled in 18 of 18 hand-backs (engine 0.65 became 0.30, 0.30 became 0.00; the body took about 0.14
more). An engine taken to 0 leaves the car dead (entity health 0), and putting the health back afterwards does not
undo it. So the car is set to engine 1.0 and body 1.0 as it is written (the setters' handlers, called from the hook),
and the game's second copy of the damage lands on a clean car and leaves it as it was. The plugin's pass then checks
the health a moment later and corrects what is left, by trial.

Ruled out, with the log to show it: the new car's deletion (it was kept hidden for half a minute: the hurt came at the
hand-back all the same), falls, collisions, fire, water, script health setters and explosions, the place of the car.
Not ruled out because it was never the cause but was found on the way: the new car is made at the very spot of the old
one, so putting the old car there (collision on) before the new one is gone is a crash (the sound, the glass).

The health setters bend what they are given: the engine reads 0 from a fifth of the damage.
