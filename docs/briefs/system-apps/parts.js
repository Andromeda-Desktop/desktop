// Symbols and part builders for mockups that use parts.css. Load before the page script.
const PARTS_ICONS = {
  wifi: '<path d="M2 9a15 15 0 0 1 20 0M5 12.5a10 10 0 0 1 14 0M8.5 16a5 5 0 0 1 7 0"/><circle cx="12" cy="19.5" r=".8" fill="currentColor"/>',
  bt: '<path d="M7 7l10 10-5 4V3l5 4L7 17"/>',
  moon: '<path d="M20 14.5A8 8 0 1 1 9.5 4a6.5 6.5 0 0 0 10.5 10.5z"/>',
  contrast: '<circle cx="12" cy="12" r="9"/><path d="M12 3v18a9 9 0 0 0 0-18z" fill="currentColor"/>',
  chevd: '<path d="M6 9l6 6 6-6"/>', chev: '<path d="M9 6l6 6-6 6"/>', back: '<path d="M15 6l-6 6 6 6"/>',
  vol: '<path d="M4 9h4l5-4v14l-5-4H4z"/><path d="M16.5 9a4 4 0 0 1 0 6M19 6.5a8 8 0 0 1 0 11"/>',
  sun: '<circle cx="12" cy="12" r="4"/><path d="M12 2v2M12 20v2M4.9 4.9l1.4 1.4M17.7 17.7l1.4 1.4M2 12h2M20 12h2M4.9 19.1l1.4-1.4M17.7 6.3l1.4-1.4"/>',
  bell: '<path d="M6 16V11a6 6 0 0 1 12 0v5l2 2H4z"/><path d="M10 20a2 2 0 0 0 4 0"/>',
  pen: '<path d="M4 20l4-1 11-11-3-3L5 16z"/>',
  gear: '<circle cx="12" cy="12" r="3"/><path d="M12 2l2 3 3.5-.5.5 3.5 3 2-2 3 .5 3.5-3.5.5-2 3-3-2-3.5 1.5L6 18.5l-3.5-.5L3 14.5 1.5 12 4 9.5 3.5 6 7 5.5z"/>',
  power: '<path d="M12 3v8"/><path d="M6.3 6.8a8 8 0 1 0 11.4 0"/>',
  lock: '<rect x="5" y="11" width="14" height="10" rx="2.5"/><path d="M8 11V7.5a4 4 0 0 1 8 0V11"/>',
  restart: '<path d="M4 12a8 8 0 1 0 2.4-5.7"/><path d="M4 4v4.5h4.5"/>',
  logout: '<path d="M14 4h4a2 2 0 0 1 2 2v12a2 2 0 0 1-2 2h-4"/><path d="M10 8l-4 4 4 4M6 12h10"/>',
  users: '<circle cx="9" cy="8" r="3.5"/><path d="M2.5 20a6.5 6.5 0 0 1 13 0"/><path d="M16 4.6a3.5 3.5 0 0 1 0 6.8M18 14a6.5 6.5 0 0 1 3.5 6"/>',
  download: '<path d="M12 4v11M7 10.5l5 5 5-5M5 20h14"/>',
  bat: '<rect x="2.5" y="7" width="17" height="10" rx="2.5"/><rect x="4.5" y="9" width="10" height="6" rx="1" fill="currentColor" stroke="none"/><path d="M21.5 10.5v3"/>',
  check: '<path d="M5 12.5l4.5 4.5L19 7.5"/>', x: '<path d="M6 6l12 12M18 6L6 18"/>',
  alert: '<path d="M12 3l10 18H2z"/><path d="M12 10v5M12 18h.01"/>',
  clock: '<circle cx="12" cy="12" r="9"/><path d="M12 7v5l3 2"/>',
  chip: '<rect x="6" y="6" width="12" height="12" rx="2"/><path d="M9 2v4M15 2v4M9 18v4M15 18v4M2 9h4M2 15h4M18 9h4M18 15h4"/>',
  srch: '<circle cx="11" cy="11" r="7"/><path d="M20 20l-4-4"/>',
  leaf: '<path d="M5 19c0-8 5-14 15-14 0 10-6 15-14 15"/><path d="M5 19l7-7"/>',
  pause: '<path d="M9 6v12M15 6v12"/>',
  gauge: '<path d="M4 16a8 8 0 1 1 16 0"/><path d="M12 16l4-5"/>',
  firmware: '<rect x="3" y="4" width="18" height="13" rx="2"/><path d="M8 21h8M12 17v4M8 10.5l2.5 2.5L16 8"/>',
};
document.write('<svg width="0" height="0" style="position:absolute"><defs>' +
  Object.entries(PARTS_ICONS).map(([k, v]) => `<symbol id="${k}" viewBox="0 0 24 24">${v}</symbol>`).join('') + '</defs></svg>');

const S = (id, c = '') => `<svg class="i ${c}"><use href="#${id}"/></svg>`;
const appIcon = (name, size = 32) => `<span style="display:inline-block;width:${size}px;height:${size}px;flex:none;background:url(act-icons/${name}.svg) center/contain no-repeat"></span>`;

// Tile: icon, title, subtitle; o.on = accent round icon, o.hover, o.off, o.trail = trailing html.
const tile = (ic, t, sub, o = {}) => `<div class="tile${o.hover ? ' hover' : ''}${o.off ? ' off' : ''}${o.foc ? ' foc' : ''}${o.cls ? ' ' + o.cls : ''}">` +
  `<span class="ri${o.on ? ' on' : ''}">${S(ic)}</span><span class="tx"><b>${t}</b>${sub ? `<small>${sub}</small>` : ''}</span>${o.trail || ''}</div>`;
const crow = (ic, t, sub, o = {}) => `<div class="crow"><span class="ri${o.on ? ' on' : ''}">${S(ic)}</span><span class="tx"><b>${t}</b>${sub ? `<small>${sub}</small>` : ''}</span>${o.trail || ''}</div>`;
const bar = (right = `${S('wifi')}${S('bat')}82 %<span style="width:4px"></span>22:08`) =>
  `<div class="bar"><span class="island" style="gap:5px;padding:0 12px"><i style="width:20px;height:7px;border-radius:4px;background:var(--label-1)"></i><i style="width:7px;height:7px;border-radius:4px;background:var(--label-3)"></i><i style="width:7px;height:7px;border-radius:4px;background:var(--label-3)"></i></span><span class="island c">Sat 7 Nov</span><span class="island">${right}</span></div>`;
const win = (img, x, y, w, h) => `<div class="bgwin" style="left:${x}px;top:${y}px;width:${w}px;height:${h}px;background-image:url(sw-img/${img}.png)"></div>`;
