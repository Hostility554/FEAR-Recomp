"""Copy the FEAR1-Recomp source tree into a clean publish folder (no build output, generated code, game files,
box art, logs or caches). Usage: make_publish.py <FEAR1-Recomp> <publish dir>"""
import os
import shutil
import sys

src, dst = sys.argv[1], sys.argv[2]
TOP = ["CMakeLists.txt", "CMakePresets.json", ".gitignore", "cmake", "platform", "runtime", "shims", "tests",
       "third_party", "tools"]
SKIP_DIRS = {"__pycache__", ".cache", "build", "generated", "generated-modules", "assets", "dxvk_build"}
SKIP_EXT = (".pyc", ".log", ".nro", ".elf", ".dll", ".exe", ".bmp", ".raw", ".sav", ".arch00", ".bik")


def ignore(path, names):
    out = set()
    rel = os.path.relpath(path, src).replace("\\", "/")
    for n in names:
        p = os.path.join(path, n)
        if os.path.isdir(p) and n in SKIP_DIRS:
            out.add(n)
        elif rel == "third_party" and n == "dxvk":  # submodule (doitsujin/dxvk at b1a1c99), added by git
            out.add(n)
        elif os.path.isfile(p) and n.lower().endswith(SKIP_EXT):
            out.add(n)
    return out


os.makedirs(dst, exist_ok=True)
for item in TOP:
    s, d = os.path.join(src, item), os.path.join(dst, item)
    if os.path.isdir(s):
        if os.path.exists(d):
            shutil.rmtree(d)
        shutil.copytree(s, d, ignore=ignore)
    else:
        shutil.copy2(s, d)
os.makedirs(os.path.join(dst, "docs", "images"), exist_ok=True)
shutil.copy2(os.path.join(src, "docs", "FEAR1_STATUS.md"), os.path.join(dst, "docs", "STATUS.md"))
total = sum(os.path.getsize(os.path.join(r, f)) for r, _, fs in os.walk(dst) if ".git" not in r for f in fs)
print(f"published tree: {total / 1e6:.1f} MB")
