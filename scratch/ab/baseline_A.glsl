// ============================================================
// BASELINE — A.  Frozen. Never edited between rounds.
// ============================================================
// The approved model: eroded terrain, water, land, aerial haze, and a
// volumetric cumulus deck with the shadows it casts.

in vec2 vUV;
out vec4 fragColor;

void main() {
  vec2 p = vUV * WORLD;
  fragColor = vec4(cloudedScene(vUV, p), 1.0);
}
