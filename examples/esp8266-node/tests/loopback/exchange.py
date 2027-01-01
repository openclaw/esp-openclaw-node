#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""End-to-end stock node verification using loopback and disposable keys."""

import asyncio
import base64
import datetime
import hashlib
import ipaddress
import json
import os
import pathlib
import secrets
import socket
import ssl
import tempfile
import time

import websockets
from cryptography import x509
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
from cryptography.hazmat.primitives.serialization import (
    Encoding,
    NoEncryption,
    PrivateFormat,
)
from cryptography.x509.oid import NameOID


def b64(value):
    return base64.urlsafe_b64encode(value).decode().rstrip("=")


def raw(value):
    return base64.urlsafe_b64decode(value + "=" * (-len(value) % 4))


def encode(obj):
    return json.dumps(obj, separators=(",", ":"), ensure_ascii=False)


def certificate(root, name, ip):
    key = ec.generate_private_key(ec.SECP256R1())
    subject = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "test.invalid")])
    now = datetime.datetime.now(datetime.UTC)
    cert = (
        x509.CertificateBuilder()
        .subject_name(subject)
        .issuer_name(subject)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now - datetime.timedelta(minutes=5))
        .not_valid_after(now + datetime.timedelta(days=1))
        .add_extension(
            x509.SubjectAlternativeName([x509.IPAddress(ipaddress.ip_address(ip))]), False
        )
        .sign(key, hashes.SHA256())
    )
    path = root / name
    path.write_bytes(
        cert.public_bytes(Encoding.PEM)
        + key.private_bytes(Encoding.PEM, PrivateFormat.PKCS8, NoEncryption())
    )
    return base64.b64encode(cert.public_bytes(Encoding.DER)).decode()


class Bench:
    def __init__(self, root):
        self.root = pathlib.Path(root)
        self.pending = asyncio.Queue()
        self.boot = secrets.token_urlsafe(32)
        self.token = secrets.token_urlsafe(32)
        self.identity = None
        self.process = None
        self.calls = 0

    async def handle(self, ws):
        await self.pending.put(ws)
        await ws.wait_closed()

    async def start(self):
        exe = pathlib.Path(os.environ["OC_TEST_CLIENT"]).resolve()
        self.process = await asyncio.create_subprocess_exec(
            str(exe), cwd=self.root, stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE
        )
        await self.wait("OC ready")

    async def wait(self, mark):
        for i in range(70):
            line = (await asyncio.wait_for(self.process.stdout.readline(), 4)).decode().strip()
            assert line or self.process.returncode is None, (
                "unexpected exit",
                self.process.returncode,
            )
            if os.environ.get("SIM_VERBOSE"):
                print("UART:", line)
            assert self.boot not in line and self.token not in line
            if mark in line:
                return line
        raise AssertionError(mark)

    async def command(self, line):
        self.process.stdin.write((line + "\n").encode())
        await self.process.stdin.drain()

    async def stop(self):
        if self.process and self.process.returncode is None:
            self.process.stdin.close()
            await asyncio.wait_for(self.process.wait(), 2)
        if self.process:
            assert self.process.returncode == 0

    async def reject(self, line):
        await self.command(line)
        await self.wait("OC rejected")
        assert self.pending.empty()

    async def restart(self):
        await self.command("reboot")
        assert await asyncio.wait_for(self.process.wait(), 3) == 0
        await self.start()

    async def provision(self):
        # Successful writes must still change the adapter's connection state.
        await self.command("wifi clear")
        await self.wait("OC ok")
        await self.command("status")
        assert "wifi=0" in await self.wait("OC status id=")
        await self.wait("OC ok")
        await self.command("wifi set simulated")
        await self.wait("OC wifi online")
        await self.wait("OC ok")

        # A valid code cannot choose its own trust anchor.
        first = {"url": self.url, "bootstrapToken": self.boot}
        await self.reject("gateway setup-code " + b64(encode(first).encode()))
        await self.reject("gateway trust " + self.url + " not-a-certificate")
        await self.reject("gateway trust " + self.url.replace("wss:", "ws:") + " " + self.der)
        await self.reject("gateway trust " + self.url + " " + self.other_ip)
        await self.reject(f"gateway trust {self.url} {self.der} wrong.example")
        await self.command("gateway trust " + self.url + " " + self.der)
        await self.wait("OC trust stored")
        await self.wait("OC ok")
        await self.restart()

        for method in ("token", "password"):
            await self.reject(f"gateway {method} {self.url} {self.boot}")
            for extra in ({}, {"bootstrapToken": self.boot}):
                bundle = {"url": self.url, method: self.boot, **extra}
                await self.reject("gateway setup-code " + b64(encode(bundle).encode()))
        await self.reject("gateway no-auth " + self.url)
        for uri in (self.url + "/other", self.url.replace("wss:", "ws:")):
            bundle = {**first, "url": uri}
            await self.reject("gateway setup-code " + b64(encode(bundle).encode()))
        print(
            "refused missing trust, bad cert/IP, plaintext, shared credentials and wrong endpoint"
        )

        # A correct leaf on an older protocol must not get an HTTP upgrade.
        self.tls.minimum_version = self.tls.maximum_version = ssl.TLSVersion.TLSv1_2
        await self.setup()
        await self.wait("OC failed")
        assert self.pending.empty()
        self.tls.maximum_version = ssl.TLSVersion.MAXIMUM_SUPPORTED
        self.tls.minimum_version = ssl.TLSVersion.TLSv1_3
        print("pinned TLS 1.2 peer refused")

    async def reject_impostor(self, saved):
        self.tls.load_cert_chain(self.root / "other.pem")
        if saved:
            await self.restart()
        else:
            await self.setup()
        notice = await self.wait("OC Gateway certificate rejected")
        assert "pin" in notice and "trusted Gateway host" in notice
        await self.wait("OC failed")
        assert self.pending.empty(), "WebSocket upgrade reached an untrusted peer"
        self.tls.load_cert_chain(self.root / "server.pem")
        print("impostor refused before HTTP:", "saved reconnect" if saved else "bootstrap")

    async def setup(self):
        code = b64(encode({"url": self.url, "bootstrapToken": self.boot}).encode())
        await self.command("gateway setup-code " + code)
        await self.wait("OC ok")

    async def receive(self):
        return json.loads(await asyncio.wait_for(self.ws.recv(), 3))

    async def handshake(self, first, wrong=False):
        self.ws = await asyncio.wait_for(self.pending.get(), 5)
        assert self.ws.transport.get_extra_info("ssl_object").version() == "TLSv1.3"
        nonce = secrets.token_hex(16)
        ts = int(time.time() * 1000)
        await self.ws.send(
            encode(
                {
                    "type": "event",
                    "event": "connect.challenge",
                    "payload": {"nonce": nonce, "ts": ts},
                }
            )
        )
        req = await self.receive()
        assert req["type"] == "req" and req["method"] == "connect"
        p = req["params"]
        d = p["device"]
        client = p["client"]
        assert p["role"] == "node" and p["scopes"] == []
        assert (
            client["mode"] == "node"
            and client["platform"] == "esp8266"
            and client["id"] == "node-host"
        )
        assert client["deviceFamily"] == "ESP8266" and client["modelIdentifier"] == "esp8266"
        assert client["displayName"] == "OpenClaw ESP8266"
        assert p["minProtocol"] == 3 and p["maxProtocol"] == 4
        assert sorted(p["caps"]) == ["adc", "device", "gpio", "wifi"]
        assert sorted(p["commands"]) == [
            "adc.read",
            "device.info",
            "device.status",
            "gpio.mode",
            "gpio.read",
            "gpio.write",
            "wifi.status",
        ]
        assert p["auth"] == (
            {"bootstrapToken": self.boot} if first else {"deviceToken": self.token}
        )
        pub = raw(d["publicKey"])
        assert hashlib.sha256(pub).hexdigest() == d["id"]
        if self.identity is None:
            self.identity = d["id"]
        assert self.identity == d["id"] and d["signedAt"] == ts and d["nonce"] == nonce
        msg = "|".join(
            [
                "v3",
                d["id"],
                "node-host",
                "node",
                "node",
                "",
                str(ts),
                self.boot if first else self.token,
                nonce,
                "esp8266",
                "esp8266",
            ]
        )
        Ed25519PublicKey.from_public_bytes(pub).verify(raw(d["signature"]), msg.encode())
        auth = {"role": "node", "scopes": [], "deviceToken": self.token, "issuedAtMs": ts}
        if wrong:
            auth["deviceTokens"] = [
                {"role": "operator", "deviceToken": "not-a-node", "scopes": ["operator.admin"]}
            ]
        hello = encode(
            {
                "type": "res",
                "ok": True,
                "id": req["id"],
                "payload": {
                    "type": "hello-ok",
                    "protocol": 4,
                    "server": {"version": "test"},
                    "features": {
                        "methods": ["node.invoke.result"],
                        "events": ["node.invoke.request"],
                    },
                    "snapshot": {
                        "health": {"channels": [{"ok": True, "id": i} for i in range(5000)]}
                    },
                    "policy": {"tickIntervalMs": 30000},
                    "auth": auth,
                },
            }
        )
        assert 100000 < len(hello) < 262144
        await self.ws.send([hello[:150], hello[150:70000], hello[70000:]])
        if wrong:
            await asyncio.wait_for(self.ws.wait_closed(), 4)
            return
        await self.wait("OC TLS 1.3 verified")
        line = await self.wait("OC hello wire=")
        assert f"wire={len(hello)} " in line
        await self.wait("OC connected")
        await self.command("status")
        state = await self.wait("OC status id=")
        assert self.identity in state and "connected=1 saved=1 wifi=1" in state
        await self.wait("OC ok")
        assert self.boot.encode() not in (self.root / "fixture-nvs").read_bytes()
        pong = await self.ws.ping(b"lx106")
        await asyncio.wait_for(pong, 2)
        print(
            ("bootstrap" if first else "saved session")
            + ": verified Ed25519 signature, identity, node-only scope, four caps, seven commands, large hello, ping/pong",
            flush=True,
        )

    async def invoke(self, cmd, arg=None, good=True):
        self.calls += 1
        call = str(self.calls)
        inp = arg if isinstance(arg, str) else encode(arg if arg is not None else {})
        await self.ws.send(
            encode(
                {
                    "type": "event",
                    "event": "node.invoke.request",
                    "payload": {
                        "id": call,
                        "nodeId": self.identity,
                        "command": cmd,
                        "paramsJSON": inp,
                        "timeoutMs": 3000,
                    },
                }
            )
        )
        reply = await self.receive()
        assert reply["type"] == "req" and reply["method"] == "node.invoke.result"
        p = reply["params"]
        assert p["nodeId"] == self.identity and p["id"] == call
        assert p["ok"] is good, (cmd, arg, p)
        await self.ws.send(
            encode({"type": "res", "id": reply["id"], "ok": True, "payload": {"ok": True}})
        )
        if good:
            return json.loads(p["payloadJSON"])
        assert p["error"]["code"] and p["error"]["message"]
        return p["error"]

    async def rejected_wifi_update(self):
        link = self.ws
        failure = self.root / "fixture-reject-wifi"
        failure.touch()
        for change in ("wifi set replacement", "wifi clear"):
            await self.reject(change)
            status = await self.invoke("wifi.status")
            assert status["connected"] and status["ssid"] == "simulated"
            assert link is self.ws and not link.closed and self.pending.empty()
        failure.unlink()
        print("failed Wi-Fi set and clear preserved the active network and Gateway connection")

    async def adc_samples(self):
        sample = self.root / "fixture-adc"
        for value in (-1, 65535, 1024, 0, 1023):
            sample.write_text(str(value))
            valid = 0 <= value <= 1023
            result = await self.invoke("adc.read", {"channel": 0}, valid)
            if valid:
                assert result["raw"] == value
            else:
                assert result["message"] == "ADC read failed"
        sample.unlink()
        print("ADC driver error and out-of-range samples rejected; 0 and 1023 preserved")

    async def health(self):
        original = self.ws
        for extra, size in (
            ({}, 101),
            ({"channelOrder": [f"example-{i}" for i in range(100)]}, 1408),
            ({"channelLabels": {"test": "x" * 5200}}, 5329),
        ):
            payload = {"ok": True, "ts": 100, "durationMs": 1, "channels": {}, **extra}
            event = encode({"type": "event", "event": "health", "payload": payload, "seq": 7})
            assert len(event) == size
            await original.send([event[:50], event[50:]])
            assert (await self.invoke("device.status"))["network"]["status"] == "satisfied"
            assert not original.closed and original is self.ws and self.pending.empty()
            print("health + status on same TLS session:", size, "bytes")

        # The event discriminator need not precede the payload on the wire.
        message = encode(
            {"payload": {"items": ["x" * 1024] * 110}, "event": "health", "type": "event"}
        )
        await original.send([message[:1], message[1:70000], message[70000:]])
        await self.invoke("device.info")
        assert not original.closed and original is self.ws

    async def oversized_invocation(self):
        # Same shape as the health stressor except for the envelope. Never
        # ignore a command or dispatch one with its arguments truncated.
        await self.ws.send(
            encode(
                {
                    "payload": {"command": "gpio.write", "paramsJSON": "x" * 5200},
                    "event": "node.invoke.request",
                    "type": "event",
                }
            )
        )
        await asyncio.wait_for(self.ws.wait_closed(), 3)
        assert self.ws.close_code == 1006
        await self.handshake(False)
        assert (await self.invoke("gpio.read", {"pin": 2}))["level"] == 1

    async def run(self, *, reject_operator):
        await self.start()
        await self.provision()
        await self.reject_impostor(False)
        await self.setup()
        await self.handshake(True, wrong=reject_operator)
        if reject_operator:
            await self.command("status")
            state = await self.wait("OC status id=")
            assert "connected=0 saved=0" in state
            cache = (self.root / "fixture-nvs").read_bytes()
            assert self.token.encode() not in cache and b"not-a-node" not in cache
            print("rejected operator handoff; neither credential persisted")
            return

        info = await self.invoke("device.info")
        assert info["modelIdentifier"] == "esp8266" and info["appVersion"].startswith("1.4.1")
        print(
            "reported device:",
            info.get("deviceName"),
            info["modelIdentifier"],
            info["appVersion"],
            flush=True,
        )
        assert (await self.invoke("device.status"))["network"]["status"] == "satisfied"
        assert (await self.invoke("wifi.status"))["connected"]
        await self.rejected_wifi_update()
        await self.adc_samples()
        assert (await self.invoke("adc.read", {"channel": 0})) == {
            "unit": 1,
            "channel": 0,
            "raw": 518,
        }
        await self.invoke("gpio.write", {"pin": 2, "level": 1}, False)
        assert (await self.invoke("gpio.mode", {"pin": 2, "mode": "input_output"}))[
            "mode"
        ] == "input_output"
        for level in [1, 0, True]:
            assert (await self.invoke("gpio.write", {"pin": 2, "level": level}))["level"] == int(
                level
            )
            assert (await self.invoke("gpio.read", {"pin": 2}))["level"] == int(level)
        for pin in [-1, 0, 1, 3, 6, 7, 8, 9, 10, 11, 15, 17, 1000, 2.4, "2", None, False]:
            await self.invoke("gpio.mode", {"pin": pin, "mode": "output"}, False)
        for params in [
            {"pin": 2, "level": 2},
            {"pin": 2, "level": -1},
            {"pin": 2, "level": 0.2},
            '{"pin":02,"level":0}',
            '{"pin":2.00000000000000001,"level":0}',
            '{"pin":2,"level":1e-400}',
            '{"pin":2,"level":0.}',
            '{"pin":2,"pin":4,"level":1}',
            '{"pin":2,"level":0} junk',
        ]:
            await self.invoke("gpio.write", params, False)
        for arg in [
            {"pin": 2, "mode": "input", "pullDown": True},
            {"pin": 16, "mode": "output", "pullUp": True},
            {"pin": 2, "mode": "input", "pullUp": "yes"},
        ]:
            await self.invoke("gpio.mode", arg, False)
        for arg in [
            '{"channel":1e-400}',
            {},
            {"channel": None},
            {"channel": -1},
            {"channel": 1},
            {"channel": 0.5},
            {"channel": False},
        ]:
            await self.invoke("adc.read", arg, False)
        await self.invoke("system.run", {}, False)
        assert (await self.invoke("gpio.read", {"pin": 2}))["level"] == 1
        await self.invoke("gpio.mode", {"pin": 2, "mode": "input", "pullUp": True})
        await self.invoke("gpio.write", {"pin": 2, "level": 0}, False)
        print(
            "all 7 RPCs; invalid pin, pull, level, duplicate key, ADC and unregistered command tests passed",
            flush=True,
        )
        await self.health()
        await self.ws.close(code=1000, reason="complete")
        assert self.ws.close_code == 1000 and self.ws.close_reason == "complete"
        print("normal close acknowledged with matching code and reason")
        await self.handshake(False)
        await self.oversized_invocation()
        await self.invoke("device.status")
        await self.reject_impostor(True)
        await self.handshake(False)
        await self.invoke("device.info")
        await self.invoke("gpio.write", {"pin": 2, "level": 0}, False)
        print(
            "dropped socket reconnected and simulated reboot restored exact ID and node-only token;",
            self.calls,
            "RPCs",
            flush=True,
        )


async def exercise(*, reject_operator):
    # The production client requires an RFC 1918 address. test_loopback() in
    # mock.c checks this synthetic peer and routes it to the loopback socket.
    gateway = socket.inet_ntoa(bytes((10, 23, 0, 1)))
    with tempfile.TemporaryDirectory() as root:
        b = Bench(root)
        b.der = certificate(b.root, "server.pem", gateway)
        certificate(b.root, "other.pem", gateway)
        b.other_ip = certificate(b.root, "other-ip.pem", "192.0.2.3")
        b.tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        b.tls.minimum_version = ssl.TLSVersion.TLSv1_3
        b.tls.load_cert_chain(b.root / "server.pem")
        async with websockets.serve(
            b.handle,
            "127.0.0.1",
            0,
            ssl=b.tls,
            compression=None,
            ping_interval=None,
            close_timeout=0.5,
        ) as server:
            b.url = f"wss://{gateway}:{server.sockets[0].getsockname()[1]}"
            try:
                await b.run(reject_operator=reject_operator)
            finally:
                await b.stop()


async def main():
    await exercise(reject_operator=False)
    await exercise(reject_operator=True)


if __name__ == "__main__":
    asyncio.run(main())
