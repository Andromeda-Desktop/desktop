// Content only (no layout): normal and worst data; the page swaps with #data=worst.
const WORST = location.hash.includes('data=worst') || window.FORCE_WORST === true;
const DATA = WORST ? {
  name: 'Andromeda desktop — Q3 2026 performance and power review (final, signed, v12 copy) Ünïcödé 性能.pdf',
  page: 1284, pages: 1284, zoom: '800 %',
  query: 'frame-time p99', hit: '1,247 of 3,906',
  tabs: ['Andromeda desktop — Q3 2026 performance and power review (final, signed, v12 copy) Ünïcödé 性能.pdf', 'a.pdf', 'lease-2026-signed.pdf', 'Rechnung 2026-11 Stadtwerke München.pdf', 'thesis-draft-7.pdf', 'scan0001.pdf', 'IMG_4471.jpg', 'manual-HD520.pdf', 'notes.pdf'],
  outline: [
    [0, 'Summary'], [0, '4 Graphics'], [1, '4.3 Glass material'], [2, '4.3.2 Blur passes'],
    [3, '4.3.2.1 Intel HD 520 (Skylake GT2) glass blur pass at 2x scale with damage tracking off'],
    [4, '4.3.2.1.a Measured with tests/glass-live.sh, mpv default, 0 missed frames'], [0, '5 Power'], [0, 'Appendix: raw frame-time tables for every run in this review'],
  ],
  current: 4, tool: 'note', noteOpen: true,
  heading: '4.3.2.1 Intel HD 520 (Skylake GT2) glass blur pass at 2x scale with damage tracking off',
} : {
  name: 'Q3 performance review.pdf', page: 3, pages: 12, zoom: '118 %',
  query: 'latency', hit: '3 of 17',
  tabs: ['Q3 performance review.pdf', 'lease-2026-signed.pdf'],
  outline: [[0, 'Summary'], [0, '1 Scope'], [1, '1.1 Method'], [0, '2 Results'], [1, '2.1 Frame time'], [1, '2.2 Input latency'], [0, '3 Next steps']],
  current: 4, tool: 'select', noteOpen: false,
  heading: '2.1 Frame time',
};
const BODY = [
  'We measured every frame the compositor presented during a 10-minute session on the reference laptop: scrolling a 64-page PDF, dragging windows over video, and typing in the terminal.',
  'The p99 frame time stayed under the 8.3 ms budget for 120 Hz in all three scenes. Input latency, from the key press to the first frame that shows it, fell from 21 ms to 14 ms after the scene graph stopped rebuilding on scroll.',
  'Latency matters more than throughput for a desktop: a frame that arrives late is seen as a stutter, even when the average looks good. We therefore report p99 and the count of missed frames, not means.',
  'Glass surfaces were the largest cost. Each blurred window adds two passes at half resolution; with damage tracking on, only the changed region is redrawn, which keeps the GPU under 4.17 ms per frame.',
];
// One icon set: 1.5 stroke, 16 grid.
const I = {
  side: '<path d="M2.5 3.5h11v9h-11z M6 3.5v9"/>',
  sel: '<path d="M6 3h4 M8 3v10 M6 13h4"/>',
  hl: '<path d="M3 13h4 M5 11l6-6 2 2-6 6H5z M10 6l2 2"/>',
  note: '<path d="M3 3h10v7l-3 3H3z M10 13v-3h3"/>',
  draw: '<path d="M3 13l1-3 7-7 2 2-7 7z"/>',
  sign: '<path d="M2 12c2-4 3-8 4-8s-1 7 1 7 2-3 3-3 1 2 2 2 M2 14h12"/>',
  minus: '<path d="M4 8h8"/>', plus: '<path d="M4 8h8 M8 4v8"/>',
  find: '<circle cx="7" cy="7" r="4"/><path d="M10 10l3.5 3.5"/>',
  up: '<path d="M4 10l4-4 4 4"/>', down: '<path d="M4 6l4 4 4-4"/>',
  more: '<circle cx="4" cy="8" r=".8"/><circle cx="8" cy="8" r=".8"/><circle cx="12" cy="8" r=".8"/>',
  min: '<path d="M4 8h8"/>', max: '<path d="M4.5 4.5h7v7h-7z"/>', close: '<path d="M4.5 4.5l7 7 M11.5 4.5l-7 7"/>',
  pages: '<path d="M4 2.5h6l2 2v9H4z"/>', toc: '<path d="M3 4h10 M5 8h8 M7 12h6"/>',
  doc: '<path d="M4 2.5h5l3 3v8H4z M9 2.5v3h3"/>', fit: '<path d="M3 6V3h3 M10 3h3v3 M13 10v3h-3 M6 13H3v-3"/>',
  x: '<path d="M5 5l6 6 M11 5l-6 6"/>', lock: '<path d="M4 7.5h8v6H4z M5.5 7.5V5.5a2.5 2.5 0 0 1 5 0v2"/>', plusTab: '<path d="M8 4v8 M4 8h8"/>',
};
const icon = (k, cls = '') => `<svg class="${cls}" viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round">${I[k]}</svg>`;
const esc = s => s.replace(/&/g, '&amp;').replace(/</g, '&lt;');
// A rendered PDF page: real text, the current hit marked.
function pageHTML(n) {
  const word = WORST ? /p99/gi : /latency/gi;
  let k = 0;
  const hit = t => t.replace(word, m => `<mark class="${k++ === 1 ? 'cur' : ''}">${m}</mark>`);
  return `<div class="pg-in"><div class="ph">${esc(DATA.heading)}</div>` +
    BODY.map(p => `<p>${hit(esc(p))}</p>`).join('') +
    `<div class="chart"><i style="height:62%"></i><i style="height:48%"></i><i style="height:71%"></i><i style="height:39%"></i><i style="height:55%"></i><i style="height:44%"></i></div>` +
    `<p class="cap">Figure ${n}. p99 frame time per scene, ms.</p>` +
    `<p>The next steps move the blur to a cached half-resolution texture per window and skip it entirely for windows that do not move. Both changes keep the frame budget at the shipped mpv default.</p></div>`;
}
