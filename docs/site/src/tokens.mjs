// The desktop's own colors, corners and letters, from the file that the desktop is built with.
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { parse } from 'smol-toml';

const tokens = parse(readFileSync(join(process.cwd(), '../../andromeda-ui/protocols/design-tokens.toml'), 'utf8'));
const roles = ['label_1', 'label_2', 'label_3', 'fill_1', 'fill_2', 'fill_3', 'separator', 'stroke', 'accent', 'accent_text', 'on_accent', 'tint_regular', 'window', 'view', 'card', 'sidebar', 'popover', 'diff_add', 'diff_del', 'term_blue', 'term_yellow'];
const scheme = (name) => roles.map((role) => {
  const value = tokens.scheme[name][role];
  if (!value) throw new Error(`design-tokens.toml has no scheme.${name}.${role}`);
  return `--${role.replaceAll('_', '-')}:${value};`;
}).join('');
const radius = ['r4', 'r8', 'r12', 'r16', 'r20'].map((r) => `--${r}:${tokens.radius[r]}px;`).join('');

// The picture of the parts is dark in both looks, so its colors stay the dark ones.
const parts = Object.entries({ shell: 'accent_text', apps: 'term_blue', compositor: 'term_yellow' }).map(([part, role]) => `--part-${part}:${tokens.scheme.dark[role]};`).join('') + '--part-under:#a5a5ad;';

// The page behind everything is the dark glass of the bar without the picture behind it, and the plain view in the light.
export const css = `:root{${radius}${scheme('dark')}--page:${tokens.scheme.dark.tint_regular.slice(0, 7)};${parts}}` +
  `:root[data-theme='light']{${scheme('light')}--page:${tokens.scheme.light.view};}`;
