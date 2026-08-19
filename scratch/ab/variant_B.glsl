// ============================================================
// VARIANT — B.  The only file that changes between rounds.
// ============================================================
//
// ROUND CLOSED — APPROVED AND PROMOTED.
//
// The wave-spectrum round is done: sub-24px trains dropped, directional
// spread widened 19 -> 36 degrees, spectrum renormalised over the kept
// trains, depth smoothed 3x3 against the 16 m quantisation staircase,
// shoal 2.0x, cap noise at fbm(p*3.6), shallow edge band widened to
// 60 m. All of it now lives in common.glsl (seaAt, depthSmooth, water),
// so both panels render the approved look.
//
// The p=0.45 amplitude flattening from earlier rounds was NOT promoted:
// slope per train goes as k*amp = lambda^(p-1), so any p below 1 hands
// the normals to the shortest kept trains and the sea reads as grain.
// Measured at p=0.45: slope field decorrelated within 4 px, whitecap
// coverage 19% against the baseline's 1.4%.
//
// B is currently at parity with A. Next experiment goes here.

in vec2 vUV;
out vec4 fragColor;

void main() {
  vec2 p = vUV * WORLD;
  fragColor = vec4(cloudedScene(vUV, p), 1.0);
}
