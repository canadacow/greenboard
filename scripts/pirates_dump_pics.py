"""Dump every scene picture from a Pirates! disk image.

Needs only the disk image -- each picture carries its own Huffman tree.

Catalogue (16 entries, four words each) as the game holds it at DS:64B1:
sector, byte offset in that sector, compressed length, sectors spanned.
Every entry's start + length is the next entry's start, so the pictures form
one contiguous blob at disk offset 203776..258920.

Header, read through the same sequential cursor the bitstream later uses
(0EE8F reads via [0xC73D], so header and data share one stream):

    0x2B bytes   preamble; +0x20 = record count, +0x21 = delta
    per record   x, y, w, h, rate, nframes, 1 byte
                 NUL-terminated ASCII animation script
                 nframes * 7 bytes: source offset word, row byte, 4 bytes
    3 bytes      node count (big-endian), escape symbol
    ncode*3      tree: ncode*2 value bytes then ncode flag bytes

Tree reconstruction (0F052-0F0F6): pass 1 stores one byte per word; pass 2
folds in the flag bytes, where 0x70/0x07 supply high bits for the two words
at i*2 and 0x80/0x08 negate them to mark leaves. Verified 196/196 words
against the table the running game built.

The first decode runs with delta forced to 0 (0F100); the header value is
restored for a second pass (0F11D).
"""
import os
import struct
import sys
import zlib

sys.path.insert(0, 'scripts')
import numpy as np
import pirates_unpack as U

disk = open('assets/pirates_1.img', 'rb').read()
CAT = [(398, 0, 6453), (410, 309, 4227), (418, 440, 3941), (426, 285, 3411),
       (433, 112, 2502), (438, 54, 2454), (442, 460, 2452), (447, 352, 3807),
       (455, 63, 3775), (462, 254, 2932), (468, 114, 2773), (473, 327, 2552),
       (478, 319, 3320), (485, 55, 2997), (490, 492, 3241), (497, 149, 4307)]


class Cur:
    def __init__(s, p):
        s.p = p

    def take(s, n):
        o = disk[s.p:s.p + n]
        s.p += n
        return o


def parse(sec, w1):
    c = Cur(sec * 512 + w1)
    blk = c.take(0x2B)
    nrec, delta = blk[0x20], blk[0x21]
    recs = []
    for _ in range(nrec):
        head = c.take(7)
        scr = bytearray()
        while True:
            ch = c.take(1)[0]
            if ch == 0:
                break
            scr.append(ch)
        frames = [c.take(7) for _ in range(head[5])]
        recs.append((head[0], head[1], head[2], head[3], head[4], bytes(scr)))
    tri = c.take(3)
    ncode = (tri[0] << 8) | tri[1]
    escape = tri[2]
    tree_at = c.p
    c.take(ncode * 3)          # ncode*2 node bytes + ncode flag bytes
    return dict(nrec=nrec, delta=delta, recs=recs, ncode=ncode,
                escape=escape, tree_at=tree_at, stream=c.p)


def build_tree(at, ncode):
    """Rebuild the runtime node table, per 0F052-0F0F6.

    Pass 1 (0F052) writes ncode*2 words, one header byte each. Pass 2 (0F084)
    reads ncode flag bytes: bits 0x70 and 0x07 supply the high bits of the two
    words at di = i*4, and bits 0x80 / 0x08 negate them to mark leaves.
    """
    words = [disk[at + i] for i in range(ncode * 2)]
    base = at + ncode * 2
    for i in range(ncode):
        b = disk[base + i]
        di = i * 2
        v0 = ((b & 0x70) << 4) | words[di]
        if b & 0x80:
            v0 = (0x10000 - v0) & 0xFFFF
        words[di] = v0
        v1 = ((b & 0x07) << 8) | words[di + 1]
        if b & 0x08:
            v1 = (0x10000 - v1) & 0xFFFF
        words[di + 1] = v1
    tree = bytearray(len(words) * 2 + 16)
    for i, v in enumerate(words):
        tree[i * 2] = v & 0xFF
        tree[i * 2 + 1] = (v >> 8) & 0xFF
    return tree


# Pixel values are not colours: they index the EGA attribute controller,
# whose sixteen registers the game programs per scene. Registers observed in
# the trace (port 3C0), constant across every scene sampled:
ATTR = [0x00, 0x01, 0x02, 0x00, 0x04, 0x05, 0x06, 0x07,
        0x10, 0x11, 0x12, 0x13, 0x14, 0x00, 0x16, 0x17]


def _rgbi(c):
    """Attribute register value to RGB.

    320x200 is a 15.7 kHz frame, so the monitor decodes RGBI: bit 4 is
    intensity, secondary red/blue are ignored, and colour 6 gets the CGA
    brown treatment. Matches ega_color() in src/display/ega_display.cpp.
    """
    idx = (((c >> 4) & 1) << 3) | (c & 7)
    i = (idx >> 3) & 1
    r = ((idx >> 2) & 1) * 0xAA + i * 0x55
    g = ((idx >> 1) & 1) * 0xAA + i * 0x55
    b = ((idx >> 0) & 1) * 0xAA + i * 0x55
    if idx == 6:
        g = 0x55
    return (r, g, b)


PAL = np.array([_rgbi(ATTR[i]) for i in range(16)], dtype=np.uint8)
ROWTAB = [(y % 4) * 0x2000 + (y // 4) * 160 for y in range(200)]


def decode(stream_at, tree, escape, delta, x, y, w, h):
    dest = bytearray(0x8000)
    br = U.BitReader(disk, stream_at)
    half = cached = run_left = run_val = 0
    for row in range(y, y + h):
        di = (x >> 1) + ROWTAB[row]
        pending = 0
        cx = x
        while cx < x + w:
            half ^= 1
            if not half:
                al = cached & 0x0F
            else:
                if run_left == 0:
                    sym = br.symbol(tree)
                    if sym == escape:
                        run_val = br.symbol(tree)
                        run_left = 4
                        while True:
                            n = br.symbol(tree)
                            run_left += n
                            if n != 0xFF:
                                break
                        run_left -= 1
                        al = run_val
                    else:
                        al = sym
                else:
                    run_left -= 1
                    al = run_val
                cached = al
                al >>= 4
            al = (al - delta) & 0x0F
            if not (cx & 1):
                pending |= (al << 4) & 0xFF
            else:
                if 0 <= di < len(dest):
                    dest[di] ^= (al | pending) & 0xFF
                di += 1
                pending = 0
            cx += 1
    return dest


def png(path, img):
    h, w = img.shape[:2]
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        raw += img[y].tobytes()

    def ch(tag, d):
        return (struct.pack('>I', len(d)) + tag + d
                + struct.pack('>I', zlib.crc32(tag + d) & 0xFFFFFFFF))

    open(path, 'wb').write(
        b'\x89PNG\r\n\x1a\n'
        + ch(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
        + ch(b'IDAT', zlib.compress(bytes(raw), 6)) + ch(b'IEND', b''))


os.makedirs('pirates/pics/disk', exist_ok=True)
for i, (sec, w1, ln) in enumerate(CAT):
    h = parse(sec, w1)
    tree = build_tree(h['tree_at'], h['ncode'])
    try:
        # 0F100: the first decode runs with delta forced to 0; 0F11D
        # restores the header value for the second pass.
        dest = decode(h['stream'], tree, h['escape'], 0,
                      88, 80, 144, 112)
    except Exception as e:
        print('pic %2d: %s' % (i, e))
        continue
    img = np.zeros((200, 320), dtype=np.uint8)
    for y in range(200):
        line = np.frombuffer(bytes(dest[ROWTAB[y]:ROWTAB[y] + 160]),
                             dtype=np.uint8)
        if len(line) < 160:
            break
        img[y, 0::2] = line >> 4
        img[y, 1::2] = line & 0x0F
    sub = img[80:192, 88:232]
    png('pirates/pics/disk/pic%02d.png' % i,
        np.repeat(np.repeat(PAL[sub], 3, 0), 3, 1))
    print('pic %2d  esc=%02X delta=%02X ncode=%3d  distinct=%2d nonzero=%5d'
          % (i, h['escape'], h['delta'], h['ncode'],
             len(np.unique(sub)), int((sub != 0).sum())))
