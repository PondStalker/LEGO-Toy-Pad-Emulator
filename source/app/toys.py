"""Makes LEGO Dimensions toys (NTAG213, 180 bytes) from their number, and the list of toys for the app.

A character's number is stored encrypted with a key made from the chip's serial number; a vehicle or gadget has its number in the
open on page 24 (hex) and a mark on page 26. Serial numbers are made from the toy's name, so the same toy always has the same one."""
import hashlib
import json
import os
import struct

HERE = os.path.dirname(os.path.abspath(__file__))
M = 0xFFFFFFFF
C1 = bytes.fromhex("B7D5D7E6E7BA3CA8D8754768CF23E9FEAA")
PW = bytes.fromhex("286329") + b" Copyright LEGO 2014\xaa\xaa"


def rol(v, n):
    return ((v << n) | (v >> (32 - n))) & M


def mix(key, count):
    s = 0
    for i in range(count):
        s = (struct.unpack_from("<I", key, i * 4)[0] + rol(s, 7) + rol(s, 22) - s) & M
    return s


def key_of(uid):
    k = []
    for n in (3, 4, 5, 6):
        b = bytearray(uid + C1)
        b[n * 4 - 1] = 0xAA
        k.append(mix(bytes(b), n))
    return k


def tea(a, b, k):
    s = 0
    for _ in range(32):
        s = (s + 0x9E3779B9) & M
        a = (a + (((b << 4) + k[0]) ^ (b + s) ^ ((b >> 5) + k[1]))) & M
        b = (b + (((a << 4) + k[2]) ^ (a + s) ^ ((a >> 5) + k[3]))) & M
    return struct.pack("<2I", a, b)


def untea(d, k):
    a, b = struct.unpack("<2I", d)
    s = 0xC6EF3720
    for _ in range(32):
        b = (b - (((a << 4) + k[2]) ^ (a + s) ^ ((a >> 5) + k[3]))) & M
        a = (a - (((b << 4) + k[0]) ^ (b + s) ^ ((b >> 5) + k[1]))) & M
        s = (s - 0x9E3779B9) & M
    return a, b


def uid_of(d):
    return d[:3] + d[4:8]


def serial(key):
    h = hashlib.sha256(b"legopad " + key.encode()).digest()
    return bytes([4]) + h[:5] + bytes([0x80 | h[5] & 1])


def make(number, uid):
    """180 bytes, as on a real toy."""
    d = bytearray(180)
    d[0:3] = uid[:3]
    d[3] = 0x88 ^ uid[0] ^ uid[1] ^ uid[2]
    d[4:8] = uid[3:]
    d[8] = uid[3] ^ uid[4] ^ uid[5] ^ uid[6]
    d[9] = 0x48
    d[0x0C:0x10] = bytes.fromhex("E1101200")
    d[0x10:0x18] = bytes.fromhex("0103A00C340300FE")
    if number < 1000:
        d[0x90:0x98] = tea(number, number, key_of(uid))
    else:
        d[0x90:0x94] = struct.pack("<I", number)
        d[0x98:0x9C] = bytes.fromhex("00010000")
    d[0xA0:0xA4] = bytes.fromhex("000000BD")
    d[0xA4:0xA8] = bytes.fromhex("040000FF")
    d[0xA8:0xAC] = bytes.fromhex("00050000")
    d[0xAC:0xB0] = struct.pack("<I", mix(uid + PW, 8))
    return bytes(d)


def number_of(d):
    """Number on a toy, 0 = none."""
    a, b = untea(d[0x90:0x98], key_of(uid_of(d)))
    if a == b and 0 < a < 1000:
        return a
    n = struct.unpack_from("<I", d, 0x90)[0]
    return n if 1000 <= n < 2000 else 0


def catalog():
    """[{key, id, name, world, kind, file, does}] sorted by name."""
    with open(os.path.join(HERE, "toys.json"), encoding="utf-8") as f:
        out = json.load(f)
    for e in out:
        e["key"] = "%s%d" % ("c" if e["kind"] == "Character" else "v", e["id"])
        e["file"] = e["key"] + ".bin"
    return sorted(out, key=lambda e: (e["name"].lower(), e["id"]))
