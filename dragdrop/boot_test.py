"""Quick headless check of a drag-and-drop port.

usage: python dragdrop/boot_test.py ROM [--skip-build]

Builds the ROM with genesis_dragdrop.py (unless --skip-build), then runs the
port with SDL's dummy video/audio drivers (no window) through a short scripted
boot: screenshots at fixed frames while pressing Start, C and Right. Prints the
runner's coverage counts (functions recompiled, interpreter-floor entries,
misses) and writes a 2x2 screenshot strip to .local/boot_<name>.png.
A generic script cannot play a game; it only shows that the port boots.
"""
import os, re, subprocess, sys, time
from pathlib import Path
REPO = Path(__file__).resolve().parent.parent
rom = Path(sys.argv[1])
slug = re.sub(r"[^A-Za-z0-9]+", "-", rom.stem).strip("-")[:40]
port = REPO / ".local" / "ports" / slug
if "--skip-build" not in sys.argv:
    t = time.time()
    r = subprocess.run([sys.executable, str(REPO / "dragdrop" / "genesis_dragdrop.py"), "recompile", str(rom)],
                       capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(f"build exit {r.returncode} in {time.time() - t:.0f}s")
    if r.returncode:
        print(r.stdout[-1500:], r.stderr[-1500:]); sys.exit(1)
rel = port / "b" / "Release"
test = rel / "test"; test.mkdir(exist_ok=True)
for f in test.glob("*.png"): f.unlink()
(test / "boot.input").write_text("""WAIT 300
SCREENSHOT test/a.png
PRESS START 6
WAIT 240
SCREENSHOT test/b.png
PRESS START 6
WAIT 240
SCREENSHOT test/c.png
PRESS START 6
WAIT 120
PRESS C 6
HOLD RIGHT
WAIT 420
SCREENSHOT test/d.png
EXIT 0
""")
for f in ("dispatch_misses.toml", "floor_coverage.toml", "floor_unsafe.toml", "interior_label_misses.toml"):
    (rel / f).unlink(missing_ok=True)
# The scripted run must see only its script's input: a connected gamepad
# (stick drift, or someone playing another game) would otherwise steer it.
env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software", SDL_AUDIODRIVER="dummy",
           SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS="0")
t = time.time()
r = subprocess.run([str(rel / "GenesisPort.exe"), "rom.bin", "--no-launcher", "--turbo", "--input-script", "test/boot.input"],
                   cwd=rel, env=env, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=600)
print(f"run exit {r.returncode} in {time.time() - t:.0f}s")
if r.returncode:
    print((r.stdout + r.stderr)[-2000:])
counts = {}
for f in ("dispatch_misses.toml", "floor_coverage.toml", "floor_unsafe.toml", "interior_label_misses.toml"):
    p = rel / f
    counts[f.split(".")[0]] = sum(1 for l in p.read_text().splitlines() if l.strip().startswith("0x")) if p.exists() else None
decls = (port / "b" / "generated" / "game" / "game_decls.h")
counts["functions"] = sum(1 for l in decls.read_text().splitlines() if l.startswith("void func_")) if decls.exists() else None
print(counts)
try:
    from PIL import Image
    shots = [Image.open(test / f"{n}.png").convert("RGB") for n in "abcd" if (test / f"{n}.png").exists()]
    if shots:
        w, h = shots[0].size
        s = Image.new("RGB", (w * 2, h * 2))
        for k, i in enumerate(shots): s.paste(i.resize((w, h)), ((k % 2) * w, (k // 2) * h))
        s.save(REPO / ".local" / f"boot_{slug}.png")
        print("strip", REPO / ".local" / f"boot_{slug}.png", len(shots), "shots")
except Exception as e:
    print("strip failed", e)
