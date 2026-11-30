// Side-by-side comparison page: the real OpenBot orb (its own CSS, palette and sizing, straight
// from upstream) on the left, then the firmware port's rendered frame for each OPENBOT_ORB_TINT
// variant named on the command line (build/obk_orb/<variant>/<state>.png), one row per state.
// Writes one self-contained HTML document to stdout.
import { homedir } from 'node:os';
import { pathToFileURL } from 'node:url';

// The upstream checkout; override with OPENBOT_DIR.
const UP = process.env.OPENBOT_DIR ?? `${homedir()}/orca/OpenBot`;
const up = (p) => import(pathToFileURL(`${UP}/${p}`).href);
const {
  AGENT_ORB_CSS,
  AGENT_ORB_GLOW,
  AGENT_ORB_LOOP_SECONDS,
  agentOrbDriftSeconds,
  agentOrbSizing,
} = await up('shared/agent-orb.ts');
const { ORB_PALETTES } = await up('app/src/lib/orb-palette.ts');

const SIZE = 466;
const VARIANTS = process.argv.slice(2);
if (VARIANTS.length === 0) {
  console.error('usage: node obk_orb_ref_html.mjs VARIANT...  (e.g. lowres perpixel)');
  process.exit(2);
}
const PALETTE = ORB_PALETTES[6];

// ai-core.tsx AI_STATE_MOTION, transcribed.
const STATES = {
  idle:      { glow: 0.15, hue: 0,   sat: 0.75, scale: 0.94, speed: 0.6 },
  listening: { glow: 0.6,  hue: 0,   sat: 1.05, scale: 1.06, speed: 1 },
  thinking:  { glow: 0.35, hue: 18,  sat: 1,    scale: 1,    speed: 2.4 },
  streaming: { glow: 0.45, hue: -10, sat: 1,    scale: 1.02, speed: 1.4 },
  done:      { glow: 0.7,  hue: 0,   sat: 1,    scale: 1.1,  speed: 0.8 },
  error:     { glow: 0.25, hue: 0,   sat: 0.3,  scale: 0.96, speed: 1 },
};

const sz = agentOrbSizing(SIZE);
const { blurRatio, insetRatio, maxOpacity } = AGENT_ORB_GLOW;

function row(name, m) {
  const orbVars = [
    '--bg:#000',
    `--c1:${PALETTE.c1}`, `--c2:${PALETTE.c2}`, `--c3:${PALETTE.c3}`, `--c4:${PALETTE.c4}`,
    `--animation-duration:${AGENT_ORB_LOOP_SECONDS / m.speed}s`,
    `--drift-duration:${agentOrbDriftSeconds(m.speed)}s`,
    `--blur-amount:${sz.blur}px`,
    `--contrast-amount:${sz.contrast}`,
    `--dot-size:${sz.dotSize}px`,
    `--mask-radius:${sz.maskRadius}`,
    `--rim:${sz.rim}px`,
    `--shadow-spread:${sz.shadowSpread}px`,
    `width:${SIZE}px`, `height:${SIZE}px`,
    `filter:saturate(${m.sat}) hue-rotate(${m.hue}deg)`,
    `transform:scale(${m.scale})`,
  ].join(';');
  const bloom = [
    'position:absolute',
    'border-radius:9999px',
    `background:radial-gradient(circle at 50% 50%, ${PALETTE.c2} 0%, transparent 64%)`,
    `opacity:${m.glow * maxOpacity}`,
    `inset:-${insetRatio * SIZE}px`,
    `filter:blur(${blurRatio * SIZE}px)`,
  ].join(';');
  return `<div class="cell">
  <div class="label">${name}</div>
  <div class="stage" style="width:${SIZE}px;height:${SIZE}px">
    <div style="${bloom}"></div>
    <div class="agent-orb" style="${orbVars}"><div class="agent-orb-layer agent-orb-sheen"></div><div class="agent-orb-layer agent-orb-rim"></div></div>
  </div>
</div>
${VARIANTS.map((v) => `<div class="cell">
  <div class="label">${name} (port, tint ${v})</div>
  <img src="build/obk_orb/${v}/${name}.png" width=${SIZE}>
</div>`).join('\n')}`;
}

const rows = Object.entries(STATES).map(([name, m]) => row(name, m)).join('\n');

process.stdout.write(`<!doctype html>
<html><head><meta charset="utf-8"><title>OpenBot orb: reference vs port (tint ${VARIANTS.join(', ')})</title>
<style>${AGENT_ORB_CSS}</style>
<style>
body { background: #000; color: #aaa; font: 13px system-ui, sans-serif; margin: 24px; }
.grid { display: grid; grid-template-columns: repeat(${1 + VARIANTS.length}, ${SIZE + 160}px); gap: 24px; }
.cell { position: relative; padding: 80px; }
.label { position: absolute; top: 8px; left: 8px; }
.stage { position: relative; }
.cell img { display: block; }
</style></head>
<body><div class="grid">
${rows}
</div></body></html>
`);
