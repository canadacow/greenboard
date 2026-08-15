# Pirates! (MicroProse, 1987) -- structure

Facts recovered from execution traces running on the Bench 5150 emulator.
Addresses are physical (20-bit) unless a segment is named. Segment-relative
offsets are given as `SEG:off` where the segment register value is known.

Two traces are referenced:

| trace | adapter | notes |
|---|---|---|
| `bench_trace_cga.bcfg` | CGA | source of the CGA sections below |
| `bench_trace_ega.bcfg` | EGA | adds the `PLNW` plane-write section |

Sections describing the frame pipeline, sprites and tile graphics are
adapter-specific and say which build they came from. Boot/load, the world map
decoder and audio are shared.

The scene picture and text sections additionally reference
`assets/pirates_1.img` and `assets/pirates_2.img`, the two 360KB disk images.

---

## Boot and load

PC booter. No DOS.

| stage | location | notes |
|---|---|---|
| boot sector | `0000:7C00` | loaded by BIOS `INT 13h` |
| get-IP stub | `07C06`-`07C22` | `call` to next instruction, `pop si`, relocates itself |
| second stage | `0023C`-`00395` | far-jumped to via `ljmp 0x20:0x3c` |

### Second-stage loader (`0023C`-`00395`)

1. Copies the INT 1Eh floppy parameter table to `0020:002C` and repoints the
   vector at the copy.
2. Checks `F000:FFFE` for `0xFF` and `F000:C000` for `0x21`. If either fails,
   rewrites the BIOS equipment word at `0040:0010` (clear `0x30`, set `0x10`)
   to force 40-column colour.
3. `INT 10h AX=0004` -- CGA 320x200 4-colour.
4. Reads `0040:0065`, ORs bit 2, writes to port `3D8h`. Final mode value `0x2E`
   (40-col, graphics, BW bit set).
5. Loads 4 tracks directly into CGA VRAM at `B800:0000` starting at cylinder
   0x26, 8 sectors per read, alternating heads -- the title screen appears
   progressively while loading.
6. Main image: 8KB per pass into a staging buffer at `2D80:0000`, then
   `rep movsb` to a running destination segment starting at `0x50`. Track
   counter at `[1]`, destination segment at `[2]`, limit `0x15` at `[6]`.
   Track 4 is skipped.
7. Adds `0x50` to each of 16 words at `0050:0000` (segment fixups), then
   `ljmp 0x50:0x20`.

Total loaded: 163,840 bytes to `00500`-`284FF`, written by the `rep movsb` at
`0035C`.

Drive number is never set; `DL` retains the BIOS boot drive throughout.

---

## Frame pipeline (CGA)

Three chained buffers:

```
0x28000  composed viewport (16KB, CGA layout)
   |  rep movsw at 01C13, CX=0x2000 words
   v
0x30000  back buffer -- sprites drawn here
   |  rep movsw at 01CDE, 64 words per scanline
   v
0xB8000  CGA video memory
```

Main loop is `0DD40` (585 instructions). Per-frame render chain at `0E7E4`:

| call site | target | role |
|---|---|---|
| `0E7E4` | `0262B` | |
| `0E7E7` | `0AF40` | |
| `0E7EA` | `0A340` | sprite blitter |
| `0E7ED` | `01C5B` | viewport -> back buffer copy |
| `0E7F0` | `030E0` | |
| `0E7F3` | `02C93` | |

Loop exit condition: `[0x401d]` non-zero. Its value is stored to `[0x6475]`
on exit -- a scene selector.

---

## World map

The Caribbean is stored compressed as two levels: an array of 8x8 block
indices, and a library of blocks holding 2 bits per tile.

### Decoder (`0AB0D`-`0AB4F`)

```
0AB0D  mov al, [0x647a]        ; world Y
0AB10  and ax, 0xf8
0AB13  mov bx, ax
0AB15  shl ax, 1
0AB17  shl ax, 1
0AB19  add bx, ax              ; bx = (Y & 0xF8) * 5 = (Y>>3) * 40
0AB1B  mov al, [0x6479]        ; world X
0AB1E  xor ah, ah
0AB20  shr ax, 1
0AB22  shr ax, 1               ; si = X >> 2
0AB24  mov si, ax
0AB26  mov al, [bx+si+0x608c]  ; L1: block index
0AB2A  mov cl, 3
0AB2C  shl ax, cl              ; block * 8
0AB2E  mov bx, ax
0AB30  mov al, [0x647a]
0AB33  and ax, 7               ; row within block
0AB36  mov si, ax
0AB38  mov al, [bx+si+0x588c]  ; L2: block row byte
0AB3C  mov cl, [0x6479]
0AB40  and cl, 3               ; column within byte
0AB43  xor cl, 3
0AB46  shl cl, 1
0AB48  je  0AB4C
0AB4A  shr al, cl
0AB4C  and ax, 3               ; terrain class 0..3
0AB4F  ret
```

| item | address (DS=`117B`) | notes |
|---|---|---|
| L1 block index array | `DS:608C` = `0x1783C` | 40 bytes per block row |
| L2 block library | `DS:588C` = `0x1703C` | 8 bytes per block, one per row |
| world X | `[0x6479]` = `0x17C29` | observed values 0..255 |
| world Y | `[0x647a]` = `0x17C2A` | observed values 0..226 |

Row stride of 40 is confirmed both by the arithmetic and by recorded register
values (`BX = 0x0320` = 800 at block row 20). One L1 entry covers 8x8 tiles;
one L2 byte holds 4 tiles at 2 bits each, most significant field first
(`(X & 3) ^ 3`).

Rendering the L1 array at stride 40 produces Caribbean geography matching the
real coastlines. Strides of 56 and 64 do not.

L2 addresses observed in use reach `0x17797`, which is block 362, so the block
library holds more than 256 entries.

Block index `0x0F` is the most common entry, appearing 625 times in the L1
array; the tiles it decodes to are ocean.

The L1 array is meaningful for rows 0-24. From row 25 the byte statistics
change (no `0x0F` entries, higher distinct-value counts), indicating different
data follows.

### Terrain classes

The decoder returns 2 bits. The caller maps that to a tile byte through a
4-entry table:

```
0AC58  mov bx, ax
0AC5A  mov al, [bx - 0x3f5f]   ; 4 entries, 0x1D851..0x1D854
0AC5E  or  al, 0x50
0AC60  mov [0xc09d], al
```

Counts over the 160x200 map:

| class | tiles | meaning |
|---|---|---|
| 3 | 25302 | ocean |
| 2 | 6145 | land |
| 1 | 523 | shallows / coastal water |
| 0 | 30 | cities |

The 30 class-0 tiles each fall in a **different** L1 block index -- no block
index repeats -- and they sit on coastlines, clustered along the Spanish Main
(y 160-190) and the Greater Antilles (y 90-110). Cities are therefore encoded
directly in the 2-bit terrain array, not overlaid separately.

Class-0 tile coordinates as observed:

```
( 65,  4) ( 75, 33) ( 80, 47) ( 65, 49) ( 85, 50) ( 60, 64) ( 78, 79)
( 26, 90) ( 86, 91) (  4, 92) (107, 93) (102,103) (127,103) ( 17,104)
(111,104) ( 83,110) ( 44,160) (113,165) ( 99,166) (139,167) ( 94,168)
(137,172) (149,172) (125,173) (105,174) (121,174) ( 89,178) (108,183)
( 72,184) ( 71,189)
```

### Map renderer (`0ABAA`-`0AD28`)

`0ABAA` is the entry point. It executed 4 times in the 32M-instruction CGA
trace and 4 times in the 30M-instruction EGA trace, called from `0CABC`, once
per viewport redraw. It reads its window origin from `[0x93b9]` and `[0x93bb]`
and manages all other state internally.

Setup:

```
0ABAA  mov ax, [0x93b9]        ; window origin X
0ABAD  mov [0x6479], al
0ABB0  mov ax, [0x93bb]        ; window origin Y
0ABB3  mov [0x647a], al
0ABB6  mov al, [0x6479]
0ABB9  mov [0xc09e], al        ; X reset value for each row
0ABBC  mov byte ptr [0x6475], 0x0b   ; 11 cells per row
0ABC1  mov al, [0x647a]
0ABC4  push ax
0ABC5  dec byte ptr [0x647a]         ; probe the row above
0ABC9  cmp byte ptr [0x647a], 0xff
0ABCE  jne 0ABD5
```

Priming pass (`0ABD5`-`0ABF6`): walks one row calling the class decoder and
seeding a 16-entry per-column parity table at `[si - 0x6c42]`
(`0x1AB6E`-`0x1AB7D`):

```
0ABD5  call 0AB0D
0ABD8  mov bx, ax
0ABDA  mov al, [0x6479]
0ABDD  and ax, 0xf
0ABE0  mov si, ax
0ABE2  mov al, [bx - 0x3f5f]
0ABE6  and al, 8
0ABE8  xor al, 8
0ABEA  mov [si - 0x6c42], al
0ABEE  inc byte ptr [0x6479]
0ABF2  dec byte ptr [0x6475]
0ABF6  jns 0ABD5
```

Main loop setup and bounds:

```
0ABF8  pop ax
0ABF9  mov [0x647a], al
0ABFC  mov al, [0xc09e]
0ABFF  mov [0x6479], al
0AC02  mov word ptr [0xc09f], 0x54
0AC08  mov byte ptr [0x6476], 0x0e   ; 14 rows
0AC0D  mov ax, 0x8ab1
0AC10  mov [0x9a57], ax              ; working array cursor
0AC13  mov byte ptr [0x6475], 0x0b   ; 11 cells per row
0AC18  dec byte ptr [0x6479]         ; probe X-1 for row parity
0AC1C  call 0AB0D
0AC21  mov al, [bx - 0x3f5f]
0AC25  and al, 8
0AC27  xor al, 8
0AC29  mov [0x93ce], al
0AC2C  inc byte ptr [0x6479]
0AC30  call 0AC55                    ; one cell
0AC33  inc byte ptr [0x6479]
0AC37  dec byte ptr [0x6475]
0AC3B  jne 0AC30
0AC3D  add word ptr [0x9a57], 0x2c
0AC42  mov al, [0xc09e]
0AC45  mov [0x6479], al
0AC48  inc byte ptr [0x647a]
0AC4C  dec byte ptr [0x6476]
0AC50  jne 0AC13
```

Window is **11 cells wide by 14 rows**. Each cell produces 4 tile bytes wide
by 2 rows tall, giving the 44 x 28 working array (25 rows used).

Note `0AC2C` and `0AC33`: X is incremented both before entering the inner loop
and inside it.

### Per-cell routine (`0AC55`-`0ACFC`)

```
0AC55  call 0AB0D              ; terrain class 0..3
0AC58  mov bx, ax
0AC5A  mov al, [bx - 0x3f5f]   ; class -> tile byte, 4 entries
0AC5E  or  al, 0x50
0AC60  mov [0xc09d], al
0AC63  and al, 8
0AC65  mov [0x93bd], al
0AC68  mov bl, [0x6479]
0AC6C  and bx, 0xf
0AC70  mov al, [bx - 0x6c42]   ; per-column parity table
0AC74  cmp al, [0x93bd]
0AC78  jne 0AC7F
0AC7A  xor byte ptr [0xc09d], 0x30
0AC7F  mov al, [0x93bd]
0AC82  xor al, 8
0AC84  mov [bx - 0x6c42], al   ; flip this column's parity
0AC88  mov al, [0x647a]
0AC8D  shl ax, 1
0AC8F  add ax, 0xbe90
0AC92  mov [0x9a5b], ax        ; variant cursor = 0xBE90 + Y*2
0AC95  mov dx, 0
0AC98  mov si, 3               ; four tiles, high index to low
0AC9B  mov bx, [0x9a5b]
0AC9F  mov al, [bx + si]
0ACA1  and al, 3
0ACA3  or  al, [0xc09d]
0ACA7  mov bx, [0x9a57]
0ACAB  mov [bx + si], al
0ACAD  dec si
0ACAE  jns 0AC9B
0ACB0  mov al, [0x93bd]
0ACB3  cmp al, [0x93ce]
0ACB7  jne 0ACCF
0ACB9  inc si                  ; extra cell when row parity matches
0ACBA  mov al, [0xc09d]
0ACBD  and al, 0x10
0ACBF  je  0ACC3
0ACC1  mov al, 1
0ACC3  or  al, [0xc09d]
0ACC7  or  al, 0x30
0ACC9  mov bx, [0x9a57]
0ACCD  mov [bx + si], al
0ACCF  mov al, [0xc09d]
0ACD2  and al, 0xf
0ACD4  or  al, 0x50
0ACD6  mov [0xc09d], al
0ACD9  add word ptr [0x9a57], 0x2c
0ACDE  mov al, [0x6479]
0ACE3  add word ptr [0x9a5b], ax
0ACE7  inc dx
0ACE8  cmp dx, 2
0ACEB  jne 0AC98
0ACED  mov ax, [0xc09f]
0ACF0  sub word ptr [0x9a57], ax
0ACF4  mov al, [0x93bd]
0ACF7  xor al, 8
0ACF9  mov [0x93ce], al
0ACFC  ret
```

| item | address (DS=`117B`) | notes |
|---|---|---|
| class -> tile byte | `[bx - 0x3f5f]` = `0x1D851`-`0x1D854` | values `{00, 0C, 04, 08}` |
| per-column parity | `[bx - 0x6c42]` = `0x1AB6E`-`0x1AB7D` | 16 entries, flipped each visit |
| variant source | `DS:BE90` = `0x1D640` | `+ Y*2`, `+= X` per pass |
| current tile byte | `[0xc09d]` = `0x1D84D` | carried between cells |
| column parity | `[0x93bd]` = `0x1AB6D` | |
| row parity | `[0x93ce]` = `0x1AB7E` | |
| working cursor | `[0x9a57]` | `+= 0x2C` per pass, `-= [0xc09f]` at end |
| row-back constant | `[0xc09f]` | set to `0x54` at `0AC02` |

Observed tile bytes in a rendered viewport: `0x50`-`0x5E` and `0x64`-`0x79`.

Observed values during one redraw: `[0x93bd]` = `0x08` and `[0x93ce]` = `0x00`
throughout, so the `0ACB3` comparison never matched and the extra-cell write at
`0ACCD` did not execute.

### Reproducing the renderer

`runmap.py` interprets these instructions directly over a memory image taken
from a trace snapshot, rather than reimplementing the rule. Running `0ABAA`
with `[0x93b9]`/`[0x93bb]` set to the recorded window origin (145, 166)
reproduces all 1100 bytes of the game's working array at `0x1A261` exactly, and
the interpreter's instruction path matches the recorded execution path for
every step there is trace data to compare against.

Reimplementations of the tile rule as a formula reached 88% byte agreement and
were sensitive to which terms were included; the failures were concentrated in
column 0 of each row, which is the state established by the priming pass at
`0ABD5`.

---

## Viewport

### Layout

40 columns x 25 rows, one byte per tile. Bounds are explicit in the render
loop at `01B7B`:

```
01B87  mov  word ptr [0x3b7a], 0     ; row = 0
01B8D  mov  word ptr [0x3b78], 0     ; col = 0
01B93  mov  si, [0x3b7a]
01B97  shl  si, 1
01B99  mov  bx, [si + 0xa26]         ; row pointer table
01B9D  add  bx, [0x3b78]             ; + column
01BA1  mov  al, [bx]                 ; tile index
...
01BDD  cmp  word ptr [0x3b78], 0x28  ; 40 columns
01BE8  cmp  word ptr [0x3b7a], 0x19  ; 25 rows
```

Rows are **not** contiguous. `DS:0x0A26` holds a table of 25 word pointers,
one per row.

| item | address (DS=`117B`) | notes |
|---|---|---|
| row pointer table | `DS:0A26` = `0x121D6` | 25 words |
| row data | `0x1A761` onward | rows 0x28 bytes apart in the observed sample |
| row counter | `[0x3b7a]` | 0..24 |
| column counter | `[0x3b78]` | 0..39 |

Observed tile values cluster in `0x54`-`0x5B`, with sparse other values.

### Redraw frequency

The terrain is not redrawn per frame. It is redrawn only when the view
scrolls. Three redraws occurred in a 32M-instruction trace, at instruction
counts 20,493,218 / 24,410,075 / 30,154,427, each writing ~32,320 bytes over
16,352 distinct addresses of `0x28000`-`0x2BFFF` within roughly 85,000
instructions. Between redraws only sprites are drawn.

The row-pointer values change between redraws, which is what moves the
viewport across the world.

### Tile graphics (CGA)

16 bytes per tile, base `0x1B830` (`SI = 0xA080` with `DS = 117B`).
Index scaling is `shl ax, 4` in the blitter.

Renderer `019ED`-`01A32`, fully unrolled, eight `lodsw`/`mov` pairs:

| source word | destination offset |
|---|---|
| 1 | `di + 0x0000` |
| 2 | `di + 0x2000` |
| 3 | `di + 0x0050` |
| 4 | `di + 0x2050` |
| 5 | `di + 0x00A0` |
| 6 | `di + 0x20A0` |
| 7 | `di + 0x00F0` |
| 8 | `di + 0x20F0` |

`0x50` is the CGA row pitch (80 bytes); `0x2000` is the odd-scanline bank. So
a tile is 8 pixels wide (2 bytes at 2bpp) by 8 scanlines, written as four row
pairs across both interleave banks.

Destination address: `[si + 0x3c6f]` indexed by row, plus column x 2.

---

## Adapter paths

Three tile renderers exist. Selection is via `[0x3b98]`.

| renderer | tile size | scaling | adapter |
|---|---|---|---|
| `019ED` | 16 bytes | `shl ax, 4` | CGA |
| `01A33` | 32 bytes | `shl ax, 5` | 16-colour, 4 banks, word writes |
| `01AAB` | 32 bytes | `shl ax, 5` | EGA, 4 banks, byte writes |

Sprite blitters follow the same split: `0A4F6` (CGA), `0A438` (16-colour),
`0A5C6` (EGA).

Comparing CFG nodes between the two traces:

| set | count |
|---|---|
| CGA trace nodes | 7931 |
| EGA trace nodes | 8307 |
| shared | 6843 |
| CGA only | 1088 |
| EGA only | 1464 |

`0ABAA` (the map renderer) appears in both. `019ED` and `0A4F6` appear only in
the CGA trace; `01AAB`, `0A5C6` and `01C4C` only in the EGA trace. `01A33` and
`0A438` appear in neither, so the 16-colour path did not execute in either
trace.

---

## Tile graphics (EGA)

32 bytes per tile, base `0x1B830` -- the same base as CGA, with index scaling
`shl ax, 5` instead of `shl ax, 4`. Tiles `0x50`-`0x79` therefore occupy
`0x1C230`-`0x1C76F`, confirmed by the `READ` records of the blitter's `lodsb`
instructions.

Renderer `01AAB`-`01B7A`, fully unrolled, 32 `lodsb`/`mov` pairs. Destination
offsets in source order:

| bytes | destination offsets |
|---|---|
| 1-8 | `0x0000` `0x0028` `0x0050` `0x0078` `0x00A0` `0x00C8` `0x00F0` `0x0118` |
| 9-16 | `0x2000` + the same eight |
| 17-24 | `0x4000` + the same eight |
| 25-32 | `0x6000` + the same eight |

`0x28` is 40 bytes, the EGA row pitch at 320 pixels wide. `0x2000` is the
plane stride. So byte `k` of a tile is plane `k / 8`, row `k % 8`, eight
pixels MSB-first -- one byte per plane per row.

Setup is identical in form to the CGA renderer:

```
01AAB  mov bx, [0x3b7a]        ; row
01AAF  shl bx, 1
01AB1  mov di, [bx + 0x3c6f]   ; row pointer table
01AB5  add di, [0x3b78]        ; + column (1 byte per tile, not 2)
01AB9  mov cl, 5
01ABB  shl ax, cl              ; tile index * 32
01ABD  add si, ax
```

Decoding the bank this way and comparing against a frame reconstructed from
the trace's plane records: 947 of 1000 8x8 cells match a tile exactly. The 53
non-matching cells are the positions where ship and cloud sprites overlap the
terrain.

### Screen push (`01C30`-`01C5A`)

The EGA build composes a full 4-plane frame in main RAM and copies it to the
card one plane at a time, rather than writing planes during tile drawing.

```
01C30  mov ax, [0xc]           ; ES = video segment
01C33  mov es, ax
01C35  mov ax, 0xff08          ; GC bit mask = FF
01C38  mov dx, 0x3ce
01C3B  out dx, ax
01C3C  xor si, si
01C3E  mov ah, 1               ; plane mask, shifted left each pass
01C40  mov al, 2               ; Sequencer Map Mask index
01C42  mov dx, 0x3c4
01C45  out dx, ax
01C46  xor di, di
01C48  mov cx, 0x1000
01C4B  rep movsw               ; 8KB into the selected plane
01C4D  shl ah, 1
01C4F  cmp ah, 0x10
01C52  jb  01C40
```

`01C4C` is the highest-frequency plane-writing instruction in the EGA trace
(20,398,080 plane records past instruction 25,000,000). Source segment is
`27FE`, the same staging buffer the CGA build uses as its composed viewport.

### Video mode

Registers replayed from the port log at instruction 29,000,000:

| register | value | meaning |
|---|---|---|
| Misc Output | `0x23` | colour base `3Dx`, RAM enable |
| Sequencer 1 | `0x0B` | bit 3 set: dot clock halved (320 wide) |
| Sequencer 4 | `0x06` | bit 2 set: sequential addressing |
| GC 5 | `0x00` | write mode 0, odd/even off |
| GC 6 | `0x05` | graphics mode, window `B8000` 32K |
| CRTC 1 | `0x27` | 40 characters displayed |
| CRTC 18 | `0xC7` | 200 lines displayed |
| CRTC 19 | `0x14` | offset 20 words = 40 bytes per row |

Frame total is under 300 lines, so the monitor runs at 15.7 kHz and decodes
RGBI rather than 6-bit rgbRGB (see `ega_color()` in
`src/display/ega_display.cpp`).

Colour indices present in a rendered frame: 0, 2, 6, 7, 8, 9, 10, 11, 13, 14,
15.

### Mode changes

Port `3C2` (Misc Output) is written 8 times, all before instruction 1,600,000.
Port `3D8` (CGA mode) is written twice: `0x00` at instruction 39 and `0x2E` at
1,600,213. No mode register is written after 1,600,213.

| instructions | mode |
|---|---|
| 0 - 1,599,398 | BIOS setup |
| 1,599,399 - ~6,000,000 | CGA-compatible: `3C2` = `0x23`, `3D8` = `0x2E` |
| ~6,000,000 onward | EGA 320x200 16-colour |

In the CGA-compatible phase the Graphics Controller has Mode bit 4 set
(`GC5` = `0x30`, odd/even addressing) and Misc bits 2-3 = 3 (`GC6` = `0x0F`,
window at `B8000`). In the 16-colour phase both are cleared (`GC5` = `0x00`,
`GC6` = `0x05`).

The EGA tech ref, "320x200 Two and Four Color Graphics (Modes 4 and 5)":
"Addressing, mapping and data format are the same as the 320x200 pel mode of
the Color/Graphics Monitor Adapter. The display buffer is configured at hex
B8000. Bit image data is stored in bit planes 0 and 1."

During that phase only planes 0 and 1 receive writes, spanning plane offsets
`0x0000`-`0x7FFE`. `ISA_EGA::on_mmio_write` clears address bit 0 in odd/even
mode, so a byte at CGA offset `n` is stored in plane `n & 1` at plane offset
`n & ~1`; the recorded offsets step by 2. There are no `WRIT` records in
`B8000` in this trace -- the EGA card owns the range, so every byte is a plane
record.

### Attribute palette

Palette register writes, all issued through the video BIOS at `C000:3968`:

| instruction | registers 0-15 |
|---|---|
| 135,983 | `00 01 02 03 04 05 14 07 38 39 3A 3B 3C 3D 3E 3F` |
| 1,599,935 | `00 13 15 17 02 04 06 07 10 11 12 13 14 15 16 17` |
| 5,932,602 onward | `00 01 02 03 04 05 06 07 10 11 12 13 14 xx 16 17` |

The first is the IBM EGA 350-line default. The second accompanies the CGA
mode set at 1,599,399. The third is the mapping in force for the whole
16-colour phase; registers 0-7 hold `0x00`-`0x07` and registers 8-15 hold
`0x10`-`0x17`, whose bit 4 is the RGBI intensity bit.

Register 13 is the only palette entry the game changes after the mode is set.
Observed values: `00`, `01`, `05`, `17`.

---

## Sprites (CGA)

Separate system from the terrain tiles.

### Atlas

| item | address | notes |
|---|---|---|
| pointer table | `ES:0040` = `0x1EBA0` | one word per sprite, offset within segment `1EB6` |
| sprite records | `0x1ECA2` onward | packed contiguously, no padding |

Record format:

```
+0  byte  hotspot X
+1  byte  hotspot Y
+2  byte  width
+3  byte  height
+4  ...   width*height bytes, one byte per pixel
```

Record size is `4 + width*height`. Verified: slot 25 pointer `0x1C1E`,
slot 26 pointer `0x1CD2`, difference 180 = `4 + 16*11`.

The atlas is loaded from disk by the boot loader (`0035C`), not generated.

### Atlas extent

The table has no count field. Its length follows from the data: every record
ends exactly where the next one begins, and that chain holds unbroken for 129
slots. Slot 129's pointer yields dimensions 163x94, which is not a sprite.

| item | value |
|---|---|
| slots | 129 |
| pointer table | `0x1EBA0`-`0x1ECA2` (129 words) |
| sprite records | `0x1ECA2`-`0x26BDF` (32,573 bytes) |
| largest sprite | 46 x 42 |

The 129-word table ends precisely where the first record starts, so the table
size is fixed by the layout rather than inferred.

### Pixel encoding

In the CGA build the pixel bytes are a stencil: observed values `0x00`
(transparent), `0x55`, `0xFF`, with colour supplied from `es:[0x408d]`, split
into four pre-shifted 2-bit fields at `0A502`-`0A51E` and stored at
`[0x1c]`-`[0x1f]` for the four pixel positions within a CGA byte.

In the EGA build the bytes carry colour directly. Every value across all 129
sprites is a doubled nybble, and the low nybble is an EGA colour index:

| value | count | value | count |
|---|---|---|---|
| `00` | 18911 | `88` | 192 |
| `11` | 826 | `BB` | 75 |
| `22` | 808 | `CC` | 344 |
| `33` | 455 | `DD` | 6123 |
| `44` | 93 | `EE` | 10 |
| `66` | 253 | `FF` | 2298 |
| `77` | 1669 | | |

`0x00` is transparent, 18,911 of 32,057 pixel bytes.

### Slot contents (EGA trace)

| slots | contents |
|---|---|
| 0-12 | cursor arrow, sword, smoke puffs, small icons |
| 13-18 | clouds, six variants |
| 19-51 | ships, several hull classes with roughly eight headings each |
| 52-55, 84-87 | full-body figures |
| 56-75, 88-107 | sword and arm poses, held in separate slots from the bodies |
| 76, 108 | figure with arms raised |
| 77-83 | legs, blue breeches |
| 109-115 | legs, green breeches, same poses as 77-83 |

Duel figures are composited from separate body, leg and arm slots rather than
stored as whole frames.

The CGA-trace slot numbers differ: clouds were observed at 25-30 and ships at
48-62 there.

Sprite data regions touched in one CGA trace: `1ECA6`-`1EDA1`,
`1FC50`-`1FF13`, `20782`-`20BA5` (clouds), `21709`-`21C00` (ships),
`21E7C`-`22233`.

`pirates/sprite_atlas.json` holds slot, hotspot, dimensions and address for
all 129 entries; `scripts/sprite_atlas.py` regenerates it and the contact
sheet from a trace.

### Blitter (`0A340`-`0A5C5`)

Sprite ID comes from `[0x4087]`; screen origin from `[0x4089]` / `[0x408b]`.

```
0A3E6  mov si, [0x4087]        ; sprite ID
0A3EA  shl si, 1
0A3EC  mov bx, es:[si + 0x40]  ; pointer table lookup
0A3F1  mov al, es:[bx]         ; header
```

Scanline start addresses come from a 200-word lookup table at
`es:[bx + 0x3ca1]`, indexed by Y doubled. X contributes `X >> 2` (four pixels
per byte).

Inner loop (`0A55E`-`0A592`) per pixel:

- X clipping against `[8]` and `[0xa]`
- mask source byte by pixel position via `[si + 0x24]`; zero skips
- colour substitution: compare against `[si + 0x18]`, replace with `[si + 0x1c]`
- read-modify-write destination, preserving other pixels via `[si + 0x20]`
- `si` cycles 0-3, `di` advances when it wraps

Scanline advance at `0A594`: if offset >= `0x2000` subtract `0x1fb0`, else add
`0x2000` -- the CGA bank interleave.

### Entity table

Sprite placement is driven by a table walked once per frame.

```
0CF4E  mov ax, [0x3fe3]     ; entity index
0CF51  inc ax
0CF54  shl ax, 3            ; x8
0CF58  shl ax, 1            ; x16
0CF5A  add bx, ax           ; = index * 24
0CF5C  add bx, 0x47c0       ; table base
0CF60  mov [0x400d], bx     ; record pointer
```

| item | address (DS=`117B`) | notes |
|---|---|---|
| entity table | `DS:47C0` = `0x15F70` | 24 bytes per record |
| entity count | `[0x3b55]` | |
| loop index | `[0x3fe3]` | |
| record pointer | `[0x400d]` | set per iteration |

First four bytes of a record are world X and Y as words. Map coordinates
scale to world coordinates as `X * 256 + 0x80` and `Y * 128 + 0x40`
(`0D138`-`0D153`), so tiles are 256 x 128 world units.

Player position bytes at `[0x4841]` / `[0x4842]` (`0x15FF1` / `0x15FF2`).
These are saved to `[0x3ffd]` / `[0x3fff]` and restored at `0D0DE`, so they
double as scratch for whichever entity is being drawn.

Another 24-byte-record table exists at `[0x4240]`, indexed via
`mov ax, 0x18 / mul` at `042B6` and at `047E1`. Byte `+3` of a record is read
at `047F2` into `[0x9a87]`, which the second recolour path uses as an index
into the colour table at `DS:40CA`.

---

## Cel animation

A system separate from both the terrain tiles and the sprite atlas. Full-screen
pictures are composed from rectangular cels blitted over a static base image.
Which cel appears where, for how long, is driven by a record table and a
per-record script.

### Record table

Base `DS:0xCB87` = `0x1E337`, 70 (`0x46`) bytes per record, count in
`[0xC73F]`. Walked by `0F58E`:

```
0F59C  mov ax, 0x46
0F59F  imul word ptr [bp - 4]         ; record index * 70
0F5A2  mov si, ax
0F5A4  add si, 0xcb87                 ; table base
0F5AB  cmp byte ptr [si + 0x44], 0    ; active flag
0F5AF  je  0F5DA                      ; inactive -> skip
0F5B1  mov al, byte ptr [si + 5]      ; phase
0F5B6  mov cl, byte ptr [si + 4]      ; rate
0F5BB  add ax, cx
0F5C0  cmp ax, 0xff
0F5C3  jle 0F5D1
0F5C5  sub word ptr [bp - 2], 0x100   ; wrap
0F5CB  call 0F5EA                     ; advance the script one step
0F5D7  mov byte ptr [bx + 5], al      ; store phase back
0F5DD  mov ax, word ptr [0xc73f]      ; loop bound
```

Field layout:

| offset | size | meaning |
|---|---|---|
| `+0` | byte | destination X, relative to the scene origin |
| `+1` | byte | destination Y, relative to the scene origin |
| `+2` | byte | width in pixels |
| `+3` | byte | height in pixels |
| `+4` | byte | rate: added to phase each tick |
| `+5` | byte | phase accumulator; carry out of bit 7 steps the script |
| `+6` | byte | column counter, wraps at `[+2]` |
| `+7` | byte | row counter, wraps at `[+3]` |
| `+8` | byte | current script nesting depth |
| `+9` | byte | per-depth repeat counter (indexed by depth) |
| `+0x13` | byte | per-depth saved script position (indexed by depth) |
| `+0x1E` | 7 words | per-frame source X |
| `+0x36` | 7 bytes | per-frame source Y |
| `+0x42` | word | script pointer, offset within `DS` |
| `+0x44` | byte | active flag; 0 = record skipped |

Records past `[0xC73F]` retain values from earlier scenes and are not walked.

### Tick rate

The walker runs at 30 Hz, measured from its call spacing in the trace against
the 10.0 s / 30,744,903-instruction run length. One script step therefore takes
`256 / rate` ticks:

| rate | step period |
|---|---|
| `0x23` | 244 ms |
| `0x2D` | 190 ms |
| `0x3C` | 142 ms |
| `0x64` | 85 ms |
| `0x8C` | 61 ms |
| `0xBE` | 45 ms |
| `0xFA` | 34 ms |

### Script language

Scripts are ASCII byte strings in segment `117B`, interpreted one step per
overflow by `0F5EA`. Opcodes, with the dispatch site for each:

| syntax | site | effect |
|---|---|---|
| `0`-`9` | `0F64F` | decimal accumulate (`v*10 + c - '0'`); sets the repeat count at `[+9]` for the following action |
| `A`-`Z` | `0F75B` | draw frame `(c & 0x1F) - 1`, using the source X/Y pair at that index |
| `(` | `0F932` | open an alternative group; picks one branch |
| `\|` | `0F99B` | separates alternatives; on execution, ends the current branch |
| `)` | `0F99B` | close group: decrement `[+9]` and re-enter if nonzero, else scan forward past the matching `)` |
| `:N` | `0FA8A` | weight prefix on an alternative; `0FA56` returns `N-1` extra slots |
| `<` | `0F70B` | increment `[+6]`, wrap to 0 at `[+2]` |
| `>` | `0F6EF` | decrement `[+6]`, reload `[+2]-1` on underflow |
| `^` | `0F741` | increment `[+7]`, wrap to 0 at `[+3]` |
| `_` | `0F725` | decrement `[+7]`, reload `[+3]-1` on underflow |
| `\0` | `0FA09` | reset depth, frame index and repeat counter to 0; scripts loop indefinitely |

`0FA3C` is the digit test (`'0' <= c <= '9'`). `0FA56` scans an alternative
group and returns 0 at `)`, 1 at `|`, and `N-1` after a `:N` weight.

Branch selection at `0F932` sums the weights of all alternatives, calls the RNG
at `115F9`, takes `rand % total`, then skips forward that many weight slots.
Nesting is tracked by counting `(` and `)` while scanning (`0F9C4`-`0F9F4`).

When `[+6]` or `[+7]` is nonzero the draw path at `0F7B8` splits the rectangle
into parts offset by those counters, so the `<` `>` `^` `_` opcodes scroll a
cel within its own rectangle rather than selecting a different frame.

### Blit call

Both draw paths converge on `0F569`, which dispatches by `[0xC74B]`:

| `[0xC74B]` | target |
|---|---|
| `0` | `0FD22` |
| `1` | `0F3FE` |
| other | `0FE8E` |

The observed EGA build has `[0xC74B]` = `2`, so `0FE8E` is the active renderer;
`0FD22` and `0F3FE` do not execute in that trace.

Arguments are pushed at `0F788`-`0F7B2` (unscrolled) and `0F7C9`-`0F805`
(scrolled) in this order:

```
push [bx+3]              ; height
push [bx+2]              ; width
push [bx+1] + [0xC749]   ; destination Y + scene origin Y
push [bx]   + [0xC747]   ; destination X + scene origin X
push [0xC769]            ; destination segment
push [bx+si+0x36]        ; source Y
push [bx+si*2+0x1E]      ; source X
push [0xC775]            ; source segment  (scrolled path only)
call 0F569
```

Globals:

| address | contents |
|---|---|
| `[0xC747]` | scene origin X |
| `[0xC749]` | scene origin Y |
| `[0xC769]` | destination segment |
| `[0xC775]` | source segment |
| `[0xC74B]` | renderer selector |

Values captured from the stack at `0F569` in the EGA trace show source segment
`0xA400` and destination segment `0xA000`. `0xA400` is `0xA000` plus `0x4000`,
which is plane offset `0x4000` -- an off-screen page in EGA video memory. Cels
are therefore stored in unused video RAM and blitted VRAM-to-VRAM.

### EGA renderer (`0FE8E`)

```
0FE95  mov dx, 0x3ce
0FE98  mov ax, 0xff08          ; GC bit mask = FF
0FE9B  out dx, ax
0FE9C  mov cl, 3
0FE9E  mov bx, word ptr [bp + 0xe]   ; destination Y
0FEA1  shl bx, 1
0FEA3  mov di, word ptr [bx - 0x2e2e]  ; row address table
0FEA7  mov ax, word ptr [bp + 0xc]     ; destination X
0FEAA  shr ax, cl                      ; /8 -> byte offset
0FEAC  add di, ax
0FEAE  mov bx, word ptr [bp + 8]       ; source Y
0FEB1  shl bx, 1
0FEB3  mov si, word ptr [bx - 0x2e2e]
0FEB7  mov ax, word ptr [bp + 6]       ; source X
0FEBA  shr ax, cl
0FEBC  add si, ax
```

`[bx - 0x2e2e]` with a 16-bit effective address is `DS:D1D2` = `0x1E982`. The
table holds `0, 40, 80, 120, ...` -- linear rows at the 40-byte EGA pitch, so
source and destination Y are plain screen rows.

Edge masks are built at `0FEC5`-`0FED8` from `X & 7` and `(X + W - 1) & 7`, and
the plane loop selects planes through GC index 4 (read map) and Sequencer index
2 (write map) at `0FF16`-`0FF21`.

### Reconstructing cel pixels from a trace

The off-screen source page is reused between scenes. `plane_snapshot(instr)`
scatters every plane write from instruction 0, so it composites all prior
scenes into one image. Cel pixels must be gathered only from the plane writes
belonging to the scene's own fill burst.

Fill bursts are visible as clusters of writes to plane offsets
`0x4000`-`0x5F3F`. In the EGA trace:

| instruction range | writes |
|---|---|
| 136,226 - 250,099 | 672,672 |
| 1,600,129 | 48,000 |
| 5,932,812 | 192,000 |
| 10,923,384 - 11,710,659 | 96,000 |
| 13,500,769 - 14,288,044 | 96,000 |
| 15,806,502 - 16,593,817 | 96,000 |
| 17,732,277 - 17,920,325 | 432 |
| 21,937,272 - 22,736,724 | 96,000 |

96,000 writes is 24,000 bytes per plane pass over a 8,000-byte page.

Blits performed can be recovered without running the interpreter: each `0F569`
entry in the `STAT` section gives `SS:SP`, and the argument words are readable
from the `READ` records at that stack address, yielding
`(instr, srcX, srcY, dstX, dstY, W, H)` per blit.

---

## Per-picture recolour (palette register 13)

Colour index 13 is not a fixed colour. Each picture nominates up to four
candidate colours for that index, and the scene selects one; the selection is
written to EGA attribute register 13. Pixels using index 13 therefore render
differently depending on which picture and variant is loaded.

### Lookup

```
02077  mov [0x9e4], ax         ; variant selector
0207E  mov [0x9e2], ax         ; picture index
...
02098  mov si, [0x9e2]
0209C  shl si, 1
0209E  mov ax, [si - 0x64cb]   ; per-picture table -> pointer, or 0
020A2  or  ax, ax
020A4  jne 020AA
020A6  mov al, 0               ; zero entry -> colour 0
020A8  jmp 020B2
020AA  mov si, ax
020AC  add si, [0x9e4]         ; + variant
020B0  mov al, [si]            ; colour index 0-15
020B2  call 020B6
```

`020B6` dispatches on `[0x3b98]`, the adapter selector, then:

```
020D5  mov bl, 0xd             ; attribute register 13
020D7  cmp al, 8
020D9  jb  020DF
020DB  and al, 7               ; 8-15 -> 0x10 | (al & 7)
020DD  or  al, 0x10
020DF  mov bh, al
020E1  mov ah, 0x10
020E3  mov al, 0
020E5  int 0x10                ; set individual palette register
```

| item | address (DS=`117B`) | notes |
|---|---|---|
| picture table | `DS:9B35` = `0x1B2E5` | one word per picture; 0 = black |
| colour groups | `DS:9BC1`-`DS:9BFC` | four bytes per group |
| picture index | `[0x9e2]` | set at `0207E` |
| variant selector | `[0x9e4]` | set at `02077`, observed 0-3 |

### Table contents

Eighteen of the first 48 picture slots have non-zero entries:

| picture | group | four variants |
|---|---|---|
| 10 | `9BE1` | brown, light gray, green, dark gray |
| 11 | `9BC1` | brown, black, red, yellow |
| 12 | `9BC5` | brown, black, yellow, red |
| 13 | `9BC9` | yellow, brown, black, red |
| 14 | `9BCD` | red, brown, black, yellow |
| 15 | `9BD1` | red, blue, magenta, brown |
| 16, 45 | `9BE5` | light blue, red, blue, green |
| 20 | `9BDD` | red, blue, brown, magenta |
| 23, 26 | `9BD5` | blue, brown, light cyan, black |
| 27 | `9BF5` | light blue, brown, light gray, magenta |
| 28 | `9BF1` | magenta, brown, light gray, light cyan |
| 29 | `9BED` | green, black, brown, magenta |
| 30 | `9BE9` | green, brown, light cyan, light green |
| 31 | `9BD9` | red, green, brown, magenta |
| 39, 40 | `9BF9` | yellow, black, light gray, black |

Pictures 11-14 hold the same four colours in rotated order. Pictures 23 and
26, 16 and 45, and 39 and 40 share a pointer.

### Observed runs

The four executions in the EGA trace, each matching the value the port log
records for register 13:

| instruction | picture | entry | variant | colour | register 13 |
|---|---|---|---|---|---|
| 10,040,818 | 23 | `9BD5` | 0 | 1 blue | `0x01` |
| 12,706,822 | 27 | `9BF5` | 3 | 5 magenta | `0x05` |
| 15,021,060 | 33 | `0000` | 0 | 0 black | `0x00` |
| 20,886,182 | 3 | `0000` | 0 | 0 black | `0x00` |

### Second path

A separate caller at `07DE5` reaches the same setter through an 8-entry table
at `DS:40CA` = `0x1587A`, indexed by `[0x9a87] & 7`:

```
07DE5  mov bx, ax
07DE7  and bx, 7
07DEA  mov al, [bx + 0x40ca]
07DEE  and al, 0x0f
07DF0  jmp 020B6
```

Table contents: `BB 44 11 22 00 FF 0F 0F`, i.e. light cyan, red, blue, green,
black, white, white, white. `[0x9a87]` is loaded at `047F2` from byte `+3` of
a 24-byte record in the table at `DS:4240`.

This path executes once in the EGA trace, at instruction 22,939,030, with
index 5 giving `0x0F`. The other twenty calls to the setter come through
`020B2`.

### Index 13 in picture data

Of the sixteen pictures on disk 1, eight contain pixels with index 13; of the
47 on disk 2, thirty do. Pixel counts fall into two groups: around 150-190
pixels, and over 2000. In disk 2 picture 3 (a ship) the 184 index-13 pixels
form two regions, at the stern and the masthead. In disk 2 picture 10 the
2572 index-13 pixels span `x 0..143, y 53..111`.

---

## Scene pictures on disk

Sixteen full-screen pictures are stored Huffman-compressed on
`assets/pirates_1.img`. Each carries its own tree and animation records, so a
picture can be decoded from the disk image alone.

### Catalogue

Table at `DS:64B1` = `0x15C61`, sixteen records of four words:

| offset | meaning |
|---|---|
| `+0` | starting sector (LBA) |
| `+2` | byte offset within that sector |
| `+4` | compressed byte length |
| `+6` | sectors spanned |

Contents as read from the EGA trace:

| picture | sector | offset | length | sectors |
|---|---|---|---|---|
| 0 | 398 | 0 | 6453 | 13 |
| 1 | 410 | 309 | 4227 | 9 |
| 2 | 418 | 440 | 3941 | 9 |
| 3 | 426 | 285 | 3411 | 8 |
| 4 | 433 | 112 | 2502 | 6 |
| 5 | 438 | 54 | 2454 | 5 |
| 6 | 442 | 460 | 2452 | 6 |
| 7 | 447 | 352 | 3807 | 9 |
| 8 | 455 | 63 | 3775 | 8 |
| 9 | 462 | 254 | 2932 | 7 |
| 10 | 468 | 114 | 2773 | 6 |
| 11 | 473 | 327 | 2552 | 6 |
| 12 | 478 | 319 | 3320 | 8 |
| 13 | 485 | 55 | 2997 | 6 |
| 14 | 490 | 492 | 3241 | 8 |
| 15 | 497 | 149 | 4307 | 9 |

`sector * 512 + offset` gives the start. Every entry's start plus its length
equals the next entry's start, so the sixteen pictures occupy one contiguous
region from disk offset 203,776 to 258,920.

Sector-to-CHS conversion at `03196`-`031A8`:

```
03196  mov bx, 0
03199  inc bx
0319A  sub ax, 0x12                  ; 18 sectors per cylinder, both heads
0319D  jns 03199
0319F  dec bx
031A0  add ax, 0x12
031A3  mov word ptr [0x1303], bx     ; cylinder
031A7  inc ax
031A8  mov word ptr [0x1305], ax     ; sector
```

The load is issued as asset 27 of the table at `DS:136B`, whose descriptor has
destination `0x68B1` -- the same 512-byte window the bit reader indexes.
`031BD` copies the catalogue's second word into `[0xC73D]`, the stream cursor.

### Picture header

`0EE8F` is the only header reader, and it fetches bytes through `[0xC73D]`,
refilling from disk when the index passes `0x1FF`. That is the same cursor
`0FCCF` later uses for the compressed data, so header and bitstream are one
sequential stream and the header's end is exactly where decoding begins.

| bytes | contents |
|---|---|
| `0x2B` | preamble; `+0x20` = record count, `+0x21` = delta |
| per record | `x, y, w, h, rate, nframes`, 1 byte |
| | NUL-terminated ASCII animation script |
| | `nframes * 7`: source X word, source Y byte, 4 bytes |
| 3 | node count (big-endian), escape symbol |
| `ncode * 3` | tree data |

The record count is read at `0EF1F`, delta at `0EF27`. The per-record frame
count is `head[5]`, checked at `0EFFA`-`0F001`; it is not fixed.

Header fields for picture 1 match the values the running game held in memory:
two records, `(31,21) 40x17 rate 8C` with script
`10AG30A((10F10B5F|10C)|10D10ED)` and frames at source X 7/55/103/151/199/247
row 1, and `(43,44) 20x8 rate BE` with script `25A(:5A|B15CB)(:15A|5D)`.

### Tree reconstruction

Built by `0F052`-`0F0F6` in two passes over the header bytes:

```
0F052  mov al, byte ptr [bx + si]      ; pass 1: ncode*2 iterations,
0F05F  mov word ptr [bx + 0x6cb1], ax  ;   one header byte per word
0F069  shl ax, 1                       ;   loop bound is ncode*2
0F077  call 0EE8F                      ; advance ncode more bytes
0F0A1  test byte ptr [bp - 0xc], 0x80  ; pass 2: flag byte per word pair
0F0A7  mov cx, 0xffff                  ;   set -> negate (leaf)
0F0B2  and ax, 0x70                    ;   high bits of the first word
0F0B9  shl ax, cl                      ;   << 4
0F0C1  mul cx
0F0C7  test byte ptr [bp - 0xc], 8     ;   same for the second word
0F0D8  and ax, 7
0F0DF  shl ax, cl                      ;   << 8
```

So the tree occupies `ncode * 3` bytes: `ncode * 2` value bytes followed by
`ncode` flag bytes. Flag bits `0x70` and `0x07` supply the high bits of the two
words at index `i*2`; bits `0x80` and `0x08` negate them, which is the leaf
marker the bit reader tests with `or dx,dx / jns`.

Rebuilding picture 1's tree this way reproduces all 196 words of the table the
running game built at `0x18461`.

### Decode parameters

`0F100` clears `[0xC73C]` before the first `0FBF9` call and `0F11D` restores
the header value before the second, so the base picture decodes with delta 0
regardless of what the header specifies.

Per-picture values read from the sixteen headers:

| picture | escape | delta | node count |
|---|---|---|---|
| 0 | `FE` | `00` | 152 |
| 1 | `FE` | `0C` | 98 |
| 2 | `FE` | `09` | 99 |
| 3 | `FE` | `0C` | 115 |
| 4 | `FE` | `09` | 106 |
| 5 | `FE` | `09` | 91 |
| 6 | `FE` | `0B` | 69 |
| 7 | `FB` | `00` | 110 |
| 8 | `FB` | `00` | 124 |
| 9 | `FD` | `08` | 88 |
| 10 | `FE` | `00` | 97 |
| 11 | `FD` | `07` | 95 |
| 12 | `FD` | `08` | 80 |
| 13 | `FE` | `08` | 100 |
| 14 | `FE` | `09` | 100 |
| 15 | `FB` | `02` | 96 |

All sixteen base pictures are 144 x 112 at destination `(88, 80)`.

### Compression

Three layers, decoded by `0FBF9`-`0FD21`:

```
bitstream  --(Huffman, tree from the header)--> symbols
symbols    --(escape + run length)------------> nybbles
nybbles    --(delta, XOR into destination)----> packed 4bpp rows
```

Bit reader (`0FCCF`):

```
0FCD1  mov ah, byte ptr [0xc736]     ; restore bit count
0FCD5  mov al, byte ptr [0xc737]     ; restore partial byte
0FCDC  sub dx, dx
0FCDE  dec ah
0FCE0  jns 0FCFE
0FCE2  mov al, byte ptr [si + 0x68b1]
0FCE6  inc si
0FCE7  cmp si, 0x201                 ; window bound, checked after the fetch
0FCEB  jb  0FCFC
0FCF0  call 0305F                    ; refill from disk
0FCF6  mov si, 1
0FCF9  mov al, byte ptr [0x68b1]     ; reload al from offset 0
0FCFC  mov ah, 7
0FCFE  shl al, 1                     ; MSB out of al
0FD00  adc dx, 0
0FD05  shl bx, 1
0FD07  mov dx, word ptr [bx + 0x6cb1]
0FD0B  or  dx, dx
0FD0D  jns 0FCDE                     ; sign bit set -> leaf
0FD0F  mov byte ptr [0xc737], al     ; carry the partial byte forward
0FD12  mov byte ptr [0xc736], ah
0FD1A  mov ax, 0xffff
0FD1D  sub ax, dx                    ; symbol = 0xFFFF - dx
```

`al` is destroyed by `shl` as bits are consumed and `ah` persists across calls,
so a symbol can begin mid-byte; the state is the register pair, not a byte and
bit position. `dx` holds the node value between iterations, and the bit is
added to it before the next fetch: index = value + bit, values being word
indices.

Run length and nybble handling (`0FC3A`-`0FCB1`):

| site | effect |
|---|---|
| `0FC3A` | `xor [0xC730],1` -- one symbol supplies two pixels |
| `0FC41` | second half reuses the low nybble of `[0xC731]` |
| `0FC50` | symbol equal to `[0xC735]` starts a run |
| `0FC59` | next symbol is the run value |
| `0FC5F` | count starts at 4 |
| `0FC65` | accumulate further symbols while the byte is `0xFF` |
| `0FC7A` | high nybble taken by four `shr al,1` |
| `0FC82` | `sub al,[0xC73C]` then `and 0x0F` |
| `0FCA1` | `xor es:[di], al` -- output XORs into the destination |

Destination row addresses come from `DS:3E31` = `0x155E1`, holding
`0, 8192, 16384, 24576, 160, ...` -- four planes `0x2000` apart, 160 bytes per
row.

### Verification

Decoding picture 1 from the disk image and comparing against the bytes the
game wrote into `0x27FE0`: 3751 of 3751 (100%). The Huffman layer alone
decodes 5854 of 5854 symbols when the comparison excludes reads at `0FD07`
that fall outside the tree table (a small number of interrupt-cycle reads land
on that address).

`scripts/pirates_unpack.py` holds the decoder; `scripts/pirates_dump_pics.py`
walks the catalogue and writes all sixteen pictures using only the disk image.

### Disk 2

Both images carry a label string at offset 512: `0-PIRATE GAME DISK` on
`pirates_1.img`, `1-PIRATE GAME DISK` on `pirates_2.img`. Disk 1 has a custom
boot sector with no `55 AA` signature. Disk 2 has a FAT12 BPB and a valid
signature, but the FAT area holds the label string and the root directory area
holds `0xFF`-delimited name tables, so no filesystem is present on either.

| | disk 1 | disk 2 |
|---|---|---|
| pictures | 16 | 47 |
| compressed picture bytes | 55,144 | 152,299 |
| picture region | sectors 398-505 | sectors 20-317 |

Disk 2 sector map:

| sectors | contents |
|---|---|
| 0-6 | boot sector, label, name tables |
| 12-18 | unidentified |
| 20-317 | 47 compressed pictures |
| 318-611 | every byte `0xF6`, the IBM format filler; never read in the trace |
| 612-676 | event text |
| 677-719 | `0xF6` |

Counting non-zero sectors as used overstates occupancy on both disks, because
`0xF6` is non-zero. Disk 2 holds roughly 192 KB of content in 360 KB.

The catalogue at `DS:64B1` is replaced wholesale when the drive changes; the
record format, contiguity property and per-picture headers are identical. At
instruction 14,829,511 `0050:2AF9` writes 1 to `[0x3bc7]`, the drive number,
and every subsequent `INT 13h` targets drive 1.

The disk identity is checked at `02FF9`-`03019`: asset 30 of the `DS:136B`
table loads sector 1 to `0x68B1`, and `03015` compares its first byte against
`[0x11A4]`. The first byte of the label is the ASCII disk digit. The check
executes twice in the EGA trace, reading `'0'` at instruction 5,954,344 and
`'1'` at 14,842,799, both matching; the mismatch path at `0301B` does not
execute.

Decoding disk 2's catalogue with the same code yields 45 of 47 pictures. The
two failures are the entries whose compressed length is 145 bytes.

---

## Text encoding

All game text on both disks uses one encoding:

| byte | meaning |
|---|---|
| `0x81`-`0xFA` | lowercase letter or punctuation, value minus `0x20` |
| `0x20`-`0x7E` | uppercase, digits and punctuation, plain ASCII |
| `0x0D` | line break within a message |
| `0xFF` | end of string |
| `0x00` | padding |
| below `0x20`, not `0x0D` | runtime substitution placeholder |

`&` in the source data renders as an apostrophe: `governor&s`, `D&COLIGNY`.

Two storage forms appear. Event messages occupy fixed 256-byte slots, one
message per slot, zero-padded to the boundary, so the game indexes them by
number rather than scanning. Name and menu tables are packed runs of
`0xFF`-terminated strings with no padding.

Three consecutive slots on disk 2, at `0x53000`, `0x53100` and `0x53200`
(sectors 664-665):

```
You have captured the/royal Spanish treasure/fleet!  A flood of gold/
and jewels pours into/the hold of your ship.

You have captured the/Silver Train bearing/a fortune in silver/
from the mines of Peru!/The crew sings lustily/as they haul it aboard.

The once-proud town of/{02} is at your/mercy as the remainder/
of the garrison flees./Your crew begins to round/up gold and valuables.
```

The `{02}` is a substitution placeholder; the town name is spliced in at
display time.

### Name tables

Sectors 5-6 of disk 2 hold 112 `0xFF`-terminated entries, grouped by
nationality in the same order as the `E4 SPANISH E5 ENGLISH E6 FRENCH
E7 DUTCH E0 PIRATE` block on disk 1:

| entries | group | examples |
|---|---|---|
| 1-5 | Spanish | ENRIQUEZ, OROPESA, RAMIREZ, VERGARD, DE CASAS |
| 6-38 | English | FIELDING, MODYFORD, THATCHER, RACKHAM |
| 39-70 | French | RAYNALE, D&COLIGNY, LE GRAND, OLONAIS, LA SALLE |
| 71-102 | Dutch | VAAN RYHN, DE GRAFF, VAN HUSS, DE WITT, VAN KNUYT |
| 103-112 | ranks | MR., ENSIGN, CAPTAIN, MAJOR, COLONEL, ADMIRAL, BARON, COUNT, MARQUIS, DUKE |

### Extraction

`scripts/pirates_dump_text.py` scans both images and writes
`pirates/strings.txt` with byte offset, sector plus offset, and CHS for each
string. Counts: 476 strings on disk 1, 158 on disk 2.

Disk 1 carries the rank titles (`ENGLISH SEAHAWK`, `FRENCH CORSAIR`,
`SPANISH RENEGADE`), historical pirate names (`JOHN HAWKINS`, `FRANCIS
DRAKE`, `HENRY MORGAN`), configuration menus, the `Fatal Disk Error` handler,
and the credits at sector 191. Disk 2 carries the event messages.

The scan is a heuristic: a candidate is kept only if it is at least 12
characters, is at least 60% letters, and its words are mostly single-case or
title-case. Without that filter, compressed picture data yields short runs of
mixed-case letters that decode as plausible strings; an unfiltered scan of
both images returns 728 candidates, of which 94 are such false positives.

---

## Sailing model

Wind, points of sail and ship momentum. All addresses are `DS = 117B`.

### State

| item | address | notes |
|---|---|---|
| wind direction | `[0x3ff3]` = `0x157A3` | 0-255; only the high nybble is used |
| ship heading | `[0x3fe9]` = `0x15799` | 0-255; high nybble selects the sprite |
| ship speed | `[0x4009]` = `0x157B9` | |
| ship world X | `[0x3fe5]` = `0x15795` | word |
| ship world Y | `[0x3fe7]` = `0x15797` | word |
| ship class | `[0x3fef]` = `0x1579F` | 0-7, indexes the polar table |
| sail state | `[0x4075]` = `0x15825` | 0 = full sail, non-zero = battle sails |
| ordered heading | `[0x3b4d]` = `0x152FD` | target the heading eases toward |
| turn counter | `[0x400b]` = `0x157BB` | increments every ~31,500 instructions |

### Speed from the point of sail (`0C88C`-`0C8BF`)

```
0C88C  mov ax, [0x3fe9]        ; heading
0C88F  add ax, 8               ; round to nearest sector
0C892  sub ax, [0x3ff3]        ; relative to the wind
0C896  mov cl, 4
0C898  shr ax, cl
0C89A  and ax, 0x0f            ; -> point of sail, 0..15
0C89D  add ax, [0x4081]        ; + table base
0C8A1  mov bx, [0x3fef]        ; ship class
0C8A5  mov cl, 4
0C8A7  shl bx, cl              ; class * 16
0C8A9  add bx, ax
0C8AB  mov al, [bx]            ; polar entry (signed)
0C8AD  cwde
0C8AE  mov bx, 5
0C8B1  sub bx, [0x4075]        ; sail state
0C8B5  shr bx, 1               ; full sail -> +2
0C8B7  add ax, bx
0C8B9  mov bx, ax
0C8BB  shl ax, 1
0C8BD  add ax, bx              ; target speed = value * 3
```

`[0x4081]` holds the table base, observed `0x568C`.

### Polar tables (`DS:568C`)

Sixteen signed bytes per ship class, indexed by point of sail. Index 0 is
running before the wind, index 8 is head to wind; the table is symmetric
about that axis.

| class | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | 4 | 5 | 6 | 7 | 7 | 6 | 4 | 3 | 3 | 3 | 4 | 6 | 7 | 7 | 6 | 5 |
| 1 | 5 | 6 | 7 | 7 | 6 | 5 | 4 | 2 | 2 | 2 | 4 | 5 | 6 | 7 | 7 | 6 |
| 2 | 4 | 5 | 5 | 6 | 5 | 4 | 3 | 2 | 1 | 2 | 3 | 4 | 5 | 6 | 5 | 5 |
| 3 | 5 | 6 | 5 | 4 | 3 | 2 | 1 | 0 | -1 | 0 | 1 | 2 | 3 | 4 | 5 | 6 |
| 4 | 4 | 5 | 6 | 4 | 3 | 2 | 1 | 0 | -1 | 0 | 1 | 2 | 3 | 4 | 6 | 5 |
| 5 | 5 | 6 | 6 | 5 | 3 | 2 | 1 | 0 | -1 | 0 | 1 | 2 | 3 | 5 | 6 | 6 |
| 6 | 4 | 5 | 5 | 4 | 3 | 2 | 1 | 0 | -1 | 0 | 1 | 2 | 3 | 4 | 5 | 5 |
| 7 | 4 | 4 | 5 | 3 | 3 | 2 | 1 | 0 | -1 | 0 | 1 | 2 | 3 | 3 | 5 | 4 |

Classes 0-2 hold positive values at every point of sail, including head to
wind, and peak at index 3-4. Classes 3-7 are zero at index 7 and 9 and `-1`
at index 8, so a ship of those classes pointed into the wind is moved
backwards. Every row is symmetric about index 8.

### Momentum and integration (`0C8F9`-`0C92B`)

Heading and speed do not jump to their targets. Each is stepped by a fixed
increment toward the target, `0A9BB` returning the sign of the difference:

```
0C8F9  sar word ptr [0x3b4d], 1      ; ordered heading
0C8FD  mov ax, [0x3b4d]
0C900  sub ax, [0x4009]              ; minus current speed
0C904  call 0A9BB                    ; -> -1, 0 or +1
0C907  shl ax, 1                     ; step of 2
0C909  add [0x4009], ax
```

Heading uses the same pattern at `0C8E9`-`0C8F5` with `shl ax, 4`, a step of
16 -- one sixteenth of the compass per tick.

Position is then integrated through the sine table:

```
0C90D  mov cx, [0x4009]              ; speed
0C911  mov ax, [0x3fe9]
0C914  and ax, 0xf0                  ; heading, high nybble only
0C917  call 0AD8A                    ; sin
0C91A  add [0x3fe5], ax              ; X
0C91E  mov cx, [0x4009]
0C922  mov ax, [0x3fe9]
0C925  and ax, 0xf0
0C928  call 0ADA5                    ; cos
0C92B  sub [0x3fe7], ax              ; Y
```

### Trigonometry (`0AD8A`)

```
0AD8A  xor ah, ah
0AD8C  cmp ax, 0x80
0AD8F  jl  0AD96
0AD91  neg cx                        ; second half -> negate
0AD93  sub ax, 0x80
0AD96  mov bx, ax
0AD98  mov al, [bx - 0x4070]         ; table at DS:BF90
0AD9C  xor ah, ah
0AD9E  imul cx                       ; * magnitude
0ADA0  mov al, ah                    ; >> 8
0ADA2  mov ah, dl
```

The table at `DS:BF90` = `0x1D740` holds 128 bytes. Its values equal
`round(255 * sin(pi * k / 128))` for all 128 entries with zero error; the
maximum, 255, is at index 62. `0ADA5` is cosine, implemented as
`0AD8A(angle + 0x40)`.

### Wind shift (`0CC6F`-`0CC98`)

The wind is repointed when the low six bits of the turn counter are zero,
so once every 64 counter increments:

```
0CC6F  mov ax, [0x400b]
0CC72  and ax, 0x3f
0CC75  jne 0CC9B                     ; not this tick
0CC77  mov bx, 7
0CC7A  call 0AA57                    ; rand 0..6
0CC7D  add ax, 9
0CC80  mov bx, [0x3ff3]              ; current wind
0CC84  mov cl, 4
0CC86  shr bx, cl
0CC88  sub ax, bx
0CC8A  inc ax
0CC8B  sar ax, 1
0CC8D  mov cl, 4
0CC8F  shl ax, cl
0CC91  add ax, [0x3ff3]
0CC95  and ax, 0xff
0CC98  mov [0x3ff3], ax
```

`0AA57(bx)` is `rand() * bx >> 8`, uniform over `0..bx-1`. The new direction
is the current one plus `((rand(7) + 9 - (wind >> 4) + 1) >> 1) << 4`, so the
wind moves in whole sixteenths of the compass and is pulled toward a
prevailing quarter rather than walking freely.

Observed: wind set to 192 on entering the map (`0D15C`, `0AB69`), then
shifted by `0CC98` to 208 in the CGA trace and to 176 in the EGA trace.

### Clouds

Four cloud entities, each drawn as three sprites offset `(+30, +20)` and
`(-15, +20)` from the first (`0A6E4`-`0A706`). Sprite ID is 0x19 when the
cloud's type byte at `[bx + 0x4097]` is 5, otherwise 0x1C. Position comes
from parallel arrays indexed by cloud number: X low at `[bx + 0x409f]`, X
high at `[bx + 0x40a7]`, Y at `[bx + 0x40af]`, with `-0x18` and `-0x32`
applied as the draw offset.

Clouds are moved by `0CFBD`-`0D007` and respawned at X `0x150` when they
leave the window.

### Timing

`[0x400b]` increments every ~31,500 instructions, which is ~79 ms at the
397,522 instructions/second measured for this trace. A wind shift is
therefore possible about every 5 seconds of play.

---

## Audio

PC speaker, bit-banged. Three phase accumulators, two carrying pitch and one
acting as the note timer.

### Player (`11241`-`112C4`)

Entry stubs set a tune pointer and jump to `11241`. One observed:
`111E3  lea bx, [0x85]`.

Note fetch (`1124A`-`11265`):

```
mov bx, [0x0ad7]   ; song pointer
mov ax, [bx]       ; word 0 -> SI, duration; zero terminates
inc bx / inc bx
mov dx, [bx]       ; word 1
mov dh, dl         ; voice A period = low byte
mov dl, 2          ; seed counter A
inc bx / inc bx
mov cx, [bx]       ; word 2
mov bh, cl         ; voice B period = low byte
mov cl, 1          ; seed counter B
xor bl, bl         ; seed counter C
inc bx / inc bx
mov [0x0ad7], bx   ; advance
```

Record is 6 bytes: duration word, then two words whose **low bytes** are the
voice periods. The high bytes are not read.

| item | address (DS=`1038`) | notes |
|---|---|---|
| song pointer | `[0x0ad7]` = `0x10E57` | advances 6 bytes per note |
| tempo divisor | `[0x0adb]` = `0x10E5B` | observed value 1 |
| tune (intro) | `DS:0085` = `0x10405` | 7 records, all silent, duration 30 |
| tune (main) | `DS:0583` = `0x10903` | 34 records |

### Mixing loop (`1127D`-`112C4`)

Three identical accumulator blocks, one per voice:

```
sub  dl, 1      ; decrement counter
rcl  ax, 1      ; borrow -> AX bit 0
neg  ax         ; 0 or 0xFFFF -- branchless mask
and  al, dh     ; reload period if it underflowed
add  dl, al
```

Voice C (`bl`/`bh`) also decrements the duration in `SI` on borrow; when `SI`
reaches zero the next note is fetched. `bh` reloads to `0x64` at `112 7B`.

Output: voices OR together, are masked by `BP` (`0x2FF`, with bit 9 toggled
periodically), and are written to port `61h` twice per pass -- `mov al, 0x4c`
then the computed value. Bit 1 of port `61h` is the speaker line.

Both voices OR onto a single bit, so the speaker output is their combined
square-wave sum, not two independent channels.

An abort-check stub is called at `11245`. The byte at `0x11229` is
self-modified between `C3` (`ret`) and `90` (`nop`) -- the only code byte in
the trace observed to change.

### Timing

The player's tick rate was measured from records where both voice periods are
equal (both voices toggle together, so speaker transitions map to one period
unambiguously). Seven such notes give 78,288-85,148 Hz, spread ~8%.

Separately, port `61h` write pairs occur roughly every 31 instructions.

The main tune runs 10.0 seconds of emulated time at 4.77 MHz.

### Other audio path

PIT channel 2 (port `42h`) is written 662 times by `1038:0DCE`, separate from
the speaker bit-banging. Counter 0 is reprogrammed to `0x4DAE` (60 Hz) by
`1038:0C0C` and restored to the BIOS default by `1038:0D05`.

---

## Segments observed

| segment | base | contents |
|---|---|---|
| `0020` | `0x00200` | second-stage loader |
| `0050` | `0x00500` | main program code |
| `117B` | `0x117B0` | game state, map row table, tile graphics |
| `1038` | `0x10380` | audio player and song data |
| `1EB6` | `0x1EB60` | sprite atlas |
| `27FE` | `0x27FE0` | composed viewport buffer; EGA plane staging source |
| `3000` | `0x30000` | back buffer |
| `B800` | `0xB8000` | CGA video memory; EGA window in the observed mode |

The segment table is at `CS:0000` with `CS = 0050`. Values read from the EGA
trace:

| offset | value | base |
|---|---|---|
| `0` | `117B` | `0x117B0` |
| `2` | `1038` | `0x10380` |
| `4` | `1EB6` | `0x1EB60` |
| `6` | `27FE` | `0x27FE0` |
| `8` | `26BE` | `0x26BE0` |
| `A` | `B800` | `0xB8000` |
| `C` | `3000` | `0x30000` |

`01B7B` loads `DS` from `cs:[0]` and `ES` from `cs:[6]` before dispatching to
a tile renderer, so all three renderers read tiles from the same base.

In the EGA trace the video BIOS at `C0000` also executes (`C007F`-`C03DE`
among others); the CGA trace has no nodes there.

---

## Trace facts

### EGA plane capture

CPU-side write records cannot reconstruct EGA video memory: the byte on the
bus is transformed by set/reset, the ALU against the latches, the bit mask and
the plane mask before it lands, and write mode 1 discards the CPU data
entirely. The `PLNW` section records the post-pipeline byte per plane instead,
written from `ISA_EGA::on_mmio_write`.

Record layout (20 bytes on disk): `instr` u64, `off` u32, `cs` u16, `ip` u16,
`plane` u8, `data` u8, pad u16. `off` is an offset within the plane, not a
physical address, because the CPU-visible window moves with Graphics Misc bits
2-3.

`FastTrace.plane_snapshot(instr)` in `scripts/bcfg_fast.py` returns a
`(4, 65536)` array by scatter, the same way `snapshot()` builds the flat 1 MB
image.

### Trace sizes

| section | CGA trace | EGA trace |
|---|---|---|
| writes | 43,502,059 | 13,805,944 |
| reads | 19,912,723 | 16,502,146 |
| ports | 533,185 | 1,867,736 |
| states | 28,123,616 | 26,540,542 |
| exec | -- | 30,744,903 |
| planes | -- | 52,189,975 |

Plane write distribution across the four planes in the EGA trace:
13,507,748 / 13,163,246 / 12,501,348 / 13,017,633.

### Full-map render

`pirates/map_tiles.npy` (400 x 640 tile bytes, produced by interpreting
`0ABAA`) is adapter-independent, since `0ABAA` is shared. Rendering it through
the CGA bank at 16-byte stride gives `pirates/map_full.png`; through the EGA
bank at 32-byte stride gives `pirates/map_ega.png`. Both are 5120 x 3200.

Colour indices used across the whole EGA map: 0, 2, 6, 8, 10, 13, 14.
