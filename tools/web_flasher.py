#!/usr/bin/env python3
"""Package the T2 link firmware for the browser flasher (web-flasher/), and put the
website version of the boat display next to it (web-flasher/app/).

Builds the firmware (unless --no-build), copies its four flash parts into
web-flasher/firmware/ and writes web-flasher/manifest.json for ESP Web Tools:

    bootloader.bin          @ 0x0000
    partitions.bin          @ 0x8000
    ota_data_initial.bin    @ 0xF000   (boot from ota_0)
    firmware.bin            @ 0x20000  (ota_0)

The parts are flashed separately on purpose: the merged image also covers the NVS
partition (0x9000) and would wipe the T2 link's stored configuration (controllers, bit
rates, sleep) on every re-install. The page offers "Erase device" for a first flash.

Usage (from the repository root):
    python3 tools/web_flasher.py              # build + package
    python3 tools/web_flasher.py --no-build   # package the last build

Then publish web-flasher/ (GitHub Pages: .github/workflows/pages.yml) or test it locally:
    cd web-flasher && python3 -m http.server 8000   ->  http://localhost:8000
(Web Serial and Web Bluetooth need https:// or localhost.)
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FW = ROOT / "Gen4_Batrium_T2LINK"
ENV = "t2can"
WEB = ROOT / "web-flasher"
BUILD = FW / ".pio" / "build" / ENV
PARTS = [
    ("bootloader.bin", 0x0000),
    ("partitions.bin", 0x8000),
    ("ota_data_initial.bin", 0xF000),
    ("firmware.bin", 0x20000),
]


def find_pio():
    for c in (os.environ.get("PIO"), shutil.which("pio"), Path.home() / ".platformio" / "penv" / "bin" / "pio"):
        if c and Path(c).exists():
            return str(c)
    sys.exit("PlatformIO (pio) not found - install it, or build in VS Code and run with --no-build.")


def release_version():
    """v<VERSION> when the release tag v<VERSION> exists and the firmware and app sources
    are unchanged since it (only tools or docs changed: the same firmware as the release);
    else the VERSION file plus "development build"."""
    ver = "v" + (ROOT / "VERSION").read_text().strip()
    sources = ["VERSION", "Gen4_Batrium_T2LINK", "shared", "Gen4_Android_App"]
    try:
        same = subprocess.run(["git", "diff", "--quiet", ver, "--"] + sources, cwd=ROOT).returncode == 0
        clean = subprocess.run(["git", "diff", "--quiet", "HEAD", "--"] + sources, cwd=ROOT).returncode == 0
    except OSError:
        same = clean = False
    return ver if same and clean else ver + " (development build)"


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--no-build", action="store_true", help="package the last build instead of building")
    args = p.parse_args()

    if not args.no_build:
        subprocess.run([find_pio(), "run", "-e", ENV], cwd=FW, check=True)
    missing = [str(BUILD / f) for f, _ in PARTS if not (BUILD / f).exists()]
    if missing:
        sys.exit("Missing build output:\n  " + "\n  ".join(missing))

    out = WEB / "firmware"
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    total = 0
    for f, _ in PARTS:
        shutil.copyfile(BUILD / f, out / f)
        total += (BUILD / f).stat().st_size
    version = (ROOT / "VERSION").read_text().strip()
    manifest = {
        "name": "T2 link (LilyGO T-2Can FD) for Gen4 thrusters and Batrium",
        "version": version,
        "release": release_version(),          # shown on the page (ESP Web Tools ignores it)
        "new_install_prompt_erase": True,      # first flash: offer a full erase
        "new_install_improv_wait_time": 0,     # no Wi-Fi provisioning on this device
        "builds": [{
            "chipFamily": "ESP32-S3",
            "parts": [{"path": f"firmware/{f}", "offset": o} for f, o in PARTS],
        }],
    }
    (WEB / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"firmware {version} ({total / 1024:.0f} KB) -> web-flasher/manifest.json")

    # the boat display, website version (Web Bluetooth, view only)
    subprocess.run([sys.executable, "-I", str(ROOT / "tools" / "build_web.py"), "--site", str(WEB / "app")], check=True)


if __name__ == "__main__":
    main()
