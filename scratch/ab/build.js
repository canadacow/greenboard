// Regenerate shader.html from the three .glsl sources, with static
// checks first. A shader error only surfaces in the browser, and each
// one has cost a round -- these catch the classes that have actually
// bitten: leaked shader-body symbols, ES 3.00 reserved words, undefined
// functions, missing in/out declarations, and use-before-declaration.
const fs = require('fs');
const D = 'scratch/ab/';
const common = fs.readFileSync(D + 'common.glsl', 'utf8');
const a = fs.readFileSync(D + 'baseline_A.glsl', 'utf8');
const b = fs.readFileSync(D + 'variant_B.glsl', 'utf8');
const bake = '';   // the texture bake is unused: the approved cloud
                   // model is procedural, and baking a DIFFERENT field
                   // is what lost the approved look.
const strip = s => s.replace(/\/\/[^\n]*/g, '');

const bad = [];

// 1. common.glsl is shared and included before any varying or output is
//    declared, so it must not reference shader-body symbols.
for (const sym of ['vUV', 'fragColor', 'gl_FragColor']) {
  if (new RegExp('\\b' + sym + '\\b').test(strip(common)))
    bad.push('common.glsl references ' + sym + ' (only valid in a shader body)');
}

// 2. GLSL ES 3.00 reserved words. Several are legal identifiers in ES
//    1.00, so moving versions can silently break working code.
const RESERVED = ('patch sample subroutine common partition active asm class '
  + 'union enum typedef template this packed resource goto inline noinline '
  + 'public static extern external interface long short half fixed unsigned '
  + 'superp input output filter sizeof cast namespace using row_major snorm '
  + 'unorm attribute varying coherent volatile restrict readonly writeonly '
  + 'precise').split(' ');
for (const [name, src] of [['common', common], ['A', a], ['B', b]])
  for (const w of RESERVED)
    if (new RegExp('\\b' + w + '\\b\\s*[;=)(]').test(strip(src)))
      bad.push(name + ' uses reserved word "' + w + '"');

// 3. Every function called must be defined somewhere.
const all = strip(common + '\n' + a + '\n' + b);
const DEF_RE = /^(?:float|vec2|vec3|vec4|void|Sea|uint|int|uvec3)\s+(\w+)\s*\(/gm;
const defined = new Set([...all.matchAll(DEF_RE)].map(m => m[1]));
const BUILTIN = new Set(('sin cos tan asin acos atan pow exp log exp2 log2 '
  + 'sqrt inversesqrt abs sign floor ceil fract mod min max clamp mix step '
  + 'smoothstep length distance dot cross normalize reflect refract texture '
  + 'textureLod vec2 vec3 vec4 mat2 mat3 mat4 float int bool uint uvec2 '
  + 'uvec3 uvec4 ivec2 ivec3 ivec4 bvec2 bvec3 bvec4 if for while return '
  + 'switch case Sea').split(' '));
for (const m of all.matchAll(/\b([a-zA-Z_]\w*)\s*\(/g))
  if (!defined.has(m[1]) && !BUILTIN.has(m[1]))
    bad.push('call to undefined function "' + m[1] + '"');

// 4. Both shader bodies need their varying and their output.
for (const [n, src] of [['A', a], ['B', b]]) {
  if (!/in vec2 vUV/.test(src)) bad.push(n + ' missing "in vec2 vUV"');
  if (!/out vec4 fragColor/.test(src)) bad.push(n + ' missing "out vec4 fragColor"');
}

// 5. GLSL requires declaration before use. "The function exists" is not
//    the same as "it is declared above the call" -- a call placed higher
//    in the file is a compile error, which has now cost a round.
{
  const src = strip(common);
  const defAt = {};
  let m;
  const re = new RegExp(DEF_RE.source, 'gm');
  while ((m = re.exec(src)) !== null)
    if (defAt[m[1]] === undefined) defAt[m[1]] = m.index;
  for (const name of Object.keys(defAt)) {
    const callRe = new RegExp('\\b' + name + '\\s*\\(', 'g');
    let c;
    while ((c = callRe.exec(src)) !== null) {
      if (c.index < defAt[name]) {
        bad.push('common.glsl calls "' + name + '" before defining it '
               + '(call at ' + c.index + ', definition at ' + defAt[name] + ')');
        break;
      }
    }
  }
}


// 6. The page's own inline JavaScript must parse. A broken string escape
//    or stray brace is just as fatal as a shader error, and just as
//    invisible until the browser loads it.
{
  const page = fs.readFileSync(D + 'shader.html', 'utf8');
  const i = page.lastIndexOf('<script>');
  const j = page.lastIndexOf('</scr' + 'ipt>');
  if (i > 0 && j > i) {
    try {
      new Function(page.slice(i + 8, j));
    } catch (e) {
      bad.push('inline page script does not parse: ' + e.message);
    }
  }
}


// 7. GLSL ES 3.00 gives a default precision to float and sampler2D but
//    NOT to sampler3D, sampler2DArray, or the integer sampler types.
//    Declaring one without a precision qualifier is a compile error.
{
  const src = strip([common, a, b, bake].join('\n'));
  const needsPrecision = ['sampler3D', 'sampler2DArray', 'samplerCube',
                          'isampler2D', 'usampler2D', 'isampler3D', 'usampler3D'];
  for (const t of needsPrecision) {
    const used = new RegExp('uniform\\s+' + t + '\\b').test(src);
    const declared = new RegExp('precision\\s+\\w+\\s+' + t + '\\s*;').test(src);
    if (used && !declared)
      bad.push('uses ' + t + ' but never declares its precision '
             + '(no default exists in ES 3.00)');
  }
}


// 8. A fragment shader may declare exactly one output. A second out
//    is a compile error the other checks do not catch.
for (const [n, src] of [['A', a], ['B', b]]) {
  const outs = (strip(src).match(/^out\s+\w+\s+\w+\s*;/gm) || []).length;
  if (outs > 1) bad.push(n + ' declares ' + outs + ' fragment outputs (only one allowed)');
}

if (bad.length) {
  console.log('BUILD FAILED');
  for (const e of [...new Set(bad)]) console.log('  ' + e);
  process.exit(1);
}

let h = fs.readFileSync(D + 'shader.html', 'utf8');
function repl(html, id, body) {
  const st = html.indexOf('<script id="' + id + '"');
  const op = html.indexOf('>', st) + 1;
  const cl = html.indexOf('</script>', op);
  return html.slice(0, op) + '\n' + body + '\n' + html.slice(cl);
}
for (const [id, body] of [['common', common], ['shaderA', a], ['shaderB', b]])
  h = repl(h, id, body);
fs.writeFileSync(D + 'shader.html', h);
console.log('OK  built  common ' + common.split('\n').length
          + '  A ' + a.split('\n').length
          + '  B ' + b.split('\n').length + ' lines');
