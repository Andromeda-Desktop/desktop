window.EDITOR_DATA = {
  normal: {
    workspace: "libdesk-ui",
    activeId: "piece_table",
    sidebarTab: "folder",
    cursor: { line: 14, col: 28, encoding: "UTF-8", eol: "LF", indent: "2 spaces", lang: "C++" },
    docs: [
      { id: "piece_table", name: "piece_table.cpp", dir: "libdesk-ui/src/text", status: "Draft · 12s ago", dirty: true, lang: "C++", editedLines: [8, 9, 13, 14] },
      { id: "piece_h", name: "piece_table.h", dir: "libdesk-ui/src/text", status: "Saved", dirty: false, lang: "C++", editedLines: [] },
      { id: "notes", name: "release-notes.md", dir: "docs", status: "Draft · 4m ago", dirty: true, lang: "Markdown", isMarkdown: true, editedLines: [3, 4] },
      { id: "compositor_log", name: "compositor.log", dir: "/var/log/andromeda", status: "142 MB · Read-only", dirty: false, readOnly: true, large: "Chunk 1 of 15 · 0–10 MB", lang: "Log", editedLines: [] }
    ],
    tree: [
      { name: "src/text", kind: "dir", depth: 0, open: true },
      { name: "line_layout.cpp", kind: "file", depth: 1 },
      { name: "piece_table.cpp", kind: "file", depth: 1, active: true },
      { name: "piece_table.h", kind: "file", depth: 1 },
      { name: "text_engine.cpp", kind: "file", depth: 1 },
      { name: "tree_sitter.cpp", kind: "file", depth: 1 },
      { name: "tests", kind: "dir", depth: 0, open: false },
      { name: "meson.build", kind: "file", depth: 0 }
    ],
    outline: [
      { sym: "PieceTable::insertSpan", line: 12, kind: "fn" },
      { sym: "PieceTable::eraseRange", line: 41, kind: "fn" },
      { sym: "PieceTable::snapshot", line: 68, kind: "fn" },
      { sym: "PieceSpan", line: 4, kind: "struct" }
    ],
    code: [
      { n: 1,  t: [['c', '// Piece table buffer with immutable original + append log.']] },
      { n: 2,  t: [['k', '#include '], ['s', '"piece_table.h"']] },
      { n: 3,  t: [['k', '#include '], ['s', '<algorithm>']] },
      { n: 4,  t: [] },
      { n: 5,  t: [['k', 'namespace '], ['t', 'desk'], ['p', '::'], ['t', 'text'], ['p', ' {']] },
      { n: 6,  t: [] },
      { n: 7,  t: [['t', 'EditResult '], ['t', 'PieceTable'], ['p', '::'], ['f', 'insertSpan'], ['p', '('], ['t', 'size_t '], ['p', 'offset, '], ['t', 'std::string_view '], ['p', 'utf8) {']] },
      { n: 8,  t: [['k', '  if '], ['p', '(utf8.empty() || offset > totalBytes_) '], ['k', 'return '], ['t', 'EditResult'], ['p', '::NoOp;']], edited: true },
      { n: 9,  t: [['k', '  const size_t '], ['p', 'addStart = addBuffer_.size();']], edited: true },
      { n: 10, t: [['p', '  addBuffer_.append(utf8);']] },
      { n: 11, t: [] },
      { n: 12, t: [['p', '  '], ['k', 'auto '], ['p', 'split = '], ['f', 'findPieceAt'], ['p', '(offset);']] },
      { n: 13, t: [['p', '  '], ['t', 'PieceSpan '], ['p', 'inserted{Buffer::Add, addStart, utf8.size()};']], edited: true },
      { n: 14, t: [['p', '  '], ['f', 'splicePieces'], ['p', '(split.index, split.innerOffset, inserted);']], current: true, caretAt: 28, edited: true },
      { n: 15, t: [['p', '  totalBytes_ += utf8.size();']] },
      { n: 16, t: [['p', '  '], ['k', 'return '], ['f', 'recordUndoStep'], ['p', '(offset, utf8.size());']] },
      { n: 17, t: [['p', '}']] },
      { n: 18, t: [] },
      { n: 19, t: [['t', 'std::string '], ['t', 'PieceTable'], ['p', '::'], ['f', 'sliceLines'], ['p', '('], ['t', 'size_t '], ['p', 'from, '], ['t', 'size_t '], ['p', 'count) '], ['k', 'const '], ['p', '{']] },
      { n: 20, t: [['p', '  '], ['t', 'std::string '], ['p', 'out;']] },
      { n: 21, t: [['p', '  out.reserve(count * '], ['n', '64'], ['p', ');']] },
      { n: 22, t: [['p', '  '], ['k', 'for '], ['p', '('], ['k', 'const auto& '], ['p', 'span : pieces_) {']] },
      { n: 23, t: [['p', '    '], ['k', 'if '], ['p', '(out.size() >= count * '], ['n', '64'], ['p', ') '], ['k', 'break'], ['p', ';']] },
      { n: 24, t: [['p', '    out.append(readSpan(span));']] },
      { n: 25, t: [['p', '  }']] },
      { n: 26, t: [['p', '  '], ['k', 'return '], ['p', 'out;']] },
      { n: 27, t: [['p', '}']] },
      { n: 28, t: [] },
      { n: 29, t: [['p', '} '], ['c', '// namespace desk::text']] }
    ],
    markdownCode: [
      { n: 1, t: [['k', '# '], ['f', 'Release notes — Andromeda Desktop']] },
      { n: 2, t: [] },
      { n: 3, t: [['p', 'The first-party text editor runs on the shared '], ['s', '`libdesk-ui`'], ['p', ' piece table']], edited: true },
      { n: 4, t: [['p', 'with tree-sitter syntax colours and silent draft recovery.']], edited: true, current: true },
      { n: 5, t: [] },
      { n: 6, t: [['k', '## '], ['f', 'What changed']] },
      { n: 7, t: [] },
      { n: 8, t: [['t', '- '], ['p', 'Autosave writes background drafts every '], ['n', '2'], ['p', ' seconds without blocking close.']] },
      { n: 9, t: [['t', '- '], ['p', 'Files larger than '], ['n', '100 MB'], ['p', ' open read-only in '], ['n', '10 MB'], ['p', ' mapped chunks.']] },
      { n: 10, t: [['t', '- '], ['p', 'Find and replace supports case, whole word, and regular expressions.']] }
    ],
    largeCode: [
      { n: 1, t: [['c', '2026-11-29T23:10:02.114Z [INFO]  compositor: DRM atomic commit 60.0 Hz on eDP-1']] },
      { n: 2, t: [['c', '2026-11-29T23:10:02.131Z [INFO]  glass: dual-kawase 3 passes 0.84 ms (budget 4.17 ms)']] },
      { n: 3, t: [['s', '2026-11-29T23:10:03.409Z [WARN]  xdg_foreign: parent handle closed while sheet open']] },
      { n: 4, t: [['c', '2026-11-29T23:10:03.412Z [INFO]  portal: dismissed transient sheet cleanly']] },
      { n: 5, t: [['c', '2026-11-29T23:10:04.008Z [INFO]  appd: spawned andromeda-editor in 19 ms']] }
    ],
    markdownPreview: {
      title: "Release notes — Andromeda Desktop",
      blocks: [
        { type: "p", text: "The first-party text editor runs on the shared libdesk-ui piece table with tree-sitter syntax colours and silent draft recovery." },
        { type: "h2", text: "What changed" },
        { type: "ul", items: [
          "Autosave writes background drafts every 2 seconds without blocking close.",
          "Files larger than 100 MB open read-only in 10 MB mapped chunks.",
          "Find and replace supports case, whole word, and regular expressions."
        ]}
      ]
    }
  },
  worst: {
    workspace: "andromeda-desktop-monorepo-experimental",
    activeId: "piece_table",
    sidebarTab: "folder",
    cursor: { line: 14892, col: 114, encoding: "UTF-16 LE", eol: "CRLF", indent: "4 spaces", lang: "C++23" },
    docs: [
      { id: "piece_table", name: "andromeda_text_engine_piece_table_shaping_implementation.cpp", dir: "/home/sitish/src/desktop/libdesk-ui/src/text/experimental", status: "Unsaved draft · recovery pending · 14 minutes ago", dirty: true, lang: "C++23", editedLines: [8, 9, 13, 14] },
      { id: "piece_h", name: "wayland_text_input_v3_preedit_commit_bridge_header.h", dir: "libdesk-ui/src/wayland", status: "Saved", dirty: false, lang: "C++23", editedLines: [] },
      { id: "notes", name: "architecture-v2-continuity-handoff-checklist-2026.md", dir: "docs", status: "Draft · 2h ago", dirty: true, lang: "Markdown", isMarkdown: true, editedLines: [3] },
      { id: "compositor_log", name: "andromeda-compositor-frame-timing-trace-2026-11-29.log", dir: "/var/log/andromeda", status: "2.48 GB · Read-only chunked", dirty: false, readOnly: true, large: "Chunk 1 of 254 · 0–10 MB", lang: "Log", editedLines: [] }
    ],
    tree: [
      { name: "libdesk-ui/src/text/experimental", kind: "dir", depth: 0, open: true },
      { name: "andromeda_text_engine_piece_table_shaping_implementation.cpp", kind: "file", depth: 1, active: true },
      { name: "wayland_text_input_v3_preedit_commit_bridge_header.h", kind: "file", depth: 1 },
      { name: "harfbuzz_bidi_grapheme_cluster_cursor_mapper.cpp", kind: "file", depth: 1 },
      { name: "meson.build", kind: "file", depth: 0 }
    ],
    outline: [
      { sym: "AndromedaTextEngine::PieceTableBuffer::insertUtf8SpanWithUndo", line: 12, kind: "fn" },
      { sym: "AndromedaTextEngine::PieceTableBuffer::eraseByteRange", line: 41, kind: "fn" }
    ],
    code: [
      { n: 14880, t: [['c', '// Long wrapped diagnostic comment describing piece-table splice invariants across UTF-8 boundaries.']] },
      { n: 14881, t: [['k', '#include '], ['s', '"wayland_text_input_v3_preedit_commit_bridge_header.h"']] },
      { n: 14882, t: [] },
      { n: 14883, t: [['t', 'EditResult '], ['t', 'PieceTable'], ['p', '::'], ['f', 'insertUtf8SpanWithUndo'], ['p', '('], ['t', 'size_t '], ['p', 'byteOffset, '], ['t', 'std::string_view '], ['p', 'payload) {']] },
      { n: 14884, t: [['k', '  if '], ['p', '(payload.empty() || byteOffset > totalByteCount_) '], ['k', 'return '], ['t', 'EditResult'], ['p', '::NoOp;']], edited: true },
      { n: 14885, t: [['p', '  '], ['f', 'splicePieces'], ['p', '(split.index, split.innerOffset, insertedSpan);']], current: true, caretAt: 26, edited: true },
      { n: 14886, t: [['p', '  '], ['k', 'return '], ['f', 'recordUndoStep'], ['p', '(byteOffset, payload.size());']] },
      { n: 14887, t: [['p', '}']] }
    ],
    markdownCode: [
      { n: 1, t: [['k', '# '], ['f', 'Architecture v2 — Continuity & Handoff Checklist']] },
      { n: 2, t: [] },
      { n: 3, t: [['p', 'Long unbroken path check: /home/sitish/.local/share/andromeda/text-editor/drafts/recovery-session-2026-11-29T23-15-00.bak']], edited: true, current: true }
    ],
    largeCode: [
      { n: 1, t: [['c', '2026-11-29T23:10:02.114Z [INFO]  compositor: chunk 1 of 254 mapped (0..10485760 bytes)']] }
    ],
    markdownPreview: {
      title: "Architecture v2 — Continuity & Handoff Checklist",
      blocks: [
        { type: "p", text: "Long unbroken path check: /home/sitish/.local/share/andromeda/text-editor/drafts/recovery-session-2026-11-29T23-15-00.bak" }
      ]
    }
  }
};
