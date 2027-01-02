#include "core/input/cursor_shape.h"
#include "shell/desktop_layer/desktop_widgets_host.h"

#include "shell/desktop/widget_catalogue.h"

#include "compositors/compositor_detect.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "net/uri.h"
#include "render/core/shared_texture_cache.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "shell/desktop/cards/photo_card.h"
#include "shell/desktop/cards/widget_card.h"
#include "shell/desktop/glass_clock_widget.h"
#include "wallpaper/shown_wallpaper.h"
#include "wallpaper/wallpaper_geometry.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/style.h"
#include "util/plugin_id.h"
#include "wallpaper/wallpaper_choices.h"
#include "wallpaper/wallpaper_depth.h"
#include "wallpaper/wallpaper_settings.h"
#include "wayland/drag_and_drop.h"
#include "wayland/layer_surface.h"
#include "wayland/wayland_connection.h"
#include "wayland/wayland_seat.h"
#include "widgets/desktop_widget_layout.h"
#include "widgets/widget_transform.h"

#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>
#include <string>
#include <string_view>
#include <vector>

namespace {

  constexpr Logger kLog("desktop");
  // The pointer moves this far before a press is a drag, as in edit mode.
  constexpr float kDragSlop = 8.0F;

  struct BoxFit {
    float scale = 1.0F;
    WidgetTransformClippedGeometry geometry;
  };

  // The content inside its box: scaled down to fit, and up only while its handle is held.
  float fitScale(const desktop_widgets::WidgetBox& box, float width, float height, bool stretched) {
    const float scale = std::min(box.width / width, box.height / height);
    return stretched ? scale : std::min(1.0F, scale);
  }

  BoxFit fitInBox(
      const desktop_widgets::WidgetBox& box, float width, float height, const WaylandOutput& output,
      bool stretched = false
  ) {
    const float scale = fitScale(box, width, height, stretched);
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

void DesktopWidgetsHost::DropTargetRelease::operator()(wl_surface* surface) const {
  if (DragAndDrop* dnd = wayland->dragAndDrop(); dnd != nullptr) {
    dnd->clearTarget(surface);
  }
}

void DesktopWidgetsHost::initialize(const DesktopWidgetServices& services) {
  m_wayland = &services.wayland;
  m_config = services.config;
  m_renderContext = services.renderContext;
  m_textureCache = services.textureCache;
  m_factory = std::make_unique<DesktopWidgetFactory>(services.runtime);
  m_wallpaper = services.wallpaper;
  if (m_wallpaper != nullptr) {
    m_wallpaperConn = m_wallpaper->changed().connect([this] {
      for (auto& instance : m_instances) {
        if (instance->surface == nullptr) {
          continue;
        }
        if (instance->clock != nullptr || instance->card) {
          instance->surface->requestLayout();
        } else if (instance->pictureDepth != nullptr) {
          instance->surface->requestPlacement();
        }
      }
      syncDepthWallpapers();
    });
  }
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
  return wallpaperTextureCoverage(m_wayland->outputs(), output->name, wallpaperSettings(m_config->config()).fillMode);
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
  endDrag(false);
  m_visible = false;
  m_instances.clear();
  syncDepthWallpapers();
}

void DesktopWidgetsHost::rebuild(std::vector<desktop_widgets::PlacedWidget> widgets) {
  m_widgets = std::move(widgets);
  if (m_visible) {
    syncInstances();
  }
  // A clock reads the time format and Reduce Transparency as it lays out.
  for (auto& instance : m_instances) {
    if (instance->surface == nullptr) {
      continue;
    }
    if (instance->clock != nullptr) {
      instance->surface->requestLayout();
    } else if (instance->pictureDepth != nullptr) {
      instance->surface->requestPlacement();
    }
  }
  refreshWallpaperMasks();
}

std::vector<std::string> DesktopWidgetsHost::depthWallpapers() const {
  std::vector<std::string> paths;
  if (m_wallpaper == nullptr || m_wayland == nullptr || Style::reduceTransparency()) {
    return paths;
  }
  for (const auto& instance : m_instances) {
    if (!desktop_edit::standsBehind(instance->placed.widget)) {
      continue;
    }
    const WaylandOutput* output = desktop_widgets::findOutputByKey(*m_wayland, instance->placed.screen);
    if (output == nullptr) {
      continue;
    }
    if (std::string picture = m_wallpaper->shownOn(output->connectorName).picture; !picture.empty()) {
      paths.push_back(std::move(picture));
    }
  }
  std::ranges::sort(paths);
  const auto repeated = std::ranges::unique(paths);
  paths.erase(repeated.begin(), repeated.end());
  return paths;
}

void DesktopWidgetsHost::syncDepthWallpapers() {
  std::vector<std::string> paths = depthWallpapers();
  if (paths == m_depthWallpapers) {
    return;
  }
  m_depthWallpapers = std::move(paths);
  if (m_onDepthWallpapers) {
    m_onDepthWallpapers();
  }
}

void DesktopWidgetsHost::onDepthMasksChanged() {
  for (auto& instance : m_instances) {
    if (instance->clock != nullptr && instance->surface != nullptr) {
      instance->clockDepth->forget();
      instance->clockGlass->depthChanged();
      instance->surface->requestLayout();
    }
    if (instance->pictureDepth != nullptr) {
      instance->pictureDepth->forget();
    }
  }
  if (m_onDepthNote) {
    m_onDepthNote();
  }
}

std::string_view DesktopWidgetsHost::depthNote(std::string_view id) const {
  const auto found = std::ranges::find_if(m_instances, [id](const auto& each) { return each->placed.widget.id == id; });
  if (found == m_instances.end() || !desktop_edit::standsBehind((*found)->placed.widget)) {
    return {};
  }
  const DesktopWidgetInstance& instance = **found;
  if (Style::reduceTransparency()) {
    return "desktop-widgets.style.depth-notes.transparency";
  }
  const WaylandOutput* output =
      m_wayland != nullptr ? desktop_widgets::findOutputByKey(*m_wayland, instance.placed.screen) : nullptr;
  if (output == nullptr || m_wallpaper == nullptr || !m_depthStatus) {
    return {};
  }
  const std::string picture = m_wallpaper->shownOn(output->connectorName).picture;
  if (picture.empty()) {
    return "desktop-widgets.style.depth-notes.still";
  }
  const ClockDepth::Answer answer = instance.clockDepth != nullptr ? instance.clockDepth->answer()
      : instance.pictureDepth != nullptr                           ? instance.pictureDepth->answer()
                                                                   : ClockDepth::Answer::Nothing;
  return depthNoteFor(m_depthStatus(picture), answer);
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

void DesktopWidgetsHost::restack() {
  if (!m_visible || m_instances.empty()) {
    return;
  }
  endDrag(false);
  m_instances.clear();
  syncInstances();
  refreshWallpaperMasks();
}

void DesktopWidgetsHost::onOutputChange() {
  endDrag(false);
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

  for (const auto& given : m_widgets) {
    if (!given.widget.enabled) {
      continue;
    }
    const desktop_widgets::PlacedWidget placed = lifted(given);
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

    const bool sameShape = desktop_edit::shapeOf(existing->placed.widget) == desktop_edit::shapeOf(placed.widget);
    const bool widgetDefinitionChanged = existing->placed.widget.type != placed.widget.type
        || existing->placed.widget.settings != placed.widget.settings
        || existing->placed.screen != placed.screen
        || !sameShape;

    if (widgetDefinitionChanged) {
      if (auto* photo = dynamic_cast<desktop_cards::PhotoCard*>(existing->widget.get());
          photo != nullptr && existing->placed.widget.type == placed.widget.type
          && existing->placed.screen == placed.screen && sameShape) {
        const std::string pathKey = "path";
        auto oldWithoutPath = existing->placed.widget.settings;
        auto newWithoutPath = placed.widget.settings;
        oldWithoutPath.erase(pathKey);
        newWithoutPath.erase(pathKey);
        if (oldWithoutPath == newWithoutPath) {
          existing->placed = placed;
          const auto it = placed.widget.settings.find(pathKey);
          const std::string nextPath =
              it != placed.widget.settings.end() && std::holds_alternative<std::string>(it->second)
              ? std::get<std::string>(it->second)
              : std::string{};
          photo->setPath(nextPath);
          continue;
        }
      }
      if (restyle(*existing, placed)) {
        continue;
      }
      std::erase_if(m_instances, [&id](const auto& instance) { return instance->placed.widget.id == id; });
      createInstance(placed, *output);
      continue;
    }

    if (!sameBox(existing->placed.box, placed.box)) {
      if (m_editing && (!m_lift || m_lift->id != id)) {
        const auto& from = existing->placed.box;
        existing->glideFrom = std::pair{
            from.x + from.width * 0.5F - (placed.box.x + placed.box.width * 0.5F),
            from.y + from.height * 0.5F - (placed.box.y + placed.box.height * 0.5F)
        };
        existing->glideCurve = DskSurfaceClient::Curve::SpringStandard;
      }
      existing->placed = placed;
      if (existing->surface != nullptr) {
        existing->surface->requestLayout();
      }
    }
  }
  syncStacking();
  syncDepthWallpapers();
}

void DesktopWidgetsHost::syncStacking() {
  // m_instances is in the order the surfaces lie now.
  std::vector<std::string_view> wanted;
  for (const auto& placed : m_widgets) {
    if (findInstance(placed.widget.id) != nullptr && !(m_lift && m_lift->id == placed.widget.id)) {
      wanted.push_back(placed.widget.id);
    }
  }
  if (m_lift && findInstance(m_lift->id) != nullptr) {
    wanted.push_back(m_lift->id);
  }
  std::size_t kept = 0;
  for (const auto& instance : m_instances) {
    if (kept < wanted.size() && instance->placed.widget.id == wanted[kept]) {
      ++kept;
    }
  }
  for (; kept < wanted.size(); ++kept) {
    const auto it = std::ranges::find_if(m_instances, [&](const auto& instance) {
      return instance->placed.widget.id == wanted[kept];
    });
    // A surface that comes back to its layer lies on top of it; no frame is drawn between the two.
    (*it)->surface->setLayer(LayerShellLayer::Background);
    (*it)->surface->setLayer(LayerShellLayer::Bottom);
    std::rotate(it, it + 1, m_instances.end());
  }
}

bool DesktopWidgetsHost::restyle(DesktopWidgetInstance& instance, const desktop_widgets::PlacedWidget& placed) {
  const GridWidgetState& shown = instance.placed.widget;
  if (instance.surface == nullptr
      || instance.widget == nullptr
      || shown.type != placed.widget.type
      || instance.placed.screen != placed.screen) {
    return false;
  }
  if (instance.clock != nullptr) {
    // Its place and its box follow with the layout.
    if (!desktop_clock::drawn(placed.widget.type, placed.widget.settings)) {
      return false;
    }
    instance.clock->setSettings(desktop_clock::settingsFrom(placed.widget.type, placed.widget.settings));
  } else {
    // A card and a plugin read their settings as they are made, and so does a widget that lost one.
    if (instance.card || desktop_edit::shapeOf(shown) != desktop_edit::shapeOf(placed.widget)
        || instance.sceneRoot == nullptr) {
      return false;
    }
    const bool lost = std::ranges::any_of(shown.settings, [&placed](const auto& setting) {
      return !placed.widget.settings.contains(setting.first);
    });
    if (lost) {
      return false;
    }
    m_renderContext->makeCurrent(instance.surface->renderTarget());
    Renderer& renderer = instance.surface->renderTarget().renderer();
    for (const auto& [key, value] : placed.widget.settings) {
      const auto before = shown.settings.find(key);
      if ((before == shown.settings.end() || before->second != value)
          && !instance.widget->applySetting(key, value, placed.widget.settings, renderer)) {
        return false;
      }
    }
  }
  instance.placed = placed;
  instance.surface->requestLayout();
  return true;
}

desktop_widgets::PlacedWidget DesktopWidgetsHost::lifted(const desktop_widgets::PlacedWidget& placed) const {
  desktop_widgets::PlacedWidget shown = placed;
  if (m_lift && m_lift->id == placed.widget.id) {
    if (m_lift->sized) {
      return *m_lift->sized;
    }
    shown.screen = m_lift->screen;
    shown.box.x = m_lift->x - shown.box.width * 0.5F;
    shown.box.y = m_lift->y - shown.box.height * 0.5F;
  }
  return shown;
}

void DesktopWidgetsHost::setEditing(bool editing) {
  if (m_editing == editing) {
    return;
  }
  endDrag(false);
  m_editing = editing;
  if (!editing) {
    m_lift.reset();
  }
  for (auto& instance : m_instances) {
    instance->glideFrom.reset();
    if (editing) {
      // What a widget holds is cancelled; no release reaches it.
      instance->inputDispatcher.pointerLeave();
      redrawAfterInput(*instance);
    }
    if (instance->widget != nullptr) {
      instance->widget->setEditorPreview(editing);
    }
    if (instance->card && instance->surface != nullptr) {
      instance->surface->setKeyboardInteractivity(editing ? LayerShellKeyboard::None : LayerShellKeyboard::OnDemand);
      instance->surface->noteUncommittedCommand();
    }
  }
  if (!editing) {
    syncInstances();
  }
}

void DesktopWidgetsHost::lift(const std::string& id, const std::string& screen, float x, float y) {
  m_lift = Lift{.id = id, .screen = screen, .x = x, .y = y};
  DesktopWidgetInstance* instance = findInstance(id);
  if (instance == nullptr || instance->placed.screen != screen) {
    // A layer surface stays on its output: on another screen the widget is made anew.
    syncInstances();
    return;
  }
  const WaylandOutput* output = desktop_widgets::findOutputByKey(*m_wayland, screen);
  if (output == nullptr || instance->surface == nullptr) {
    return;
  }
  syncStacking();
  instance->placed.box.x = x - instance->placed.box.width * 0.5F;
  instance->placed.box.y = y - instance->placed.box.height * 0.5F;
  const auto geometry =
      fitInBox(instance->placed.box, instance->intrinsicWidth, instance->intrinsicHeight, *output).geometry;
  // What stands in front of a widget is cut for where it is now.
  if (desktop_edit::standsBehind(instance->placed.widget)) {
    if (instance->clock != nullptr) {
      instance->surface->requestLayout();
    } else {
      instance->surface->requestPlacement();
    }
  }
  // Only the margins move, unless the screen's edge cuts the surface.
  if (instance->surface->width() != geometry.surfaceWidth || instance->surface->height() != geometry.surfaceHeight) {
    instance->surface->requestLayout();
    return;
  }
  instance->surface->setMargins(geometry.marginTop, 0, 0, geometry.marginLeft);
  instance->surface->noteUncommittedCommand();
}

void DesktopWidgetsHost::stretch(const desktop_widgets::PlacedWidget& placed) {
  const auto& box = placed.box;
  m_lift = Lift{placed.widget.id, placed.screen, box.x + box.width * 0.5F, box.y + box.height * 0.5F, placed};
  syncInstances();
}

bool DesktopWidgetsHost::isStretched(const DesktopWidgetInstance& instance) const {
  if (!instance.card || !instance.laidOut || !m_lift || !m_lift->sized || m_lift->id != instance.placed.widget.id) {
    return false;
  }
  // A box of other proportions is another layout.
  const float across = instance.placed.box.width / instance.intrinsicWidth;
  const float down = instance.placed.box.height / instance.intrinsicHeight;
  return std::abs(across - down) <= 0.02F * std::max(across, down);
}

float DesktopWidgetsHost::contentScaleOf(const desktop_widgets::PlacedWidget& placed) const {
  const float scale = desktop_widgets::widgetContentScale(
      m_config != nullptr ? accessibilitySettings(m_config->config()).uiScale : 1.0F
  );
  return desktop_edit::contentScaleOf(placed.widget, scale);
}

void DesktopWidgetsHost::endLift(DskSurfaceClient::Curve curve) {
  if (!m_lift) {
    return;
  }
  const Lift held = *m_lift;
  m_lift.reset();
  syncInstances();
  DesktopWidgetInstance* instance = findInstance(held.id);
  if (instance == nullptr || instance->surface == nullptr) {
    return;
  }
  if (instance->placed.screen == held.screen) {
    const auto& box = instance->placed.box;
    instance->glideFrom = std::pair{held.x - (box.x + box.width * 0.5F), held.y - (box.y + box.height * 0.5F)};
    instance->glideCurve = curve;
  }
  instance->surface->requestLayout();
}

std::optional<float> DesktopWidgetsHost::cornerRadiusOf(const std::string& id) const {
  const auto it = std::ranges::find_if(m_instances, [&id](const auto& instance) {
    return instance->placed.widget.id == id;
  });
  if (it == m_instances.end() || (*it)->widget == nullptr || !(*it)->widget->hasVisibleBackground()) {
    return std::nullopt;
  }
  const auto& instance = **it;
  return instance.widget->backgroundRadius()
      * fitScale(instance.placed.box, instance.intrinsicWidth, instance.intrinsicHeight, instance.stretched);
}

void DesktopWidgetsHost::createInstance(const desktop_widgets::PlacedWidget& placed, const WaylandOutput& output) {
  if (m_factory == nullptr || m_renderContext == nullptr) {
    return;
  }

  const float contentScale = contentScaleOf(placed);
  auto widget = m_factory->createCard(
      placed.widget.type, placed.widget.settings, contentScale, desktop_edit::shapeOf(placed.widget)
  );
  const bool card = widget != nullptr;
  if (!card) {
    widget = m_factory->create(placed.widget.type, placed.widget.settings, contentScale);
  }
  if (widget == nullptr) {
    return;
  }
  if (auto* photo = dynamic_cast<desktop_cards::PhotoCard*>(widget.get()); photo != nullptr) {
    const std::string widgetId = placed.widget.id;
    photo->setPathWriter([this, widgetId](const std::string& path) {
      if (m_writeSetting) {
        m_writeSetting(widgetId, "path", path);
      }
    });
  }

  widget->create();
  // A card draws at its grid box; every other widget takes it as setGridBox() says.
  if (card) {
    widget->setBox(placed.box.width, placed.box.height);
  } else {
    widget->setGridBox(placed.box.width, placed.box.height);
  }
  if (m_editing) {
    widget->setEditorPreview(true);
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
      .keyboard = card && !m_editing ? LayerShellKeyboard::OnDemand : LayerShellKeyboard::None,
      .defaultWidth = geometry.surfaceWidth,
      .defaultHeight = geometry.surfaceHeight,
  };

  auto instance = std::make_unique<DesktopWidgetInstance>();
  instance->host = this;
  instance->placed = placed;
  instance->output = output.output;
  instance->card = card;
  instance->clock = dynamic_cast<DesktopGlassClock*>(widget.get());
  instance->widget = std::move(widget);
  instance->intrinsicWidth = intrinsicWidth;
  instance->intrinsicHeight = intrinsicHeight;

  instance->surface = std::make_unique<LayerSurface>(*m_wayland, std::move(surfaceConfig));
  instance->surface->setRenderContext(m_renderContext);
  instance->surface->setAnimationManager(&instance->animations);

  auto* rawInstance = instance.get();
  if (instance->clock != nullptr) {
    instance->clockDepth = std::make_unique<ClockDepth>(WallpaperDepth::defaultCacheDir());
    instance->clockDepth->setOnReady([this, rawInstance] {
      rawInstance->clockGlass->depthChanged();
      rawInstance->surface->requestLayout();
      if (m_onDepthNote) {
        m_onDepthNote();
      }
    });
    instance->clockGlass = std::make_unique<ClockGlassSync>(instance->clockDepth.get());
  }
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
      // A clock behind a window keeps its picture: it is there at once when the window goes, and then takes the time.
      const bool behindWindow = rawInstance->clock != nullptr && presence == SurfacePresence::Occluded;
      rawInstance->widget->setShown(presence == SurfacePresence::Shown || behindWindow);
      if (rawInstance->clock != nullptr) {
        rawInstance->clock->setPaused(behindWindow);
      }
      if (rawInstance->clock != nullptr && presence != SurfacePresence::Shown && !behindWindow) {
        rawInstance->clockGlass->drop(*m_wayland, *rawInstance->surface);
      }
      if (rawInstance->pictureDepth != nullptr) {
        if (presence == SurfacePresence::Shown) {
          rawInstance->surface->requestPlacement();
        } else {
          rawInstance->pictureDepth->drop(rawInstance->widget->pictures());
        }
      }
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

  if (dynamic_cast<desktop_cards::PhotoCard*>(instance->widget.get()) != nullptr && m_wayland != nullptr) {
    if (DragAndDrop* dnd = m_wayland->dragAndDrop(); dnd != nullptr) {
      dnd->setTarget(
          instance->surface->wlSurface(),
          {
              .enter = {},
              .motion = [](float, float) -> std::uint32_t { return DragAndDrop::Copy; },
              .leave = {},
              .drop =
                  [rawInstance](
                      float, float, std::uint32_t, const std::string&, std::string data, DropTarget::Done done
                  ) {
                    if (!done.take()) {
                      return;
                    }
                    std::vector<std::filesystem::path> paths;
                    for (const std::string& item : uri::parseUriList(data)) {
                      if (auto path = uri::pathFromFileUri(item)) {
                        paths.emplace_back(std::move(*path));
                      }
                    }
                    auto* photo = dynamic_cast<desktop_cards::PhotoCard*>(rawInstance->widget.get());
                    done(photo != nullptr && photo->acceptDrop(paths));
                  },
          }
      );
      instance->dropTarget = {instance->surface->wlSurface(), DropTargetRelease{m_wayland}};
    }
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
      if (instance.card) {
        instance.inputDispatcher.setTextInputContext(instance.surface.get(), m_wayland->textInputService());
      }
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
      || wallpaperChoices(*m_config).getWallpaperPath(instance.placed.screen)
          != maskIt->second.descriptor.wallpaperPath) {
    instance.surface->setWallpaperMask(std::nullopt);
    return;
  }

  const auto fillMode = wallpaperSettings(m_config->config()).fillMode;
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

  const WaylandOutput* output =
      m_wayland != nullptr ? desktop_widgets::findOutputByKey(*m_wayland, instance.placed.screen) : nullptr;
  if (instance.clock != nullptr && output != nullptr) {
    instance.clock->setPlace(
        desktop_widgets::outputLogicalWidth(*output), desktop_widgets::outputLogicalHeight(*output), instance.placed.box
    );
    if (needsLayout && m_wallpaper != nullptr) {
      instance.clock->setBackdropLuma(m_wallpaper->shownOn(output->connectorName).luma);
    }
  }

  instance.stretched = isStretched(instance);
  if (!instance.stretched) {
    instance.widget->setContentScale(contentScaleOf(instance.placed));
    if (instance.card) {
      instance.widget->setBox(instance.placed.box.width, instance.placed.box.height);
    } else {
      instance.widget->setGridBox(instance.placed.box.width, instance.placed.box.height);
    }
  }

  if (needsUpdate) {
    instance.widget->update(renderer);
  }
  if (needsLayout && (needsUpdate || !instance.stretched)) {
    instance.widget->layout(renderer);
    instance.laidOut = true;
    instance.intrinsicWidth = std::max(1.0F, instance.widget->intrinsicWidth());
    instance.intrinsicHeight = std::max(1.0F, instance.widget->intrinsicHeight());
  }

  if (output == nullptr) {
    return;
  }
  const auto [scale, geometry] =
      fitInBox(instance.placed.box, instance.intrinsicWidth, instance.intrinsicHeight, *output, instance.stretched);
  const float shownWidth = instance.intrinsicWidth * scale;
  const float shownHeight = instance.intrinsicHeight * scale;

  if (instance.surface->width() != geometry.surfaceWidth || instance.surface->height() != geometry.surfaceHeight) {
    instance.surface->requestSize(geometry.surfaceWidth, geometry.surfaceHeight);
  }
  instance.surface->setMargins(geometry.marginTop, 0, 0, geometry.marginLeft);
  updateWallpaperMask(instance);
  if (const auto from = std::exchange(instance.glideFrom, std::nullopt)) {
    if (DskSurfaceClient* dsk = instance.surface->dsk(); dsk != nullptr) {
      dsk->set(DskSurfaceClient::Property::Translate, {from->first, from->second, 0.0, 0.0});
      dsk->animate(DskSurfaceClient::Property::Translate, instance.glideCurve, {0.0, 0.0, 0.0, 0.0});
    }
  }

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
  if (instance.clock != nullptr && instance.sceneRoot != nullptr) {
    syncClockGlass(instance, *output, renderer);
  }
  syncPictureDepth(instance, *output, renderer);

  if (instance.widget->needsFrameTick()) {
    instance.surface->requestFrameTick();
  }
  const float left = geometry.contentOffsetX - shownWidth * 0.5F;
  const float top = geometry.contentOffsetY - shownHeight * 0.5F;
  std::vector<InputRect> input;
  for (const DesktopWidget::BackgroundRect& drawn : instance.widget->drawnRects()) {
    const InputRect part{
        static_cast<int>(std::floor(left + drawn.x * scale)), static_cast<int>(std::floor(top + drawn.y * scale)),
        static_cast<int>(std::ceil(drawn.width * scale)), static_cast<int>(std::ceil(drawn.height * scale))
    };
    if (part.width > 0 && part.height > 0) {
      input.push_back(part);
    }
  }
  syncInput(instance, std::move(input));
  if (instance.clock != nullptr) {
    std::optional<std::vector<InputRect>> content;
    if (const auto painted = instance.clock->paintedRects()) {
      content.emplace();
      for (const DesktopWidget::BackgroundRect& part : *painted) {
        const float x = std::floor(left + part.x * scale);
        const float y = std::floor(top + part.y * scale);
        content->push_back(
            {static_cast<int>(x), static_cast<int>(y),
             static_cast<int>(std::ceil(left + (part.x + part.width) * scale) - x),
             static_cast<int>(std::ceil(top + (part.y + part.height) * scale) - y)}
        );
      }
    }
    syncContent(instance, std::move(content));
  }

  if (instance.widget->hasVisibleBackground()) {
    const std::optional<float> themedTint = instance.widget->themedGlassTint();
    glass::Material material = Style::islandGlassUntinted();
    if (themedTint) {
      material.tint = *themedTint;
    }
    const DesktopWidget::BackgroundRect covered = instance.widget->backgroundRect();
    const bool compositorTint = instance.surface->setGlassCard(GlassCard{
        .rect = {geometry.contentOffsetX - shownWidth * 0.5F + covered.x * scale,
                 geometry.contentOffsetY - shownHeight * 0.5F + covered.y * scale, covered.width * scale,
                 covered.height * scale},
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

  // After the glass: a card darkens what the compositor draws. The glass clock is no WidgetCard.
  if (auto* card = dynamic_cast<desktop_cards::WidgetCard*>(instance.widget.get());
      card != nullptr && needsLayout && m_wallpaper != nullptr && output != nullptr) {
    card->setBackdrop(
        renderer, m_wallpaper->shownOn(output->connectorName).luma, desktop_widgets::outputLogicalWidth(*output),
        desktop_widgets::outputLogicalHeight(*output), instance.placed.box
    );
  }
}

void DesktopWidgetsHost::syncInput(DesktopWidgetInstance& instance, std::vector<InputRect> input) {
  if (instance.input == input) {
    return;
  }
  instance.surface->setInputRegion(input);
  instance.surface->noteUncommittedCommand();
  instance.input = std::move(input);
}

void DesktopWidgetsHost::syncContent(DesktopWidgetInstance& instance, std::optional<std::vector<InputRect>> content) {
  DskSurfaceClient* dsk = instance.surface->dsk();
  if (dsk == nullptr || instance.content == content) {
    return;
  }
  const bool sent = content ? dsk->setContentRegion(m_wayland->compositor(), *content) : dsk->setContentRegion(nullptr);
  if (sent) {
    instance.content = std::move(content);
  }
}

ClockBackdrop DesktopWidgetsHost::backdropOf(const DesktopWidgetInstance& instance, const WaylandOutput& output) const {
  ClockBackdrop backdrop;
  if (desktop_edit::standsBehind(instance.placed.widget)) {
    backdrop = pictureUnder(output);
  }
  if (!backdrop.wallpaper.empty()) {
    backdrop.originX = instance.surface->marginLeft();
    backdrop.originY = instance.surface->marginTop();
    backdrop.pixelScale = instance.surface->effectiveBufferScale();
  }
  return backdrop;
}

ClockBackdrop DesktopWidgetsHost::pictureUnder(const WaylandOutput& output) const {
  if (m_wallpaper == nullptr || Style::reduceTransparency()) {
    return {};
  }
  ShownWallpaper shown = m_wallpaper->shownOn(output.connectorName);
  if (shown.picture.empty()) {
    return {};
  }
  return {
      .wallpaper = std::move(shown.picture),
      .view = {
          .screenWidth = desktop_widgets::outputLogicalWidth(output),
          .screenHeight = desktop_widgets::outputLogicalHeight(output),
          .fillMode = shown.fillMode,
          .span = shown.span
      },
  };
}

void DesktopWidgetsHost::syncPictureDepth(
    DesktopWidgetInstance& instance, const WaylandOutput& output, Renderer& renderer
) {
  if (instance.clock != nullptr || !desktop_edit::standsBehind(instance.placed.widget)) {
    if (instance.pictureDepth != nullptr) {
      instance.pictureDepth->drop(instance.widget->pictures());
      instance.pictureDepth.reset();
    }
    return;
  }
  if (instance.pictureDepth == nullptr) {
    auto depth = std::make_unique<ClockDepth>(WallpaperDepth::defaultCacheDir());
    depth->setOnReady([this, &instance] {
      instance.surface->requestPlacement();
      if (m_onDepthNote) {
        m_onDepthNote();
      }
    });
    instance.pictureDepth = std::make_unique<PictureDepth>(std::move(depth));
  }
  instance.pictureDepth->sync(renderer, backdropOf(instance, output), instance.widget->pictures());
}

void DesktopWidgetsHost::syncClockGlass(
    DesktopWidgetInstance& instance, const WaylandOutput& output, Renderer& renderer
) {
  const ClockBackdrop backdrop = backdropOf(instance, output);
  instance.clockGlass->sync(*m_wayland, *instance.surface, renderer, *instance.clock, backdrop);
  // The compositor cuts the front out of glass; solid and tinted digits are cut here.
  const GlassCoverage ink = instance.clock->inkMask();
  if (ink.alpha.empty()) {
    instance.clock->setInkFront(renderer, {});
    return;
  }
  if (auto front = instance.clockDepth->front(backdrop, ink)) {
    instance.clock->setInkFront(renderer, std::move(*front));
  }
}

bool DesktopWidgetsHost::dropFilesAt(
    wl_output* output, float x, float y, const std::vector<std::filesystem::path>& paths
) {
  for (auto it = m_instances.rbegin(); it != m_instances.rend(); ++it) {
    DesktopWidgetInstance& instance = **it;
    if (instance.output != output || instance.widget == nullptr) {
      continue;
    }
    const auto& box = instance.placed.box;
    if (x < box.x || x >= box.x + box.width || y < box.y || y >= box.y + box.height) {
      continue;
    }
    if (auto* photo = dynamic_cast<desktop_cards::PhotoCard*>(instance.widget.get()); photo != nullptr) {
      return photo->acceptDrop(paths);
    }
    return false;
  }
  return false;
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
  // A widget being arranged takes no pointer, touch or wheel.
  if (m_editing)
    return true;
  if (dragEvent(*target, event)) {
    return true;
  }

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

bool DesktopWidgetsHost::dragEvent(DesktopWidgetInstance& instance, const PointerEvent& event) {
  const auto sx = static_cast<float>(event.sx);
  const auto sy = static_cast<float>(event.sy);
  switch (event.type) {
  case PointerEvent::Type::Enter:
    return false;
  case PointerEvent::Type::Leave: {
    const bool dragging = m_press && m_press->dragging;
    endDrag(false);
    return dragging;
  }
  case PointerEvent::Type::Axis:
    return m_press && m_press->dragging;
  case PointerEvent::Type::Motion: {
    if (!m_press || m_press->surface != instance.surface->wlSurface()) {
      return false;
    }
    const float x = m_press->originX + sx;
    const float y = m_press->originY + sy;
    if (!m_press->dragging) {
      if (std::hypot(x - m_press->x, y - m_press->y) <= kDragSlop * instance.widget->contentScale()) {
        return false;
      }
      if (dragFile(instance)) {
        return true;
      }
      const auto& box = instance.placed.box;
      if (!m_handling.preview
          || !m_handling.preview(
              instance.placed.widget.id, instance.placed.screen, box.x + box.width * 0.5F, box.y + box.height * 0.5F
          )) {
        m_press.reset();
        return false;
      }
      m_press->dragging = true;
      // What was pressed on the widget is let go without a click.
      instance.inputDispatcher.pointerLeave();
      redrawAfterInput(instance);
    }
    if (m_wayland != nullptr) {
      m_wayland->setCursorShape(event.serial, std::to_underlying(CursorShape::Grabbing));
    }
    moveDrag(instance, x - m_press->grabX, y - m_press->grabY);
    return true;
  }
  case PointerEvent::Type::Button:
    break;
  }

  if (event.button == BTN_RIGHT) {
    const bool dragging = m_press && m_press->dragging;
    endDrag(false);
    if (event.pressed && !dragging && m_handling.menu) {
      instance.inputDispatcher.cancelPointerCapture();
      redrawAfterInput(instance);
      const auto own = instance.widget->menuAction();
      m_handling.menu(DesktopWidgetMenuRequest{
          .id = instance.placed.widget.id, .surface = *instance.surface, .output = instance.output, .x = sx, .y = sy,
          .serial = event.serial, .own = own ? std::optional(own->label) : std::nullopt
      });
    }
    return true;
  }
  if (event.button != BTN_LEFT) {
    return m_press && m_press->dragging;
  }
  if (!event.pressed) {
    const bool dragging = m_press && m_press->dragging;
    endDrag(true);
    return dragging;
  }
  endDrag(false);
  // Its positions stay those of the press only where the compositor keeps them so.
  if (compositors::isAndromeda() && m_handling.preview) {
    const auto originX = static_cast<float>(instance.surface->marginLeft());
    const auto originY = static_cast<float>(instance.surface->marginTop());
    const auto& box = instance.placed.box;
    m_press = Press{
        .id = instance.placed.widget.id,
        .surface = instance.surface->wlSurface(),
        .originX = originX,
        .originY = originY,
        .x = originX + sx,
        .y = originY + sy,
        .grabX = originX + sx - (box.x + box.width * 0.5F),
        .grabY = originY + sy - (box.y + box.height * 0.5F),
        .localX = sx,
        .localY = sy,
        .serial = event.serial,
    };
  }
  return false;
}

bool DesktopWidgetsHost::dragFile(DesktopWidgetInstance& instance) {
  const auto file = instance.widget->fileAt(m_press->localX, m_press->localY);
  DragAndDrop* dnd = m_wayland != nullptr ? m_wayland->dragAndDrop() : nullptr;
  if (!file || dnd == nullptr) {
    return false;
  }
  const auto side = static_cast<std::uint32_t>(std::ceil(Tokens::spaceP64 * instance.widget->contentScale()));
  const int scale = std::max(1, static_cast<int>(std::ceil(instance.surface->effectiveBufferScale())));
  m_dragIcon = DragIconSurface::fan(*m_wayland, *m_renderContext, side, scale, {file->string()});
  const std::string uris = uri::fileUri(file->native()) + "\r\n";
  const std::uint32_t serial = m_press->serial;
  m_press.reset();
  // What was pressed on the widget is let go without a click.
  instance.inputDispatcher.pointerLeave();
  redrawAfterInput(instance);
  const bool started = dnd->startDrag(
      instance.surface->wlSurface(), serial,
      {.mimeTypes = {uri::kUriListMime, "text/plain;charset=utf-8", "text/plain"},
       .data = [uris, text = file->string()](const std::string& mime
               ) { return mime == uri::kUriListMime ? uris : text; },
       // The file stays where it is: no program may take it away.
       .actions = DragAndDrop::Copy,
       .icon = m_dragIcon != nullptr ? m_dragIcon->wlSurface() : nullptr,
       .finished =
           [this, alive = std::weak_ptr<int>(m_alive)](std::uint32_t, bool) {
             if (!alive.expired()) {
               m_dragIcon.reset();
             }
           }}
  );
  if (!started) {
    m_dragIcon.reset();
  }
  return true;
}

void DesktopWidgetsHost::runMenuAction(const std::string& id) {
  DesktopWidgetInstance* instance = findInstance(id);
  if (instance == nullptr || instance->widget == nullptr) {
    return;
  }
  if (const auto own = instance->widget->menuAction(); own && own->run) {
    own->run();
  }
}

void DesktopWidgetsHost::moveDrag(DesktopWidgetInstance& instance, float x, float y) {
  const WaylandOutput* from = desktop_widgets::findOutputByKey(*m_wayland, instance.placed.screen);
  if (from == nullptr) {
    return;
  }
  // The screen under the widget's centre. Its own surface stays on the screen it came from, up to that one's edge.
  const float globalX = static_cast<float>(from->logicalX) + x;
  const float globalY = static_cast<float>(from->logicalY) + y;
  const WaylandOutput* over = from;
  for (const WaylandOutput& output : m_wayland->outputs()) {
    const float left = static_cast<float>(output.logicalX);
    const float top = static_cast<float>(output.logicalY);
    if (output.done && globalX >= left && globalX < left + desktop_widgets::outputLogicalWidth(output)
        && globalY >= top && globalY < top + desktop_widgets::outputLogicalHeight(output)) {
      over = &output;
      break;
    }
  }
  const std::string id = instance.placed.widget.id;
  lift(
      id, instance.placed.screen, std::clamp(x, 0.0F, desktop_widgets::outputLogicalWidth(*from)),
      std::clamp(y, 0.0F, desktop_widgets::outputLogicalHeight(*from))
  );
  m_press->drop = m_handling.preview(
      id, desktop_widgets::outputKey(*over), globalX - static_cast<float>(over->logicalX),
      globalY - static_cast<float>(over->logicalY)
  );
  if (m_dropFrame == nullptr) {
    m_dropFrame = std::make_unique<desktop_edit::DropFrameSurface>(*m_wayland, *m_renderContext);
  }
  // On its own screen the widget itself shows where it goes.
  const WaylandOutput* target = m_press->drop && m_press->drop->screen != instance.placed.screen
      ? desktop_widgets::findOutputByKey(*m_wayland, m_press->drop->screen)
      : nullptr;
  if (target != nullptr) {
    m_dropFrame->show(target->output, m_press->drop->box, instance.widget->contentScale());
  } else {
    m_dropFrame->hide();
  }
}

void DesktopWidgetsHost::forgetDrag(const wl_surface* surface) {
  if (!m_press || m_press->surface != surface) {
    return;
  }
  if (m_press->dragging) {
    m_lift.reset();
    if (m_dropFrame != nullptr) {
      m_dropFrame->hide();
    }
  }
  m_press.reset();
}

void DesktopWidgetsHost::endDrag(bool drop) {
  const std::optional<Press> press = std::exchange(m_press, std::nullopt);
  if (!press || !press->dragging) {
    return;
  }
  m_dropFrame->hide();
  if (!drop || !press->drop || !m_handling.drop) {
    endLift(DskSurfaceClient::Curve::SpringRelease);
    return;
  }
  // A drop on another screen replaces the widget's surface, which the event that ends the drag still names.
  DeferredCall::callLaterIfAlive(m_alive, [this, id = press->id, target = *press->drop] {
    m_handling.drop(id, target.screen, target.box.x + target.box.width * 0.5F, target.box.y + target.box.height * 0.5F);
    endLift(DskSurfaceClient::Curve::SpringStandard);
  });
}
