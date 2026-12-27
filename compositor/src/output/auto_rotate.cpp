#include "output/auto_rotate.h"

namespace andromeda {

  std::optional<int> uprightTransform(PanelEdgeUp edge) {
    switch (edge) {
    case PanelEdgeUp::Unknown:
      return std::nullopt;
    case PanelEdgeUp::Top:
      return 0;
    case PanelEdgeUp::Left:
      return 1;
    case PanelEdgeUp::Bottom:
      return 2;
    case PanelEdgeUp::Right:
      return 3;
    }
    return std::nullopt;
  }

  PanelTurn panelTurn(const AutoRotateState& state) {
    using Kind = PanelTurn::Kind;
    if (state.mode == AutoRotate::Never || (state.mode == AutoRotate::Tablet && !state.tablet)) {
      return {.kind = Kind::Chosen};
    }
    if (state.locked) {
      return {.kind = Kind::Turned, .transform = *state.locked};
    }
    const std::optional<int> upright = uprightTransform(state.edge);
    if (!upright) {
      return {.kind = Kind::Kept};
    }
    if (state.dismissed == state.edge) {
      return {.kind = Kind::Chosen};
    }
    return {.kind = Kind::Turned, .transform = *upright};
  }

  std::array<int, 2>
  shiftBesideTurn(std::array<int, 2> panel, PanelSize before, PanelSize after, std::array<int, 2> position) {
    return {
        position[0] >= panel[0] + before.width ? after.width - before.width : 0,
        position[1] >= panel[1] + before.height ? after.height - before.height : 0,
    };
  }

} // namespace andromeda
