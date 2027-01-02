#include "shell/lockscreen/lockscreen_widgets_host.h"
#include "widgets/plugin_setting_specs.h"

#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "render/render_context.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "core/log.h"
#include "scripting/pixel_stream_view.h"
#include "scripting/plugin_registry.h"
#include "scripting/script_api_context.h"
#include "widgets/desktop_widget_layout.h"
#include "lockscreen/lock_wallpaper.h"
#include "shell/desktop/glass_clock_widget.h"
#include "shell/desktop/widget_catalogue.h"
#include "shell/lockscreen/lock_screen.h"
#include "shell/lockscreen/lock_surface.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/plugin_id.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <wayland-client-protocol.h>

namespace {

  constexpr Logger kLog("lock-widgets");
  // The helper starts after the first lock frame is out; slots show the placeholder until then.
  constexpr std::chrono::milliseconds kHelperStartDelay{250};
  constexpr int kMaxHelperRestarts = 3;
  constexpr const float& kPlaceholderRadius = Tokens::radiusR16;

} // namespace

LockscreenWidgetsHost::LockscreenWidgetsHost() = default;

LockscreenWidgetsHost::~LockscreenWidgetsHost() { hide(); }

void LockscreenWidgetsHost::initialize(const DesktopWidgetServices& services) {
  m_wayland = &services.wayland;
  m_config = services.config;
  m_renderContext = services.renderContext;
  m_factory = std::make_unique<DesktopWidgetFactory>(services.runtime);
  m_scriptApi = services.runtime.scriptDeps.scriptApi;
  m_layout.initialize(m_renderContext, m_config, services.wayland);
}

void LockscreenWidgetsHost::show(const LockscreenWidgetsSnapshot& snapshot, LockScreen& lockScreen) {
  m_snapshot = snapshot;
  m_visible = true;
  m_helperRestarts = 0;
  syncSurfaces(lockScreen);
}

void LockscreenWidgetsHost::hide() {
  m_helperTimer.stop();
  m_helper.stop();
  m_helperRestarts = 0;
  for (auto& instance : m_instances) {
    if (instance->widget != nullptr) {
      instance->widget->setFrameTickRequestCallback(nullptr);
      instance->widget->setUpdateCallback(nullptr);
      instance->widget->setLayoutCallback(nullptr);
      instance->widget->setRedrawCallback(nullptr);
    }
    detachFromSurface(*instance);
  }
  m_visible = false;
  m_instances.clear();
}

void LockscreenWidgetsHost::rebuild(const LockscreenWidgetsSnapshot& snapshot, LockScreen& lockScreen) {
  m_snapshot = snapshot;
  if (!m_visible) {
    return;
  }
  syncSurfaces(lockScreen);
}

void LockscreenWidgetsHost::reloadPluginWidgets(LockScreen& lockScreen) {
  if (!m_visible) {
    return;
  }
  // Match on the id syntax, not the registry: a plugin disabled by this reload has
  // already left the registry, and its instances must go down with it.
  const auto before = m_instances.size();
  std::erase_if(m_instances, [this](std::unique_ptr<WidgetInstance>& instance) {
    if (!scripting::isValidPluginEntryId(instance->placed.widget.type)) {
      return false;
    }
    detachFromSurface(*instance);
    return true;
  });
  if (m_instances.size() == before) {
    return;
  }
  syncSurfaces(lockScreen);
}

void LockscreenWidgetsHost::onOutputChange(LockScreen& lockScreen) {
  if (!m_visible) {
    return;
  }
  syncSurfaces(lockScreen);
}

void LockscreenWidgetsHost::onSecondTick() {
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
      instance->surface->requestUpdate();
    }
  }
}

bool LockscreenWidgetsHost::wantsSecondTicks() const {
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

LockscreenWidgetsHost::WidgetInstance* LockscreenWidgetsHost::findInstance(const std::string& id) {
  for (auto& instance : m_instances) {
    if (instance->placed.widget.id == id) {
      return instance.get();
    }
  }
  return nullptr;
}

void LockscreenWidgetsHost::eraseInstance(const std::string& id) {
  std::erase_if(m_instances, [this, &id](std::unique_ptr<WidgetInstance>& instance) {
    if (instance->placed.widget.id != id) {
      return false;
    }
    detachFromSurface(*instance);
    return true;
  });
}

LockSurface* LockscreenWidgetsHost::findSurfaceForOutput(LockScreen& lockScreen, const std::string& outputKey) const {
  LockSurface* found = nullptr;
  lockScreen.forEachSurface([&](LockSurface& surface) {
    if (found != nullptr || m_wayland == nullptr) {
      return;
    }
    const WaylandOutput* output = m_wayland->findOutputByWl(surface.output());
    if (output == nullptr) {
      return;
    }
    if (desktop_widgets::outputKey(*output) == outputKey) {
      found = &surface;
    }
  });
  return found;
}

void LockscreenWidgetsHost::syncSurfaces(LockScreen& lockScreen) {
  if (!m_visible || m_wayland == nullptr || m_renderContext == nullptr || m_factory == nullptr) {
    return;
  }

  const std::vector<desktop_widgets::PlacedWidget> wanted = m_layout.place(m_snapshot);
  const auto rankOf = [&wanted](const std::string& id) {
    return std::ranges::find(wanted, id, [](const auto& placed) -> const std::string& { return placed.widget.id; })
        - wanted.begin();
  };
  std::erase_if(m_instances, [&](std::unique_ptr<WidgetInstance>& instance) {
    if (instance->wallpaper) {
      return false;
    }
    if (rankOf(instance->placed.widget.id) == std::ssize(wanted)) {
      detachFromSurface(*instance);
      return true;
    }
    return instance->surface == nullptr;
  });

  for (const desktop_widgets::PlacedWidget& placed : wanted) {
    LockSurface* surface = findSurfaceForOutput(lockScreen, placed.screen);
    if (surface == nullptr) {
      eraseInstance(placed.widget.id);
      continue;
    }

    WidgetInstance* existing = findInstance(placed.widget.id);
    if (existing == nullptr) {
      createInstance(placed, *surface);
      continue;
    }

    // A card of another shape is another design, and a plugin slot's frame size is its box.
    const desktop_widgets::PlacedWidget& now = existing->placed;
    const bool sameSize = now.box.width == placed.box.width && now.box.height == placed.box.height;
    if (now.widget.type != placed.widget.type
        || now.widget.settings != placed.widget.settings
        || existing->surface != surface
        || (existing->card && desktop_edit::shapeOf(now.widget) != desktop_edit::shapeOf(placed.widget))
        || (existing->stream != nullptr && !sameSize)) {
      eraseInstance(placed.widget.id);
      createInstance(placed, *surface);
      continue;
    }

    if (now.widget != placed.widget || now.box != placed.box) {
      existing->placed = placed;
      surface->requestLayout();
    }
  }

  // One that was made again keeps its place among the others.
  const auto rank = [&rankOf](const std::unique_ptr<WidgetInstance>& instance) {
    return rankOf(instance->placed.widget.id);
  };
  std::ranges::stable_sort(m_instances, {}, rank);
  for (const auto& instance : m_instances) {
    if (!instance->wallpaper && instance->transformNode != nullptr) {
      instance->transformNode->setZIndex(static_cast<int>(rank(instance)));
    }
  }

  syncWallpapers(lockScreen);
  lockScreen.forEachSurface([&](LockSurface& surface) { surface.setWidgetsHost(this); });
  applyStreamPause();
}

void LockscreenWidgetsHost::syncWallpapers(LockScreen& lockScreen) {
  std::vector<desktop_widgets::PlacedWidget> wanted;
  std::vector<LockSurface*> surfaces;
  lockScreen.forEachSurface([&](LockSurface& surface) {
    const WaylandOutput* output = m_wayland->findOutputByWl(surface.output());
    if (output == nullptr || surface.isBlackout()) {
      return;
    }
    const std::string path = lockScreen.wallpaperPathForOutput(output->connectorName);
    desktop_widgets::PlacedWidget placed{.widget = {}, .screen = desktop_widgets::outputKey(*output), .box = {}};
    placed.widget.type = lock_wallpaper::liveType(path);
    if (placed.widget.type.empty()) {
      return;
    }
    placed.widget.id = "@wallpaper:" + output->connectorName;
    placed.widget.settings.emplace("path", path);
    wanted.push_back(std::move(placed));
    surfaces.push_back(&surface);
  });
  std::erase_if(m_instances, [&](std::unique_ptr<WidgetInstance>& instance) {
    if (!instance->wallpaper) {
      return false;
    }
    for (std::size_t i = 0; i < wanted.size(); ++i) {
      if (wanted[i].widget == instance->placed.widget && surfaces[i] == instance->surface) {
        return false;
      }
    }
    detachFromSurface(*instance);
    return true;
  });
  for (std::size_t i = 0; i < wanted.size(); ++i) {
    if (findInstance(wanted[i].widget.id) == nullptr) {
      createStreamInstance(wanted[i], *surfaces[i], true);
    }
  }
}

void LockscreenWidgetsHost::sizeWidget(WidgetInstance& instance) const {
  const float uiScale = desktop_widgets::widgetContentScale(
      m_config != nullptr ? accessibilitySettings(m_config->config()).uiScale : 1.0F
  );
  const desktop_widgets::WidgetBox& box = instance.placed.box;
  instance.widget->setContentScale(desktop_edit::contentScaleOf(instance.placed.widget, uiScale));
  if (instance.card) {
    instance.widget->setBox(box.width, box.height);
  } else {
    instance.widget->setGridBox(box.width, box.height);
  }
}

void LockscreenWidgetsHost::createInstance(const desktop_widgets::PlacedWidget& placed, LockSurface& surface) {
  if (m_factory == nullptr || m_renderContext == nullptr) {
    return;
  }
  const GridWidgetState& state = placed.widget;
  // Plugin code, user shaders and video decode run only in the lock helper.
  if (scripting::isValidPluginEntryId(state.type) || state.type == "shader" || state.type == "video") {
    createStreamInstance(placed, surface);
    return;
  }

  auto widget = m_factory->createCard(state.type, state.settings, 1.0F, desktop_edit::shapeOf(state));
  const bool card = widget != nullptr;
  if (!card) {
    widget = m_factory->create(state.type, state.settings, 1.0F);
  }
  if (widget == nullptr) {
    return;
  }

  auto instance = std::make_unique<WidgetInstance>();
  instance->placed = placed;
  instance->card = card;
  instance->surface = &surface;
  instance->widget = std::move(widget);
  instance->widget->create();
  sizeWidget(*instance);
  if (auto* glass = dynamic_cast<DesktopGlassClock*>(instance->widget.get()); glass != nullptr) {
    glass->useOnLock();
    instance->glass = glass;
    instance->depth = surface.glass().makeDepth();
  } else if (desktop_edit::standsBehind(state)) {
    instance->pictureDepth = std::make_unique<PictureDepth>(surface.glass().makeDepth());
  }

  if (surface.renderTarget().isReady()) {
    m_renderContext->makeCurrent(surface.renderTarget());
    Renderer& renderer = surface.renderTarget().renderer();
    instance->widget->update(renderer);
    instance->widget->layout(renderer);
  }
  instance->intrinsicWidth = std::max(1.0F, instance->widget->intrinsicWidth());
  instance->intrinsicHeight = std::max(1.0F, instance->widget->intrinsicHeight());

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
  instance->widget->setFrameTickRequestCallback([this, rawInstance] {
    if (rawInstance->surface != nullptr) {
      syncSurfaceFrameTick(rawInstance->surface);
      rawInstance->surface->requestFrameTick();
    }
  });

  attachToSurface(*instance);
  m_instances.push_back(std::move(instance));
}

void LockscreenWidgetsHost::attachToSurface(WidgetInstance& instance) {
  if (instance.surface == nullptr || instance.widget == nullptr) {
    return;
  }

  Node* layer = instance.surface->widgetLayer();
  if (layer == nullptr) {
    return;
  }

  auto transformNode = ui::node({});
  transformNode->setAnimationManager(&instance.animations);
  // A press on a locked screen may play or pause, and nothing else: others run commands and open apps.
  transformNode->setHitTestVisible(instance.placed.widget.type == "media_player");
  instance.transformNode = layer->addChild(std::move(transformNode));
  instance.transformNode->addChild(instance.widget->releaseRoot());

  syncSurfaceFrameTick(instance.surface);
  instance.surface->requestLayout();
}

void LockscreenWidgetsHost::syncSurfaceFrameTick(LockSurface* surfacePtr) {
  if (surfacePtr == nullptr) {
    return;
  }

  const bool hasWidgets = std::ranges::any_of(m_instances, [&](const auto& instance) {
    return instance->surface == surfacePtr && instance->widget != nullptr;
  });
  if (!hasWidgets) {
    surfacePtr->useLiveTicks();
    return;
  }

  auto* host = this;
  surfacePtr->setFrameTickCallback([host, surfacePtr](float deltaMs) {
    surfacePtr->tickLivePicture();
    if (host->m_renderContext == nullptr) {
      return;
    }
    host->m_renderContext->makeCurrent(surfacePtr->renderTarget());
    Renderer& renderer = surfacePtr->renderTarget().renderer();

    bool needsRedraw = false;
    for (auto& instance : host->m_instances) {
      if (instance->surface != surfacePtr) {
        continue;
      }
      instance->animations.tick(deltaMs);
      needsRedraw = needsRedraw || instance->animations.hasActive();
    }

    bool needsContinuousRedraw = needsRedraw;
    for (auto& instance : host->m_instances) {
      if (instance->surface != surfacePtr || instance->widget == nullptr || !instance->widget->needsFrameTick()) {
        continue;
      }
      instance->widget->onFrameTick(deltaMs, renderer);
      needsContinuousRedraw = true;
    }

    if (needsContinuousRedraw) {
      surfacePtr->requestRedraw();
    }
  });
}

void LockscreenWidgetsHost::detachFromSurface(WidgetInstance& instance) {
  LockSurface* surface = instance.surface;

  if (instance.transformNode != nullptr && surface != nullptr) {
    if (Node* layer = instance.transformNode->parent(); layer != nullptr) {
      (void)layer->removeChild(instance.transformNode);
    }
    instance.transformNode = nullptr;
  }
  instance.surface = nullptr;

  if (surface != nullptr) {
    syncGlass(*surface);
    syncSurfaceFrameTick(surface);
  }
}

void LockscreenWidgetsHost::syncGlass(LockSurface& surface) {
  std::vector<LockGlass::Placed> placed;
  for (const auto& instance : m_instances) {
    if (instance->surface != &surface || instance->widget == nullptr) {
      continue;
    }
    LockGlass::Placed each{
        .widget = instance->widget.get(),
        .node = instance->transformNode,
        .text = {},
        .depth = instance->pictureDepth.get(),
    };
    if (instance->glass != nullptr) {
      each.text = {.clock = instance->glass, .depth = instance->depth.get(), .node = instance->transformNode};
    }
    placed.push_back(each);
  }
  surface.glass().setPlaced(std::move(placed));
}

void LockscreenWidgetsHost::prepareFrame(LockSurface& surface, bool needsUpdate, bool needsLayout) {
  if (!m_visible || m_renderContext == nullptr) {
    return;
  }

  m_renderContext->makeCurrent(surface.renderTarget());
  Renderer& renderer = surface.renderTarget().renderer();

  const auto surfaceW =static_cast<float>(surface.width());
  const auto surfaceH = static_cast<float>(surface.height());

  Node* layer = surface.widgetLayer();
  if (layer != nullptr) {
    layer->setPosition(0.0F, 0.0F);
    layer->setSize(surfaceW, surfaceH);
  }
  if (Node* live = surface.liveWallpaperLayer(); live != nullptr) {
    live->setPosition(0.0F, 0.0F);
    live->setSize(surfaceW, surfaceH);
  }

  for (auto& instance : m_instances) {
    if (instance->surface != &surface || (instance->widget == nullptr && instance->stream == nullptr)) {
      continue;
    }
    if (instance->wallpaper) {
      // The helper renders at the surface size: a new size needs a new helper slot.
      if ((instance->intrinsicWidth != surfaceW || instance->intrinsicHeight != surfaceH) && surfaceW > 0.0F
          && surfaceH > 0.0F) {
        instance->intrinsicWidth = surfaceW;
        instance->intrinsicHeight = surfaceH;
        instance->stream->setSize(surfaceW, surfaceH);
        if (!m_helperTimer.active()) {
          scheduleHelper(kHelperStartDelay);
        }
      }
      instance->placed.box = {0.0F, 0.0F, surfaceW, surfaceH};
    }
    const desktop_widgets::WidgetBox& box = instance->placed.box;
    if (instance->widget == nullptr) {
      if (instance->streamScale > 0.0F && instance->streamScale != surface.renderTarget().contentScale()
          && !m_helperTimer.active()) {
        scheduleHelper(kHelperStartDelay);
      }
      instance->transformNode->setFrameSize(instance->intrinsicWidth, instance->intrinsicHeight);
      instance->transformNode->setPosition(box.x, box.y);
      // No DesktopWidget lays this subtree out, and the stream view uploads its frames in layout.
      instance->transformNode->layout(renderer);
      continue;
    }

    sizeWidget(*instance);

    if (instance->glass != nullptr && needsLayout) {
      instance->glass->setPlace(surfaceW, surfaceH, box);
      instance->glass->setBackdropLuma(surface.wallpaperLuma(surfaceW, surfaceH));
    }

    if (needsUpdate) {
      instance->widget->update(renderer);
    }
    if (needsLayout) {
      instance->widget->layout(renderer);
      instance->intrinsicWidth = std::max(1.0F, instance->widget->intrinsicWidth());
      instance->intrinsicHeight = std::max(1.0F, instance->widget->intrinsicHeight());
    }

    if (instance->transformNode == nullptr) {
      continue;
    }

    // In the middle of its box, on whole pixels as its glass is, and no larger than it. A node scales about its middle.
    const float width = instance->intrinsicWidth;
    const float height = instance->intrinsicHeight;
    instance->transformNode->setFrameSize(width, height);
    instance->transformNode->setPosition(
        std::round(box.x + (box.width - width) * 0.5F), std::round(box.y + (box.height - height) * 0.5F)
    );
    const float scale = std::min({1.0F, box.width / width, box.height / height});
    instance->transformNode->setScale(scale, scale);
  }

  syncGlass(surface);

  // Mirror the desktop host: widgets like sysmon drive updates from frame ticks.
  const bool needsFrameTick = std::ranges::any_of(m_instances, [&surface](const auto& instance) {
    return instance != nullptr
        && instance->surface == &surface
        && instance->widget != nullptr
        && instance->widget->needsFrameTick();
  });
  if (needsFrameTick) {
    surface.requestFrameTick();
  }
}

void LockscreenWidgetsHost::createStreamInstance(
    const desktop_widgets::PlacedWidget& placed, LockSurface& surface, bool wallpaper
) {
  auto instance = std::make_unique<WidgetInstance>();
  instance->placed = placed;
  instance->surface = &surface;
  instance->wallpaper = wallpaper;
  if (wallpaper) {
    instance->intrinsicWidth = std::max(1.0F, static_cast<float>(surface.width()));
    instance->intrinsicHeight = std::max(1.0F, static_cast<float>(surface.height()));
  } else {
    instance->intrinsicWidth = std::max(1.0F, placed.box.width);
    instance->intrinsicHeight = std::max(1.0F, placed.box.height);
  }

  auto transformNode = ui::node({});
  transformNode->setAnimationManager(&instance->animations);
  if (!wallpaper) {
    auto placeholder = std::make_unique<RectNode>();
    placeholder->setSize(instance->intrinsicWidth, instance->intrinsicHeight);
    placeholder->setStyle({.fill = colorForRole(ColorRole::Fill1), .radius = kPlaceholderRadius});
    instance->placeholder = transformNode->addChild(std::move(placeholder));
  }
  auto stream = std::make_unique<PixelStreamView>();
  stream->setSize(instance->intrinsicWidth, instance->intrinsicHeight);
  instance->stream = static_cast<PixelStreamView*>(transformNode->addChild(std::move(stream)));

  if (Node* layer = wallpaper ? surface.liveWallpaperLayer() : surface.widgetLayer(); layer != nullptr) {
    instance->transformNode = layer->addChild(std::move(transformNode));
  }
  m_instances.push_back(std::move(instance));
  surface.requestLayout();
  scheduleHelper(kHelperStartDelay);
}

void LockscreenWidgetsHost::scheduleHelper(std::chrono::milliseconds delay) {
  m_helperTimer.start(delay, [this] { startHelper(); });
}

void LockscreenWidgetsHost::startHelper() {
  if (!m_visible) {
    return;
  }
  std::vector<WidgetInstance*> streams;
  std::vector<LockHelperProcess::Slot> slots;
  LockHelperProcess::StartData data;
  const float baseUiScale = m_config != nullptr ? accessibilitySettings(m_config->config()).uiScale : 1.0F;
  auto& registry = scripting::PluginRegistry::instance();
  for (auto& instance : m_instances) {
    if (instance->stream == nullptr || instance->surface == nullptr) {
      continue;
    }
    const std::string& type = instance->placed.widget.type;
    const std::string pluginId = type.substr(0, type.find(':'));
    if (const auto dir = registry.findPluginDir(pluginId); dir.has_value()) {
      const std::string source = dir->parent_path().string();
      if (std::ranges::find(data.pluginSources, source) == data.pluginSources.end()) {
        data.pluginSources.push_back(source);
      }
    }
    if (m_config != nullptr) {
      const auto& all = m_config->config().features.get<settings::PluginSettings>().byPlugin;
      if (const auto it = all.find(pluginId); it != all.end()) {
        data.pluginSettings.emplace(pluginId, it->second);
      }
    }
    slots.push_back({
        .type = type,
        .settings = instance->placed.widget.settings,
        .width = instance->intrinsicWidth,
        .height = instance->intrinsicHeight,
        .scale = instance->streamScale = instance->surface->renderTarget().contentScale(),
        .contentScale = desktop_widgets::widgetContentScale(baseUiScale),
    });
    streams.push_back(instance.get());
  }
  if (m_scriptApi != nullptr) {
    data.dark = m_scriptApi->isDarkMode();
    data.timeFormat = m_scriptApi->timeFormat();
    data.dateFormat = m_scriptApi->dateFormat();
  }

  const std::vector<int> fds = m_helper.start(slots, data);
  if (fds.empty() && !streams.empty()) {
    onStreamDropped();
  }
  for (std::size_t i = 0; i < streams.size(); ++i) {
    WidgetInstance* instance = streams[i];
    Node* placeholder = instance->placeholder;
    if (placeholder != nullptr) {
      placeholder->setVisible(true);
    }
    if (i >= fds.size()) {
      continue;
    }
    instance->stream->adopt(fds[i], instance->placed.widget.id,[this, placeholder](bool connected) {
      if (placeholder != nullptr) {
        placeholder->setVisible(!connected);
      }
      if (!connected) {
        onStreamDropped();
      }
    });
  }
  applyStreamPause();
}

void LockscreenWidgetsHost::setStreamsPaused(bool powerSaver, std::unordered_map<std::string, bool> outputPower) {
  m_powerSaver = powerSaver;
  m_outputPower = std::move(outputPower);
  applyStreamPause();
}

void LockscreenWidgetsHost::applyStreamPause() {
  for (const auto& instance : m_instances) {
    if (instance->surface == nullptr || m_wayland == nullptr) {
      continue;
    }
    const WaylandOutput* output = m_wayland->findOutputByWl(instance->surface->output());
    const auto power = output != nullptr ? m_outputPower.find(output->connectorName) : m_outputPower.end();
    const bool off = power != m_outputPower.end() && !power->second;
    if (instance->widget != nullptr) {
      instance->widget->setShown(!off);
    }
    if (instance->stream == nullptr) {
      continue;
    }
    // Power saver stops only the slots that draw every frame; plugin widgets keep updating.
    const std::string& type = instance->placed.widget.type;
    const bool animated = type == "video" || type == "shader";
    instance->stream->setPaused((m_powerSaver && animated) || off);
  }
}

void LockscreenWidgetsHost::onStreamDropped() {
  // Runs inside the stream's dispatch: restart from a timer, never here.
  if (m_helperTimer.active()) {
    return;
  }
  if (m_helperRestarts >= kMaxHelperRestarts) {
    kLog.warn("lock helper stopped {} times; plugin widgets stay blank until the next lock", m_helperRestarts);
    return;
  }
  ++m_helperRestarts;
  scheduleHelper(kHelperStartDelay * (1 << m_helperRestarts));
}
