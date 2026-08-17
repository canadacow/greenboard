// ============================================================
// Terrain build -- runs once on the CPU, uploads as a texture.
//
// This is the one part of the model that cannot be a fragment shader:
// droplet erosion is an iterative simulation where each droplet reads
// and writes a shared heightfield, depositing where earlier droplets
// cut. A fragment shader has no way to express that ordering.
//
// Everything else -- water, land, haze, clouds -- is GLSL.
// ============================================================

function buildTerrain() {
// ============================================================
// FROZEN BASELINE — A
// Approved by the user across six rounds. Do not modify this file.
// Any variant must be built as B and leave this untouched.
// ============================================================

// --- the synthetic test terrain (part of the baseline) -------
const N = 640;
// Fixed, not Math.random(): with a random seed every page load
// generated a different island, so a JS run and a GPU run could
// never be compared, and any measurement across reloads was
// measuring two different worlds.
const seed = 417.29;

function hash(x, y) {
  let h = Math.sin(x * 127.1 + y * 311.7 + seed) * 43758.5453;
  return h - Math.floor(h);
}
function noise(x, y) {
  const ix = Math.floor(x), iy = Math.floor(y);
  let fx = x - ix, fy = y - iy;
  fx = fx * fx * (3 - 2 * fx); fy = fy * fy * (3 - 2 * fy);
  const a = hash(ix, iy), b = hash(ix + 1, iy);
  const c = hash(ix, iy + 1), d = hash(ix + 1, iy + 1);
  return (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fy;
}
function fbm(x, y) {
  let v = 0, amp = 0.5;
  for (let i = 0; i < 6; i++) {
    v += amp * noise(x, y);
    const nx = 1.6 * x + 1.2 * y, ny = -1.2 * x + 1.6 * y;
    x = nx * 1.15; y = ny * 1.15; amp *= 0.5;
  }
  return v;
}

const H = new Float32Array(N * N);
for (let j = 0; j < N; j++) {
  for (let i = 0; i < N; i++) {
    const u = i / N * 6, v = j / N * 6;
    const dx = u - 2.6, dy = v - 3.2;
    let r = Math.sqrt(dx * dx + dy * dy * 1.25);
    r += (fbm(u * 1.1, v * 1.1) - 0.5) * 1.5;
    let h = (1.7 - r) * 900;
    const ex = u - 4.7, ey = v - 1.5;
    let r2 = Math.sqrt(ex * ex + ey * ey * 1.1)
           + (fbm(u * 1.6 + 9, v * 1.6) - 0.5) * 1.1;
    h = Math.max(h, (0.72 - r2) * 700);
    const bx = u - 4.4, by = v - 4.6;
    const rb = Math.sqrt(bx * bx + by * by * 0.8)
             + (fbm(u * 2.2 + 3, v * 2.2) - 0.5) * 0.8;
    h = Math.max(h, (0.85 - rb) * 260 - 175);
    h = Math.max(h, -300 - (u * 0.5 + v * 0.9) * 620);
    h += (fbm(u * 3.5 + 21, v * 3.5) - 0.5) * 90;
    H[j * N + i] = h;
  }
}
// ---- hydraulic erosion ------------------------------------------
// The generated field above is three smooth cones and one fbm layer: no
// ridgelines, no valleys, no drainage. Droplet erosion carves it into
// terrain. Droplet size is drawn from a power law so a few long-lived
// ones cut trunk valleys while many small ones cut tributary detail --
// with uniform droplets every valley comes out the same width, which
// reads as a repeating pattern rather than as an island.

// Bilinear sample and its gradient, so a droplet can sit between cells.
function sampleH(x, y) {
  const xi = Math.max(0, Math.min(N - 2, Math.floor(x)));
  const yi = Math.max(0, Math.min(N - 2, Math.floor(y)));
  const fx = x - xi, fy = y - yi;
  const o = yi * N + xi;
  const h00 = H[o], h10 = H[o + 1], h01 = H[o + N], h11 = H[o + N + 1];
  return {
    h: h00 * (1 - fx) * (1 - fy) + h10 * fx * (1 - fy)
     + h01 * (1 - fx) * fy + h11 * fx * fy,
    gx: (h10 - h00) * (1 - fy) + (h11 - h01) * fy,
    gy: (h01 - h00) * (1 - fx) + (h11 - h10) * fx,
    xi, yi, fx, fy
  };
}

// Deposit or erode across the four cells a droplet straddles, so the
// result is smooth rather than stippled.
function depositH(s, amt) {
  const o = s.yi * N + s.xi;
  H[o]         += amt * (1 - s.fx) * (1 - s.fy);
  H[o + 1]     += amt * s.fx * (1 - s.fy);
  H[o + N]     += amt * (1 - s.fx) * s.fy;
  H[o + N + 1] += amt * s.fx * s.fy;
}

function erodeH(s, amt, r) {
  let tot = 0;
  const x0 = Math.max(1, s.xi - r), x1 = Math.min(N - 2, s.xi + r);
  const y0 = Math.max(1, s.yi - r), y1 = Math.min(N - 2, s.yi + r);
  for (let y = y0; y <= y1; y++)
    for (let x = x0; x <= x1; x++) {
      const dx = x - s.xi - s.fx, dy = y - s.yi - s.fy;
      const w = Math.max(0, r - Math.sqrt(dx * dx + dy * dy));
      tot += w;
    }
  if (tot <= 0) return;
  for (let y = y0; y <= y1; y++)
    for (let x = x0; x <= x1; x++) {
      const dx = x - s.xi - s.fx, dy = y - s.yi - s.fy;
      const w = Math.max(0, r - Math.sqrt(dx * dx + dy * dy));
      if (w > 0) H[y * N + x] -= amt * w / tot;
    }
}

(function runErosion() {
  // A deterministic droplet sequence -- no Math.random, so A/B rounds are
  // reproducible and the same terrain appears every refresh.
  let seed = 1337;
  const rnd = () => (seed = (seed * 1103515245 + 12345) & 0x7fffffff)
                    / 0x7fffffff;

  const DROPS    = 110000;
  const LIFE     = 56;      // max steps before a droplet gives up
  const INERTIA  = 0.24;    // how much a droplet keeps its heading
  const CAPACITY = 5.4;     // sediment carried per unit slope * speed
  const ERODE    = 0.42;
  const DEPOSIT  = 0.11;
  const EVAP     = 0.022;
  const GRAV     = 5.0;
  const RADIUS   = 3;
  const MINSLOPE = 0.008;

  // Scale variety. With every droplet identical, every valley comes out
  // the same width -- measured at median 4 px, p90 7, which is the
  // patterned read: no major drainages, no minor tributaries, one scale
  // everywhere. Real catchments are heavy-tailed, a few big rivers and
  // very many small ones, so the droplets are drawn that way: most are
  // small and cut fine detail, a few are large, long-lived and carve the
  // trunk valleys that the small ones then feed into.
  for (let d = 0; d < DROPS; d++) {
    let x = rnd() * (N - 3) + 1, y = rnd() * (N - 3) + 1;
    // a power-law size draw: cheap, and heavy-tailed the way catchments are
    const q = rnd();
    const big = Math.pow(q, 2.6);           // few large, many small
    const rad = 1 + Math.round(big * 7);    // erosion radius 1..8
    const life = Math.round(LIFE * (0.35 + big * 2.4));
    const vol = 0.45 + big * 2.2;           // larger droplets carry more

    let dx = 0, dy = 0, spd = 1, water = vol, sed = 0;

    for (let l = 0; l < life; l++) {
      const s = sampleH(x, y);
      // steer downhill, but carry some momentum so channels run straight
      dx = dx * INERTIA - s.gx * (1 - INERTIA);
      dy = dy * INERTIA - s.gy * (1 - INERTIA);
      const len = Math.sqrt(dx * dx + dy * dy);
      if (len < 1e-6) break;
      dx /= len; dy /= len;
      const nx = x + dx, ny = y + dy;
      if (nx < 1 || nx >= N - 2 || ny < 1 || ny >= N - 2) break;

      const ns = sampleH(nx, ny);
      const drop = ns.h - s.h;             // negative going downhill

      // Below sea level the droplet has arrived: dump its load, which
      // is what builds a delta at a river mouth.
      if (s.h < 0) { depositH(s, sed); break; }

      const cap = Math.max(-drop, MINSLOPE) * spd * water * CAPACITY;
      if (sed > cap || drop > 0) {
        // slowing down, or running uphill: drop sediment. Uphill it can
        // only fill the pit it is sitting in, never more.
        const amt = drop > 0 ? Math.min(drop, sed) : (sed - cap) * DEPOSIT;
        depositH(s, amt);
        sed -= amt;
      } else {
        // capacity to spare: cut. Never cut deeper than the drop, or the
        // droplet digs a pit under itself instead of a channel.
        const amt = Math.min((cap - sed) * ERODE, -drop);
        erodeH(s, amt, rad);
        sed += amt;
      }

      spd = Math.sqrt(Math.max(0, spd * spd + (-drop) * GRAV));
      water *= (1 - EVAP);
      x = nx; y = ny;
    }
  }
})();

const hAt = (i, j) => H[Math.max(0, Math.min(N - 1, j)) * N
                      + Math.max(0, Math.min(N - 1, i))];

const LAND = new Float32Array(N * N);
for (let k = 0; k < N * N; k++) LAND[k] = H[k] > 0 ? 1 : 0;
const BL = new Float32Array(N * N);
for (let pass = 0; pass < 3; pass++) {
  const src = pass === 0 ? LAND : BL;
  for (let j = 0; j < N; j++)
    for (let i = 0; i < N; i++) {
      let s = 0, n = 0;
      for (let dj = -3; dj <= 3; dj += 3)
        for (let di = -3; di <= 3; di += 3) {
          const jj = Math.max(0, Math.min(N - 1, j + dj));
          const ii = Math.max(0, Math.min(N - 1, i + di));
          s += src[jj * N + ii]; n++;
        }
      BL[j * N + i] = s / n;
    }
}

const SUN = (() => { const v = [-0.55, -0.62, 0.56];
  const L = Math.hypot(...v); return v.map(c => c / L); })();

// Step toward the sun and see whether anything rises high enough to
// block it. Steps lengthen quadratically so a few samples reach far.


// Ground low relative to its surroundings sees less of the sky.




// --- WATER A: directional waves -----------------------------
// Promoted from variant B after side-by-side approval. Seascape's
// sea_octave was a product of two 1-D periodic functions, i.e. a grid by
// construction, which is why it tiled from directly above. This is a sum
// of plane waves at scattered angles instead -- nothing axis-aligned, so
// there is no lattice.

const WIND_DIR = 2.1;          // radians the swell travels toward

// A fuller spectrum: 32 trains rather than 14, over a wider band of
// wavelengths, with the short waves scattering much more widely in
// direction than the long swell -- as they do in a real sea.
const NWAVE = 32;

const WAVES = (() => {
  const w = [];
  let s = 98765;
  const rnd = () => { s = (s * 1103515245 + 12345) & 0x7fffffff;
                      return s / 0x7fffffff; };
  for (let i = 0; i < NWAVE; i++) {
    const t = i / (NWAVE - 1);
    // wavelengths over a wider band than the baseline, longest first
    const lambda = 3.4 * Math.pow(0.845, i) * (0.8 + rnd() * 0.4);
    // short waves scatter much more widely than long swell
    const spread = 0.30 + t * 1.7;
    const ang = WIND_DIR + (rnd() - 0.5) * 2 * spread;
    const amp = Math.pow(lambda, 1.15);
    w.push({ kx: Math.cos(ang) * (Math.PI * 2 / lambda),
             ky: Math.sin(ang) * (Math.PI * 2 / lambda),
             amp: amp, ph: rnd() * Math.PI * 2 });
  }
  const tot = w.reduce((a, x) => a + x.amp, 0);
  w.forEach(x => x.amp /= tot);
  return w;
})();


  // ---- pack the heightfield into an RGBA texture -------------------
  // height = (r * 256 + g) * 16 - 2048, covering -2048..+14336 m at 16 m
  // resolution in a byte texture -- no float extension needed.
  const data = new Uint8Array(N * N * 4);
  for (let k = 0; k < N * N; k++) {
    const q = Math.max(0, Math.min(65535, Math.round((H[k] + 2048) / 16)));
    data[k * 4]     = (q >> 8) & 255;
    data[k * 4 + 1] = q & 255;
    data[k * 4 + 2] = 0;
    data[k * 4 + 3] = 255;
  }

  // ---- the wave trains ---------------------------------------------
  // Uniforms, not a texture: the shortest waves have wavenumbers near
  // 200, and quantising phase to 8 bits would shift crests visibly.
  const wave = new Float32Array(NWAVE * 4);
  for (let i = 0; i < NWAVE; i++) {
    const w = WAVES[i];
    wave[i * 4] = w.kx; wave[i * 4 + 1] = w.ky;
    wave[i * 4 + 2] = w.ph; wave[i * 4 + 3] = w.amp;
  }

  return { H: { data: data, n: N }, wave: wave, nwave: NWAVE };
}
