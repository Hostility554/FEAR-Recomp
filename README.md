# F.E.A.R. Recompiled

Static recompilation of **F.E.A.R. First Encounter Assault Recon** (PC, GOG Platinum Collection v1.08) from 32-bit x86 to portable C, compiled natively for **Nintendo Switch 2 homebrew** (ARM64).

The game's own code is lifted mechanically. Windows and DirectX imports are replaced with host implementations:

| Original | Replacement |
|---|---|
| Direct3D 9 | DXVK (d3d9) → Vulkan → NVK / OunceVK |
| D3DX9 (`d3dx9_27`: effects, textures, preshaders) | Own implementation (`shims/d3dx9`) |
| DirectSound 8 / EAX (`SndDrv.dll`) | SDL3 audio + own software mixer (`shims/audio/dsound8.cpp`) |
| ACM MP3 (dialogue, music) | minimp3 |
| Win32 window, messages, cursor | SDL3 |
| DirectInput 8 keyboard / mouse | SDL3 gamepad, fed into F.E.A.R.'s own console look and movement code |
| Bink video | FFmpeg `bink` / `binkaudio` |
| Winsock (`WS2_32.dll`) | BSD sockets |
| MSVC 7.1 runtime (`msvcr71` / `msvcp71`) | Own shims (aliased to the VC8 shim layer) |

The engine is split over several modules, and each is lifted separately and linked at runtime: `FEAR.exe`, `GameDatabase.dll`, `LTMemory.dll`, `StringEditRuntime.dll`, `SndDrv.dll`, and the dynamically loaded `GameClient.dll`, `GameServer.dll` and `ClientFX.fxd` (F.E.A.R. keeps these three inside `FEARE_8.Arch00`).

**No game data or executable is included. You need your own copy of the game.**

Based on [FEAR2-Recomp](https://github.com/Hostility554/FEAR2-Recomp), which builds on [Dirt-2-Recomp](https://github.com/XITRIX/Dirt-2-Recomp) by XITRIX: the recompiler, runtime and much of the shim layer come from those projects.

## Screenshots

Captured from the port running on a real Switch 2.

![F.E.A.R. performance test on Switch 2: 58 FPS average, 100% above 40 FPS](docs/images/performance.jpg)

| Alley | Rooftops |
|---|---|
| ![Alley gameplay](docs/images/alley.jpg) | ![Rooftop gameplay](docs/images/rooftop.jpg) |

## Status

**Playable on real Switch 2 hardware.** The campaign loads and plays: combat, AI, physics, sound (effects, music and voices), Bink video, saves and checkpoints, and controller input all work. The controller drives F.E.A.R.'s own Xbox 360 look and movement code, with aim assist presets on top. At 1280x720 it averages about 58 FPS in gameplay (60 FPS most of the time, mid-40s to 50s in heavy fights, lower in the very heaviest scenes), with a short hitch at checkpoints.

Known issues: soft shadows are always off (they make the scene unlit on this port, so the option is ignored), some surfaces and decals render as black squares, button prompts name PC keys, and the expansions (Extraction Point, Perseus Mandate) are not supported. The advanced option menus have their tabs on **L / R**, because the d-pad can't reach them. See [HANDOVER.md](HANDOVER.md) for the full list and [docs/STATUS.md](docs/STATUS.md) for the hardware-test log.

### What's new in v0.1.0

First release.

- **Console controls.** The right stick feeds F.E.A.R.'s own Xbox 360 look model (response curve, turn acceleration, zoomed sensitivity), and the left stick gives analog movement: a light push walks, a full push runs. The button layout matches the [FEAR2-Recomp](https://github.com/Hostility554/FEAR2-Recomp) port.
- **Aim assist: OFF / LOW / STANDARD / HIGH.** STANDARD is the console-style default: ZL snaps to enemies near the crosshair, the crosshair slows down and follows targets, and F.E.A.R.'s own console bullet assist is fed with the target.
- **Smooth performance.** About 58 FPS average. The 1.7 GHz CPU boost is restored automatically if the system drops it after a HOME / sleep pause.
- **Advanced option menus.** **L / R** switch the tabs (Physics / Sound / Effects and the graphics sections).

## Layout

```
tools/recomp/   host-side recompiler (PE loader, analysis, C code generator)
tools/          code-specialization passes (fast_stack, relax_loads, x87_local) and log/profile analysis scripts
cmake/          build-time patches applied to the generated code
runtime/        guest CPU context, memory, dispatch, SEH, threads, multi-module loader
shims/          per-DLL import implementations (d3d9, d3dx9, dsound, dinput8, kernel32, user32, msvcr71/80, ...)
platform/       SDL3 host and Switch / Switch 2 glue
third_party/    DXVK (submodule) and patches for DXVK, SDL3, etc.
tests/          PC unit tests (aim assist simulator, file formats, D3D9)
generated/      recompiler output for FEAR.exe (not committed)
generated-modules/  recompiler output for the DLLs (not committed)
```

## Building (Windows → Switch 2)

You need:

- **devkitPro** with `devkitA64` and the Switch 2 **ounce SDK** (`libounce`) installed into it.
- A full **MSYS2** install (not devkitPro's bundled one) with CMake, Ninja, Meson, GCC, Git, Python, make, patch, pkgconf and the UCRT64 `glslang` package. Default location: `%USERPROFILE%\.fear2-tools\msys64`.
- **Your own copy of the game**: F.E.A.R. Platinum Collection, PC v1.08 (GOG). The GOG `FEAR.exe` has no DRM, so there's nothing to unwrap.

### 1. Get the sources

```bash
git clone --recurse-submodules https://github.com/Hostility554/FEAR-Recomp.git
cd FEAR-Recomp
```

### 2. Build the libraries (once)

```powershell
./tools/scripts/switch2_windows.ps1 -Target libraries -MsysRoot <msys64> -DevkitProDirectory <devkitPro>
```

### 3. Recompile the game

```powershell
./tools/scripts/switch2_windows.ps1 -Target host
```

Then lift each module. Run these from an MSYS2 shell in the repository; `<game>` is your F.E.A.R. folder:

```bash
R=build/host-msys/tools/recomp/recomp
mkdir -p build/fear1-bin generated-modules

# GameClient.dll, GameServer.dll and ClientFx.fxd live inside the v1.08 game archive
python tools/scripts/arch00.py extract "<game>/FEARE_8.Arch00" build/fear1-bin gameclient.dll gameserver.dll clientfx.fxd

$R lift "<game>/FEAR.exe" --out generated \
    --entries tools/recomp/config/entries.txt --hooks tools/recomp/config/hooks.txt --include-dead

# The satellite DLLs share a preferred base, so they're rebased to fixed, non-overlapping addresses first
python tools/scripts/pe_rebase.py "<game>/LTMemory.dll"           generated-modules/ltmemory.rebased.dll          0x10100000
python tools/scripts/pe_rebase.py "<game>/StringEditRuntime.dll"  generated-modules/stringeditruntime.rebased.dll 0x10200000
python tools/scripts/pe_rebase.py build/fear1-bin/GameClient.dll   generated-modules/gameclient.rebased.dll        0x10300000
python tools/scripts/pe_rebase.py build/fear1-bin/GameServer.dll   generated-modules/gameserver.rebased.dll        0x10600000
python tools/scripts/pe_rebase.py build/fear1-bin/ClientFx.fxd     generated-modules/clientfx.rebased.dll          0x10A00000
python tools/scripts/pe_rebase.py "<game>/SndDrv.dll"             generated-modules/snddrv.rebased.dll            0x10B00000

$R lift "<game>/GameDatabase.dll"                       --out generated-modules/gamedatabase      --module gamedatabase      --include-dead
$R lift generated-modules/ltmemory.rebased.dll          --out generated-modules/ltmemory          --module ltmemory          --include-dead
$R lift generated-modules/stringeditruntime.rebased.dll --out generated-modules/stringeditruntime --module stringeditruntime --include-dead
$R lift generated-modules/gameclient.rebased.dll        --out generated-modules/gameclient        --module gameclient        --include-dead
$R lift generated-modules/gameserver.rebased.dll        --out generated-modules/gameserver        --module gameserver        --include-dead
$R lift generated-modules/clientfx.rebased.dll          --out generated-modules/clientfx          --module clientfx          --include-dead
$R lift generated-modules/snddrv.rebased.dll            --out generated-modules/snddrv            --module snddrv            --include-dead

# Native console look and analog movement: GameClient calls this function directly, so it gets an entry hook
python tools/scripts/add_entry_hooks.py generated-modules/gameclient 1030A7C0=fear1_cmd_value_hook

# Soft shadows render the scene unlit on this port: the renderer's reads of Light_ShadowBlur go through the host
python tools/scripts/patch_global_reads.py generated 56D5A4=fear1_soft_shadows
```

Re-run `add_entry_hooks.py` and `patch_global_reads.py` after every re-lift. The archive names are matched case-insensitively; check `arch00.py list "<game>/FEARE_8.Arch00"` if a name differs.

### 4. Build the NRO

```powershell
./tools/scripts/switch2_windows.ps1 -Target game
```

The output is `build/package/switch2/FEAR1.nro`. A full rebuild of the generated code can take 10+ minutes. The box-art icon isn't in the repository. To add one, put a 256x256 JPEG at `assets/fear1-icon.jpg` (`tools/scripts/make_switch_icon.ps1` makes one from a cover image); otherwise the NRO uses the default homebrew icon.

If you change or re-lift any module, update the SHA-256 values in `tools/scripts/prepare_game.py` to match. The runtime rejects files that don't match the build.

To check your toolchain and the GPU/audio path without game data, run `-Target probe`.

## Installing on the Switch 2

You need the NRO (from [Releases](https://github.com/Hostility554/FEAR-Recomp/releases), or your own build) and **your own GOG copy of F.E.A.R. Platinum Collection (PC v1.08)**. The SD card needs about 5.5 GB free; FAT32 and exFAT both work. Only the base game is copied (no expansions).

**Updating an existing install:** download `FEAR1-switch2-<version>.zip`, extract it to the SD card root and replace `switch/fear1/FEAR1.nro`. Your game data, saves and settings stay.

1. **Run the setup script.** It needs [Python 3.8+](https://www.python.org/downloads/) and nothing else.

   **Easiest (Windows):** download `FEAR1-installer-<version>.zip` from [Releases](https://github.com/Hostility554/FEAR-Recomp/releases) and extract it. Put the SD card in your PC and double-click `prepare_game.bat`. Then drag your F.E.A.R. folder into the window and type the SD card drive. The installer includes the NRO and copies it too.

   **Command line:** use the scripts in [`tools/scripts/`](tools/scripts/) (`prepare_game.py`, `pe_rebase.py`, `arch00.py`):

   ```
   python prepare_game.py "C:\GOG Games\F.E.A.R. Platinum Collection" E:\ --nro FEAR1.nro
   ```

   Replace `E:\` with your SD card, or with any folder whose `switch` subfolder you'll copy to the card later. The script:
   - copies the base game data (skips the expansions, bonus movies, installers and PC wrappers);
   - extracts `GameClient.dll`, `GameServer.dll` and `ClientFx.fxd` from `FEARE_8.Arch00`;
   - generates the module files the port loads (`GameDatabase.dll` and the `*.rebased.dll` files);
   - checks every generated file against the exact build the NRO was compiled from.

   It never modifies your game folder. If the game data is already on the card, add `--no-copy` to write only the generated files.
2. **Launch** `FEAR1.nro` from the homebrew loader (Kaihen).

The result on the card:

```
sdmc:/switch/fear1/FEAR1.nro
sdmc:/switch/fear1/FEAR/                             <- game data (.Arch00 files, ...)
sdmc:/switch/fear1/FEAR/FEAR.exe
sdmc:/switch/fear1/FEAR/GameDatabase.dll
sdmc:/switch/fear1/FEAR/ltmemory.rebased.dll
sdmc:/switch/fear1/FEAR/stringeditruntime.rebased.dll
sdmc:/switch/fear1/FEAR/Game/gameclient.rebased.dll
sdmc:/switch/fear1/FEAR/Game/gameserver.rebased.dll
sdmc:/switch/fear1/FEAR/Game/clientfx.rebased.dll
sdmc:/switch/fear1/FEAR/Game/snddrv.rebased.dll
```

The game creates these files and folders in `sdmc:/switch/fear1/`:

- `fear1.log` / `fear1.prev.log`: logs. Read these first if something goes wrong.
- `C/Users/Public/Documents/Monolith Productions/FEAR/...`: settings and saves.
- `env.txt` (optional): `KEY=VALUE` runtime switches, e.g. `FEAR1_AIM_ASSIST_LEVEL=1` (0 LOW, 1 STANDARD, 2 HIGH, 3 OFF), `FEAR1_LOOK_SPEED=100` (10-200), `FEAR1_FPS_COUNTER=1`. Quick Settings writes these for you. `FEAR1_NATIVE_LOOK=0`, `FEAR1_ANALOG_MOVE=0` and `FEAR1_CLOCK_RESTORE=0` turn off the console look, analog movement and CPU boost restore.

### Controls

Joy-Con / Pro Controller work out of the box. The layout matches the FEAR2-Recomp port by button position (Switch B/A/Y/X sit where Xbox A/B/X/Y are). In-game prompts still name the PC keys.

| Switch | Action | Switch | Action |
|---|---|---|---|
| Left stick | Move (analog) | Right stick | Look |
| L stick click | Crouch (toggle) | R stick click | - |
| ZL | Aim / zoom | ZR | Fire |
| L | Next weapon | R | Throw grenade |
| B | Jump | A | Tap: melee, hold: holster |
| Y | Tap: reload, hold: use | X | Reflex (slow motion) |
| D-pad up | Flashlight | D-pad down | Medkit |
| D-pad left | Next grenade type | D-pad right | Next weapon |
| Minus | Objectives / status | Plus | Pause |

In menus the left stick and D-pad navigate, **B** confirms, **A** goes back, the right stick moves the cursor and **ZR** clicks. On the advanced option screens, **L / R** switch tabs. Holding **L stick + R stick** for one second swaps between the menu and gameplay layouts if the game ever picks the wrong one.

**Plus + Minus** opens the Quick Settings panel (the only Switch-specific control). Settings save when the panel closes.

| Setting | What it does |
|---|---|
| AIM ASSIST | **OFF**: none. **LOW**: light bullet assist only. **STANDARD** (default): console-style - bullet assist, ZL snaps to enemies near the crosshair, slowdown and tracking on target. **HIGH**: strongest snap, tracking and assist. |
| LOOK SPEED | Right-stick speed, 10-200%. 100% (the middle of the bar) is the default. |
| FPS COUNTER | Frame rate, CPU/GPU clocks, temperature and battery. |
| CONTROLLER | Turns controller input to the game off (overlay stays active). |
| MOTION BLUR | Raw engine motion blur. |
| AUTO TEST | One-button benchmark; play until it says DONE, then send the log. |
| MARK ISSUE | Adds a numbered marker to the log at that moment. |
| GPU DUMP | Captures one frame for graphics debugging (about 20 s). |

## Debugging

- The homebrew loader does not report hard CPU faults. If the log stops with no `FATAL` line, the game crashed silently. Disassemble from the last logged return address with `recomp disasm <exe> <hex addr> [count]`. `RECOMP_TRACE=1` logs every shim call's return address.
- `recomp analyze <exe> --out generated` writes `generated/analysis.md`, with function coverage, jump tables and import call sites.
- For bug reports, press **MARK ISSUE** in Quick Settings right after the problem and attach `sdmc:/switch/fear1/fear1.log`. **GPU DUMP** (or Minus + R) saves a frame to `sdmc:/switch/fear1/gpu-dumps/` for graphics problems.
- Menu problems: the log records the first 300 menu key presses with the screen and the selected item before and after (`menu:` lines).
- PC tests: `tests/runtime/test_aim_assist.cpp` simulates the camera, targets and players to test the aim assist without hardware (build with any C++20 compiler).
- More detail: [HANDOVER.md](HANDOVER.md) (pitfalls, runtime switches, open issues) and [docs/STATUS.md](docs/STATUS.md) (hardware-test log).

## Legal

The source code in this repository contains no game code or assets. Release builds contain machine code translated from the game's executables, and they need the original game data from your own copy to run. F.E.A.R. is © Warner Bros. Entertainment / Monolith Productions. This is an unofficial fan project and is not affiliated with or endorsed by them or by Nintendo.
