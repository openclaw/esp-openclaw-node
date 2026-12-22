#!/usr/bin/env python3
"""Stage verified CI firmware for the browser installer; never flash a device."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import tempfile
from typing import NamedTuple


REPOSITORY = "openclaw/esp-openclaw-node"


class Board(NamedTuple):
    name: str
    example: str
    target: str
    required_config: dict
    flash_size: str | None
    requirements: list


BOARDS = {
    "esp32-node": Board("ESP32-S3 development board", "esp32-node", "esp32s3",
                       {"CONFIG_EXAMPLE_BOARD_GENERIC": "y", "CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG": "y"}, None, [
        "Use the native USB Serial/JTAG port on an ESP32-S3 board with at least 2 MB flash.",
        "This generic image does not initialize a board-specific screen or peripherals.",
    ]),
    "esp-box-3-display": Board("ESP-BOX-3", "esp-box-3-display", "esp32s3", {}, None, [
        "Use an ESP-BOX-3 with its 16 MB flash and octal PSRAM.",
    ]),
    "m5stack-dial-node": Board("M5Stack Dial", "m5stack-dial-node", "esp32s3", {}, None, [
        "Use an M5Dial with its 8 MB flash; other M5Stack models need a different image.",
    ]),
    "m5stickc-node": Board("M5Stack M5StickC (original)", "esp32-node", "esp32",
                          {"CONFIG_EXAMPLE_BOARD_M5STICKC": "y", "CONFIG_ESP_CONSOLE_UART_DEFAULT": "y",
                           "CONFIG_ESP_CONSOLE_UART_BAUDRATE": "115200", "CONFIG_ESPTOOLPY_FLASHSIZE_4MB": "y"}, "4MB", [
        "Use the original ESP32-PICO-D4 M5StickC with 4 MB flash and an 80 x 160 display.",
        "StickC Plus, Plus2 and StickS3 require different firmware.",
        "Use the USB-to-UART port at 115200 baud for provisioning after installation.",
    ]),
    "t-embed-node": Board("LILYGO T-Embed (original)", "esp32-node", "esp32s3",
                         {"CONFIG_EXAMPLE_BOARD_T_EMBED": "y", "CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG": "y",
                          "CONFIG_ESP_CONSOLE_SECONDARY_NONE": "y", "CONFIG_ESPTOOLPY_FLASHSIZE_16MB": "y"}, "16MB", [
        "Use the original ESP32-S3 T-Embed with 16 MB flash and a 170 x 320 display.",
        "T-Embed CC1101 and CC1101 Plus require different firmware.",
        "Use the native USB Serial/JTAG port for installation and provisioning.",
    ]),
}
BOARD_FLAGS = ("CONFIG_EXAMPLE_BOARD_GENERIC", "CONFIG_EXAMPLE_BOARD_M5STICKC", "CONFIG_EXAMPLE_BOARD_T_EMBED")
CONSOLE_FLAGS = ("CONFIG_ESP_CONSOLE_UART_DEFAULT", "CONFIG_ESP_CONSOLE_UART_CUSTOM",
                 "CONFIG_ESP_CONSOLE_USB_CDC", "CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG", "CONFIG_ESP_CONSOLE_NONE")


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def file_at(root, name):
    if not isinstance(name, str) or not name or "\\" in name:
        raise ValueError("Invalid bundle path")
    relative = Path(name)
    if relative.is_absolute() or ".." in relative.parts:
        raise ValueError("Bundle path escapes its directory")
    path = root / relative
    if path.is_symlink() or not path.resolve().is_relative_to(root.resolve()) or not path.is_file():
        raise ValueError("Bundle path is missing or escapes its directory")
    return path


def verified_bundle(root, board, commit, run_id, run_attempt):
    manifest_path = file_at(root, "manifest.json")
    manifest = json.loads(manifest_path.read_text())
    if (manifest.get("schema_version") != 1 or manifest.get("example") != board.example
            or manifest.get("target") != board.target
            or manifest.get("source", {}).get("repository") != REPOSITORY
            or manifest.get("source", {}).get("commit") != commit):
        raise ValueError("Firmware identity does not match the selected release")
    ci = manifest.get("ci", {})
    if (ci.get("event") != "push" or ci.get("event_sha") != commit
            or ci.get("pr_head_sha") or str(ci.get("run_id")) != run_id
            or str(ci.get("run_attempt")) != run_attempt):
        raise ValueError("Firmware must come from the selected successful main CI run")
    checksums = {}
    for line in file_at(root, "SHA256SUMS").read_text().splitlines():
        checksum, separator, name = line.partition("  ")
        if not separator or not re.fullmatch(r"[0-9a-f]{64}", checksum) or name in checksums:
            raise ValueError("Invalid bundle checksums")
        if digest(file_at(root, name)) != checksum:
            raise ValueError("Bundle checksum mismatch")
        checksums[name] = checksum
    if checksums.get("manifest.json") != digest(manifest_path):
        raise ValueError("Bundle manifest is not checksummed")
    for name, record in manifest["files"].items():
        path = file_at(root, name)
        if (checksums.get(name) != record["sha256"] or digest(path) != record["sha256"]
                or path.stat().st_size != record["size"]):
            raise ValueError("Bundle provenance does not match its files")
    config_name = "sdkconfig.sanitized.json"
    if config_name not in manifest["files"]:
        raise ValueError("Bundle has no verified board configuration")
    config = json.loads(file_at(root, config_name).read_text())
    if (not isinstance(config, dict) or config.get("CONFIG_IDF_TARGET") != board.target
            or any(config.get(key) != value for key, value in board.required_config.items())):
        raise ValueError("Firmware configuration does not match the selected board")
    if board.example == "esp32-node" and any(
            config.get(key) == "y" for key in BOARD_FLAGS if key not in board.required_config):
        raise ValueError("Firmware enables a different board profile")
    if board.example == "esp32-node" and any(
            config.get(key) == "y" for key in CONSOLE_FLAGS if key not in board.required_config):
        raise ValueError("Firmware enables a different console transport")
    if (board.required_config.get("CONFIG_ESP_CONSOLE_SECONDARY_NONE") == "y"
            and config.get("CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG") == "y"):
        raise ValueError("Firmware enables an unexpected secondary console")
    if config.get("CONFIG_EXAMPLE_GATEWAY_TLS_SERVER_NAME") not in (None, ""):
        raise ValueError("Public firmware contains a private Gateway TLS name")
    flash = json.loads(file_at(root, "flasher_args.json").read_text())
    extra = flash["extra_esptool_args"]
    if extra != {"chip": board.target, "before": "default_reset", "after": "hard_reset", "stub": True}:
        raise ValueError("This flash transport is not supported by the web installer")
    settings = flash["flash_settings"]
    if (settings.get("flash_mode") not in {"dio", "qio", "dout", "qout"}
            or settings.get("flash_size") not in {"2MB", "4MB", "8MB", "16MB"}
            or settings.get("flash_freq") not in {"40m", "80m"}):
        raise ValueError("Unsupported web flash settings")
    if board.flash_size is not None and (
            settings["flash_size"] != board.flash_size
            or config.get("CONFIG_ESPTOOLPY_FLASHSIZE") != board.flash_size):
        raise ValueError("Firmware flash capacity does not match the selected board")
    expected = ["--flash_mode", settings["flash_mode"], "--flash_size", settings["flash_size"],
                "--flash_freq", settings["flash_freq"]]
    if flash["write_flash_args"] != expected:
        raise ValueError("Unsupported web flash arguments")
    for name in ("bootloader", "partition-table", "app"):
        entry = flash[name]
        if (entry.get("encrypted") not in (False, "false")
                or flash["flash_files"].get(entry["offset"]) != entry["file"]):
            raise ValueError("Required flash image is missing or encrypted")
    images = []
    capacity = int(settings["flash_size"].removesuffix("MB")) * 1024 * 1024
    for offset, name in flash["flash_files"].items():
        if not re.fullmatch(r"0x[0-9a-fA-F]+", offset) or not re.fullmatch(r"images/[0-9a-f]{8}\.bin", name):
            raise ValueError("Invalid flash image map")
        record = manifest["files"][name]
        start = int(offset, 16)
        if record["size"] <= 0 or start % 4096 or start + record["size"] > capacity:
            raise ValueError("Flash image exceeds its aligned memory range")
        images.append((start, name, record))
    images.sort()
    if not images:
        raise ValueError("Empty flash image map")
    for previous, current in zip(images, images[1:]):
        # Flash erases whole sectors, even if the previous image ends mid-sector.
        if (previous[0] + previous[2]["size"] + 4095) // 4096 * 4096 > current[0]:
            raise ValueError("Flash image erase regions overlap")
    return settings, images, [*manifest["files"], "manifest.json", "SHA256SUMS"]


def stage(input_root, output, version, commit, run_id, run_attempt):
    if not re.fullmatch(r"v[0-9]+\.[0-9]+\.[0-9]+", version):
        raise ValueError("Select a stable release tag")
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        raise ValueError("Select the exact release commit")
    if not re.fullmatch(r"[1-9][0-9]*", run_id) or not re.fullmatch(r"[1-9][0-9]*", run_attempt):
        raise ValueError("Select the exact CI run and attempt")
    if output.exists():
        raise ValueError("Output directory already exists")
    catalog = {"schemaVersion": 1, "version": version,
               "source": {"repository": REPOSITORY, "commit": commit}, "boards": []}
    verified = []
    for profile, board in BOARDS.items():
        bundle = input_root / f"firmware-{profile}-{board.target}-{commit}-{run_attempt}"
        settings, images, files = verified_bundle(bundle, board, commit, run_id, run_attempt)
        prefix = f"{version}/{profile}"
        catalog["boards"].append({
            "id": profile, "name": board.name, "chipFamily": {"esp32": "ESP32", "esp32s3": "ESP32-S3"}[board.target],
            "flashSize": settings["flash_size"], "flashMode": settings["flash_mode"],
            "flashFrequency": settings["flash_freq"], "qualification": "ci-build",
            "documentationUrl": f"https://github.com/{REPOSITORY}/blob/{commit}/examples/{board.example}/README.md",
            "requirements": board.requirements,
            "parts": [{"path": f"{prefix}/{image}", "offset": offset, **record}
                      for offset, image, record in images],
        })
        verified.append((bundle, prefix, files))
    output.parent.mkdir(parents=True, exist_ok=True)
    # Validation finishes before staging, so failure cannot publish a partial catalog.
    with tempfile.TemporaryDirectory(prefix=".web-flash-", dir=output.parent) as temporary:
        staged = Path(temporary) / "web-flash"
        staged.mkdir()
        for bundle, prefix, files in verified:
            destination = staged / prefix
            for name in files:
                target = destination / name
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(file_at(bundle, name), target)
        (staged / "manifest.json").write_text(json.dumps(catalog, indent=2) + "\n")
        staged.rename(output)
    return catalog


def main():
    from cli_args import nonblank, nonblank_path

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=nonblank_path, required=True)
    parser.add_argument("--output", type=nonblank_path, required=True)
    for name in ("version", "commit", "run-id", "run-attempt"):
        parser.add_argument("--" + name, type=nonblank, required=True)
    args = parser.parse_args()
    try:
        catalog = stage(args.input, args.output, args.version, args.commit, args.run_id, args.run_attempt)
    except (ValueError, KeyError, TypeError, OSError) as error:
        parser.exit(1, f"Web firmware staging failed: {error}\n")
    print(f"Staged {catalog['version']} for {len(catalog['boards'])} boards")


if __name__ == "__main__":
    main()
