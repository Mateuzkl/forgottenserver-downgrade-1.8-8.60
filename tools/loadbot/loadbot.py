#!/usr/bin/env python3
"""Minimal protocol 8.60 load client for LOCAL test servers only.

Logs N characters in, then keeps each one walking in random directions,
talking now and then and answering pings, so the server runs real player
work: movement, spectators, packet fan-out, monster targeting/pathfinding and
combat when monsters are around. Incoming traffic is read and discarded
without decrypting it, so almost all CPU stays in the server.

Accounts must already exist (see tools/loadbot/README.md). Never point this at
a server you do not own.

Example:
  python3 tools/loadbot/loadbot.py --host 127.0.0.1 --port 7172 \
      --account-prefix loadbot --char-prefix Loadbot --count 200 --duration 120
"""

import argparse
import asyncio
import os
import random
import struct
import subprocess
import sys
import time
import zlib

DELTA = 0x9E3779B9
MASK = 0xFFFFFFFF
# Resource-safe upper bound for one workstation run; raise it with --allow-large.
MAX_BOTS = 1000
# A complete packet (or a write) must make progress within this many seconds, so a
# stalled server ends the run with a measured failure instead of hanging it.
IO_TIMEOUT_S = 30
# Game opcodes of the first server packet: accepted session vs. refused login.
OP_LOGIN_OK = 0x0A
OP_DISCONNECT = 0x14
OP_WAITING_LIST = 0x16


def xtea_encrypt(data: bytes, key: tuple) -> bytes:
    out = bytearray()
    for offset in range(0, len(data), 8):
        v0, v1 = struct.unpack_from("<II", data, offset)
        total = 0
        for _ in range(32):
            v0 = (v0 + ((((v1 << 4) ^ (v1 >> 5)) + v1) ^ (total + key[total & 3]))) & MASK
            total = (total + DELTA) & MASK
            v1 = (v1 + ((((v0 << 4) ^ (v0 >> 5)) + v0) ^ (total + key[(total >> 11) & 3]))) & MASK
        out += struct.pack("<II", v0, v1)
    return bytes(out)


def xtea_decrypt(data: bytes, key: tuple) -> bytes:
    out = bytearray()
    for offset in range(0, len(data) - len(data) % 8, 8):
        v0, v1 = struct.unpack_from("<II", data, offset)
        total = (DELTA * 32) & MASK
        for _ in range(32):
            v1 = (v1 - ((((v0 << 4) ^ (v0 >> 5)) + v0) ^ (total + key[(total >> 11) & 3]))) & MASK
            total = (total - DELTA) & MASK
            v0 = (v0 - ((((v1 << 4) ^ (v1 >> 5)) + v1) ^ (total + key[total & 3]))) & MASK
        out += struct.pack("<II", v0, v1)
    return bytes(out)


def first_game_opcode(body: bytes, key: tuple):
    """Opcode of the first message in an encrypted server packet body, or None.

    The body is [u32 adler32]? [xtea([u16 inner length][opcode]...)]; the checksum is
    optional on the wire, so both layouts are tried (the adler32 decides)."""
    candidates = []
    if len(body) >= 12 and struct.unpack_from("<I", body)[0] == zlib.adler32(body[4:]) & MASK:
        candidates.append(body[4:])
    candidates.append(body)
    for payload in candidates:
        if len(payload) < 8 or len(payload) % 8:
            continue
        plain = xtea_decrypt(payload, key)
        inner = struct.unpack_from("<H", plain)[0]
        if 1 <= inner <= len(plain) - 2:
            return plain[2]
    return None


def load_modulus(pem_path: str) -> int:
    text = subprocess.run(["openssl", "rsa", "-in", pem_path, "-noout", "-modulus"], check=True,
                          capture_output=True, text=True).stdout
    return int(text.strip().split("=", 1)[1], 16)


def ot_string(value: str) -> bytes:
    raw = value.encode("latin-1")
    return struct.pack("<H", len(raw)) + raw


def frame(body: bytes) -> bytes:
    """[u16 length][u32 adler32][body]"""
    return struct.pack("<HI", len(body) + 4, zlib.adler32(body) & MASK) + body


class Stats:
    def __init__(self):
        self.logins = 0
        self.login_failures = 0
        self.login_refused = 0  # subset of login_failures: the server answered with a refusal
        self.disconnects = 0
        self.stalls = 0  # subset of disconnects: no data for 2 * IO_TIMEOUT_S
        self.login_ms = []
        self.sent = 0
        self.received_bytes = 0


class Bot:
    WALK = (0x65, 0x66, 0x67, 0x68)  # north, east, south, west

    def __init__(self, args, index, modulus, stats):
        self.args = args
        self.account = f"{args.account_prefix}{index}"
        self.character = f"{args.char_prefix}{index}"
        self.password = args.password
        self.modulus = modulus
        self.stats = stats
        self.key = tuple(random.getrandbits(32) for _ in range(4))
        self.rng = random.Random(index)

    async def send_encrypted(self, writer, payload: bytes):
        inner = struct.pack("<H", len(payload)) + payload
        inner += b"\x00" * ((8 - len(inner) % 8) % 8)
        writer.write(frame(xtea_encrypt(inner, self.key)))
        await asyncio.wait_for(writer.drain(), timeout=IO_TIMEOUT_S)
        self.stats.sent += 1

    @staticmethod
    async def read_packet(reader, timeout=IO_TIMEOUT_S) -> bytes:
        """One whole packet body; header and body together are bounded by the timeout."""
        async def whole():
            header = await reader.readexactly(2)
            return await reader.readexactly(struct.unpack("<H", header)[0])
        return await asyncio.wait_for(whole(), timeout=timeout)

    async def run(self, deadline: float):
        started = time.monotonic()
        try:
            reader, writer = await asyncio.wait_for(
                asyncio.open_connection(self.args.host, self.args.port), timeout=15)
        except (OSError, asyncio.TimeoutError):
            self.stats.login_failures += 1
            return
        logged_in = False  # this bot's own login, never another bot's
        try:
            # Challenge: [u16 len][u32 adler][u16 inner][0x1F][u32 timestamp][u8 random]
            body = await self.read_packet(reader, timeout=15)
            if len(body) < 12:
                self.stats.login_failures += 1
                return
            _, _inner, opcode, timestamp, rand = struct.unpack("<IHBIB", body[:12])
            if opcode != 0x1F:
                self.stats.login_failures += 1
                return

            block = (b"\x00" + struct.pack("<4I", *self.key) + b"\x00" + ot_string(self.account) +
                     ot_string(self.character) + ot_string(self.password) + struct.pack("<IB", timestamp, rand))
            block += os.urandom(128 - len(block))
            encrypted = pow(int.from_bytes(block, "big"), 65537, self.modulus).to_bytes(128, "big")
            writer.write(frame(b"\x0A" + struct.pack("<HH", 2, 860) + encrypted))
            await asyncio.wait_for(writer.drain(), timeout=IO_TIMEOUT_S)

            # Only a first game packet that decrypts to the login opcode is a login. A
            # refused login (disconnect message, waiting list) is also an encrypted
            # packet, so its mere arrival proves nothing.
            first = await self.read_packet(reader)
            opcode = first_game_opcode(first, self.key)
            if opcode != OP_LOGIN_OK:
                self.stats.login_failures += 1
                if opcode in (OP_DISCONNECT, OP_WAITING_LIST):
                    self.stats.login_refused += 1
                return
            logged_in = True
            self.stats.logins += 1
            self.stats.login_ms.append((time.monotonic() - started) * 1000)

            async def drain_incoming():
                while True:
                    # The server pings idle clients, so silence this long is a stall.
                    chunk = await asyncio.wait_for(reader.read(65536), timeout=2 * IO_TIMEOUT_S)
                    if not chunk:
                        raise ConnectionResetError
                    self.stats.received_bytes += len(chunk)

            async def act():
                last_ping = time.monotonic()
                while time.monotonic() < deadline:
                    await asyncio.sleep(self.args.step_ms / 1000 * self.rng.uniform(0.8, 1.2))
                    roll = self.rng.random()
                    if roll < self.args.say_chance:
                        await self.send_encrypted(writer, b"\x96\x01" + ot_string("hi"))
                    else:
                        await self.send_encrypted(writer, bytes([self.rng.choice(self.WALK)]))
                    if time.monotonic() - last_ping > 5:
                        await self.send_encrypted(writer, b"\x1E")
                        last_ping = time.monotonic()
                await self.send_encrypted(writer, b"\x14")  # logout

            drainer = asyncio.create_task(drain_incoming())
            actor = asyncio.create_task(act())
            done, pending = await asyncio.wait({drainer, actor}, return_when=asyncio.FIRST_COMPLETED)
            for task in pending:
                task.cancel()
            await asyncio.gather(*pending, return_exceptions=True)
            # A failed send ends the actor with an exception (asyncio.wait never raises it);
            # the drainer ending before the deadline is the server closing on us.
            actor_failed = actor in done and actor.exception() is not None
            drainer_ended = drainer in done and time.monotonic() < deadline
            if actor_failed or drainer_ended:
                self.stats.disconnects += 1
            if drainer in done and isinstance(drainer.exception(), asyncio.TimeoutError):
                self.stats.stalls += 1
        except (OSError, asyncio.IncompleteReadError, asyncio.TimeoutError, ConnectionResetError, struct.error):
            # Before this bot's own login: a failed login. After it: a lost session.
            if logged_in:
                self.stats.disconnects += 1
            else:
                self.stats.login_failures += 1
        finally:
            writer.close()


def percentile(values, p):
    if not values:
        return 0.0
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, max(0, int(round(p * (len(ordered) - 1)))))]


async def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=7172)
    parser.add_argument("--key", default="key.pem", help="server RSA private key (only the modulus is used)")
    parser.add_argument("--account-prefix", default="loadbot")
    parser.add_argument("--char-prefix", default="Loadbot")
    parser.add_argument("--password", default="loadbot")
    parser.add_argument("--first", type=int, default=1)
    parser.add_argument("--count", type=int, default=50)
    parser.add_argument("--duration", type=float, default=60.0, help="seconds after the last login")
    parser.add_argument("--ramp", type=float, default=20.0, help="seconds to spread the logins over")
    parser.add_argument("--step-ms", type=float, default=600.0, help="mean time between actions per bot")
    parser.add_argument("--say-chance", type=float, default=0.02)
    parser.add_argument("--allow-large", action="store_true", help=f"allow more than {MAX_BOTS} bots")
    args = parser.parse_args()
    if args.count < 1 or (args.count > MAX_BOTS and not args.allow_large):
        parser.error(f"--count must be between 1 and {MAX_BOTS} (use --allow-large deliberately)")
    if args.duration <= 0 or args.ramp < 0 or args.step_ms <= 0:
        parser.error("--duration and --step-ms must be positive, --ramp not negative")

    modulus = load_modulus(args.key)
    stats = Stats()
    bots = [Bot(args, i, modulus, stats) for i in range(args.first, args.first + args.count)]
    deadline = time.monotonic() + args.ramp + args.duration

    async def start(bot, delay):
        await asyncio.sleep(delay)
        await bot.run(deadline)

    began = time.monotonic()
    await asyncio.gather(*(start(bot, args.ramp * i / max(1, len(bots))) for i, bot in enumerate(bots)))
    elapsed = time.monotonic() - began
    print(f"bots={len(bots)} logins={stats.logins} login_failures={stats.login_failures} "
          f"login_refused={stats.login_refused} disconnects={stats.disconnects} stalls={stats.stalls} "
          f"packets_sent={stats.sent} "
          f"received_mb={stats.received_bytes / 1e6:.1f} elapsed_s={elapsed:.1f}")
    print(f"login_ms p50={percentile(stats.login_ms, .5):.1f} p95={percentile(stats.login_ms, .95):.1f} "
          f"max={percentile(stats.login_ms, 1):.1f}")
    # Success only when every bot logged in and kept its session to the end.
    return 0 if stats.logins == len(bots) and stats.disconnects == 0 else 1


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
