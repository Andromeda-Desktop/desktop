#include "cut_list.h"

#include <algorithm>
#include <cmath>
#include <utility>

CutList::CutList(std::filesystem::path file, const video_cut::Facts& facts) : m_first(file), m_firstLength(facts.length) {
  m_now.pieces.push_back({.id = ++m_lastId, .file = std::move(file), .facts = facts, .from = 0.0, .to = facts.length});
}

void CutList::pick(std::size_t index) { m_now.picked = std::min(index, m_now.pieces.size() - 1); }

double CutList::length() const { return begins(m_now.pieces.size()); }

double CutList::begins(std::size_t index) const {
  double time = 0.0;
  for (std::size_t i = 0; i < std::min(index, m_now.pieces.size()); ++i) {
    time += m_now.pieces[i].length();
  }
  return time;
}

CutList::Place CutList::at(double time) const {
  const auto& pieces = m_now.pieces;
  time = std::max(0.0, time);
  for (std::size_t i = 0; i < pieces.size(); ++i) {
    // The picture at a join is the first one of the piece behind it.
    constexpr double kRound = 0.0005;
    if (time < pieces[i].length() - kRound || i + 1 == pieces.size()) {
      return {.piece = i, .time = std::min(pieces[i].from + time, pieces[i].to)};
    }
    time = std::max(0.0, time - pieces[i].length());
  }
  return {};
}

double CutList::timeOf(const Place& place) const {
  const CutPiece& piece = m_now.pieces[place.piece];
  return begins(place.piece) + std::clamp(place.time, piece.from, piece.to) - piece.from;
}

void CutList::change() {
  constexpr std::size_t kMost = 200;
  m_before.push_back(m_now);
  if (m_before.size() > kMost) {
    m_before.erase(m_before.begin());
  }
  m_after.clear();
  ++m_revision;
}

void CutList::add(std::filesystem::path file, const video_cut::Facts& facts) {
  change();
  const auto same = std::ranges::find(m_now.pieces, file, &CutPiece::file);
  const video_cut::View view = same != m_now.pieces.end() ? same->view : video_cut::View{};
  const auto at = m_now.pieces.begin() + static_cast<std::ptrdiff_t>(m_now.picked + 1);
  m_now.pieces.insert(at, {.id = ++m_lastId, .file = std::move(file), .facts = facts, .from = 0.0, .to = facts.length, .view = view});
  ++m_now.picked;
}

bool CutList::canSplit(const Place& place) const {
  const CutPiece& piece = m_now.pieces[place.piece];
  return place.time - piece.from >= kShortest && piece.to - place.time >= kShortest;
}

bool CutList::split(const Place& place) {
  if (!canSplit(place)) {
    return false;
  }
  change();
  CutPiece second = m_now.pieces[place.piece];
  second.id = ++m_lastId;
  second.from = place.time;
  m_now.pieces[place.piece].to = place.time;
  m_now.pieces.insert(m_now.pieces.begin() + static_cast<std::ptrdiff_t>(place.piece + 1), std::move(second));
  m_now.picked = place.piece + 1;
  return true;
}

bool CutList::remove(std::size_t index) {
  if (!canRemove() || index >= m_now.pieces.size()) {
    return false;
  }
  change();
  m_now.pieces.erase(m_now.pieces.begin() + static_cast<std::ptrdiff_t>(index));
  m_now.picked = std::min(m_now.picked > index ? m_now.picked - 1 : m_now.picked, m_now.pieces.size() - 1);
  return true;
}

bool CutList::move(std::size_t index, int by) {
  const auto to = static_cast<std::ptrdiff_t>(index) + by;
  if (index >= m_now.pieces.size() || to < 0 || to >= std::ssize(m_now.pieces) || by == 0) {
    return false;
  }
  change();
  CutPiece piece = std::move(m_now.pieces[index]);
  m_now.pieces.erase(m_now.pieces.begin() + static_cast<std::ptrdiff_t>(index));
  m_now.pieces.insert(m_now.pieces.begin() + to, std::move(piece));
  m_now.picked = static_cast<std::size_t>(to);
  return true;
}

void CutList::hold() { change(); }

void CutList::trim(std::size_t index, End end, double time) {
  CutPiece& piece = m_now.pieces[index];
  // The last picture reaches to the end of the file, wherever in it the end is let go.
  constexpr double kLast = 0.02;
  if (end == End::From) {
    piece.from = std::clamp(time, 0.0, std::max(0.0, piece.to - kShortest));
  } else {
    piece.to = time > piece.facts.length - kLast ? piece.facts.length : std::max(time, std::min(piece.from + kShortest, piece.facts.length));
  }
  ++m_revision;
}

void CutList::show(const std::filesystem::path& file, const video_cut::View& view) {
  for (CutPiece& piece : m_now.pieces) {
    if (piece.file == file) {
      piece.view = view;
    }
  }
  ++m_revision;
}

bool CutList::settle() {
  if (m_before.empty() || m_before.back().pieces != m_now.pieces) {
    return false;
  }
  m_before.pop_back();
  return true;
}

bool CutList::undo() {
  if (m_before.empty()) {
    return false;
  }
  m_after.push_back(std::exchange(m_now, std::move(m_before.back())));
  m_before.pop_back();
  ++m_revision;
  return true;
}

bool CutList::redo() {
  if (m_after.empty()) {
    return false;
  }
  m_before.push_back(std::exchange(m_now, std::move(m_after.back())));
  m_after.pop_back();
  ++m_revision;
  return true;
}

std::vector<video_cut::Part> CutList::parts() const {
  std::vector<video_cut::Part> out;
  for (const CutPiece& piece : m_now.pieces) {
    if (!out.empty() && out.back().file == piece.file && out.back().to == piece.from) {
      out.back().to = piece.to;
    } else {
      out.push_back({.file = piece.file, .from = piece.from, .to = piece.to, .view = piece.view});
    }
  }
  return out;
}

bool CutList::changed() const { return !whole() || m_now.pieces.front().view != video_cut::View{}; }

bool CutList::whole() const {
  const auto all = parts();
  return all.size() == 1 && all.front().file == m_first && all.front().from == 0.0 && all.front().to == m_firstLength;
}

CutLayout CutLayout::fit(const CutList& list, float width, float gap, float shortest) {
  const auto& pieces = list.pieces();
  constexpr float kMostRest = 0.12F;
  const float cap = width * kMostRest;
  const double before = pieces.front().from;
  const double after = std::max(0.0, pieces.back().facts.length - pieces.back().to);
  const auto count = static_cast<float>(pieces.size());
  const float room = std::max(1.0F, width - gap * (count - 1.0F));
  shortest = std::min(shortest, room / count);

  CutLayout out;
  out.spans.resize(pieces.size());
  std::vector<bool> least(pieces.size(), false); // as narrow as a piece may be
  bool leadFull = false;
  bool tailFull = false;
  // Each round finds something that is as wide as it can be or as narrow as it may be, or ends.
  for (bool settled = false; !settled;) {
    settled = true;
    float pixels = room - (leadFull ? cap : 0.0F) - (tailFull ? cap : 0.0F);
    double seconds = (leadFull ? 0.0 : before) + (tailFull ? 0.0 : after);
    for (std::size_t i = 0; i < pieces.size(); ++i) {
      if (least[i]) {
        pixels -= shortest;
      } else {
        seconds += pieces[i].length();
      }
    }
    const double scale = seconds > 0.0 ? std::max(0.0, static_cast<double>(pixels)) / seconds : 0.0;
    out.lead = leadFull ? cap : static_cast<float>(before * scale);
    out.tail = tailFull ? cap : static_cast<float>(after * scale);
    if (!leadFull && out.lead > cap) {
      leadFull = true;
      settled = false;
    }
    if (!tailFull && out.tail > cap) {
      tailFull = true;
      settled = false;
    }
    for (std::size_t i = 0; i < pieces.size(); ++i) {
      out.spans[i].width = least[i] ? shortest : static_cast<float>(pieces[i].length() * scale);
      // Only once the rests are settled: they give room to the pieces.
      if (settled && !least[i] && out.spans[i].width < shortest) {
        least[i] = true;
        settled = false;
      }
    }
  }
  float x = out.lead;
  for (Span& span : out.spans) {
    span.x = x;
    x = span.right() + gap;
  }
  return out;
}

CutLayout CutLayout::dragged(const CutLayout& held, const std::vector<CutPiece>& before, const CutList& list, std::size_t index,
                             CutList::End end, float gap) {
  CutLayout out = held;
  const auto& pieces = list.pieces();
  const double scale = static_cast<double>(held.spans[index].width) / std::max(CutList::kShortest, before[index].length());
  Span& moved = out.spans[index];
  moved.width = static_cast<float>(pieces[index].length() * scale);
  if (end == CutList::End::From) {
    moved.x = held.spans[index].right() - moved.width;
    for (std::size_t i = index; i-- > 0;) {
      out.spans[i].x = out.spans[i + 1].x - gap - out.spans[i].width;
    }
    if (index == 0) {
      out.lead = static_cast<float>(pieces.front().from * scale);
    }
  } else {
    for (std::size_t i = index + 1; i < pieces.size(); ++i) {
      out.spans[i].x = out.spans[i - 1].right() + gap;
    }
    if (index + 1 == pieces.size()) {
      out.tail = static_cast<float>(std::max(0.0, pieces.back().facts.length - pieces.back().to) * scale);
    }
  }
  return out;
}

float CutLayout::xOf(const CutList& list, const CutList::Place& place) const {
  const CutPiece& piece = list.pieces()[place.piece];
  const double part = std::clamp((place.time - piece.from) / std::max(1e-6, piece.length()), 0.0, 1.0);
  return spans[place.piece].x + spans[place.piece].width * static_cast<float>(part);
}

CutList::Place CutLayout::placeAt(const CutList& list, float x) const {
  std::size_t index = 0;
  while (index + 1 < spans.size() && x >= spans[index + 1].x) {
    ++index;
  }
  const CutPiece& piece = list.pieces()[index];
  const float part = spans[index].width > 0.0F ? std::clamp((x - spans[index].x) / spans[index].width, 0.0F, 1.0F) : 0.0F;
  return {.piece = index, .time = piece.from + piece.length() * static_cast<double>(part)};
}
