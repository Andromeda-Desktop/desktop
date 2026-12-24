#include "shell/osd/osd_overlay.h"

#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "config/config_types.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/ui_phase.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"
#include "render/animation/motion_service.h"
#include "render/core/renderer.h"
#include "render/render_context.h"
#include "render/scene/node.h"
#include "platform/input_events.h"
#include "shell/bar/center_island_space.h"
#include "shell/osd/toast_overlay.h"
#include "shell/surface/edge_inset.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/surface.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <regex>
#include <utility>
#include <nlohmann/json.hpp>

namespace {

  constexpr Logger kLog("osd");

  [[nodiscard]] float osdUiScale(const ConfigService* config) {
    if (config == nullptr) {
      return 1.0F;
    }
    const auto& accessibility = config->config().accessibility;
    return std::max(0.1F, accessibility.uiScale);
  }

  [[nodiscard]] float osdBackgroundOpacity(const ConfigService* config) {
    if (config == nullptr) {
      return 0.97F;
    }
    constexpr float kOsdBackgroundOpacity = 0.70F;
    return Style::glassTint(glass::Kind::Shape, kOsdBackgroundOpacity);
  }

  [[nodiscard]] ColorSpec osdBorderColor(const ConfigService*) {
    return colorSpecFromRole(ColorRole::Stroke);
  }

  [[nodiscard]] float osdBorderWidth(const ConfigService* config, float scale) {
    if (config == nullptr) {
      return Style::borderWidth * scale;
    }
    return config->config().shell.borders ? Style::borderWidth * scale : 0.0F;
  }

  [[nodiscard]] bool isVerticalOrientation(const std::string& orientation) { return orientation == "vertical"; }

  [[nodiscard]] std::string effectiveOsdOrientation(const OsdContent& content, const std::string& configOrientation) {
    if (!content.showProgress) {
      return "horizontal";
    }
    return configOrientation.empty() ? "horizontal" : configOrientation;
  }

  [[nodiscard]] std::string effectiveOsdPosition(
      const std::string& effectiveOrientation, const std::string& horizontalPosition,
      const std::string& verticalPosition
  ) {
    if (isVerticalOrientation(effectiveOrientation)) {
      return verticalPosition.empty() ? "top_center" : verticalPosition;
    }
    return horizontalPosition.empty() ? "top_center" : horizontalPosition;
  }

  // The same capsule as the center-island OSD face (rulebook 9.2), for outputs without a center island.
  [[nodiscard]] float horizontalCardLength(float s) { return Tokens::componentIslandCenterOsdWidth * s; }

  [[nodiscard]] float cardWidth(float s, const std::string& orientation) {
    if (isVerticalOrientation(orientation)) {
      return (Style::controlHeight + Style::spaceLg + Style::spaceMd) * s;
    }
    return horizontalCardLength(s);
  }

  [[nodiscard]] float cardHeight(float s, const std::string& orientation, bool showProgress) {
    if (isVerticalOrientation(orientation)) {
      if (!showProgress) {
        return (Style::controlHeight * 2 + Style::spaceLg + Style::spaceSm) * s;
      }
      return horizontalCardLength(s);
    }
    return Tokens::componentIslandCenterOsdHeight * s;
  }

  [[nodiscard]] std::uint32_t osdSurfaceWidth(float s, const std::string& orientation, float innerPadX) {
    const float w = cardWidth(s, orientation) + innerPadX * 2.0F;
    return static_cast<std::uint32_t>(std::max(1, static_cast<int>(std::ceil(w))));
  }

  [[nodiscard]] std::uint32_t osdSurfaceHeight(float s, const std::string& orientation, bool showProgress) {
    const float h = cardHeight(s, orientation, showProgress) + Style::spaceLg * s;
    return static_cast<std::uint32_t>(std::max(1, static_cast<int>(std::ceil(h))));
  }

  [[nodiscard]] float glyphSize(float s) { return Tokens::componentIslandIcon * s; }

  [[nodiscard]] float valueFontSize(float s) { return Tokens::typeCaption.size * s; }

  [[nodiscard]] float progressHeight(float s) { return Tokens::spaceP4 * s; }

  [[nodiscard]] float verticalProgressWidth(float s) { return progressHeight(s) * 1.75F; }

  [[nodiscard]] float cardPadding(float s) { return Tokens::spaceP12 * s; }

  [[nodiscard]] float innerGap(float s) { return Tokens::spaceP12 * s; }

  [[nodiscard]] float osdCardRadius(float cw, float ch, float /*layoutScale*/) { return std::min(cw, ch) * 0.5F; }

  [[nodiscard]] float osdProgressRadius(float layoutScale) { return progressHeight(layoutScale) * 0.5F; }

  [[nodiscard]] bool isBottomPosition(const std::string& position) { return position.starts_with("bottom_"); }

  [[nodiscard]] bool isCenterPosition(const std::string& position) { return position.starts_with("center_"); }

  float cardBaseX(float surfaceWidth, float cardW) { return (surfaceWidth - cardW) * 0.5F; }

  float cardBaseYForPosition(const std::string& position, float surfaceHeight, float cardH) {
    if (isBottomPosition(position)) {
      return std::max(0.0F, surfaceHeight - cardH);
    }
    if (isCenterPosition(position)) {
      return (surfaceHeight - cardH) * 0.5F;
    }
    return 0.0F;
  }

} // namespace

OsdContent customOsdContent(std::string icon, std::string value, std::optional<double> progress, bool inactive) {
  return OsdContent{
      .kind = OsdKind::Custom,
      .icon = std::move(icon),
      .value = std::move(value),
      .progress = static_cast<float>(std::clamp(progress.value_or(0.0), 0.0, 1.0)),
      .showProgress = progress.has_value(),
      .inactive = inactive,
  };
}

OsdOverlay::OsdOverlay() = default;

OsdOverlay::~OsdOverlay() = default;

void OsdOverlay::initialize(
    WaylandConnection& wayland, CompositorPlatform& platform, ConfigService* config, RenderContext* renderContext
) {
  m_wayland = &wayland;
  m_platform = &platform;
  m_config = config;
  m_renderContext = renderContext;
  m_lastConfiguredEnabled = m_config == nullptr || m_config->config().osd.enabled;
}

void OsdOverlay::registerIpc(IpcService& ipc) {
  ipc.bind(noctalia::cli::msg::osdEnable, [this](const std::string& args) -> std::string {
    if (!noctalia::ipc::splitWords(args).empty()) {
      return "error: osd-enable takes no arguments\n";
    }
    setEnabledOverride(true);
    return "ok\n";
  });
  ipc.bind(noctalia::cli::msg::osdDisable, [this](const std::string& args) -> std::string {
    if (!noctalia::ipc::splitWords(args).empty()) {
      return "error: osd-disable takes no arguments\n";
    }
    setEnabledOverride(false);
    return "ok\n";
  });
  ipc.bind(noctalia::cli::msg::osdToggle, [this](const std::string& args) -> std::string {
    if (!noctalia::ipc::splitWords(args).empty()) {
      return "error: osd-toggle takes no arguments\n";
    }
    setEnabledOverride(!isEnabled());
    return isEnabled() ? "on\n" : "off\n";
  });
  ipc.bind(noctalia::cli::msg::osdUndo, [this](const std::string& args) -> std::string {
    if (!noctalia::ipc::splitWords(args).empty()) {
      return "error: osd-undo takes no arguments\n";
    }
    return pressUndo() ? "ok\n" : "error: no OSD with Undo is on screen\n";
  });
  ipc.bind(noctalia::cli::msg::osdShow, [this](const std::string& args) -> std::string {
    const std::string input = StringUtils::trim(args);
    if (input.empty()) {
      return "error: osd-show requires <icon> [value] or <json-payload>\n";
    }

    std::string icon;
    std::string value;
    std::optional<double> progress;
    bool inactive = false;

    if (input.front() == '{') {
      const nlohmann::json payload = nlohmann::json::parse(input, nullptr, false);
      if (payload.is_discarded() || !payload.is_object()) {
        return "error: osd-show JSON payload must be an object\n";
      }
      if (const auto it = payload.find("icon"); it != payload.end()) {
        if (!it->is_string()) {
          return "error: osd-show field 'icon' must be a string\n";
        }
        icon = it->get<std::string>();
      }
      if (const auto it = payload.find("value"); it != payload.end()) {
        if (!it->is_string()) {
          return "error: osd-show field 'value' must be a string\n";
        }
        value = it->get<std::string>();
      }
      if (const auto it = payload.find("progress"); it != payload.end()) {
        if (!it->is_number()) {
          return "error: osd-show field 'progress' must be a number\n";
        }
        progress = it->get<double>();
      }
      if (const auto it = payload.find("inactive"); it != payload.end()) {
        if (!it->is_boolean()) {
          return "error: osd-show field 'inactive' must be a boolean\n";
        }
        inactive = it->get<bool>();
      }
    } else {
      const std::size_t split = input.find_first_of(" \t");
      icon = input.substr(0, split);
      if (split != std::string::npos) {
        value = StringUtils::trim(input.substr(split));
        // A level is "NN%" or a decimal 0.0 to 1.0 with a point (strict digits, no hex); other text is a label.
        static const std::regex kPercent(R"(^(\d{1,3}(\.\d+)?)%$)");
        static const std::regex kUnit(R"(^[01]\.\d+$)");
        std::smatch match;
        std::optional<double> level;
        if (std::regex_match(value, match, kPercent)) {
          level = std::stod(match[1].str()) / 100.0;
        } else if (std::regex_match(value, match, kUnit)) {
          level = std::stod(value);
        }
        if (level.has_value() && *level >= 0.0 && *level <= 1.0) {
          progress = *level;
          value = std::to_string(static_cast<int>(std::lround(*level * 100.0))) + "%";
        }
      }
    }

    if (icon.empty()) {
      return "error: osd-show requires a non-empty icon\n";
    }
    show(customOsdContent(std::move(icon), std::move(value), progress, inactive));
    return "ok\n";
  });
}

bool OsdOverlay::isEnabled() const noexcept {
  const bool configuredEnabled = m_config == nullptr || m_config->config().osd.enabled;
  return m_runtimeEnabledOverride.value_or(configuredEnabled);
}

void OsdOverlay::setEnabledOverride(bool enabled) {
  m_runtimeEnabledOverride = enabled;
  if (!enabled) {
    destroySurfaces();
  }
}

void OsdOverlay::requestRedraw() {
  for (auto& inst : m_instances) {
    if (inst->surface != nullptr) {
      inst->surface->requestRedraw();
    }
  }
}

void OsdOverlay::requestLayout() {
  for (auto& inst : m_instances) {
    if (inst->surface != nullptr) {
      inst->surface->requestLayout();
    }
  }
}

void OsdOverlay::show(const OsdContent& content) {
  if (m_wayland == nullptr || m_renderContext == nullptr) {
    return;
  }
  // A key gesture may have fired by accident and changes how every key works, so it is always told.
  if (!isEnabled() && content.kind != OsdKind::Accessibility) {
    return;
  }
  OsdContent shown = content;
  m_undo = content.undo;
  if (shown.undo) {
    // A press can replace or free the button that was pressed.
    shown.undo = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { (void)pressUndo(); }); };
  }
  if (m_islandShow && m_islandShow(shown)) {
    return;
  }

  m_content = std::move(shown);
  ensureSurfaces();
  for (auto& inst : m_instances) {
    if (inst->surface == nullptr) {
      continue;
    }
    runReveal(*inst, inst->reveal.request());
    inst->surface->requestUpdate();
  }
}

bool OsdOverlay::pressUndo() {
  if (!m_undo || !isVisible()) {
    return false;
  }
  std::exchange(m_undo, {})();
  return true;
}

bool OsdOverlay::onPointerEvent(const PointerEvent& event) {
  const auto found = std::ranges::find_if(m_instances, [&event](const auto& i) {
    return i->wlSurface == event.nativeSurface;
  });
  if (found == m_instances.end()) {
    return false;
  }
  Instance& inst = **found;
  const auto x = static_cast<float>(event.sx);
  const auto y = static_cast<float>(event.sy);
  switch (event.type) {
  case PointerEvent::Type::Enter:
    // The input region is the Undo button alone.
    inst.pointed = true;
    inst.hold.stop();
    inst.input.pointerEnter(x, y, event.serial);
    break;
  case PointerEvent::Type::Leave:
    inst.input.pointerLeave();
    if (std::exchange(inst.pointed, false) && inst.reveal.state() == OsdReveal::State::Holding) {
      startHold(inst);
    }
    break;
  case PointerEvent::Type::Motion:
    inst.input.pointerMotion(x, y, 0);
    break;
  case PointerEvent::Type::Button:
    inst.input.pointerButton(x, y, event.button, event.pressed, event.serial, event.time, event.touch);
    break;
  case PointerEvent::Type::Axis:
    break;
  }
  if (inst.sceneRoot != nullptr && (inst.sceneRoot->paintDirty() || inst.sceneRoot->layoutDirty())) {
    inst.surface->requestRedraw();
  }
  return true;
}

void OsdOverlay::setIsland(std::function<bool(const OsdContent&)> show, std::function<bool()> visible) {
  m_islandShow = std::move(show);
  m_islandVisible = std::move(visible);
}

bool OsdOverlay::isVisible() const {
  if (m_islandVisible && m_islandVisible()) {
    return true;
  }
  return std::ranges::any_of(m_instances, [](const auto& inst) {
    return inst->reveal.visible();
  });
}

OsdOverlay::SurfaceMargins OsdOverlay::surfaceMarginsForPosition(const std::string& position) const {
  constexpr int marginH = 20;
  constexpr int marginV = 8;
  const float layoutScale = osdUiScale(m_config);
  const std::int32_t sideMargin = shell::surface_edge_inset::resolve(marginH, Style::spaceMd * layoutScale).layerMargin;

  SurfaceMargins margins{
      .top = marginV,
      .right = sideMargin,
      .bottom = 0,
      .left = 0,
  };

  if (position == "top_left") {
    margins.right = 0;
    margins.left = sideMargin;
  } else if (position == "top_center") {
    margins.right = 0;
  } else if (position == "bottom_left") {
    margins.top = 0;
    margins.right = 0;
    margins.bottom = marginV;
    margins.left = sideMargin;
  } else if (position == "bottom_center") {
    margins.top = 0;
    margins.right = 0;
    margins.bottom = marginV;
  } else if (position == "bottom_right") {
    margins.top = 0;
    margins.bottom = marginV;
  } else if (position == "center_left") {
    margins.top = 0;
    margins.right = 0;
    margins.left = sideMargin;
  } else if (position == "center_right") {
    margins.top = 0;
    margins.bottom = 0;
  }

  return margins;
}

std::vector<std::string> OsdOverlay::osdMonitors() const {
  return {};
}

bool OsdOverlay::shouldRenderOnOutput(const WaylandOutput& output) const {
  if (m_followFocusedOutput) {
    return output.output == m_targetOutput;
  }
  const auto selectedMonitors = osdMonitors();
  if (selectedMonitors.empty()) {
    return true;
  }
  return std::ranges::any_of(selectedMonitors, [&output](const std::string& match) {
    return outputMatchesSelector(match, output);
  });
}

void OsdOverlay::onOutputChange() {
  if (m_instances.empty()) {
    return;
  }
  const bool wasVisible = isVisible();
  ensureSurfaces();
  if (wasVisible) {
    for (auto& inst : m_instances) {
      if (inst->surface != nullptr && !inst->reveal.visible()) {
        runReveal(*inst, inst->reveal.request());
        inst->surface->requestUpdate();
      }
    }
  }
  requestLayout();
}

void OsdOverlay::onConfigReload() {
  const bool configuredEnabled = m_config == nullptr || m_config->config().osd.enabled;
  if (configuredEnabled != m_lastConfiguredEnabled) {
    m_runtimeEnabledOverride.reset();
    m_lastConfiguredEnabled = configuredEnabled;
  }
  if (!isEnabled()) {
    destroySurfaces();
    return;
  }
  onOutputChange();
}

void OsdOverlay::ensureSurfaces() {
  if (m_wayland == nullptr || m_renderContext == nullptr) {
    return;
  }

  const std::string configOrientation = "horizontal";
  const std::string horizontalPosition = (m_config != nullptr && !m_config->config().osd.position.empty())
      ? m_config->config().osd.position
      : "top_center";
  const std::string verticalPosition = "top_center";
  const bool showProgress = m_content.showProgress;
  const std::string orientation = effectiveOsdOrientation(m_content, configOrientation);
  const std::string position = effectiveOsdPosition(orientation, horizontalPosition, verticalPosition);
  const float layoutScale = osdUiScale(m_config);
  m_followFocusedOutput = false;
  m_targetOutput = nullptr;
  const auto selectedMonitors = m_followFocusedOutput ? std::vector<std::string>{} : osdMonitors();

  if (!m_instances.empty()
      && (position != m_lastPosition
          || orientation != m_lastOrientation
          || showProgress != m_lastShowProgress
          || selectedMonitors != m_lastMonitorSelectors)) {
    destroySurfaces();
  }

  if (!m_instances.empty() && std::abs(layoutScale - m_lastLayoutScale) > 1.0e-4F) {
    destroySurfaces();
  }

  if (!m_instances.empty() && std::abs(Style::cornerRadiusScale() - m_lastCornerRadiusScale) > 1.0e-4F) {
    destroySurfaces();
  }

  constexpr int marginH = 20;
  const float horizontalInnerPad =
      shell::surface_edge_inset::resolve(marginH, Style::spaceMd * layoutScale).innerPadding;
  const auto surfaceWidth = osdSurfaceWidth(layoutScale, orientation, horizontalInnerPad);
  const auto surfaceHeight = osdSurfaceHeight(layoutScale, orientation, showProgress);
  const SurfaceMargins margins = surfaceMarginsForPosition(position);

  m_lastPosition = position;
  m_lastOrientation = orientation;
  m_lastShowProgress = showProgress;
  m_lastLayoutScale = layoutScale;
  m_lastCornerRadiusScale = Style::cornerRadiusScale();
  m_lastMonitorSelectors = selectedMonitors;

  const bool anyConfiguredPresent =
      selectedMonitors.empty()
      || std::any_of(m_wayland->outputs().begin(), m_wayland->outputs().end(), [this](const WaylandOutput& output) {
           return output.done && output.output != nullptr && output.hasUsableGeometry() && shouldRenderOnOutput(output);
         });

  std::erase_if(m_instances, [this, anyConfiguredPresent](const std::unique_ptr<Instance>& inst) {
    if (inst->output == nullptr) {
      return true;
    }
    const WaylandOutput* wlOutput = m_wayland->findOutputByWl(inst->output);
    if (wlOutput == nullptr) {
      return true;
    }
    if (!wlOutput->done || !wlOutput->hasUsableGeometry()) {
      return true;
    }
    return anyConfiguredPresent && !shouldRenderOnOutput(*wlOutput);
  });

  for (auto& inst : m_instances) {
    if (inst->surface == nullptr) {
      continue;
    }
    if (inst->surface->marginTop() != margins.top
        || inst->surface->marginRight() != margins.right
        || inst->surface->marginBottom() != margins.bottom
        || inst->surface->marginLeft() != margins.left) {
      inst->surface->setMargins(margins.top, margins.right, margins.bottom, margins.left);
    }
    if (inst->surface->width() != surfaceWidth || inst->surface->height() != surfaceHeight) {
      inst->surface->requestSize(surfaceWidth, surfaceHeight);
    }
  }

  for (const auto& output : m_wayland->outputs()) {
    if (!output.done || output.output == nullptr || !output.hasUsableGeometry()) {
      continue;
    }
    if (anyConfiguredPresent && !shouldRenderOnOutput(output)) {
      continue;
    }

    auto existingIt = std::ranges::find_if(m_instances, [&output](const auto& inst) {
      return inst != nullptr && inst->output == output.output;
    });
    if (existingIt != m_instances.end()) {
      (*existingIt)->scale = output.scale;
      (*existingIt)->uiLayoutScale = layoutScale;
      continue;
    }

    auto inst = std::make_unique<Instance>();
    inst->output = output.output;
    inst->scale = output.scale;
    inst->uiLayoutScale = layoutScale;

    std::uint32_t anchor = LayerShellAnchor::Top | LayerShellAnchor::Right;

    if (position == "top_left") {
      anchor = LayerShellAnchor::Top | LayerShellAnchor::Left;
    } else if (position == "top_center") {
      anchor = LayerShellAnchor::Top;
    } else if (position == "bottom_left") {
      anchor = LayerShellAnchor::Bottom | LayerShellAnchor::Left;
    } else if (position == "bottom_center") {
      anchor = LayerShellAnchor::Bottom;
    } else if (position == "bottom_right") {
      anchor = LayerShellAnchor::Bottom | LayerShellAnchor::Right;
    } else if (position == "center_left") {
      anchor = LayerShellAnchor::Left;
    } else if (position == "center_right") {
      anchor = LayerShellAnchor::Right;
    }

    auto surfaceConfig = LayerSurfaceConfig{
        .nameSpace = "andromeda-osd",
        .layer = LayerShellLayer::Overlay,
        .anchor = anchor,
        .width = surfaceWidth,
        .height = surfaceHeight,
        .exclusiveZone = 0,
        .marginTop = margins.top,
        .marginRight = margins.right,
        .marginBottom = margins.bottom,
        .marginLeft = margins.left,
        .keyboard = LayerShellKeyboard::None,
        .defaultWidth = surfaceWidth,
        .defaultHeight = surfaceHeight,
        .prewarmBlur = true,
    };

    inst->surface = std::make_unique<LayerSurface>(*m_wayland, std::move(surfaceConfig));
    inst->surface->setRenderContext(m_renderContext);
    auto* instPtr = inst.get();
    inst->surface->setConfigureCallback([instPtr](std::uint32_t /*width*/, std::uint32_t /*height*/) {
      instPtr->surface->requestLayout();
    });
    inst->surface->setPrepareFrameCallback([this, instPtr](bool needsUpdate, bool needsLayout) {
      prepareFrame(*instPtr, needsUpdate, needsLayout);
    });
    inst->surface->setAnimationManager(&inst->animations);

    if (!inst->surface->initialize(output.output)) {
      kLog.warn("osd overlay: failed to initialize surface on {}", output.connectorName);
      continue;
    }

    inst->surface->setInputRegion({});
    inst->wlSurface = inst->surface->wlSurface();
    m_instances.push_back(std::move(inst));
  }
}

void OsdOverlay::destroySurfaces() {
  for (auto& inst : m_instances) {
    inst->animations.cancelAll();
  }
  m_instances.clear();
}

void OsdOverlay::prepareFrame(Instance& inst, bool needsUpdate, bool needsLayout) {
  if (m_renderContext == nullptr || inst.surface == nullptr) {
    return;
  }

  const auto width = inst.surface->width();
  const auto height = inst.surface->height();
  if (width == 0 || height == 0) {
    return;
  }

  m_renderContext->makeCurrent(inst.surface->renderTarget());

  const bool needsSceneBuild = inst.sceneRoot == nullptr
      || static_cast<std::uint32_t>(std::round(inst.sceneRoot->width())) != width
      || static_cast<std::uint32_t>(std::round(inst.sceneRoot->height())) != height;
  if (needsSceneBuild) {
    UiPhaseScope layoutPhase(UiPhase::Layout);
    buildScene(inst, width, height);
  }

  if ((needsUpdate || needsLayout || needsSceneBuild) && inst.sceneRoot != nullptr) {
    UiPhaseScope layoutPhase(UiPhase::Layout);
    updateInstanceContent(inst);
  }

  if (inst.sceneRoot != nullptr && inst.background != nullptr) {
    const float corner = Style::cornerRadiusScale();
    if (std::abs(corner - inst.appliedCornerRadiusScale) > 1.0e-4F) {
      const float s = inst.uiLayoutScale;
      const float cw = cardWidth(s, m_lastOrientation);
      const float ch = cardHeight(s, m_lastOrientation, m_lastShowProgress);
      inst.background->setRadius(osdCardRadius(cw, ch, s));
      if (inst.progress != nullptr) {
        inst.progress->setRadius(osdProgressRadius(s));
      }
      inst.appliedCornerRadiusScale = corner;
      inst.surface->requestRedraw();
    }
  }

  if (needsUpdate && inst.sceneRoot != nullptr) {
    runReveal(inst, inst.reveal.frame());
  }

  // Keep blur publication after animation state/positions are applied for this frame.
  updateBlurRegion(inst);
}

void OsdOverlay::buildScene(Instance& inst, std::uint32_t width, std::uint32_t height) {
  uiAssertNotRendering("OsdOverlay::buildScene");
  if (m_renderContext == nullptr || inst.surface == nullptr) {
    return;
  }
  Renderer& renderer = inst.surface->renderTarget().renderer();

  const auto w = static_cast<float>(width);
  const auto h = static_cast<float>(height);
  const float s = inst.uiLayoutScale;
  const bool vertical = isVerticalOrientation(m_lastOrientation);
  const float cw = cardWidth(s, m_lastOrientation);
  const float ch = cardHeight(s, m_lastOrientation, m_lastShowProgress);
  const float pad = cardPadding(s);
  const float gap = innerGap(s);

  inst.surface->clearGlassCard();
  inst.surface->setSceneRoot(nullptr);
  inst.sceneRoot = ui::node({});
  inst.glassConn = bindIslandTone(inst.sceneRoot, [this, &inst] { updateBlurRegion(inst); });
  inst.sceneRoot->setSize(w, h);
  inst.sceneRoot->setOpacity(1.0F);
  inst.surface->setSceneRoot(inst.sceneRoot.get());
  inst.input.setSceneRoot(inst.sceneRoot.get());
  inst.input.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
    m_wayland->setCursorShape(serial, std::to_underlying(shape));
  });

  const float cardX = cardBaseX(w, cw);
  const float cardY = cardBaseYForPosition(m_lastPosition, h, ch);
  const float backgroundOpacity = osdBackgroundOpacity(m_config);
  const ColorSpec borderColor = osdBorderColor(m_config);
  const float border = osdBorderWidth(m_config, s);

  inst.sceneRoot->addChild(
      ui::box({
          .out = &inst.background,
          .width = cw,
          .height = ch,
          .configure = [cardX, cardY, cw, ch, s, border, borderColor, backgroundOpacity](Box& box) {
            box.setFill(colorSpecFromRole(materialRole(), backgroundOpacity));
            box.setBorder(borderColor, border);
            box.setRadius(osdCardRadius(cw, ch, s));
            box.setPosition(cardX, cardY);
            box.setZIndex(0);
          },
      })
  );

  auto card = ui::box({
      .fill = clearColorSpec(),
      .width = cw,
      .height = ch,
      .configure = [cardX, cardY](Box& box) {
        box.setPosition(cardX, cardY);
        box.setZIndex(1);
      },
  });
  card->setClipChildren(true);
  inst.card = card.get();

  const auto rowProps = ui::FlexProps{
      .out = &inst.row,
      .align = FlexAlign::Center,
      .justify = FlexJustify::Start,
      .gap = gap,
      .width = cw - pad * 2.0F,
      .height = vertical ? ch - pad * 2.0F : ch,
      .configure = [](Flex& flex) { flex.setZIndex(1); },
  };

  auto icon = ui::glyph({
      .out = &inst.glyph,
      .glyphSize = glyphSize(s),
      .color = colorSpecFromRole(ColorRole::Label1),
      .configure = [](Glyph& glyph) { glyph.setZIndex(1); },
  });

  auto value = ui::label({
      .out = &inst.value,
      .text = "100%",
      .fontSize = valueFontSize(s),
      .fontWeight = FontWeight::SemiBold,
      .fontFeatures = "tnum",
      .color = colorSpecFromRole(ColorRole::Label1),
      .maxWidth = vertical ? cw - pad * 2.0F : 0.0F,
      .maxLines = 1,
      .textAlign = vertical ? TextAlign::Center : TextAlign::End,
      .configure = [](Label& label) { label.setZIndex(1); },
  });
  // Reserve enough width for "100%" so the progress bar doesn't shrink at max values.
  value->measure(renderer);
  inst.progressValueMinWidth = value->width();
  value->setMinWidth(vertical ? 0.0F : inst.progressValueMinWidth);

  const float ph = progressHeight(s);
  auto progress = ui::progressBar({
      .out = &inst.progress,
      .fill = colorSpecFromRole(ColorRole::Label1),
      .track = colorSpecFromRole(ColorRole::SliderTrack),
      .radius = osdProgressRadius(s),
      .orientation = vertical ? ProgressBarOrientation::Vertical : ProgressBarOrientation::Horizontal,
      .width = vertical ? verticalProgressWidth(s) : 0.0F,
      .height = vertical ? 0.0F : ph,
      .flexGrow = 1.0F,
      .configure = [](ProgressBar& progressBar) { progressBar.setZIndex(1); },
  });

  std::unique_ptr<Flex> row;
  if (vertical) {
    row = ui::column(rowProps, std::move(icon), std::move(progress), std::move(value));
  } else {
    row = ui::row(rowProps, std::move(icon), std::move(progress), std::move(value));
  }
  auto undo = makeUndoButton(&inst.undo, s, [this] {
    if (m_content.undo) {
      m_content.undo();
    }
  });
  undo->setVisible(false);
  undo->setParticipatesInLayout(false);
  row->addChild(std::move(undo));
  card->addChild(std::move(row));

  inst.sceneRoot->addChild(std::move(card));

  inst.appliedCornerRadiusScale = Style::cornerRadiusScale();
}

void OsdOverlay::updateInstanceContent(Instance& inst) {
  if (m_renderContext == nullptr
      || inst.surface == nullptr
      || inst.card == nullptr
      || inst.row == nullptr
      || inst.background == nullptr
      || inst.glyph == nullptr
      || inst.value == nullptr
      || inst.progress == nullptr
      || inst.undo == nullptr) {
    return;
  }

  const float s = inst.uiLayoutScale;
  const bool vertical = isVerticalOrientation(m_lastOrientation);
  const float cw = cardWidth(s, m_lastOrientation);
  const float ch = cardHeight(s, m_lastOrientation, m_lastShowProgress);
  inst.background->setFill(inst.compositorTint ? clearColorSpec() : colorSpecFromRole(materialRole(), osdBackgroundOpacity(m_config)));
  inst.background->setBorder(osdBorderColor(m_config), osdBorderWidth(m_config, s));

  const ColorRole textRole = m_content.overLimit ? ColorRole::DangerText
      : m_content.inactive                       ? ColorRole::Label2
                                                 : ColorRole::Label1;
  inst.glyph->setGlyph(m_content.icon);
  inst.glyph->setColor(colorSpecFromRole(textRole));
  inst.progress->setVisible(m_content.showProgress);
  inst.progress->setFill(colorSpecFromRole(m_content.overLimit ? ColorRole::Danger : ColorRole::Label1));
  inst.progress->setOrientation(vertical ? ProgressBarOrientation::Vertical : ProgressBarOrientation::Horizontal);
  inst.row->setJustify((vertical || !m_content.showProgress) ? FlexJustify::Center : FlexJustify::Start);
  inst.value->setFontSize(valueFontSize(s));
  inst.value->setColor(colorSpecFromRole(textRole));
  inst.value->setTextAlign((vertical || !m_content.showProgress) ? TextAlign::Center : TextAlign::End);
  // Text OSDs (media title, device name, ...) carry arbitrary-length values; cap them to the card
  // interior so they ellipsize within the padding instead of overflowing. Progress OSDs keep the
  // uncapped "100%" value so it can reserve minWidth beside the bar.
  Renderer& renderer = inst.surface->renderTarget().renderer();
  const bool undo = static_cast<bool>(m_content.undo);
  inst.undo->setVisible(undo);
  inst.undo->setParticipatesInLayout(undo);
  // Undo sits as far from the card's end as from its top and bottom.
  const float endPad = undo ? (ch - Tokens::componentButtonHeightS * s) * 0.5F : cardPadding(s);
  const float undoWidth = undo ? static_cast<Node*>(inst.undo)->measure(renderer, {}).width + innerGap(s) : 0.0F;
  inst.row->setSize(cw - cardPadding(s) - endPad, inst.row->height());
  const float horizontalValueMax = cw - cardPadding(s) - endPad - glyphSize(s) - innerGap(s) - undoWidth;

  // Progress OSDs: cap the label so a long custom label can't squeeze the bar to nothing.
  // Built-in "100%" values are far below this cap, so they are unaffected.
  const float fullBar = cw - cardPadding(s) * 2.0F - glyphSize(s) - innerGap(s) * 2.0F - inst.progressValueMinWidth;
  const float minBar = fullBar / 3.0F;
  const float progressValueMax = std::max(inst.progressValueMinWidth, horizontalValueMax - innerGap(s) - minBar);

  inst.value->setMaxWidth(
      vertical                      ? cw - cardPadding(s) * 2.0F
          : !m_content.showProgress ? std::max(0.0F, horizontalValueMax)
                                    : progressValueMax
  );
  inst.value->setMinWidth((!vertical && m_content.showProgress) ? inst.progressValueMinWidth : 0.0F);
  inst.value->setText(m_content.value);
  inst.progress->setRadius(osdProgressRadius(s));
  moveLevel(inst, std::clamp(m_content.progress, 0.0F, 1.0F));
  inst.row->layout(renderer);
  const float rowX = std::round((cw - inst.row->width()) * 0.5F);
  const float rowY = std::round((ch - inst.row->height()) * 0.5F);
  inst.row->setPosition(vertical ? rowX : cardPadding(s), rowY);
  if (!undo) {
    inst.pointed = false;
    inst.surface->setInputRegion({});
    return;
  }
  inst.undo->updateInputArea();
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(inst.undo, x, y);
  inst.surface->setInputRegion({InputRect{
      static_cast<int>(x), static_cast<int>(y), static_cast<int>(std::ceil(inst.undo->width())),
      static_cast<int>(std::ceil(inst.undo->height()))
  }});
  inst.input.syncPointerHover();
}

// The level glides from the one on screen, as in the island; a card that just came up starts on its own.
void OsdOverlay::moveLevel(Instance& inst, float level) {
  if (!inst.levelTarget.has_value()) {
    inst.level = level;
  } else if (*inst.levelTarget != level) {
    inst.levelAnim = inst.animations.drive(
        inst.levelAnim, inst.level, level, Style::spring(Tokens::springSnap),
        [&inst](float v) {
          inst.level = v;
          inst.progress->setProgress(v);
        },
        {}, nullptr, 0.0F, Unit::Scale, true
    );
  }
  inst.levelTarget = level;
  inst.progress->setProgress(inst.level);
}

void OsdOverlay::updateBlurRegion(Instance& inst) const {
  if (inst.surface == nullptr || inst.background == nullptr || inst.sceneRoot == nullptr) {
    return;
  }
  if (!inst.reveal.hasGlass(inst.background->width(), inst.background->height())) {
    inst.surface->clearGlassCard();
    return;
  }

  const int rx = static_cast<int>(std::floor(inst.background->x()));
  const int ry = static_cast<int>(std::floor(inst.background->y()));
  const int rw = static_cast<int>(std::ceil(inst.background->width()));
  const int rh = static_cast<int>(std::ceil(inst.background->height()));
  const float radius = osdCardRadius(inst.background->width(), inst.background->height(), inst.uiLayoutScale);
  glass::Material material = Style::islandGlass();
  material.tint = osdBackgroundOpacity(m_config);
  inst.compositorTint = inst.surface->setGlassCard(GlassCard{
      .rect = GlassRect::from({rx, ry, rw, rh}), .radius = radius, .material = material,
      .node = inst.background, .role = glass::Role::Bar, .shadow = true,
      .inkGroup = kBarInkGroup, .inkRoot = inst.sceneRoot.get()});
  inst.background->setFill(inst.compositorTint ? clearColorSpec() : colorSpecFromRole(materialRole(), material.tint));
  inst.glass.apply(*inst.surface, GlassSurface::Kind::Shape);
}

// Grow and Return (rulebook 7.3) of a card with no island to come from (7.5): the compositor scales the card about its own
// centre and fades it; the content passes the gate on the way in and leaves first on the way out.
void OsdOverlay::moveCard(Instance& inst, bool shown, std::function<void()> onDone) {
  using Property = DskSurfaceClient::Property;
  using Curve = DskSurfaceClient::Curve;
  const MotionService& motion = MotionService::instance();
  // Reduced motion crosses the card in place (rulebook 7.8).
  const bool moves = motion.enabled() && !motion.reduced();
  const double small = Tokens::motionFaceScale;
  // Keeps the card's centre in place while the surface scales about its own.
  const DskSurfaceClient::Value shift{
      (1.0 - small) * (inst.background->x() + (inst.background->width() - inst.sceneRoot->width()) * 0.5F),
      (1.0 - small) * (inst.background->y() + (inst.background->height() - inst.sceneRoot->height()) * 0.5F), 0.0, 0.0
  };
  const auto one = [](double v) { return DskSurfaceClient::Value{v, 0.0, 0.0, 0.0}; };

  if (shown && inst.reveal.reveal() <= 0.0F) {
    // Binds the surface's glass, which carries its motion.
    updateBlurRegion(inst);
    inst.compositorMotion = inst.glass.set(Property::Opacity, one(0.0));
    inst.glass.set(Property::Scale, one(small));
    inst.glass.set(Property::Translate, shift);
    inst.row->setOpacity(moves ? 0.0F : 1.0F);
  }
  inst.leaving = !shown;
  inst.contentWaits = shown && moves;
  inst.glass.animate(
      Property::Opacity, shown ? Curve::SpringEffects : (moves ? Curve::SpringClose : Curve::SpringEffectsFast),
      one(shown ? 1.0 : 0.0)
  );
  if (shown || moves) {
    const Curve curve = shown ? Curve::SpringOpen : Curve::SpringClose;
    inst.glass.animate(Property::Scale, curve, one(shown ? 1.0 : small));
    inst.glass.animate(Property::Translate, curve, shown ? one(0.0) : shift);
  }
  if (!shown && moves) {
    fadeContent(inst, false);
  }

  const Tokens::Spring& spring = moves ? (shown ? Tokens::springOpen : Tokens::springClose)
                                       : (shown ? Tokens::springFade : Tokens::springFadeOut);
  const float travel = std::max(inst.background->width(), inst.background->height()) * static_cast<float>(1.0 - small);
  inst.animId = inst.animations.drive(
      inst.animId, inst.reveal.reveal(), shown ? 1.0F : 0.0F, Style::spring(spring),
      [this, &inst](float v) {
        inst.reveal.setReveal(v);
        if (!inst.compositorMotion) {
          inst.sceneRoot->setOpacity(v);
        }
        if (v >= Tokens::motionContentGate && std::exchange(inst.contentWaits, false)) {
          fadeContent(inst, true);
        }
      },
      std::move(onDone), nullptr, 0.0F, Threshold::px(travel)
  );
  inst.surface->requestRedraw();
}

void OsdOverlay::fadeContent(Instance& inst, bool in) {
  inst.contentFade = inst.animations.drive(
      inst.contentFade, inst.row->opacity(), in ? 1.0F : 0.0F,
      Style::spring(in ? Tokens::springFade : Tokens::springFadeOut),
      [&inst](float v) { inst.row->setOpacity(v); }
  );
}

void OsdOverlay::startHold(Instance& inst) {
  if (m_content.undo && inst.pointed) {
    return;
  }
  constexpr std::chrono::milliseconds kHold{1400};
  const std::chrono::milliseconds hold = m_content.undo
      ? std::chrono::milliseconds{Tokens::componentToastUndoTimeoutMs}
      : kHold;
  inst.hold.start(hold, [this, &inst] { runReveal(inst, inst.reveal.holdElapsed()); });
}

void OsdOverlay::runReveal(Instance& inst, OsdReveal::Cmd cmd) {
  if (cmd == OsdReveal::Cmd::Keep) {
    return;
  }
  inst.hold.stop();
  switch (cmd) {
  case OsdReveal::Cmd::Keep:
  case OsdReveal::Cmd::Stop:
    return;
  case OsdReveal::Cmd::Show:
    moveCard(inst, true, [this, &inst] { runReveal(inst, inst.reveal.showSettled()); });
    return;
  case OsdReveal::Cmd::Hold: {
    if (inst.leaving) {
      // Asked for again before its hide drew a frame.
      moveCard(inst, true, {});
    }
    startHold(inst);
    return;
  }
  case OsdReveal::Cmd::Hide:
    inst.pointed = false;
    inst.surface->setInputRegion({});
    moveCard(
        inst, false,
        [this, &inst] {
          runReveal(inst, inst.reveal.hideSettled());
          DeferredCall::callLaterIfAlive(m_alive, [this] {
            if (std::ranges::none_of(m_instances, [](const auto& i) { return i->reveal.visible(); })) {
              destroySurfaces();
              m_targetOutput = nullptr;
            }
          });
        }
    );
    return;
  }
}
