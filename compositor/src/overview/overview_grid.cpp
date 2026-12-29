#include "core/render_device.h"
#include "overview/overview_internal.h"
#include "settings/appearance_settings.h"

namespace andromeda {

  using namespace ovimpl;

  // -: grid style

  namespace {
    // How long the pointer rests on a desktop before it enlarges: the first one, the next one while one is enlarged, and
    // off every desktop before the enlarged one shrinks. A sweep across the grid enlarges nothing on its way.
    constexpr int kGridFirstDwellMs = 90;
    constexpr int kGridNextDwellMs = 30;
    constexpr int kGridLeaveDwellMs = 60;
    // The dim over every desktop but the enlarged one.
    constexpr double kGridDim = 0.4;
  } // namespace

  double Overview::gridLift(const OutputState& state, const Workspace* workspace) {
    const auto it = state.gridLifts.find(workspace);
    return it != state.gridLifts.end() ? std::max(0.0, it->second.current()) : 0.0;
  }

  float Overview::gridRecede(const OutputState& state, const Workspace* workspace) {
    const double dim = std::clamp(state.gridDimLevel.current(), 0.0, 1.0);
    return static_cast<float>(1.0 - dim * (1.0 - std::clamp(gridLift(state, workspace), 0.0, 1.0)));
  }

  float Overview::gridUncovered(const OutputState& state, const ov::Rect& tile, const Workspace* owner) {
    const WorkspaceGroup* group = state.output->workspaceGroup();
    double cover = 0.0;
    for (const ov::Card& card : state.placement.cards) {
      const Workspace* workspace = group != nullptr ? group->workspaceAt(card.workspace) : nullptr;
      const double lift = workspace != owner ? gridLift(state, workspace) : 0.0;
      if (lift <= cover) {
        continue;
      }
      const ov::Rect big = ov::gridEnlarged(state.placedInput, card.rect);
      if (big.x < tile.x + tile.w && tile.x < big.x + big.w && big.y < tile.y + tile.h && tile.y < big.y + big.h) {
        cover = lift;
      }
    }
    return static_cast<float>(1.0 - std::min(cover, 1.0));
  }

  std::optional<size_t> Overview::gridDesktopAt(const OutputState& state, double lx, double ly, GridHit hit) {
    if (!boxContains(state.outputBox, lx, ly)) {
      return std::nullopt;
    }
    const double x = lx - state.outputBox.x;
    const double y = ly - state.outputBox.y;
    const auto holds = [x, y](const ov::Rect& r) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; };
    // The enlarged desktop owns everything it is drawn over: its windows lie over its neighbours' slots, and a press or
    // a hover there is meant for them, not for the desktop hidden underneath. It owns the rect it has grown to so far,
    // so a desktop that only starts to grow still leaves its neighbours in reach. The pointer leaving it is what hands
    // the grid back to the slots.
    if (state.gridTarget != nullptr) {
      // The pointer over a covered + shrinks what covers it; until the + shows, a press belongs to the desktop drawn
      // there.
      if (state.placement.plus.has_value() && holds(*state.placement.plus)
          && (hit == GridHit::Hover || gridUncovered(state, *state.placement.plus, nullptr) > ov::kPlusHitAlpha)) {
        return std::nullopt;
      }
      const WorkspaceGroup* group = state.output->workspaceGroup();
      const double lift = std::clamp(gridLift(state, state.gridTarget), 0.0, 1.0);
      for (const ov::Card& card : state.placement.cards) {
        if (group != nullptr
            && group->workspaceAt(card.workspace) == state.gridTarget
            && holds(ov::lerpRect(card.rect, ov::gridEnlarged(state.placedInput, card.rect), lift))) {
          return card.workspace;
        }
      }
    }
    for (const ov::Card& card : state.placement.cards) {
      if (holds(card.rect)) {
        return card.workspace;
      }
    }
    return std::nullopt;
  }

  void Overview::cancelGridDwell() {
    m_gridOutput = nullptr;
    m_gridPending = nullptr;
    if (m_gridTimer != nullptr) {
      wl_event_source_timer_update(m_gridTimer, 0);
    }
  }

  void Overview::setGridTarget(OutputState& state, const Workspace* target, const Tokens::Spring& spring) {
    if (state.gridTarget == target) {
      return;
    }
    state.gridTarget = target;
    if (target != nullptr) {
      state.gridLifts.try_emplace(target, 0.0);
    }
    const auto steer = [](AnimatedValue& value, double to, const Tokens::Spring& by) {
      if (appearanceSettings().reduceMotion) {
        value.snap(to);
      } else {
        drive(value, to, by);
      }
    };
    for (auto& [workspace, lift] : state.gridLifts) {
      steer(lift, workspace == target ? 1.0 : 0.0, spring);
    }
    steer(state.gridDimLevel, target != nullptr ? 1.0 : 0.0, target != nullptr ? Tokens::springFade : Tokens::springFadeOut);
    m_cardPresentationDirty = true;
    state.output->requestFrame();
  }

  void Overview::endGridLift(const Tokens::Spring& spring) {
    cancelGridDwell();
    for (const auto& state : m_outputs) {
      setGridTarget(*state, nullptr, spring);
    }
  }

  void Overview::hoverGrid(double lx, double ly) {
    if (!interactive() || m_targetProgress < 1.0 || m_rename.has_value() || m_menu.has_value() || m_windowMenu.has_value()) {
      return;
    }
    OutputState* under = nullptr;
    const Workspace* want = nullptr;
    for (const auto& state : m_outputs) {
      if (state->placedStyle != ov::Style::Grid) {
        continue;
      }
      if (!boxContains(state->outputBox, lx, ly)) {
        setGridTarget(*state, nullptr);
        continue;
      }
      under = state.get();
      const WorkspaceGroup* group = state->output->workspaceGroup();
      const std::optional<size_t> index = gridDesktopAt(*state, lx, ly, GridHit::Hover);
      want = index.has_value() && group != nullptr ? group->workspaceAt(*index) : nullptr;
    }
    if (under == nullptr || want == under->gridTarget) {
      cancelGridDwell();
      return;
    }
    if (m_gridOutput.get() == under->output && m_gridPending == want) {
      return;
    }
    m_gridOutput = under->output;
    m_gridPending = want;
    if (m_gridTimer == nullptr) {
      m_gridTimer =
          wl_event_loop_add_timer(wl_display_get_event_loop(m_context.model.device.display()), onGridTimer, this);
    }
    wl_event_source_timer_update(
        m_gridTimer,
        want == nullptr ? kGridLeaveDwellMs : (under->gridTarget != nullptr ? kGridNextDwellMs : kGridFirstDwellMs)
    );
  }

  int Overview::onGridTimer(void* data) {
    auto* self = static_cast<Overview*>(data);
    OutputState* state = self->m_gridOutput ? self->stateFor(self->m_gridOutput.get()) : nullptr;
    const Workspace* target = self->m_gridPending;
    self->cancelGridDwell();
    if (state == nullptr || !self->interactive() || state->placedStyle != ov::Style::Grid || self->dragCard() != nullptr) {
      return 0;
    }
    if (target == nullptr || gridIndexOf(*state, target).has_value()) {
      self->setGridTarget(*state, target);
    }
    return 0;
  }

  std::optional<size_t> Overview::gridIndexOf(const OutputState& state, const Workspace* workspace) {
    const WorkspaceGroup* group = state.output->workspaceGroup();
    for (size_t index = 0; group != nullptr && index < group->workspaceCount(); ++index) {
      if (group->workspaceAt(index) == workspace) {
        return index;
      }
    }
    return std::nullopt;
  }

  void Overview::pruneGrid(OutputState& state) {
    if (m_gridPending != nullptr && m_gridOutput.get() == state.output && !gridIndexOf(state, m_gridPending).has_value()) {
      cancelGridDwell();
    }
    if (state.gridTarget != nullptr && !gridIndexOf(state, state.gridTarget).has_value()) {
      setGridTarget(state, nullptr);
    }
    std::erase_if(state.gridLifts, [&state](const auto& entry) { return !gridIndexOf(state, entry.first).has_value(); });
    if (state.entrance != nullptr && !gridIndexOf(state, state.entrance).has_value()) {
      state.entrance = nullptr;
    }
  }

  bool Overview::tickGrid(OutputState& state, double nowMsec) {
    bool ticked = false;
    const auto tick = [&](AnimatedValue& value, double pixelsPerUnit) {
      if (value.tick(nowMsec)) {
        ticked = true;
        if (value.animating() && value.curve().easing == Easing::Spring) {
          static_cast<void>(value.finishSpringTail(pixelsPerUnit));
        }
      }
    };
    for (auto& [workspace, lift] : state.gridLifts) {
      tick(lift, motionPixelsPerUnit(true));
    }
    tick(state.gridDimLevel, 255.0);
    return ticked;
  }

  bool Overview::gridAnimating(const OutputState& state) {
    return state.gridDimLevel.animating()
        || std::ranges::any_of(state.gridLifts, [](const auto& entry) { return entry.second.animating(); });
  }

  void Overview::returnGridNodes(OutputState& state, std::span<wlr_scene_node* const> keep) {
    const auto leaves = [&](const wlr_scene_tree* tree) {
      return tree != nullptr
          && tree->node.parent == state.gridTree
          && std::ranges::find(keep, &tree->node) == keep.end();
    };
    for (const WorkspaceBackground& background : state.workspaceBackgrounds) {
      if (leaves(background.tree)) {
        wlr_scene_node_reparent(&background.tree->node, state.tree);
        wlr_scene_node_place_above(&background.tree->node, &state.backgroundTint->node);
      }
    }
    for (const auto& card : state.cards) {
      if (leaves(card->tree)) {
        wlr_scene_node_reparent(&card->tree->node, state.tree);
      }
      if (leaves(card->shadowTree)) {
        wlr_scene_node_reparent(&card->shadowTree->node, state.tileShadows);
      }
    }
  }

  void Overview::layoutGridOrder(OutputState& state) {
    // A desktop at rest in its slot has no place here.
    std::erase_if(state.gridLifts, [&state](const auto& entry) {
      return entry.first != state.gridTarget && !entry.second.animating() && entry.second.current() <= 0.0;
    });
    std::vector<size_t> raised; // bottom to top
    const auto add = [&](const Workspace* workspace) {
      if (const auto index = workspace != nullptr ? gridIndexOf(state, workspace) : std::nullopt) {
        std::erase(raised, *index);
        raised.push_back(*index);
      }
    };
    const WorkspaceGroup* group = state.output->workspaceGroup();
    for (size_t index = 0; group != nullptr && index < group->workspaceCount(); ++index) {
      if (gridLift(state, group->workspaceAt(index)) > 0.0) {
        raised.push_back(index);
      }
    }
    // The desktop that grows from, or back to, the whole screen passes in front of the others.
    if (!openSettled()) {
      add(state.entrance);
    }
    add(state.gridTarget);

    std::vector<wlr_scene_node*> nodes;
    for (const size_t index : raised) {
      if (index < state.workspaceBackgrounds.size() && state.workspaceBackgrounds[index].tree != nullptr) {
        nodes.push_back(&state.workspaceBackgrounds[index].tree->node);
      }
      // The pooled shadows of its tiles lie on its background, below every one of its windows.
      for (const auto& card : state.cards) {
        if (card->workspaceIndex == index && card->shadowTree != nullptr && card->shadowTree->node.parent != card->tree
            && card.get() != dragCard()) {
          nodes.push_back(&card->shadowTree->node);
        }
      }
      for (const auto& card : state.cards) {
        if (card->workspaceIndex == index && card->tree != nullptr && card.get() != dragCard()) {
          nodes.push_back(&card->tree->node);
        }
      }
    }
    if (state.gridTree == nullptr) {
      if (nodes.empty()) {
        return;
      }
      state.gridTree = wlr_scene_tree_create(state.tree);
      if (state.gridTree == nullptr) {
        return;
      }
      const std::array<float, 4> clear{};
      state.gridDim = wlr_scene_rect_create(state.gridTree, 1, 1, clear.data());
    }
    const bool inPlace = nodes == state.gridNodes
        && std::ranges::all_of(nodes, [&](const wlr_scene_node* node) { return node->parent == state.gridTree; });
    if (!inPlace) {
      returnGridNodes(state, nodes);
      for (wlr_scene_node* node : nodes) {
        if (node->parent != state.gridTree) {
          wlr_scene_node_reparent(node, state.gridTree);
        }
        wlr_scene_node_raise_to_top(node);
      }
      state.gridNodes = std::move(nodes);
    }
    if (state.gridDim != nullptr) {
      const double dim = kGridDim
          * std::clamp(state.gridDimLevel.current(), 0.0, 1.0)
          * std::clamp(m_progress, 0.0, 1.0);
      wlr_scene_node_set_enabled(&state.gridDim->node, dim > 0.001);
      wlr_scene_node_set_position(&state.gridDim->node, state.outputBox.x, state.outputBox.y);
      wlr_scene_rect_set_size(state.gridDim, state.outputBox.width, state.outputBox.height);
      const std::array<float, 4> color{0.0F, 0.0F, 0.0F, static_cast<float>(dim)};
      wlr_scene_rect_set_color(state.gridDim, color.data());
    }
  }

  void Overview::releaseGrid(OutputState& state) {
    if (m_gridOutput.get() == state.output) {
      cancelGridDwell();
    }
    state.gridTarget = nullptr;
    state.gridLifts.clear();
    state.gridDimLevel.snap(0.0);
    state.gridNodes.clear();
    if (state.gridTree != nullptr) {
      returnGridNodes(state, {});
      wlr_scene_node_destroy(&state.gridTree->node);
      state.gridTree = nullptr;
      state.gridDim = nullptr;
    }
  }

  Overview::OutputState* Overview::gridKeyState() {
    const Workspace* workspace = preferredWorkspace();
    OutputState* state = stateForWorkspace(workspace);
    return state != nullptr && state->placedStyle == ov::Style::Grid ? state : nullptr;
  }

  bool Overview::stepGrid(OutputState& state, int dx, int dy) {
    WorkspaceGroup* group = state.output->workspaceGroup();
    if (group == nullptr || group->active() == nullptr) {
      return true;
    }
    const std::optional<size_t> next = ov::gridStep(state.placement, group->active()->index(), dx, dy);
    if (next.has_value() && *next < group->workspaceCount()) {
      group->select(group->workspaceAt(*next));
    }
    // At an end the desktop the key acts on still shows large.
    cancelGridDwell();
    setGridTarget(state, group->active());
    return true;
  }

} // namespace andromeda
