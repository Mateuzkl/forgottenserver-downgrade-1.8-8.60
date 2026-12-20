#!/usr/bin/env python3
"""Walk timing probe for protocol 8.60 (test servers and accounts you own).

Logs one character in and walks it back and forth, then reports, step by step,
when the step was sent, when the server confirmed it (creature move 0x6D with the
exact old and new position), and how long the client would have stood still
waiting for that confirmation.

Modes:
  client     behave like OTClient/AstraClient and the CIP client: a step is sent
             only when the previous local step animation is over AND the server
             confirmed the previous step (one predicted step at most).
  calibrate  send the next step as soon as the previous one is confirmed; on a
             fast link the confirmations then arrive at the server's real step
             cadence, which measures the server step duration.

Example:
  python3 tools/loadbot/walkprobe.py --key key.pem --account walk1 --password x \
      --character Walker --step-ms 183 --pattern E,E,E,E,W,W,W,W --steps 80 --json out.json
"""

import argparse
import asyncio
import json
import os
import random
import statistics
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from loadbot import frame, load_modulus, ot_string, xtea_decrypt, xtea_encrypt  # noqa: E402

DIRS = {  # opcode, dx, dy
    "N": (0x65, 0, -1), "E": (0x66, 1, 0), "S": (0x67, 0, 1), "W": (0x68, -1, 0),
    "NE": (0x6A, 1, -1), "SE": (0x6B, 1, 1), "SW": (0x6C, -1, 1), "NW": (0x6D, -1, -1),
}
OP_CANCEL_WALK = 0xB5
OP_TEXT_MESSAGE = 0xB4


def pos_bytes(p):
    return struct.pack("<HHB", *p)


class Probe:
    def __init__(self, args):
        self.args = args
        self.key = tuple(random.getrandbits(32) for _ in range(4))
        self.modulus = load_modulus(args.key)
        self.packets = asyncio.Queue()
        self.pos = None

    async def send(self, writer, payload: bytes):
        inner = struct.pack("<H", len(payload)) + payload
        inner += b"\x00" * ((8 - len(inner) % 8) % 8)
        writer.write(frame(xtea_encrypt(inner, self.key)))
        await writer.drain()

    @staticmethod
    async def read_raw(reader):
        header = await reader.readexactly(2)
        return await reader.readexactly(struct.unpack("<H", header)[0])

    def decrypt(self, body):
        plain = xtea_decrypt(body[4:], self.key)
        size = struct.unpack("<H", plain[:2])[0]
        return plain[2:2 + size]

    async def reader_task(self, reader):
        while True:
            body = await self.read_raw(reader)
            await self.packets.put((time.monotonic(), self.decrypt(body)))

    @staticmethod
    def is_cancel_walk(data):
        """A refused step: 0xB5 + direction as the first message, or right after the
        0xB4 text message (type, u16 length, text) that explains the refusal."""
        def cancel_at(i):
            return len(data) >= i + 2 and data[i] == OP_CANCEL_WALK and data[i + 1] < 8
        if cancel_at(0):
            return True
        if len(data) >= 4 and data[0] == OP_TEXT_MESSAGE:
            return cancel_at(4 + struct.unpack_from("<H", data, 2)[0])
        return False

    async def wait_confirm(self, old, new, timeout):
        """Time of the packet holding 0x6D old ?? new, or None on cancel/timeout."""
        sig_a = b"\x6D" + pos_bytes(old)
        sig_b = pos_bytes(new)
        end = time.monotonic() + timeout
        while True:
            left = end - time.monotonic()
            if left <= 0:
                return None, "timeout"
            try:
                t, data = await asyncio.wait_for(self.packets.get(), timeout=left)
            except asyncio.TimeoutError:
                return None, "timeout"
            i = data.find(sig_a)
            while i >= 0:
                if data[i + 7:i + 12] == sig_b:
                    return t, "ok"
                i = data.find(sig_a, i + 1)
            if self.is_cancel_walk(data):
                self.last_unmatched = data
                return t, "cancel"
            self.last_unmatched = data

    async def run(self):
        a = self.args
        reader, writer = await asyncio.open_connection(a.host, a.port)
        # TCP_NODELAY like the real clients
        sock = writer.get_extra_info("socket")
        import socket
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

        body = await self.read_raw(reader)
        _, _inner, opcode, timestamp, rnd = struct.unpack("<IHBIB", body[:12])
        assert opcode == 0x1F, "no challenge"
        block = (b"\x00" + struct.pack("<4I", *self.key) + b"\x00" + ot_string(a.account) +
                 ot_string(a.character) + ot_string(a.password) + struct.pack("<IB", timestamp, rnd))
        block += os.urandom(128 - len(block))
        enc = pow(int.from_bytes(block, "big"), 65537, self.modulus).to_bytes(128, "big")
        t_login = time.monotonic()
        writer.write(frame(b"\x0A" + struct.pack("<HH", 2, 860) + enc))
        await writer.drain()

        # Login packet: 0x0A u32 id, u16 beat, u8 reportBugs, then 0x64 x y z (map description)
        while self.pos is None:
            data = self.decrypt(await self.read_raw(reader))
            if data[:1] == b"\x14":
                # 0x14 carries the reason as a u16-length string
                size = struct.unpack_from("<H", data, 1)[0] if len(data) >= 3 else 0
                raise SystemExit("login refused: " + data[3:3 + size].decode("latin1", "replace"))
            # the login message (8 bytes) is followed by the map description of the player
            if data[:1] == b"\x0A" and data[8:9] == b"\x64":
                self.pos = struct.unpack("<HHB", data[9:14])
            elif data[:1] == b"\x64":
                self.pos = struct.unpack("<HHB", data[1:6])
        login_ms = (time.monotonic() - t_login) * 1000
        print(f"start position {self.pos}", file=sys.stderr)
        rtask = asyncio.create_task(self.reader_task(reader))

        async def keepalive():
            # Only a client 0x1E refreshes the server's last pong; without it a long
            # run is logged out after the vocation's noPongKickTime.
            while True:
                await asyncio.sleep(5)
                await self.send(writer, b"\x1E")

        ptask = asyncio.create_task(keepalive())
        await asyncio.sleep(a.settle)
        while not self.packets.empty():
            self.packets.get_nowait()

        pattern = [d.strip().upper() for d in a.pattern.split(",")]
        steps = []
        local_end = time.monotonic()  # when the local walk animation of the last step ends
        last_confirm = time.monotonic()
        for n in range(a.steps):
            d = pattern[n % len(pattern)]
            op, dx, dy = DIRS[d]
            diagonal = dx != 0 and dy != 0
            pred = a.step_ms * (a.diagonal_factor if diagonal else 1) / 1000
            if a.mode == "client":
                # next step only when the local animation ended and the last step was confirmed
                target = max(local_end - a.tail_tolerance_ms / 1000, last_confirm)
                delay = target - time.monotonic()
                if delay > 0:
                    await asyncio.sleep(delay)
            t_send = time.monotonic()
            old = self.pos
            new = (old[0] + dx, old[1] + dy, old[2])
            await self.send(writer, bytes([op]))
            t_conf, state = await self.wait_confirm(old, new, a.timeout)
            if state != "ok":
                steps.append({"n": n, "dir": d, "send": t_send, "state": state})
                last = getattr(self, "last_unmatched", b"")
                print(f"step {n} {d} from {old}: {state}; last packet {last[:40].hex()}", file=sys.stderr)
                break
            self.pos = new
            # waiting time the client spends standing still: the animation of this
            # step ends at t_send + pred; the next step can only start after t_conf.
            stall = max(0.0, t_conf - (t_send + pred))
            steps.append({"n": n, "dir": d, "diag": diagonal, "send": t_send, "confirm": t_conf,
                          "ack_ms": (t_conf - t_send) * 1000, "pred_ms": pred * 1000,
                          "stall_ms": stall * 1000})
            local_end = t_send + pred
            last_confirm = t_conf
        ptask.cancel()
        await self.send(writer, b"\x14")
        # let the server finish the logout before the next run logs in on the same tile
        try:
            await asyncio.wait_for(rtask, timeout=5)
        except (asyncio.TimeoutError, asyncio.IncompleteReadError, ConnectionError):
            pass
        rtask.cancel()
        writer.close()
        return login_ms, steps


def summarize(steps, a):
    ok = [s for s in steps if "confirm" in s]
    res = {"mode": a.mode, "step_ms": a.step_ms, "steps_ok": len(ok), "steps_total": a.steps,
           "failed": [s for s in steps if "confirm" not in s]}
    if len(ok) < 3:
        return res
    ack = [s["ack_ms"] for s in ok]
    stall = [s["stall_ms"] for s in ok]
    conf_iv = [(ok[i]["confirm"] - ok[i - 1]["confirm"]) * 1000 for i in range(1, len(ok))
               if ok[i]["diag"] == ok[i - 1]["diag"]]
    send_iv = [(ok[i]["send"] - ok[i - 1]["send"]) * 1000 for i in range(1, len(ok))]
    q = lambda v, p: sorted(v)[min(len(v) - 1, int(round(p / 100 * (len(v) - 1))))]
    res.update({
        "ack_ms": {"p50": q(ack, 50), "p95": q(ack, 95), "max": max(ack)},
        "stall_ms": {"mean": statistics.mean(stall), "p50": q(stall, 50), "p95": q(stall, 95),
                     "steps_with_stall": sum(1 for s in stall if s > 0.5)},
        "send_interval_ms": {"p50": q(send_iv, 50), "mean": statistics.mean(send_iv)},
        # intervals only between steps of the same kind; a pattern that alternates
        # orthogonal and diagonal steps has none
        "confirm_interval_ms": None if not conf_iv else {
            "p50": q(conf_iv, 50), "mean": statistics.mean(conf_iv),
            "stdev": statistics.pstdev(conf_iv), "min": min(conf_iv), "max": max(conf_iv)},
        "effective_speed_ratio": a.step_ms / statistics.mean(
            [(ok[i]["send"] - ok[i - 1]["send"]) * 1000 / (a.diagonal_factor if ok[i - 1]["diag"] else 1)
             for i in range(1, len(ok))]),
    })
    return res


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=7172)
    p.add_argument("--key", required=True)
    p.add_argument("--account", required=True)
    p.add_argument("--password", required=True)
    p.add_argument("--character", required=True)
    p.add_argument("--mode", choices=("client", "calibrate"), default="client")
    p.add_argument("--step-ms", type=float, required=True,
                   help="client-side step duration of an orthogonal step: 1000*groundSpeed/speed")
    p.add_argument("--diagonal-factor", type=float, default=3.0,
                   help="client diagonal multiplier (OTClient/CIP use 3 for 8.60)")
    p.add_argument("--tail-tolerance-ms", type=float, default=0.0,
                   help="AstraClient lets the next step start this many ms before the animation ends")
    p.add_argument("--pattern", default="E,W",
                   help="directions repeated in order; E,W returns to the start tile every two steps")
    p.add_argument("--steps", type=int, default=80)
    p.add_argument("--settle", type=float, default=1.5)
    p.add_argument("--timeout", type=float, default=3.0)
    p.add_argument("--json")
    a = p.parse_args()
    # A relogin while the server still saves the previous logout is closed: retry.
    for attempt in range(8):
        try:
            login_ms, steps = asyncio.run(Probe(a).run())
            break
        except (asyncio.IncompleteReadError, ConnectionError) as e:
            print(f"login attempt {attempt + 1} closed ({e!r}), retrying", file=sys.stderr)
            time.sleep(2)
    else:
        raise SystemExit("could not log in")
    res = summarize(steps, a)
    res["login_ms"] = login_ms
    print(json.dumps({k: v for k, v in res.items() if k != "failed"}, indent=1))
    if a.json:
        with open(a.json, "w") as f:
            json.dump({"summary": res, "steps": steps}, f)
    return 0 if res["steps_ok"] == a.steps else 1


if __name__ == "__main__":
    sys.exit(main())
