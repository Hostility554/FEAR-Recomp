# Handover

Static recompilation of F.E.A.R. (GOG Platinum Collection, PC v1.08) to a native Nintendo Switch 2 homebrew NRO.
The code base started on 2026-12-24 as a copy of [FEAR2-Recomp](https://github.com/Hostility554/FEAR2-Recomp)
v0.2.0; both games use Monolith's Jupiter EX engine, so most shims carry over. The run-by-run hardware log is
[docs/STATUS.md](docs/STATUS.md).

## Game files

- `FEAR.exe` v1.08, SHA-256 `c1678aa4df37e87c097f45d8eb68a7c379d99ad12d8da2771cf6235d9493d0b2` (GOG, no DRM).
- `GameClient.dll`, `GameServer.dll` and `ClientFx.fxd` come from `FEARE_8.Arch00` (the last patch archive wins).
- Module bases: ltmemory 0x10100000, stringeditruntime 0x10200000, gameclient 0x10300000, gameserver 0x10600000,
  clientfx 0x10A00000, snddrv 0x10B00000. GameClient addresses in the code and docs are rebased (DLL + 0x300000).
- `SndDrv.dll` must stay in the game folder: the engine only loads a sound driver after `FindFirstFile("SndDrv.dll")`
  finds it, and `LoadLibrary` maps it to the recompiled `Game/snddrv.rebased.dll`.
- `tools/scripts/prepare_game.py` writes the SD layout and checks every module against the build's SHA-256.

## Pitfalls (each cost at least one hardware run)

- **Stdcall argument counts.** One shim popping the wrong number of arguments corrupts the stack silently (the
  `SendMessageTimeoutA` shim popped 8, the API has 7). Check with `tools/scripts/check_stdcall_args.py`.
- **Dispatch overrides only catch indirect calls.** `rt::override_function` works for virtual / function-pointer
  calls. For a direct call, patch the lifted function with `tools/scripts/add_entry_hooks.py` (re-run after a
  re-lift): GameClient `0x1030A7C0` (`CBindMgr::GetExtremalCommandValue`) is hooked this way for the console look.
- **Controller bindings.** F.E.A.R. reads DirectInput through `SetDataFormat` + `GetDeviceState`; without the data
  format mapping (`shims/input/di_format.h`) and axis `GetProperty` answers, every binding shows `[unassigned]`.
- **Console code is still in the PC build.** F.E.A.R.'s Xbox 360 look model (`GPadAim*` cvars) and analog movement are
  fed by bind commands 22/23 (pitch/yaw) and 2/5 (forward/strafe); `shims/input/native_pad.cpp` answers them from
  the sticks. The fan patch [EchoPatch](https://github.com/Wemino/EchoPatch) maps the same commands (studied, not
  copied: GPL-3).
- **Auto-target.** F.E.A.R.'s console auto-target only runs on Easy and its candidate search finds nothing on this
  port; the port's own assist (`shims/input/aim_core.h`, tested by `tests/runtime/test_aim_assist.cpp`) picks the
  target and feeds it to the game's shot assist through the manager's `qsort` call.
- **Read the camera directly.** The auto-target manager's camera globals freeze while zoomed; the assist reads the
  camera object (`[[0x104ACAC4]+0x28]`) instead.
- **CPU clock.** The port requests 1.7 GHz (granted 1689.6 MHz). A HOME / sleep pause can put it back to 1100.8 MHz
  without an applet event; `sample_cpu_clock` reissues the request on an exact launch -> stock drop.
- **Advanced option menus** (`CScreenPerformanceCPU` / `CScreenPerformanceGPU`): keyboard focus cannot leave the
  option list, so the tabs are reached with L / R (`shims/input/menu_nav.cpp`, calls the screen's ShowGroup).
- **Bash on Windows:** heredocs halve backslashes; write scripts with backslashes as files.

## Runtime switches (`env.txt` in `sdmc:/switch/fear1/`)

| Key | Default | Effect |
|---|---|---|
| `FEAR1_AIM_ASSIST_LEVEL` | 1 | 0 LOW, 1 STANDARD, 2 HIGH, 3 OFF (Quick Settings writes it) |
| `FEAR1_LOOK_SPEED` | 100 | Right-stick speed, 10-200 % |
| `FEAR1_FPS_COUNTER` | 0 | Frame rate overlay |
| `FEAR1_AIM_ASSIST` | 1 | 0 removes the aim assist completely |
| `FEAR1_NATIVE_LOOK` | 1 | 0 = stick emulates the mouse instead of F.E.A.R.'s console look |
| `FEAR1_ANALOG_MOVE` | 1 | 0 = digital W/A/S/D movement only |
| `FEAR1_CLOCK_RESTORE` | 1 | 0 = do not restore the CPU boost after a system pause |
| `FEAR1_SOUND` | 1 | 0 = no audio |
| `FEAR1_MOTION_BLUR` | 0 | Raw engine motion blur |
| `FEAR1_SOFT_SHADOWS` | 0 | 1 lets the game use soft shadows (they render the scene unlit on this port) |
| `RECOMP_TRACE` | 0 | 1 logs every shim call's return address |

## Open issues

- Soft shadows: the stencil -> alpha mask (ShadowBlur_CopyStencil) comes out empty, so lights x 0; the renderer
  is kept on hard shadows (`patch_global_reads.py`, `fear1_soft_shadows` in `shims/d3d9/bridge.cpp`).
- Some surfaces and decals render as black squares (effect state / sampler setup; GPU dumps in `docs/STATUS.md`).
- Button prompts name PC keys (FEAR 2's prompt hooks are not ported).
- Heaviest scenes (~1000 draws) dip into the 20s: CPU bound on the game thread.
- Checkpoint saves cause a short hitch.
- Expansions (Extraction Point, Perseus Mandate) are not prepared or tested.
