#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Offline checks for the ESP8266 4 MiB layout. No serial I/O."""

import argparse
import struct
import subprocess
import sys
from hashlib import sha256
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts"))
from cli_args import nonblank_path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("build", type=nonblank_path, help="Configured ESP8266 build directory")
build = parser.parse_args().build.resolve()
cfg = (build / "config/sdkconfig.h").read_text().splitlines()
expected = {
    "MBEDTLS_V3": 1,
    "MBEDTLS_SSL_PROTO_TLS1_3": 1,
    "MBEDTLS_SSL_IN_CONTENT_LEN": 16384,
    "MBEDTLS_SSL_OUT_CONTENT_LEN": 1024,
    "IDF_TARGET": '"esp8266"',
    "ESP8266_XTAL_FREQ": 26,
    "ESPTOOLPY_FLASHSIZE": '"4MB"',
    "ESPTOOLPY_FLASHMODE_DIO": 1,
    "ESPTOOLPY_FLASHFREQ_40M": 1,
    "ESP_CONSOLE_UART_BAUDRATE": 115200,
    "ESP8266_WIFI_NVS_ENABLED": 1,
    "ESP_OPENCLAW_NODE_MAX_COMMANDS": 7,
    "ESP_OPENCLAW_NODE_MAX_CAPABILITIES": 4,
    "ESP_OPENCLAW_NODE_MAX_INBOUND_MESSAGE_SIZE": 4096,
}
for name, val in expected.items():
    if f"#define CONFIG_{name} {val}" not in cfg:
        raise SystemExit(f"Unexpected {name} (expected {val})")
for name in ("NEWLIB_NANO_FORMAT", "ESP8266_WIFI_CONNECT_OPEN_ROUTER_WHEN_PWD_IS_SET"):
    if f"#define CONFIG_{name} 1" in cfg:
        raise SystemExit("Incompatible option: " + name)

files = {
    0: ("bootloader/bootloader.bin", 0x8000),
    0x8000: ("partition_table/partition-table.bin", 0x1000),
    0x10000: ("esp8266-node.bin", 0xD0000),
}
args = (build / "flash_project_args").read_text().strip().splitlines()
if set(args) != {
    "--flash_mode dio --flash_freq 40m --flash_size 4MB",
    *(f"{addr:#x} {name}" for addr, (name, _) in files.items()),
}:
    raise SystemExit("Unexpected flash arguments")
for addr, (name, limit) in files.items():
    data = (build / name).read_bytes()
    if not 16 < len(data) <= limit:
        raise SystemExit(f"Invalid {name} size: {len(data)}")
    if addr == 0 and data[:4] != bytes.fromhex("e9 03 02 40"):
        raise SystemExit("Boot header is not DIO, 4 MiB, 40 MHz")
    if addr == 0x10000 and (data[0] != 0xE9 or data[2] != 2 or data[3] & 15):
        raise SystemExit("Invalid DIO app image")
    print(f"0x{addr:05x} {name} {len(data)}/{limit} bytes SHA256 {sha256(data).hexdigest()}")

parts = (build / files[0x8000][0]).read_bytes()
entries = []
for offset in range(0, len(parts), 32):
    magic, kind, sub, start, size, raw, flags = struct.unpack_from("<HBBII16sI", parts, offset)
    if magic in (0xEBEB, 0xFFFF):
        break
    if magic != 0x50AA or flags:
        raise SystemExit("Unexpected partition metadata")
    entries.append((raw.rstrip(b"\0").decode(), kind, sub, start, size))
if entries != [
    ("factory", 0, 0, 0x10000, 0xD0000),
    ("nvs", 1, 2, 0xE0000, 0x8000),
    ("phy_init", 1, 1, 0xE8000, 0x1000),
]:
    raise SystemExit("Unexpected partition layout")

symbols = subprocess.check_output(["xtensa-lx106-elf-nm", build / "esp8266-node.elf"], text=True)
names = {line.split()[-1] for line in symbols.splitlines() if line.strip()}
for symbol in (
    "app_main",
    "esp_openclaw_node_create",
    "esp_openclaw_node_process_gateway_message",
    "esp_openclaw_node_persisted_session_store",
    "esp_openclaw_node_identity_sign_payload",
    "esp_openclaw_node_example_saved_session_reconnect_start",
    "psa_crypto_init",
    "mbedtls_ssl_handshake",
    "mbedtls_ssl_get_verify_result",
    "mbedtls_ssl_set_hostname",
    "esp_openclaw_node_validate_bootstrap_code",
    "oc_link_poll",
    "handle_device_info",
    "handle_device_status",
    "handle_wifi_status",
    "handle_gpio_mode",
    "handle_gpio_write",
    "handle_gpio_read",
    "read_adc",
):
    if symbol not in names:
        raise SystemExit("Missing handler: " + symbol)
print(
    "Verified LX106, stock signed node, 7 command handlers, 4 MiB DIO layout and settings boundary."
)
