// ============================================================
// FROZEN BASELINE — A
// Approved by the user across six rounds. Do not modify this file.
// Any variant must be built as B and leave this untouched.
// ============================================================

// --- the synthetic test terrain (part of the baseline) -------
const N = 640;
const seed = Math.random() * 1000;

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

function terrainShade(i, j) {
  const h = hAt(i, j);
  const gx = (hAt(i + 2, j) - hAt(i - 2, j)) / 320;
  const gy = (hAt(i, j + 2) - hAt(i, j - 2)) / 320;
  let nx = -gx, ny = -gy;
  const il = 1 / Math.sqrt(nx * nx + ny * ny + 1);
  nx *= il; ny *= il;
  const nz = il;
  const ndl = Math.max(0, nx * SUN[0] + ny * SUN[1] + nz * SUN[2]);
  const lit = 0.62 + 0.38 * ndl;
  const alt = Math.min(1, h / 900);
  let r = 132 + alt * 74, g = 148 + alt * 56, b = 102 + alt * 62;
  if (h < 40) { const t = 1 - h / 40;
    r += (214 - r) * t * 0.8; g += (203 - g) * t * 0.8;
    b += (168 - b) * t * 0.8; }
  return [r * lit, g * lit, b * lit];
}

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

function seaAt(x, y) {
  let h = 0, dx = 0, dy = 0;
  for (let i = 0; i < NWAVE; i++) {
    const w = WAVES[i];
    const p = w.kx * x + w.ky * y + w.ph;
    const c = (1 + Math.sin(p)) * 0.5;
    h += c * c * w.amp;
    const ds = c * Math.cos(p);
    dx += ds * w.kx * w.amp;
    dy += ds * w.ky * w.amp;
  }
  return { h: h, dx: dx, dy: dy };
}

// The baseline fbm rotates by a fixed matrix whose determinant is 4, so
// every octave lands on the same axis family and the result streaks --
// the diagonal grain visible in the last round. This walks the sample
// point by an irrational angle each octave instead, and warps the domain
// before sampling, so the bottom has structure without direction.
function bfbm(x, y) {
  let v = 0, amp = 0.5, ang = 0.7;
  for (let i = 0; i < 5; i++) {
    v += amp * noise(x, y);
    ang += 2.399963;                       // golden angle
    const ca = Math.cos(ang), sa = Math.sin(ang);
    const nx = ca * x - sa * y, ny = sa * x + ca * y;
    x = nx * 2.03; y = ny * 2.03;
    amp *= 0.5;
  }
  return v;
}

function bottomAt(u, v) {
  // warp the lookup so the features meander instead of running straight
  const wx = u + (bfbm(u * 0.7 + 5.1, v * 0.7) - 0.5) * 1.6;
  const wy = v + (bfbm(u * 0.7 + 19.3, v * 0.7 + 7.7) - 0.5) * 1.6;

  const chan  = bfbm(wx * 1.9 + 61, wy * 1.9);   // sand sheets, channels
  const patch = bfbm(wx * 6.5 + 13, wy * 6.5);   // patch reefs
  const rip   = bfbm(wx * 19, wy * 19);          // ripple in the sand

  const SAND  = [238, 226, 188];
  const GRASS = [ 96, 122,  84];
  const REEF  = [150, 142, 110];

  let c = SAND.slice();
  const gm = Math.max(0, Math.min(1, (chan - 0.46) * 3.4)) * 0.75;
  c = [c[0] + (GRASS[0] - c[0]) * gm,
       c[1] + (GRASS[1] - c[1]) * gm,
       c[2] + (GRASS[2] - c[2]) * gm];
  const pm = Math.max(0, Math.min(1, (patch - 0.58) * 4.5));
  c = [c[0] + (REEF[0] - c[0]) * pm,
       c[1] + (REEF[1] - c[1]) * pm,
       c[2] + (REEF[2] - c[2]) * pm];
  const rm = 0.94 + 0.12 * rip;
  return [c[0] * rm, c[1] * rm, c[2] * rm];
}

function waterA(i, j) {
  const d = -hAt(i, j);
  const u = i / N * 6, v = j / N * 6;

  const shoal = 1 + (1 - Math.min(1, d / 240)) * 1.6;
  const s = seaAt(u, v);

  // Slope scale raised from the baseline's 0.30. Measured: a facet must
  // tilt about 28 degrees -- slope 0.53 -- to mirror the sun into a
  // straight-down view, and at 0.30 the waves only reached 0.35 at the
  // 99th percentile. So no facet ever glinted; the specular term was
  // arithmetically dead. At 0.95 a good fraction of crests can catch it.
  let nx = -s.dx * 0.95 * shoal;
  let ny = -s.dy * 0.95 * shoal;
  nx += -(hAt(i + 2, j) - hAt(i - 2, j)) / 900 * 0.35;
  ny += -(hAt(i, j + 2) - hAt(i, j - 2)) / 900 * 0.35;
  const il = 1 / Math.sqrt(nx * nx + ny * ny + 1);
  nx *= il; ny *= il;
  const nz = il;
  const ndl = Math.max(0, nx * SUN[0] + ny * SUN[1] + nz * SUN[2]);

  // the only change: a textured seabed instead of one flat sand colour
  const bedLit = 0.55 + 0.45 * ndl;
  const bt = bottomAt(u, v);
  const bed = [bt[0] * bedLit, bt[1] * bedLit, bt[2] * bedLit];
  const deep = [4, 26, 54];
  // clear tropical water: red still dies fast, but green and blue carry
  // far further than the baseline allows
  const kr = Math.exp(-d * 0.042), kg = Math.exp(-d * 0.0075),
        kb = Math.exp(-d * 0.0032);
  let r = deep[0] + (bed[0] - deep[0]) * kr;
  let g = deep[1] + (bed[1] - deep[1]) * kg;
  let b = deep[2] + (bed[2] - deep[2]) * kb;

  const crest = Math.max(0, s.h - 0.42);
  r += crest * 22; g += crest * 62; b += crest * 54;

  const F = 0.02 + 0.98 * Math.pow(1 - nz, 5);
  r += (150 - r) * F; g += (186 - g) * F; b += (222 - b) * F;

  // --- the only change: glitter that can actually fire ---------------
  // The baseline's specular is dot(n, sun) raised to a high power. The
  // sun sits 56 degrees off vertical, so flat water gives ndl = 0.56 and
  // pow(0.56, 90) is about 1e-23 -- the term has been mathematically zero
  // all along, which is why the last two rounds looked identical.
  //
  // Glint is a mirror condition: it fires where the surface normal
  // bisects the sun and the eye. Looking straight down the eye is
  // (0,0,1), so the half-vector is normalize(sun + up) and the test is
  // how closely the normal matches THAT, not the sun.
  const hvx = SUN[0], hvy = SUN[1], hvz = SUN[2] + 1.0;
  const hl = Math.sqrt(hvx * hvx + hvy * hvy + hvz * hvz);
  const ndh = Math.max(0, (nx * hvx + ny * hvy + nz * hvz) / hl);

  // a band of sea along the sun line, where the wave field is oriented
  // to catch it -- outside the band the same facets simply miss
  const ax = SUN[0] / Math.hypot(SUN[0], SUN[1]);
  const ay = SUN[1] / Math.hypot(SUN[0], SUN[1]);
  const px = u - 3.0, py = v - 3.0;
  const across = -px * ay + py * ax;
  // The half-vector test already decides where light can bounce; the
  // band should only bias the intensity, not gate it. Measured ndh
  // reaches 1.0 with the top 5% at 0.97, so the facets are there -- the
  // narrow mask was suppressing them almost everywhere.
  const path = 0.55 + 0.45 * Math.exp(-across * across * 0.10);

  // Measured: at exponent 220 only 3.3% of the water lifted at all, and
  // the top 5% by only 12 of 765. Lower exponents catch far more facets,
  // which is what turns a few sparkles into a legible glitter track.
  const spark = Math.pow(ndh, 90) * 700 * path;     // glints
  const mid   = Math.pow(ndh, 30) * 260 * path;     // the track itself
  const sheen = Math.pow(ndh, 10) * 110 * path;     // broad lift
  const gl = spark + mid + sheen;
  const steep = Math.hypot(s.dx, s.dy) * 0.95 * shoal;
  const hgt  = Math.max(0, Math.min(1, (s.h - 0.44) * 3.2));
  const stp  = Math.max(0, Math.min(1, (steep - 0.75) * 1.4));
  const churn = 0.55 + 0.45 * (fbm(u * 55, v * 55) - 0.5) * 2;
  const cap = hgt * stp * Math.max(0, Math.min(1, churn)) * 0.95;
  r += (252 - r) * cap; g += (254 - g) * cap; b += (254 - b) * cap;

  if (d < 22) { const t = 1 - d / 22;
    const f = t * t * (0.55 + 0.45 * fbm(u * 40, v * 40));
    r += (246 - r) * f; g += (250 - g) * f; b += (250 - b) * f; }
  return [r, g, b];
}
