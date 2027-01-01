// What the pages say about the desktop, read from the code they describe, so a page cannot fall behind it.
import { readFileSync } from 'node:fs';
import { join } from 'node:path';

// npm runs every script in docs/site.
const read = (path) => readFileSync(join(process.cwd(), '../..', path), 'utf8');

const sources = {
  desk: 'andromeda-ui/assets/translations/en.json',
  files: 'apps/files/translations/en.json',
  store: 'apps/store/translations/en.json',
  compositor: 'compositor/translations/en.json',
  notes: 'apps/notes/translations/en.json',
  player: 'apps/player/translations/en.json',
  terminal: 'apps/terminal/translations/en.json',
  time: 'apps/time/translations/en.json',
  viewer: 'apps/viewer/translations/en.json',
};
const loaded = {};

// The words a button or a page shows today. A name that was removed or renamed in the code stops the build.
export function label(key, source = 'desk') {
  if (!sources[source]) throw new Error(`No texts named "${source}"`);
  loaded[source] ??= JSON.parse(read(sources[source]));
  const text = key.split('.').reduce((at, part) => at?.[part], loaded[source]);
  if (typeof text !== 'string') throw new Error(`${sources[source]} has no text "${key}": correct the page that shows it`);
  return text;
}

// The installer accepts these, but their own packages are too old for Andromeda today. Install says why.
const waiting = ['Kali'];

// The systems install.sh accepts, in its own words, without the waiting ones.
export function systems() {
  const found = read('install.sh').match(/"Andromeda supports (.+) \(this is /);
  if (!found) throw new Error('install.sh no longer names the systems it supports');
  const names = found[1].split(/, | and /);
  for (const name of waiting) {
    if (!names.includes(name)) throw new Error(`install.sh no longer names ${name}: take it out of "waiting" and off the install page`);
  }
  const list = names.filter((name) => !waiting.includes(name));
  return `${list.slice(0, -1).join(', ')} and ${list.at(-1)}`;
}

const keyNames = {
  Mod: 'Super', Return: 'Enter', Period: '.', Comma: ',', Equal: '=', Minus: '-', BracketLeft: '[', BracketRight: ']',
  Left: '←', Right: '→', Up: '↑', Down: '↓', Page_Up: 'Page Up', Page_Down: 'Page Down', WheelUp: 'wheel up',
  WheelDown: 'wheel down', Escape: 'Esc', Print: 'Print Screen', XF86AudioRaiseVolume: 'Volume up',
};

// The shortcuts of a new install: every line under [keybinds] in the starting configuration.
function shortcuts() {
  const section = read('compositor/examples/config.toml').split(/^\[keybinds\]$/m)[1].split(/^\[/m)[0];
  const found = new Map();
  for (const line of section.split('\n')) {
    const match = line.match(/^"([^"]+)"\s*=\s*(?:\{\s*action\s*=\s*)?"([^"]+)"/);
    if (match) found.set(match[2], [...(found.get(match[2]) ?? []), match[1]]);
  }
  return found;
}
let binds;

// The keys of an action, such as [['Super', 'Q']]. An action without keys stops the build.
export function keys(action) {
  binds ??= shortcuts();
  const chords = binds.get(action);
  if (!chords) throw new Error(`compositor/examples/config.toml has no shortcut for "${action}"`);
  // Keys come before the mouse wheel.
  const order = [...chords].sort((a, b) => a.includes('Wheel') - b.includes('Wheel'));
  return order.map((chord) => chord.split('+').map((key) => keyNames[key] ?? key));
}

export function actions() {
  binds ??= shortcuts();
  return [...binds.keys()];
}

// A text that has to stand in a file word for word.
export function said(file, text) {
  if (!read(file).includes(text)) throw new Error(`${file} no longer has "${text}": correct the page that shows it`);
  return text;
}
