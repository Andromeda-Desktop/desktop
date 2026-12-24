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

    // A point with a day and no time is due at the end of it.
    std::pair<std::chrono::sys_days, std::chrono::minutes> dueAt(const ListedLine& point) {
      return {std::chrono::sys_days(point.when->date), point.when->time.value_or(std::chrono::hours(24))};
    }

    std::pair<std::chrono::sys_days, std::chrono::minutes> soonest(const Card& card) {
      auto first = std::pair{std::chrono::sys_days::max(), std::chrono::minutes::max()};
      for (const ListedLine* point : card.points) {
        if (point->when) {
          first = std::min(first, dueAt(*point));
        }
      }
      return first;
    }

    using Rows = std::unordered_map<std::string_view, const desk::notes::Row*>;

    Rows rowsByPath(const std::vector<desk::notes::Row>& rows) {
      Rows out;
      out.reserve(rows.size());
      for (const desk::notes::Row& row : rows) {
        out.emplace(row.path.native(), &row);
      }
      return out;
    }

    Card cardOf(const desk::notes::Row& row) {
      return {.path = row.path, .title = row.title, .notebook = row.notebook, .noteId = row.id,
              .editable = row.editable, .points = {}};
    }

  } // namespace

  std::vector<Card> keyCards(
      const Catalogue& catalogue, PointFilter filter, std::chrono::year_month_day today,
      const std::vector<desk::notes::Row>* found
  ) {
    const Rows rows = rowsByPath(catalogue.rows);
    std::unordered_set<std::string_view> matched;
    if (found != nullptr) {
      for (const desk::notes::Row& row : *found) {
        matched.insert(row.path.native());
      }
    }

    std::vector<Card> cards;
    std::unordered_map<std::string_view, std::size_t> at;
    for (const ListedLine& point : catalogue.lines) {
      if (!takes(filter, point, today) || (found != nullptr && !matched.contains(point.path.native()))) {
        continue;
      }
      const auto [known, added] = at.try_emplace(point.path.native(), cards.size());
      if (added) {
        const auto row = rows.find(point.path.native());
        if (row == rows.end()) {
          at.erase(known);
          continue;
        }
        cards.push_back(cardOf(*row->second));
      }
      cards[known->second].points.push_back(&point);
    }
    if (filter == PointFilter::Due || filter == PointFilter::Today) {
      std::ranges::stable_sort(cards, {}, soonest);
    }
    return cards;
  }

  std::vector<Card>
  keepPlaces(const std::vector<Card>& shown, std::vector<Card> next, const Catalogue& catalogue) {
    const Rows rows = rowsByPath(catalogue.rows);
    std::unordered_map<std::string_view, std::vector<const ListedLine*>> current;
    for (const Card& card : shown) {
      current.try_emplace(card.path.native());
    }
    for (const ListedLine& point : catalogue.lines) {
      if (const auto note = current.find(point.path.native()); note != current.end()) {
        note->second.push_back(&point);
      }
    }
    std::unordered_map<std::string_view, const Card*> fresh;
    fresh.reserve(next.size());
    for (const Card& card : next) {
      fresh.emplace(card.path.native(), &card);
    }

    std::vector<Card> out;
    std::unordered_set<std::string_view> placed;
    for (const Card& before : shown) {
      const auto row = rows.find(before.path.native());
      if (row == rows.end()) {
        continue;
      }
      const std::vector<const ListedLine*>& now = current[before.path.native()];
      std::unordered_set<const ListedLine*> keep;
      for (const ListedLine* old : before.points) {
        // A check changes the line, not its words: among equal words the nearest line is the same one.
        const ListedLine* match = nullptr;
        for (const ListedLine* point : now) {
          const auto distance = [&](const ListedLine* other) {
            return other->index > old->index ? other->index - old->index : old->index - other->index;
          };
          if (point->text == old->text && point->key == old->key && !keep.contains(point)
              && (match == nullptr || distance(point) < distance(match))) {
            match = point;
          }
        }
        if (match != nullptr) {
          keep.insert(match);
        }
      }
      if (const auto card = fresh.find(before.path.native()); card != fresh.end()) {
        keep.insert(card->second->points.begin(), card->second->points.end());
      }
      Card card = cardOf(*row->second);
      for (const ListedLine* point : now) {
        if (keep.contains(point)) {
          card.points.push_back(point);
        }
      }
      if (!card.points.empty()) {
        placed.insert(before.path.native());
        out.push_back(std::move(card));
      }
    }
    for (Card& card : next) {
      if (!placed.contains(card.path.native())) {
        out.push_back(std::move(card));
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
