# OpenClaw node on ESP8266EX (experimental)

Run the [generic ESP32 node](../esp32-node/README.md) commands on an ESP8266EX
using Espressif's ESP8266 RTOS SDK. USB is for flashing and setup. The board
connects directly to the Gateway over Wi-Fi, without a bridge or operator session.

> [!WARNING]
> **Use only on an isolated, trusted LAN.** This example supports plaintext
> `ws://` to a numeric RFC 1918 IPv4 address, not TLS. Anyone who can observe
> the traffic could capture credentials. A signed handshake does not encrypt
> the connection. The client rejects `wss://` rather than downgrading it.

## What's shared

`main/CMakeLists.txt` compiles the nine original node component C files from
this checkout (based on esp-openclaw-node v1.4.1). The Ed25519 identity,
signature, challenge/response, protocol 3–4, command registry, NVS session
store, retry worker, serial command handlers, device/Wi-Fi RPCs, and GPIO
handlers use the stock implementations. The ESP32 build is not modified.

The LX106 port supplies SDK compatibility headers, station Wi-Fi, ADC,
UART dispatch and a small WebSocket transport. It identifies as
`OpenClaw ESP8266` / platform `esp8266`, with role `node`, zero operator
scopes, and exactly four capabilities: `device`, `wifi`, `gpio`, `adc`.
It rejects a hello with an alternate role, nonempty scopes or additional
device tokens. It does not add a display, camera, shell or operator session.

| Stock RPC | Example parameters | ESP8266 behavior |
| --- | --- | --- |
| `device.info` | `{}` | ESP8266 model and firmware version |
| `device.status` | `{}` | Stock network/uptime and generic device fields |
| `wifi.status` | `{}` | Station status; includes local network details |
| `gpio.mode` | `{"pin":2,"mode":"input_output"}` | `input`, `output` or `input_output` |
| `gpio.write` | `{"pin":2,"level":1}` | Must configure output first. Level 0/1 or boolean |
| `gpio.read` | `{"pin":2}` | Returns digital level |
| `adc.read` | `{"channel":0}` | External A0/TOUT, unit 1, raw count, no calibration |

Use integer GPIO and channel numbers, not D labels. Only GPIO 2, 4, 5,
12, 13, 14 and 16 are exposed. Pull-up is supported except on 16; pull-down
only on 16. Pins 0/15 (boot), 1/3 (UART) and 6–11 (flash) are reserved.
GPIO2 is also a boot strap: leave it high at reset. The onboard LED on the
tested board design is active-low. Verify the board schematic and anything
attached before driving *any* pin. Raw ESP8266 TOUT is 0–1 V; a development
board may have its own divider. The stock generic status placeholders are
not physical measurements of battery, temperature or free flash.

## Build — Linux x86-64

Prerequisites: Python 3.11+, uv, CMake 3.x (tested 3.31.6), GNU tar,
curl, GCC with ASan/UBSan, Git, and a path without spaces. From this directory:

```sh
work="$HOME/.cache/openclaw-esp8266-v1"
python3 tools/build.py --work "$work" -j 2
```

The script downloads and SHA-256 checks the Espressif release/v3.4 SDK
snapshot, its lwIP and mbedTLS v2 submodules, GCC 8.4.0 esp-2020r3, cJSON
1.7.19, and Wslay 1.1.1. The old SDK's Python packages stay in a dedicated
3.11 environment. Do not use that environment for other applications.
The build directory is external; use a new one if defaults change. An
optional `--cache DIR` shares previously verified source archives across
builds. Tool sources and build products are not committed. The script does
not access a serial port or load any credentials.

The build runs `tools/verify.py` on the actual ELF, config, partitions and
image headers, then `tests/wire.sh` under sanitizers (HTTP upgrade, split
headers, masks, control frames, fragmented 120 kB hello and bad inputs).
For a separate loopback integration test:

```sh
bash tests/loopback.sh "$work"
```

The latter uses system Python 3 with `websockets==12.0` and `cryptography`,
and host libraries libsodium, libmbedcrypto, libcrypto and libbsd. It runs
the actual node, REPL, SDK tokenizer, RPCs and WebSocket transport with
POSIX stand-ins for FreeRTOS, a temporary NVS store, simulated Wi-Fi, ADC
and GPIO. A loopback fixture independently verifies each v3 signature,
the registered surface, node-only setup, command results, invalid inputs,
disconnect/reconnect, process restart and refusal of operator material.
This is not a substitute for physical boot, Wi-Fi and GPIO verification.

## Layout and first installation

Target: **ESP8266EX, 26 MHz crystal, 4 MiB flash, DIO 40 MHz**, UART0
115200 8N1. Do not load these images onto an ESP32 or assume that two
identical USB-to-serial adapters identify the same board.

Check the exact chip/USB path and back up the **entire 4 MiB** to private
storage twice before installing. Compare the reads, retain their hashes,
and confirm the NVS and PHY regions are blank or belong to this same
installation. Backups can contain credentials. Recheck the target before
any write. See `$work/build/flash_project_args`; only these three images
are installation inputs, with paths relative to `$work/build`:

| Offset | Image or reserved region | Capacity |
| --- | --- | ---: |
| `0x00000` | `bootloader/bootloader.bin` | 32 KiB |
| `0x08000` | `partition_table/partition-table.bin` | 4 KiB |
| `0x10000` | `esp8266-node.bin` | 832 KiB |
| `0xe0000` | NVS — **preserve** | 32 KiB |
| `0xe8000` | PHY data — **preserve** | 4 KiB |

Use a verified ESP8266-capable esptool, 115200 baud, no chip erase. Verify
the written bytes before first boot. The app alone is not a full factory
installation. Code stays within the first 1 MiB flash mapping. The board
creates its own identity in NVS; no pre-paired image is distributed. Do not
clone NVS across devices. A storage error is not an instruction to erase
it. This profile has no OTA slots or flash encryption.

## Provisioning and acceptance

On the Gateway host, use a private terminal and a Gateway that supports
the `node` bootstrap profile. Replace the placeholders with the Gateway's
private IPv4 address and port as reachable from the board:

```sh
openclaw gateway call device.pair.setupCode --admin --json \
  --params '{"bootstrapProfile":"node","includeQr":false,"publicUrl":"ws://<private-ipv4>:<port>"}'
```

`--admin` authorizes **the local CLI** to issue a short-lived setup code.
Check that the response reports `access: "node"` and the intended URL.
Give the board only the `setupCode` value. Do not share the output, use a
general operator QR code, or send an admin token to the board.

Use a private USB terminal without logging, local echo or command history.
The application UART is 115200 (the chip ROM briefly uses 74880). Wait for
`OC ready`, then `OC wifi online` after setting the network:

```text
status
wifi set "<2.4 GHz SSID>" "<passphrase>"
gateway setup-code <one-use node-only setup code>
status
```

Hostnames, IPv6, query strings and URL fragments are not supported.
Keep serial access and the board private.

Approve only the expected device identity and node role if approval is
required. `OC ok` means the command was accepted, **not** that pairing
succeeded. Require `OC connected`, matching ID, `connected=1 saved=1`,
the Gateway's live roster and successful invocations. Test attached I/O
only with authorization. Verify `reboot` returns the same ID and works
without submitting the code again. No credentials are needed in source.

For RAM limits the frame codec uses 512-byte scratch buffers. Streaming
validation bounds each incoming message to 256 KiB on the wire, 4096
retained bytes, 96 retained values, 10 retained container levels (40
while skipping metadata). Only a valid node welcome may have unused
snapshot, UI or feature containers emptied. Ordinary commands are never
truncated; unsupported frames close the connection. I/O parameter JSON
is capped at 256 bytes.
