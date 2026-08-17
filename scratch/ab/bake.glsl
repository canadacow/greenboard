// ============================================================
// NOISE BAKE -- runs 128 times at startup, never per frame.
// ============================================================
//
// Renders the cloud volume into a 3-D texture, one z-layer per draw.
// This is what production cloud systems do: the per-frame shader never
// evaluates noise, it samples this.
//
// The cost comparison is the whole point. Evaluating the field
// procedurally cost about 21,000 noise lookups per pixel, every frame --
// roughly 22 G evaluations per frame at this resolution. Baking is 2.1 M
// texels x ~86 lookups = 0.2 G evaluations, ONCE. The bake is cheaper
// than a single frame used to be, and afterwards each density sample is
// one hardware-filtered texture fetch.
//
// Everything here TILES. The lattice wraps at the texture period and the
// Worley feature points wrap with it, so the deck can repeat forever
// without a visible seam.

in vec2 vUV;
out vec4 fragColor;

uniform float uLayer;      // which z-slice, 0..1
uniform float uRes3D;      // edge length of the volume
uniform int   uWhich;      // 0 = shape volume, 1 = detail volume

// ---- tiling integer hash --------------------------------------------
uint uhashB(uvec3 v) {
  v = v * 1664525u + 1013904223u;
  v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
  v ^= v >> 16u;
  v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
  return v.x;
}

// Wrapped so the lattice is periodic -- this is what makes it tile.
float hashB(vec3 p, float period) {
  vec3 w = mod(p, vec3(period));
  return float(uhashB(uvec3(w + 0.5))) * (1.0 / 4294967296.0);
}

float vnoiseB(vec3 p, float period) {
  vec3 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  float n000 = hashB(i + vec3(0,0,0), period);
  float n100 = hashB(i + vec3(1,0,0), period);
  float n010 = hashB(i + vec3(0,1,0), period);
  float n110 = hashB(i + vec3(1,1,0), period);
  float n001 = hashB(i + vec3(0,0,1), period);
  float n101 = hashB(i + vec3(1,0,1), period);
  float n011 = hashB(i + vec3(0,1,1), period);
  float n111 = hashB(i + vec3(1,1,1), period);
  return mix(mix(mix(n000, n100, f.x), mix(n010, n110, f.x), f.y),
             mix(mix(n001, n101, f.x), mix(n011, n111, f.x), f.y), f.z);
}

float vfbmB(vec3 p, float period) {
  float v = 0.0, a = 0.5, fr = 1.0;
  for (int i = 0; i < 5; i++) {
    v += a * vnoiseB(p * fr, period * fr);
    fr *= 2.0; a *= 0.5;
  }
  return v;
}

// Tiling Worley, inverted so cloud sits where the feature points are.
float worleyB(vec3 p, float cells) {
  vec3 s = p * cells;
  vec3 i = floor(s);
  float best = 9.0;
  for (int z = -1; z <= 1; z++)
  for (int y = -1; y <= 1; y++)
  for (int x = -1; x <= 1; x++) {
    vec3 c = i + vec3(float(x), float(y), float(z));
    vec3 fp = c + vec3(hashB(c, cells),
                       hashB(c + 71.0, cells),
                       hashB(c + 149.0, cells));
    best = min(best, length(s - fp));
  }
  return max(0.0, 1.0 - best);
}

float remapB(float v, float lo1, float hi1, float lo2, float hi2) {
  return lo2 + (v - lo1) / (hi1 - lo1) * (hi2 - lo2);
}

void main() {
  vec3 p = vec3(vUV, uLayer);

  if (uWhich == 1) {
    // DETAIL: high-frequency Worley for the cauliflower billows that
    // roughen a cloud's boundary.
    fragColor = vec4(worleyB(p, 6.0), worleyB(p, 12.0), worleyB(p, 20.0), 1.0);
    return;
  }

  // SHAPE.
  // r  Perlin-Worley -- fbm whose low end is lifted by a Worley base.
  //    Plain fbm is wispy and plain Worley is bubbly; the remap of one
  //    by the other is what gives billowy cumulus.
  // gba  Worley at rising frequencies, for eroding that shape.
  // fbm sums octaves of 0..1 noise at halving amplitude, so it lands in
  // roughly 0.25..0.75 -- it never reaches either end. Feeding that into
  // the remap left the channel spanning only 0.42..0.82: no sample was
  // ever empty and none was ever dense, which renders as uniform fog.
  // Normalising first gives the remap its full range back.
  float perlin = clamp((vfbmB(p * 6.0, 6.0) - 0.25) * 2.0, 0.0, 1.0);
  float wor = worleyB(p, 6.0);
  float pw = clamp(remapB(perlin, wor - 1.0, 1.0, 0.0, 1.0), 0.0, 1.0);
  fragColor = vec4(pw, worleyB(p, 10.0), worleyB(p, 16.0), worleyB(p, 24.0));
}
