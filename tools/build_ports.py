"""Build a port for every Genesis / Mega Drive cartridge in a folder (BUILD_PORTS.bat runs this).

Every .bin/.md/.gen/.smd file in the folder goes through `dragdrop/genesis_dragdrop.py recompile <rom>` as its own process,
with its output in .local/build_ports/<port>.log, so several ports build at once. Each port builds in its own folder
(.local/ports/<slug>/, its own copy of the recompiler included), so they do not touch each other.

How many at once is chosen from the machine: about one port per 8 logical CPUs and per 6 GB of RAM. The CPUs are shared
out between them through GENESIS_BUILD_JOBS. A further port starts only while at least 6 GB of memory is free and the CPU
is under 85%, and not sooner than 20 s after the last one, so the compile bursts do not land together.

genesis_dragdrop.py REPLACES a port folder it is given again (its b/Release, with settings, saves and states, goes too),
so ports already built (Play.bat and b/Release/GenesisPort.exe present) are always skipped unless --force; a re-run after
a stop picks up where it left off.
"""
from __future__ import annotations

import argparse
import ctypes
import os
import re
import subprocess
import sys
import time
from ctypes import wintypes
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'recompiler'))
DEFAULT_ROMS = r'E:\games\recomp\_ROMS\SEGA'
LOGS = ROOT / '.local' / 'build_ports'
FRONT_END = ROOT / 'dragdrop' / 'genesis_dragdrop.py'
GB = 1024 ** 3
MIN_FREE_GB = 6.0
MAX_CPU = 85.0
STAGGER = 20.0


# ---- system metrics (Windows, no third-party modules) -----------------------------------------------------------------

class _MemoryStatus(ctypes.Structure):
    _fields_ = [('dwLength', wintypes.DWORD), ('dwMemoryLoad', wintypes.DWORD), ('ullTotalPhys', ctypes.c_ulonglong),
                ('ullAvailPhys', ctypes.c_ulonglong), ('ullTotalPageFile', ctypes.c_ulonglong),
                ('ullAvailPageFile', ctypes.c_ulonglong), ('ullTotalVirtual', ctypes.c_ulonglong),
                ('ullAvailVirtual', ctypes.c_ulonglong), ('ullAvailExtendedVirtual', ctypes.c_ulonglong)]


def memory() -> tuple[float, float]:
    """(total, available) physical memory in GB."""
    status = _MemoryStatus()
    status.dwLength = ctypes.sizeof(status)
    ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status))
    return status.ullTotalPhys / GB, status.ullAvailPhys / GB


def _times() -> tuple[int, int]:
    idle, kernel, user = wintypes.FILETIME(), wintypes.FILETIME(), wintypes.FILETIME()
    ctypes.windll.kernel32.GetSystemTimes(ctypes.byref(idle), ctypes.byref(kernel), ctypes.byref(user))
    value = lambda t: (t.dwHighDateTime << 32) | t.dwLowDateTime
    return value(idle), value(kernel) + value(user)   # kernel time includes idle time


def cpu_percent(seconds: float = 2.0) -> float:
    idle0, total0 = _times()
    time.sleep(seconds)
    idle1, total1 = _times()
    total = total1 - total0
    return 0.0 if total <= 0 else 100.0 * (1.0 - (idle1 - idle0) / total)


# ---- the list and the ports -------------------------------------------------------------------------------------------

EXTS = ('.bin', '.md', '.gen', '.smd')   # as genesis_dragdrop.EXTS


def slugify(name: str) -> str:
    """The port folder's name, as genesis_dragdrop.slugify makes it."""
    return re.sub(r'[^A-Za-z0-9]+', '-', name).strip('-')[:40] or 'game'


def supported(rom_dir: Path) -> tuple[list[tuple[str, str]], list[tuple[str, str]]]:
    """([(ROM file name, port folder)], [(ROM file name, why not)]). Two ROMs that would share a port folder: the first only."""
    good, bad, seen = [], [], {}
    for rom in sorted(rom_dir.iterdir(), key=lambda p: p.name.lower()):
        if not rom.is_file():
            continue
        if rom.suffix.lower() not in EXTS:
            if rom.suffix.lower() not in ('.txt', '.md5', '.sha1', '.ini'):
                bad.append((rom.name, 'not a cartridge file'))
            continue
        slug = slugify(rom.stem)
        if slug in seen:
            bad.append((rom.name, f'same port folder ({slug}) as {seen[slug]}'))
            continue
        seen[slug] = rom.name
        good.append((rom.name, slug))
    return good, bad


def port_folder(slug: str) -> Path:
    return ROOT / '.local' / 'ports' / slug


def built(slug: str) -> bool:
    port = port_folder(slug)
    return (port / 'Play.bat').is_file() and (port / 'b' / 'Release' / 'GenesisPort.exe').is_file()


# ---- the run ----------------------------------------------------------------------------------------------------------

def stop(process: subprocess.Popen) -> None:
    if process.poll() is None:
        subprocess.run(['taskkill', '/T', '/F', '/PID', str(process.pid)], capture_output=True)


def clock(seconds: float) -> str:
    return f'{int(seconds // 3600)}:{int(seconds % 3600 // 60):02d}:{int(seconds % 60):02d}'


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    parser.add_argument('--roms', type=Path, default=Path(DEFAULT_ROMS), help='the folder of cartridge ROMs')
    parser.add_argument('--workers', type=int, help='ports at once (default: from the CPU count and RAM)')
    parser.add_argument('--jobs', type=int, help='compile jobs per port (default: logical CPUs / workers)')
    parser.add_argument('--min-free', type=float, default=MIN_FREE_GB,
                        help=f'GB of free memory before a further port starts (default {MIN_FREE_GB:.0f})')
    parser.add_argument('--force', action='store_true', help='rebuild ports that are already built (this REPLACES them: their settings, saves and states are lost)')
    parser.add_argument('--dry-run', action='store_true', help='show the plan and stop')
    parser.add_argument('extra', nargs=argparse.REMAINDER, help='after --: options for every recompile (e.g. -- --passes 4)')
    args = parser.parse_args()
    extra = args.extra[1:] if args.extra[:1] == ['--'] else args.extra

    rom_dir = args.roms
    if not rom_dir.is_dir():
        print(f'ERROR: folder not found: {rom_dir}')
        return 1
    good, bad = supported(rom_dir)
    if not good:
        print(f'ERROR: no cartridge ROM found in {rom_dir}')
        return 1

    logical = os.cpu_count() or 2
    total_gb, free_gb = memory()
    workers = args.workers or max(1, min(logical // 8, int(total_gb // MIN_FREE_GB), 8))
    min_free = args.min_free
    jobs = args.jobs or max(2, logical // workers)

    queue, skipped, names = [], [], {}
    for file, slug in good:
        names[slug] = file
        if not args.force and built(slug):
            skipped.append(slug)
        else:
            queue.append(slug)
    missing = []

    print(f'Folder:   {rom_dir} ({len(good)} cartridge ROMs)')
    print(f'Machine:  {logical} logical CPUs, {total_gb:.1f} GB RAM ({free_gb:.1f} GB free now)')
    if free_gb < min_free:
        print(f'Note:     only {free_gb:.1f} GB is free, so ports will build one at a time until more is free '
              f'(other programs hold the rest; --min-free changes the limit)')
    print(f'Plan:     up to {workers} ports at once, {jobs} compile jobs each; a new port starts while '
          f'>= {min_free:g} GB is free and CPU < {MAX_CPU:.0f}%')
    print(f'To build: {len(queue)}' + (f'   already built (skipped): {", ".join(skipped)}' if skipped else ''))
    if bad:
        print('Left out: ' + ', '.join(f'{file} ({why})' for file, why in bad))
    print(f'Logs:     {LOGS}')
    if args.dry_run or not queue:
        print('Order:    ' + ', '.join(queue) if queue else 'Nothing to build.')
        return 0

    LOGS.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, GENESIS_BUILD_JOBS=str(jobs), PYTHONUNBUFFERED='1')
    running: dict[str, tuple[subprocess.Popen, float, object]] = {}
    results: list[tuple[str, str, float]] = []
    started_all = time.time()
    last_start = last_wait = 0.0
    try:
        while queue or running:
            for name, (process, began, log) in list(running.items()):
                if process.poll() is not None:
                    log.close()
                    outcome = 'ok' if process.returncode == 0 else f'FAILED ({process.returncode})'
                    results.append((name, outcome, time.time() - began))
                    del running[name]
                    print(f'[{clock(time.time() - started_all)}] {"done  " if process.returncode == 0 else "FAILED"} '
                          f'{name} in {clock(time.time() - began)}  ({len(results)}/{len(results) + len(running) + len(queue)})')
            if queue and len(running) < workers and time.time() - last_start >= STAGGER:
                _, free_gb = memory()
                load = cpu_percent()
                if not running or (free_gb >= min_free and load < MAX_CPU):
                    name = queue.pop(0)
                    log = open(LOGS / f'{name}.log', 'w', encoding='utf-8', errors='replace')
                    process = subprocess.Popen([sys.executable, '-u', str(FRONT_END), 'recompile', str(rom_dir / names[name]), *extra],
                                               cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT,
                                               creationflags=subprocess.BELOW_NORMAL_PRIORITY_CLASS)
                    running[name] = (process, time.time(), log)
                    last_start = time.time()
                    print(f'[{clock(time.time() - started_all)}] start  {name}  (running {len(running)}, '
                          f'{free_gb:.1f} GB free, CPU {load:.0f}%)')
                    continue
                if time.time() - last_wait >= 60:
                    last_wait = time.time()
                    why = (f'{free_gb:.1f} GB free, under {min_free:g} GB' if free_gb < min_free else f'CPU {load:.0f}%')
                    print(f'[{clock(time.time() - started_all)}] waiting ({why}) to start {queue[0]}; '
                          f'{len(running)} running: {", ".join(running)}')
            time.sleep(5)
    except KeyboardInterrupt:
        print('\nStopping: the running recompiles are ended; finished ports are kept.')
        for name, (process, began, log) in running.items():
            stop(process)
            log.close()
            results.append((name, 'stopped', time.time() - began))
        results += [(name, 'not started', 0.0) for name in queue]

    lines = [f'{name:<42} {outcome:<14} {clock(seconds)}' for name, outcome, seconds in results]
    lines += [f'{name:<42} skipped (already built)' for name in skipped] + [f'{name:<42} missing ROM' for name in missing]
    summary = '\n'.join(lines)
    (LOGS / 'summary.txt').write_text(summary + '\n', encoding='utf-8')
    print(f'\nFinished in {clock(time.time() - started_all)}\n{summary}')
    failed = [name for name, outcome, _ in results if outcome != 'ok']
    if failed:
        print(f'\n{len(failed)} not built: see {LOGS}\\<port>.log')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
