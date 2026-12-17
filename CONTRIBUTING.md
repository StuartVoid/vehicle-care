# Contributing to Vehicle Care

Thanks for helping. This page explains how to report a problem and how to send a change.

## Reporting a bug

1. Make sure you run the latest release and the Xbox Series build 1.0.2.1 of the game.
2. Search the [issues](../../issues) in case it is already reported.
3. Open a new issue with the **Bug report** form and fill in every field.
4. Attach `mods\vehicle-care.log` and say at what time the problem happened. The log records every car the plugin
   takes up, hands back or refuels, so most problems can be found there.

One problem per issue, please. If you can make it happen again, the exact steps are the most useful part of the report.

## Suggesting a feature

Open an issue with the **Feature request** form. Describe the situation in the game and what you would like to
happen. If it should be optional, say so: most behaviour can get a setting in `vehicle-care.ini`.

## Sending a pull request

1. Fork the repository and create a branch for your change.
2. Build it (see "Building from source" in the README) and run `build\Release\care_test.exe`.
3. Try the change in game. Vehicle Care works on the game's memory and scripts, so a change that compiles is not
   proof that it works.
4. Open a pull request. The template asks what changed, how it works, and how you tested it, with the relevant lines
   from `mods\vehicle-care.log`.

### Code style

- C++17, the style of the files around your change (4 spaces, lines up to about 140 characters).
- Comments say why, in plain words. Addresses, offsets and script bytes are of build 1.0.2.1: say where they come from.
- Anything that reads or writes game memory must not crash the game when a pointer is gone: check it first, or read it
  under SEH, as the existing code does.
- No debug keys, test files or heavy logging in a pull request. A log line per event the player would care about is
  fine.

By sending a pull request you agree that your change is licensed under GPL-3.0-or-later, like the rest of the project.
