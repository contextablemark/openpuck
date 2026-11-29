// Dump orb palette indices as TSV (class, seed, index), straight from the upstream TypeScript.
//
// This is the ground truth the C port of orbPalette is diffed against. The algorithm is never
// retyped here: the index comes from the real orbPalette. The only local hash is used to pick
// uuid candidates that land on a starter palette (raw hash % 8 of 0 or 6), which is what
// exercises the reroute branch.
import os from 'node:os';
import { pathToFileURL } from 'node:url';

const dir = process.env.OPENBOT_DIR ?? os.homedir() + '/orca/OpenBot';
const { ORB_PALETTES, orbPalette } =
  await import(pathToFileURL(`${dir}/app/src/lib/orb-palette.ts`).href);

function mulberry32(a) {
  return () => {
    a = (a + 0x6d2b79f5) | 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}
const rng = mulberry32(12345);

function rawHash(seed) {
  let h = 0x811c9dc5;
  for (let i = 0; i < seed.length; i++) {
    h ^= seed.charCodeAt(i);
    h = Math.imul(h, 0x01000193);
  }
  return h >>> 0;
}

const hex = (n) => Array.from({ length: n }, () => Math.floor(rng() * 16).toString(16)).join('');
const uuid = () =>
  `agent_${hex(8)}-${hex(4)}-4${hex(3)}-${'89ab'[Math.floor(rng() * 4)]}${hex(3)}-${hex(12)}`;

const rows = [];
const add = (cls, seed) => rows.push([cls, seed, ORB_PALETTES.indexOf(orbPalette(seed))]);

add('starter', 'general-assistant');
add('starter', 'personal-assistant');
add('empty', '');

const reroute = [];
const plain = [];
while (reroute.length < 3 || plain.length < 2) {
  const seed = uuid();
  const m = rawHash(seed) % 8;
  if (m === 0 || m === 6) { if (reroute.length < 3) reroute.push(seed); }
  else if (plain.length < 2) plain.push(seed);
}
reroute.forEach((seed, i) =>
  add('reroute', i === 0 ? 'agent_' + seed.slice(6).toUpperCase() : seed));
plain.forEach((seed) => add('uuid', seed));

add('utf16', 'café-bot');
add('utf16', 'ünïcødé');
add('utf16', '🤖bot');

const alphabet = 'abcdefghijklmnopqrstuvwxyz0123456789_-';
for (let i = 0; i < 40; i++) {
  const len = 4 + Math.floor(rng() * 21);
  let seed = '';
  for (let j = 0; j < len; j++) seed += alphabet[Math.floor(rng() * alphabet.length)];
  add('ascii', seed);
}

process.stdout.write(rows.map((r) => r.join('\t')).join('\n') + '\n');
