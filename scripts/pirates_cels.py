"""Decode a picture's animation cels from the disk image.

The cels continue the same Huffman stream immediately after the base
picture -- zero gap. Each frame entry in the header is 7 bytes:

    +0,+1  source X word    (where the cel is fetched from at blit time)
    +2     source Y byte
    +3,+4  X,Y offset added to the source position for the decode rect
    +5,+6  cel width, height

Verified against the trace: for the governor (disk 1 picture 1) the decoded
rects are (59,5) 30x7, (107,5) 33x7, (155,5) 33x7, (203,4) 34x13,
(251,4) 34x13, (14,24) 27x7 -- matching the six 0FBF9 calls recorded there.

A frame whose width or height is zero is a placeholder and decodes nothing.
"""
import struct
import sys
import zlib

sys.path.insert(0, 'scripts')
import numpy as np
import pirates_dump_pics as P
import pirates_unpack as U


def parse_full(disk, sector, off):
    """Header with frame rects resolved."""
    P.disk = disk
    c = P.Cur(sector * 512 + off)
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
        frames = []
        for _ in range(head[5]):
            f = c.take(7)
            sx = f[0] | (f[1] << 8)
            sy = f[2]
            frames.append({
                'srcX': sx, 'srcY': sy,
                'x': sx + f[3], 'y': sy + f[4],
                'w': f[5], 'h': f[6],
            })
        recs.append({'x': head[0], 'y': head[1], 'w': head[2], 'h': head[3],
                     'rate': head[4], 'script': bytes(scr).decode('latin1'),
                     'frames': frames})
    tri = c.take(3)
    ncode = (tri[0] << 8) | tri[1]
    escape = tri[2]
    tree_at = c.p
    c.take(ncode * 3)
    return {'nrec': nrec, 'delta': delta, 'recs': recs, 'ncode': ncode,
            'escape': escape, 'tree_at': tree_at, 'stream': c.p}


def decode_picture(disk, sector, off):
    """Decode base picture then every cel, from one continuous stream."""
    h = parse_full(disk, sector, off)
    tree = P.build_tree(h['tree_at'], h['ncode'])
    dest = bytearray(0x8000)
    br = U.BitReader(disk, h['stream'])

    def rect(x, y, w, hh, delta):
        half = cached = run = rv = 0
        for row in range(y, y + hh):
            if row >= 200:
                break
            di = (x >> 1) + P.ROWTAB[row]
            pend = 0
            cx = x
            while cx < x + w:
                half ^= 1
                if not half:
                    al = cached & 0x0F
                else:
                    if run == 0:
                        sym = br.symbol(tree)
                        if sym == h['escape']:
                            rv = br.symbol(tree)
                            run = 4
                            while True:
                                n = br.symbol(tree)
                                run += n
                                if n != 0xFF:
                                    break
                            run -= 1
                            al = rv
                        else:
                            al = sym
                    else:
                        run -= 1
                        al = rv
                    cached = al
                    al >>= 4
                al = (al - delta) & 0x0F
                if not (cx & 1):
                    pend |= (al << 4) & 0xFF
                else:
                    if 0 <= di < len(dest):
                        dest[di] ^= (al | pend) & 0xFF
                    di += 1
                    pend = 0
                cx += 1

    rect(88, 80, 144, 112, 0)
    base_end = br.i
    for r in h['recs']:
        for f in r['frames']:
            if f['w'] and f['h']:
                rect(f['x'], f['y'], f['w'], f['h'], h['delta'])
    return h, dest, base_end - h['stream'], br.i - h['stream']


def to_image(dest):
    img = np.zeros((200, 320), dtype=np.uint8)
    for y in range(200):
        row = np.frombuffer(bytes(dest[P.ROWTAB[y]:P.ROWTAB[y] + 160]),
                            dtype=np.uint8)
        if len(row) < 160:
            break
        img[y, 0::2] = row >> 4
        img[y, 1::2] = row & 0x0F
    return img


def png(path, arr):
    h, w = arr.shape[:2]
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        raw += arr[y].tobytes()

    def ch(tag, d):
        return (struct.pack('>I', len(d)) + tag + d
                + struct.pack('>I', zlib.crc32(tag + d) & 0xFFFFFFFF))

    open(path, 'wb').write(
        b'\x89PNG\r\n\x1a\n'
        + ch(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
        + ch(b'IDAT', zlib.compress(bytes(raw), 6)) + ch(b'IEND', b''))
