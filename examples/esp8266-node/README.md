# OpenClaw node on ESP8266EX (experimental)

Run the [generic ESP32 node](../esp32-node/README.md) commands on an ESP8266EX
using Espressif's ESP8266 RTOS SDK. USB is for flashing and setup. The board
connects directly to the Gateway over Wi-Fi, without a bridge or operator session.

> [!IMPORTANT]
> **Use a trusted, isolated LAN and a private USB console.** This client only
> connects over `wss://` with TLS 1.3. Pin the Gateway's public certificate
> and exact endpoint over USB **before** enrollment. Plaintext connections,
> including saved `ws://` sessions from earlier builds, are not supported.
> Anyone with physical access can replace the pin or read unencrypted flash.

## What's shared

`main/CMakeLists.txt` compiles the nine original node component C files from
this checkout (based on esp-openclaw-node v1.4.1). The Ed25519 identity,
signature, challenge/response, protocol 3–4, command registry, NVS session
store, retry worker, device/Wi-Fi RPCs and GPIO handlers use
the stock implementations. The ESP32 build is not modified.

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
| `adc.read` | `{"channel":0}` | A0/TOUT, unit 1, raw 0–1023; invalid samples return an error |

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
work="$HOME/.cache/openclaw-esp8266-v2"
python3 tools/build.py --work "$work" -j 2
```

The script downloads and SHA-256 checks the Espressif release/v3.4 SDK
snapshot, lwIP, Espressif mbed TLS 3.6.8, GCC 8.4.0 esp-2020r3, cJSON
1.7.19 and Wslay 1.1.1. This build uses station Wi-Fi, not enterprise
EAP-TLS; it excludes the old SDK's incompatible EAP-TLS adapter. The SDK's
Python packages stay in a dedicated 3.11 environment. Do not use that
environment for other applications.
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

The loopback suite builds the same mbed TLS release on the host. It needs
system Python 3 with `websockets==12.0` and `cryptography`, plus libsodium
and libbsd. It runs the node, serial tokenizer, RPCs and transport with
POSIX stand-ins for FreeRTOS, temporary NVS, simulated Wi-Fi, ADC and GPIO.
It checks the signed enrollment and saved login, rejects a different TLS
peer on both paths, exercises all seven RPCs after large messages, and
checks invalid inputs, close replies and rejection of operator grants.
This does not test ESP8266 boot, heap, Wi-Fi or electrical behavior.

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

### 1. Prepare the Gateway

Use a TLS 1.3 Gateway on a numeric RFC 1918 IPv4 address with a self-signed
leaf. The profile uses P-256 ephemeral key exchange and AES-128-GCM.
The URL must match **exactly** across the trust command and setup code
(including any port and path). Default port: 443. No DNS routing, IPv6,
query strings or fragments. URL limit: 127 bytes, path limit: 95 bytes.

On a Gateway supporting node-only setup, check the
[command policy](../../docs/troubleshooting.md). Merge only the commands
you need into `gateway.nodes.commands.allow`; preserve existing entries
and deny rules. This is a global policy. For the full example the names are:

```json
["device.info", "device.status", "wifi.status", "gpio.mode", "gpio.read", "gpio.write", "adc.read"]
```

Reconnect after applying the policy. A paired node with `commands: []`
cannot serve these calls.

### 2. Pin the public leaf over USB

Obtain the public certificate from the trusted Gateway host, **not**
from an unauthenticated network connection. For example, convert the
public PEM file to a single base64 line (maximum 1280 DER bytes):

```sh
openssl x509 -in gateway-cert.pem -outform DER | openssl base64 -A
```

Never copy a private key. At a private 115200 8N1 USB terminal with logging,
echo and history disabled, wait for `OC ready` (ROM output uses 74880).
If the certificate has the endpoint IP in its subject alternative names,
omit the last argument. Otherwise supply the verified certificate name
(up to 63 bytes), e.g. `openclaw-gateway` for a Gateway-generated certificate
with that name. The optional name is for TLS verification, not DNS lookup.

```text
gateway trust wss://<private-ipv4>:<port> <base64-der> [certificate-name]
reboot
```

Wait for `OC trust stored` before rebooting. Each boot loads one immutable
pin. Both setup and saved reconnect verify that exact leaf and its name
before the HTTP upgrade, credentials or commands. This is not public PKI:
the board has no trusted wall clock for expiry checks or revocation service.
To rotate the certificate, disconnect first (`gateway disconnect`),
confirm `connected=0`, then pin the replacement over USB and reboot. For a
different endpoint, enroll again. Revoke any old plaintext grant on the
Gateway; do not reuse it as a setup code.

### 3. Enroll and verify

After reboot set Wi-Fi if needed and wait for `OC wifi online`. A rejected
settings write preserves the existing link. A saved configuration does not
guarantee that the access point will accept it:

```text
status
wifi set "<2.4 GHz SSID>" "<passphrase>"
```

In a private terminal on the Gateway host, generate a fresh node-only code:

```sh
openclaw gateway call device.pair.setupCode --admin --json \
  --params '{"bootstrapProfile":"node","includeQr":false,"publicUrl":"wss://<private-ipv4>:<port>"}'
```

`--admin` authorizes **the local CLI**, not the board. Check the URL and
`access: "node"`. Give the board only the short-lived `setupCode` value.
Do not use a general operator QR code. There is no Gateway password, shared
token or unauthenticated mode on this console.

```text
gateway setup-code <one-use-node-only-code>
status
```

Approve only the expected device ID and node role if approval is required.
`OC ok` acknowledges a command, not a connection. Require `OC TLS 1.3 verified`,
`OC connected`, `connected=1 saved=1`, a matching live Gateway row, one node
grant with no operator scopes, and successful calls. Test attached I/O only
with authorization. Check that `reboot` returns the same ID and reconnects
without another code. `gateway connect` requests the saved session;
`gateway disconnect` requests a disconnect.

For a board test, record the image SHA-256 and Gateway version. Compare
`status` before setup, after `OC TLS 1.3 verified` and after reconnect.
`heap` is current free heap in bytes; `min` is the SDK low-water mark since
boot, not the largest available buffer. Check the `OC hello` and
`OC health ignored` byte counts, then invoke `device.status` and verify
that the Gateway's connection timestamp is unchanged. Redact device IDs,
network details and credentials before sharing results.

## Receive limits

The frame codec uses 512-byte scratch buffers. The streaming reader limits
a message to 256 KiB on the wire, 4096 retained bytes, 96 retained values
and 10 retained container levels (40 while skipping). It can omit unused
welcome metadata and discard an oversized `health` event payload after
validating the envelope. It never dispatches a truncated command. Oversized
invocations and malformed frames close the connection; a valid Close gets
a masked reply. I/O parameter JSON is limited to 256 bytes.
