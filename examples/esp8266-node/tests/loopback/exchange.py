#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""End-to-end stock node verification using loopback and disposable keys."""

import asyncio
import base64
import hashlib
import json
import os
import pathlib
import secrets
import socket
import tempfile
import time

import websockets
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey


def b64(value):
    return base64.urlsafe_b64encode(value).decode().rstrip("=")


def raw(value):
    return base64.urlsafe_b64decode(value + "=" * (-len(value) % 4))


def encode(obj):
    return json.dumps(obj, separators=(",", ":"), ensure_ascii=False)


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

    async def setup(self):
        code = b64(encode({"url": self.url, "bootstrapToken": self.boot}).encode())
        await self.command("gateway setup-code " + code)
        await self.wait("OC ok")

    async def receive(self):
        return json.loads(await asyncio.wait_for(self.ws.recv(), 3))

    async def handshake(self, first, wrong=False):
        self.ws = await asyncio.wait_for(self.pending.get(), 5)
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

    async def run(self, *, reject_operator):
        await self.start()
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
        await self.ws.close()
        await self.handshake(False)
        await self.invoke("device.status")
        await self.command("reboot")
        assert await asyncio.wait_for(self.process.wait(), 3) == 0
        await self.start()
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
        async with websockets.serve(
            b.handle, "127.0.0.1", 0, compression=None, ping_interval=None, close_timeout=0.3
        ) as server:
            b.url = f"ws://{gateway}:{server.sockets[0].getsockname()[1]}"
            try:
                await b.run(reject_operator=reject_operator)
            finally:
                await b.stop()


async def main():
    await exercise(reject_operator=False)
    await exercise(reject_operator=True)


if __name__ == "__main__":
    asyncio.run(main())
