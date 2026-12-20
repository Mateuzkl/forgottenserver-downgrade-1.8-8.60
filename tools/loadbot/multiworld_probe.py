#!/usr/bin/env python3
"""Multi-world probe for protocol 8.60 (local test servers only).

charlist: logs in to the login service and prints the character list as JSON:
          [{"name", "world", "ip", "port"}, ...] (the classic 0x64 list).
game:     logs a character in on a game port and prints "OK" or "REFUSED: <text>".
          --hold S keeps the session S seconds; --say "a|b|c" says each line (one per
          second, e.g. to talk to the Account Manager); --look "Name|Name" reports which
          of these creature names the client received. With these options the extra
          lines "SEEN: ...", "HEARD: ..." follow "OK".
"""
import argparse
import asyncio
import json
import os
import random
import socket
import struct
import sys

sys.path.insert(0, sys.argv.pop(1))  # directory of loadbot.py
from loadbot import frame, load_modulus, ot_string, xtea_decrypt, xtea_encrypt  # noqa: E402


async def read_raw(reader, timeout=15):
    header = await asyncio.wait_for(reader.readexactly(2), timeout)
    return await asyncio.wait_for(reader.readexactly(struct.unpack("<H", header)[0]), timeout)


def decrypt(body, key):
    plain = xtea_decrypt(body[4:], key)
    size = struct.unpack("<H", plain[:2])[0]
    return plain[2:2 + size]


def rsa(block, modulus):
    block += os.urandom(128 - len(block))
    return pow(int.from_bytes(block, "big"), 65537, modulus).to_bytes(128, "big")


def send_game(writer, key, payload):
    inner = struct.pack("<H", len(payload)) + payload
    inner += b"\x00" * ((8 - len(inner) % 8) % 8)
    writer.write(frame(xtea_encrypt(inner, key)))


_pending_reads = {}


async def collect(reader, key, seconds, sink):
    """Decrypts every message received for `seconds` into sink (a bytearray).

    A message still arriving when the window ends is not dropped: its read goes on,
    and the next call for this reader finishes it, so the framing stays in step."""
    loop = asyncio.get_running_loop()
    end = loop.time() + seconds
    while True:
        left = end - loop.time()
        if left <= 0:
            return
        task = _pending_reads.get(id(reader))
        if task is None:
            task = _pending_reads[id(reader)] = asyncio.ensure_future(read_raw(reader, timeout=None))
            # A read still pending when the connection closes ends in an error nobody awaits.
            task.add_done_callback(lambda t: t.cancelled() or t.exception())
        done, _ = await asyncio.wait({task}, timeout=left)
        if not done:
            return
        del _pending_reads[id(reader)]
        try:
            sink += decrypt(task.result(), key)
        except asyncio.IncompleteReadError:
            return


def text_messages(data):
    """Server text messages (0xB4 type string) found in the received bytes."""
    found, i = [], 0
    while True:
        i = data.find(b"\xB4", i)
        if i < 0 or i + 4 > len(data):
            return found
        size = struct.unpack_from("<H", data, i + 2)[0]
        raw = data[i + 4:i + 4 + size]
        if 0 < size < 1024 and len(raw) == size and raw.startswith(b"Account Manager"):
            found.append(raw.decode("latin1"))
            i += 4 + size
        else:
            i += 1


def read_string(data, i):
    size = struct.unpack_from("<H", data, i)[0]
    return data[i + 2:i + 2 + size].decode("latin1"), i + 2 + size


async def charlist(a, modulus):
    key = tuple(random.getrandbits(32) for _ in range(4))
    reader, writer = await asyncio.open_connection(a.host, a.port)
    block = b"\x00" + struct.pack("<4I", *key) + ot_string(a.account) + ot_string(a.password)
    writer.write(frame(b"\x01" + struct.pack("<HH", 2, 860) + b"\x00" * 12 + rsa(block, modulus)))
    await writer.drain()
    data = decrypt(await read_raw(reader), key)
    writer.close()
    i, chars = 0, []
    while i < len(data):
        op = data[i]
        i += 1
        if op == 0x0A:  # error
            text, i = read_string(data, i)
            print(json.dumps({"error": text}))
            return
        if op == 0x14:  # motd
            _, i = read_string(data, i)
        elif op == 0x64:
            count = data[i]
            i += 1
            for _ in range(count):
                name, i = read_string(data, i)
                world, i = read_string(data, i)
                ip = socket.inet_ntoa(data[i:i + 4])
                port = struct.unpack_from("<H", data, i + 4)[0]
                i += 6
                chars.append({"name": name, "world": world, "ip": ip, "port": port})
            break
        else:
            raise SystemExit(f"unexpected opcode 0x{op:02X}")
    print(json.dumps(chars))


async def game(a, modulus):
    key = tuple(random.getrandbits(32) for _ in range(4))
    reader, writer = await asyncio.open_connection(a.host, a.port)
    body = await read_raw(reader)
    _, _inner, opcode, timestamp, rnd = struct.unpack("<IHBIB", body[:12])
    assert opcode == 0x1F, "no challenge"
    block = (b"\x00" + struct.pack("<4I", *key) + b"\x00" + ot_string(a.account) +
             ot_string(a.character) + ot_string(a.password) + struct.pack("<IB", timestamp, rnd))
    writer.write(frame(b"\x0A" + struct.pack("<HH", 2, 860) + rsa(block, modulus)))
    await writer.drain()
    # The login packet (0x0A) normally comes first. When the character logs in again right
    # after a logout, the server reuses the session and the stats (0xA0) precede it in the
    # same message, together with the map description: a large first message that is not
    # a refusal (0x14 / 0x16) is a login too.
    data = decrypt(await read_raw(reader), key)
    if (data[:1] == b"\x0A" and len(data) > 8) or (data[:1] not in (b"\x14", b"\x16") and len(data) > 1000):
        print("OK", flush=True)
        if a.hold or a.say or a.look:
            received = bytearray(data)
            for line in [s for s in a.say.split("|") if s]:
                send_game(writer, key, b"\x96\x01" + ot_string(line))  # say
                await writer.drain()
                await collect(reader, key, 1.0, received)
            await collect(reader, key, max(a.hold, 1.0), received)
            if a.look:
                seen = [n for n in a.look.split("|") if n and n.encode("latin1") in received]
                print("SEEN: " + ("|".join(seen) if seen else "-"))
            if a.say:
                print("HEARD: " + " / ".join(text_messages(bytes(received))))
        send_game(writer, key, b"\x14")  # logout
        await writer.drain()
        await asyncio.sleep(1.5)
    elif data[:1] in (b"\x14", b"\x16"):
        text, _ = read_string(data, 1)
        print("REFUSED: " + text.replace("\n", " "))
    else:
        print(f"UNKNOWN 0x{data[0]:02X}")
    writer.close()


def main():
    p = argparse.ArgumentParser()
    p.add_argument("mode", choices=["charlist", "game"])
    p.add_argument("--key", required=True)
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, required=True)
    p.add_argument("--account", required=True)
    p.add_argument("--password", required=True)
    p.add_argument("--character", default="")
    p.add_argument("--hold", type=float, default=0)
    p.add_argument("--say", default="")
    p.add_argument("--look", default="")
    a = p.parse_args()
    modulus = load_modulus(a.key)
    asyncio.run(charlist(a, modulus) if a.mode == "charlist" else game(a, modulus))


if __name__ == "__main__":
    main()
