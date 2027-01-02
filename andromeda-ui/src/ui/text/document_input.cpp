#include "ui/text/document_input.h"

#include "core/input/key_symbols.h"
#include "core/input/key_modifiers.h"
#include "render/scene/input_area.h"

#include <stdexcept>
#include <utility>
#include <cmath>
#include <glib.h>
#include "core/text_clipboard.h"

namespace desk::text {
  namespace {
    constexpr std::size_t kPageBytes = 8192;
    constexpr std::size_t kPageLines = 120;
    constexpr std::size_t kStepLines = 16;
    // Shaped ahead in one frame: a step is ready after three, which is as often as a fast scroll takes one.
    constexpr std::size_t kAheadLines = 6;
    constexpr std::size_t kAheadBytes = 2048;
    // Text kept laid out past the viewport while it scrolls: more than one frame of the fastest swipe.
    constexpr float kMinRoom = 200.0F; // px
  }

  std::optional<std::pair<std::size_t, std::size_t>> matchBracket(std::string_view page, std::size_t caret) {
    if (caret > page.size()) return std::nullopt;
    const auto partner = [&](std::size_t at) -> std::optional<std::size_t> {
      const char c = page[at];
      constexpr std::string_view openers = "([{";
      constexpr std::string_view closers = ")]}";
      const auto open = openers.find(c);
      const auto close = closers.find(c);
      if (open != std::string_view::npos) {
        int depth = 0;
        for (auto i = at; i < page.size(); ++i) {
          if (page[i] == c) ++depth;
          else if (page[i] == closers[open] && --depth == 0) return i;
        }
      } else if (close != std::string_view::npos) {
        int depth = 0;
        for (auto i = at + 1; i-- > 0;) {
          if (page[i] == c) ++depth;
          else if (page[i] == openers[close] && --depth == 0) return i;
        }
      }
      return std::nullopt;
    };
    for (const auto at : {caret - 1, caret}) {
      if (at >= page.size()) continue;
      if (const auto other = partner(at)) return std::pair{at, *other};
    }
    return std::nullopt;
  }

  DocumentInput::DocumentInput(std::shared_ptr<Document> document, Selection view, bool readOnly)
      : m_document(std::move(document)), m_readOnly(readOnly) {
    if (!m_document) throw std::invalid_argument("Missing document");
    setLines(Lines::Wrap);
    setFrameVisible(false);
    setClearButtonEnabled(false);
    setOnChange([this](const std::string& text) { changed(text); });
    setOnKeyEvent([this](auto sym, auto mods) { return key(sym, mods); });
    reveal(view);
  }

  void DocumentInput::loadPage(std::size_t start, std::size_t end, Selection view) {
    const auto rows = visibleRows();
    const auto top = rows ? m_start + rows->first : 0;
    m_start = start;
    m_page = m_document->text().read(start, end - start);
    m_shapedFrom = m_start;
    m_shapedTo = end;
    m_ahead.reset();
    m_loaded = m_document->revision();
    m_before = view;
    m_anchor.reset();
    m_away.reset();
    setValue(m_page);
    const auto anchor = std::clamp(view.anchor, start, end);
    const auto caret = std::clamp(view.caret, start, end);
    if (caret != view.caret) m_away = view;
    else if (anchor != view.anchor) m_anchor = view.anchor;
    selectRange(caretStopAt(anchor - start), caretStopAt(caret - start));
    if (rows && top >= start && top <= end) keepRow(top - start, rows->y);
  }

  bool DocumentInput::current() const { return m_loaded == m_document->revision(); }

  void DocumentInput::follow() {
    m_follows = m_document->observe([this] {
      if (!m_writing) followChange();
    });
  }

  void DocumentInput::followChange() {
    const auto& text = m_document->text();
    // The page, its rows and the selection still speak of the old text.
    std::optional<std::pair<std::size_t, float>> row;
    if (const auto shown = visibleRows()) row.emplace(m_start + shown->first, shown->y);
    else if (const auto kept = keptRow()) row.emplace(m_start + kept->first, kept->second);
    std::optional<TextInputEdit> preedit;
    if (composing()) preedit = composition();
    const auto view = m_document->rebase(selection());
    const auto bounds = m_document->rebase({m_start, pageEnd()});
    const auto top = row ? m_document->rebase({row->first, row->first}).caret : bounds.anchor;
    m_matches.clear();

    const auto lineStart = [&](std::size_t at) {
      const auto start = text.lineStart(text.lineAt(at));
      return at - start > kPageBytes / 2 ? at : start;
    };
    auto start = m_start ? lineStart(bounds.anchor) : 0;
    auto end = std::max(start, bounds.caret);
    // What was put into the page may be far more than a page.
    if (end - start > 2 * kPageBytes || text.lineAt(end) - text.lineAt(start) > 2 * kPageLines) {
      start = lineStart(top);
      end = std::min(text.lineStart(text.lineAt(top) + kPageLines), start + kPageBytes);
      while (!text.boundary(end)) --end;
    }
    loadPage(start, end, view);
    if (row) {
      stopScroll();
      keepRow(std::clamp(top, start, end) - start, row->second);
    }
    if (preedit) {
      if (m_away) reveal(view);
      Input::textInputApplyEdit(*preedit);
    }
  }

  void DocumentInput::setDropCaret(std::optional<std::size_t> byte) {
    if (byte && (*byte < m_start || *byte > pageEnd())) byte.reset();
    showDropCaret(byte ? std::optional(*byte - m_start) : std::nullopt);
  }

  void DocumentInput::reveal(Selection view,std::optional<Viewport> restore) {
    const auto& text = m_document->text();
    if (!text.boundary(view.caret)) view.caret = text.size();
    if (!text.boundary(view.anchor)) view.anchor = view.caret;
    const auto line = text.lineAt(view.caret);
    auto start = text.lineStart(line > kPageLines / 3 ? line - kPageLines / 3 : 0);
    if (view.caret - start > kPageBytes / 2) {
      start = view.caret - kPageBytes / 2;
      while (!text.boundary(start)) ++start;
    }
    if (restore && (!text.boundary(restore->first) || restore->first>view.caret ||
        view.caret-restore->first>kPageBytes || !std::isfinite(restore->scroll) || restore->scroll<0)) restore.reset();
    if (restore) start=restore->first;
    auto end = std::min(text.lineStart(line + kPageLines), start + kPageBytes);
    while (!text.boundary(end)) --end;
    loadPage(start, end, view);
    if (restore) restoreVerticalScroll(restore->scroll);
    else revealCursorAfterLayout();
  }

  void DocumentInput::loadAround(std::size_t first, std::size_t last, bool down) {
    const auto& text = m_document->text();
    const auto firstLine = text.lineAt(first), lastLine = text.lineAt(last);
    const auto bytes = std::max(kPageBytes, 4 * (last - first));
    const auto lines = std::max(kPageLines, 4 * (lastLine - firstLine + 1));
    const auto linesAbove = down ? lines / 4 : lines / 2, bytesAbove = down ? bytes / 4 : bytes / 2;
    const auto linesBelow = down ? lines / 2 : lines / 4, bytesBelow = down ? bytes / 2 : bytes / 4;
    // Past the page so far only a few lines more, unless the viewport needs them: a page of new lines is more than one
    // frame of work.
    const auto spare = (lastLine - firstLine) / 2 + kStepLines;
    const auto less = [](std::size_t line, std::size_t by) { return line > by ? line - by : 0; };
    const auto startLine = std::max(
        less(firstLine, linesAbove), std::min(less(text.lineAt(m_start), kStepLines), less(firstLine, spare))
    );
    const auto endLine =
        std::min(lastLine + linesBelow, std::max(text.lineAt(pageEnd()) + kStepLines, lastLine + spare));

    auto start = text.lineStart(startLine);
    if (first - start > bytesAbove) {
      start = first - bytesAbove;
      // At a line's start, or inside a line longer than a page at the start of one of its rows: the rows stay as they are.
      const auto next = text.lineStart(text.lineAt(start) + 1);
      if (next <= first) start = next;
      else if (start > m_start && start < pageEnd() && visibleRows()) start = m_start + lineStartForByte(start - m_start);
      while (!text.boundary(start)) ++start;
    }
    auto end = std::min(text.lineStart(endLine), last + bytesBelow);
    while (!text.boundary(end)) --end;
    if (start == m_start && end == pageEnd()) return;
    setLaysOutAlone(true);
    loadPage(start, end, selection());
    setLaysOutAlone(false);
  }

  bool DocumentInput::wholeDocument() const { return !m_start && pageEnd() == m_document->text().size(); }

  bool DocumentInput::missingText() const {
    return (textAbove() <= 0 && m_start) || (textBelow() < 0 && pageEnd() < m_document->text().size());
  }

  void DocumentInput::scrolled() {
    // A drag selects by offsets into this page.
    if (composing() || inputArea()->pressed() || m_loaded != m_document->revision()) return;
    const auto rows = visibleRows();
    if (!rows) return;
    const auto room = std::max(textViewportHeight() / 2, kMinRoom);
    const bool down = textBelow() < room && pageEnd() < m_document->text().size();
    const bool up = textAbove() < room && m_start;
    const auto top = m_start + rows->first;
    const auto before = std::exchange(m_top, top);
    if (down || up) loadAround(top, m_start + rows->last, down);
    else if (top != before) prepareAhead(top > before);
  }

  void DocumentInput::prepareAhead(bool down) {
    const auto reach = std::max(textViewportHeight() / 2, kMinRoom) + static_cast<float>(kStepLines) * currentLineHeight();
    if ((down ? textBelow() : textAbove()) > reach) return;
    const auto& text = m_document->text();
    const auto less = [](std::size_t line, std::size_t by) { return line > by ? line - by : 0; };
    auto first = m_shapedTo, last = m_shapedFrom;
    if (down) last = text.lineStart(std::min(text.lineAt(first) + kAheadLines, text.lineAt(pageEnd()) + kStepLines));
    else first = text.lineStart(std::max(less(text.lineAt(last), kAheadLines), less(text.lineAt(m_start), kStepLines)));
    if (first >= last || last - first > kAheadBytes) return;
    (down ? m_shapedTo : m_shapedFrom) = down ? last : first;
    m_ahead = {first, last};
    markLocalLayoutDirty();
  }

  void DocumentInput::doLayout(Renderer& renderer) {
    Input::doLayout(renderer);
    if (const auto ahead = std::exchange(m_ahead, std::nullopt); ahead && current()) {
      prepareText(renderer, m_document->text().read(ahead->first, ahead->second - ahead->first));
    }
  }

  // By lines: the rows of the document outside the page are not known.
  Input::ScrollExtent DocumentInput::scrollExtent() const {
    const auto rows = visibleRows();
    if (wholeDocument() || !rows) return Input::scrollExtent();
    const auto& text = m_document->text();
    const auto top = m_start + rows->first;
    const auto line = text.lineAt(top);
    const auto start = text.lineStart(line), next = std::max(text.lineStart(line + 1), start + 1);
    const auto within = static_cast<float>(top - start) / static_cast<float>(next - start);
    const auto content = static_cast<float>(text.lineAt(text.size()) + 1) * currentLineHeight();
    const auto offset = (static_cast<float>(line) + within) * currentLineHeight();
    return {textViewportHeight(), content, std::min(offset, std::max(0.0F, content - textViewportHeight()))};
  }

  void DocumentInput::scrollTo(float offset) {
    if (wholeDocument() || composing()) {
      Input::scrollTo(offset);
      return;
    }
    const auto& text = m_document->text();
    const auto lines = std::max(0.0F, offset / currentLineHeight());
    const auto line = std::min(static_cast<std::size_t>(lines), text.lineAt(text.size()));
    const auto top = text.lineStart(line);
    const auto y = stopScroll() - (lines - static_cast<float>(line)) * currentLineHeight();
    loadAround(top, top, true);
    keepRow(top - m_start, y);
  }

  DocumentInput::Decoration DocumentInput::decorate(std::string_view text) {
    return {markup(text), m_spans ? m_spans(text, m_start) : nullptr};
  }

  std::vector<DocumentInput::Underlay> DocumentInput::rects(std::size_t first, std::size_t last) const {
    first = std::max(first, m_start);
    last = std::min(last, pageEnd());
    return first < last && value() == m_page ? rangeRects(first - m_start, last - m_start) : std::vector<Underlay>{};
  }

  bool DocumentInput::apply(const Replacement& edit, Document::Merge merge) {
    if (m_readOnly || composing() || m_loaded != m_document->revision()) return false;
    const auto& text = m_document->text();
    const auto first = edit.range.start(), last = edit.range.end();
    if (first < m_start || last > pageEnd() || !text.boundary(first) || !text.boundary(last)) return false;
    auto view = selection();
    m_matches.clear();
    if (!fits(last - first, edit.text.size())) return false;
    const auto end = pageEnd() - (last - first) + edit.text.size();
    if (!write([&] { return m_document->replace(edit.range, edit.text, view, merge); })) return false;
    // The same page again: a caret elsewhere stays away and the view does not move to it.
    loadPage(m_start, end, edit.after);
    if (m_changed) m_changed();
    return true;
  }

  bool DocumentInput::fits(std::size_t removed, std::size_t added) {
    if (added <= removed || m_document->text().size() - removed + added <= m_limit) return true;
    if (m_refused) m_refused();
    return false;
  }

  std::string DocumentInput::markup(std::string_view text) const {
    if (text!=m_page || m_matches.size()<2) return m_markup ? m_markup(text) : std::string{};
    std::size_t offset=0;
    std::string result;
    const auto append=[&](std::size_t end){
      if (end<=offset) return;
      std::unique_ptr<gchar, decltype(&g_free)> escaped(
        g_markup_escape_text(text.data()+offset,static_cast<gssize>(end-offset)),g_free);
      result+=escaped.get();
      offset=end;
    };
    for (const auto& match : m_matches) {
      if (match.start()<m_start || match.end()>m_start+text.size() || match.start()==match.end()) continue;
      append(match.start()-m_start);
      result+="<u>";
      append(match.end()-m_start);
      result+="</u>";
    }
    append(text.size());
    return result;
  }

  bool DocumentInput::selectNext() {
    if (composing() || m_readOnly || m_loaded!=m_document->revision()) return false;
    returnToSelection();
    const auto& text=m_document->text();
    auto view=selection();
    if (m_matches.empty() || m_matches.back()!=view) m_matches.clear();
    if (view.start()==view.end()) {
      auto pos=caret();
      const auto word=[&](std::size_t i){
        const auto code=g_utf8_get_char(m_page.data()+i);
        return code=='_' || g_unichar_isalnum(code);
      };
      while (pos>0) {
        const auto prev=static_cast<std::size_t>(g_utf8_prev_char(m_page.data()+pos)-m_page.data());
        if (!word(prev)) break;
        pos=prev;
      }
      const auto start=pos;
      while (pos<m_page.size() && word(pos)) pos=static_cast<std::size_t>(g_utf8_next_char(m_page.data()+pos)-m_page.data());
      if (start==pos) return false;
      m_matches.clear();
      reveal({m_start+start,m_start+pos});
      return true;
    }
    if (m_matches.empty()) m_matches.push_back(view);
    const auto key=text.read(view.start(),view.end()-view.start());
    for (auto start=view.end(); start<text.size(); start+=kPageBytes) {
      const auto fragment=text.read(start,kPageBytes+key.size()-1);
      const auto i=fragment.find(key);
      if (i==std::string::npos) continue;
      m_matches.push_back({start+i,start+i+key.size()});
      reveal(m_matches.back());
      refreshDecorations();
      return true;
    }
    return false;
  }

  void DocumentInput::returnToSelection() {
    if (m_away) reveal(*m_away);
  }

  Selection DocumentInput::selection() const {
    if (composing()) return m_before;
    if (m_away) return *m_away;
    const auto anchor=m_start+selectionAnchor();
    const auto outside=m_anchor && std::clamp(*m_anchor,m_start,m_start+m_page.size())==anchor;
    return {outside ? *m_anchor : anchor,m_start+caret()};
  }

  std::optional<std::pair<std::size_t, std::size_t>> DocumentInput::matchingBrackets() const {
    if (composing() || m_away || value() != m_page) return std::nullopt;
    const auto match = matchBracket(m_page, caret());
    if (!match) return std::nullopt;
    return std::pair{m_start + match->first, m_start + match->second};
  }

  std::string DocumentInput::selectedText() const {
    const auto range=selection();
    return m_document->text().read(range.start(),range.end()-range.start());
  }

  bool DocumentInput::extendPastPage(bool forward) {
    if (composing() || m_document->revision()!=m_loaded) return false;
    const auto& text=m_document->text();
    const auto view=selection();
    auto pos=view.caret;
    if (forward) {
      if (pos==text.size()) return false;
      do ++pos; while (!text.boundary(pos));
    } else {
      if (!pos) return false;
      do --pos; while (!text.boundary(pos));
    }
    reveal({view.anchor,pos});
    return true;
  }

  void DocumentInput::textInputApplyEdit(const TextInputEdit& edit) {
    if (m_readOnly) return;
    if (!composing()) returnToSelection();
    if (!composing()) m_before = selection();
    const bool typed = edit.commitText.size() == 1 && edit.commitText[0] >= 0x21 && edit.commitText[0] <= 0x7e;
    if (m_filter && edit.hasCommitText && !edit.hasDelete && !edit.hasPreedit && !edit.submit &&
        (m_spans ? !edit.commitText.empty() : typed) && filtered({EditKey::Kind::Text, edit.commitText})) return;
    Input::textInputApplyEdit(edit);
  }

  bool DocumentInput::filtered(const EditKey& key) {
    if (!m_filter || m_readOnly || composing() || m_away || m_loaded != m_document->revision()) return false;
    const auto view = selection();
    const auto pageEnd = m_start + m_page.size();
    if (view.start() < m_start || view.end() > pageEnd) return false;
    const auto& text = m_document->text();
    const auto edit = m_filter(key, text, view);
    if (!edit) return false;
    const auto first = edit->range.start(), last = edit->range.end();
    if (first < m_start || last > pageEnd || !text.boundary(first) || !text.boundary(last)) return false;
    // Refused here too: the answer's caret belongs to text that would not be there.
    if (!fits(last - first, edit->text.size())) return true;
    m_before = view;
    m_matches.clear();
    selectRange(first - m_start, last - m_start);
    const auto revision = m_document->revision();
    const auto notify = std::exchange(m_changed, nullptr);
    Input::textInputApplyEdit({.commitText = edit->text, .hasCommitText = true});
    m_changed = notify;
    const auto after = edit->after;
    if (std::max(after.anchor, after.caret) <= m_start + m_page.size() && std::min(after.anchor, after.caret) >= m_start) {
      selectRange(after.anchor - m_start, after.caret - m_start);
      revealCursorAfterLayout();
      m_before = selection();
    } else reveal(after);
    if (m_document->revision() != revision && m_changed) m_changed();
    return true;
  }

  void DocumentInput::changed(std::string_view next) {
    if (m_readOnly || m_loaded != m_document->revision()) {
      reveal(m_before);
      return;
    }
    const auto& text = m_document->text();
    if (m_anchor && (m_before.start()<m_start || m_before.end()>m_start+m_page.size())) {
      // Input edits just its shaped page; extend the same operation to the off-page anchor.
      const auto left=std::max(m_start,m_before.start())-m_start;
      const auto right=std::min(m_start+m_page.size(),m_before.end())-m_start;
      const auto tail=m_page.size()-right;
      m_matches.clear();
      const bool edited=next.size()>=left+tail && next.starts_with(std::string_view(m_page).substr(0,left)) &&
          next.ends_with(std::string_view(m_page).substr(right)) &&
          fits(m_before.end()-m_before.start(),next.size()-left-tail) &&
          write([&] { return m_document->replace(m_before,next.substr(left,next.size()-left-tail),m_before); });
      reveal(m_before);
      if (edited && m_changed) m_changed();
      return;
    }
    m_anchor.reset();
    if (m_matches.size()>1 && m_matches.back()==m_before && m_before.start()>=m_start &&
        m_before.end()<=m_start+m_page.size()) {
      if (next==m_page) {
        // The same text over every match: no edit, but each match ends as a caret, as after a real one.
        for (auto& match : m_matches) match={match.end(),match.end()};
        m_before=m_matches.back();
        reveal(m_before);
        return;
      }
      const auto a=m_before.start()-m_start;
      const auto b=m_before.end()-m_start;
      const auto tail=m_page.size()-b;
      if (next.size()>=a+tail && next.starts_with(std::string_view(m_page).substr(0,a)) &&
          next.ends_with(std::string_view(m_page).substr(b)) &&
          fits(m_matches.size()*(b-a),m_matches.size()*(next.size()-a-tail)) &&
          write([&] { return m_document->replaceMany(m_matches,next.substr(a,next.size()-a-tail),m_before); })) {
        reveal(m_before);
        if (m_changed) m_changed();
        return;
      }
    }
    m_matches.clear();
    std::size_t prefix = 0, suffix = 0;
    const auto n = std::min(m_page.size(), next.size());
    while (prefix < n && m_page[prefix] == next[prefix]) ++prefix;
    while (prefix && !text.boundary(m_start + prefix)) --prefix;
    while (suffix < n - prefix && m_page[m_page.size()-suffix-1] == next[next.size()-suffix-1]) ++suffix;
    while (suffix && !text.boundary(m_start + m_page.size() - suffix)) --suffix;
    const Selection range{m_start + prefix, m_start + m_page.size() - suffix};
    const auto inserted = next.substr(prefix, next.size() - prefix - suffix);
    const auto merge = range.start() == range.end() && g_utf8_strlen(inserted.data(), static_cast<gssize>(inserted.size())) == 1
        ? Document::Merge::Typing
        : inserted.empty() && text.characterAt(range.end()) - text.characterAt(range.start()) == 1
        ? Document::Merge::Deleting : Document::Merge::None;
    if (const auto other = m_rewrite ? m_rewrite(text, range, inserted) : std::nullopt) {
      const bool made = fits(other->range.end() - other->range.start(), other->text.size()) &&
          write([&] { return m_document->replace(other->range, other->text, m_before, merge); });
      reveal(made ? other->after : m_before);
      m_before = selection();
      if (made && m_changed) m_changed();
      return;
    }
    if (!fits(range.end() - range.start(), inserted.size()) ||
        !write([&] { return m_document->replace(range, inserted, m_before, merge); })) {
      if (m_page != next) reveal(m_before);
      return;
    }
    m_loaded = m_document->revision();
    m_page = next;
    m_before = selection();
    if (m_page.size() > kPageBytes * 2 && !composing()) reveal(m_before);
    if (m_changed) m_changed();
  }

  bool DocumentInput::history(bool redo) {
    if (m_readOnly) return false;
    m_matches.clear();
    textInputResetPreedit();
    auto current = selection();
    if (!write([&] { return redo ? m_document->redo(current) : m_document->undo(current); })) return false;
    reveal(current);
    if (m_changed) m_changed();
    return true;
  }

  bool DocumentInput::key(std::uint32_t sym, std::uint32_t mods) {
    if (!KeySymbol::isModifier(sym)) returnToSelection();
    m_before = selection();
    if (m_command && m_command(sym, mods)) return true;
    const bool ctrl = (mods & KeyMod::Ctrl) != 0;
    const bool shift = (mods & KeyMod::Shift) != 0;
    if (ctrl && (sym=='a' || sym=='A') && m_page.size()!=m_document->text().size()) {
      m_matches.clear();
      reveal({0,m_document->text().size()});
      return true;
    }
    if (m_anchor && !shift && (KeySymbol::isLeft(sym) || KeySymbol::isRight(sym))) {
      const auto target=KeySymbol::isLeft(sym) ? m_before.start() : m_before.end();
      reveal({target,target});
      return true;
    }
    if (m_anchor && !shift && (KeySymbol::isUp(sym) || KeySymbol::isDown(sym) || KeySymbol::isHome(sym) ||
        KeySymbol::isEnd(sym) || KeySymbol::isPageUp(sym) || KeySymbol::isPageDown(sym))) m_anchor.reset();
    if (ctrl && (sym == 'z' || sym == 'Z' || sym == 'y' || sym == 'Y')) {
      history(shift || sym == 'y' || sym == 'Y');
      return true;
    }
    const auto& text = m_document->text();
    if (ctrl && (KeySymbol::isHome(sym) || KeySymbol::isEnd(sym))) {
      const auto target = KeySymbol::isHome(sym) ? 0 : text.size();
      reveal({shift ? m_before.anchor : target, target});
      return true;
    }
    if (!composing() && shift && ((caret()==0 && KeySymbol::isLeft(sym)) ||
        (caret()==m_page.size() && KeySymbol::isRight(sym)))) return extendPastPage(KeySymbol::isRight(sym));
    if (!composing() && (!hasSelection() || shift) &&
        ((caret() == 0 && m_start && (KeySymbol::isUp(sym) || KeySymbol::isLeft(sym) || KeySymbol::isBackspace(sym)))
         || (caret() == m_page.size() && m_before.caret < text.size() &&
             (KeySymbol::isDown(sym) || KeySymbol::isRight(sym) || KeySymbol::isDelete(sym))))) {
      reveal(m_before);
    }
    if (m_filter && !m_readOnly && !composing() && (mods & (KeyMod::Ctrl | KeyMod::Alt | KeyMod::Super)) == 0) {
      if (KeySymbol::isEnter(sym)) return filtered({EditKey::Kind::Enter, {}});
      if (KeySymbol::isBackspace(sym)) return filtered({EditKey::Kind::Backspace, {}});
      if (m_spans && KeySymbol::isDelete(sym) && !shift) return filtered({EditKey::Kind::Delete, {}});
      if (sym >= (m_spans ? 0x20U : 0x21U) && sym <= 0x7e)
        return filtered({EditKey::Kind::Text, std::string(1, static_cast<char>(sym))});
    }
    if (!m_readOnly) return false;
    return !(KeySymbol::isLeft(sym) || KeySymbol::isRight(sym) || KeySymbol::isUp(sym) || KeySymbol::isDown(sym)
             || KeySymbol::isHome(sym) || KeySymbol::isEnd(sym) || KeySymbol::isPageUp(sym)
             || KeySymbol::isPageDown(sym) || (ctrl && (sym == 'c' || sym == 'a')));
  }
}
