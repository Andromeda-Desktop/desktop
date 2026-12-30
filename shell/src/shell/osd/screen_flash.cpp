#include "shell/osd/screen_flash.h"

#include "core/log.h"
#include "core/ui_phase.h"
#include "design_tokens.h"
#include "render/render_context.h"
#include "render/scene/node.h"
#include "tokens/screen_flash.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/palette.h"
#include "wayland/wayland_connection.h"

#include <algorithm>

namespace {
  constexpr Logger kLog("screen-flash");

  std::chrono::milliseconds duration() { return std::chrono::milliseconds(Tokens::componentScreenFlashDurationMs); }

  // `t` runs 0 to 1 over the flash: up for the first `rise` of it, down for the rest, smooth at both ends.
  float pulse(float t) {
    const float rise = Tokens::componentScreenFlashRise;
    const float v = std::clamp(t < rise ? t / rise : (1.0F - t) / (1.0F - rise), 0.0F, 1.0F);
    return v * v * (3.0F - 2.0F * v);
  }
} // namespace

bool FlashLimit::admit(std::chrono::steady_clock::time_point now) {
  if ((m_last && now - *m_last < duration()) || (m_beforeLast && now - *m_beforeLast < std::chrono::seconds(1))) {
    return false;
  }
  m_beforeLast = m_last;
  m_last = now;
  return true;
}

void ScreenFlash::initialize(WaylandConnection& wayland, RenderContext* renderContext) {
  m_wayland = &wayland;
  m_renderContext = renderContext;
}

void ScreenFlash::flash() {
  if (m_wayland == nullptr || m_renderContext == nullptr || !m_limit.admit(std::chrono::steady_clock::now())) {
    return;
  }
  destroy();
  for (const auto& output : m_wayland->outputs()) {
    if (!output.done || output.output == nullptr || !output.hasUsableGeometry()) {
      continue;
    }
    auto inst = std::make_unique<Instance>();
    inst->surface = std::make_unique<LayerSurface>(
        *m_wayland,
        LayerSurfaceConfig{
            .nameSpace = "andromeda-screen-flash",
            .layer = LayerShellLayer::Overlay,
            .anchor =
                LayerShellAnchor::Top | LayerShellAnchor::Bottom | LayerShellAnchor::Left | LayerShellAnchor::Right,
            .width = 0,
            .height = 0,
            // Over the bar and dock too.
            .exclusiveZone = -1,
            .keyboard = LayerShellKeyboard::None,
            .defaultWidth = 1920,
            .defaultHeight = 1080,
        }
    );
    auto* instPtr = inst.get();
    inst->surface->setConfigureCallback([instPtr](std::uint32_t /*width*/, std::uint32_t /*height*/) {
      instPtr->surface->requestLayout();
    });
    inst->surface->setPrepareFrameCallback([this, instPtr](bool /*needsUpdate*/, bool /*needsLayout*/) {
      prepareFrame(*instPtr);
    });
    inst->surface->setAnimationManager(&inst->animations);
    inst->surface->setRenderContext(m_renderContext);
    if (!inst->surface->initialize(output.output)) {
      kLog.warn("failed to create the flash on {}", output.connectorName);
      continue;
    }
    inst->surface->setClickThrough(true);
    inst->surface->setInputRegion({});
    m_instances.push_back(std::move(inst));
  }
  if (!m_instances.empty()) {
    // Far past the fade: only an output that draws nothing still has its surface then.
    m_end.start(duration() * 4, [this] { destroy(); });
  }
}

void ScreenFlash::prepareFrame(Instance& inst) {
  const auto width = inst.surface->width();
  const auto height = inst.surface->height();
  if (width == 0 || height == 0) {
    return;
  }
  m_renderContext->makeCurrent(inst.surface->renderTarget());
  UiPhaseScope layoutPhase(UiPhase::Layout);
  const auto w = static_cast<float>(width);
  const auto h = static_cast<float>(height);
  if (inst.sceneRoot == nullptr) {
    inst.sceneRoot = ui::node({});
    auto tint = ui::box({});
    tint->setFill(fixedColorSpec(rgbaHex(Tokens::componentScreenFlashColor)));
    tint->setOpacity(0.0F);
    inst.tint = static_cast<Box*>(inst.sceneRoot->addChild(std::move(tint)));
    inst.surface->setSceneRoot(inst.sceneRoot.get());
  }
  inst.sceneRoot->setSize(w, h);
  inst.tint->setSize(w, h);
  if (inst.started) {
    return;
  }
  inst.started = true;
  Box* tint = inst.tint;
  inst.animations.animateTimer(
      0.0F, 1.0F, static_cast<float>(duration().count()), Easing::Linear,
      [tint](float t) { tint->setOpacity(Tokens::componentScreenFlashOpacity * pulse(t)); },
      // Not from inside the surface's own animation: the next turn of the loop removes it.
      [this] { m_end.start(std::chrono::milliseconds(0), [this] { destroy(); }); }, tint
  );
}

void ScreenFlash::destroy() {
  m_end.stop();
  for (auto& inst : m_instances) {
    inst->animations.cancelAll();
  }
  m_instances.clear();
}
