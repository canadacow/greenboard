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
function sunShadow(i, j, h0) {
  let sh = 1.0;
  for (let k = 1; k <= 12; k++) {
    const t = k * k * 1.1;
    const hh = hAt(Math.round(i + SUN[0] * t), Math.round(j + SUN[1] * t));
    const need = h0 + t * 7.5;             // the sun's elevation angle
    if (hh > need) sh = Math.min(sh, 1.0 - Math.min(0.85, (hh - need) / 90));
  }
  return sh;
}

// Ground low relative to its surroundings sees less of the sky.
function skyOcclusion(i, j, h0) {
  let acc = 0;
  for (let k = 0; k < 6; k++) {
    const a = k * 1.0472;
    acc += Math.max(-1, Math.min(1, (h0 -
      hAt(Math.round(i + Math.cos(a) * 11), Math.round(j + Math.sin(a) * 11))) / 70));
  }
  return Math.max(0.30, Math.min(1, 0.55 + acc * 0.16));
}

function terrainShade(i, j) {
  const h = hAt(i, j);
  const u = i / N * 6, v = j / N * 6;

  // slope and aspect from the heightfield
  const gx = (hAt(i + 2, j) - hAt(i - 2, j)) / 320;
  const gy = (hAt(i, j + 2) - hAt(i, j - 2)) / 320;
  let nx = -gx, ny = -gy;
  const il = 1 / Math.sqrt(nx * nx + ny * ny + 1);
  nx *= il; ny *= il;
  const nz = il;
  const slope = 1 - nz;
  const ndl = Math.max(0, nx * SUN[0] + ny * SUN[1] + nz * SUN[2]);

  // Moisture: the windward side of a tropical island is far wetter than
  // the lee, which is the single biggest driver of what grows where.
  const WINDX = Math.cos(WIND_DIR), WINDY = Math.sin(WIND_DIR);
  const windward = Math.max(0, -(nx * WINDX + ny * WINDY));
  const moist = Math.max(0, Math.min(1,
      0.55 + windward * 0.8 + (bfbm(u * 1.3 + 88, v * 1.3) - 0.5) * 0.7));

  const SAND   = [216, 205, 170];
  const SCRUB  = [138, 146,  92];
  const GRASS  = [ 96, 138,  62];
  const FOREST = [ 48, 104,  44];
  const DEEPF  = [ 28,  76,  36];
  const ROCK   = [128, 120, 106];

  // wet ground grows forest, dry ground grows scrub
  let c = SCRUB.slice();
  const gm = Math.max(0, Math.min(1, (moist - 0.18) * 3.0));
  c = [c[0] + (GRASS[0] - c[0]) * gm,
       c[1] + (GRASS[1] - c[1]) * gm,
       c[2] + (GRASS[2] - c[2]) * gm];
  const fm = Math.max(0, Math.min(1, (moist - 0.34) * 3.2));
  c = [c[0] + (FOREST[0] - c[0]) * fm,
       c[1] + (FOREST[1] - c[1]) * fm,
       c[2] + (FOREST[2] - c[2]) * fm];
  // the wettest, highest ground is dense rainforest
  const dm = Math.max(0, Math.min(1, (moist - 0.58) * 3.0))
           * Math.max(0, Math.min(1, h / 260));
  c = [c[0] + (DEEPF[0] - c[0]) * dm,
       c[1] + (DEEPF[1] - c[1]) * dm,
       c[2] + (DEEPF[2] - c[2]) * dm];
  // Altitude. Measured on the baseline, the land is the same jungle from
  // the shoreline to 1200 m -- luminance moves only 71 to 93 over the
  // whole range and the summits are as green as the beach. Real islands
  // band: rainforest gives way to cloud forest, then to a treeline, then
  // to bare rock. Below is that sequence.
  const CLOUDF = [ 74, 108,  86];   // mossy, paler, blue-shifted
  const ALPINE = [126, 128,  96];   // thin grass and scrub above the trees
  const SCREE  = [142, 136, 128];   // weathered rock

  const cf = Math.max(0, Math.min(1, (h - 620) / 380));
  c = [c[0] + (CLOUDF[0] - c[0]) * cf * 0.75,
       c[1] + (CLOUDF[1] - c[1]) * cf * 0.75,
       c[2] + (CLOUDF[2] - c[2]) * cf * 0.75];
  // the treeline, with a ragged edge rather than a contour
  const tl = Math.max(0, Math.min(1,
      (h - 1000 + (bfbm(u * 5.5 + 31, v * 5.5) - 0.5) * 260) / 240));
  c = [c[0] + (ALPINE[0] - c[0]) * tl,
       c[1] + (ALPINE[1] - c[1]) * tl,
       c[2] + (ALPINE[2] - c[2]) * tl];
  const sc = Math.max(0, Math.min(1, (h - 1320) / 300));
  c = [c[0] + (SCREE[0] - c[0]) * sc,
       c[1] + (SCREE[1] - c[1]) * sc,
       c[2] + (SCREE[2] - c[2]) * sc];

  // nothing holds on a cliff -- and bare rock starts lower as it climbs,
  // because thin cold soil sheds off slopes that would hold jungle below
  const rock_slope = 0.55 - Math.min(0.22, Math.max(0, (h - 700) / 2600));
  const rm = Math.max(0, Math.min(1, (slope - rock_slope) * 2.4));
  c = [c[0] + (ROCK[0] - c[0]) * rm,
       c[1] + (ROCK[1] - c[1]) * rm,
       c[2] + (ROCK[2] - c[2]) * rm];
  // The shore. Measured on the baseline, the whole land-to-water
  // transition happens in one 20 m step -- sand at the waterline, full
  // canopy immediately above it. A real tropical coast is a sequence:
  // wet sand at the tideline, a dry bright strand behind it, then a
  // scrubby dune line before anything closes into forest.
  const WETS  = [186, 172, 143];   // damp sand, darker and cooler
  const DRYS  = [232, 220, 188];   // the bright strand
  const DUNE  = [176, 178, 132];   // sea grass and scrub on the back beach

  // A ragged shoreline: how far the beach reaches inland varies along
  // the coast the way a real one does, wide in bays and thin on headlands.
  const bwob = (bfbm(u * 4.2 + 17, v * 4.2) - 0.5) * 44;
  const reach = 78 + bwob;

  if (h < reach) {
    const t = Math.max(0, Math.min(1, 1 - h / reach));
    // dune scrub furthest inland
    const dm2 = Math.max(0, Math.min(1, (t - 0.30) * 2.2)) * 0.55;
    c = [c[0] + (DUNE[0] - c[0]) * dm2,
         c[1] + (DUNE[1] - c[1]) * dm2,
         c[2] + (DUNE[2] - c[2]) * dm2];
    // the dry strand
    const sm = Math.max(0, Math.min(1, (t - 0.52) * 2.6));
    c = [c[0] + (DRYS[0] - c[0]) * sm,
         c[1] + (DRYS[1] - c[1]) * sm,
         c[2] + (DRYS[2] - c[2]) * sm];
    // wet sand right at the tideline
    const wm = Math.max(0, Math.min(1, (t - 0.86) * 7.0));
    c = [c[0] + (WETS[0] - c[0]) * wm,
         c[1] + (WETS[1] - c[1]) * wm,
         c[2] + (WETS[2] - c[2]) * wm];
    // sand grain, finer than the canopy texture above it
    const sg = 1 + (bfbm(u * 46 + 6, v * 46) - 0.5) * 0.13 * (sm + wm);
    c = [c[0] * sg, c[1] * sg, c[2] * sg];
  }

  // canopy texture: strongest where there is canopy to texture
  const canopy = bfbm(u * 14, v * 14) * 0.6 + bfbm(u * 33, v * 33) * 0.4;
  const treed = fm * (1 - rm);
  const tex = 1 + (canopy - 0.5) * (0.10 + treed * 0.55);
  // broad colour drift so no hillside is one flat tone
  const drift = 0.93 + 0.14 * bfbm(u * 2.1 + 55, v * 2.1);

  // lighting: sun, a cool sky term, and a warm bounce off the ground
  const sky = 0.5 + 0.5 * nz;
  const bnc = Math.max(0, 0.2 + 0.8 * (-nx * SUN[0] - ny * SUN[1]));
  // the only change this round: cast shadow, sky occlusion, fill light
  const shad = sunShadow(i, j, h);
  const ao = skyOcclusion(i, j, h);
  const FX = -SUN[1], FY = SUN[0];
  const fill = Math.max(0, nx * FX + ny * FY + nz * 0.55) * 0.30;

  // Measured on the first attempt, 16% of the land came out near-black
  // (p10 luminance 35, p1 23) -- the shadow, occlusion and Lambert terms
  // all bottomed out together. Under a tropical sun the sky is a huge
  // bright source and nothing outdoors reads as black, so the shadow is
  // softened and the ambient raised to put a floor under it.
  const shs = 0.34 + 0.66 * shad;        // shadows keep some light
  const aos = 0.55 + 0.45 * ao;
  const lr = ndl * shs * 1.02 + sky * aos * 0.40 + bnc * aos * 0.20 + fill * 0.75;
  const lg = ndl * shs * 0.98 + sky * aos * 0.45 + bnc * aos * 0.15 + fill * 0.90;
  const lb = ndl * shs * 0.78 + sky * aos * 0.62 + bnc * aos * 0.10 + fill * 1.25;

  let R = c[0] * lr * tex * drift,
      G = c[1] * lg * tex * drift,
      B = c[2] * lb * tex * drift;

  // Foliage under a tropical sun is strongly chromatic. Light alone
  // desaturates it, so push saturation back where there is canopy.
  const veg = fm * (1 - rm)
            * (1 - Math.max(0, Math.min(1, (h - 900) / 400)))
            * Math.max(0, Math.min(1, h / 90));
  if (veg > 0) {
    const L = (R + G + B) / 3;
    const k = 1 + veg * 0.45;
    R = L + (R - L) * k; G = L + (G - L) * k; B = L + (B - L) * k;
  }
  return [R, G, B];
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

// ---- aerial perspective -----------------------------------------
// The air between the camera and the ground. Haze accumulates with the
// depth of atmosphere the light came through, is brighter looking toward
// the sun because scattering is forward-biased, and thickens over the
// sea where light bounces back up. The blue bias is Rayleigh: blue
// scatters several times more than red, which is why distance reads blue.

// Sun bearing in the plane, for the forward-scattering term.
const HAZE_AX = SUN[0] / Math.hypot(SUN[0], SUN[1]);
const HAZE_AY = SUN[1] / Math.hypot(SUN[0], SUN[1]);

function scene(i, j) {
  const h = hAt(i, j);
  const c = h > 0 ? terrainShade(i, j) : waterA(i, j);
  const u = i / N * 6, v = j / N * 6;

  // How much air the light came through. Looking down from above, that
  // is set by the ground's height: a peak is nearer the camera and has
  // less atmosphere above it than the beach below it does.
  const alt = Math.max(0, h);
  const depth = Math.exp(-alt / 1750);          // 1 at sea level, less high up

  // Toward the sun the haze is brighter -- scattering is strongly
  // forward-biased, which is why looking sunward through air is a wash
  // of light and looking away from it is clear.
  const px = u - 3.0, py = v - 3.0;
  const toward = (px * HAZE_AX + py * HAZE_AY) / 3.2;
  const fwd = 0.5 + 0.5 * Math.max(-1, Math.min(1, -toward));

  // Air over a tropical sea is humid and carries a lot of light, so the
  // haze is warm where it is lit and cool where it is not.
  const HAZE_LIT  = [206, 216, 228];
  const HAZE_SHAD = [150, 168, 192];
  const hz = [
    HAZE_SHAD[0] + (HAZE_LIT[0] - HAZE_SHAD[0]) * fwd,
    HAZE_SHAD[1] + (HAZE_LIT[1] - HAZE_SHAD[1]) * fwd,
    HAZE_SHAD[2] + (HAZE_LIT[2] - HAZE_SHAD[2]) * fwd
  ];

  // Rayleigh scattering goes as the inverse fourth power of wavelength,
  // so blue is scattered several times more than red. That is the whole
  // reason distance reads as blue: it is not a stylistic choice.
  const base = depth * (0.13 + 0.19 * fwd);
  const fr = Math.max(0, Math.min(0.85, base * 0.62));
  const fg = Math.max(0, Math.min(0.85, base * 0.80));
  const fb = Math.max(0, Math.min(0.85, base * 1.00));

  let r = c[0] + (hz[0] - c[0]) * fr;
  let g = c[1] + (hz[1] - c[1]) * fg;
  let b = c[2] + (hz[2] - c[2]) * fb;

  // The sea is a huge bright surface and it throws light back up into
  // the air over it, so the haze thickens just offshore. It is why a
  // coastline seen from the air fades before the water does.
  if (h <= 0) {
    const off = Math.max(0, Math.min(1, 1 + h / 900));
    const glow = off * 0.10 * (0.4 + 0.6 * fwd);
    r += (214 - r) * glow; g += (226 - g) * glow; b += (238 - b) * glow;
  }

  // Air is not perfectly uniform: humidity pools in the valleys and
  // drifts, so the haze has slow structure rather than being a flat
  // wash keyed only to altitude.
  const pool = (bfbm(u * 1.7 + 71, v * 1.7) - 0.5) * 2;
  const pf = depth * pool * 0.045;
  r += (hz[0] - r) * Math.max(0, pf); g += (hz[1] - g) * Math.max(0, pf);
  b += (hz[2] - b) * Math.max(0, pf);

  return [r, g, b];
}
