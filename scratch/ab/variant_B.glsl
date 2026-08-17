// ============================================================
// VARIANT — B.  The only file that changes between rounds.
// ============================================================
// Nothing under test right now: the volumetric clouds were approved and
// promoted into common.glsl, so both panels currently render the same
// scene. The next round's change goes here.

in vec2 vUV;
out vec4 fragColor;

void main() {
  vec2 p = vUV * WORLD;
  fragColor = vec4(cloudedScene(vUV, p), 1.0);
}
