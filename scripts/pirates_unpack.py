"""Decode Pirates! compressed scene images without an execution trace.

The game stores every scene picture Huffman-compressed inside the single
163,840-byte image the boot loader reads at startup. One shared tree decodes
all of them, so a trace is needed only to obtain a memory image -- not to
visit each scene.

Pipeline, transcribed from 0FBF9-0FD21:

    bitstream --(Huffman, tree at DS:6CB1)--> symbols
    symbols   --(escape + run-length)-------> nybbles
    nybbles   --(delta vs [0xC73C], XOR)----> packed 4bpp rows

Decoder detail, by site:

  0FCCF  bit reader. Reads MSB-first from a 512-byte buffer at DS:68B1,
         walking the tree two bytes per node: `shl al,1 / adc dx,0` selects
         the child, `mov dx,[bx+0x6cb1]` follows it, and a negative value
         terminates with the symbol in `0xFFFF - dx`.

  0FC3A  `xor [0xC730],1` alternates half-bytes: one decoded symbol supplies
         two pixels. On the second half the cached byte at [0xC731] is
         reused, so a symbol covers a nybble pair.

  0FC50  escape. When a symbol equals [0xC735] (0xFE), the next symbol is the
         literal value and the one after is a run length: count starts at 4
         and accumulates while the length byte is 0xFF.

  0FC82  `sub al,[0xC73C]` (0x0C) then `and 0x0F` -- each nybble is a delta
         against a fixed base, not a literal.

  0FCA1  `xor es:[di],al` -- output is XORed into the destination, so each
         row is a delta against whatever the previous pass left there.

  0FC28  destination row address comes from a table at DS:3E31, whose entries
         are 0, 8192, 16384, 24576, 160, ... -- four planes 0x2000 apart,
         160 bytes per row.

Usage:
    python scripts/pirates_unpack.py <trace.bcfg> [instr] [out.png]
"""

import os
import struct
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np
from bcfg_fast import FastTrace

DS = 0x117B0
TREE = DS + 0x6CB1        # Huffman node table (words)
BITBUF = DS + 0x68B1      # 512-byte bitstream window
ROWTAB = DS + 0x3E31      # destination row addresses
ESCAPE_AT = DS + 0xC735   # run-length escape symbol
DELTA_AT = DS + 0xC73C    # nybble delta base
DEST_SEG_AT = DS + 0xC74F


class BitReader:
    """0FCCF: Huffman symbol reader, modelled as the CPU registers.

    Transcribed literally from 0FCD1-0FD21:

        mov ah,[0xC736] / mov al,[0xC737]   ; restore the bit register + count
        sub dx,dx                           ; dx = 0
      next_bit:
        dec ah / jns shift                  ; 8 bits per byte
        mov al,[si+0x68b1] / inc si         ; fetch, then bounds-check
        cmp si,0x201 / jb  set_count
        call 0305F / mov si,1               ; refill the window
        mov al,[0x68b1]                     ; reload al from offset 0
      set_count:
        mov ah,7
      shift:
        shl al,1 / adc dx,0                 ; MSB of al -> dx
        mov bx,dx / shl bx,1
        mov dx,[bx+0x6cb1]                  ; dx = node value (word index)
        or dx,dx / jns next_bit             ; sign bit set -> leaf
        mov [0xC737],al / mov [0xC736],ah   ; carry the partial byte forward
        mov ax,0xFFFF / sub ax,dx           ; symbol = 0xFFFF - dx

    Two things matter and both are easy to get wrong:

      * `al` is *destroyed* by `shl` as bits are consumed, and `ah` persists
        across calls -- so a symbol can begin mid-byte. Modelling position as
        (byte index, bit index) into memory is NOT equivalent; the state must
        be carried as the registers.

      * `dx` holds the node VALUE between iterations and the bit is added to
        it before the next fetch: index = value + bit, values being word
        indices (`shl bx,1` makes the byte offset).

    The 512-byte window is refilled from consecutive disk sectors, so a
    contiguous byte stream read straight off the disk image reproduces it --
    verified at 5854/5854 symbols for one scene.
    """

    def __init__(self, data, start=0):
        self.d = data
        self.i = start
        self.al = 0
        self.ah = 0          # dec makes it -1 on the first bit -> fetch

    def symbol(self, tree):
        dx = 0
        while True:
            self.ah -= 1
            if self.ah < 0:
                self.al = int(self.d[self.i])
                self.i += 1
                self.ah = 7
            v = self.al << 1
            carry = (v >> 8) & 1
            self.al = v & 0xFF
            dx += carry
            dx = int(tree[dx * 2]) | (int(tree[dx * 2 + 1]) << 8)
            if dx & 0x8000:                     # jns fails -> leaf
                return (0xFFFF - dx) & 0xFF


def decode_rect(mem, stream, x, y, w, h, dest, reader=None):
    """Decode one rectangle into `dest` (a 32KB packed buffer).

    Mirrors the loop at 0FC1D-0FCC7: `h` rows of `w` pixels, two pixels per
    decoded symbol, XORed into the row address from the table at DS:3E31.
    """
    escape = int(mem[ESCAPE_AT])
    delta = int(mem[DELTA_AT])
    tree = mem[TREE:TREE + 0x200]
    # One bitstream spans every rectangle of a scene, so the reader (and its
    # partially-consumed byte) must persist across calls.
    br = reader if reader is not None else BitReader(stream, 0)

    x_end = x + w         # [0xD03A]
    y_end = y + h         # [0xD03C]

    half = 0              # [0xC730] -- toggled BEFORE the test at 0FC3A
    cached = 0            # [0xC731] -- last decoded byte, both nybbles
    run_left = 0          # [0xC732]
    run_val = 0           # [0xC734]

    row = y               # [0xD03E]
    while row < y_end:
        # 0FC1D: di = (x >> 1) + rowtable[row]
        ra = int(mem[ROWTAB + row * 2]) | (int(mem[ROWTAB + row * 2 + 1]) << 8)
        di = (x >> 1) + ra
        pending = 0       # [0xD040]
        cx = x            # absolute pixel X, not a 0-based column
        while cx < x_end:
            half ^= 1
            if not half:
                # 0FC41: reuse the low nybble of the cached byte
                al = cached & 0x0F
            else:
                if run_left == 0:
                    sym = br.symbol(tree)
                    if sym == escape:
                        run_val = br.symbol(tree)      # 0FC59
                        run_left = 4                   # 0FC5F
                        while True:                    # 0FC65
                            n = br.symbol(tree)
                            run_left += n
                            if n != 0xFF:
                                break
                        run_left -= 1                  # 0FC70
                        al = run_val
                    else:
                        al = sym
                else:
                    run_left -= 1                      # 0FC70
                    al = run_val
                cached = al                            # 0FC77
                al >>= 4                               # 0FC7A: high nybble

            al = (al - delta) & 0x0F                   # 0FC82
            if not (cx & 1):
                pending |= (al << 4) & 0xFF            # 0FC8E-0FC96
            else:
                di_ok = 0 <= di < len(dest)
                if di_ok:
                    dest[di] ^= (al | pending) & 0xFF  # 0FC9D-0FCA1
                di += 1
                pending = 0
            cx += 1
        if (cx & 1) and 0 <= di < len(dest):           # 0FCB1: trailing nybble
            dest[di] ^= al & 0xFF
        row += 1
    return dest


def palette_from(trace, at):
    """Attribute-controller palette, replayed from the port log (RGBI)."""
    ports = trace.ports
    attr, ai, flip = {}, 0, False
    for x in ports[ports['instr'] <= at]:
        port, val, isw = int(x['port']), int(x['data']), int(x['is_write'])
        if port in (0x3BA, 0x3DA):
            if not isw:
                flip = False
            continue
        if not isw:
            continue
        if port == 0x3C0:
            if not flip:
                ai = val & 0x1F
            else:
                attr[ai] = val
            flip = not flip

    def rgb(c):
        idx = (((c >> 4) & 1) << 3) | (c & 7)
        i = (idx >> 3) & 1
        r = ((idx >> 2) & 1) * 0xAA + i * 0x55
        g = ((idx >> 1) & 1) * 0xAA + i * 0x55
        b = ((idx >> 0) & 1) * 0xAA + i * 0x55
        if idx == 6:
            g = 0x55
        return (r, g, b)

    return np.array([rgb(attr.get(i, 0)) for i in range(16)], dtype=np.uint8)


def unpack_to_image(buf):
    """Packed 4bpp buffer -> 320x200 colour indices.

    Rows are 160 bytes and come in four banks 0x2000 apart, per the row
    address table.
    """
    out = np.zeros((200, 320), dtype=np.uint8)
    for yy in range(200):
        grp, sub = yy // 4, yy % 4
        src = sub * 0x2000 + grp * 160
        line = np.frombuffer(bytes(buf[src:src + 160]), dtype=np.uint8)
        if len(line) < 160:
            break
        out[yy, 0::2] = line >> 4
        out[yy, 1::2] = line & 0x0F
    return out


def png(path, img):
    h, w = img.shape[:2]
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        raw += img[y].tobytes()

    def chunk(tag, data):
        return (struct.pack('>I', len(data)) + tag + data
                + struct.pack('>I', zlib.crc32(tag + data) & 0xFFFFFFFF))

    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n'
                + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
                + chunk(b'IDAT', zlib.compress(bytes(raw), 6))
                + chunk(b'IEND', b''))


def main():
    trace_path = sys.argv[1] if len(sys.argv) > 1 else 'bench_trace_ega.bcfg'
    at = int(sys.argv[2]) if len(sys.argv) > 2 else 11_000_000
    out = sys.argv[3] if len(sys.argv) > 3 else 'scratch/unpacked.png'

    t = FastTrace(trace_path)
    mem = np.array(t.snapshot(at), dtype=np.uint8)

    print('escape symbol   : %02X' % mem[ESCAPE_AT])
    print('delta base      : %02X' % mem[DELTA_AT])
    print('dest segment    : %04X'
          % (int(mem[DEST_SEG_AT]) | (int(mem[DEST_SEG_AT + 1]) << 8)))
    rows = [int(mem[ROWTAB + i * 2]) | (int(mem[ROWTAB + i * 2 + 1]) << 8)
            for i in range(8)]
    print('row table[0:8]  : %s' % rows)

    leaves = 0
    for i in range(230):
        v = int(mem[TREE + i * 2]) | (int(mem[TREE + i * 2 + 1]) << 8)
        if v & 0x8000:
            leaves += 1
    print('tree leaves/230 : %d' % leaves)

    dest = bytearray(0x8000)
    decode_rect(mem, BITBUF, 0, 0, 320, 200, dest)
    img = unpack_to_image(dest)
    print('distinct indices: %s' % sorted(int(v) for v in np.unique(img)))

    pal = palette_from(t, at)
    os.makedirs(os.path.dirname(out) or '.', exist_ok=True)
    png(out, np.repeat(np.repeat(pal[img], 3, 0), 3, 1))
    print('wrote %s' % out)


if __name__ == '__main__':
    main()
