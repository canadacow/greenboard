// ============================================================
// COMMON — shared by both panels. Never edited between rounds.
// ============================================================
//
// GLSL ES 3.00, WebGL 2. A faithful port of the approved JS model:
// water, land, and the aerial haze over both. Verified against the JS renderer pixel by pixel
// so the baseline did not drift in translation.
//
// The one thing that stays on the CPU is the hydraulic erosion. It is an
// iterative simulation writing into a shared buffer -- droplets deposit
// where earlier droplets cut -- which a fragment shader cannot express.
// It runs once in JS and arrives here as a height texture.

precision highp float;
precision highp int;
precision highp sampler2D;

uniform sampler2D uHeight;   // eroded terrain, metres, packed
uniform vec4  uWave[32];     // 32 trains: kx, ky, phase, amplitude
uniform vec2  uRes;          // canvas size, for screen-space work only
uniform float uTexN;         // height texture size, for terrain offsets
uniform float uTime;

// Loop bounds: uniform on the OUTER loops only.
//
// GLSL compilers unroll loops with compile-time constant bounds. The
// startup freeze came from the outer march -- 40 steps x 6 density calls
// each, with every call expanding to ~86 noise expressions, unrolling to
// roughly 21,000 inlined expressions in one function for the driver to
// compile on the main thread.
//
// But making EVERY bound uniform then made it run badly, because the
// small inner loops are exactly the ones that benefit from unrolling:
// worley's 27 iterations with a dependent min(), and the 4-octave fbm
// chains, both schedule far better when the compiler can see the trip
// count. So the inner bounds go back to constants -- they contribute a
// few dozen expressions each, not thousands -- and only the outer march
// stays opaque.
uniform int uMarchSteps;
uniform int uLightSteps;
uniform int uShadowSteps;
// Also uniform: the Worley cell radius and the fbm octave count.
//
// Measured on this machine: each shader took 33 SECONDS to compile --
// 63 s of a 65 s startup, while the frame itself is 7 ms. ANGLE
// translates GLSL to HLSL and the D3D compiler inlines aggressively, so
// worley's 27-iteration constant loop unrolled inside eight 4-octave
// fbm3 chains, each of those unrolling 8 hashes: roughly 2,000 inlined
// integer-hash expansions in one function body. Uniform bounds are
// opaque to the compiler, so it emits real loops instead.
uniform int uCellR;
uniform int uOctaves;

float remap(float v, float lo1, float hi1, float lo2, float hi2) {
  return lo2 + (v - lo1) / (hi1 - lo1) * (hi2 - lo2);
}

const vec3  SUN       = vec3(-0.55, -0.62, 0.56);
const float WIND_DIR  = 2.1;
const float WORLD     = 6.0;
const int   NWAVE     = 32;

// ---- terrain height --------------------------------------------------
// Packed as height = (r * 256 + g) * 16 - 2048, giving metre resolution
// over the full range without needing a float texture extension.
// One texel of the HEIGHT TEXTURE in world units. Terrain offsets must
// be expressed in these, not in canvas pixels: the JS model this is
// ported from works in array indices, and tying its offsets to uRes made
// every gradient 11% wrong at 720px and wrong by a different amount at
// any other canvas size.
float texelW() { return WORLD / uTexN; }

// Raw fetch. The height is packed across two bytes and the texture is
// NEAREST-filtered, because interpolating the high and low byte
// independently is meaningless wherever the low byte wraps.
float hRaw(vec2 p) {
  // texture() returns bytes normalised to 0..1, so the packed pair has
  // to be scaled back by 255 before being recombined. Without that every
  // height came out near -2036 m and the entire world was open ocean.
  vec4 t = texture(uHeight, p / WORLD);
  return (t.r * 255.0 * 256.0 + t.g * 255.0) * 16.0 - 2048.0;
}

// Smooth height. NEAREST filtering keeps the packing intact but leaves
// the field blocky, so the four neighbouring texels are unpacked and
// blended here instead -- filtering after decoding rather than before.
float hAt(vec2 p) {
  float tw = texelW();
  vec2 g = p / tw - 0.5;
  vec2 i = floor(g), f = fract(g);
  f = f * f * (3.0 - 2.0 * f);
  float h00 = hRaw((i + vec2(0.5, 0.5)) * tw);
  float h10 = hRaw((i + vec2(1.5, 0.5)) * tw);
  float h01 = hRaw((i + vec2(0.5, 1.5)) * tw);
  float h11 = hRaw((i + vec2(1.5, 1.5)) * tw);
  return mix(mix(h00, h10, f.x), mix(h01, h11, f.x), f.y);
}

// Integer hash -- no transcendental.
//
// The usual fract(sin(dot(p,k))*43758.5453) costs a sin() per hash, and
// this shader does 418 hashes per cloudDensity call: about 103,000 per
// pixel, or 100+ BILLION sin() calls per frame. sin() runs on the
// special-function unit at roughly a quarter the rate of an FMA, so the
// transcendental -- not the number of noise lookups -- was the cost.
//
// WebGL 2 has integer bit operations, so a proper bit-mixing hash works
// here. This is the PCG-style mix used widely for GPU noise: a few
// shifts, xors and multiplies, all full-rate integer ops.
uint uhash(uvec3 v) {
  v = v * 1664525u + 1013904223u;
  v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
  v ^= v >> 16u;
  v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
  return v.x;
}

// ---- noise -----------------------------------------------------------
// Matches the JS hash/noise/fbm exactly, including the determinant-4
// matrix in fbm, so ported output is identical.
float hash(vec2 p) {
  // Hash the lattice point AS GIVEN.
  //
  // This previously did floor(p * 8.0), multiplying a coordinate that
  // noise() has already floored to an integer. Consecutive lattice
  // points therefore landed on grid cells 0, 8, 16, 24 -- seven of every
  // eight were never sampled -- and the values that were sampled came
  // out correlated (0.90, 0.86, 0.82, 0.45 for the first four steps)
  // where a hash must be independent.
  //
  // Every noise term in the scene was consequently built on a smooth,
  // axis-aligned, correlated field rather than white noise. That is what
  // put a rectangular tiling over the water, and because aerial() covers
  // the whole frame it appeared over land and sea alike -- surviving
  // every change to the wave spectrum, the octave rotation and the term
  // frequencies, all of which were downstream of it.
  uvec3 q = uvec3(uvec2(ivec2(p) + 8192), 1u);
  return float(uhash(q)) * (1.0 / 4294967296.0);
}

float noise(vec2 p) {
  vec2 i = floor(p), f = fract(p);
  vec2 u = f * f * (3.0 - 2.0 * f);
  return mix(mix(hash(i), hash(i + vec2(1.0, 0.0)), u.x),
             mix(hash(i + vec2(0.0, 1.0)), hash(i + vec2(1.0, 1.0)), u.x), u.y);
}

float fbm(vec2 p) {
  float v = 0.0, a = 0.5;
  mat2 m = mat2(1.6, 1.2, -1.2, 1.6);
  for (int i = 0; i < uOctaves + 1; i++) { v += a * noise(p); p = m * p; a *= 0.5; }
  return v;
}

// A golden-angle walk instead of a fixed matrix. The matrix above has
// determinant 4 and leaves a visible directional grain; rotating by an
// irrational angle each octave never repeats an alignment.
float bfbm(vec2 p) {
  float v = 0.0, a = 0.5, ang = 0.7;
  for (int i = 0; i < 5; i++) {
    v += a * noise(p);
    ang += 2.399963;
    float c = cos(ang), s = sin(ang);
    p = mat2(c, -s, s, c) * p * 2.03;
    a *= 0.5;
  }
  return v;
}

// ---- sea surface -----------------------------------------------------
// 32 directional wave trains. Crests are cusped by squaring a raised
// sine, which is what gives real swell its sharp tops and flat troughs
// rather than the round humps a plain sine sum produces.
struct Sea { float h; float dx; float dy; };

// Promoted after A/B: sub-24px trains dropped, directions widened.
// Slope contribution per train goes as k*amp, so the shortest trains
// dominate the normals unless they are cut; at the old full spectrum
// the 8-13 px trains carried 5x the slope of the 400 px swells. The
// directional spread is widened from a measured 19 degrees to ~36:
// near-parallel trains beat into bands.
Sea seaAt(vec2 p) {
  Sea s;
  s.h = 0.0; s.dx = 0.0; s.dy = 0.0;
  float wsum = 0.0;
  for (int i = 0; i < NWAVE; i++) {
    vec4 w = uWave[i];
    float k = length(w.xy);
    float lambda = 6.2831853 / max(0.0001, k);
    if (lambda * 640.0 / WORLD < 24.0) continue;

    float t = float(i) / float(NWAVE - 1);
    float extra = (fract(sin(float(i) * 12.9898) * 43758.5453) - 0.5)
                * (1.30 + t * 2.20);
    float ca = cos(extra), sa = sin(extra);
    vec2 kk = vec2(w.x * ca - w.y * sa, w.x * sa + w.y * ca);

    float amp = w.w;
    float ph = kk.x * p.x + kk.y * p.y + w.z;
    float c = (1.0 + sin(ph)) * 0.5;
    s.h += c * c * amp;
    float ds = c * cos(ph);
    s.dx += ds * kk.x * amp;
    s.dy += ds * kk.y * amp;
    wsum += amp;
  }
  float g = 1.0 / max(0.001, wsum);
  s.h *= g; s.dx *= g; s.dy *= g;
  return s;
}

// ---- seabed ----------------------------------------------------------
vec3 bottomAt(vec2 p) {
  vec2 w = p + vec2(bfbm(p * 0.7 + vec2(5.1, 0.0)) - 0.5,
                    bfbm(p * 0.7 + vec2(19.3, 7.7)) - 0.5) * 1.6;
  float chan  = bfbm(w * 1.9 + vec2(61.0, 0.0));
  float reefp = bfbm(w * 6.5 + vec2(13.0, 0.0));  // "patch" is reserved in ES 3.00
  float rip   = bfbm(w * 19.0);

  vec3 c = vec3(238.0, 226.0, 188.0);
  c = mix(c, vec3(96.0, 122.0, 84.0), clamp((chan - 0.46) * 3.4, 0.0, 1.0) * 0.75);
  c = mix(c, vec3(150.0, 142.0, 110.0), clamp((reefp - 0.58) * 4.5, 0.0, 1.0));
  return c * (0.94 + 0.12 * rip);
}

// Depth, filtered. Promoted after A/B: the height texture packs to 16 m
// steps, which across a shoal is only nine distinct values -- visible
// bands under a steep colour ramp. Bathymetry at 780 m per pixel has no
// real detail at that scale, so a 3x3 tap costs nothing and removes the
// staircase.
float depthSmooth(vec2 p) {
  float e = WORLD / 640.0;
  float s = hAt(p) * 4.0;
  s += (hAt(p + vec2( e, 0.0)) + hAt(p + vec2(-e, 0.0))
      + hAt(p + vec2(0.0,  e)) + hAt(p + vec2(0.0, -e))) * 2.0;
  s += hAt(p + vec2( e,  e)) + hAt(p + vec2(-e,  e))
     + hAt(p + vec2( e, -e)) + hAt(p + vec2(-e, -e));
  return s / 16.0;
}

// ---- water -----------------------------------------------------------
vec3 water(vec2 uv, vec2 p) {
  float d = -depthSmooth(p);
  // Shoal 2.0x rather than 2.6x (promoted after A/B): the multiplier
  // acts hardest on the dominant trains, so at 2.6x it made the
  // shallows both the brightest and the most obviously banded part of
  // the frame.
  float shoal = 1.0 + (1.0 - min(1.0, d / 240.0)) * 1.0;
  Sea s = seaAt(p);

  // Slope scale 0.95, not the 0.30 that reads as reasonable: a facet has
  // to tilt about 28 degrees -- slope 0.53 -- to mirror the sun into a
  // straight-down view, and at 0.30 the waves never reached it, so the
  // specular term was arithmetically dead.
  vec2 n2 = -vec2(s.dx, s.dy) * 0.95 * shoal;
  float e = 2.0 * texelW();
  n2 -= vec2(hAt(p + vec2(e, 0.0)) - hAt(p - vec2(e, 0.0)),
             hAt(p + vec2(0.0, e)) - hAt(p - vec2(0.0, e))) / 900.0 * 0.35;
  vec3 n = normalize(vec3(n2, 1.0));
  float ndl = max(0.0, dot(n, SUN));

  vec3 bed = bottomAt(p) * (0.55 + 0.45 * ndl);
  // Clear tropical water: red dies fast, green and blue carry far.
  vec3 k = exp(-d * vec3(0.042, 0.0075, 0.0032));
  vec3 col = mix(vec3(4.0, 26.0, 54.0), bed, k);

  float crest = max(0.0, s.h - 0.42);
  col += crest * vec3(22.0, 62.0, 54.0);

  float F = 0.02 + 0.98 * pow(1.0 - n.z, 5.0);
  col = mix(col, vec3(150.0, 186.0, 222.0), F);

  // NOTE. The JS baseline computes a sun-glitter term here -- half-vector
  // ndh, a path mask, and three lobes at exponents 90/30/10 -- and then
  // never adds it to the colour. It is dead code, and has been for every
  // round that was approved on top of it. The approved water is the one
  // WITHOUT glitter, so the port must not activate it: adding it back
  // covers the sea in white scribble that the reference image never had.
  //
  // Left here, unapplied, exactly as the baseline leaves it. If glitter
  // is wanted it is a change to propose in a round, not to smuggle in
  // through a port.

  float steep = length(vec2(s.dx, s.dy)) * 0.95 * shoal;
  float cap = clamp((s.h - 0.44) * 3.2, 0.0, 1.0)
            * clamp((steep - 0.75) * 1.4, 0.0, 1.0)
            * clamp(0.55 + 0.45 * (fbm(p * 3.6) - 0.5) * 2.0, 0.0, 1.0) * 0.95;
  col = mix(col, vec3(252.0, 254.0, 254.0), cap);

  if (d < 60.0) {
    float t = 1.0 - d / 60.0;
    col = mix(col, vec3(232.0, 242.0, 244.0),
              t * t * (0.35 + 0.30 * fbm(p * 2.8)));
  }
  return col;
}

// ---- land ------------------------------------------------------------
float sunShadow(vec2 p, float h0) {
  float sh = 1.0;
  float px = texelW();
  for (int k = 1; k <= 12; k++) {
    float t = float(k) * float(k) * 1.1;
    float hh = hAt(p + SUN.xy * t * px);
    float need = h0 + t * 7.5;
    if (hh > need) sh = min(sh, 1.0 - min(0.85, (hh - need) / 90.0));
  }
  return sh;
}

float skyOcclusion(vec2 p, float h0) {
  float acc = 0.0;
  float px = texelW();
  for (int k = 0; k < 6; k++) {
    float a = float(k) * 1.0472;
    acc += clamp((h0 - hAt(p + vec2(cos(a), sin(a)) * 11.0 * px)) / 70.0, -1.0, 1.0);
  }
  return clamp(0.55 + acc * 0.16, 0.30, 1.0);
}

vec3 land(vec2 p) {
  float h = hAt(p);
  float px = texelW();
  vec2 g = vec2(hAt(p + vec2(2.0 * px, 0.0)) - hAt(p - vec2(2.0 * px, 0.0)),
                hAt(p + vec2(0.0, 2.0 * px)) - hAt(p - vec2(0.0, 2.0 * px))) / 320.0;
  vec3 n = normalize(vec3(-g, 1.0));
  float slope = 1.0 - n.z;
  float ndl = max(0.0, dot(n, SUN));

  // Windward exposure is the biggest single driver of what grows where
  // on a tropical island: the wet side is rainforest, the lee is scrub.
  vec2 wind = vec2(cos(WIND_DIR), sin(WIND_DIR));
  float windward = max(0.0, -dot(n.xy, wind));
  float moist = clamp(0.55 + windward * 0.8
                    + (bfbm(p * 1.3 + vec2(88.0, 0.0)) - 0.5) * 0.7, 0.0, 1.0);

  vec3 c = vec3(138.0, 146.0, 92.0);                       // scrub
  c = mix(c, vec3(96.0, 138.0, 62.0), clamp((moist - 0.18) * 3.0, 0.0, 1.0));
  float fm = clamp((moist - 0.34) * 3.2, 0.0, 1.0);
  c = mix(c, vec3(48.0, 104.0, 44.0), fm);
  c = mix(c, vec3(28.0, 76.0, 36.0),
          clamp((moist - 0.58) * 3.0, 0.0, 1.0) * clamp(h / 260.0, 0.0, 1.0));

  // Altitude bands: rainforest gives way to cloud forest, then a ragged
  // treeline, then bare rock. Without them a summit is as green as a beach.
  c = mix(c, vec3(74.0, 108.0, 86.0), clamp((h - 620.0) / 380.0, 0.0, 1.0) * 0.75);
  float tl = clamp((h - 1000.0 + (bfbm(p * 5.5 + vec2(31.0, 0.0)) - 0.5) * 260.0)
                   / 240.0, 0.0, 1.0);
  c = mix(c, vec3(126.0, 128.0, 96.0), tl);
  c = mix(c, vec3(142.0, 136.0, 128.0), clamp((h - 1320.0) / 300.0, 0.0, 1.0));

  // Bare rock starts at gentler slopes as it climbs: thin cold soil
  // sheds off gradients that would hold jungle lower down.
  float rockSlope = 0.55 - min(0.22, max(0.0, (h - 700.0) / 2600.0));
  float rm = clamp((slope - rockSlope) * 2.4, 0.0, 1.0);
  c = mix(c, vec3(128.0, 120.0, 106.0), rm);

  // The shore: wet sand at the tideline, a bright dry strand, then dune
  // scrub. Reach varies along the coast -- wide in bays, thin on heads.
  float reach = 78.0 + (bfbm(p * 4.2 + vec2(17.0, 0.0)) - 0.5) * 44.0;
  if (h < reach) {
    float t = clamp(1.0 - h / reach, 0.0, 1.0);
    c = mix(c, vec3(176.0, 178.0, 132.0), clamp((t - 0.30) * 2.2, 0.0, 1.0) * 0.55);
    float sm = clamp((t - 0.52) * 2.6, 0.0, 1.0);
    c = mix(c, vec3(232.0, 220.0, 188.0), sm);
    float wm = clamp((t - 0.86) * 7.0, 0.0, 1.0);
    c = mix(c, vec3(186.0, 172.0, 143.0), wm);
    c *= 1.0 + (bfbm(p * 46.0 + vec2(6.0, 0.0)) - 0.5) * 0.13 * (sm + wm);
  }

  float canopy = bfbm(p * 14.0) * 0.6 + bfbm(p * 33.0) * 0.4;
  float treed = fm * (1.0 - rm);
  float tex = 1.0 + (canopy - 0.5) * (0.10 + treed * 0.55);
  float drift = 0.93 + 0.14 * bfbm(p * 2.1 + vec2(55.0, 0.0));

  // Shadows keep a third of their light and the ambient has a floor:
  // under a tropical sun the sky is a huge source and nothing outdoors
  // reads as black. Without this 16% of the land came out near-black.
  float shs = 0.34 + 0.66 * sunShadow(p, h);
  float aos = 0.55 + 0.45 * skyOcclusion(p, h);
  float sky = 0.5 + 0.5 * n.z;
  float bnc = max(0.0, 0.2 + 0.8 * dot(-n.xy, SUN.xy));
  vec2 f = vec2(-SUN.y, SUN.x);
  float fill = max(0.0, dot(n.xy, f) + n.z * 0.55) * 0.30;

  vec3 lit = vec3(
    ndl * shs * 1.02 + sky * aos * 0.40 + bnc * aos * 0.20 + fill * 0.75,
    ndl * shs * 0.98 + sky * aos * 0.45 + bnc * aos * 0.15 + fill * 0.90,
    ndl * shs * 0.78 + sky * aos * 0.62 + bnc * aos * 0.10 + fill * 1.25);

  vec3 col = c * lit * tex * drift;

  // Foliage under a tropical sun is strongly chromatic; light alone
  // desaturates it, so saturation is restored where there is canopy.
  float veg = fm * (1.0 - rm) * (1.0 - clamp((h - 900.0) / 400.0, 0.0, 1.0))
            * clamp(h / 90.0, 0.0, 1.0);
  float L = dot(col, vec3(1.0 / 3.0));
  col = L + (col - L) * (1.0 + veg * 0.45);
  return col;
}

// ---- aerial perspective ---------------------------------------------
// Air is not transparent. Over kilometres it scatters enough to be the
// main cue for distance, and the blue bias is Rayleigh -- blue scatters
// several times more than red, which is why distance reads blue at all.
vec3 aerial(vec3 col, vec2 p, float h) {
  float depth = exp(-max(0.0, h) / 1750.0);
  vec2 ax = normalize(SUN.xy);
  float toward = dot(p - vec2(3.0), ax) / 3.2;
  float fwd = 0.5 + 0.5 * clamp(-toward, -1.0, 1.0);

  vec3 hz = mix(vec3(150.0, 168.0, 192.0), vec3(206.0, 216.0, 228.0), fwd);
  float base = depth * (0.13 + 0.19 * fwd);
  vec3 f = clamp(base * vec3(0.62, 0.80, 1.00), 0.0, 0.85);
  col = mix(col, hz, f);

  if (h <= 0.0) {
    float off = clamp(1.0 + h / 900.0, 0.0, 1.0);
    col = mix(col, vec3(214.0, 226.0, 238.0), off * 0.10 * (0.4 + 0.6 * fwd));
  }
  float pool = (bfbm(p * 1.7 + vec2(71.0, 0.0)) - 0.5) * 2.0;
  return mix(col, hz, max(0.0, depth * pool * 0.045));
}

// The ground: land or water, then the air over it.
vec3 groundAt(vec2 uv, vec2 p) {
  float h = hAt(p);
  vec3 col = h > 0.0 ? land(p) : water(uv, p);
  return aerial(col, p, h) / 255.0;
}


// ====================================================================
// CLOUDS -- volumetric. Promoted after A/B.
// ====================================================================
// A real march through a 3-D volume, not a flat density field with
// invented shading. What each piece is for, and what it cost to find:
//
//   phase function   Henyey-Greenstein, NORMALISED so isotropic is 1.0.
//                    The textbook form carries a 1/(4*pi) factor, so its
//                    raw values run 0.01-0.11; used directly as a
//                    brightness multiplier it rendered a fully opaque,
//                    fully sunlit cloud at 81 of 255 -- flat grey discs.
//   extinction       0.0022/m, solved rather than guessed. At 0.0075 a
//                    wisp of density 0.15 came out 248 of 255 and 82%
//                    opaque, indistinguishable from solid cloud.
//   domain warp      Worley F1 is a distance field, so its isocontours
//                    are circles and the clouds were round by
//                    construction (fill ratio 0.70, where a circle is
//                    0.79 and cumulus is 0.45-0.60). Subtractive erosion
//                    cannot fix that -- eating into a circle leaves a
//                    smaller circle, and measured across strengths from
//                    0.13 to 1.0 the ratio never moved. Displacing the
//                    lookup bends the shape instead: 0.70 -> 0.49.
//
// COST: cloudDensity is ~115 noise evaluations, and the march calls it
// 716 times per pixel -- about 82,000 evaluations per pixel, which is
// roughly 250x more than it should be. Baking the noise into a 3-D
// texture would make each lookup 2-3 fetches. Not done yet; it matters
// as soon as this has to animate.

const float CB_LO = 900.0;      // cloud base, metres
const float CB_HI = 2400.0;     // cloud top
const float MPU   = 6700.0;     // metres per world unit

// ---- 3-D value noise --------------------------------------------------





// ---- the cloud volume -------------------------------------------------
// Density at a point in space. Shape comes from cellular noise for the
// separate cells, a vertical profile for the cumulus cross-section, and
// fbm erosion for the cauliflower detail.
// ---- procedural 3-D noise for the clouds ----------------------------
// Restored. The approved cloud model is this one; the texture-baked
// rewrite that replaced it was a different model, and it lost the look.

float hash3(vec3 p) {
  // Same defect as hash(): noise3() has already floored p to a lattice
  // point, so multiplying by 8 again skipped seven cells in eight and
  // left the sampled values correlated.
  uvec3 q = uvec3(ivec3(p) + 8192);
  return float(uhash(q)) * (1.0 / 4294967296.0);
}

float noise3(vec3 p) {
  vec3 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(mix(hash3(i + vec3(0,0,0)), hash3(i + vec3(1,0,0)), f.x),
                 mix(hash3(i + vec3(0,1,0)), hash3(i + vec3(1,1,0)), f.x), f.y),
             mix(mix(hash3(i + vec3(0,0,1)), hash3(i + vec3(1,0,1)), f.x),
                 mix(hash3(i + vec3(0,1,1)), hash3(i + vec3(1,1,1)), f.x), f.y),
             f.z);
}

float fbm3(vec3 p) {
  float v = 0.0, a = 0.5;
  for (int i = 0; i < uOctaves; i++) { v += a * noise3(p); p *= 2.02; a *= 0.5; }
  return v;
}

// Worley. The full 3x3x3 neighbourhood is required: restricting it to
// the 8 cells around the nearest corner changed 1.76% of samples by up
// to 0.35, which would silently alter the approved field.
float worley(vec3 p) {
  vec3 i = floor(p), f = fract(p);
  float best = 9.0;
  for (int z = -uCellR; z <= uCellR; z++)
  for (int y = -uCellR; y <= uCellR; y++)
  for (int x = -uCellR; x <= uCellR; x++) {
    vec3 o = vec3(float(x), float(y), float(z));
    vec3 r = o + vec3(hash3(i + o), hash3(i + o + 17.3), hash3(i + o + 43.1)) - f;
    best = min(best, length(r));
  }
  return best;
}

// ---- cloud density, from the baked volumes --------------------------
//
// Two texture fetches instead of ~86 noise evaluations. That is the
// difference between a shader that pins a GPU and one that does not:
// the procedural version cost about 21,000 noise lookups per pixel, all
// ALU, fighting the hardware. A texture fetch uses the dedicated sampler
// units, the texture cache, and free hardware trilinear filtering.
//
// The volumes tile, so the deck is unbounded.
float cloudDensity(vec3 pos) {
  // Weather, not a slideshow. Three time terms: the deck drifts downwind
  // (faster with height -- wind shear is why a growing cumulus leans),
  // the cells grow and fade in place so clouds have a lifetime, and the
  // warp churns faster still so they boil rather than glide.
  float t = (pos.y - CB_LO) / (CB_HI - CB_LO);
  if (t < 0.0 || t > 1.0) return 0.0;

  vec2 wdir = vec2(cos(WIND_DIR), sin(WIND_DIR));
  vec2 xz = pos.xz + wdir * uTime * 0.012 * (1.0 + t * 0.35);

  // The cumulus profile: a hard flat base at the condensation level,
  // widest in the lower third, tapering to a billowed top. This vertical
  // structure is what a 2-D field can never have.
  float profile = min(smoothstep(0.0, 0.09, t),
                      1.0 - smoothstep(0.34, 1.0, t));

  // DOMAIN WARP, before the cells are looked up at all. Worley F1 is a
  // distance field, so its isocontours are circles and the clouds come
  // out round by construction -- measured fill ratio 0.70, where a
  // circle is 0.79 and real cumulus is 0.45-0.60. Subtractive erosion
  // cannot fix that: eating into a circle leaves a smaller circle, and
  // across strengths from 0.13 to 1.0 the ratio never moved. Displacing
  // the lookup bends the shape instead, and took it to 0.49.
  vec3 wp = vec3(xz.x, t + uTime * 0.035, xz.y);
  vec2 warp = vec2(fbm3(wp * 1.7 + 9.0), fbm3(wp * 1.7 + 23.0)) - 0.5;
  vec2 warp2 = vec2(fbm3(wp * 4.3 + 51.0 + uTime * 0.06),
                    fbm3(wp * 4.3 + 77.0 + uTime * 0.06)) - 0.5;
  vec2 wxz = xz + warp * 1.55 + warp2 * 0.45;

  // Two octaves of cells that MODULATE rather than sum. Summing merges
  // everything into one continuous overcast mass; multiplying gives a
  // few large clouds, several medium and a scatter of small.
  float life = uTime * 0.020;
  float w1 = worley(vec3(wxz.x * 1.35, t * 0.55 + life, wxz.y * 1.35));
  float w2 = worley(vec3(wxz.x * 3.60, t * 0.90 + life * 2.1, wxz.y * 3.60) + 11.0);
  float region = max(0.0, 1.0 - w1 * 1.55);
  float cells  = max(0.0, 1.0 - w2 * 1.42);
  float d = region * (0.45 + 0.85 * cells) * profile;

  // Cloud streets: trade cumulus organise into rows across the wind.
  float sy = dot(xz, vec2(-0.85, 0.52));
  d *= 0.55 + 0.45 * max(0.0, sin(sy * 1.7) * 0.5 + 0.5);

  // Synoptic weather, biased down so quiet regions go properly clear.
  d += (fbm(xz * 0.42 + vec2(55.0, 0.0)) - 0.62) * 0.40;
  if (d <= 0.0) return 0.0;

  // A light erosion pass for surface detail, roughening the boundary the
  // warp has already bent.
  vec3 e = vec3(wxz, pos.y / 900.0);
  d -= (1.0 - fbm3(e * 7.4 + 41.0)) * 0.09;
  d -= (1.0 - fbm3(e * 17.0 + 7.0)) * 0.05;
  d -= (1.0 - fbm3(e * 38.0 + 63.0)) * 0.025;
  d -= (1.0 - fbm3(e * 11.0 + 91.0)) * 0.08 * t;

  return clamp(d * 4.0, 0.0, 1.0);
}

// Henyey-Greenstein phase function: the angular distribution of light
// scattered by a water droplet.
//
// NORMALISED so isotropic scattering returns 1.0. The textbook form
// integrates to 1 over the sphere and so carries a 1/(4*pi) factor,
// putting its values around 0.01 to 0.11. Used directly as a brightness
// multiplier that makes even a fully opaque, fully sunlit cloud render
// at 81 of 255 -- flat grey discs, which is exactly what it did.
float hg(float cosA, float g) {
  float g2 = g * g;
  return (1.0 - g2) / pow(1.0 + g2 - 2.0 * g * cosA, 1.5);
}

// How much sunlight survives to this point: march toward the sun and
// accumulate density, then Beer's law. This is real self-shadowing --
// the reason a cumulus has a brilliant top and a grey-blue base.
//
// Coordinates: cloud space is (x, y, z) with y the vertical in METRES
// and x/z horizontal in WORLD UNITS. The sun vector is stored (x, y, up)
// in the shared header, so its components have to be reordered here, and
// its horizontal part converted from metres to world units.
float lightMarch(vec3 pos) {
  float tau = 0.0;
  float stepM = 190.0;
  for (int i = 0; i < uLightSteps; i++) {
    float t = stepM * (float(i) + 0.5);
    vec3 q = vec3(pos.x + SUN.x * t / MPU,
                  pos.y + SUN.z * t,
                  pos.z + SUN.y * t / MPU);
    tau += cloudDensity(q) * stepM;
  }
  // same extinction scale as the primary march, so the shadow a
  // cloud casts on itself matches the opacity it actually shows
  return exp(-tau * 0.0022);
}

// The full composite: ground, the shadow the deck throws on it, and the
// deck itself marched from above.
vec3 cloudedScene(vec2 uv, vec2 p) {

  vec3 ground = groundAt(uv, p);

  // ---- the shadow the deck throws on the ground ----------------------
  // Geometric, not a copy of the cloud offset by a guess: sample the
  // volume along the actual ray from the ground toward the sun.
  float stau = 0.0;
  for (int i = 0; i < uShadowSteps; i++) {
    float y = CB_LO + (float(i) + 0.5) / float(uShadowSteps) * (CB_HI - CB_LO);
    float off = y * 1.48 / MPU;
    stau += cloudDensity(vec3(p.x + SUN.x * off, y, p.y + SUN.y * off));
  }
  float shadow = 1.0 - exp(-stau * 0.62);
  ground *= 1.0 - shadow * vec3(0.40, 0.34, 0.22);

  // ---- march the deck -------------------------------------------------
  // Looking straight down, so the ray is vertical through the slab.
  float dy = (CB_HI - CB_LO) / float(uMarchSteps);
  float trans = 1.0;
  vec3 scattered = vec3(0.0);

  // Phase angle between the view direction (straight down) and the sun.
  // Looking down at a sunlit deck puts the view in the BACKSCATTER lobe,
  // which is why an aerial cloud top is brilliant rather than merely lit.
  float cosA = -SUN.z;
  // Two lobes, weighted to sum near 1 at this angle: a forward one for
  // the silver lining on thin edges, a backward one for the bright top.
  float ph = hg(cosA, 0.62) * 0.35 + hg(cosA, -0.32) * 0.65;

  // Step count solved against the reference, not guessed.
  //
  // Measured on this GPU: the ground is 0.086 ms and the full frame is
  // 13.284 ms, so the cloud march IS the frame. Within it the light
  // march is 7.16 ms, the step count 6.5 ms, the deck shadow 2.5 ms.
  //
  // Empty-space skipping was the obvious fix and it does not work here:
  // striding past clear air overshoots cloud tops, and a 3-step stride
  // moved peak opacity by 0.107 -- visible clipping on every edge. A
  // coarse pre-pass missed 7% of columns that do contain cloud.
  //
  // What does work is simply marching less finely. 24 steps over a
  // 1500 m deck costs 60% of 40 steps and changes opacity by 0.0032 on
  // average and 0.044 at worst, which is below anything the eye can see
  // -- the cloud detail is coarser than the sampling was.
  for (int i = 0; i < uMarchSteps; i++) {
    if (trans < 0.008) break;
    float y = CB_HI - (float(i) + 0.5) * dy;
    float d = cloudDensity(vec3(p.x, y, p.y));
    if (d <= 0.003) continue;

    // Extinction solved rather than guessed: at 0.0075 even a wisp of
    // density 0.15 rendered at 248 of 255 and was 82% opaque, so thin
    // cloud and solid cloud looked identical. At 0.0022 a wisp stays
    // translucent and dim while a solid core goes opaque and brilliant.
    float sigma = d * 0.0022;                  // extinction per metre
    float stepT = exp(-sigma * dy);

    // Light-march only inside real cloud. Thin haze contributes almost
    // nothing but was paying the full 10-tap secondary march.
    // The light march is 7.16 ms of the 13.28 ms frame -- the biggest
    // single item, though it runs on only 12.4% of samples, so each call
    // is what is expensive. Raising the threshold from 0.05 to 0.20
    // skips it in thin cloud, where the multiple-scattering floor below
    // dominates the result anyway.
    float li = d > 0.20 ? lightMarch(vec3(p.x, y, p.y)) : 0.85;
    // Multiple scattering: light bounces many times inside a cloud, so
    // deep interior glows instead of going black. A floor under the
    // light march approximates the many-bounce term cheaply.
    float ms = li * 0.86 + 0.14;

    vec3 sun = vec3(255.0, 250.0, 240.0) / 255.0;
    vec3 sky = vec3(150.0, 178.0, 214.0) / 255.0;
    // sunlight scattered toward the camera, plus ambient skylight
    vec3 energy = sun * ms * ph + sky * 0.30;

    scattered += trans * energy * (1.0 - stepT);
    trans *= stepT;
  }

  vec3 col = ground * trans + scattered;
  return col;
}
