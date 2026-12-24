#include "key_points.h"

#include "page_marks.h"
#include "places.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace notes {

  namespace {

    using desk::notes::ListedLine;

    bool takes(PointFilter filter, const ListedLine& point, std::chrono::year_month_day today) {
      switch (filter) {
      case PointFilter::Open:
        return point.key && !point.done;
      case PointFilter::Due:
        return point.key && !point.done && point.when.has_value();
      case PointFilter::Done:
        return point.key && point.done;
      case PointFilter::Today:
        return dueToday(point, today);
      }
      return false;
    }

    using DueTime = std::pair<std::chrono::sys_days, std::chrono::minutes>;

    // A point with a day and no time is due at the end of it.
    DueTime dueAt(const ListedLine& point) {
      return {std::chrono::sys_days(point.when->date), point.when->time.value_or(std::chrono::hours(24))};
    }

  } // namespace

  std::vector<Card> keyCards(
      const Catalogue& catalogue, PointFilter filter, std::chrono::year_month_day today,
      const std::vector<desk::notes::Row>* found
  ) {
    std::unordered_set<std::string_view> matched;
    if (found != nullptr) {
      for (const desk::notes::Row& row : *found) {
        matched.insert(row.path.native());
      }
    }

    const bool bySoonest = filter == PointFilter::Due || filter == PointFilter::Today;
    std::vector<Card> cards;
    cards.reserve(catalogue.listed.size());
    std::vector<std::pair<DueTime, std::size_t>> order; // each card's soonest point, and the card
    order.reserve(bySoonest ? catalogue.listed.size() : 0);
    for (const desk::notes::ListedNote& note : catalogue.listed) {
      const desk::notes::Row& row = catalogue.rows[note.row];
      if (found != nullptr && !matched.contains(row.path.native())) {
        continue;
      }
      Card card{.note = &row, .points = {}};
      DueTime soonest{std::chrono::sys_days::max(), std::chrono::minutes::max()};
      for (const ListedLine& point : catalogue.linesOf(note)) {
        if (takes(filter, point, today)) {
          if (card.points.empty()) {
            card.points.reserve(note.count);
          }
          card.points.push_back(&point);
          if (bySoonest) {
            soonest = std::min(soonest, dueAt(point));
          }
        }
      }
      if (!card.points.empty()) {
        if (bySoonest) {
          order.emplace_back(soonest, cards.size());
        }
        cards.push_back(std::move(card));
      }
    }
    if (!bySoonest) {
      return cards;
    }
    // By card among equal times: the order of the catalogue.
    std::ranges::sort(order);
    std::vector<Card> sorted;
    sorted.reserve(cards.size());
    for (const auto& [time, card] : order) {
      sorted.push_back(std::move(cards[card]));
    }
    return sorted;
  }

  std::vector<Card>
  keepPlaces(const std::vector<Card>& shown, std::vector<Card> next, const Catalogue& catalogue) {
    // Where each shown card's note is now, and its card of `next`.
    struct Now {
      const desk::notes::ListedNote* note = nullptr;
      const Card* fresh = nullptr;
    };
    std::unordered_map<std::string_view, std::size_t> at;
    at.reserve(shown.size());
    for (std::size_t i = 0; i < shown.size(); ++i) {
      at.emplace(shown[i].note->path.native(), i);
    }
    std::vector<Now> now(shown.size());
    for (const desk::notes::ListedNote& note : catalogue.listed) {
      if (const auto known = at.find(catalogue.rows[note.row].path.native()); known != at.end()) {
        now[known->second].note = &note;
      }
    }
    std::vector<bool> placed(next.size(), false);
    for (const Card& card : next) {
      if (const auto known = at.find(card.note->path.native()); known != at.end()) {
        now[known->second].fresh = &card;
      }
    }

    std::vector<Card> out;
    out.reserve(shown.size() + next.size());
    std::vector<bool> keep;
    for (std::size_t i = 0; i < shown.size(); ++i) {
      if (now[i].note == nullptr) {
        continue;
      }
      const auto lines = catalogue.linesOf(*now[i].note);
      keep.assign(lines.size(), false);
      for (const ListedLine* old : shown[i].points) {
        // A check changes the line, not its words: among equal words the nearest line is the same one.
        std::size_t match = lines.size();
        const auto distance = [&](std::size_t other) {
          const std::size_t index = lines[other].index;
          return index > old->index ? index - old->index : old->index - index;
        };
        for (std::size_t line = 0; line < lines.size(); ++line) {
          if (lines[line].text == old->text && lines[line].key == old->key && !keep[line]
              && (match == lines.size() || distance(line) < distance(match))) {
            match = line;
          }
        }
        if (match != lines.size()) {
          keep[match] = true;
        }
      }
      if (now[i].fresh != nullptr) {
        for (const ListedLine* point : now[i].fresh->points) {
          keep[static_cast<std::size_t>(point - lines.data())] = true;
        }
      }
      Card card{.note = &catalogue.rows[now[i].note->row], .points = {}};
      card.points.reserve(lines.size());
      for (std::size_t line = 0; line < lines.size(); ++line) {
        if (keep[line]) {
          card.points.push_back(&lines[line]);
        }
      }
      if (!card.points.empty()) {
        if (now[i].fresh != nullptr) {
          placed[static_cast<std::size_t>(now[i].fresh - next.data())] = true;
        }
        out.push_back(std::move(card));
      }
    }
    for (std::size_t i = 0; i < next.size(); ++i) {
      if (!placed[i]) {
        out.push_back(std::move(next[i]));
      }
    }
    return out;
  }

  ShownLine shownLine(const ListedLine& point) {
    // Every link shows its words alone; whether a target opens is the page's question, which reads the disk.
    const std::vector<marks::Line> lines = marks::parse(point.content, {}, false, [](std::string_view) { return true; });
    const std::string_view content = point.content;
    std::vector<desk::notes::Range> cut;
    for (const TextSpan& span : marks::spans(lines, {})) {
      if (span.conceal >= 0.0F) {
        cut.push_back({span.first, span.last});
      }
    }
    std::ranges::sort(cut, {}, &desk::notes::Range::begin);

    ShownLine out;
    std::vector<std::size_t> to(content.size() + 1, 0); // where each byte of the content lands
    std::size_t from = 0;
    for (std::size_t i = 0; i < content.size(); ++i) {
      to[i] = out.text.size();
      while (from < cut.size() && cut[from].end <= i) {
        ++from;
      }
      const bool hidden = from < cut.size() && cut[from].begin <= i;
      if (!hidden && !(out.text.empty() && (content[i] == ' ' || content[i] == '\t'))) {
        out.text += content[i];
      }
    }
    to[content.size()] = out.text.size();
    while (!out.text.empty() && (out.text.back() == ' ' || out.text.back() == '\t')) {
      out.text.pop_back();
    }
    for (const desk::notes::Range& highlight : lines.front().highlights) {
      const std::size_t begin = std::min(to[highlight.begin], out.text.size());
      const std::size_t end = std::min(to[highlight.end], out.text.size());
      if (begin < end) {
        out.highlights.push_back({begin, end});
      }
    }
    if (out.text.empty()) {
      out.text = point.text;
    }
    return out;
  }

  std::vector<CardPlace>
  placeCards(std::span<const Card> cards, std::size_t columns, float head, float line, float tail, float gap) {
    std::vector<float> heights(std::max<std::size_t>(columns, 1), 0.0F);
    std::vector<CardPlace> places;
    places.reserve(cards.size());
    for (const Card& card : cards) {
      const auto shortest = std::ranges::min_element(heights);
      const float height = head + line * static_cast<float>(card.points.size()) + tail;
      places.push_back({static_cast<std::size_t>(shortest - heights.begin()), *shortest, height});
      *shortest += height + gap;
    }
    return places;
  }

} // namespace notes
