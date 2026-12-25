# F.E.A.R. 1 port - status

Started 2026-12-24 from a copy of FEAR2-Recomp (v0.2.0 code). Game: GOG Platinum Collection, FEAR.exe v1.08
(SHA-256 c1678aa4...), game DLLs from FEARE_8.Arch00.

## Layout
- `build/fear1-bin/`: original FEAR.exe, satellite DLLs, GameClient/GameServer/ClientFx extracted from FEARE_8.Arch00.
- `generated/` (FEAR.exe, 9107 functions, 95% code coverage) and `generated-modules/<name>/` for gamedatabase,
  ltmemory 0x10100000, stringeditruntime 0x10200000, gameclient 0x10300000, gameserver 0x10600000,
  clientfx 0x10A00000, snddrv 0x10B00000.
- `tools/scripts/prepare_game.py`: SD layout `switch/fear1/FEAR/` (base game only), hash-checked modules.
- SD data dir `sdmc:/switch/fear1`, log `fear1.log`, NRO `FEAR1.nro` (title "F.E.A.R.").

## Build
```powershell
$env:FEAR2_BUILD_JOBS='10'
./tools/scripts/switch2_windows.ps1 -Target game -MsysRoot 'D:\Switch 2 Games\FEAR 2 PORT\.fear2-tools\msys64' -DevkitProDirectory 'C:\devkitPro'
```
PC debug harness: `cmake -S . -B build/headless -G Ninja -DFEAR2_HEADLESS=ON -DFEAR2_BUILD_TOOLS=OFF` with the
UCRT64 toolchain from `%USERPROFILE%\.fear2-tools\msys64`, run `build/headless/fear2_headless.exe --game <FEAR folder>`.

## Done
- FEAR 2-specific hooks disabled: native pad bridge, client-shell constructor, 0x6F6E54 global stub, physics
  rate/thread writes, all chunk patches (combat_probes/collision_paths/profile chunks).
- VC7.1 runtime: crt71_alias.cpp (generated) + crt71.cpp + msvcp71 strings in msvcp80/string.cpp.
- d3dx9_27 -> d3dx9_40 shims. DirectSound 8 software mixer (dsound8.cpp, `FEAR1_SOUND=1`).
- DirectInput: buffered keyboard, mouse acquire tracking -> gameplay/menu controller layout.
- Controller layout from FEAR 1's default PC keys (sdl_main.cpp gameplay[]).

## Not done / to check on hardware
- First boot never tested. Expect missing imports (iostream classes) or crashes: read the last log lines.
- Native engine gamepad (CLTInput hooks) and Switch button prompts: FEAR 2 addresses, not ported.
- Quick Settings rows tied to FEAR 2 (aim assist, physics, AUTO TEST experiments) do nothing useful yet.
- Expansions (FEARXP, FEARXP2) not prepared.

## PC harness (2026-12-24)
Builds (MinGW compat in shims/win_compat.h) and loads all images, but crashes at the first import call: MinGW/COFF
weak symbols make the import table point at the wrong host function (lands in imp_kernel32_GetCommandLineW+0x60 for
GetModuleHandleA). Same harness-only problem FEAR 2 had; the Switch (ELF) build is not affected. To make the harness
useful, generate imports without weak symbols (e.g. a strong table that looks shims up by name at load time).

## Hardware run 1 (NRO 2b675e5a, logs in build/analysis/logs-run1)
Boots: archives read, GameClient + ClientFX loaded (size match on the Temp\*.tmp copies works), D3D9 device 960x540,
effects compile (d3dx9_27 path OK), GDI font glyphs render. Process dies silently ~2.3 s in, while ClientFX loads FX
data (last sample GameClient 104465B4 -> ClientFX 10A0C120). No log message, libnx exception handler did not run.
Next NRO 7d4de3fa: __nx_exception_ignoredebug=1, CRASH line with far/guest address + last import, boot-sample every
100 ms with last import. ELF kept in build/analysis/elf-7d4de3fa.

## Hardware run 2 (NRO 7d4de3fa, logs in build/analysis/logs-run2)
Same silent death ~2.3-2.5 s; exception handler still never runs (even with __nx_exception_ignoredebug). Last import
before death: ClientFX _stricmp from 10A01223 (property-name compare while parsing FX data). Sound not involved
(SndDrv not loaded yet). Next NRO ca5f7ba9: FEAR1_CRASH_HUNT=1 samples the main thread's host PC/LR every 10 ms
("hunt:" lines, main-relative; addr2line with build/analysis/elf-ca5f7ba9/fear2.elf).

## Hardware run 3 (NRO ca5f7ba9, logs-run3)
Death after 2.625 s; 10 ms PC samples land in ClientFX FX parsing (f_10A011B0 -> _vsnprintf/guest_format, stricmp),
no single culprit. Next NRO cb2dec34: FEAR1_TRACE_AFTER_CLIENTFX=1 logs every indirect call ("ic ret -> target") and
every import call from ClientFX load until death (slow on purpose).

## Hardware run 4 (NRO cb2dec34, logs-run4): NOT a crash
User: black screen, no crash. Full trace (very slow) shows ClientFX loading ClientFX/*.Fx00p from FEAR.Arch00
correctly (TestFile, sky_test, Lighting, Characters_drone, ...). Earlier "deaths" were the log going quiet: a
CPU-bound main thread at the same priority starves the 0x2C sampler (Horizon does not time-slice equal priorities).
Next NRO b9f290a8: FEAR1_CRASH_HUNT=1 sampler at priority 0x20, every 50 ms for 90 s, to see where the game spins.

## Hardware run 5 (NRO b9f290a8, logs-run5)
Log still ends ~2.4 s even with the sampler at 0x20: the ASYNC LOG WRITER (cpu.cpp, 0x2C, drains every 200 ms) is
what starves, so queued lines are lost when the user quits. Fixed: log thread priority 0x20, and env
FEAR2_SYNC_LOG=1 for diagnostic runs. Next NRO 586e211e.

## Hardware run 6 (NRO 586e211e, logs-run6): process dies at 2.58 s (sync log, sampler 0x20 - all threads stop)
Last activity: effects done, GameClient 10346D10 loads the HARDWARE CURSOR: engine 00484260 extracts it to Temp
(GetTempFileNameA/CreateFileA) and calls LoadImageA(IMAGE_CURSOR, LR_LOADFROMFILE); then SetCursor via the cursor
manager. Checked and ruled out:
- ShowCursor loops (00484340 / 004841B0: while(ShowCursor(0)>=0)) terminate with our signed counter.
- Bink: FEAR 1 needs the old API (BinkCopyToBuffer@28, BinkSetVideoOnOff@8 not in the FEAR 2 shim); the engine
  checks all 10 procs (0050A6C6..) and disables video playback cleanly. Intro videos = later work.
- FEAR 2 lessons re-checked (docs/STATUS.md of FEAR2): data imports read as values (tools/scripts/find_data_imports.py:
  only _adjust_fdiv, _acmdln, both npos - all have real cells); satellite factories come via GetProcAddress (OK).
Next NRO : FEAR1_TRACE_FROM_CURSOR=1 logs every indirect/import call after the cursor load.

## Hardware run 7 (NRO de79a743, logs-run7)
Trace from cursor: after the cursor the engine extracts the game FONT (Temp file), AddFontResourceA, broadcasts
WM_FONTCHANGE (0047F900), then engine 0047FB20/0047FDF0 push_back into a static vector (0x575B48) -> _Insert_n
0047FBA0 -> operator new(4) = malloc (last logged call, 3.287 s). Death within ~3 ms (next 50 ms sample missing).
Call path: GameClient 10383138 (CInterfaceMgr init?) -> 10386BA0 (resource init) -> 10386AA0 font loop
(10386B2E -> engine AddFontResource 0042CE50) -> GameClient push_back 10386A30 into [this+0x588] -> 10385E50 ->
database reads (never reached). Next NRO 66d4b298: 2 ms PC+stack samples from the cursor load (frames: main-relative).

## Hardware run 8 (NRO 66d4b298, logs-run8)
Same end: last line = engine malloc(4) in _Insert_n (3.233 s) + a 2 ms PC sample. The x86 path after it is clean
(empty-vector insert: copy none, fill 1, set fields); GameClient's resource manager vector is constructed by
10386620 (zeroes +0x58C..0x594). Heap ruled out (16 KB blocks are small-class, never decommitted).
Suspicion: the PC sampler's thread pause (svcSetThreadActivity) kills the process - every "death" since run 5
coincides with a sampler pause, and the only run without it (run 4) kept running. Next NRO d4683938:
FEAR1_CRASH_HUNT=2 = guest-only sampling (no pause; guest regs + stack return addresses every 2 ms), trace off.

## Hardware run 9 (NRO d4683938, logs-run9): guest-only sampler (no pause), trace off
Log ends at 2.579 ("cursor loaded"), no further 2 ms sample: pause was NOT the cause. Death tracks main-thread
progress (fx30 effect -> death: ~20 ms at full speed, ~0.7 s with the trace), so it is main-thread code between
the cursor load and the font registration; samplers stall behind the game's own SD writes there.
Next NRO 541b4c9a: breadcrumb probes compiled into the lifted C (tools/scripts/add_probes.py; re-lift removes them):
engine 004842C5 0047FEE6 0047FEEB 0047FEF7 0047FC71 0047FC8D 0047FCA0 0047FCB0 0047FCED,
gameclient 10346DC1 10346DF8 10346E2F 10383135 1038313D 10386B31 10386B41 10386B4F 10386BF5 10386C07.

## ROOT CAUSE FOUND (2026-12-24, static): SendMessageTimeoutA shim popped 8 args, the API has 7
FEAR 1's WM_FONTCHANGE broadcast (engine 0047F900, 7 pushes) returned with guest esp +4; the engine then popped
the wrong saved registers (0047FEF9 pop esi/ebp/ebx) and GameClient crashed on the corrupted esi/ebp right after
the font registration - the silent "death" of runs 1-9. Fixed (user32.cpp, 7 args, writes a[6]).
tools/scripts/check_stdcall_args.py compares every stdcall shim with the pushes at the game's call sites: the other
28 flagged shims were verified against their Win32 signatures (heuristic noise). Next NRO 2e783027 (fix + probes).

## Hardware run 10 (NRO 2e783027): MAIN MENU REACHED
SendMessageTimeoutA fix confirmed: legal/splash screen and main menu render (180 FPS uncapped), first Present 6.8 s.
"Could not find suitable .SND sound driver" dialog = FEAR1_SOUND=0. Problems seen: DirectInput mouse acquired AND
released every menu frame (gameplay detection flipped), PunkBuster pb/pbcl.dll LoadLibrary 3x per frame (log spam).
Next NRO 0c7431a2: gameplay = mouse held acquired >= 300 ms; LoadLibrary "not available" logged 3x per name; vsync
forced when the game asks for IMMEDIATE (FEAR1_NO_VSYNC=1 to disable); FEAR1_SOUND=1 (SndDrv + dsound8, ACM covers
FEAR 1's PCM / MP3 voice+music / IMA ADPCM).

## Hardware run 11 (NRO 0c7431a2, logs-run11): FIRST LEVEL LOADS
Menu -> New game -> "Interval 01 - Inception" loading screen with briefing at 60 FPS (vsync cap works); GameServer
extracted+lifted (14.3 s); level data loaded by 23.6 s; continue pressed at 24.7 s, then the main thread went
silent (no frames, no message pump) while the platform thread kept logging - a main-thread hang, no crash.
Found: (1) no sound driver: the engine FindFirstFile("SndDrv.dll") (004236DA) in the game folder before
LoadLibrary, and prepare_game.py had skipped the original file -> copied, prepare_game.py keeps it now;
(2) "<key unassigned>": FEAR 1 resolves bindings by DirectInput object NAME ("Keyboard"/"M", "Mouse"/"Button 0",
"X-Axis") through EnumObjects/GetObjectInfo, which were stubs -> every binding was unassigned (no in-game controls).
Next NRO c0ec4a5c: SndDrv.dll in the folder; DirectInput EnumObjects/GetObjectInfo/GetProperty(KEYNAME) with
DirectInput's English names + type GUIDs; Query::GetData sleeps 100 us on S_FALSE (busy-wait loops such as
0050CC14 can no longer starve DXVK's worker on the same core); PreventFrameBuffering query skipped at 004F89ED (as
FEAR 2); infinite waits log "still waiting" every 5 s; guest-only sampler every 250 ms for 300 s (FEAR1_HUNT_MS /
FEAR1_HUNT_SECONDS, FEAR1_HUNT_FAST=1 for 2 ms from the cursor load).

## Hardware run 12 (NRO c0ec4a5c, logs-run12): SOUND WORKS, controller stuck in gameplay layout
SndDrv found + loaded, dsound8 mixing at 48 kHz, EnumObjects lists 101 keys / 8 mouse objects. With objects
enumerated the engine keeps the DirectInput mouse ACQUIRED IN MENUS too, so "mouse held >= 300 ms" switched the
controller to the gameplay layout at the main menu (B = Space, d-pad = X/Z keys): menus unusable.
Next NRO e63ce344: layout follows the engine's cursor manager - ShowCursor count < 0 (00484340 hides the system cursor
with while(ShowCursor(FALSE)>=0) for gameplay) = gameplay; transitions logged ("input: system cursor hidden/shown");
L3+R3 flips the layout by hand until the next cursor change.

## Hardware run 13 (NRO e63ce344, logs-run13): controls switch correctly; level start "hang" = slow checkpoint save
Cursor-based layout works (shown/hidden logged from 004841C7/004841DB). After continue the main thread sits in
WriteFile 1-8 bytes at a time (GameServer 1076111B -> 00448F16 stream writer): the Interval 01 autosave, unbuffered
(FEAR 2's buffering only matched \wbgames\fear2\save\). Next NRO 6fbd51a9: buffered writes/read-ahead for every file
under the SD data folder; FEAR 2 address-keyed save stats removed.

## FEAR 1 naming everywhere (NRO cb2d4553, user request "make sure everything is fear1 not fear2")
- String literals renamed with `tools/scripts/rename_fear_strings.py` (C/C++ tokenizer: literals only, never comments,
  identifiers or #include lines; dry run lists every change). env.txt keys are FEAR1_*; the env.txt loader maps any
  old FEAR2_<key> to FEAR1_<key>, and Quick Settings drops the old lines when it saves.
- SD files: fear1.dxvk.bin/.lut, fear1.pipelines, fear1.log; on first start the old fear2.* cache files are renamed
  (kept: no shader-cache rebuild) and fear2_game.exe_dxvk-switch.log is deleted. DXVK names its log after
  fear1_game.exe (util_env.cpp + patch 0001; the prebuilt libdxvk_switch2.a was byte-patched, same length).
  DXVK reports version 3.1.1-fear1.1 and reads FEAR1_EXP_* / FEAR1_RELAX_EQUAL_DEPTH.
- Build output is build/switch2/fear1.elf / fear1.nro (OUTPUT_NAME; ld --nx-module-name puts "fear1" in crash
  reports). The CMake target, FEAR2_* CMake/build variables, internal function names and the .fear2-tools toolchain
  folder keep their names (never on the SD card).
- On-screen messages say F.E.A.R.; checkpoint_io.h matches FEAR 1's user folder (Monolith Productions/FEAR/Save and
  /Profiles), test_checkpoint_io passes.
- Correction to 6fbd51a9: is_data_path() is also true for the game folder (sdmc:/switch/fear1/FEAR is inside the data
  folder), so that NRO also put read-ahead on the archives. Read-ahead is now off for game files again; write
  buffering stays for everything the game writes.
- Verified by scanning the NRO: the only FEAR 2 strings left are the three compatibility ones above.
- Lesson: in this environment the Bash tool halves backslashes even inside quoted heredocs - write scripts that
  contain backslashes (regexes, C++ paths) with the Write tool.

## Hardware run 14 (NRO 6fbd51a9 - the buffering build, before the rename; logs-run14)
- Level loads, briefing, Enter -> gameplay controls at 36.97 s. Then 14.6 s without frames: the checkpoint
  Save/Profile000/SinglePlayer/Reload.sav = 2,351,407 bytes in 185,787 WriteFile requests, but still 8,133 SD writes
  (write-ms 14,307). Cause: the save stream back-patches every chunk header - GetPos (004202B9), Seek back to the
  header (004202CE -> stream 00448F50 -> 0041C6B0 SetFilePointerEx FILE_BEGIN), two 4-byte writes, Seek to the end
  (004202FB) - and every seek drained the buffer. The process exit came the moment the save finished (most likely
  HOME -> Close pressed during the freeze).
- Buffering itself works: MPMissions.Gamdb00p 3,826 requests -> 3 writes, 9 ms (3.5 s in run 13).
- Read-ahead on the game archives (only in 6fbd51a9) doubled the level-load stalls: 10.7 s of blocked frames vs
  5.1 s in run 13. Already off for the game folder since cb2d4553.
- DXVK: "Failed to parse cache look-up table" -> cache recreated (runs 1-13 loaded 6..48 shaders). Run 13 was
  force-killed during the 15 s save and left a torn LUT tail; DXVK then discards the whole cache.
- Next NRO 3a22a1be: CheckpointWrites is a write-back window (checkpoint_io.h): seeks inside the buffered bytes only
  move a cursor, writes overwrite/extend the window, drain writes it out and rewinds the descriptor to the cursor
  (failed drains rewind to the window start and keep it). Save window 4 MiB -> the whole checkpoint in one write.
  Log line gains window-seeks=. test_checkpoint_io covers the FEAR 1 chunk back-patch pattern (35,254 requests ->
  72 writes with a 4 KiB window) and the failed-drain retry.
- TODO: tolerate a torn DXVK LUT tail (keep the entries that parse, rewrite the LUT without the tail) - needs
  dxvk_shader_cache.cpp rebuilt; the merged libdxvk_switch2.a holds 4 copies of that object and the meson dir
  still points at FEAR2-Recomp, so do it with a proper DXVK rebuild.

## Hardware run 15 (NRO 3a22a1be, logs-run15): save fixed, then a silent exit
- Checkpoint save solved: Reload.sav 2,351,407 bytes, 185,787 requests -> writes=1, window-seeks=16,264,
  write-ms 14.2, first-to-close 245 ms (was 14.6 s).
- Level load: 8.5 s of blocked I/O in one perf window (window-ms io=8457), hitches up to 1.3 s - next thing to
  speed up once the game survives.
- The process ends ~0.1 s after the save, exactly like run 14 (so run 14 was NOT HOME -> Close): no ExitProcess /
  exit / FATAL / CRASH line, only Mesa's "Native GPU at exit" lines. Those come from __nx_gpu_exit, which libnx's
  __appExit calls from __libnx_exit, i.e. newlib exit() or _exit() - and abort() ends in _exit(1). So something
  called abort()/exit() without printing. Runs that never finished a save (1-13) never showed the Mesa lines.
- Candidates found in the ELF: 1,241 direct abort() calls (DXVK and OpenAL Soft built with libstdc++ assertions:
  a failed std::array/span bounds check is a bare abort), 306 std::terminate (silent), Rust panic=abort in NAK
  (writes its message to fd 2 only), libnx __syscall_thread_exit -> exit(1) for a non-pthread thread. The 3D world
  is first drawn right after this save, so a graphics-path abort fits, but nothing proves it yet.
- Hunt sample during the exit: main thread in gameserver's message dispatch (10709C90 from 004558AB), guest threads
  alive: t260 main, t264 SndDrv (still waiting INFINITE on its 3 notify events since 2.8 s), t268 (004512A0).
- DXVK cache torn again by that exit ("Failed to parse cache look-up table").
- newlib's signal() handlers are per thread (_reent->_sig_func), so a SIGABRT handler cannot catch other threads.
- Next NRO 8d8a131b: platform/switch/exit_trace.cpp + `-Wl,--wrap=abort,--wrap=exit,--wrap=_exit`: the first call
  logs "EXIT abort(-1) on host/guest thread ... native frames, main-relative: ..." (x29 frame-record chain), any C++
  exception in flight, and on a guest thread the x86 registers, last indirect call and stack return addresses.
  Verified in the ELF: __assert_func, __cxxabiv1::__terminate, DXVK bounds checks, Rust abort_internal and
  __syscall_thread_exit all call the wrappers. Also: fd 2 is dup2'd to the log after freopen, so raw fd-2 writes
  (Rust panic text) land in fear1.log. Symbolise: ELF address = main (0xADAA0 in elf-8d8a131b) + offset, then
  `aarch64-none-elf-addr2line -f -C -e build/analysis/elf-8d8a131b/fear1.elf <addr>`.

## Hardware run 16 (NRO 8d8a131b, logs-run16): the exit catcher names the killer
- Same exit 20 ms after the checkpoint save, now with last words: `EXIT abort(-1) on guest thread (guest tid 260)`,
  `C++ exception in flight: St11logic_error`. Symbolised frames: std::string(const char*) from null <-
  imp_kernel32_WritePrivateProfileStringA (file.cpp) <- gameserver f_1079CF90 <- f_1079F920 <- ... <- 10709C90
  (server message dispatch).
- The server writes `[FEAR] Continue=%s|%s|%s` (the main menu's Continue entry) and then makes the documented flush
  call WritePrivateProfileStringA(NULL, NULL, NULL, file) (1079F9C3..1079F9C9). The shim turned the null section
  into std::string -> logic_error -> no handler before the lifted C frames -> std::terminate -> abort.
- Fix (NRO c740a3c8, elf-c740a3c8, main 0xADAA0): the INI shims follow Win32/Wine - all-null write = flush, returns FALSE; other null section
  fails with ERROR_FILE_NOT_FOUND; null file = C:\Windows\win.ini; GetPrivateProfileString with a null section/key
  returns the section/key name list (shims/kernel32/ini_list.h, tests/runtime/test_ini_list.cpp passes); the
  default value loses trailing blanks.
- Backstop: SHIM_DEFINE wraps every shim in try/catch; an escaping C++ exception is logged
  ("shim X (called from Y) threw T: what - returning 0", first 64) and the shim returns 0 with
  ERROR_INVALID_PARAMETER instead of ending the game. The ELF has .eh_frame + frame_dummy/__register_frame_info,
  so the unwinder reaches the shim's handler before any lifted C frame.
- Level load 13.5 s -> 24.1 s (hitches up to 1.26 s): the next performance target once gameplay runs.

## Hardware run 17 (NRO c740a3c8, logs-run17): GAMEPLAY - 9.5 minutes at 60 FPS
- INI fix confirmed: the checkpoint save (writes=1, 242 ms) is followed by gameplay; no EXIT, no "shim threw".
  Gameplay locked at 60 FPS, 300-530 draws/frame, ~9 ms CPU/frame; worst frame after the start 121 ms. The auto-test
  (Quick Settings) ran: under vsync every experiment measures 16.67 ms (fast-mode diff +0.036 ms), nothing to learn.
  The log ends without exit lines = HOME -> Close.
- Found and fixed for the next NRO (9707c9c2, elf-9707c9c2, main 0xADAA0):
  1. DXVK discarded its shader cache on EVERY start ("Cache was created with DXVK version 3.1.1-fear1.1, but current
     version is 3.1.1-fear1.1"): the earlier byte patch of the version literal (fear2 -> fear1) did not touch the
     compiler-inlined compare in parseLut (movk w1, #0x2e32 = "ar2."). Pipeline warm-up then skipped everything too
     ("shaders not in the shader cache") and the first world frame stalled 1.56 s compiling. DXVK is now rebuilt
     from build/src/dxvk-switch2 into a fresh build/dxvk/switch2 (the FEAR 2 copy kept as switch2.fear2-copy;
     cross file regenerated with FEAR 1 paths); the only fear2 strings left are the fear2D3D11* link names.
  2. New dxvk-switch patch 0008-shader-cache-torn-tail.patch: a torn last LUT entry (HOME -> Close while the writer
     appends) keeps every complete entry and rewrites the LUT without the tail (truncateLutLocked) instead of
     discarding the cache; entries pointing past the end of the .bin are ignored instead of wiping it at the first
     lookup. All 8 dxvk-switch patches reverse-check against the source copy.
  3. Level load 13.5 -> 24.1 s, io 8.5 s: LithTech reads the .Arch00 archives through its own 4 KB buffer (4 KB
     ReadFile refills, direct reads >= 2 KB, a seek per sub-file; FEAR.exe 0052CA90). New ArchiveReads
     (checkpoint_io.h) for read-only game-folder files: seeks only move the logical position, reads inside the
     cached block are free, fills start at 16 KB and double to 256 KB while reads stay sequential. The old 64 KB
     read-ahead dropped its buffer on every seek (that is why run 14 doubled the stalls).
     tests/runtime/test_archive_reads.cpp: 20,000 random seeks/reads byte-identical, LithTech pattern 9.2x fewer
     descriptor reads, random 4 KB reads never exceed one 16 KB block, EOF/negative seek/errors.
     FEAR1_ARCHIVE_CACHE=0 turns it off; "archive-cache:" logs every 8192 requests.
  4. Bink video was completely off: FEAR.exe resolves 10 Bink functions into 0057822C (BinkOpen, Close, Wait,
     CopyToBuffer, DoFrame, NextFrame, Pause, SetVideoOnOff, SetSoundOnOff, Goto) and logs "Invalid Binkw32.dll,
     video playback disabled." if one is missing - menu background (Menu.bik, Fear_Menu.bik), monitors
     (FEAR_Sec_Video, Armacham screens), animated effects (Fireball_02, Heli_Heat01...) were all missing. Added
     BinkCopyToBuffer (FEAR's video textures lock the texture and ask for BINKSURFACE32A, BINKCOPYALL on the first
     frame; Decoder::copy_rgba32, BT.601 limited range like RAD's shaders) and BinkSetVideoOnOff. Archived videos
     arrive via BINKFROMMEMORY (FEAR reads the whole .bik, 005111AA..005112E4), which the shim already handled.
     The splash stings (database SplashMovies: MonolithLogo 3,147,104 B, WBGames 4,034,280 B, TWIMTBP_640x480
     1,663,472 B; sierralogo is empty since 1.08) are recognised by size and skipped like FEAR 2's;
     FEAR1_PLAY_VIDEOS=1 plays them.
  5. FEAR 2 leftovers in the log: "Switch DX11: shared saves at .../My Games/FEAR/savegame" -> "saves and settings:
     .../Monolith Productions/FEAR"; banner "Direct3D 11" -> "Direct3D 9".
- Checked and fine: ACM MP3 (2,300 streams, only 6 closed early with ~800 bytes left = stopped sounds), SndDrv
  stream thread (idle until music starts), Mesa's own cache (grows and flushes per entry: 32 -> 680 entries over
  the runs), input (move/look/jump/crouch/reload/sprint), effects with 0-pass techniques (as authored), the
  EXPBIAS -0.5 depth bias (game-set, weapon-in-front style).

## Console control layout (NRO 3f5c47a5, user request: "align with the Switch 2 Joy-Cons")
- Gameplay follows the console F.E.A.R. layout by button position: B jump, A melee (hold 0.5 s: holster H), Y tap
  reload / hold interact-swap (F), X health kit (Z), ZR fire, ZL grenade (G), R next weapon (wheel), L slow-mo (Ctrl),
  L3 crouch and R3 zoom (both toggled: the PC actions are held keys), d-pad up next grenade type (cycles the
  Grenade_0..2 keys 4/5/6; NextGrenade has no default PC key), down flashlight, left/right lean. + pause, - status.
- Defaults decoded from profiledatabase/Defaults.Gamdb00p (UTF-16 object names at pool offset + 28): Holster H,
  Grenade_0..2 4/5/6, DropWeapon B, Mission M, Radio V, NextGrenade/LastWeapon unbound.

## No character voices (NRO bdfa214e)
- User: mouths move, no voice. 3,433 of 4,124 voice/*.wav are MP3-in-WAV (tag 85, mono/stereo 44.1 kHz, ~64 kbps);
  lip sync comes from the separate SPIL chunks, so animation worked. SndDrv decodes a whole line in ONE
  acmStreamConvert (10B03785 open, 10B037B2 prepare, 10B037C6 convert; dst = acmFormatSuggest avg / src avg x src
  + 16 KB). shims/audio/acm.inc (written for FEAR 2's 512-byte feeds) rejected any src/dst over 8 KB -> every line
  silent. Now: guest-span checks instead of the cap, consumed-offset loop, a complete last frame decodes without
  a following header, ACM_STREAMSIZEF_SOURCE answered. Checked on real lines: 12396.wav 65,664 samples = fact chunk.
  Music streaming (10B04B32: acmStreamSize DESTINATION 0x2000 -> 512 B feeds) unchanged.

## Hardware runs 18-19 (NRO 3f5c47a5): "controller doesn't work" = every binding [unassigned]
- Keys did reach the game (W/A/S/D, Space, Ctrl, G, Z... logged, gameplay layout active), mouse look sent, yet draw
  counts stayed exactly constant (288 / 547) = nothing moved. User photos: Configure Controls lists every action as
  [unassigned]; a JOYSTICK screen exists too. Bink works now (menu Menu.bik 512x512 plays, stings skipped).
- Cause: FEAR 1 stores resolved bindings in the profile (Profiles/Profile000.gdb, 3,536 B). The profile was created
  around run 11, when DirectInput EnumObjects/GetObjectInfo were stubs, so every binding resolved to nothing and was
  saved that way; fixing EnumObjects (run 12) never repaired the stored profile. ArchiveReads was cleared: every
  entry of FEARL_8.Arch00 (Defaults.Gamdb00p) and 3,000 of FEAR.Arch00 read byte-identical through it, in order,
  shuffled and with random sizes (616.6 MB read for 616.5 MB of data in order).
- Fix (NRO 08571d5d): repair_unbound_profiles() in sdl_main.cpp renames Profiles/*.gdb to *.gdb.unbound-bak once
  per card (marker Profiles/.bindings-repaired-v1) so the game builds a fresh profile from the defaults;
  FEAR1_KEEP_PROFILE=1 skips. Settings stored in the profile (difficulty, volumes) reset; saves stay.

## Hardware run 20 (NRO 08571d5d, logs-run20)
- Profile repair ran once (Profile000.gdb -> .unbound-bak); the game wrote a fresh profile of 10,904 B (old one
  3,536 B = bindings were missing). Fresh settings picked 2560x1440 and presentation interval 0; the user switched to
  1280x720 in the display menu (Reset applied). Level load 71 -> 75 s (was ~10.5 s before ArchiveReads).
- Level 74-130 s: scene alive (186-1290 draws) but no buttons pressed, no music stream and no MP3 voice streams;
  in-world Bink videos played. Then pause menu, a reload at 148 s, HOME -> Close at 152 s. Movement and voices still
  to be confirmed by the user.
- Correction from the user: 74-130 s was the graphics-options performance test, not gameplay. Then New Game crashed
  at ~80% of the loading screen (log ends 152.6 s, no EXIT line = CPU fault).
- Cause: the test level loaded GameServer (Gam006C.tmp), leaving the level unbinds it (bm_UnbindModule 0x47D7A0:
  FreeLibrary + delete temp file), New Game binds it again (Gam0080.tmp). Our FreeLibrary was a no-op and LoadLibrary
  returned the already-shut-down image: no fresh .data/.bss, no constructors, so stale server globals.
- Fix (NRO 50cac0b9): reference-counted lifted DLLs; last FreeLibrary runs DLL_PROCESS_DETACH; next LoadLibrary
  re-maps the file over the same range (rt::reload_module: zero, copy sections, same import thunks) and runs
  DLL_PROCESS_ATTACH. __dllonexit now keeps the real table so static destructors run at detach (interface holders
  unregister before the reload registers them again). FEAR1_KEEP_DLLS=1 restores the old reuse behaviour.

## Hardware run 21 (NRO 50cac0b9, logs-run21)
- DLL reload fix confirmed: graphics test, then New Game loaded (GameServer Gam0070.tmp) and played at 60 FPS.
- User: still cannot move, "only 1 button works each time" (this time fire). Keys were sent (W/A/S/D, Space, Ctrl,
  G, X, Q... in gameplay layout). Cause: LithTech input_dx (0x482FA0) builds its OWN data format from EnumObjects
  (flags 3 axes, 0xC buttons, 0x10 POVs; GetObjectInfo BYID): one DWORD per object in that order, dwOfs = index*4,
  pguid = the object's guidType, dwType as enumerated, DIDF_ABSAXIS/RELAXIS by device. It polls GetDeviceState
  (count*4 bytes) and buffered GetDeviceData and indexes by dwOfs >> 2 (0x4833D0). Our shim ignored SetDataFormat and
  wrote keys at their DIK byte and mouse buttons at 12+i: random objects lit, every mouse button = button 0.
- Fix (NRO 086dd36d): shims/input/di_format.h maps the format to device objects like DirectInput (type bits,
  instance or DIDFT_ANYINSTANCE, GUID); GetDeviceState/GetDeviceData write through it (buttons a byte 0x80, axes a
  LONG). Log line "input: SetDataFormat(keyboard): ... W at N". Test tests/runtime/test_di_format.cpp.
- GPU dumps (car at the start of the first level): dashboard area black, pillars flat grey. 562 draws, 0 failures in
  the capture; not diagnosed yet (needs a reference of what is missing).

## Hardware run 22 (NRO 086dd36d, logs-run22)
- SetDataFormat fix confirmed: "keyboard: 101 objects, 404 bytes, W at 64"; mouse 8 objects. User: walking works.
- Right stick (mouse look) does nothing although "mouse delta" reaches GetDeviceState in gameplay. Cause: when FEAR
  builds an AXIS binding (0x481A31) it calls GetProperty(DIPROP_GRANULARITY) and drops the binding on failure; our
  GetProperty answered only KEYNAME/SCANCODE/BUFFERSIZE. Buttons skip that call, so keys and fire worked. (Mouse axes
  use a fixed -256..255 range in 0x482FA0; other devices ask DIPROP_RANGE.)
- Fix (NRO cd1b802f): GetProperty answers AXISMODE (mouse relative), GRANULARITY (1, wheel 120), RANGE (no min/max),
  DEADZONE 0, SATURATION 10000; DIPH_BYOFFSET resolves through the game's data format. Log "input: GetProperty(...)".
- Car at level start: GPU dump 150323 shows the car body as a flat black silhouette (user: "black mark where the car
  is going to stop"); interior flat grey in earlier dumps. 301 main-view draws, all with a texture bound, 0 failures.
  Next: identify the car draw (shader hashes in draws.txt) and compare constants/lighting.

## Hardware run 23 (NRO cd1b802f, logs-run23): aiming works, 15 min session
- GetProperty(mouse, GRANULARITY) answered for X/Y/Wheel at 4.0 s; user played 15 min and only asked for a new layout.
- Layout changed to the FEAR 2 port's (user request), NRO dea64303: B jump, A melee (hold holster), Y tap reload /
  hold use (F), X slow-mo, ZL aim/zoom (Shift held), ZR fire, L and d-pad right next weapon (wheel), R grenade,
  R3 crouch toggle, d-pad up flashlight, down medkit, left next grenade (cycles 4/5/6), - status, + pause.
  FEAR 1 has no sprint (FEAR 2's L3 is free); lean (Q/E) has no button now.
- Black objects (car body, crate, cabinet top; blood decal on a black square): effect 09BD1260 pass 0, pixel shader
  9e599fdf5905 declares s3 (sEnvironmentMapSampler) as a CUBE sampler, but the bound texture is 2D
  (128x128 DXT3, L6). FEAR's texture builder (0x50A210) creates a cube only when the texture object's type field
  [+0x38] == 2 (CreateCubeTexture at [dev+0x64], MIPCUBEMAP cap tested at 0x577040). dea64303 logs every
  CreateCubeTexture ("d3d9: CreateCubeTexture #n") to see whether cubes are ever made.

## Hardware run 24 (NRO dea64303, logs-run24)
- Cube textures ARE created (32+, all hr 0: 64-1024 edge, DXT1/DXT3/A8R8G8B8), so the black shiny objects are not a
  creation failure: the game binds a 2D texture (same batch as the material's other maps) to a sampler its shader
  declares as a cube. Native drivers sample the bound texture; DXVK reads black. DXVK already has
  d3d9.forceSamplerTypeSpecConstants for such games (SpellForce 2, SWTFU2); its FEAR profile (FEAR.exe regex, only
  maxFrameRate) would not match fear1_game.exe anyway. NRO 8af81948: DXVK_CONFIG gets
  "d3d9.forceSamplerTypeSpecConstants = True" (FEAR1_SAMPLER_TYPE_FIX=0 disables).
- User: aiming less smooth than FEAR 2. Log: per-poll mouse deltas alternate ~10 / ~20 at constant deflection: the
  controller update runs ~1.5x per game frame and added a fixed step each time. Now the right stick sets a velocity
  (controller_look_velocity) integrated in controller_relative() by real time since the previous poll
  (FEAR1_LOOK_STEPPED=1 = old behaviour).
- Aim assist: the Quick Settings AIM ASSIST row is FEAR 2's (shot bend / snap / slowdown hook FEAR 2 code at FEAR 2
  addresses); FEAR 1 PC has no aim assist, so the row does nothing. Needs a FEAR 1 implementation (target query in
  GameClient) - not started.

## Aim assist for FEAR 1 (NRO b5a19bf3, user: "we need the aim assist, track it and build it in")
- FEAR 1 v1.08 still has the console auto-target manager: GameClient 0x10304B30 (CAutoTargetMgr update, called
  every frame from the player manager at 0x103BA752; singleton at 0x104A3BA0 via 0x10304770). Gates: camera mode
  ([player+0x28]+0x15C == 3), a weapon, weapon DB UseAutoTarget (1 = single player only: client shell
  0x104A4FE8 +0x5F08 game type must be 0; 2 = always), [player+0x1F1] == 0. Database/FEAR.gamdb00p: all 65 weapons
  UseAutoTarget 1, AutoTargetAngle 10 deg, AutoTargetRange 3200; turn rate AutoTargetSpeed / MPAutoTargetSpeed.
  Candidates: characters (client shell +0x6198, skips the local player), model nodes, aim magnets (+0x6278);
  sorted (comparator 0x103037D0), chosen by 0x10303900, which writes +0x04 = normalize(target - camera pos).
  Layout: +0x00 lock byte (cleared each update), +0x04 target dir, +0x10 eased aim dir, +0x1C angle,
  +0x20 range^2, +0x34 candidates (count byte +0x474, max 68). Globals 0x104A401C camera pos, 0x104A4028 camera fwd.
  The game uses it only for the shot direction (0x1032B8DF) and the crosshair (0x10365430).
- shims/input/aim_assist.cpp: on each mouse read (user32 controller_relative), when the lock byte is set:
  slowdown of the stick look (LOW 0.75, STANDARD 0.55, HIGH 0.42 at the centre, none at 10 deg), tracking while
  aiming or moving (3 / 5 x error per second, cap 1.2 rad/s), ZL snap (60% within 6 deg / 80% within 10 deg over
  120 ms). Radians per count are learned live from the camera forward change per delivered counts (6 samples
  each axis). Quick Settings AIM ASSIST level selects; FEAR1_AIM_ASSIST=0 off. Log "aim-assist: ..." every 10 s.

## Hardware run 25 (NRO 8af81948, logs-run25)
- Look smoothness fixed: per-poll deltas steady (20, 20, 19, 20 ...) instead of 10/20 alternation.
- d3d9.forceSamplerTypeSpecConstants active ("Found config env") but the black objects remain (car, cabinet top,
  blood decal square). Dump 155848: the black object is a skinned prop (mModelObjectNodes 1152 B = 18 nodes, 1122
  triangles) with the env material (effect 081D8DD0, VS 230b32888106 / PS 9e599fdf5905): its base pass darkens the
  area, its light passes (EQUAL depth, same bias as the base pass) add almost nothing. Textures: diffuse/emissive
  DXT3, normal 256x256 A8R8G8B8 L9, env 128x128 DXT3 (2D on a cube sampler), env mask 512x512 DXT3.
  Ruled out: depth bias mismatch between passes, bias guards, position invariance (SM3 converter marks it).
  Hypothesis: a blank normal map (lighting = 0). NRO 48f8de23 adds content summaries to GPU dumps
  (" mean r,g,b,a zeroN%" for 8888 textures, " zeroN%" for DXT) to confirm on the next capture.

## Aim assist v2: FEAR 2 behaviour (NRO 5d871a93; user: "it doesnt really snap like FEAR 2")
- v1 (48f8de23) only slowed, followed gently and snapped 60 % within FEAR 1's fixed 10 deg cone.
- v2 copies FEAR2-Recomp fear2_pad_camera/track_enemy: active on ZL / ZR / stick > 16 % / already tracking, break
  away at stick > 90 %; cones x (0.5 + 0.5 s): fresh ZL 20, ZL 14, fire 10, hip 7, kept within 22 (ZL) / 11 (hip);
  fresh ZL turns fully onto the target in 0.055 + 0.15 (1 - s) s, following re-centres with a 0.032 + 0.15 (1 - s) s
  time constant; look speed max(0.24, 1 - s). s = Quick Settings AIM ASSIST (15 / 40 / 95 %).
- FEAR 1's selection cone is widened to 22 x (0.5 + 0.5 s) deg: override of the ILTDatabase GetFloat (vtable +0x80
  of [0x104AFA30]) only when called from the float reader 0x10301040 (return 0x1030106D) for AutoTargetAngle (its
  caller returns to 0x10304BE2). Calibration needs 3 samples per axis.

## Hardware run 26 (NRO 48f8de23, logs-run26) and NRO 00c4a716
- Aim assist v1 log: "reads 0" for 4 minutes = the camera forward global never written: FEAR's auto-target update
  stopped at a gate. Client shell +0x5F08 is the DIFFICULTY (0 Easy, 1 Normal default, 2+ Hard; 0x1033DC73 picks
  CD_Easy / CD_Norm / CD_Hard), not the game type: UseAutoTarget 1 = "Easy only" (console behaviour). Fix: override
  ILTDatabase GetInt32 (vtable +0x7C) for the read returning to 0x10304B99: 1 -> 2 (always) while assist is on.
  (Also enables FEAR's own shot bending on every difficulty.)
- Black decal squares / black props: dump 161508 (texture content summaries) shows normal maps are fine
  (mean ~125,126,244). Every draw had alpha test OFF and decal base passes (bias -1.79) drew opaque. Cause: the
  D3DX effect shim (FEAR 2) mapped only 22 of the 103 effect render-state operations; FEAR 1 passes also set
  ZWRITEENABLE (3), ALPHATESTENABLE (4), ALPHAREF (10), ALPHAFUNC (11), stencil ref/masks, BLENDOP, fog... all
  dropped. Now the full table (Wine state_table order, ops 0x00-0x66) except the engine-owned DEPTHBIAS (0x62) and
  SLOPESCALEDEPTHBIAS (0x4F). FEAR1_EFFECT_STATES=legacy restores the old subset.

## Hardware run 27 (NRO 00c4a716, logs-run27): assist runs but never locks; user: enemies "just stand around"
- UseAutoTarget override hit at 26.6 s; the manager now runs (~1200 reads / 10 s) and calibration converged
  (yaw 0.0055 rad/count, pitch -0.0055), but locked = 0 throughout, and the AutoTargetAngle hook never logged.
- Candidate filter 0x10304917: a character FX (client shell +0x6198 list) counts when +0x4D (player) or else
  +0x84 == 2 (likely the hostile person type sent by the server). If no AI is "hostile" on the client, the
  server-side relationship may be broken too, which would also explain passive enemies.
- Ruled out for the AI: inherited FEAR 2 hooks (none installed in FEAR 1), QueryPerformanceCounter/Frequency
  (10 MHz, steady clock), no errors or missing imports in the log.
- NRO b76f8d0a logs every 10 s: character count, per character [index:p(+0x4D)/(+0x4E) t(+0x84)], manager candidate
  count (+0x474), and the native AutoTargetAngle on the first matching read.

## Hardware run 28 (NRO b76f8d0a, logs-run28: prev.log = legacy states + assist, log = legacy + assist off)
- Character list (+0x6198, 200 slots) has hostile entries (+0x84 == 2: slots 3, 4), so hostility IS set: not the
  cause of passive AI. Still 0 manager candidates (+0x474) and no lock; AutoTargetAngle hook never matched.
- Candidate check 0x10303AB0: cos(AutoTargetAngle * 0.01745 * 0.5) cone, dist^2 <= +0x20 (range^2), a 1600 (40 units)
  minimum, then a second cone from the camera FOV ([0x104AC8EC] vtable +0x114, default 0x104702FC), then a ray.
- NRO f5af72b4 logs every 10 s the manager cone (+0x1C) and range^2 (+0x20) and, per hostile character, distance and
  angle from the camera (ILTClient GetObjectPos = [0x104A5418] vtable +0x20) to find the failing check.

## Hardware run 29 (NRO f5af72b4, logs-run29): "a crash" = accidental quit
- Card env.txt still had FEAR1_EFFECT_STATES=legacy and FEAR1_AIM_ASSIST=0, so no assist diagnostics.
- No crash: at 92.9 s both sticks were clicked (L3+R3 = instant manual flip to menu controls), so gameplay sent
  arrows/Enter; + opened the pause menu, a stick-up pulse selected Quit, A A confirmed -> FreeLibrary x3 + exit(0).
- PunkBuster checked (user question): only multiplayer code references it (server filter/menu options, config key
  lists); the engine's pbcl/pbsv loader returns "could not load" and leaves it off, as on a PC without PB.
- Fix (NRO f409da40): L3+R3 must be held 1 s to flip the layout; quick presses pass through as R3/L3 clicks.

## Hardware run 30 (NRO f409da40, logs-run30): why FEAR never locks
- Manager cone 10 deg, range^2 10,240,000 (3200), and hostile characters sat 1.2-4.3 deg off the crosshair at
  700-1600 units, yet 0 candidates. 0x10303AB0 (candidate test) has no ray: range, 40-unit minimum, then a cone from
  the camera's vertical FOV: FovY console variable via globals 0x104AC8EC (ILTClient*) / 0x104AC8E8 (handle),
  cos(FovY * pi/180 * 0.5); if the pointer is null it uses 0.0 -> cos 0 = 1 -> nothing passes. Then the cone apex
  is moved back by AutoTargetOffset (300). The line-of-sight ray is in the selection (0x10303900: ILTClient
  IntersectSegment vtable +0xD4, filters 0x10303720 objects / 0x103035C0 shoot-through polys; lock if it hits the
  candidate). FovY globals are set at 0x103ABD57 (GetConsoleVariable +0x10C, create with 70 via +0x118).
- NRO b5a47feb: if 0x104AC8EC is empty, fill both globals the same way; logs FovY value, pointer and handle.

## Hardware run 31 (NRO b5a47feb, logs-run31): enemies fight back; FEAR still never locks
- User: "the enemies fight back now". No code touching the AI changed (b5a47feb only added FovY logging/repair,
  and the repair never triggered), so the earlier passive enemies were situational (scripted/unaware encounters).
- FovY globals were valid all along (client 0056A2A8, var 03DFEFB0, FovY 70). Widescreen uses FovYWidescreen
  (0x104AC8F8/F4) when [[0x104AC070]+0x20] is set; AutoTargetOffset is a console variable (default 300). Hostile
  17 at 1137 units 1.1 deg off the crosshair: still 0 candidates. FEAR's node collection (0x10303FD0: model node
  transforms via [0x104AFA90] and ILTModel calls [ebp+0x2C]/[ebp+0x34]) may be what fails; not pursued.
- NRO a75248da: own target selection with FEAR's data and FEAR's visibility rule: hostile character FX (+0x84 == 2),
  GetObjectPos (ILTClient +0x20), aim at object +24 then +0 height, IntersectSegment (ILTClient +0xD4) with FEAR's
  query layout (From, To, Flags 7, filters 0x10303720 / 0x103035C0 at +0x20/+0x24, user data = &query at +0x2C)
  and visible only when info +0x1C == the character's object; selection every 40 ms (immediately on a fresh ZL),
  line of sight rechecked every 100 ms for the tracked target. FEAR's own lock still wins when present.

## Hardware run 32 (NRO a75248da, logs-run32): AIM ASSIST WORKS
- Own selection at HIGH (0.95): 129 selection runs, 28 picks, 13 ZL snaps, 3438 of 6026 mouse reads tracking a
  target, line of sight 289/370 (cover correctly rejects). Calibration yaw 0.0057, pitch -0.0060 rad/count.
  FEAR's own manager still collects 0 candidates (its native shot bending never runs; the view assist makes up
  for it). Session ended in a menu at 93 s (HOME close), no crash.
- Leftovers that never mattered: the AutoTargetAngle GetFloat hook never matched; the FovY repair never triggered.

## User feedback on a75248da: "terrible" lock-on (targets under the map, crosshair wanders away)
- Rays reached characters through floors: FEAR's poly filter 0x103035C0 treats surface 0xCA and
  CanShootThrough+CanSeeThrough surfaces as see-through, and its surface lookup 0x10432AA0 (ILTCommon +0x40 into an
  unset stack slot) returns garbage when the engine query fails. NRO 3a97c011: no poly filter (every world polygon
  blocks); ray outcome counters in the log (target / world / other object / no hit).
- Follow loop: one correction per camera update (the game reads the mouse twice per frame before turning), using
  the time since the last correction; firm stick push (> 50 %) against the correction breaks the lock with a 500 ms
  re-acquire cooldown (fresh ZL still snaps).

## Hardware run 33 (NRO 3a97c011, logs-run33): "janky: locks on and lets go"
- Line of sight now blocks on the world (all 160 blocks hit one handle, 023552C4 = level geometry; 46 no-hit).
- Causes of the jank: (1) the break-away rule fired while following a moving target (correction flips sign when the
  crosshair passes the target while the stick still pushes); (2) one mouse count = 0.0055 rad = 0.31 deg at FEAR's
  mouse sensitivity, so stick look and assist moved in visible steps; (3) a single failed line-of-sight check (every
  100 ms) dropped the target.
- FEAR 1 still contains the console gamepad aim model (GameClient 0x103B7546..: commands 0x17/0x16 analog via the
  binding manager, GPadAimPowFn / Sensitivity / AspectRatio / Edge* / QuickTurn* console variables). Bindings are
  analog-capable (Device, Object, Scale, Offset, DeadZone*); mouse X/Y drive the Yaw/Pitch commands. A native
  DirectInput gamepad bound to Yaw/Pitch is the long-term route to console feel (not done).
- NRO 61554485: precise look: override of CLTInput +0x2C GetDeviceObjectValue (0x481FA0) and +0x30 (0x482020): for the
  mouse (device +0x04 == 1) X/Y objects add (exact - delivered integer) * object scale (+0x08), so the game gets
  float-precise look and assist. Stick look and assist now only in the per-frame GetDeviceState read (buffered
  reads never reach axes). Break-away rule removed (only stick > 90 % breaks, as FEAR 2). Line of sight must fail
  twice in a row (~200 ms) to drop. FEAR1_PRECISE_LOOK=0 disables the axis hook.

## Aim assist v4/v5: tested on the PC (user: "no more hardware testing; make big smart changes, test on PC")
- Run 34 (61554485) logs: rad/count estimate swung 0.0050-0.0063; user: drifts off target, locks on random things.
- Facts found: default mouse Yaw/Pitch bindings (profiledatabase/Defaults, GADB records: header 7 dwords, attributes
  [name, type, 0, count, values]): Mouse X/Y-Axis, Scale 3, Offset -1.5, dead zone disabled -> 3/512 rad per count.
  Look update 0x103B7546 dampers: MouseAimDampen 0.8, MouseMeleeDampen 0.6, MouseSloMoDampen 1, MouseDeathDampen;
  console gamepad model GPadAimPowFn 2, GPadAimSensitivity 2, Edge threshold 0.75 / delay 0.25 / accel 1 / x1.6.
  CCharacterFX +0x4E = dead (death handler 0x10313A80). InputRate is only stored, not used for smoothing.
- Core moved to shims/input/aim_core.h (no guest memory) + glue shims/input/aim_assist.cpp; PC simulator
  tests/runtime/test_aim_assist.cpp: FEAR-like camera (3/512, optional ZL damper, 0-3 frames latency, variable dt,
  changed sensitivity), moving/hidden/dying targets, scripted players, 2000 randomised episodes (500k frames) with
  invariants. 88 checks pass at LOW / STANDARD / HIGH.
- v4 (b255cf43): engaged-only (ZL / ZR / stick), alive targets only, closer enemies preferred, no auto-switching,
  intent: steering away yields at once and abandons after 0.15 s beyond 3 deg x (0.5+0.5s), switching when the
  crosshair is moved onto another enemy, feed-forward of the target's angular velocity.
- Run 35 (b255cf43): zoomed rate measured 0.00577 = unzoomed (ZL does not trigger MouseAimDampen here); the 0.8
  assumption overshot ZL snaps until samples arrived (pitch never got enough). The simulator then showed the real
  culprit: closed-loop snaps overshoot with input-to-camera latency (10 deg snap: 1 frame -> 1.3-4 deg, 3 frames ->
  7-12 deg, HIGH + 4 frames lost the target).
- v5 (39d365bc): open-loop snap (planned once on the fresh ZL press, delivered over the snap time, 0.15 s settle),
  centring tau >= 0.1 s, zoomed rate = unzoomed until measured, rate samples windowed over frames until >= 3
  counts. Right stick: FEAR console curve (shims/input/look_curve.h: u^2, 2.8 rad/s x LOOK SPEED, edge boost x1.6,
  vertical x0.8, radial dead zone; FEAR1_LOOK_CURVE=0 = old curve). Trace of the first 3 ZL snaps ("aim-trace").
- Release env.txt staged: crash-hunt / synchronous-log / thread / wait / present logging removed.

## Hardware run 36 (NRO 39d365bc, logs-run36): the ZL problem found in the snap trace
- aim-trace: while ZL was held the camera globals 0x104A401C/0x104A4028 stayed constant for 15-30 frames
  (yaw 12.253 deg for 0.25-0.5 s) and then jumped ~9 deg: FEAR's auto-target manager only writes them on frames its
  gates pass, and zooming fails them. The assist steered on a stale view -> lurches/drift with ZL.
- NRO 3394e6e2 (core v6): camera read directly every frame with FEAR's own helpers: camera [[0x104ACAC4]+0x28],
  rotation 0x10301730 (camera +0xB8 x +0x1C), forward 0x10301650, position camera +0x10; manager globals only as
  fallback. Stale-view guard in the core (no centring while the reading has not changed for 3 frames despite sent
  movement); simulator S21 (reading refreshed every 15 frames). 91 checks pass.
- Native Xbox 360 shot assist: the auto-target manager's qsort (return 0x10304CB1, msvcr71 qsort shim hook
  shim::aim_qsort_hook) gets the tracked target as its single candidate (mgr+0x34: point, object; count byte
  mgr+0x474 = 1) when it is within FEAR's 5 deg half cone; FEAR's own selection (ray), lock and eased aim
  direction (AutoTargetSpeed) then bend the shots (weapon fire 0x1032B8DF). Log "native shot assist fed N".

## Native console look, after EchoPatch (NRO 42064a09; user: "make it play like a native Xbox 360 game")
- EchoPatch (github.com/Wemino/EchoPatch, GPL-3, studied only) adds FEAR 1 XInput support by hooking
  CBindMgr::GetExtremalCommandValue (GameClient 0x1030A7C0, signature 83 EC 08 56 57 8B F9 8B 77 04 3B 77 08 ...)
  and IsCommandOn (0x1032A840): commands 2 Forward, 5 Strafe, 22 Pitch, 23 Yaw get stick values (radial dead zone
  7849/32767). FEAR's look update (0x103B7320) reads 23/22, applies the console model (GPadAimPowFn, Sensitivity,
  Edge*, AspectRatio, zoom magnitude) x frame time and ADDS it to the mouse look (0x103B799F); mouse look comes from
  other commands (12/11 read at the top). Same structure as the FEAR 2 port's engine gamepad slot.
- Port: tools/scripts/add_entry_hooks.py patches the lifted f_1030A7C0 with "if (fear1_cmd_value_hook(c)) return;"
  (the look code calls it directly; re-run after a re-lift). shims/input/native_pad.cpp answers 23/22 in gameplay
  with the right stick x sqrt(LOOK SPEED) x aim-assist slowdown; user32 stops sending the stick as counts while it is
  active (aim assist corrections still go out as counts); rate learning pauses meanwhile. FEAR1_NATIVE_LOOK=0 = old
  mouse-emulated look. Movement (2/5) still digital W/A/S/D: analog movement is the next step.

## Run 37 (NRO 42064a09, logs-run37): native console look confirmed; analog movement added (NRO 49872215)
- 36 min session, no errors. "look: FEAR 1 native console look active" at 34.5 s; camera read directly every frame
  (0 from manager globals); snap traces converge smoothly (err 1.2 deg -> 0 in ~0.2 s, 3.5 deg -> 1.2 deg then track),
  no overshoot. 95 picks, 27 snaps, 424 native shot-assist feeds by 600 s; rate learning paused (samples 0) as designed.
  Gameplay 58 fps average, 83 % of windows at 60, 5 low-fps markers (1074 draws scene at 777-792 s, 17-28 fps).
- The assist report stopped at 600 s: 60-entry cap, not a stall. Now every 10 s for 10 min, then every 60 s.
- Analog movement (EchoPatch's other half): Forward 2 / Strafe 5 are read through the same 0x1030A7C0. The flag routine
  0x103380D0 sets direction flags from IsCommandOn(0/1/...) OR analog > 0; the movement vector routine 0x10335240
  (called 0x1033C0AA) multiplies the forward/right vectors by |value|. native_pad.cpp now answers 2/5 from the left stick
  (per-axis dead zone 0.24, radial rescale). W/A/S/D from the stick stay (press 52 %, release 31 %, above the dead
  zone). FEAR1_ANALOG_MOVE=0 disables.

## Crouch moved to L3 (NRO 64e81367; user request)
- Crouch toggle now on the left stick click (L3) instead of R3; R3 is unused in gameplay. L3+R3 held 1 s still flips the layout.

## LOOK SPEED rescaled (NRO da8e0ba0; user request)
- LOOK SPEED 100% now = the former 150% (lookScale 0.01125 per %, was 0.0075). env FEAR1_LOOK_SPEED=100 keeps meaning the default.

## Overlay AIM ASSIST check (NRO d784cfc6; user: "does the aim assist in the overlay actually work?")
- Strength was live (run 37 log: 0.95/0.40/0.15 changed in game) but LOW's tracking=false was ignored by core v6 (only the FEAR 2-era engine_gamepad.cpp read it), so LOW still snapped/tracked/slowed, just weaker. Now LOW = shot bend only (target still chosen, no camera output); shot-bend window scales 2.6/3.6/5 deg (was 5 for all).

## Overlay AIM ASSIST: OFF added (NRO 0d25c8be; user request)
- Row cycles OFF, LOW, STANDARD, HIGH. OFF is FEAR1_AIM_ASSIST_LEVEL=3 (levels 0-2 unchanged): strength 0 -> core releases, no camera help, no shot-bend feed, UseAutoTarget left alone.

## Advanced Computer Options tabs (NRO f5decb72; user: "multiple sections like Physics, Sound, Effects but I can't get to these")
- GPU dump screen.bmp: focus inside the Physics list (help text = Multiplayer Physics). Screen = CScreenPerformanceAdvanced
  (vtable 0x10481C04 rebased): tabs are text controls with commands 0x41+n -> OnCommand (slot 1, 0x103E2330) ->
  ShowGroup (slot 40, +0xA0, 0x103E2430) shows list n (this+0x1C0[n]), hides the others, sets +0x208 = n and selects
  the list. Base keys: CBaseScreen::HandleKeyDown 0x10308BB0 (slot 10): with a capture control (+0xE8, only set by
  mouse drags on scroll bars/lists) Left/Right/Up/Down/Enter go to it; else OnUp/OnDown -> selected control, which
  returns false at its first/last item (list wrap flag +0x649) -> Previous/NextSelection skipping hidden (+0x41/+0x42).
  Statically keyboard should reach the tabs, cause on hardware unproven (key log budget was spent on WASD by 157 s).
- Fix: menus L/R = Page Up/Down; shims/input/menu_nav.cpp overrides 0x10308BB0: on this screen Page Up/Down call
  ShowGroup(prev/next) (count = table 0x10353990 [+8 + 4*screen[+0x1E4]]). Also logs the first 300 menu keys
  (key, screen vtable, selection before/after, capture, handled); controller key log no longer counts W/A/S/D.

## Frame rate review of run 37 + CPU clock restore (NRO d213974c)
- Gameplay 58.0 fps avg; by draws: <300 59.2, 300-600 57.5, 600-900 46.1, 900+ 32.5 (heaviest 17-28 fps, game
  thread 46-57 ms/frame: CPU bound, present-ms 0.04).
- The CPU boost was lost at 234-244 s: a 3.7 s app-wide pause (t264/t268 10 ms waits returned after 3.7 s, no applet
  hook, no matching audio gap so no "suspend:" line) and the system restored 1100.8 MHz; 915 of 1026 windows ran at
  stock. 600+ draw windows: 58.9 fps at 1689.6 MHz vs 52.7 at 1100.8. FEAR 2 hit the same on 2026-12-21.
- Fix (switch_platform.cpp sample_cpu_clock): an exact launch -> stock drop in focus reissues the launch request once
  per drop, without the audio-gap match. FEAR1_CLOCK_RESTORE=0 disables. Expect a "cpu-rate: ... reset to" line.

## Run 38 (NRO d213974c, logs-run38): menu key log names the real screens (fix NRO 9eb783ee)
- Advanced Computer Options = CScreenPerformanceCPU (vt 0x10481CB4), Advanced Graphics = CScreenPerformanceGPU
  (0x10481EB4); the hook only matched the base class 0x10481C04, so L/R (keys 21/22) passed through unhandled.
  Focus sat on control 3 (the option list) and Up/Down were handled inside it with the selection unchanged: the
  list never returns false, so keyboard focus cannot reach the tabs. Both subclasses share OnCommand/ShowGroup;
  menu_nav.cpp now matches all three vtables.
- Clock held 1689.6 MHz all session (239/239 windows, no pause). Gameplay 58.1 fps, 78 % of windows at 60.

## Sound on by default (NRO 886137c8, release prep)
- SndDrv.dll was only loaded with FEAR1_SOUND=1 in env.txt (staged env.txt had it; a fresh release install has no
  env.txt, so it would have been silent). Now on unless FEAR1_SOUND=0 (shims/kernel32/process.cpp).

## Published: github.com/Hostility554/FEAR-Recomp (PRIVATE), release v0.1.0 (NRO 886137c8, pre-release)
- Clean source copy in PcGamePorter/publish/FEAR-Recomp (made by copying source dirs only: no build/, generated*,
  assets/ box art, logs, game files); docs/STATUS.md = this file, new FEAR 1 README.md (FEAR2-Recomp format, hardware
  screenshots in docs/images from GPU dumps) and HANDOVER.md; DXVK as submodule at b1a1c99 (same files as the old
  local copy); core.autocrlf false so patches stay byte-exact. Commit identity: GitHub noreply address, repo-local.
- Release zips in build/release/v0.1.0: FEAR1-installer (NRO, INSTALL.txt, prepare_game.bat/.py, pe_rebase.py,
  arch00.py) and FEAR1-switch2 (switch/fear1/FEAR1.nro). prepare_game.py dry run: all 7 modules hash ok.
- Repo privacy checked right before each push/upload (isPrivate=true and anonymous API 404).

## Run 39 (NRO 9eb783ee, logs-run39): "very dark, like the light is off" = soft shadows (fix NRO 20d6be09)
- GPU dump f12200: light passes blend DESTALPHA/ONE (7/2) instead of SRCALPHA/ONE (5/2, every lit dump before):
  F.E.A.R.'s soft shadows (console var Light_ShadowBlur, value at FEAR.exe 0x56D5A4, read at 0x4F9137 / 0x516900 /
  0x5169D2). Chain: shadow volumes into stencil (2-sided, ops KEEP/INCR/KEEP) -> ShadowBlur_CopyStencil (two
  full-screen DPUP triangles into rt#1 alpha only: ps "def c0 1" where stencil == 0, "def c0 0" where != 0) ->
  ShadowBlur_BlurBuffer (rt#1 as tDepthMap -> rt#2 alpha) -> lights x dest alpha. Readbacks: rt#1 alpha 0 on ~100 %,
  rt#2 alpha 0 on 99 % -> every light x 0. Root cause of the empty mask not found (stencil non-zero almost everywhere
  in the soft path; the same volumes work in the hard path). EchoPatch's "Nvidia rendering fix" (shadow inversion,
  world geometry base vertex moved into the stream offset) may be related.
- The setting was probably changed in run 38 (13 confirm presses on Advanced Computer Options cycle option values).
- Fix: bridge.cpp apply_soft_shadows() writes Light_ShadowBlur = 0 at every present (the engine re-creates its
  buffers on a change). FEAR1_SOFT_SHADOWS=1 keeps the game's choice. Log line "shadows: soft shadows ... turned off".

## Run 40 (NRO 20d6be09, logs-run40): still dark; user maxed Graphics + Performance (fix NRO 1ec6b4db)
- The once-per-present write of Light_ShadowBlur lost: the game sets it back every frame (four "turned off" log lines
  within 0.2 s at boot) and the dumps still show ShadowBlur_CopyStencil + DESTALPHA light passes (185 of 466 draws
  in the cutscene dump, mixed with stencil-tested 5/2 passes in gameplay).
- Fix: tools/scripts/patch_global_reads.py generated 56D5A4=fear1_soft_shadows routes the renderer's four reads
  (0x4F9137 / 0x4F915B / 0x516900 / 0x5169D2) through bridge.cpp fear1_soft_shadows(), which answers 0 unless
  FEAR1_SOFT_SHADOWS=1. Re-run after every re-lift (README build step added). L/R tab switching confirmed working
  (menu: advanced options ... tab 0 -> 2 of 3). Gameplay 57.8 fps at maxed settings.

## Run 41 (NRO 1ec6b4db, logs-run41): user "the game looks good"
- Soft shadows requested by the game and held off by the read hook (log at 3.7 s); clock 1689.6 MHz all session
  (230/230); gameplay 58.1 fps, 82 % of windows at 60; no FATAL/CRASH; snddrv loaded. Published as release v0.1.0.
