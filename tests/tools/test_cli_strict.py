#!/usr/bin/env python3
"""GenesisRecomp rejects an unknown option and an option missing its value (exit 1, the diagnostic names the option, nothing generated).

No game ROM is needed: the fixture is a 1 KiB header-only image. Pass a built GenesisRecomp with --recompiler.
"""
from __future__ import annotations

import argparse
import subprocess
import tempfile
from pathlib import Path


def main() -> int:
    repo = Path(str(__file__).replace("\\", "/")).resolve().parents[2]
    ap = argparse.ArgumentParser()
    ap.add_argument("--recompiler", type=Path,
                    default=repo / "recompiler" / "build" / "Release" / "GenesisRecomp.exe")
    exe = ap.parse_args().recompiler.resolve()
    if not exe.is_file():
        raise SystemExit(f"recompiler not found: {exe}")
    with tempfile.TemporaryDirectory(prefix="genesis_cli_test_") as td:
        root = Path(td)
        rom = bytearray(b"\x00" * 0x400)
        rom[4:8] = (0x200).to_bytes(4, "big")
        rom[0x100:0x104] = b"SEGA"
        rom[0x200:0x202] = bytes.fromhex("4e75")
        (root / "cli.bin").write_bytes(rom)
        cases = {
            "misspelt flag": (["--fail-on-unsuported"],
                              "unknown option '--fail-on-unsuported'"),
            "missing --output-dir value": (["--output-dir"],
                                           "missing value for option '--output-dir'"),
            "missing --game value": (["--game"],
                                     "missing value for option '--game'"),
            "missing --dump-functions value": (["--dump-functions"],
                                               "missing value for option '--dump-functions'"),
        }
        for name, (extra, message) in cases.items():
            proc = subprocess.run([str(exe), "cli.bin", *extra], cwd=root, text=True,
                                  errors="replace", stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            assert proc.returncode == 1, f"{name}: exit {proc.returncode}, want 1\n{proc.stdout}"
            assert message in proc.stdout, f"{name}: want {message!r}\n{proc.stdout}"
            assert not (root / "generated").exists(), f"{name}: generated output was written"
    print("test_cli_strict: ok")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
