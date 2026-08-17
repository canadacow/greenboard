// ============================================================
// VARIANT — B.  This is the only file that changes between rounds.
// It reads N / hAt / SUN / fbm / bfbm / scene from the baseline and must
// never redefine any of them.
// ============================================================
//
// VOLUMETRIC CLOUDS.
//
// Every previous attempt failed the same way, and tuning was never going
// to fix it: they drew a 2-D density field and then applied invented
// shading terms to it -- "powder", a rim brighten, a four-tap sideways
// occlusion sum. Those are guesses at what light does. A flat blob has
// no thickness to vary, no depth to march through, nothing for light to
// travel a longer or shorter distance inside. So it comes out as cotton
// wool no matter what the parameters say, which is exactly what the
// coverage and blob-count metrics kept failing to catch.
//
// This is the actual technique instead: march a ray through a 3-D
// volume, and at every step ask how much light reaches that point and
// how much of it survives back to the camera.
//
//   Beer's law            transmittance falls as exp(-density * dist),
//                         so thick cloud is dark and thin cloud glows
//   Henyey-Greenstein     scattering is forward-biased, which is what
//                         puts a silver lining on the sunward edge
//   light march           a second, short ray toward the sun from each
//                         sample, giving true self-shadowing rather
//                         than a sideways blur
//
// The cost is real -- roughly 20M primary samples, 120M with the light
// march -- so the density field is baked once into a voxel grid and the
// march becomes array lookups. That trades a few seconds of build time
// for a march that runs at a usable speed.

const VOX = 96;                 // grid resolution (x, z horizontal)
const VOXY = 32;                // vertical layers through the deck
const CB_LO = 900;              // cloud base, metres
const CB_HI = 2400;             // cloud top
const WORLD = 6;                // world units across the frame

const VOL = new Uint8Array(VOX * VOX * VOXY);

function cellNoise2(x, y) {
  const xi = Math.floor(x), yi = Math.floor(y);
  let best = 9;
  for (let dy = -1; dy <= 1; dy++)
    for (let dx = -1; dx <= 1; dx++) {
      const cx = xi + dx, cy = yi + dy;
      const hx = Math.sin(cx * 127.1 + cy * 311.7) * 43758.5453;
      const hy = Math.sin(cx * 269.5 + cy * 183.3) * 43758.5453;
      const px = cx + (hx - Math.floor(hx));
      const py = cy + (hy - Math.floor(hy));
      const d = Math.hypot(x - px, y - py);
      if (d < best) best = d;
    }
  return best;
}

// Where cloud exists at all, in plan view. Two octaves that modulate
// rather than sum: the coarse one sets the regions, the fine one carves
// them into separate cells. Summing merges everything into overcast.
function coverAt(x, y) {
  const c1 = cellNoise2(x * 1.35, y * 1.35);
  const c2 = cellNoise2(x * 3.60 + 11, y * 3.60 + 7);
  const region = Math.max(0, 1 - c1 * 1.55);
  const cells  = Math.max(0, 1 - c2 * 1.42);
  let d = region * (0.45 + 0.85 * cells);
  const sy = -x * 0.85 + y * 0.52;
  d *= 0.55 + 0.45 * Math.max(0, Math.sin(sy * 1.7) * 0.5 + 0.5);
  d += (bfbm(x * 0.42 + 55, y * 0.42) - 0.62) * 0.40;
  return Math.max(0, Math.min(1, d * 1.55));
}

(function buildVolume() {
  for (let yz = 0; yz < VOXY; yz++) {
    const t = yz / (VOXY - 1);       // 0 at base, 1 at top
    // A cumulus profile: a hard flat base, swelling quickly to its
    // widest around a third of the way up, then tapering to a soft
    // billowed top. This vertical variation is the thing a 2-D field
    // cannot have, and it is most of what makes a cloud read as solid.
    const profile = Math.min(
      Math.max(0, t * 6.0),                       // sharp cut at the base
      Math.max(0, 1.18 - Math.pow(t, 1.5) * 1.18)
    );
    for (let z = 0; z < VOX; z++)
      for (let x = 0; x < VOX; x++) {
        const wx = x / VOX * WORLD, wz = z / VOX * WORLD;
        let d = coverAt(wx, wz) * profile;
        if (d > 0.001) {
          // Erosion in 3-D: the billows on a cumulus are the same shape
          // at every scale, and they must eat INTO the volume so the
          // gaps stay open rather than filling in.
          d -= (1 - fbm(wx * 3.1 + 13 + t * 2.2, wz * 3.1)) * 0.26;
          d -= (1 - fbm(wx * 7.4 + 41 + t * 5.1, wz * 7.4)) * 0.15;
          d -= (1 - fbm(wx * 17.0 + 7 + t * 9.3, wz * 17.0)) * 0.08;
          // the top billows harder than the base
          d -= (1 - fbm(wx * 11.0 + 91, wz * 11.0)) * 0.22 * t;
        }
        VOL[(yz * VOX + z) * VOX + x] =
          Math.max(0, Math.min(255, Math.round(d * 340)));
      }
  }
})();

// Trilinear density lookup. x, z in world units; y in metres.
function density(x, y, z) {
  if (y < CB_LO || y > CB_HI) return 0;
  const fy = (y - CB_LO) / (CB_HI - CB_LO) * (VOXY - 1);
  let fx = x / WORLD * VOX, fz = z / WORLD * VOX;
  fx = ((fx % VOX) + VOX) % VOX;      // wrap, so the deck is unbounded
  fz = ((fz % VOX) + VOX) % VOX;
  const x0 = Math.floor(fx), z0 = Math.floor(fz), y0 = Math.floor(fy);
  const x1 = (x0 + 1) % VOX, z1 = (z0 + 1) % VOX;
  const y1 = Math.min(VOXY - 1, y0 + 1);
  const tx = fx - x0, tz = fz - z0, ty = fy - y0;
  const g = (xx, yy, zz) => VOL[(yy * VOX + zz) * VOX + xx];
  const c00 = g(x0, y0, z0) * (1 - tx) + g(x1, y0, z0) * tx;
  const c10 = g(x0, y0, z1) * (1 - tx) + g(x1, y0, z1) * tx;
  const c01 = g(x0, y1, z0) * (1 - tx) + g(x1, y1, z0) * tx;
  const c11 = g(x0, y1, z1) * (1 - tx) + g(x1, y1, z1) * tx;
  const a = c00 * (1 - tz) + c10 * tz;
  const b = c01 * (1 - tz) + c11 * tz;
  return (a * (1 - ty) + b * ty) / 255;
}

// Henyey-Greenstein: the angular distribution of light scattered by a
// water droplet. Strongly forward-biased, which is precisely why a cloud
// between you and the sun has a bright rim -- light that grazed through
// its thin edge kept going roughly the way it was already travelling.
// No amount of ad-hoc rim lighting reproduces this properly.
function hg(cosA, g) {
  const g2 = g * g;
  return (1 - g2) / (4 * Math.PI * Math.pow(1 + g2 - 2 * g * cosA, 1.5));
}

// How much sunlight reaches a point inside the cloud: march toward the
// sun accumulating density, then apply Beer's law. This is real
// self-shadowing -- the reason a cumulus has a brilliant top and a
// grey-blue base is that the base has the whole cloud above it.
function lightAt(x, y, z) {
  const stepM = 200;
  let tau = 0;
  for (let s = 1; s <= 5; s++) {
    const d = stepM * s;
    tau += density(x + SUN[0] * d / 6700,
                   y + SUN[2] * d,
                   z + SUN[1] * d / 6700);
  }
  return Math.exp(-tau * stepM * 0.0021);
}

const SKY_TOP = [122, 158, 205];

function sceneB(i, j) {
  const u = i / N * WORLD, v = j / N * WORLD;
  const ground = scene(i, j);

  // Looking straight down, the ray is vertical and crosses the deck from
  // CB_HI to CB_LO. March top-down, accumulating scattered light and
  // attenuating whatever is behind.
  const STEPS = 24;
  const dy = (CB_HI - CB_LO) / STEPS;
  let trans = 1;                       // transmittance back to camera
  let lr = 0, lg = 0, lb = 0;          // in-scattered light

  // phase angle between view (straight down) and the sun
  const cosA = -SUN[2];
  const ph = hg(cosA, 0.62) * 3.2 + hg(cosA, -0.16) * 1.0;

  for (let s = 0; s < STEPS; s++) {
    if (trans < 0.012) break;
    const y = CB_HI - (s + 0.5) * dy;
    const d = density(u, y, v);
    if (d <= 0.002) continue;

    const sigma = d * 0.0042;                  // extinction per metre
    const stepT = Math.exp(-sigma * dy);

    const li = lightAt(u, y, v);
    // Multiple scattering: deep cloud glows rather than going black,
    // because light bounces many times inside it. A floor under the
    // light march is the cheap stand-in for that.
    const ms = li * 0.80 + 0.20;
    const energy = ms * ph * (1 - stepT);

    lr += trans * energy * 255;
    lg += trans * energy * 253;
    lb += trans * energy * 250;
    trans *= stepT;
  }

  // Composite. Ambient sky fills in behind thin cloud, which is why
  // wisps and edges go blue rather than grey.
  const amb = (1 - trans) * 0.14;
  let r = ground[0] * trans + lr + SKY_TOP[0] * amb;
  let g = ground[1] * trans + lg + SKY_TOP[1] * amb;
  let b = ground[2] * trans + lb + SKY_TOP[2] * amb;

  // The shadow the deck casts on the ground below it. The offset is
  // geometric: a deck at 900-2400 m with the sun 56 degrees off vertical
  // throws its shadow roughly 1.3 to 3.5 km to one side.
  let tau = 0;
  for (let s = 0; s < 5; s++) {
    const y = CB_LO + (s + 0.5) * (CB_HI - CB_LO) / 5;
    const off = (y * 1.48) / 6700;
    tau += density(u + SUN[0] * off, y, v + SUN[1] * off);
  }
  const shadow = 1 - Math.exp(-tau * 0.70);
  if (shadow > 0.01) {
    const k = shadow * 0.70 * trans;   // no shadow where cloud hides it
    r *= 1 - k * 0.52; g *= 1 - k * 0.44; b *= 1 - k * 0.30;
  }
  return [r, g, b];
}
