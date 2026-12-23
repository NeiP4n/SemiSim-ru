#!/usr/bin/env python3
"""Build a test candidate from source and the already published translation.

Never use a game JAR. The checked-in setup.exe is the authorized translation
payload source, not a fallback executable. The candidate is compiled afresh.
"""
import argparse
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile

from check_installer import read_payload
from embed_payload import build

ROOT = Path(__file__).resolve().parents[1]
NAMES = {"ru-patch.jar", "README.html", "examples.html"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", default="x86_64-w64-mingw32-gcc")
    parser.add_argument("--platform", choices=("windows", "linux"), default="windows")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    source = ROOT / "setup.exe"
    if out == source.resolve():
        parser.error("output must not overwrite the published payload source")
    checker = ROOT / "tools/check_installer.py"
    subprocess.run([sys.executable, str(checker), "--installer", str(source)], check=True)
    payload = read_payload(source)
    if set(payload) != NAMES:
        raise ValueError(f"unexpected payload names: {set(payload)}")
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for name, data in payload.items():
            (tmp / name).write_bytes(data)
        candidate = tmp / "candidate.exe"
        flags = ["-mwindows", "-static"] if args.platform == "windows" else []
        libs = ["-ladvapi32", "-lshell32", "-lole32"] if args.platform == "windows" else []
        subprocess.run([args.compiler, "-O2", "-Wall", "-Wextra", "-Werror",
                        *flags, "-o", str(candidate), str(ROOT / "src/setup.c"),
                        *libs], check=True)
        if build(str(candidate), str(tmp / "ru-patch.jar"), str(tmp)) is None:
            raise RuntimeError("embedding failed")
        if read_payload(candidate) != payload:
            raise RuntimeError("embedded payload differs from published translation")
        subprocess.run([sys.executable, str(checker), "--installer", str(candidate)], check=True)
        out.parent.mkdir(parents=True, exist_ok=True)
        data = candidate.read_bytes()
        out.write_bytes(data)
        if args.platform == "linux":
            out.chmod(0o755)
        print(f"{out}: sha256={hashlib.sha256(data).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
