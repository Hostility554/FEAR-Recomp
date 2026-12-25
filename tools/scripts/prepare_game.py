#!/usr/bin/env python3
"""Prepare your own copy of F.E.A.R. (PC, GOG Platinum Collection v1.08) for the Switch 2 port.

Writes the SD card layout the NRO expects:

    <output>/switch/fear1/FEAR/                              game data (base game only)
    <output>/switch/fear1/FEAR/FEAR.exe                      the GOG FEAR.exe (no DRM)
    <output>/switch/fear1/FEAR/GameDatabase.dll
    <output>/switch/fear1/FEAR/ltmemory.rebased.dll
    <output>/switch/fear1/FEAR/stringeditruntime.rebased.dll
    <output>/switch/fear1/FEAR/Game/gameclient.rebased.dll   from FEARE_8.Arch00 (v1.08), rebased
    <output>/switch/fear1/FEAR/Game/gameserver.rebased.dll
    <output>/switch/fear1/FEAR/Game/clientfx.rebased.dll
    <output>/switch/fear1/FEAR/Game/snddrv.rebased.dll
    <output>/switch/fear1/FEAR1.nro                          only with --nro

F.E.A.R. keeps GameClient.dll, GameServer.dll and ClientFX.fxd inside its .Arch00 archives (the last patch archive
wins); this script extracts the v1.08 copies. The recompiled game only runs against the exact files it was built
from, so every written module is checked against its known SHA-256.

SndDrv.dll stays in the folder as well: the engine only loads a sound driver after FindFirstFile("SndDrv.dll")
finds it there (LoadLibrary then maps it to the recompiled Game/snddrv.rebased.dll).

Skipped (not needed on the console): the expansions (FEARXP, FEARXP2), the bonus movies folder, the GOG
EchoPatch/dxwrapper wrappers, the multiplayer exe/server, installers and redistributables.

Usage:
    python prepare_game.py "<F.E.A.R. Platinum Collection folder>" "<SD card root or output folder>"
    python prepare_game.py "<game>" "<out>" --no-copy        # data already copied; only write the prepared files
    python prepare_game.py "<game>" "<out>" --nro FEAR1.nro
"""
from __future__ import annotations

import argparse
import contextlib
import hashlib
import io
import os
import shutil
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from pe_rebase import rebase  # noqa: E402
from arch00 import read_archive  # noqa: E402

FEAR_EXE = "c1678aa4df37e87c097f45d8eb68a7c379d99ad12d8da2771cf6235d9493d0b2"
GAME_ARCHIVE = "FEARE_8.Arch00"  # v1.08 game code

# (source: file in the game folder or "arch:<name in GAME_ARCHIVE>", output path, new base or None, SHA-256 of output)
MODULES = [
    ("GameDatabase.dll", "GameDatabase.dll", None, "d1e9fa7df74fd4d1bcbb52ce7fe7e757e41d5732dafcbbf4adb58426df10e7f6"),
    ("LTMemory.dll", "ltmemory.rebased.dll", 0x10100000, "80753447e69595b6518249889e2a40587e7a7a9aa258e33149a4943e288fb305"),
    ("StringEditRuntime.dll", "stringeditruntime.rebased.dll", 0x10200000,
     "b365803d42f72e8faca77ac33bf357a28c0643f441cc52ee4b7be2758e1a4ba4"),
    ("arch:GameClient.dll", "Game/gameclient.rebased.dll", 0x10300000,
     "e26021209890cfc8ef1cea5b759da778a6d85831bf236bd928d5de9186584961"),
    ("arch:GameServer.dll", "Game/gameserver.rebased.dll", 0x10600000,
     "9fdaad35e41dfcf79de200423c2a1802555f9d308e6247c92bc17a06fd166f57"),
    ("arch:ClientFx.fxd", "Game/clientfx.rebased.dll", 0x10A00000,
     "b08452747e94ae3604945f326b63891ade1a0dd507377fb95c859bca5cf234aa"),
    ("SndDrv.dll", "Game/snddrv.rebased.dll", 0x10B00000, "06755c45c0eb6fd3054680f20ec57e0410471952b46b3ef5a220939ae2202125"),
]

SKIP_DIRS = {"fearxp", "fearxp2", "movies", "_commonredist", "__support", "support"}
SKIP_FILES = {
    "fear.exe", "gamedatabase.dll", "ltmemory.dll", "stringeditruntime.dll",
    "binkw32.dll", "d3d9.dll", "dinput8.dll", "dinput8.dll.org", "dxwrapper.dll", "dxwrapper.ini", "echopatch.ini",
    "eax.dll", "config.exe", "fearmp.exe", "fearserver.exe", "engineserver.dll", "mfc71.dll", "mfc71u.dll",
    "msvcp71.dll", "msvcr71.dll", "monolith.propertygrid.dll", "unins000.dat", "unins000.exe", "unins000.ini",
    "unins000.msg", "webcache.zip", "eula.rtf", "eula.txt", "readme.txt", "serverreadme.txt",
    "fear_directors_manual.pdf",
}
SKIP_SUFFIXES = (".ico", ".lnk", ".hashdb", ".info")


class SetupError(Exception):
    pass


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def find_ci(root: Path, relative: str) -> Path | None:
    current = root
    for part in relative.split("/"):
        if not current.is_dir():
            return None
        match = next((p for p in current.iterdir() if p.name.lower() == part.lower()), None)
        if match is None:
            return None
        current = match
    return current if current.is_file() else None


def find_game(folder: Path) -> Path:
    """Accept the Platinum Collection folder or its parent (the folder holding 'F.E.A.R. Platinum Collection')."""
    if find_ci(folder, "FEAR.exe"):
        return folder
    for child in folder.iterdir() if folder.is_dir() else []:
        if child.is_dir() and find_ci(child, "FEAR.exe"):
            return child
    raise SetupError(f"{folder} does not contain FEAR.exe")


def write_atomic(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_bytes(data)
    os.replace(tmp, path)


def copy_game_data(game: Path, dest: Path) -> None:
    files = []
    for dirpath, dirnames, filenames in os.walk(game):
        rel_dir = Path(dirpath).relative_to(game)
        if rel_dir == Path("."):
            dirnames[:] = [d for d in dirnames if d.lower() not in SKIP_DIRS]
            filenames = [f for f in filenames if f.lower() not in SKIP_FILES and not f.lower().endswith(SKIP_SUFFIXES)
                         and not f.lower().startswith("goggame")]
        files.extend(rel_dir / f for f in filenames)
    total = sum((game / f).stat().st_size for f in files)
    done = 0
    print(f"Copying game data: {len(files)} files, {total / 2**30:.1f} GiB")
    for i, rel in enumerate(sorted(files), 1):
        src, dst = game / rel, dest / rel
        size = src.stat().st_size
        if dst.is_file() and dst.stat().st_size == size:
            done += size
            continue
        dst.parent.mkdir(parents=True, exist_ok=True)
        tmp = dst.with_name(dst.name + ".tmp")
        with src.open("rb") as fi, tmp.open("wb") as fo:
            while True:
                chunk = fi.read(8 << 20)
                if not chunk:
                    break
                fo.write(chunk)
                done += len(chunk)
                print(f"\r  {done / 2**30:6.1f} / {total / 2**30:.1f} GiB  ({i}/{len(files)}) {rel.as_posix()[:50]:<50}",
                      end="", flush=True)
        os.replace(tmp, dst)
    print(f"\r  {total / 2**30:6.1f} / {total / 2**30:.1f} GiB  done{' ' * 60}")


def read_from_archive(game: Path, name: str) -> bytes:
    path = find_ci(game, GAME_ARCHIVE)
    if path is None:
        raise SetupError(f"{GAME_ARCHIVE} (the v1.08 patch archive) is missing from the game folder")
    f, entries = read_archive(str(path))
    with f:
        for full, off, stored, size, comp in entries:
            if full.lower() == name.lower():
                f.seek(off)
                data = f.read(stored)
                return zlib.decompress(data) if comp else data
    raise SetupError(f"{name} not found in {GAME_ARCHIVE}")


def write_modules(game: Path, dest: Path) -> None:
    print("Writing recompiled modules:")
    for src_rel, out_rel, base, expected in MODULES:
        if src_rel.startswith("arch:"):
            data = read_from_archive(game, src_rel[5:])
        else:
            src = find_ci(game, src_rel)
            if src is None:
                raise SetupError(f"{src_rel} is missing from the game folder")
            data = src.read_bytes()
        if base is not None:
            with contextlib.redirect_stdout(io.StringIO()):
                data = rebase(data, base)
        digest = sha256_bytes(data)
        if digest != expected:
            raise SetupError(f"{out_rel} does not match the recompiled build (got {digest[:16]}..., want {expected[:16]}...).\n"
                             f"  {src_rel} is not from the GOG v1.08 release, or the file is damaged.")
        write_atomic(dest / out_rel, data)
        print(f"  {out_rel:<34} ok")


def main() -> int:
    parser = argparse.ArgumentParser(description="Prepare your F.E.A.R. (GOG v1.08) game folder for the Switch 2 port.")
    parser.add_argument("game", type=Path, help="F.E.A.R. game folder (the one containing FEAR.exe)")
    parser.add_argument("output", type=Path, help="SD card root, or a folder to copy to the SD card later")
    parser.add_argument("--nro", type=Path, help="Also copy this FEAR1.nro into switch/fear1/")
    parser.add_argument("--no-copy", action="store_true", help="Only write the prepared files (game data already copied)")
    args = parser.parse_args()

    root = args.output.resolve() / "switch" / "fear1"
    dest = root / "FEAR"
    try:
        game = find_game(args.game.resolve())
        if dest == game or game in dest.parents:
            raise SetupError("The output folder must be outside the game folder")
        exe = find_ci(game, "FEAR.exe")
        if sha256_file(exe) != FEAR_EXE:
            raise SetupError("FEAR.exe is not the GOG v1.08 executable this port was recompiled from")
        print(f"Game folder: {game}")
        print(f"Output:      {dest}")
        if not args.no_copy:
            copy_game_data(game, dest)
        dest.mkdir(parents=True, exist_ok=True)
        write_atomic(dest / "FEAR.exe", exe.read_bytes())
        print("  FEAR.exe                           ok")
        write_modules(game, dest)
        if args.nro:
            shutil.copyfile(args.nro, root / "FEAR1.nro")
            print("Copied FEAR1.nro")
    except SetupError as e:
        print(f"\nERROR: {e}", file=sys.stderr)
        return 1
    print(f"\nDone. Put the 'switch' folder from {args.output.resolve()} on the root of your SD card, "
          "then launch FEAR1.nro from the homebrew loader.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
