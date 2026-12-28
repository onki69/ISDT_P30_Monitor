#!/usr/bin/env python3
"""Baut aus einem PlatformIO-Build ein einziges Flash-Image ab Offset 0 (fuer den Web-Flasher).

Zusammengefuegt werden Bootloader, Partitionstabelle, boot_app0 und Firmware.
Vorher bauen: pio run -e esp32 -e esp32c3

Aufruf: python tools/merge_bins.py [Ausgabeordner] [Umgebung ...]
"""
import os
import subprocess
import sys
from pathlib import Path

# Umgebung -> (Chip fuer esptool, Offset des Bootloaders)
ENVS = {
    "esp32": ("esp32", "0x1000"),
    "esp32c3": ("esp32c3", "0x0"),
}

ROOT = Path(__file__).resolve().parent.parent
CORE = Path(os.environ.get("PLATFORMIO_CORE_DIR", Path.home() / ".platformio"))
ESPTOOL = CORE / "packages" / "tool-esptoolpy" / "esptool.py"
BOOT_APP0 = CORE / "packages" / "framework-arduinoespressif32" / "tools" / "partitions" / "boot_app0.bin"


def main() -> int:
    out_dir = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "webflasher" / "firmware"
    envs = sys.argv[2:] or list(ENVS)
    out_dir.mkdir(parents=True, exist_ok=True)
    esptool = [sys.executable, str(ESPTOOL)] if ESPTOOL.exists() else [sys.executable, "-m", "esptool"]

    for env in envs:
        chip, bootloader_offset = ENVS[env]
        build = ROOT / ".pio" / "build" / env
        out = out_dir / f"isdt-p30-monitor-{env}.bin"
        subprocess.run(
            esptool + [
                "--chip", chip, "merge_bin", "-o", str(out),
                "--flash_mode", "keep", "--flash_freq", "keep", "--flash_size", "keep",
                bootloader_offset, str(build / "bootloader.bin"),
                "0x8000", str(build / "partitions.bin"),
                "0xe000", str(BOOT_APP0),
                "0x10000", str(build / "firmware.bin"),
            ],
            check=True,
        )
        print(f"{out} ({out.stat().st_size} Byte)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
