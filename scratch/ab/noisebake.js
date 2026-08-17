// Bake the cloud noise into 3-D textures, once, at startup.
//
// This is how production cloud shaders work (Guerrilla's Horizon system
// and everything since). The shader does not evaluate noise -- it
// samples a precomputed volume. Two textures:
//
//   SHAPE  128^3 RGBA   r = Perlin-Worley, gba = Worley at 3 octaves
//   DETAIL  32^3 RGB    three Worley octaves for the erosion billows
//
// Both TILE, so the deck is unbounded: every noise used here is built on
// a wrapped lattice, and the Worley feature points wrap with it.
//
// Why this matters: evaluating the field procedurally cost 86 noise
// lookups per density sample, each 8 hashes and 7 mixes of pure ALU --
// about 21,000 evaluations per pixel. A texture fetch replaces all of
// it, runs on dedicated hardware with a cache, and gets trilinear
// filtering for free.

function bakeNoise() {
  // ---- a tiling integer hash -------------------------------------
  function uhash(x, y, z, period) {
    // wrap first, so the lattice is periodic and the texture tiles
    x = ((x % period) + period) % period;
    y = ((y % period) + period) % period;
    z = ((z % period) + period) % period;
    let vx = (Math.imul(x, 1664525) + 1013904223) | 0;
    let vy = (Math.imul(y, 1664525) + 1013904223) | 0;
    let vz = (Math.imul(z, 1664525) + 1013904223) | 0;
    vx = (vx + Math.imul(vy, vz)) | 0;
    vy = (vy + Math.imul(vz, vx)) | 0;
    vz = (vz + Math.imul(vx, vy)) | 0;
    vx ^= vx >>> 16; vy ^= vy >>> 16; vz ^= vz >>> 16;
    vx = (vx + Math.imul(vy, vz)) | 0;
    return (vx >>> 0) / 4294967296;
  }

  // ---- tiling value noise ----------------------------------------
  function vnoise(x, y, z, period) {
    const ix = Math.floor(x), iy = Math.floor(y), iz = Math.floor(z);
    let fx = x - ix, fy = y - iy, fz = z - iz;
    fx = fx * fx * (3 - 2 * fx);
    fy = fy * fy * (3 - 2 * fy);
    fz = fz * fz * (3 - 2 * fz);
    const L = (a, b, t) => a + (b - a) * t;
    const h = (dx, dy, dz) => uhash(ix + dx, iy + dy, iz + dz, period);
    return L(L(L(h(0,0,0), h(1,0,0), fx), L(h(0,1,0), h(1,1,0), fx), fy),
             L(L(h(0,0,1), h(1,0,1), fx), L(h(0,1,1), h(1,1,1), fx), fy), fz);
  }

  function vfbm(x, y, z, period, octaves) {
    let v = 0, a = 0.5, f = 1;
    for (let i = 0; i < octaves; i++) {
      v += a * vnoise(x * f, y * f, z * f, period * f);
      f *= 2; a *= 0.5;
    }
    return v;
  }

  // ---- tiling Worley ---------------------------------------------
  // Inverted (1 - distance) so cloud is where the feature points are.
  function worley(x, y, z, cells) {
    const sx = x * cells, sy = y * cells, sz = z * cells;
    const ix = Math.floor(sx), iy = Math.floor(sy), iz = Math.floor(sz);
    let best = 9;
    for (let dz = -1; dz <= 1; dz++)
      for (let dy = -1; dy <= 1; dy++)
        for (let dx = -1; dx <= 1; dx++) {
          const cx = ix + dx, cy = iy + dy, cz = iz + dz;
          const px = cx + uhash(cx, cy, cz, cells);
          const py = cy + uhash(cx + 71, cy + 71, cz + 71, cells);
          const pz = cz + uhash(cx + 149, cy + 149, cz + 149, cells);
          const d = Math.hypot(sx - px, sy - py, sz - pz);
          if (d < best) best = d;
        }
    return Math.max(0, 1 - best);
  }

  // Remap a value from one range to another -- the operation the
  // Perlin-Worley combination is built on.
  function remap(v, lo1, hi1, lo2, hi2) {
    return lo2 + (v - lo1) / (hi1 - lo1) * (hi2 - lo2);
  }

  // ---- SHAPE: 128^3 RGBA -----------------------------------------
  // r  Perlin-Worley: fbm remapped by a Worley base. This is the
  //    combination that gives billowy cloud rather than either the
  //    wispy look of plain fbm or the bubbly look of plain Worley.
  // g,b,a  Worley at rising frequencies, for eroding the shape.
  const SN = 128;
  const shape = new Uint8Array(SN * SN * SN * 4);
  for (let z = 0; z < SN; z++) {
    for (let y = 0; y < SN; y++) {
      for (let x = 0; x < SN; x++) {
        const u = x / SN, v = y / SN, w = z / SN;
        // Perlin-Worley. The fbm is remapped so that its low end is
        // pushed up by the Worley base -- this is what turns wispy fbm
        // into billowy cloud. Measured, dividing by the Worley value
        // directly crushed the channel to a mean of 20 of 255; the
        // standard form is a range remap, not a division.
        const perlin = vfbm(u * 6, v * 6, w * 6, 6, 5);
        const wor = worley(u, v, w, 6);
        const pw = remap(perlin, wor - 1.0, 1.0, 0.0, 1.0);
        const o = ((z * SN + y) * SN + x) * 4;
        shape[o]     = Math.round(Math.max(0, Math.min(1, pw)) * 255);
        shape[o + 1] = Math.round(worley(u, v, w, 10) * 255);
        shape[o + 2] = Math.round(worley(u, v, w, 16) * 255);
        shape[o + 3] = Math.round(worley(u, v, w, 24) * 255);
      }
    }
  }

  // ---- DETAIL: 32^3 RGB ------------------------------------------
  // High-frequency Worley for the cauliflower billows on the boundary.
  const DN = 32;
  const detail = new Uint8Array(DN * DN * DN * 4);
  for (let z = 0; z < DN; z++)
    for (let y = 0; y < DN; y++)
      for (let x = 0; x < DN; x++) {
        const u = x / DN, v = y / DN, w = z / DN;
        const o = ((z * DN + y) * DN + x) * 4;
        detail[o]     = Math.round(worley(u, v, w, 6) * 255);
        detail[o + 1] = Math.round(worley(u, v, w, 12) * 255);
        detail[o + 2] = Math.round(worley(u, v, w, 20) * 255);
        detail[o + 3] = 255;
      }

  return { shape: { data: shape, n: SN }, detail: { data: detail, n: DN } };
}
