#include "ui/text/document.h"

#include <glib.h>
#include <stdexcept>
#include <utility>
#include <vector>

namespace desk::text {
  using Root = std::shared_ptr<const Piece>;

  struct Piece {
    Root left, right;
    std::shared_ptr<const std::string> source;
    std::size_t start, bytes, breaks, characters;
    int height;
    [[nodiscard]] std::string_view span() const { return std::string_view(*source).substr(start, bytes); }
  };

  namespace {
    constexpr std::size_t kBlock = 8192;
    constexpr std::size_t kHistory = 256;

    bool valid(std::string_view text) {
      return text.empty() || g_utf8_validate(text.data(), static_cast<gssize>(text.size()), nullptr);
    }

    bool lead(char c) { return (static_cast<unsigned char>(c) & 0xc0U) != 0x80U; }

    std::size_t count(std::string_view text, bool lines) {
      if (lines) return static_cast<std::size_t>(std::count(text.begin(), text.end(), '\n'));
      return static_cast<std::size_t>(std::count_if(text.begin(), text.end(), lead));
    }

    Root leaf(const std::shared_ptr<const std::string>& data, std::size_t offset, std::size_t bytes) {
      if (!bytes) return {};
      const auto text = std::string_view(*data).substr(offset, bytes);
      return std::make_shared<Piece>(Piece{{}, {}, data, offset, bytes, count(text, true), count(text, false), 1});
    }

    int height(const Root& node) { return node ? node->height : 0; }

    Root pair(const Root& a, const Root& b) {
      if (!a) return b;
      if (!b) return a;
      return std::make_shared<Piece>(Piece{a, b, {}, 0, a->bytes + b->bytes, a->breaks + b->breaks,
                                          a->characters + b->characters, 1 + std::max(height(a), height(b))});
    }

    Root balance(const Root& a, const Root& b) {
      if (height(a) > height(b) + 1) {
        const auto& r = a->right;
        if (height(a->left) >= height(r)) return pair(a->left, pair(r, b));
        return pair(pair(a->left, r->left), pair(r->right, b));
      }
      if (height(b) > height(a) + 1) {
        const auto& l = b->left;
        if (height(b->right) >= height(l)) return pair(pair(a, l), b->right);
        return pair(pair(a, l->left), pair(l->right, b->right));
      }
      return pair(a, b);
    }

    Root join(const Root& a, const Root& b) {
      if (height(a) > height(b) + 1) return balance(a->left, join(a->right, b));
      if (height(b) > height(a) + 1) return balance(join(a, b->left), b->right);
      if (a && b && a->source && b->source && a->bytes + b->bytes <= 512) {
        auto merged = std::make_shared<const std::string>(std::string(a->span()).append(b->span()));
        return leaf(merged, 0, merged->size());
      }
      return pair(a, b);
    }

    Root build(std::string text) {
      if (text.empty()) return {};
      auto data = std::make_shared<const std::string>(std::move(text));
      std::vector<Root> levels;
      for (std::size_t at = 0; at < data->size();) {
        auto end = std::min(at + kBlock, data->size());
        while (end < data->size() && !lead((*data)[end])) --end;
        auto block = leaf(data, at, end - at);
        while (!levels.empty() && height(levels.back()) == height(block)) {
          block = pair(levels.back(), block);
          levels.pop_back();
        }
        levels.push_back(std::move(block));
        at = end;
      }
      Root root;
      for (auto it = levels.rbegin(); it != levels.rend(); ++it) root = join(*it, root);
      return root;
    }

    std::pair<Root, Root> split(const Root& p, std::size_t at) {
      if (!at) return {{}, p};
      if (at == p->bytes) return {p, {}};
      if (p->source) return {leaf(p->source, p->start, at), leaf(p->source, p->start + at, p->bytes - at)};
      if (at <= p->left->bytes) {
        auto [l, r] = split(p->left, at);
        return {l, join(r, p->right)};
      }
      auto [l, r] = split(p->right, at - p->left->bytes);
      return {join(p->left, l), r};
    }

    void append(const Root& p, std::size_t offset, std::size_t bytes, std::string& dest) {
      if (!bytes) return;
      if (p->source) {
        dest.append(p->span().substr(offset, bytes));
        return;
      }
      const auto mid = p->left->bytes;
      if (offset < mid) {
        const auto n = std::min(mid - offset, bytes);
        append(p->left, offset, n, dest);
        append(p->right, 0, bytes - n, dest);
      } else {
        append(p->right, offset - mid, bytes, dest);
      }
    }

    std::size_t units(const Root& p, bool lines) { return lines ? p->breaks : p->characters; }

    std::size_t prefix(const Root& p, std::size_t byte, bool lines) {
      if (!p || !byte) return 0;
      if (byte >= p->bytes) return units(p, lines);
      if (p->source) return count(p->span().substr(0, byte), lines);
      if (byte <= p->left->bytes) return prefix(p->left, byte, lines);
      return units(p->left, lines) + prefix(p->right, byte - p->left->bytes, lines);
    }

    std::size_t locate(const Root& p, std::size_t n, bool lines) {
      if (!p || n == 0) return 0;
      if (n > units(p, lines)) return p->bytes;
      if (!p->source) {
        const auto left = units(p->left, lines);
        if (n <= left) return locate(p->left, n, lines);
        return p->left->bytes + locate(p->right, n - left, lines);
      }
      const auto bytes = p->span();
      for (std::size_t pos = 0; pos < bytes.size(); ++pos) {
        if (lines ? bytes[pos] == '\n' : pos + 1 == bytes.size() || lead(bytes[pos + 1])) {
          if (--n == 0) return pos + 1;
        }
      }
      return bytes.size();
    }
  }

  Snapshot::Snapshot(std::string utf8) {
    if (!valid(utf8)) throw std::invalid_argument("Expected UTF-8 text");
    m_root = build(std::move(utf8));
  }

  std::size_t Snapshot::size() const { return m_root ? m_root->bytes : 0; }
  std::size_t Snapshot::lines() const { return 1 + (m_root ? m_root->breaks : 0); }
  std::size_t Snapshot::lineAt(std::size_t byte) const { return prefix(m_root, byte, true); }
  std::size_t Snapshot::lineStart(std::size_t line) const { return locate(m_root, line, true); }
  std::size_t Snapshot::characterAt(std::size_t byte) const { return prefix(m_root, byte, false); }
  std::size_t Snapshot::byteAt(std::size_t character) const { return locate(m_root, character, false); }

  bool Snapshot::boundary(std::size_t byte) const {
    if (byte >= size()) return byte == size();
    const Piece* p = m_root.get();
    while (!p->source) {
      if (byte < p->left->bytes) p = p->left.get();
      else {
        byte -= p->left->bytes;
        p = p->right.get();
      }
    }
    return lead(p->span()[byte]);
  }

  std::string Snapshot::read(std::size_t start, std::size_t count) const {
    std::string result;
    if (start >= size()) return result;
    count = std::min(count, size() - start);
    result.reserve(count);
    append(m_root, start, count, result);
    return result;
  }

  bool Document::replace(Selection range, std::string_view utf8, Selection& view, Merge merge) {
    if (!m_text.boundary(range.start()) || !m_text.boundary(range.end()) || !valid(utf8)) return false;
    const auto n = range.end() - range.start();
    if (n == utf8.size() && m_text.read(range.start(), n) == utf8) return false;
    const bool inserts = !n && !utf8.empty(), deletes = n && utf8.empty();
    if (merge == Merge::Typing && !inserts) merge = Merge::None;
    if (merge == Merge::Deleting && !deletes) merge = Merge::None;
    auto [before, tail] = split(m_text.m_root, range.start());
    auto after = split(tail, n).second;
    auto next = join(join(before, build(std::string(utf8))), after);
    const auto now = std::chrono::steady_clock::now();
    const bool backward = merge == Merge::Deleting && range.end() == m_tail;
    const bool continues = merge != Merge::None && merge == m_merge && !m_undo.empty() && m_redo.empty() &&
        now - m_stamp <= std::chrono::seconds(1) &&
        (merge == Merge::Typing ? range.start() == m_tail : backward || range.start() == m_tail);
    m_last={{range,{range.start(),range.start()+utf8.size()}}};
    const bool joins = merge == Merge::Join && m_joinable && !m_undo.empty() && m_redo.empty() &&
        m_undo.back().changes.size() == 1;
    m_joinable = true;
    if (joins) {
      // One range that covers both edits, old text to new.
      auto& change = m_undo.back().changes.front();
      const auto start = std::min(change.after.start(), range.start());
      const auto end = std::max(change.after.end(), range.end());
      change.before = {start, change.before.end() + (end - change.after.end())};
      change.after = {start, end - n + utf8.size()};
      const Snapshot& old = m_undo.back().text;
      Snapshot now_text;
      now_text.m_root = next;
      const auto length = change.after.end() - start;
      if (change.before.end() - start == length && old.read(start, length) == now_text.read(start, length)) {
        m_undo.pop_back(); // the step changes nothing any more
        m_joinable = false;
      }
    } else if (continues) {
      auto& change = m_undo.back().changes.front();
      if (merge == Merge::Typing) {
        change.after = {change.after.start(), change.after.end() + utf8.size()};
        m_tail = range.start() + utf8.size();
      } else if (backward) {
        change.before = {range.start(), change.before.end()};
        change.after = {range.start(), range.start()};
        m_tail = range.start();
      } else change.before = {change.before.start(), change.before.end() + n};
    } else {
      m_undo.push_back({m_text,view,{{range,{range.start(),range.start()+utf8.size()}}}});
      if (m_undo.size() > kHistory) m_undo.pop_front();
      m_redo.clear();
      m_tail = merge == Merge::Typing ? range.start() + utf8.size() : range.start();
    }
    m_merge = merge;
    m_stamp = now;
    m_text.m_root = std::move(next);
    const auto end = range.start() + utf8.size();
    view = {end, end};
    ++m_revision;
    m_observers.emit();
    return true;
  }

  bool Document::replaceMany(std::vector<Selection>& ranges, std::string_view utf8, Selection& view) {
    if (ranges.empty() || !valid(utf8)) return false;
    std::size_t last=0;
    bool same=true;
    for (const auto& range : ranges) {
      if (range.start()<last || !m_text.boundary(range.start()) || !m_text.boundary(range.end())) return false;
      last=range.end();
      same=same && range.end()-range.start()==utf8.size() && m_text.read(range.start(),utf8.size())==utf8;
    }
    if (same) return false;
    auto next=m_text.m_root;
    const auto replacement=build(std::string(utf8));
    for (auto i=ranges.rbegin();i!=ranges.rend();++i) {
      auto [before,tail]=split(next,i->start());
      auto after=split(tail,i->end()-i->start()).second;
      next=join(join(before,replacement),after);
    }
    m_merge=Merge::None;
    m_joinable=false;
    m_undo.push_back({m_text,view,{}});
    if (m_undo.size()>kHistory) m_undo.pop_front();
    m_redo.clear();
    m_text.m_root=std::move(next);
    std::size_t removed=0,inserted=0;
    for (auto& range : ranges) {
      inserted+=utf8.size();
      const auto caret=range.start()-removed+inserted;
      removed+=range.end()-range.start();
      m_undo.back().changes.push_back({range,{caret-utf8.size(),caret}});
      range={caret,caret};
    }
    m_last=m_undo.back().changes;
    view=ranges.back();
    ++m_revision;
    m_observers.emit();
    return true;
  }

  bool Document::restore(std::deque<Entry>& source, std::deque<Entry>& target, Selection& view) {
    if (source.empty()) return false;
    m_last=source.back().changes;
    if (&source==&m_undo)
      for (auto& change : m_last) std::swap(change.before,change.after);
    m_merge=Merge::None;
    m_joinable=false;
    target.push_back({m_text,view,std::move(source.back().changes)});
    m_text = std::move(source.back().text);
    view = source.back().view;
    source.pop_back();
    ++m_revision;
    m_observers.emit();
    return true;
  }

  Selection Document::rebase(Selection previous) const {
    if (m_last.empty()) return previous;
    const auto project=[&](std::size_t position) {
      std::size_t oldEnd=0,newEnd=0;
      for (const auto& [from,to] : m_last) {
        if (position<from.start()) break;
        if (position==from.start() && from.start()!=from.end()) return to.start();
        if (position<=from.end()) return to.end();
        oldEnd=from.end();
        newEnd=to.end();
      }
      return std::min(m_text.size(),newEnd+(position-oldEnd));
    };
    return {project(previous.anchor),project(previous.caret)};
  }

  bool Document::undo(Selection& view) { return restore(m_undo, m_redo, view); }
  bool Document::redo(Selection& view) { return restore(m_redo, m_undo, view); }
}
