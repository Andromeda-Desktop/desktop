#include "shell/desktop/desktop_widgets_host.h"
#include "core/input/cursor_shape.h"

#include "config/config_service.h"
#include "core/log.h"
#include "render/core/shared_texture_cache.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "scripting/plugin_id.h"
#include "shell/desktop/desktop_widget_layout.h"
#include "shell/desktop/widget_transform.h"
#include "shell/wallpaper/wallpaper_geometry.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/style.h"
#include "wayland/layer_surface.h"
#include "wayland/wayland_connection.h"
#include "wayland/wayland_seat.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>

namespace {

  constexpr Logger kLog("desktop");

  struct BoxFit {
    float scale = 1.0F;
    WidgetTransformClippedGeometry geometry;
  };

  // The content inside its grid box: centred, scaled down to fit and never up.
  BoxFit fitInBox(const desktop_widgets::WidgetBox& box, float width, float height, const WaylandOutput& output) {
    const float scale = std::min({1.0F, box.width / width, box.height / height});
    return {
        scale,
        computeClippedWidgetSurfaceGeometry(
            box.x + box.width / 2.0F, box.y + box.height / 2.0F, width * scale, height * scale, 1.0F, 0.0F,
            desktop_widgets::outputLogicalWidth(output), desktop_widgets::outputLogicalHeight(output)
        ),
    };
  }

  bool sameBox(const desktop_widgets::WidgetBox& a, const desktop_widgets::WidgetBox& b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
  }

  // Per-widget layer-shell namespace so compositor rules can target individual widgets.
  // The id already carries the "desktop-widget-" prefix; strip it to avoid doubling.
  std::string desktopWidgetNamespace(const GridWidgetState& state) {
    constexpr std::string_view kIdPrefix = "desktop-widget-";
    std::string_view uid = state.id;
    if (uid.starts_with(kIdPrefix)) {
      uid.remove_prefix(kIdPrefix.size());
    }
    return "andromeda-desktop-widget-" + state.type + "-" + std::string(uid);
  }

} // namespace

DesktopWidgetsHost::~DesktopWidgetsHost() {
  if (m_keys != nullptr) {
    *m_keys = {};
  }
}

void DesktopWidgetsHost::initialize(const DesktopWidgetServices& services) {
  m_wayland = &services.wayland;
  m_config = services.config;
  m_renderContext = services.renderContext;
  m_textureCache = services.textureCache;
  m_factory = std::make_unique<DesktopWidgetFactory>(services.runtime);
  m_keys = services.keys;
  if (m_keys != nullptr) {
    *m_keys = [this](wl_surface* surface, const KeyboardEvent& event) { return onKeyboardEvent(surface, event); };
  }
}

bool DesktopWidgetsHost::onKeyboardEvent(wl_surface* surface, const KeyboardEvent& event) {
  const auto it = std::ranges::find_if(m_instances, [surface](const auto& instance) {
    return instance->surface != nullptr && instance->surface->wlSurface() == surface;
  });
  if (it == m_instances.end()) {
    return false;
  }
  DesktopWidgetInstance& instance = **it;
  instance.inputDispatcher.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
  redrawAfterInput(instance);
  return true;
}

void DesktopWidgetsHost::redrawAfterInput(DesktopWidgetInstance& instance) {
  if (instance.sceneRoot == nullptr) {
    return;
  }
  if (instance.sceneRoot->layoutDirty()) {
    instance.surface->requestLayout();
  } else if (instance.sceneRoot->paintDirty()) {
    instance.surface->requestRedraw();
  }
}

void DesktopWidgetsHost::setWallpaperMasks(const OutputWallpaperMaskMap& masks) {
  for (auto it = m_wallpaperMasks.begin(); it != m_wallpaperMasks.end();) {
    const auto desired = masks.find(it->first);
    if (desired != masks.end() && desired->second == it->second.descriptor) {
      ++it;
      continue;
    }
    it = m_wallpaperMasks.erase(it);
  }

  if (m_textureCache != nullptr) {
    RenderBackend* backend = m_renderContext != nullptr ? &m_renderContext->backend() : nullptr;
    for (const auto& [outputName, descriptor] : masks) {
      if (m_wallpaperMasks.contains(outputName)) {
        continue;
      }
      const auto onChange = [this, name = outputName] { onWallpaperMaskTextureChanged(name); };
      const TextureCoverage coverage = wallpaperMaskCoverage(outputName);
      m_wallpaperMasks.emplace(
          outputName,
          LoadedWallpaperMask{
              .descriptor = descriptor,
              .mask = m_textureCache->acquire(
                  SharedTextureRequest{
                      .path = descriptor.path, .kind = SharedTextureKind::AlphaMask, .coverage = coverage
                  },
                  backend, onChange
              ),
              .wallpaper = m_textureCache->acquire(
                  SharedTextureRequest{
                      .path = descriptor.wallpaperPath, .kind = SharedTextureKind::Color, .coverage = coverage
                  },
                  backend, onChange
              ),
          }
      );
      validateWallpaperMask(outputName);
    }
  }
  for (auto& instance : m_instances) {
    updateWallpaperMask(*instance);
  }
}

TextureCoverage DesktopWidgetsHost::wallpaperMaskCoverage(const std::string& outputName) const {
  if (m_wayland == nullptr || m_config == nullptr) {
    return {};
  }
  const WaylandOutput* output = desktop_widgets::findOutputByKey(*m_wayland, outputName);
  if (output == nullptr) {
    return {};
  }
  return wallpaperTextureCoverage(m_wayland->outputs(), output->name, m_config->config().wallpaper.fillMode);
}

void DesktopWidgetsHost::refreshWallpaperMasks() {
  for (auto& [outputName, loaded] : m_wallpaperMasks) {
    const TextureCoverage coverage = wallpaperMaskCoverage(outputName);
    loaded.mask.setCoverage(coverage);
    loaded.wallpaper.setCoverage(coverage);
  }
  for (auto& instance : m_instances) {
    updateWallpaperMask(*instance);
  }
}

void DesktopWidgetsHost::validateWallpaperMask(const std::string& outputName) {
  const auto it = m_wallpaperMasks.find(outputName);
  if (it == m_wallpaperMasks.end() || it->second.validated) {
    return;
  }

  LoadedWallpaperMask& loaded = it->second;
  if (!loaded.mask.empty() && !loaded.wallpaper.empty() && !loaded.mask.failed() && !loaded.wallpaper.failed()) {
    const TextureHandle maskTexture = loaded.mask.texture();
    const TextureHandle wallpaperTexture = loaded.wallpaper.texture();
    if (!maskTexture.valid() || !wallpaperTexture.valid()) {
      return;
    }
    if (maskTexture.sourceWidth == wallpaperTexture.sourceWidth
        && maskTexture.sourceHeight == wallpaperTexture.sourceHeight) {
      loaded.validated = true;
      loaded.wallpaper.reset();
      return;
    }
  }

  kLog.warn("rejected wallpaper mask with invalid source dimensions for {}", outputName);
  m_wallpaperMasks.erase(it);
}

void DesktopWidgetsHost::onWallpaperMaskTextureChanged(const std::string& outputName) {
  if (const auto it = m_wallpaperMasks.find(outputName); it != m_wallpaperMasks.end()) {
    ++it->second.revision;
  }
  validateWallpaperMask(outputName);
  for (auto& instance : m_instances) {
    if (instance->placed.screen == outputName) {
      updateWallpaperMask(*instance);
    }
  }
}

void DesktopWidgetsHost::show(std::vector<desktop_widgets::PlacedWidget> widgets) {
  m_widgets = std::move(widgets);
  m_visible = true;
  syncInstances();
}

void DesktopWidgetsHost::hide() {
  m_visible = false;
  m_instances.clear();
}

void DesktopWidgetsHost::rebuild(std::vector<desktop_widgets::PlacedWidget> widgets) {
  m_widgets = std::move(widgets);
  if (m_visible) {
    syncInstances();
  }
  refreshWallpaperMasks();
}

void DesktopWidgetsHost::reloadPluginWidgets() {
  if (!m_visible) {
    return;
  }
  // Match on the id syntax, not the registry: a plugin disabled by this reload has
  // already left the registry, and its instances must go down with it.
  const auto before = m_instances.size();
  std::erase_if(m_instances, [](const auto& instance) {
    return scripting::isValidPluginEntryId(instance->placed.widget.type);
  });
  if (m_instances.size() == before) {
    return;
  }
  syncInstances();
}

void DesktopWidgetsHost::onOutputChange() {
  if (m_visible) {
    syncInstances();
  }
  refreshWallpaperMasks();
}

void DesktopWidgetsHost::onSecondTick() {
  if (!m_visible) {
    return;
  }

  const bool minuteBoundary = formatLocalTime("{:%S}") == "00";
  for (auto& instance : m_instances) {
    if (instance->surface == nullptr || instance->widget == nullptr) {
      continue;
    }
    if (instance->widget->wantsSecondTicks()) {
      instance->surface->requestUpdateOnly();
    } else if (minuteBoundary) {
      // A card times its own changes; the tick only catches it up after a sleep, and draws nothing if none is due.
      if (instance->card) {
        instance->surface->requestUpdateOnly();
      } else {
        instance->surface->requestUpdate();
      }
    }
  }
}

bool DesktopWidgetsHost::wantsSecondTicks() const {
  if (!m_visible) {
    return false;
  }
  for (const auto& instance : m_instances) {
    if (instance->widget != nullptr && instance->widget->wantsSecondTicks()) {
      return true;
    }
  }
  return false;
}

void DesktopWidgetsHost::requestUpdate() {
  for (auto& instance : m_instances) {
    if (instance->surface != nullptr) {
      instance->surface->requestUpdateOnly();
    }
  }
}

void DesktopWidgetsHost::requestLayout() {
  for (auto& instance : m_instances) {
    if (instance->surface != nullptr) {
      instance->surface->requestLayout();
    }
  }
}

void DesktopWidgetsHost::requestRedraw() {
  for (auto& instance : m_instances) {
    if (instance->surface != nullptr) {
      instance->surface->requestRedraw();
    }
  }
}

DesktopWidgetsHost::DesktopWidgetInstance* DesktopWidgetsHost::findInstance(const std::string& id) {
  for (auto& instance : m_instances) {
    if (instance->placed.widget.id == id) {
      return instance.get();
    }
  }
  return nullptr;
}

void DesktopWidgetsHost::syncInstances() {
  if (!m_visible || m_wayland == nullptr || m_renderContext == nullptr || m_factory == nullptr) {
    return;
  }

  std::erase_if(m_instances, [this](const auto& instance) {
    return std::ranges::none_of(m_widgets, [&instance](const desktop_widgets::PlacedWidget& placed) {
      return placed.widget.id == instance->placed.widget.id && placed.widget.enabled;
    });
  });

  for (const auto& placed : m_widgets) {
    if (!placed.widget.enabled) {
      continue;
    }
    const std::string& id = placed.widget.id;

    const WaylandOutput* output = desktop_widgets::findOutputByKey(*m_wayland, placed.screen);
    if (output == nullptr) {
      std::erase_if(m_instances, [&id](const auto& instance) { return instance->placed.widget.id == id; });
      continue;
    }

    DesktopWidgetInstance* existing = findInstance(id);
    if (existing == nullptr) {
      createInstance(placed, *output);
      continue;
    }

    const bool widgetDefinitionChanged = existing->placed.widget.type != placed.widget.type
        || existing->placed.widget.settings != placed.widget.settings
        || existing->placed.screen != placed.screen
        || existing->placed.size != placed.size;

    if (widgetDefinitionChanged) {
      std::erase_if(m_instances, [&id](const auto& instance) { return instance->placed.widget.id == id; });
      createInstance(placed, *output);
      continue;
    }

    if (!sameBox(existing->placed.box, placed.box)) {
      existing->placed = placed;
      if (existing->surface != nullptr) {
        existing->surface->requestLayout();
      }
    }
  }
}

void DesktopWidgetsHost::createInstance(const desktop_widgets::PlacedWidget& placed, const WaylandOutput& output) {
  if (m_factory == nullptr || m_renderContext == nullptr) {
    return;
  }

  const float baseUiScale = m_config != nullptr ? m_config->config().accessibility.uiScale : 1.0F;
  const float contentScale = desktop_widgets::widgetContentScale(baseUiScale);
  auto widget = m_factory->createCard(placed.widget.type, placed.widget.settings, contentScale, placed.size);
  const bool card = widget != nullptr;
  if (!card) {
    widget = m_factory->create(placed.widget.type, placed.widget.settings, contentScale);
  }
  if (widget == nullptr) {
    return;
  }

  widget->create();
  // A card draws at its grid box; every other widget is scaled down into it.
  if (card) {
    widget->setBox(placed.box.width, placed.box.height);
  } else {
    widget->setFitLimit(placed.box.width, placed.box.height);
  }
  ScaledRenderer measureRenderer(*m_renderContext, output.configuredScale());
  widget->update(measureRenderer);
  widget->layout(measureRenderer);

  const float intrinsicWidth = std::max(1.0F, widget->intrinsicWidth());
  const float intrinsicHeight = std::max(1.0F, widget->intrinsicHeight());
  const WidgetTransformClippedGeometry geometry =
      fitInBox(placed.box, intrinsicWidth, intrinsicHeight, output).geometry;

  auto surfaceConfig = LayerSurfaceConfig{
      .nameSpace = desktopWidgetNamespace(placed.widget),
      .layer = LayerShellLayer::Bottom,
      .anchor = LayerShellAnchor::Top | LayerShellAnchor::Left,
      .width = geometry.surfaceWidth,
      .height = geometry.surfaceHeight,
      .exclusiveZone = -1,
      .marginTop = geometry.marginTop,
      .marginLeft = geometry.marginLeft,
      // A card's buttons take the keyboard.
      .keyboard = card ? LayerShellKeyboard::OnDemand : LayerShellKeyboard::None,
      .defaultWidth = geometry.surfaceWidth,
      .defaultHeight = geometry.surfaceHeight,
  };

  auto instance = std::make_unique<DesktopWidgetInstance>();
  instance->placed = placed;
  instance->output = output.output;
  instance->card = card;
  instance->widget = std::move(widget);
  instance->intrinsicWidth = intrinsicWidth;
  instance->intrinsicHeight = intrinsicHeight;

  instance->surface = std::make_unique<LayerSurface>(*m_wayland, std::move(surfaceConfig));
  instance->surface->setRenderContext(m_renderContext);
  instance->surface->setAnimationManager(&instance->animations);

  auto* rawInstance = instance.get();
  instance->widget->setAnimationManager(&instance->animations);
  instance->widget->setUpdateCallback([rawInstance] {
    if (rawInstance->surface != nullptr) {
      rawInstance->surface->requestUpdateOnly();
    }
  });
  instance->widget->setLayoutCallback([rawInstance] {
    if (rawInstance->surface != nullptr) {
      rawInstance->surface->requestUpdate();
    }
  });
  instance->widget->setRedrawCallback([rawInstance] {
    if (rawInstance->surface != nullptr) {
      rawInstance->surface->requestRedraw();
    }
  });
  instance->widget->setFrameTickRequestCallback([rawInstance] {
    if (rawInstance->surface != nullptr) {
      rawInstance->surface->requestFrameTick();
    }
  });

  instance->surface->setPresenceChangedCallback([this, rawInstance](SurfacePresence presence) {
    if (rawInstance->widget != nullptr) {
      // A widget frees its textures when it is not shown.
      m_renderContext->makeCurrent(rawInstance->surface->renderTarget());
      rawInstance->widget->setShown(presence == SurfacePresence::Shown);
    }
  });
  instance->surface->setConfigureCallback([rawInstance](std::uint32_t /*width*/, std::uint32_t /*height*/) {
    rawInstance->surface->requestLayout();
  });
  instance->surface->setPrepareFrameCallback([this, rawInstance](bool needsUpdate, bool needsLayout) {
    prepareFrame(*rawInstance, needsUpdate, needsLayout);
  });
  instance->surface->setFrameTickCallback([this, rawInstance](float deltaMs) {
    if (rawInstance->widget == nullptr || rawInstance->surface == nullptr || m_renderContext == nullptr) {
      return;
    }
    if (!rawInstance->widget->needsFrameTick()) {
      return;
    }
    m_renderContext->makeCurrent(rawInstance->surface->renderTarget());
    Renderer& renderer = rawInstance->surface->renderTarget().renderer();
    rawInstance->widget->onFrameTick(deltaMs, renderer);
  });

  if (!instance->surface->initialize(output.output)) {
    kLog.warn("desktop widgets host: failed to initialize widget {} on {}", placed.widget.id, placed.screen);
    return;
  }

  // The pre-surface measurement above bound retained render state (owned Image
  // textures, the sticker's frame renderer) to the stack-local ScaledRenderer.
  // initialize() wired the surface's RenderTarget (renderer context + content
  // scale seeded from this output), so rebind the whole widget tree to that
  // stable view before the temporary dies.
  instance->widget->rebindRenderer(instance->surface->renderTarget().renderer());

  m_instances.push_back(std::move(instance));
}

void DesktopWidgetsHost::buildScene(DesktopWidgetInstance& instance) {
  if (instance.sceneRoot == nullptr) {
    instance.sceneRoot = ui::node({});
    instance.glassConn = bindIslandTone(instance.sceneRoot, [inst = &instance] {
      if (inst->surface != nullptr) {
        inst->surface->requestLayout();
      }
    });
    instance.sceneRoot->setAnimationManager(&instance.animations);

    auto transformNode = ui::node({});
    instance.transformNode = instance.sceneRoot->addChild(std::move(transformNode));
    if (instance.widget != nullptr) {
      instance.transformNode->addChild(instance.widget->releaseRoot());
    }

    instance.inputDispatcher.setSceneRoot(instance.sceneRoot.get());
    if (m_wayland != nullptr) {
      instance.inputDispatcher.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
        m_wayland->setCursorShape(serial, std::to_underlying(shape));
      });
    }

    if (instance.surface != nullptr) {
      instance.surface->setSceneRoot(instance.sceneRoot.get());
    }
  }
}

void DesktopWidgetsHost::updateWallpaperMask(DesktopWidgetInstance& instance) {
  if (instance.surface == nullptr || m_wayland == nullptr || m_config == nullptr || m_textureCache == nullptr) {
    return;
  }

  const auto maskIt = m_wallpaperMasks.find(instance.placed.screen);
  const WaylandOutput* output = desktop_widgets::findOutputByKey(*m_wayland, instance.placed.screen);
  if (maskIt == m_wallpaperMasks.end()
      || !maskIt->second.validated
      || output == nullptr
      || m_config->getWallpaperPath(instance.placed.screen) != maskIt->second.descriptor.wallpaperPath) {
    instance.surface->setWallpaperMask(std::nullopt);
    return;
  }

  const auto fillMode = m_config->config().wallpaper.fillMode;
  maskIt->second.mask.setCoverage(wallpaperTextureCoverage(m_wayland->outputs(), output->name, fillMode));
  const TextureHandle texture = maskIt->second.mask.texture();
  if (!texture.valid() || texture.width <= 0 || texture.height <= 0) {
    instance.surface->setWallpaperMask(std::nullopt);
    return;
  }

  const WallpaperSpanParams span = fillMode == WallpaperFillMode::Span
      ? computeWallpaperSpanParams(m_wayland->outputs(), output->name)
      : WallpaperSpanParams{};
  instance.surface->setWallpaperMask(
      WallpaperMaskDrawParams{
          .texture = texture.id,
          .surfaceWidth = static_cast<float>(instance.surface->width()),
          .surfaceHeight = static_cast<float>(instance.surface->height()),
          .surfaceOffsetX = static_cast<float>(instance.surface->marginLeft()),
          .surfaceOffsetY = static_cast<float>(instance.surface->marginTop()),
          .outputWidth = desktop_widgets::outputLogicalWidth(*output),
          .outputHeight = desktop_widgets::outputLogicalHeight(*output),
          .imageWidth = static_cast<float>(texture.width),
          .imageHeight = static_cast<float>(texture.height),
          .fillMode = static_cast<float>(fillMode),
          .span = span,
          .revision = maskIt->second.revision,
      }
  );
}

void DesktopWidgetsHost::prepareFrame(DesktopWidgetInstance& instance, bool needsUpdate, bool needsLayout) {
  if (instance.widget == nullptr || instance.surface == nullptr || m_renderContext == nullptr) {
    return;
  }

  m_renderContext->makeCurrent(instance.surface->renderTarget());
  Renderer& renderer = instance.surface->renderTarget().renderer();

  buildScene(instance);

  const float baseUiScale = m_config != nullptr ? m_config->config().accessibility.uiScale : 1.0F;
  instance.widget->setContentScale(desktop_widgets::widgetContentScale(baseUiScale));
  if (instance.card) {
    instance.widget->setBox(instance.placed.box.width, instance.placed.box.height);
  } else {
    instance.widget->setFitLimit(instance.placed.box.width, instance.placed.box.height);
  }

  if (needsUpdate) {
    instance.widget->update(renderer);
  }
  if (needsLayout) {
    instance.widget->layout(renderer);
    instance.intrinsicWidth = std::max(1.0F, instance.widget->intrinsicWidth());
    instance.intrinsicHeight = std::max(1.0F, instance.widget->intrinsicHeight());
  }

  const WaylandOutput* output =
      m_wayland != nullptr ? desktop_widgets::findOutputByKey(*m_wayland, instance.placed.screen) : nullptr;
  if (output == nullptr) {
    return;
  }
  const auto [scale, geometry] =
      fitInBox(instance.placed.box, instance.intrinsicWidth, instance.intrinsicHeight, *output);
  const float shownWidth = instance.intrinsicWidth * scale;
  const float shownHeight = instance.intrinsicHeight * scale;

  if (instance.surface->width() != geometry.surfaceWidth || instance.surface->height() != geometry.surfaceHeight) {
    instance.surface->requestSize(geometry.surfaceWidth, geometry.surfaceHeight);
  }
  instance.surface->setMargins(geometry.marginTop, 0, 0, geometry.marginLeft);
  updateWallpaperMask(instance);

  if (instance.sceneRoot != nullptr) {
    instance.sceneRoot->setFrameSize(
        static_cast<float>(instance.surface->width()), static_cast<float>(instance.surface->height())
    );
  }
  if (instance.transformNode != nullptr) {
    instance.transformNode->setFrameSize(instance.intrinsicWidth, instance.intrinsicHeight);
    instance.transformNode->setPosition(
        geometry.contentOffsetX - instance.intrinsicWidth * 0.5F,
        geometry.contentOffsetY - instance.intrinsicHeight * 0.5F
    );
    instance.transformNode->setScale(scale);
  }

  if (instance.widget->needsFrameTick()) {
    instance.surface->requestFrameTick();
  }

  if (instance.widget->hasVisibleBackground()) {
    const std::optional<float> themedTint = instance.widget->themedGlassTint();
    glass::Material material = Style::islandGlassUntinted();
    if (themedTint) {
      material.tint = *themedTint;
    }
    const bool compositorTint = instance.surface->setGlassCard(GlassCard{
        .rect = {geometry.contentOffsetX - shownWidth * 0.5F, geometry.contentOffsetY - shownHeight * 0.5F,
                 shownWidth, shownHeight},
        .radius = instance.widget->backgroundRadius() * scale,
        .material = material,
        .node = themedTint ? instance.sceneRoot.get() : nullptr,
        .role = themedTint ? std::optional(glass::Role::Module) : std::nullopt,
        .inkRoot = themedTint ? instance.sceneRoot.get() : nullptr,
    });
    instance.widget->setGlassDrawn(themedTint && compositorTint);
    instance.glass.apply(*instance.surface, GlassSurface::Kind::Shape);
  } else {
    instance.surface->clearGlassCard();
  }
}

bool DesktopWidgetsHost::onPointerEvent(const PointerEvent& event) {
  if (!m_visible || m_instances.empty())
    return false;

  wl_surface* eventSurface = WaylandSurface::wlOf(event.surface);
  if (eventSurface == nullptr && m_wayland != nullptr)
    eventSurface = m_wayland->lastPointerSurface();

  DesktopWidgetInstance* target = nullptr;
  for (auto& instance : m_instances) {
    if (instance->surface != nullptr && instance->surface->wlSurface() == eventSurface) {
      target = instance.get();
      break;
    }
  }
  if (target == nullptr)
    return false;

  switch (event.type) {
  case PointerEvent::Type::Enter:
    target->inputDispatcher.pointerEnter(static_cast<float>(event.sx), static_cast<float>(event.sy), event.serial);
    break;
  case PointerEvent::Type::Leave:
    target->inputDispatcher.pointerLeave();
    break;
  case PointerEvent::Type::Motion:
    target->inputDispatcher.pointerMotion(static_cast<float>(event.sx), static_cast<float>(event.sy), event.serial);
    break;
  case PointerEvent::Type::Button:
    target->inputDispatcher.pointerButton(
        static_cast<float>(event.sx), static_cast<float>(event.sy), event.button, event.pressed, event.serial,
        event.time, event.touch
    );
    break;
  case PointerEvent::Type::Axis:
    target->inputDispatcher.pointerAxis(
        static_cast<float>(event.sx), static_cast<float>(event.sy), event.axis, event.axisSource, event.axisValue,
        event.axisDiscrete, event.axisValue120, event.axisLines
    );
    break;
  }

  redrawAfterInput(*target);
  return true;
}
