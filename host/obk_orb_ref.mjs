// Dump the OpenBot orb's pre-blur mesh field as TSV, straight from upstream.
//
// The seven conic-gradient layers are parsed out of AGENT_ORB_CSS rather than
// retyped, and the palettes come from ORB_PALETTES, so this is the ground truth
// the C port is diffed against. Output is the composited colour at each pixel
// of an n x n field, before the CSS blur is applied.
import os from 'node:os';
import { pathToFileURL } from 'node:url';

const root = process.env.OPENBOT_DIR ?? os.homedir() + '/orca/OpenBot';
const { AGENT_ORB_CSS } = await import(pathToFileURL(`${root}/shared/agent-orb.ts`).href);
const { ORB_PALETTES } = await import(pathToFileURL(`${root}/app/src/lib/orb-palette.ts`).href);

const N = Number(process.env.OBK_LOWRES ?? 58);
const PALETTES = [0, 6];
const ANGLES = [0, 37, 180, 311];

const before = AGENT_ORB_CSS.slice(AGENT_ORB_CSS.indexOf('.agent-orb::before'));
const LAYER = new RegExp(
  'conic-gradient\\(\\s*from calc\\(var\\(--angle\\) \\* (-?[\\d.]+)\\) ' +
  'at (\\d+)% (\\d+)%,\\s*var\\(--c(\\d)\\),\\s*' +
  'transparent (\\d+)% (\\d+)%,\\s*var\\(--c\\d\\)\\s*\\)', 'g');
const layers = [...before.matchAll(LAYER)].map((m) => ({
  k: Number(m[1]), cx: Number(m[2]) / 100, cy: Number(m[3]) / 100,
  c: Number(m[4]), a: Number(m[5]) / 100, b: Number(m[6]) / 100,
}));
if (layers.length !== 7) {
  process.stderr.write(`expected 7 conic-gradient layers, found ${layers.length}\n`);
  process.exit(1);
}

const fract = (x) => x - Math.floor(x);
const hex = (h) => [1, 3, 5].map((i) => parseInt(h.slice(i, i + 2), 16) / 255);

function pixel(pal, angle, x, y) {
  const u = (x + 0.5) / N;
  const v = (y + 0.5) / N;
  let rgb = [0, 0, 0];
  for (let i = layers.length - 1; i >= 0; i--) {     // bottom layer first
    const L = layers[i];
    const t = fract(Math.atan2(u - L.cx, -(v - L.cy)) / (2 * Math.PI) - L.k * angle / 360);
    const alpha = t < L.a ? 1 - t / L.a : t <= L.b ? 0 : (t - L.b) / (1 - L.b);
    const col = pal[L.c - 1];
    rgb = rgb.map((d, j) => col[j] * alpha + d * (1 - alpha));
  }
  return rgb;
}

for (const p of PALETTES) {
  const o = ORB_PALETTES[p];
  const pal = [o.c1, o.c2, o.c3, o.c4].map(hex);
  for (const angle of ANGLES) {
    for (let y = 0; y < N; y++) {
      for (let x = 0; x < N; x++) {
        const [r, g, b] = pixel(pal, angle, x, y).map((c) => (c * 255).toFixed(4));
        process.stdout.write(`${p}\t${angle}\t${x}\t${y}\t${r}\t${g}\t${b}\n`);
      }
    }
  }
}
