"""Build a web viewer for the Pirates! scene pictures.

Emits a single self-contained HTML file holding every picture as raw 4bpp
colour indices, so colour 13 can be re-selected in the browser.

Index 13 is a per-picture recolour slot: each picture names up to four
candidate colours in a group at DS:9BC1-9BFC, and the scene picks one with
the variant selector [0x9E4] (see "Per-picture recolour" in STRUCTURE.md).
Pictures whose table entry is zero render index 13 as black.

Usage:
    python scripts/pirates_pic_viewer.py [out.html]
"""

import base64
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np
import pirates_dump_pics as P
import pirates_cels as C

DS = 0x117B0
PIC_TABLE = 0x9B35          # word per picture; 0 = index 13 is black
COLOUR_NAMES = [
    'black', 'blue', 'green', 'cyan', 'red', 'magenta', 'brown', 'light gray',
    'dark gray', 'light blue', 'light green', 'light cyan', 'light red',
    'light magenta', 'yellow', 'white',
]

# Attribute registers in force through the 16-colour phase. Index 13 is left
# out: the viewer substitutes it.
ATTR = [0x00, 0x01, 0x02, 0x00, 0x04, 0x05, 0x06, 0x07,
        0x10, 0x11, 0x12, 0x13, 0x14, 0x00, 0x16, 0x17]


def rgbi(attr_value):
    """Attribute register to RGB, per ega_color() in ega_display.cpp."""
    idx = (((attr_value >> 4) & 1) << 3) | (attr_value & 7)
    i = (idx >> 3) & 1
    r = ((idx >> 2) & 1) * 0xAA + i * 0x55
    g = ((idx >> 1) & 1) * 0xAA + i * 0x55
    b = ((idx >> 0) & 1) * 0xAA + i * 0x55
    if idx == 6:
        g = 0x55
    return [r, g, b]


def colour_to_attr(colour_index):
    """Colour index 0-15 to its attribute register value (020D7-020DD)."""
    if colour_index >= 8:
        return 0x10 | (colour_index & 7)
    return colour_index


def variants_for(mem, picture_index):
    """The four candidate colours for index 13, or None if the entry is zero."""
    base = DS + PIC_TABLE + picture_index * 2
    ptr = int(mem[base]) | (int(mem[base + 1]) << 8)
    if not ptr:
        return None
    return [int(mem[DS + ptr + k]) & 0x0F for k in range(4)]


def decode_all(disk_path, catalogue):
    """Decode every picture plus its animation cels.

    The cels continue the same bitstream immediately after the base picture,
    so one pass yields both. Returns (index, base 144x112, header,
    full 320x200, 32-byte CGA table).

    The CGA table is the first 32 bytes of the preamble: two bytes per
    colour, the second being the first with its nybbles swapped. The game
    copies this block to DS:6AB1 and expands it into its four runtime dither
    tables at 0EEFF. See cgaMap() in the emitted page.
    """
    disk = open(disk_path, 'rb').read()
    out = []
    for i, entry in enumerate(catalogue):
        try:
            h, dest, _, _ = C.decode_picture(disk, entry[0], entry[1])
        except Exception:
            continue
        img = C.to_image(dest)
        at = entry[0] * 512 + entry[1]
        out.append((i, img[80:192, 88:232], h, img, disk[at:at + 32]))
    return out


def pack(indices):
    """144x112 indices -> base64 of packed nybble pairs (8064 bytes each).

    Stored uncompressed: the browser has no inflate without a library, and
    63 pictures at 8 KB is small enough to inline.
    """
    flat = indices.reshape(-1)
    packed = ((flat[0::2] << 4) | flat[1::2]).astype(np.uint8)
    return base64.b64encode(packed.tobytes()).decode()


def pack_rect(img, x, y, w, h):
    """Crop a cel out of the decoded 320x200 page and pack it."""
    sub = img[y:y + h, x:x + w]
    flat = sub.reshape(-1)
    if len(flat) & 1:
        flat = np.append(flat, 0)
    packed = ((flat[0::2] << 4) | flat[1::2]).astype(np.uint8)
    return base64.b64encode(packed.tobytes()).decode()


HTML = """<!doctype html>
<meta charset="utf-8">
<title>Pirates! scene pictures</title>
<style>
 :root { color-scheme: dark; }
 body { margin:0; background:#14161a; color:#c9d1d9;
        font:13px/1.5 ui-monospace,Menlo,Consolas,monospace; }
 header { padding:12px 16px; border-bottom:1px solid #2a2f37;
          display:flex; gap:20px; align-items:center; flex-wrap:wrap; }
 h1 { font-size:14px; margin:0; font-weight:600; letter-spacing:.02em; }
 .muted { color:#7d8590; }
 main { display:flex; gap:16px; padding:16px; align-items:flex-start; }
 #grid { display:grid; gap:8px; flex:1;
         grid-template-columns:repeat(auto-fill,minmax(160px,1fr)); }
 .cell { background:#1c2027; border:1px solid #2a2f37; border-radius:4px;
         padding:6px; cursor:pointer; }
 .cell.sel { border-color:#58a6ff; }
 .cell canvas { width:100%; image-rendering:pixelated; display:block; }
 /* 320x200 filling a 4:3 frame: pixels are 1.2x taller than wide, so a
    144x112 picture displays at 144 : 112*1.2 = 6:5.6. */
 body.ar .cell canvas { aspect-ratio: 144 / 134.4; }
 body.ar aside > canvas { aspect-ratio: 144 / 134.4; }
 body.ar .cel canvas { transform-origin: top left; }
 .cap { margin-top:4px; font-size:11px; color:#7d8590;
        display:flex; justify-content:space-between; }
 .has13 { color:#d29922; }
 aside { width:340px; position:sticky; top:16px; }
 aside > canvas { width:100%; image-rendering:pixelated;
                  border:1px solid #2a2f37; border-radius:4px; }
 .swatches { display:flex; gap:6px; margin-top:10px; flex-wrap:wrap; }
 .sw { display:flex; align-items:center; gap:6px; padding:5px 8px;
       background:#1c2027; border:1px solid #2a2f37; border-radius:4px;
       cursor:pointer; font-size:11px; }
 .sw.on { border-color:#58a6ff; background:#20262e; }
 .chip { width:14px; height:14px; border:1px solid #444; border-radius:2px; }
 .note { margin-top:10px; font-size:11px; color:#7d8590; }
 .rec { margin-top:12px; border-top:1px solid #2a2f37; padding-top:8px; }
 .rec h3 { font-size:11px; margin:0 0 2px; font-weight:600; color:#c9d1d9; }
 .rec .scr { font-size:11px; color:#d29922; word-break:break-all; }
 .cels { display:flex; gap:6px; flex-wrap:wrap; margin-top:6px; }
 .cel { text-align:center; }
 .cel canvas { image-rendering:pixelated; background:#0d1117;
               border:1px solid #2a2f37; display:block; }
 .cel span { font-size:10px; color:#7d8590; }
 label { font-size:12px; }
 button, select { font:12px ui-monospace,Menlo,Consolas,monospace;
                  background:#1c2027; color:#c9d1d9; border:1px solid #2a2f37;
                  border-radius:4px; padding:4px 10px; cursor:pointer; }
 button:hover { border-color:#58a6ff; }
</style>
<header>
  <h1>Pirates! scene pictures</h1>
  <span class="muted" id="count"></span>
  <label><input type="checkbox" id="only13"> only pictures using index 13</label>
  <label><input type="checkbox" id="aspect" checked> 4:3 aspect (1.2&times; vertical)</label>
  <label><input type="checkbox" id="cga"> CGA (4-colour)</label>
  <span class="muted">144&times;112, EGA RGBI</span>
  <span style="margin-left:auto"></span>
  <button id="copy">copy</button>
  <button id="save">save PNG</button>
</header>
<main>
  <div id="grid"></div>
  <aside>
    <canvas id="big" width="144" height="112"></canvas>
    <div id="title" style="margin-top:8px;font-weight:600"></div>
    <div id="meta" class="muted" style="font-size:11px"></div>
    <div class="swatches" id="swatches"></div>
    <div class="note" id="note"></div>
    <div id="cels"></div>
  </aside>
</main>
<script>
const DATA = __DATA__;
const PAL  = __PAL__;          // 16 RGB triples, index 13 is a placeholder
const PAL_FULL = __PALFULL__;  // all 16 colours, for the variant swatches
const NAMES = __NAMES__;

// EGA colour index -> CGA pixel value. The map is PER PICTURE: the first 32
// bytes of every picture's preamble are its CGA conversion table, and the
// game rebuilds its runtime tables from them on each scene load.
//
// Builder at 0EEFF: cx=16, si=[0xC738] (the header block), bx=0xD363, and
// for each colour it calls 0EEBE:
//     lodsb / push ax / and al,0F0 / mov ah,al / shr ah,cl / or al,ah
//     mov [bx],al                     ; even dither cell
//     pop ax / and al,0Fh / mov ah,al / shl ah,cl / or al,ah
//     mov [bx+10h],al                 ; odd dither cell
// So one header byte per colour: high nybble = even cell, low nybble = odd
// cell, each doubled to fill the byte. The nybble is 0/5/A/F, i.e. a 2-bit
// CGA value replicated -- which is why the converter's masks (0xC0/0x30/
// 0x0C/0x03) read the same value wherever the pixel lands in the byte.
//
// The converter itself is at 1002A-100DE: two pixels per source byte, four
// CGA pixels per output byte, each pixel indexing one of four tables at
// DS:D363/D373/D383/D393 selected by row parity (CGA bank, y & 1) and
// column parity. D363 == D393 and D373 == D383, so the cell reduces to
// (x + y) & 1.
//
// Each picture's 32 bytes are stored per-entry as `cga`, decoded here into
// 16 [evenCell, oddCell] pairs.
function cgaMap(pic) {
  const raw = atob(pic.cga);
  const m = [];
  for (let i = 0; i < 16; i++) {
    const b = raw.charCodeAt(i * 2);
    m.push([(b >> 6) & 3, (b >> 2) & 3]);
  }
  return m;
}
// The palette Pirates! programs, read from bench_trace_cga.bcfg: mode 0x2E
// (BW bit set) with colour select 0x20 at every picture decode. The BW bit
// overrides the palette choice, selecting ISA_CGA::GFX_PALETTES[4] =
// {0, 3, 4, 7}, and colour-select bits 0-3 are 0 so the background is black.
//   0 -> PALETTE[0] black    1 -> PALETTE[3] cyan
//   2 -> PALETTE[4] red      3 -> PALETTE[7] light gray
// Colour select 0x21 also occurs, but only from instruction 20.5M onward on
// the sailing map -- never while a picture is on screen.
const CGA_PAL = [[0,0,0], [0,170,170], [170,0,0], [170,170,170]];
const W = 144, H = 112;

function unpack(pic) {
  const raw = atob(pic.d);
  const bytes = new Uint8Array(raw.length);
  for (let i = 0; i < raw.length; i++) bytes[i] = raw.charCodeAt(i);
  const px = new Uint8Array(W * H);
  for (let i = 0; i < W * H; i += 2) {
    const b = bytes[i >> 1];
    px[i] = b >> 4; px[i + 1] = b & 15;
  }
  return px;
}

function toCga(map, v, x, y) {
  return map[v][(x + y) & 1];
}

function draw(cv, px, c13, w, h, map) {
  w = w || W; h = h || H;
  const ctx = cv.getContext('2d');
  const im = ctx.createImageData(w, h);
  const cga = document.getElementById('cga').checked && map;
  for (let i = 0; i < w * h; i++) {
    const v = px[i];
    let c;
    if (cga) {
      c = CGA_PAL[toCga(map, v, i % w, (i / w) | 0)];
    } else {
      c = (v === 13) ? c13 : PAL[v];
    }
    im.data[i*4] = c[0]; im.data[i*4+1] = c[1];
    im.data[i*4+2] = c[2]; im.data[i*4+3] = 255;
  }
  ctx.putImageData(im, 0, 0);
}

let sel = 0, variant = 0;
const grid = document.getElementById('grid');
const cells = [];

DATA.forEach((pic, n) => {
  pic.px = unpack(pic);
  pic.map = pic.cga ? cgaMap(pic) : null;
  pic.uses13 = pic.px.some(v => v === 13);
  const d = document.createElement('div');
  d.className = 'cell';
  const cv = document.createElement('canvas');
  cv.width = W; cv.height = H;
  d.appendChild(cv);
  const cap = document.createElement('div');
  cap.className = 'cap';
  cap.innerHTML = '<span>' + pic.disk + ':' + pic.idx + '</span>' +
    (pic.uses13 ? '<span class="has13">' + pic.n13 + ' px</span>' : '');
  d.appendChild(cap);
  d.onclick = () => { sel = n; variant = 0; render(); };
  grid.appendChild(d);
  cells.push({ el: d, cv });
});

function c13For(pic, v) {
  if (!pic.group) return PAL[0];
  return PAL_FULL[pic.group[v]];
}

function render() {
  const pic = DATA[sel];
  DATA.forEach((p, n) => {
    draw(cells[n].cv, p.px, c13For(p, n === sel ? variant : 0),
         0, 0, p.map);
    cells[n].el.classList.toggle('sel', n === sel);
    cells[n].el.style.display =
      (document.getElementById('only13').checked && !p.uses13) ? 'none' : '';
  });
  draw(document.getElementById('big'), pic.px, c13For(pic, variant),
       0, 0, pic.map);
  document.getElementById('title').textContent =
    pic.disk + ' picture ' + pic.idx;
  document.getElementById('meta').textContent =
    'sector ' + pic.sector + ' +' + pic.off + '  ' + pic.len + ' bytes' +
    (pic.uses13 ? '  |  ' + pic.n13 + ' px use index 13' : '  |  no index 13');
  const sw = document.getElementById('swatches');
  sw.innerHTML = '';
  if (pic.group) {
    pic.group.forEach((c, i) => {
      const b = document.createElement('div');
      b.className = 'sw' + (i === variant ? ' on' : '');
      const rgb = PAL_FULL[c];
      b.innerHTML = '<span class="chip" style="background:rgb(' + rgb +
                    ')"></span>' + i + ': ' + NAMES[c];
      b.onclick = () => { variant = i; render(); };
      sw.appendChild(b);
    });
    document.getElementById('note').textContent =
      'Variant selector [0x9E4]; group at DS:' + pic.groupAddr.toString(16).toUpperCase();
  } else {
    document.getElementById('note').textContent =
      'Table entry is zero: index 13 renders black.';
  }
  document.getElementById('count').textContent =
    DATA.length + ' pictures';
  drawCels(pic, c13For(pic, variant));
}

function drawCels(pic, c13) {
  const host = document.getElementById('cels');
  host.innerHTML = '';
  if (!pic.recs || !pic.recs.length) return;
  pic.recs.forEach((r, ri) => {
    const box = document.createElement('div');
    box.className = 'rec';
    box.innerHTML = '<h3>record ' + ri + ' &mdash; dest (' + r.x + ',' + r.y +
      ') ' + r.w + '&times;' + r.h + ', rate 0x' +
      r.rate.toString(16).toUpperCase() + '</h3>' +
      '<div class="scr">' + (r.script || '(none)') + '</div>';
    const strip = document.createElement('div');
    strip.className = 'cels';
    r.cels.forEach((c, ci) => {
      const wrap = document.createElement('div');
      wrap.className = 'cel';
      const cv = document.createElement('canvas');
      cv.width = c.w; cv.height = c.h;
      const scale = Math.max(1, Math.min(4, Math.floor(64 / c.w)));
      const vy = document.getElementById('aspect').checked ? 1.2 : 1;
      cv.style.width = (c.w * scale) + 'px';
      cv.style.height = (c.h * scale * vy) + 'px';
      const raw = atob(c.d);
      const bytes = new Uint8Array(raw.length);
      for (let i = 0; i < raw.length; i++) bytes[i] = raw.charCodeAt(i);
      const ctx = cv.getContext('2d');
      const im = ctx.createImageData(c.w, c.h);
      const cgaOn = document.getElementById('cga').checked && pic.map;
      for (let i = 0; i < c.w * c.h; i++) {
        const v = (i & 1) ? (bytes[i >> 1] & 15) : (bytes[i >> 1] >> 4);
        const col = cgaOn
          ? CGA_PAL[toCga(pic.map, v,
                          c.x + (i % c.w), c.y + ((i / c.w) | 0))]
          : ((v === 13) ? c13 : PAL[v]);
        im.data[i*4] = col[0]; im.data[i*4+1] = col[1];
        im.data[i*4+2] = col[2]; im.data[i*4+3] = 255;
      }
      ctx.putImageData(im, 0, 0);
      wrap.appendChild(cv);
      const lab = document.createElement('span');
      lab.textContent = String.fromCharCode(65 + ci);
      wrap.appendChild(lab);
      strip.appendChild(wrap);
    });
    box.appendChild(strip);
    host.appendChild(box);
  });
}

// Export at 1:1. The on-screen canvas is 144x112 square pixels stretched by
// the stylesheet, so copying it directly yields the unstretched image; this
// bakes the 4:3 correction into real rows instead.
//
// 112 * 1.2 = 134.4, so the row map duplicates every fifth row and nothing
// else. Pixels are copied, never blended.
function exportCanvas() {
  const src = document.getElementById('big');
  const sd = src.getContext('2d').getImageData(0, 0, W, H).data;
  const stretch = document.getElementById('aspect').checked;
  const oh = stretch ? Math.round(H * 1.2) : H;
  const cv = document.createElement('canvas');
  cv.width = W; cv.height = oh;
  const ctx = cv.getContext('2d');
  const im = ctx.createImageData(W, oh);
  for (let y = 0; y < oh; y++) {
    const syi = stretch ? Math.min(H - 1, (y / 1.2) | 0) : y;
    for (let x = 0; x < W; x++) {
      const si = (syi * W + x) * 4, di = (y * W + x) * 4;
      im.data[di] = sd[si]; im.data[di+1] = sd[si+1];
      im.data[di+2] = sd[si+2]; im.data[di+3] = 255;
    }
  }
  ctx.putImageData(im, 0, 0);
  return cv;
}

function exportName() {
  const pic = DATA[sel];
  const cga = document.getElementById('cga').checked ? '_cga' : '';
  return 'pirates_' + pic.disk + '_' + pic.idx + cga + '.png';
}

document.getElementById('save').onclick = () => {
  const a = document.createElement('a');
  a.download = exportName();
  a.href = exportCanvas().toDataURL('image/png');
  a.click();
};

document.getElementById('copy').onclick = () => {
  const btn = document.getElementById('copy');
  exportCanvas().toBlob(b => {
    navigator.clipboard.write([new ClipboardItem({'image/png': b})])
      .then(() => { btn.textContent = 'copied'; })
      .catch(() => { btn.textContent = 'blocked'; })
      .then(() => setTimeout(() => { btn.textContent = 'copy'; }, 1200));
  });
};

document.getElementById('only13').onchange = render;
const arBox = document.getElementById('aspect');
function applyAspect() {
  document.body.classList.toggle('ar', arBox.checked);
  render();
}
arBox.onchange = applyAspect;
document.getElementById('cga').onchange = render;
applyAspect();
</script>
"""


def main():
    out_path = sys.argv[1] if len(sys.argv) > 1 else 'pirates/pics/viewer.html'

    from bcfg_fast import FastTrace
    trace = FastTrace('bench_trace_ega.bcfg')
    mem = np.array(trace.snapshot(23_000_000), dtype=np.uint8)

    cat2 = json.load(open('scratch/cat2.json'))
    sets = [('disk1', 'assets/pirates_1.img', P.CAT),
            ('disk2', 'assets/pirates_2.img', cat2)]

    payload = []
    for label, img_path, catalogue in sets:
        for idx, indices, hdr, full, cga in decode_all(img_path, catalogue):
            entry = catalogue[idx]
            group = variants_for(mem, idx)
            base = DS + PIC_TABLE + idx * 2
            ptr = int(mem[base]) | (int(mem[base + 1]) << 8)
            payload.append({
                'disk': label,
                'idx': idx,
                'sector': entry[0],
                'off': entry[1],
                'len': entry[2],
                'n13': int((indices == 13).sum()),
                'group': group,
                'groupAddr': ptr,
                'cga': base64.b64encode(cga).decode(),
                'd': pack(indices),
                'recs': [{
                    'x': r['x'], 'y': r['y'], 'w': r['w'], 'h': r['h'],
                    'rate': r['rate'], 'script': r['script'],
                    'cels': [{'x': f['x'], 'y': f['y'],
                              'w': f['w'], 'h': f['h'],
                              'd': pack_rect(full, f['x'], f['y'],
                                             f['w'], f['h'])}
                             for f in r['frames'] if f['w'] and f['h']],
                } for r in hdr['recs']],
            })

    pal = [rgbi(ATTR[i]) for i in range(16)]
    pal_full = [rgbi(colour_to_attr(i)) for i in range(16)]

    html = (HTML
            .replace('__DATA__', json.dumps(payload))
            .replace('__PAL__', json.dumps(pal))
            .replace('__PALFULL__', json.dumps(pal_full))
            .replace('__NAMES__', json.dumps(COLOUR_NAMES)))

    os.makedirs(os.path.dirname(out_path) or '.', exist_ok=True)
    open(out_path, 'w').write(html)
    print('%d pictures -> %s (%.1f KB)'
          % (len(payload), out_path, os.path.getsize(out_path) / 1024))


if __name__ == '__main__':
    main()
