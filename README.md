# Axelay-RECOMP_CO-OP
# Axelay co-op recomp

A native Windows version of **Axelay** (Super Nintendo, Konami 1992) with **two-player co-op**, built on your own PC from your own copy of the game.

> **No game is included.** This repository and its downloads contain no ROM, no game code, no translated game code and no game art. You supply your own legally obtained Axelay (USA) ROM; the launcher builds the game from it on your machine, and the result stays on your machine. Please don't share the ROM or the built game.
>
> Unofficial fan project, not affiliated with or endorsed by Konami. "Axelay" belongs to Konami.

## What you get with this repository

- The original game, running natively on Windows (SDL2 video, audio and controllers), at its normal speed.
- **Two-player co-op** from the title menu (START 1P / START 2P / SET UP):
  - lives are shared from one common pool; an extra life brings a downed player back;
  - player 2 picks their own weapons, and flies in blue so the ships are easy to tell apart;
  - enemies and bosses aim at whichever player is nearest;
  - **join mid-game:** in a one-player game, press Start on the other controller to bring player 2 in (costs one spare ship);
  - optional **enemy health with two players**: Normal, +50% or Double;
  - optional "enemies can hit player 2" switch, handy for young players.
- **Four camera modes** for co-op (they only matter on the stages where the screen scrolls sideways or up and down):
  - *Lead* (default): whichever player is pushing hardest toward the edge sets the scroll;
  - *Steady*: like the game's stage 4 on every scrolling stage; the screen follows the middle of the two ships and one player's push never drags the other along or into a wall;
  - *Average*: both players' pushes are averaged;
  - *Player 1 only*: the camera watches player 1, as in a one-player game.
- A small launcher window: load and check your ROM, build the game, set controllers and keys, play.


<img width="931" height="816" alt="image" src="https://github.com/user-attachments/assets/4a0a9be4-6a3f-4b87-aee5-4db799ed5bbb" />


  <img width="733" height="644" alt="image" src="https://github.com/user-attachments/assets/9ebf7184-ecc8-49d9-ad81-dfdb7f1e7045" />


  <img width="727" height="643" alt="image" src="https://github.com/user-attachments/assets/dbd56f9d-90f1-4fc7-bdcb-37ba02814a98" />


  <img width="722" height="613" alt="image" src="https://github.com/user-attachments/assets/ffabcddf-9961-4e55-a4e4-8a9272efbb72" />


  <img width="732" height="639" alt="image" src="https://github.com/user-attachments/assets/897f824e-af48-46b3-bb4f-1889af783d53" />


## Requirements

- Windows 10 or 11, 64-bit.
- Your own **Axelay (USA)** ROM: a clean 1 MB dump (CRC32 `F812B533`), `.sfc` or `.smc`. Patched, translated or other dumps are refused with a message.
- About 400 MB of disk space for the downloaded folder (the portable compiler is most of it) plus the built game, and a few minutes for the first build. A controller is optional.

## Quick start (the packaged download)

1. Download the zip from the **Releases** page and unzip it anywhere.
2. Start `Axelay Launcher.exe`.
3. Click **Load ROM file...** and pick your Axelay (USA) ROM. The first time, the game is built from it (a few minutes); after that it starts instantly.
4. Click **Launch / Play**. Controllers, keys, the camera and the co-op options are on the **Options** tab.

If the game closes straight away, look at `game\game_log.txt`. Without the window: drag the ROM onto `build_game.bat`, then start `play.bat`.

### Antivirus note

The launcher and the game are **unsigned** programs that did not exist before you built them, so some antivirus products flag them as suspicious (generic "unknown program" verdicts, not named malware). The launcher is packaged in folder mode to keep this to a minimum. Everything is built from the source in this repository, which you can read and build yourself. If your security software quarantines something, add an exception for the folder you unzipped to.

## Controls

| | Player 1 | Player 2 |
|---|---|---|
| Move | Arrow keys | Keypad 8 / 5 / 4 / 6 |
| Shot / weapon (B / A) | Z / X | K / L |
| Y / X buttons | A / S | J / I |
| L / R | Q / W | U / O |
| Start | Enter | Keypad Enter |
| Select | Right Shift, Backspace | Keypad . |

Controllers work too (the first one is player 1, the second player 2; or choose a device for each player on the Options tab). All keys can be changed in the launcher.

During play: **F2** co-op on/off (testing), **F3** player 2 can be hit, **F4** player 2 in blue, **F5** next camera mode, **F11** fullscreen, **Esc** quit.

## Building from source

The code needs an MSYS2 UCRT64 shell on Windows (<https://www.msys2.org>):

```
pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-SDL2 mingw-w64-ucrt-x86_64-python
python build_from_rom.py "Axelay (USA).sfc" --work game
```

That checks the ROM, translates it (`translate.py` uses `log.cdl`, a list of which ROM bytes are code or data, to turn the game's code into C), compiles everything and writes `game/axelay.exe`. Run `game/axelay.exe game/game.rom`.

To make the packaged download (launcher plus portable tools), you also need `mingw-w64-ucrt-x86_64-tk` and `mingw-w64-ucrt-x86_64-python-pyinstaller`, plus three downloads that are only copied in: the Python "embeddable package", a portable MinGW-w64 gcc such as [w64devkit](https://github.com/skeeto/w64devkit), and the SDL2 "mingw" development package (SDL2, not SDL3):

```
sh make_launcher_exe.sh
python build_release.py --out dist --launcher "pyi_dist/Axelay Launcher" --python <python-embed folder> --toolchain <w64devkit folder> --sdl2 <SDL2 folder> --slim
```

`launcher_selftest.py` and `launcher_uitest.py` test the launcher without a display. `docs/DEVELOPMENT_LOG.md` records how each part was worked out and how to run the headless test harness (`play.c`).

## How it works, briefly

`translate.py` reads the ROM and `log.cdl` and writes C for the game's 65816 code (`gen_all.c`, made on your machine and never committed). That C runs on a small runtime (`runtime.c`, `hw.c`) on top of the [LakeSnes](https://github.com/angelo-wf/LakeSnes) chip emulation for video, sound, DMA and controller input. Code the log never reached is run by a fallback interpreter (`interp.c`). The co-op logic (`coop.c`) swaps a second player's ship in and out of the game's memory around the game's own ship code.

## Known rough edges

- Some boss routines still look only at player 1 when they pick a target.
- Lives are shared; separate lives per player are not available.
- Tested on Windows with SDL2 only.

## Credits and licences

The original code here is under the **MIT licence** (see `LICENSE`). Third-party components and their licences are listed in `NOTICE.txt`: LakeSnes (MIT), SDL2 (zlib), w64devkit/MinGW-w64 (GPL and others), Python (PSF), PyInstaller. The code/data log was recorded with [Mesen2](https://github.com/SourMesen/Mesen2), whose code is not used here.

Created by *[your name or handle]* with Claude (Anthropic).
