#include "bar/hiding_bar_region.h"
#include "compositors/compositor_platform.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "shell/bar/bar.h"
#include "shell/bar/bar_instance.h"
#include "shell/bar/bar_internal.h"
#include "util/chrome_hiding.h"
#include "shell/chrome_edges.h"
#include "shell/chrome_windows.h"
#include "render/animation/motion_service.h"
#include "shell/panel/panel_manager.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <utility>

using namespace bar_detail;

namespace {

  constexpr Logger kLog("bar");

  // How far past its ends an island still answers the pointer.
  constexpr float kLaneReach = 12.0F;

  bool isVertical(const BarConfig& cfg) { return cfg.position == "left" || cfg.position == "right"; }

  std::size_t pieceCount(const BarInstance& instance) {
    return barHidesByIsland(instance.barConfig) ? instance.pieces.size() : 1;
  }

  void logMove(const BarInstance& instance, std::size_t i) {
    const auto& piece = instance.pieces[i];
    kLog.debug(
        "bar island {} {} covered={} pointer={} peeking={}", i, piece.wanted ? "comes" : "leaves", piece.covered,
        instance.pointerInside || instance.pointerClock != nullptr, instance.look.holds(false)
    );
  }

  bool laneContains(const BarInstance& instance, std::size_t lane, float x, float y) {
    const shell::ChromeRect& rest = instance.pieces[lane].rest;
    const bool vertical = isVertical(instance.barConfig);
    const float at = vertical ? y : x;
    const float start = vertical ? rest.y : rest.x;
    const float extent = vertical ? rest.height : rest.width;
    return extent > 0.0F && at >= start - kLaneReach && at < start + extent + kLaneReach;
  }

  // The lane whose middle is nearest to a point on the bar's main axis.
  std::size_t nearestLane(const BarInstance& instance, float at) {
    const bool vertical = isVertical(instance.barConfig);
    std::size_t best = 0;
    float bestDistance = -1.0F;
    for (std::size_t lane = 0; lane < instance.pieces.size(); ++lane) {
      const shell::ChromeRect& rest = instance.pieces[lane].rest;
      const float extent = vertical ? rest.height : rest.width;
      if (extent <= 0.0F) {
        continue;
      }
      const float distance = std::abs(at - ((vertical ? rest.y : rest.x) + extent * 0.5F));
      if (bestDistance < 0.0F || distance < bestDistance) {
        best = lane;
        bestDistance = distance;
      }
    }
    return best;
  }

} // namespace

bool Bar::pieceHeld(const BarInstance& instance, std::size_t piece) const {
  if (instance.keyboardHeld) {
    return true;
  }
  const bool panel = m_autoHideSuppressionCallback != nullptr && m_autoHideSuppressionCallback(instance);
  if (instance.attachedPopupCount == 0 && !panel) {
    return false;
  }
  if (!barHidesByIsland(instance.barConfig)) {
    return true;
  }
  const bool vertical = isVertical(instance.barConfig);
  if (panel && instance.attachedPanelGeometry.has_value()) {
    const auto& g = *instance.attachedPanelGeometry;
    return nearestLane(instance, vertical ? g.y + g.height * 0.5F : g.x + g.width * 0.5F) == piece;
  }
  return nearestLane(instance, vertical ? instance.lastPointerSy : instance.lastPointerSx) == piece;
}

void Bar::readCoveredPieces(BarInstance& instance) {
  const bool wanted = instance.barConfig.hide == shell::ChromeHiding::WhenCovered && m_platform != nullptr;
  const auto* output = wanted ? m_platform->findOutputByWl(instance.output) : nullptr;
  if (output == nullptr || !output->hasUsableGeometry()) {
    for (auto& piece : instance.pieces) {
      piece.covered = false;
    }
    return;
  }
  const auto windows = shell::chromeWindowRects(*m_platform, instance.output);
  const auto [originX, originY] = surfaceOriginForOutputLocal(instance, *output);
  for (std::size_t i = 0; i < pieceCount(instance); ++i) {
    shell::ChromeRect rest = instance.pieces[i].rest;
    rest.x += static_cast<float>(originX);
    rest.y += static_cast<float>(originY);
    instance.pieces[i].covered = shell::chromeCovered(rest, windows);
  }
}

bool Bar::pointerOnClock(const BarInstance& instance) const {
  return instance.pointerClock != nullptr && m_platform != nullptr && m_platform->hasPointerPosition()
      && m_platform->lastPointerSurface() == instance.pointerClock;
}

void Bar::onClockPointer(const shell::PointerOnBar& pointer) {
  for (const auto& instance : m_instances) {
    if (instance->output != pointer.output || !instance->barConfig.enabled
        || shell::edgeOf(instance->barConfig) != pointer.edge) {
      continue;
    }
    if (pointer.event == shell::BarPointer::Leave) {
      instance->pointerClock = nullptr;
      scheduleHiding();
    } else if (std::exchange(instance->pointerClock, pointer.surface) != pointer.surface) {
      updateHiding(*instance);
    }
  }
  if (m_pointerCallback) {
    m_pointerCallback(pointer);
  }
}

void Bar::scheduleHiding() {
  if (std::exchange(m_hidingQueued, true)) {
    return;
  }
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    m_hidingQueued = false;
    updateHiding();
  });
}

bool Bar::pieceWanted(const BarInstance& instance, std::size_t piece) const {
  if (instance.forcedHidden) {
    return false;
  }
  const auto [x, y] = instance.dragAt.value_or(std::pair(instance.lastPointerSx, instance.lastPointerSy));
  return shell::chromeShown(
      instance.barConfig.hide,
      shell::ChromeHidingFacts{
          .covered = instance.pieces[piece].covered,
          .pointerInside = ((instance.pointerInside || instance.dragAt.has_value())
                            && (!barHidesByIsland(instance.barConfig) || laneContains(instance, piece, x, y)))
              || (pointerOnClock(instance) && (!barHidesByIsland(instance.barConfig) || piece == 1)),
          .held = pieceHeld(instance, piece),
          .overview = m_platform != nullptr && m_platform->hasOverviewState() && m_platform->isOverviewOpen(),
          .peeking = instance.look.holds(instance.pieces[piece].wanted),
      }
  );
}

void Bar::placeHidingPieces(BarInstance& instance) {
  readCoveredPieces(instance);
  for (std::size_t i = 0; i < pieceCount(instance); ++i) {
    auto& piece = instance.pieces[i];
    piece.wanted = pieceWanted(instance, i);
    piece.shown = piece.wanted ? 1.0F : 0.0F;
  }
  if (!barHidesByIsland(instance.barConfig)) {
    instance.hideOpacity = instance.pieces[0].shown;
  }
  syncShownFromPieces(instance);
}

void Bar::syncShownFromPieces(BarInstance& instance) {
  if (!barHidesByIsland(instance.barConfig)) {
    return;
  }
  instance.hideOpacity = std::ranges::max(instance.pieces, {}, &BarInstance::HidingPiece::shown).shown;
}

void Bar::updateHiding(BarInstance& instance) {
  if (!barSupportsSlideBehavior(instance.barConfig) || instance.surface == nullptr || instance.slideRoot == nullptr) {
    return;
  }
  readCoveredPieces(instance);
  if (!barHidesByIsland(instance.barConfig)) {
    const bool wanted = pieceWanted(instance, 0);
    if (wanted != instance.pieces[0].wanted) {
      instance.pieces[0].wanted = wanted;
      logMove(instance, 0);
      wanted ? revealAutoHideBar(instance) : startHideFadeOut(instance);
    }
    return;
  }
  bool changed = false;
  for (std::size_t i = 0; i < instance.pieces.size(); ++i) {
    auto& piece = instance.pieces[i];
    const bool wanted = pieceWanted(instance, i);
    if (wanted == piece.wanted) {
      continue;
    }
    piece.wanted = wanted;
    logMove(instance, i);
    changed = true;
    autoLayerMotionStarted(instance);
    piece.anim = instance.animations.driveReveal(
        piece.anim, piece.shown, wanted, Style::spring(wanted ? Tokens::springMove : Tokens::springClose),
        static_cast<float>(instance.barConfig.thickness),
        [this, inst = &instance, i](float v) {
          inst->pieces[i].shown = v;
          syncShownFromPieces(*inst);
          layoutBarIslands(*inst, isVertical(inst->barConfig));
          syncBarSurfaceChrome(*inst);
          inst->surface->requestRedraw();
        },
        [this, inst = &instance, i] {
          inst->pieces[i].anim = 0;
          islandsSettled(*inst);
        },
        instance.slideRoot
    );
  }
  if (changed) {
    syncBarAutoHideInputRegion(instance);
    instance.surface->requestRedraw();
  }
}

std::pair<float, float> Bar::pointAtRest(const BarInstance& instance, float x, float y) {
  if (!barHidesByIsland(instance.barConfig)) {
    return {x, y};
  }
  for (std::size_t lane = 0; lane < instance.pieces.size(); ++lane) {
    const auto& piece = instance.pieces[lane];
    if (piece.anim != 0 && piece.wanted && laneContains(instance, lane, x, y)) {
      const float away = MotionService::instance().reveal(piece.shown).away;
      return {x + instance.slideHiddenDx * away, y + instance.slideHiddenDy * away};
    }
  }
  return {x, y};
}

void Bar::islandsSettled(BarInstance& instance) {
  if (std::ranges::any_of(instance.pieces, [](const auto& piece) { return piece.anim != 0; })) {
    return;
  }
  if (instance.pointerInside && m_platform != nullptr) {
    // The islands moved, not the pointer: what it points at now gets its hover.
    instance.inputDispatcher.pointerEnter(
        instance.lastPointerSx, instance.lastPointerSy, m_platform->lastInputSerial()
    );
  }
  syncBarAutoHideInputRegion(instance);
  finishAutoLayerTransition(instance);
  PanelManager::instance().onAttachedBarRevealSettled(instance.output, instance.barConfig.name);
}

void Bar::updateHiding() {
  if (m_platform == nullptr || m_overlayDisplaySuppressed) {
    return;
  }
  for (const auto& instance : m_instances) {
    if (instance != nullptr && instance->barConfig.enabled) {
      updateHiding(*instance);
    }
  }
}

std::vector<InputRect> Bar::hidingInputRegion(const BarInstance& instance, int surfW, int surfH) const {
  if (surfW <= 0 || surfH <= 0) {
    return {};
  }
  const auto region = [&](const BarInstance::HidingPiece& piece, bool open, int start, int extent) {
    return hidingBarPieceRegion(instance.barConfig.position, piece.rest, open, start, extent, surfW, surfH);
  };
  const bool vertical = isVertical(instance.barConfig);
  if (!barHidesByIsland(instance.barConfig)) {
    return {region(instance.pieces[0], instance.pieces[0].wanted, 0, vertical ? surfH : surfW)};
  }
  std::vector<InputRect> rects;
  for (std::size_t lane = 0; lane < instance.pieces.size(); ++lane) {
    const auto& piece = instance.pieces[lane];
    const float extent = vertical ? piece.rest.height : piece.rest.width;
    if (extent <= 0.0F) {
      continue;
    }
    const int total = vertical ? surfH : surfW;
    const int start = std::clamp(static_cast<int>(std::floor((vertical ? piece.rest.y : piece.rest.x) - kLaneReach)), 0, total);
    const int end = std::clamp(static_cast<int>(std::ceil((vertical ? piece.rest.y : piece.rest.x) + extent + kLaneReach)), start, total);
    // The clock's surface is above the bar's and takes its own clicks; what is around it keeps it shown.
    rects.push_back(region(piece, piece.wanted, start, end - start));
  }
  return rects;
}

void Bar::revealAutoHideForAttachedPanel(wl_output* output, std::string_view barName) {
  BarInstance* instance = instanceForBar(output, barName);
  if (instance == nullptr) {
    return;
  }
  updateHiding(*instance);
  if (barSettledShown(*instance)) {
    PanelManager::instance().onAttachedBarRevealSettled(instance->output, instance->barConfig.name);
  }
}

bool Bar::barSettledShown(const BarInstance& instance) noexcept {
  constexpr float kSettledThreshold = 0.999F;
  if (!barHidesByIsland(instance.barConfig)) {
    return !instance.compositorSliding && instance.hideOpacity >= kSettledThreshold;
  }
  return std::ranges::any_of(instance.pieces, &BarInstance::HidingPiece::wanted)
      && std::ranges::all_of(instance.pieces, [](const auto& p) { return !p.wanted || p.shown >= kSettledThreshold; });
}
