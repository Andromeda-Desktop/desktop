#include "session_layout.h"
#include "session_list.h"
#include "tests/test_main.h"
#include "ui/split_layout.h"

#include <algorithm>
#include <cstdio>
#include <nlohmann/json.hpp>
#include <random>
#include <optional>
#include <set>

using namespace term;
using ui::SplitTrees;
using namespace term::session_event;
using andromeda::tiling::DwindleTree;
using andromeda::tiling::Tile;

namespace {

int failures = 0;
unsigned seed = 0;
int step = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d %s (seed %u step %d)\n", __FILE__, __LINE__, #c, seed, step); ++failures; } } while (0)

// A restart (save, JSON, restore into new sessions) brings the shown split back with the same tiles at the same boxes.
void checkRestart(const SessionList& list, const SplitTrees& trees, DwindleTree& own, const SplitTrees::Room& room) {
  const SavedWindow saved = saveLayout(list, [](std::uint64_t) { return std::string(); },
                                       [&trees](std::uint64_t id) { return trees.treeOf(id); });
  const auto loaded = windowsFromJson(nlohmann::json::parse(toJson({saved}).dump()));
  CHECK(loaded.size() == 1 && loaded[0] == saved);
  if (loaded.empty()) return;
  const auto restoredId = [&list](std::uint64_t id) {
    return 1000 + static_cast<std::uint64_t>(std::ranges::find(list.sessions(), id, &SessionInfo::id) - list.sessions().begin());
  };
  std::vector<std::uint64_t> ids;
  for (std::size_t i = 0; i < saved.sessions.size(); ++i) ids.push_back(1000 + i);
  auto restored = restoreTrees(loaded[0], ids);
  const auto it = std::ranges::find_if(restored, [&](const DwindleTree& t) { return t.find(restoredId(own.keys().front())) != nullptr; });
  CHECK(it != restored.end());
  if (it == restored.end()) return;
  const auto want = own.arrange(room.area, room.gap, true);
  const auto got = it->arrange(room.area, room.gap, true);
  CHECK(got.size() == want.size());
  for (const Tile& tile : want) {
    const auto match = std::ranges::find(got, restoredId(tile.key), &Tile::key);
    CHECK(match != got.end() && match->box.x == tile.box.x && match->box.y == tile.box.y &&
          match->box.width == tile.box.width && match->box.height == tile.box.height);
  }
}

SessionListEvent randomEvent(std::mt19937& rng) {
  const std::uint64_t id = std::uniform_int_distribution<std::uint64_t>(1, 6)(rng);
  const std::uint64_t other = std::uniform_int_distribution<std::uint64_t>(1, 6)(rng);
  switch (std::uniform_int_distribution<int>(0, 7)(rng)) {
  case 0: return Open{id, SessionKind::Shell, "s", "~"};
  case 1: return Close{id};
  case 2: return Show{id};
  case 3:
  case 4: return Join{id, other, std::uniform_int_distribution<int>(0, 1)(rng) == 0};
  case 5: return Swap{id, other};
  default: return Leave{id};
  }
}

void checkInvariants(const SessionList& list, const SplitTrees& trees, const DwindleTree* own, const std::vector<std::uint64_t>& split) {
  // The shown split's tree holds exactly its sessions; a lone session has none.
  CHECK((own == nullptr) == (split.size() < 2));
  if (own != nullptr) {
    auto keys = own->keys();
    std::ranges::sort(keys);
    decltype(keys) want(split.begin(), split.end());
    std::ranges::sort(want);
    CHECK(keys == want);
  }
  // Every tree has two or more sessions, all from one live split, and a session is in at most one tree.
  std::set<std::uint64_t> seen;
  for (const DwindleTree& tree : trees.trees()) {
    const auto keys = tree.keys();
    CHECK(keys.size() >= 2);
    for (const auto key : keys) {
      CHECK(seen.insert(key).second);
      CHECK(list.splitOf(key) != nullptr && list.splitOf(key) == list.splitOf(keys.front()));
    }
  }
}

} // namespace

// The app syncs only while a split shows: a split left and joined again on another edge must take the new edge.
void rejoinOnNewEdge() {
  SessionList list;
  SplitTrees trees;
  const SplitTrees::Room room{.area = {.width = 1200, .height = 800}, .gap = 8, .minWidth = 200.0F};
  const auto splitOf = [&list](std::uint64_t id) { return list.splitOf(id); };
  list.apply(Open{1, SessionKind::Shell, "s", "~"});
  list.apply(Open{2, SessionKind::Shell, "s", "~"});
  list.apply(Show{1});
  trees.pendJoin({.target = 1, .joining = 2, .edge = andromeda::tiling::EdgeRight});
  list.apply(Join{1, 2, false});
  CHECK(trees.sync(splitOf, list.visible(), room) != nullptr);
  list.apply(Leave{2});
  list.apply(Show{1});
  trees.pendJoin({.target = 1, .joining = 2, .edge = andromeda::tiling::EdgeBottom});
  list.apply(Join{1, 2, false});
  DwindleTree* own = trees.sync(splitOf, list.visible(), room);
  CHECK(own != nullptr);
  if (own != nullptr) {
    const auto tiles = own->arrange(room.area, room.gap, true);
    const auto at = [&tiles](std::uint64_t key) { return std::ranges::find(tiles, key, &Tile::key)->box; };
    CHECK(at(2).y > at(1).y && at(2).x == at(1).x);
  }
}

// A pane closed beside a subtree comes back with its old shape: [1 | [2 / 3]], close 1, reopen as 4 left of 2.
void reopenBesideSubtree() {
  SessionList list;
  SplitTrees trees;
  const SplitTrees::Room room{.area = {.width = 1200, .height = 800}, .gap = 8, .minWidth = 200.0F};
  const auto splitOf = [&list](std::uint64_t id) { return list.splitOf(id); };
  for (std::uint64_t id = 1; id <= 4; ++id) list.apply(Open{id, SessionKind::Shell, "s", "~"});
  list.apply(Show{1});
  trees.pendJoin({.target = 1, .joining = 2, .edge = andromeda::tiling::EdgeRight});
  list.apply(Join{1, 2, false});
  trees.sync(splitOf, list.visible(), room);
  trees.pendJoin({.target = 2, .joining = 3, .edge = andromeda::tiling::EdgeBottom});
  list.apply(Join{2, 3, false});
  DwindleTree* own = trees.sync(splitOf, list.visible(), room);
  CHECK(own != nullptr);
  if (own == nullptr) return;
  const auto before = own->arrange(room.area, room.gap, true);
  auto shape = own->shape();
  for (auto& node : shape) {
    if (node.type == DwindleTree::Node::Leaf && node.key == 1) node.key = 4;
  }
  list.apply(Close{1});
  list.apply(Show{2});
  trees.sync(splitOf, list.visible(), room);
  trees.pendJoin({.target = 2, .joining = 4, .edge = andromeda::tiling::EdgeLeft, .shape = shape});
  list.apply(Join{2, 4, true});
  own = trees.sync(splitOf, list.visible(), room);
  CHECK(own != nullptr);
  if (own == nullptr) return;
  const auto after = own->arrange(room.area, room.gap, true);
  const auto at = [](const std::vector<Tile>& tiles, std::uint64_t key) { return std::ranges::find(tiles, key, &Tile::key)->box; };
  const auto was = at(before, 1);
  const auto now = at(after, 4);
  CHECK(now.x == was.x && now.y == was.y && now.width == was.width && now.height == was.height);
}

// A damaged state file with a very deep shape loads without the shape; it must not exhaust the stack.
void deepShapeLoads() {
  nlohmann::json shape = nlohmann::json::array();
  for (int i = 0; i < 1000000; ++i) shape.push_back({2U, 0.5, false, 0U});
  shape.push_back({0U, 0.5, false, 1U});
  shape.push_back({0U, 0.5, false, 2U});
  nlohmann::json window = nlohmann::json::object();
  window["sessions"] = nlohmann::json::array({nlohmann::json::object({{"cwd", "/"}}), nlohmann::json::object({{"cwd", "/"}})});
  window["splits"] = nlohmann::json::array();
  window["splits"].push_back(nlohmann::json::array({0U, 1U}));
  window["shapes"] = nlohmann::json::array();
  window["shapes"].push_back(std::move(shape));
  nlohmann::json state = nlohmann::json::array();
  state.push_back(std::move(window));
  const auto loaded = windowsFromJson(state);
  CHECK(loaded.size() == 1 && loaded[0].splits.size() == 1 && !loaded[0].splits[0].shape);
}

TEST_MAIN(split_trees) {
  rejoinOnNewEdge();
  reopenBesideSubtree();
  deepShapeLoads();
  for (seed = 1; seed <= 300; ++seed) {
    std::mt19937 rng(seed);
    SessionList list;
    SplitTrees trees;
    for (step = 0; step < 300; ++step) {
      const SessionListEvent event = randomEvent(rng);
      const auto* join = std::get_if<Join>(&event);
      const auto edge = static_cast<std::uint32_t>(1U << std::uniform_int_distribution<int>(0, 3)(rng));
      const bool dropped = join != nullptr && std::uniform_int_distribution<int>(0, 1)(rng) == 0;
      // A drop joins the session the window shows.
      // A menu split (edge 0) lets the tree pick the side.
      if (join != nullptr && list.shown() && list.splitOf(join->joining) == nullptr) {
        trees.pendJoin({.target = join->target, .joining = join->joining, .edge = dropped ? edge : 0U});
      }
      const SplitTrees::Room room{.area = {.width = 1200, .height = 800}, .gap = 8, .minWidth = 200.0F};
      const auto splitOf = [&list](std::uint64_t id) { return list.splitOf(id); };
      const auto* swap = std::get_if<Swap>(&event);
      // Where both panes of a swap sit before it, when the window shows their split.
      std::optional<std::pair<andromeda::tiling::TileBox, andromeda::tiling::TileBox>> before;
      if (DwindleTree* shown = swap != nullptr ? trees.sync(splitOf, list.visible(), room) : nullptr;
          shown != nullptr && shown->find(swap->a) != nullptr && shown->find(swap->b) != nullptr && swap->a != swap->b) {
        const auto tiles = shown->arrange(room.area, room.gap, true);
        const auto at = [&tiles](std::uint64_t key) { return std::ranges::find(tiles, key, &Tile::key)->box; };
        before = std::pair{at(swap->a), at(swap->b)};
      }
      const bool accepted = list.apply(event) != ApplyResult::Rejected;
      if (swap != nullptr && accepted) {
        trees.swap(swap->a, swap->b);
      }
      const auto split = list.visible();
      DwindleTree* own = trees.sync(splitOf, split, room);
      checkInvariants(list, trees, own, split);
      if (own == nullptr) {
        continue;
      }
      // The tiles cover the area without overlap, one per session.
      const std::vector<Tile> tiles = own->arrange({.width = 1200, .height = 800}, 8, true);
      CHECK(tiles.size() == split.size());
      for (std::size_t i = 0; i < tiles.size(); ++i) {
        CHECK(tiles[i].box.width > 0 && tiles[i].box.height > 0);
        for (std::size_t k = i + 1; k < tiles.size(); ++k) {
          const auto& a = tiles[i].box;
          const auto& b = tiles[k].box;
          CHECK(a.x + a.width <= b.x || b.x + b.width <= a.x || a.y + a.height <= b.y || b.y + b.height <= a.y);
        }
      }
      // A menu split goes beside its target when both halves keep the minimum width.
      if (join != nullptr && !dropped && accepted) {
        const auto at = [&tiles](std::uint64_t key) { return std::ranges::find(tiles, key, &Tile::key)->box; };
        const auto t = at(join->target);
        const auto j = at(join->joining);
        const int whole = std::max(j.x + j.width - t.x, std::max(t.width, j.width));
        if (static_cast<float>(whole - room.gap) / 2.0F >= room.minWidth) {
          CHECK(j.y == t.y && j.x > t.x);
        } else {
          CHECK(j.x == t.x && j.y > t.y);
        }
      }
      // A swap of two shown panes trades their tiles exactly.
      if (before && accepted) {
        const auto at = [&tiles](std::uint64_t key) { return std::ranges::find(tiles, key, &Tile::key)->box; };
        const auto same = [](const andromeda::tiling::TileBox& x, const andromeda::tiling::TileBox& y) {
          return x.x == y.x && x.y == y.y && x.width == y.width && x.height == y.height;
        };
        CHECK(same(at(swap->a), before->second) && same(at(swap->b), before->first));
      }
      CHECK(!(before && !accepted));
      // A dropped session lands on the edge of its target it was dropped on.
      if (dropped && accepted) {
        const auto at = [&tiles](std::uint64_t key) { return std::ranges::find(tiles, key, &Tile::key)->box; };
        const auto t = at(join->target);
        const auto j = at(join->joining);
        if (edge == andromeda::tiling::EdgeLeft) CHECK(j.x < t.x);
        if (edge == andromeda::tiling::EdgeRight) CHECK(j.x > t.x);
        if (edge == andromeda::tiling::EdgeTop) CHECK(j.y < t.y);
        if (edge == andromeda::tiling::EdgeBottom) CHECK(j.y > t.y);
      }
      // With a dragged divider: its ratio comes back too.
      const double ratio = std::exchange(own->root()->ratio, std::uniform_real_distribution<double>(0.2, 0.8)(rng));
      checkRestart(list, trees, *own, room);
      own->root()->ratio = ratio;
    }
  }
  if (failures == 0) {
    std::puts("split_trees: ok");
  }
  return failures == 0 ? 0 : 1;
}
