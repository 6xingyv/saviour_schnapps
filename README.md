# Saviour Schnapps

![Saviour Schnapps](media/cover.png)

A native save and load overhaul for GTA VI Story Mode, inspired by Kingdom Come: Deliverance II.

**[Download v0.1.0](https://github.com/6xingyv/saviour_schnapps/releases/tag/v0.1.0)** · [Releases](https://github.com/6xingyv/saviour_schnapps/releases)

## Features

- **83 save slots:** 32 story, 30 manual, 20 autosave and 1 exit.
- **Automatic saves** on story progression, mission completion and sleep.
- **Precise loading** of player position, vehicle, equipment, clothing, time and weather.
- **Native menus** with four tabs, screenshot previews, sorting and lock/favorite protection.
- **Save & Exit** with disk verification.
- **Mission checkpoints** and two replay modes: Continue Story and Standalone Replay.
- Preserves vanilla saves and imports older Save83 records.

| Pause menu | Checkpoints |
| --- | --- |
| ![Pause menu](media/pause-menu.png) | ![Checkpoints](media/checkpoints-menu.png) |
| ![Autosaves](media/autosave.png) | ![Exit save](media/exit-save.png) |

## Installation

Requires **VODKA** on Windows x64 and **GTA VI 1.0.2.1**. Story Mode only; no additional runtime mods required.

1. Back up your saves and close the game.
2. Extract the ASI and INI from the [release ZIP](https://github.com/6xingyv/saviour_schnapps/releases/tag/v0.1.0) into VODKA's `mods` folder.
3. Remove `Save83.asi` if upgrading from an old version.

For multiple profiles, set `SCID` in the INI. `Events`, `Restore` and `Replay` can be disabled individually. `Language=auto|en|zh` selects the UI language.

> Early release: checkpoint/replay and precise-load edge cases need further in-game validation. Checkpoints restore a base save plus native checkpoint state.

## Build

Visual Studio 2022 (x64 C++) and CMake 3.24+.

```powershell
cmake --preset windows-x64
cmake --build --preset release
```

## License

[Mocha License 1.0](LICENSE). Third-party components retain their respective licenses: [MinHook](third_party/minhook/LICENSE.txt) and [ViceHook story catalog](third_party/story-notice.txt).
