"""Write a Sony-style PSMF (.pmf) video file from a raw H.264 elementary stream, so the PSP firmware's own
demuxer (sceMpeg) can play it. Layout reproduced from Sony-authored PMF files (480x272 game cutscenes):

- 2048-byte PSMF header, then 2048-byte MPEG-2 program-stream packs, video only (stream 0xE0).
- Fixed GOPs (an IDR every 59 frames). Each GOP starts on a fresh pack holding: system header, a private-stream-2
  (0xBF) packet with the GOP's access-unit table, and a PES with PTS+DTS and a P-STD buffer extension.
  The AU table is what firmware uses to cut the stream into frames: per AU 0x00800000 | size, plus the pack
  offsets (relative to the table's pack) where the first four AUs end.
- Inside a GOP, PES packets fill whole packs (2025 bytes of payload); about every 16 frames a pack's PES carries
  PTS+DTS for the first AU that starts in it. The pack before a GOP start is closed with a padding packet.
- PTS of AU k = 90000 + 3003 k, DTS = PTS - 3003 (29.97 fps, no B-frames).
Input must have access-unit delimiters (x264 aud=1). Usage: pmfmux.py in.h264 out.pmf
"""
import sys

PACK = 2048
FPS_TICKS = 3003
PTS0 = 90000
MUX_RATE = 25000  # 50-byte units: 1.25 MB/s, as in Sony files
SYS_HEADER = bytes.fromhex("000001bb000c80c35180f07fb9e0fbbde308")
STAMP_EVERY = 16


def split_aus(es: bytes):
    starts = []
    j = 0
    while True:
        j = es.find(b"\x00\x00\x00\x01\x09", j)
        if j < 0:
            break
        starts.append(j)
        j += 5
    if not starts or starts[0] != 0:
        raise ValueError("stream must start with an access-unit delimiter (x264 aud=1)")
    starts.append(len(es))
    aus = [es[starts[i]:starts[i + 1]] for i in range(len(starts) - 1)]
    idr = []
    for a in aus:
        k, t = 0, set()
        while True:
            k = a.find(b"\x00\x00\x01", k)
            if k < 0:
                break
            t.add(a[k + 3] & 31)
            k += 3
        idr.append(5 in t)
    return aus, idr


def ts_bytes(prefix: int, v: int) -> bytes:
    return bytes([(prefix << 4) | (((v >> 30) & 7) << 1) | 1, (v >> 22) & 0xFF, (((v >> 15) & 0x7F) << 1) | 1,
                  (v >> 7) & 0xFF, ((v & 0x7F) << 1) | 1])


def pack_header(i: int) -> bytes:
    scr = 86997 - 3003 + i * PACK * 90000 // (MUX_RATE * 50)  # 90 kHz SCR base, ext 0
    b = bytearray(14)
    b[0:4] = b"\x00\x00\x01\xba"
    b[4] = 0x40 | (((scr >> 30) & 7) << 3) | 0x04 | ((scr >> 28) & 3)
    b[5] = (scr >> 20) & 0xFF
    b[6] = (((scr >> 15) & 0x1F) << 3) | 0x04 | ((scr >> 13) & 3)
    b[7] = (scr >> 5) & 0xFF
    b[8] = ((scr & 0x1F) << 3) | 0x04
    b[9] = 0x01  # SCR ext 0 + marker
    b[10:13] = ((MUX_RATE << 2) | 3).to_bytes(3, "big")
    b[13] = 0xF8  # reserved, no stuffing
    return bytes(b)


def pes(payload: bytes, hdr: bytes) -> bytes:
    body = bytes([0x81, hdr[0], len(hdr) - 1]) + hdr[1:] + payload
    return b"\x00\x00\x01\xe0" + len(body).to_bytes(2, "big") + body


def padding(n: int) -> bytes:
    return b"\x00\x00\x01\xbe" + (n - 6).to_bytes(2, "big") + b"\xff" * (n - 6)


def bf_packet(sizes, end_packs) -> bytes:
    n = len(sizes)
    body = bytearray(b"\x01\xe0")
    for e in (end_packs + [0, 0, 0, 0])[:4]:
        body += min(e, 0xFFFF).to_bytes(2, "big")
    body += b"\x00\x00\x00\x00" + (2 + 4 * n).to_bytes(2, "big") + n.to_bytes(2, "big")
    for s in sizes:
        if s >= 1 << 23:
            raise ValueError("access unit too large for the PSMF AU table")
        body += (0x00800000 | s).to_bytes(4, "big")
    return b"\x00\x00\x01\xbf" + len(body).to_bytes(2, "big") + bytes(body)


def mux(es: bytes):
    aus, idr = split_aus(es)
    if not idr[0]:
        raise ValueError("first access unit is not an IDR frame")
    gop_starts = [i for i, f in enumerate(idr) if f] + [len(aus)]
    packs = []
    for g in range(len(gop_starts) - 1):
        a0, a1 = gop_starts[g], gop_starts[g + 1]
        sizes = [len(a) for a in aus[a0:a1]]
        data = b"".join(aus[a0:a1])
        au_start = [0]
        for s in sizes:
            au_start.append(au_start[-1] + s)
        bf_pack = len(packs)
        bf = bf_packet(sizes, [0, 0, 0, 0])  # size is final; offsets patched below
        pos = 0  # bytes of this GOP already written
        next_stamp = STAMP_EVERY
        end_pack_of_au = [None] * len(sizes)
        first = True
        while pos < len(data):
            idx = len(packs)
            room = PACK - 14
            pre = b""
            if first:
                pts = PTS0 + a0 * FPS_TICKS
                hdr = bytes([0xC1]) + ts_bytes(3, pts) + ts_bytes(1, pts - FPS_TICKS) + b"\x1e\x60\xfb"
                pre = SYS_HEADER + bf
            else:
                hdr = bytes([0x00])
                # timestamp this pack if the first AU starting in it is due
                cap = room - 9 - 10
                k = next((i for i in range(len(sizes)) if pos <= au_start[i] < pos + cap), None)
                if k is not None and k >= next_stamp:
                    pts = PTS0 + (a0 + k) * FPS_TICKS
                    hdr = bytes([0xC0]) + ts_bytes(3, pts) + ts_bytes(1, pts - FPS_TICKS)
                    next_stamp = k + STAMP_EVERY
            cap = room - len(pre) - 6 - 3 - (len(hdr) - 1)
            chunk = data[pos:pos + cap]
            body = pre + pes(chunk, hdr)
            gap = room - len(body)
            if gap:
                if gap >= 6:
                    body += padding(gap)
                else:  # too small for a padding packet: PES header stuffing
                    hdr2 = hdr + b"\xff" * gap
                    body = pre + pes(chunk, hdr2)
            assert len(body) == room, (len(body), room)
            packs.append(pack_header(idx) + body)
            for i in range(len(sizes)):
                end = au_start[i + 1] - 1
                if end_pack_of_au[i] is None and pos <= end < pos + len(chunk):
                    end_pack_of_au[i] = idx - bf_pack
            pos += len(chunk)
            first = False
        # patch the AU table with where AUs 1..4 end
        ends = [end_pack_of_au[i] for i in range(min(4, len(sizes)))]  # AUs 0..3, as in Sony files
        bf_new = bf_packet(sizes, ends)
        p = packs[bf_pack]
        o = 14 + len(SYS_HEADER)
        packs[bf_pack] = p[:o] + bf_new + p[o + len(bf_new):]
    return b"".join(packs), len(aus)


def header(stream_len: int, n_aus: int) -> bytes:
    last = PTS0 + n_aus * FPS_TICKS
    h = bytearray(PACK)
    h[0:8] = b"PSMF0015"
    h[8:12] = (0x800).to_bytes(4, "big")
    h[12:16] = stream_len.to_bytes(4, "big")
    end = 0x92  # one stream entry
    h[0x50:0x54] = (end - 0x54).to_bytes(4, "big")
    h[0x54:0x5A] = PTS0.to_bytes(6, "big")
    h[0x5A:0x60] = last.to_bytes(6, "big")
    h[0x60:0x64] = MUX_RATE.to_bytes(4, "big")
    h[0x64:0x68] = (90000).to_bytes(4, "big")
    h[0x68:0x6A] = b"\x02\x01"
    h[0x6A:0x6E] = (end - 0x6E).to_bytes(4, "big")
    h[0x6E:0x74] = PTS0.to_bytes(6, "big")
    h[0x74:0x7A] = last.to_bytes(6, "big")
    h[0x7A:0x7C] = b"\x00\x01"
    h[0x7C:0x80] = (end - 0x80).to_bytes(4, "big")
    h[0x80:0x82] = (1).to_bytes(2, "big")
    h[0x82:0x92] = bytes.fromhex("e00020fb00000000000000001e110000")  # video: P-STD bound, no EP map, 480/16 x 272/16
    return bytes(h)


def build(es: bytes) -> bytes:
    body, n = mux(es)
    return header(len(body), n) + body


if __name__ == "__main__":
    es = open(sys.argv[1], "rb").read()
    out = build(es)
    open(sys.argv[2], "wb").write(out)
    print(f"{sys.argv[2]}: {len(out)} bytes")
