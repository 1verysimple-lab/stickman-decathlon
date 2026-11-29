#!/usr/bin/env python3
"""
Copy a finished build into the website (docs/firmware/) for the web flasher.

    idf.py build && python tools/release.py

Writes:
  docs/firmware/bootloader.bin, partition-table.bin, ota_data_initial.bin, stickman-decathlon.bin
  docs/firmware/manifest.json        ESP Web Tools manifest: the parts at their own offsets,
                                     so the save area (NVS, 0x9000) is never touched
  docs/firmware/stickman-decathlon-full.bin   merged image for a clean install
                                     (flash at 0x2000; it DOES wipe saves)
  docs/firmware/version.json
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
OUT = os.path.join(ROOT, "docs", "firmware")

PARTS = [  # (source in build/, published name, offset)
    ("bootloader/bootloader.bin", "bootloader.bin", 0x2000),
    ("partition_table/partition-table.bin", "partition-table.bin", 0x8000),
    ("ota_data_initial.bin", "ota_data_initial.bin", 0x10000),
    ("mosaico.bin", "stickman-decathlon.bin", 0x20000),
]


def main():
    version = open(os.path.join(ROOT, "version.txt")).read().strip()
    args = json.load(open(os.path.join(BUILD, "flasher_args.json")))
    files = {int(k, 16): v for k, v in args["flash_files"].items()}
    for src, _, off in PARTS:
        if files.get(off) != src:
            sys.exit(f"build layout changed: expected {src} at {off:#x}, build has {files.get(off)}")
    os.makedirs(OUT, exist_ok=True)
    parts = []
    for src, name, off in PARTS:
        shutil.copyfile(os.path.join(BUILD, src), os.path.join(OUT, name))
        parts.append({"path": name, "offset": off})

    manifest = {
        "name": "Stickman Decathlon",
        "version": version,
        "home_assistant_domain": "",
        "new_install_prompt_erase": False,   # never offer to erase: keeps records, athletes and Wi-Fi
        "builds": [{"chipFamily": "ESP32-S31", "parts": parts}],
    }
    json.dump(manifest, open(os.path.join(OUT, "manifest.json"), "w"), indent=2)

    full = os.path.join(OUT, "stickman-decathlon-full.bin")
    cmd = [sys.executable, "-m", "esptool", "--chip", "esp32s31", "merge-bin", "-o", full,
           "--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "16MB"]
    for src, _, off in PARTS:
        cmd += [hex(off), os.path.join(BUILD, src)]
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)

    app = open(os.path.join(OUT, "stickman-decathlon.bin"), "rb").read()
    json.dump({"version": version, "app_bytes": len(app), "app_sha256": hashlib.sha256(app).hexdigest(),
               "full_offset": "0x2000"}, open(os.path.join(OUT, "version.json"), "w"), indent=2)
    print(f"release {version}: {len(app)} byte app -> docs/firmware/")


if __name__ == "__main__":
    main()
