#!/usr/bin/env python3
"""A stand-in CLX sender: one deck playing a made-up track, its waveform, and
a Viewer-style leader packet naming that deck.

    python3 tests/fake_clx.py [--deck 2] [--bpm 124] [--host 127.0.0.1] [--port 3650]
"""
import argparse
import hashlib
import math
import socket
import struct
import time


def pack(v):
    if v is None:
        return b"\xc0"
    if v is True or v is False:
        return b"\xc3" if v else b"\xc2"
    if isinstance(v, int):
        return b"\xd3" + struct.pack(">q", v) if v < 0 else b"\xcf" + struct.pack(">Q", v)
    if isinstance(v, float):
        return b"\xcb" + struct.pack(">d", v)
    if isinstance(v, str):
        b = v.encode()
        return b"\xdb" + struct.pack(">I", len(b)) + b
    if isinstance(v, (bytes, bytearray)):
        return b"\xc6" + struct.pack(">I", len(v)) + bytes(v)
    if isinstance(v, dict):
        return b"\xdf" + struct.pack(">I", len(v)) + b"".join(pack(k) + pack(x) for k, x in v.items())
    raise TypeError(type(v))


def rwf(seconds, rate=44100, spp=441):
    length = int(seconds * rate / spp)
    peaks, colors = bytearray(), bytearray()
    for i in range(length):
        t = i * spp / rate
        level = 0.25 + 0.7 * abs(math.sin(t * 0.9)) * (0.6 + 0.4 * math.sin(t * 7.3) ** 2)
        peak = int(min(level, 1.0) * 127)
        peaks += struct.pack("bb", -peak, peak)
        hue = (t / seconds) * 6.0
        colors += bytes(int(255 * (0.5 + 0.5 * math.cos(hue + k * 2.1))) for k in range(3))
    header = struct.pack("<6i", 2, 1, rate, spp, 8, length)
    return header + bytes(peaks) + b"CLRS" + struct.pack("<i", length) + bytes(colors)


def fragments(kind, hash_text, payload, size=1200):
    parts = [payload[i:i + size] for i in range(0, len(payload), size)] or [b""]
    for order, part in enumerate(parts):
        yield b"\x05" + pack({"Type": kind, "Hash": hash_text, "Total": len(payload), "Order": order,
                               "TotalPackets": len(parts), "Data": part})


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=3650)
    ap.add_argument("--deck", type=int, default=2)
    ap.add_argument("--bpm", type=float, default=124.0)
    ap.add_argument("--length", type=float, default=240.0)
    ap.add_argument("--seconds", type=float, default=0, help="stop after this long (0: run until Ctrl-C)")
    a = ap.parse_args()

    title, artist = "CLX Test Tone", "Clockworks"
    track_hash = hashlib.md5(title.encode()).hexdigest().encode()
    wave = pack({"Hash": track_hash, "Data": rwf(a.length), "Replace": False})
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    to = (a.host, a.port)
    start = time.time()
    last_slow = -10.0
    while True:
        now = time.time() - start
        if a.seconds and now > a.seconds:
            break
        pos = now % a.length
        beats = pos * a.bpm / 60.0
        s.sendto(b"\x01" + pack({"Pitch": 1.0, "Position": pos, "Position2": beats / 4.0,
                                 "NormalizedPosition": pos / a.length, "BPM": a.bpm, "Length": a.length,
                                 "Deck": a.deck, "Beat": int(beats) % 4 + 1}), to)
        if now - last_slow >= 2.0:
            last_slow = now
            s.sendto(b"\x02" + pack({"Deck": a.deck, "Title": title, "Artist": artist, "Album": "",
                                     "FilePath": ""}), to)
            leader = pack({"LiveDeck": a.deck, "Position": pos, "Project": "CLX-Vuo test"})
            for packet in fragments("leader", b"\x00" * 32, leader):
                s.sendto(packet, to)
            for packet in fragments("waveform", track_hash, wave):
                s.sendto(packet, to)
                time.sleep(0.0005)
        time.sleep(1 / 60)


if __name__ == "__main__":
    main()
