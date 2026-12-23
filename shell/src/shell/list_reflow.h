#pragma once

#include "design_tokens.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/scene/node.h"
#include "shell/motion_presence.h"
#include "ui/controls/scroll_view.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

// Rulebook P13 for a list that is rebuilt as a whole. Rows are matched by key across a rebuild: a row in both slides from
// where it was, a new one grows from no height, one that is gone closes its height. Every motion starts from the place and
// the speed on screen, so a rebuild during a reflow carries on. Paint only: the list is laid out once, at its new size.
//
// Order of one rebuild: take() empties the list, add() names each row as it is built, built() ends it. Then every layout
// of the page runs beforeLayout() and afterLayout() around its own.
class ListReflow {
public:
  // A list with more moving rows in view than this changes at once.
  static constexpr std::size_t kMaxMoving = 60;

  // Notes where every row is and empties `list`; `viewport` scrolls it.
  void take(ScrollView& viewport, Node& list) {
    m_viewport = &viewport;
    m_list = &list;
    if (!m_pending) {
      m_shownHeight = viewport.height() + m_room;
      m_was.clear();
      m_before.clear();
      m_before.reserve(m_rows.size());
      for (const auto& row : m_rows) {
        m_before.push_back(captured(*row));
      }
      for (const Before& row : m_before) {
        m_was.try_emplace(row.key, &row);
      }
    }
    m_pending = true;
    clearRows();
    while (!list.children().empty()) {
      m_old.push_back(list.removeChild(list.children().back().get()));
    }
  }

  // The rows that `group` no longer shows slide back under the row they came from (a stack that folds up).
  void fold(const Node* group) {
    if (const auto it = m_byNode.find(group); it != m_byNode.end()) {
      it->second->folds = true;
    }
  }

  // Rows come in the order they are drawn, a group before the rows in it. `within`: the group's node, null for the list
  // itself. `from`: the key of a row in the same group that this one slides out from under.
  void add(std::string key, Node* node, const Node* within = nullptr, std::string from = {}) {
    const auto parent = m_byNode.find(within);
    std::string group = parent != m_byNode.end() ? parent->second->key : std::string{};
    key = group + "/" + key;
    if (find(key) != nullptr) {
      std::size_t& repeats = m_repeats[key];
      std::string own;
      do {
        own = key + "'" + std::to_string(++repeats);
      } while (find(own) != nullptr);
      key = std::move(own);
    }
    auto row = std::make_shared<Row>();
    row->key = std::move(key);
    row->from = from.empty() ? std::string{} : group + "/" + from;
    row->group = std::move(group);
    row->node = node;
    row->clips = node->clipChildren();
    row->loose = !node->participatesInLayout();
    m_byNode.try_emplace(node, row.get());
    push(std::move(row));
  }

  void built() {
    for (Before& row : m_before) {
      if (find(row.key) != nullptr) {
        row.kept.reset();
      } else if (row.kept == nullptr && row.node != nullptr && row.inView && (row.group.empty() || find(row.group) != nullptr)) {
        row.kept = fromOld(row.node);
      }
      row.node = nullptr;
    }
    m_old.clear();
  }

  void beforeLayout() {
    if (!m_pending) {
      return;
    }
    for (Before& row : m_before) {
      if (row.kept == nullptr) {
        continue;
      }
      const auto group = find(row.group);
      if (group == nullptr && !row.group.empty()) {
        row.kept.reset();
        continue;
      }
      auto leaving = std::make_shared<Row>();
      leaving->key = row.key;
      leaving->group = row.group;
      leaving->from = row.from;
      leaving->clips = row.clips;
      leaving->loose = row.loose;
      leaving->content = std::move(row.content);
      leaving->height = row.fullHeight;
      leaving->leaving = true;
      row.kept->setParticipatesInLayout(false);
      row.kept->setHitTestVisible(false);
      leaving->node = (group != nullptr ? group->node : m_list)->addChild(std::move(row.kept));
      push(std::move(leaving));
    }
  }

  void afterLayout(AnimationManager* animations) {
    if (!m_pending) {
      for (const auto& row : m_rows) {
        if (!row->leaving) {
          row->height = row->node->height();
          row->apply();
        }
      }
      fitRoom();
      return;
    }
    m_pending = false;
    m_animations = animations;
    const auto& motion = MotionService::instance();
    if (m_viewport == nullptr || m_animations == nullptr || m_before.empty() || !motion.enabled() || motion.reduced() || !plan()) {
      settle();
    } else {
      for (const auto& row : m_rows) {
        start(row);
      }
    }
    fitRoom();
    m_was.clear();
    m_before.clear();
  }

  // The scene of the list is going or gone.
  void clear() {
    clearRows();
    m_was.clear();
    m_before.clear();
    m_old.clear();
    m_viewport = nullptr;
    m_room = m_shownHeight = 0.0F;
    m_list = nullptr;
    m_animations = nullptr;
    m_pending = false;
  }

private:
  enum class Way { Stay, Grow, Close, Under, BackUnder };

  struct Row {
    std::string key;
    std::string group;
    std::string from;
    Node* node = nullptr;
    float height = 0.0F; // laid out
    float shift = 0.0F;  // drawn this far below its place
    float grow = 0.0F;   // drawn this much taller than laid out
    float shiftFrom = 0.0F;
    float growFrom = 0.0F;
    float shiftSpeed = 0.0F;
    float growSpeed = 0.0F;
    AnimationManager::Id shiftMotion = 0;
    AnimationManager::Id growMotion = 0;
    Way way = Way::Stay;
    MotionPresence shown{1.0F};
    std::vector<std::pair<Node*, float>> content; // with its own opacity
    bool clips = false;                           // of its own, outside a reflow
    bool sized = false;
    bool leaving = false;
    bool loose = false; // the page places it by another row, not the list
    bool folds = false;
    bool holds = false; // other rows
    bool fresh = false; // arrives as one, with its rows in place

    void apply() {
      node->setTranslation(0.0F, shift);
      const bool resizes = grow != 0.0F;
      if (resizes || sized) {
        const float drawn = std::max(0.0F, height + grow);
        if (Node* fill = background(); fill != nullptr) {
          fill->setFrameSize(node->width(), drawn);
        }
        // The rows of a group that stays move inside it: only its fill follows.
        if (!content.empty()) {
          node->Node::setFrameSize(node->width(), drawn);
          if (!clips) {
            node->setClipChildren(resizes);
          }
        }
        sized = resizes;
      }
      if (way == Way::Stay) {
        return;
      }
      const auto passed = [](float now, float first) { return std::abs(first) < 0.5F ? 1.0F : 1.0F - now / first; };
      switch (way) {
      case Way::Grow: shown.enter(passed(grow, growFrom), Tokens::motionContentGate); break;
      case Way::Close: {
        const float first = std::max(1.0F, height + growFrom);
        shown.leave(1.0F - (height + grow) / first, std::max(0.05F, 1.0F - Tokens::motionContentGate * height / first));
        break;
      }
      // A card slides under a translucent one: it shows only while it is mostly clear of it.
      case Way::Under: shown.enter(passed(shift, shiftFrom), 2.0F / 3.0F); break;
      case Way::BackUnder: shown.leave(passed(shift, shiftFrom), 1.0F / 3.0F); break;
      case Way::Stay: break;
      }
      if (way == Way::Under || way == Way::BackUnder) {
        node->setOpacity(shown.value());
        return;
      }
      for (const auto& [child, opacity] : content) {
        child->setOpacity(opacity * shown.value());
      }
    }

    // The fill a Flex draws behind its children.
    [[nodiscard]] Node* background() const {
      const auto it = std::ranges::find_if(node->children(), [](const auto& child) {
        return child->type() == NodeType::Rect && child->x() == 0.0F && child->y() == 0.0F;
      });
      return it == node->children().end() ? nullptr : it->get();
    }

    void undim() {
      node->setOpacity(1.0F);
      for (const auto& [child, opacity] : content) {
        child->setOpacity(opacity);
      }
    }
  };

  struct Before {
    std::string key;
    std::string group;
    std::string from;
    Node* node = nullptr;
    std::unique_ptr<Node> kept; // out of the old list, to close in the new one
    float y = 0.0F;
    float height = 0.0F;
    float fullHeight = 0.0F;
    float shiftSpeed = 0.0F;
    float growSpeed = 0.0F;
    float shown = 1.0F;
    bool inView = false;
    bool clips = false;
    bool loose = false;
    std::vector<std::pair<Node*, float>> content;
    const Row* next = nullptr; // the next row of its group that stays
  };

  // The lower edge of the last row that stays, by group.
  using LowerEdges = std::unordered_map<std::string_view, float>;

  [[nodiscard]] Row* find(std::string_view key) const {
    const auto it = m_byKey.find(key);
    return it == m_byKey.end() ? nullptr : it->second;
  }

  [[nodiscard]] const Before* before(std::string_view key) const {
    const auto it = m_was.find(key);
    return it == m_was.end() ? nullptr : it->second;
  }

  void push(std::shared_ptr<Row> row) {
    m_byKey.try_emplace(row->key, row.get());
    if (Row* group = find(row->group); group != nullptr) {
      group->holds = true;
    }
    m_rows.push_back(std::move(row));
  }

  // Before the row itself goes: the index points into it.
  void unlist(const Row& row) {
    if (const auto it = m_byKey.find(row.key); it != m_byKey.end() && it->second == &row) {
      m_byKey.erase(it);
    }
  }

  void clearRows() {
    m_byKey.clear();
    m_byNode.clear();
    m_repeats.clear();
    m_rows.clear();
  }

  // The y of `node` as drawn, in `base`.
  [[nodiscard]] static float drawnY(const Node* node, const Node* base) {
    float y = 0.0F;
    for (; node != nullptr && node != base; node = node->parent()) {
      y += node->y() + node->translationY();
    }
    return y;
  }

  [[nodiscard]] const Node* baseOf(const std::string& group) const {
    const Row* row = group.empty() ? nullptr : find(group);
    return row != nullptr ? row->node : m_viewport;
  }

  [[nodiscard]] bool inView(const Node* node, float height) const {
    const float y = drawnY(node, m_viewport);
    return y + height > 0.0F && y < m_viewport->height();
  }

  [[nodiscard]] Before captured(Row& row) const {
    Before out{.key = row.key, .group = row.group, .from = row.from, .node = row.node, .clips = row.clips, .loose = row.loose};
    out.y = drawnY(row.node, baseOf(row.group));
    out.fullHeight = row.height;
    out.height = std::max(0.0F, row.height + row.grow);
    out.shown = row.shown.value();
    out.inView = inView(row.node, out.height);
    out.content = std::move(row.content);
    if (m_animations != nullptr && row.shiftMotion != 0) {
      out.shiftSpeed = m_animations->velocity(row.shiftMotion);
      m_animations->cancel(row.shiftMotion);
    }
    if (m_animations != nullptr && row.growMotion != 0) {
      out.growSpeed = m_animations->velocity(row.growMotion);
      m_animations->cancel(row.growMotion);
    }
    return out;
  }

  // Out of the old list: a row of the list itself has no parent since take(), one in a group still has the group.
  [[nodiscard]] std::unique_ptr<Node> fromOld(Node* node) {
    if (node->parent() != nullptr) {
      return node->parent()->removeChild(node);
    }
    const auto it = std::ranges::find(m_old, node, &std::unique_ptr<Node>::get);
    return it != m_old.end() ? std::move(*it) : nullptr;
  }

  static void holdContent(Row& row) {
    if (!row.content.empty()) {
      return;
    }
    const Node* fill = row.background();
    for (const auto& child : row.node->children()) {
      if (child.get() != fill) {
        row.content.emplace_back(child.get(), child->opacity());
      }
    }
  }

  // Where every row starts from; false when too many of them would move.
  [[nodiscard]] bool plan() {
    std::size_t moving = 0;
    std::unordered_map<std::string_view, const Row*> last; // the row above, by group
    for (const auto& listed : m_rows) {
      Row& row = *listed;
      if (row.leaving) {
        continue;
      }
      row.height = row.node->height();
      const Row* above = last[row.group];
      if (!row.loose) {
        last[row.group] = &row;
      }
      if (const Row* group = find(row.group); group != nullptr && group->fresh) {
        row.fresh = true;
        continue;
      }
      const float y = drawnY(row.node, baseOf(row.group));
      const Before* was = before(row.key);
      const Before* front = was == nullptr && !row.from.empty() ? before(row.from) : nullptr;
      if (was != nullptr) {
        row.shift = was->y - y;
        row.grow = was->height - row.height;
        row.shiftSpeed = was->shiftSpeed;
        row.growSpeed = was->growSpeed;
        row.shown = MotionPresence(was->shown);
        row.way = was->shown >= 1.0F ? Way::Stay : std::abs(row.grow) >= 0.5F ? Way::Grow : Way::Under;
      } else if (front != nullptr) {
        row.shift = front->y - y;
        row.shown = MotionPresence(0.0F);
        row.way = Way::Under;
      } else {
        // It opens at the lower edge of the row above it.
        row.shift = above != nullptr ? above->shift + above->grow : 0.0F;
        row.grow = -row.height;
        row.shown = MotionPresence(0.0F);
        row.way = Way::Grow;
        row.fresh = true;
      }
      if (!(was != nullptr && was->inView) && !inView(row.node, row.height)) {
        row.shift = row.grow = row.shiftSpeed = row.growSpeed = 0.0F;
        row.shown = MotionPresence(1.0F);
        row.way = Way::Stay;
      }
      if (row.way == Way::Grow || (!row.holds && std::abs(row.grow) >= 0.5F)) {
        holdContent(row);
      }
      moving += !row.holds && (std::abs(row.shift) >= 0.5F || std::abs(row.grow) >= 0.5F) ? 1U : 0U;
    }
    if (std::ranges::any_of(m_rows, &Row::leaving)) {
      const LowerEdges edges = findNeighbours();
      for (const auto& row : m_rows) {
        if (row->leaving) {
          planLeaving(*row, edges);
          ++moving;
        }
      }
    }
    return moving <= kMaxMoving;
  }

  // Sets Before::next and gives the lower edges, for closingPlace().
  [[nodiscard]] LowerEdges findNeighbours() {
    std::unordered_map<std::string_view, const Row*> next;
    for (Before& was : m_before | std::views::reverse) {
      const Row*& following = next[was.group];
      was.next = following;
      if (const Row* row = find(was.key); row != nullptr && !row->leaving && !row->loose) {
        following = row;
      }
    }
    LowerEdges edges;
    for (const auto& row : m_rows) {
      if (!row->leaving && !row->loose) {
        const float bottom = placeOf(*row) + row->height;
        const auto [edge, first] = edges.try_emplace(row->group, bottom);
        edge->second = first ? bottom : std::max(edge->second, bottom);
      }
    }
    return edges;
  }

  void planLeaving(Row& row, const LowerEdges& edges) {
    const Before* was = before(row.key);
    const Row* front = row.from.empty() || row.from == row.key ? nullptr : find(row.from);
    const Row* group = row.group.empty() ? nullptr : find(row.group);
    float target = was->y;
    row.undim();
    if (front != nullptr && !front->leaving && (row.loose || (group != nullptr && group->folds))) {
      target = placeOf(*front);
      row.way = Way::BackUnder;
      row.grow = was->height - row.height;
    } else {
      target = closingPlace(*was, edges);
      row.way = Way::Close;
      row.grow = was->height - row.height;
      row.growSpeed = was->growSpeed;
      holdContent(row);
    }
    row.shown = MotionPresence(was->shown);
    row.shift = was->y - target;
    row.shiftSpeed = was->shiftSpeed;
    row.node->setPosition(row.node->x(), target - (row.group.empty() ? drawnY(m_list, m_viewport) : 0.0F));
  }

  // A row's place in its group, without its motion.
  [[nodiscard]] float placeOf(const Row& row) const { return drawnY(row.node, baseOf(row.group)) - row.node->translationY(); }

  // The upper edge of the next row that stays, else the lower edge of the last one.
  [[nodiscard]] float closingPlace(const Before& was, const LowerEdges& edges) const {
    if (was.next != nullptr) {
      return placeOf(*was.next);
    }
    const auto edge = edges.find(was.group);
    return edge == edges.end() ? was.y : edge->second;
  }

  void start(const std::shared_ptr<Row>& row) {
    const bool closes = row->way == Way::Close;
    const auto gone = [this, row] {
      m_animations->cancel(row->shiftMotion);
      m_animations->cancel(row->growMotion);
      unlist(*row);
      std::erase(m_rows, row);
      (void)row->node->parent()->removeChild(row->node);
      fitRoom();
    };
    row->shiftFrom = row->shift;
    row->growFrom = row->grow;
    if (std::abs(row->shift) < 0.5F && row->shiftSpeed == 0.0F && row->way != Way::BackUnder) {
      row->shift = 0.0F;
    }
    if (!row->leaving && std::abs(row->grow) < 0.5F && row->growSpeed == 0.0F) {
      row->grow = 0.0F;
    }
    row->apply();
    if (row->shift != 0.0F || row->way == Way::BackUnder) {
      row->shiftMotion = m_animations->animateSpatial(
          row->shift, 0.0F, Style::spring(Tokens::springMove),
          [row](float v) {
            row->shift = v;
            row->apply();
          },
          [this, row, gone] {
            row->shiftMotion = 0;
            if (row->way == Way::BackUnder) {
              gone();
            } else {
              fitRoom();
            }
          },
          row->node, row->shiftSpeed, Unit::Px
      );
    }
    if (closes || (!row->leaving && row->grow != 0.0F)) {
      row->growMotion = m_animations->animateSpatial(
          row->grow, closes ? -row->height : 0.0F, Style::spring(Tokens::springMove),
          [row](float v) {
            row->grow = v;
            row->apply();
          },
          [row, gone, closes] {
            row->growMotion = 0;
            if (closes) {
              gone();
            }
          },
          row->node, row->growSpeed, Unit::Px
      );
    }
  }

  // A shorter list closes, and its rows slide up, inside the height it had: the panel around it shrinks on the same spring.
  void fitRoom() {
    if (m_viewport == nullptr) {
      return;
    }
    const bool moves = std::ranges::any_of(m_rows, [](const auto& row) { return row->leaving || row->shiftMotion != 0; });
    const float room = moves ? std::max(0.0F, m_shownHeight - m_viewport->height()) : 0.0F;
    if (room != m_room) {
      m_room = room;
      m_viewport->showRoom(0.0F, room);
    }
  }

  // The new list as it is, without a motion.
  void settle() {
    for (const auto& row : m_rows) {
      if (row->leaving) {
        unlist(*row);
        (void)row->node->parent()->removeChild(row->node);
        continue;
      }
      row->height = row->node->height();
      row->shift = row->grow = row->shiftSpeed = row->growSpeed = 0.0F;
      row->shown = MotionPresence(1.0F);
      row->way = Way::Stay;
      row->content.clear();
    }
    std::erase_if(m_rows, [](const auto& row) { return row->leaving; });
  }

  std::vector<std::shared_ptr<Row>> m_rows; // of the list as built; the closing ones come last
  std::vector<Before> m_before;
  // Of m_rows and m_before, whose keys they point into.
  std::unordered_map<std::string_view, Row*> m_byKey;
  std::unordered_map<const Node*, Row*> m_byNode; // while the list is built
  std::unordered_map<std::string_view, const Before*> m_was;
  std::unordered_map<std::string, std::size_t> m_repeats; // of a key that several rows share
  std::vector<std::unique_ptr<Node>> m_old;
  ScrollView* m_viewport = nullptr;
  float m_shownHeight = 0.0F; // of the viewport before the rebuild, with its room
  float m_room = 0.0F;        // the viewport shows this much more below its box
  Node* m_list = nullptr;
  AnimationManager* m_animations = nullptr;
  bool m_pending = false;
};
