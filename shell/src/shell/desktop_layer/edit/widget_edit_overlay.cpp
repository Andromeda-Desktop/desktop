#include "shell/desktop_layer/edit/widget_edit_overlay.h"

#include "compositors/compositor_detect.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/shadow_settings.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/files/resource_paths.h"
#include "core/input/cursor_shape.h"
#include "core/input/key_modifiers.h"
#include "core/input/pointer_axis.h"
#include "core/ui_phase.h"
#include "design_tokens.h"
#include "i18n/i18n.h"
#include "notification/notification_manager.h"
#include "notification/notifications.h"
#include "render/backend/render_backend.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/accessible.h"
#include "render/scene/image_node.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "util/plugin_id.h"
#include "shell/announcer.h"
#include "shell/auth/clock_depth.h"
#include "shell/desktop/cards/card_paint.h"
#include "shell/desktop/cards/widget_card.h"
#include "shell/desktop/desktop_widget_factory.h"
#include "widgets/desktop_widget_layout.h"
#include "shell/desktop/desktop_widget_settings_registry.h"
#include "shell/desktop_layer/desktop_widgets_host.h"
#include "shell/desktop_layer/edit/desktop_tools.h"
#include "shell/desktop_layer/edit/drop_frame.h"
#include "shell/desktop_layer/edit/widget_menu.h"
#include "shell/desktop_layer/edit/widget_style.h"
#include "shell/desktop_layer/edit/widget_style_panel.h"
#include "shell/desktop/glass_clock_widget.h"
#include "shell/editor/editor_chrome.h"
#include "wallpaper/shown_wallpaper.h"
#include "wallpaper/wallpaper_depth.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/focus_ring.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/select_dropdown_popup.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/glass_surface.h"
#include "wayland/wayland_connection.h"
#include "wayland/wayland_seat.h"
#include "tokens/desktop_edit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <linux/input-event-codes.h>
#include <span>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  using desktop_edit::EditMetrics;
  using desktop_edit::FocusStop;
  using desktop_edit::Part;
  using desktop_edit::ViewItem;
  using desktop_widgets::WidgetBox;
  using desktop_widgets::WidgetSize;

  constexpr std::string_view kNamespace = "andromeda-widget-edit";
  // The pointer moves this far before a press is a drag.
  constexpr float kDragSlop = 8.0F;
  // The width of the depth mask Tidy Up reads, in cells.
  constexpr int kSubjectCells = 160;

  template <class... F> struct Overload : F... {
    using F::operator()...;
  };

  Box* addBox(Node& parent, const WidgetBox& rect, float radius, const ColorSpec& fill) {
    auto* box = static_cast<Box*>(parent.addChild(ui::box({})));
    box->setPosition(rect.x, rect.y);
    box->setSize(rect.width, rect.height);
    box->setRadius(radius);
    box->setFill(fill);
    box->setHitTestVisible(false);
    return box;
  }

  struct TextSpec {
    std::string_view text;
    float size = 0.0F;
    ColorRole color = ColorRole::Label1;
    FontWeight weight = FontWeight::Medium;
    float maxWidth = 0.0F;
  };

  Label* addLabel(Node& parent, Renderer& renderer, const TextSpec& spec) {
    auto* label = static_cast<Label*>(parent.addChild(ui::label({
        .text = std::string(spec.text),
        .fontSize = spec.size,
        .fontWeight = spec.weight,
        .color = colorSpecFromRole(spec.color),
        .maxLines = 1,
    })));
    if (spec.maxWidth > 0.0F) {
      label->setMaxWidth(spec.maxWidth);
    }
    label->setHitTestVisible(false);
    label->measure(renderer);
    return label;
  }

  void centre(Node& node, const WidgetBox& rect) {
    node.setPosition(
        std::round(rect.x + (rect.width - node.width()) * 0.5F),
        std::round(rect.y + (rect.height - node.height()) * 0.5F)
    );
  }

  Glyph* addGlyph(Node& parent, Renderer& renderer, std::string_view name, float size, const ColorSpec& color) {
    auto* glyph = static_cast<Glyph*>(parent.addChild(std::make_unique<Glyph>()));
    glyph->setGlyph(name);
    glyph->setGlyphSize(size);
    glyph->setColor(color);
    glyph->setHitTestVisible(false);
    glyph->measure(renderer);
    return glyph;
  }

  // What assistive technology walks and presses; the pointer is routed by hitTest, not by this.
  void addAccessible(Node& parent, const WidgetBox& rect, std::string name, std::function<void()> onPress) {
    auto area = std::make_unique<InputArea>();
    area->setPosition(rect.x, rect.y);
    area->setSize(rect.width, rect.height);
    area->setHitTestVisible(false);
    area->setAccessible({.role = AccessibleRole::Button, .name = std::move(name), .actionName = "press"});
    area->setOnClick([onPress = std::move(onPress)](const InputArea::PointerData&) { onPress(); });
    parent.addChild(std::move(area));
  }

  void clearChildren(Node& node) {
    while (!node.children().empty()) {
      (void)node.removeChild(node.children().back().get());
    }
  }

  WidgetBox boxOf(const AuthRect& rect) { return {rect.x, rect.y, rect.w, rect.h}; }

  // What is left of `whole` around the boxes that lie over it, as boxes that do not overlap.
  std::vector<WidgetBox> around(const WidgetBox& whole, std::span<const WidgetBox> over) {
    std::vector<WidgetBox> left{whole};
    for (const WidgetBox& hole : over) {
      std::vector<WidgetBox> next;
      for (const WidgetBox& box : left) {
        const float right = box.x + box.width;
        const float bottom = box.y + box.height;
        const float x0 = std::clamp(hole.x, box.x, right);
        const float x1 = std::clamp(hole.x + hole.width, box.x, right);
        const float y0 = std::clamp(hole.y, box.y, bottom);
        const float y1 = std::clamp(hole.y + hole.height, box.y, bottom);
        if (x0 >= x1 || y0 >= y1) {
          next.push_back(box);
          continue;
        }
        for (const WidgetBox& part :
             {WidgetBox{box.x, box.y, box.width, y0 - box.y}, WidgetBox{box.x, y0, x0 - box.x, y1 - y0},
              WidgetBox{x1, y0, right - x1, y1 - y0}, WidgetBox{box.x, y1, box.width, bottom - y1}}) {
          if (part.width > 0.0F && part.height > 0.0F) {
            next.push_back(part);
          }
        }
      }
      left = std::move(next);
    }
    return left;
  }

  bool isGallery(Part part) {
    return part == Part::Search || part == Part::Chip || part == Part::Tidy || part == Part::Tile;
  }

  InputRect inputRect(const WidgetBox& box) {
    return {
        static_cast<int>(std::lround(box.x)), static_cast<int>(std::lround(box.y)),
        static_cast<int>(std::lround(box.width)), static_cast<int>(std::lround(box.height))
    };
  }

  std::string_view sizeLetterKey(WidgetSize size) {
    switch (size) {
    case WidgetSize::Medium:
      return "desktop-widgets.edit.letter-medium";
    case WidgetSize::Large:
      return "desktop-widgets.edit.letter-large";
    case WidgetSize::Mini:
    case WidgetSize::Small:
      break;
    }
    return "desktop-widgets.edit.letter-small";
  }

  std::string_view sizeNameKey(WidgetSize size) {
    switch (size) {
    case WidgetSize::Medium:
      return "desktop-widgets.edit.size-medium";
    case WidgetSize::Large:
      return "desktop-widgets.edit.size-large";
    case WidgetSize::Mini:
    case WidgetSize::Small:
      break;
    }
    return "desktop-widgets.edit.size-small";
  }

  // The subject of the wallpaper as the screen shows it; empty without a depth mask.
  std::optional<desktop_edit::SubjectMask>
  readSubject(const std::string& wallpaper, const DepthView& view, const std::filesystem::path& cache) {
    const auto file = WallpaperDepth::maskFileFor(cache, wallpaper);
    if (!file || view.screenWidth < 1.0F || view.screenHeight < 1.0F) {
      return std::nullopt;
    }
    const auto mask = readDepthMask(*file);
    if (!mask) {
      return std::nullopt;
    }
    const DepthBox box{
        .x = 0,
        .y = 0,
        .width = static_cast<int>(view.screenWidth),
        .height = static_cast<int>(view.screenHeight),
        .pixelWidth = kSubjectCells,
        .pixelHeight = std::max(1, static_cast<int>(kSubjectCells * view.screenHeight / view.screenWidth)),
    };
    DepthSample sample = sampleDepth(*mask, view, box, 0);
    for (std::size_t i = 0; i < sample.mask.size() && i < sample.inside.size(); ++i) {
      if (sample.inside[i] == 0) {
        sample.mask[i] = 0;
      }
    }
    return desktop_edit::SubjectMask{sample.width, sample.height, std::move(sample.mask)};
  }

} // namespace

struct WidgetEditOverlay::OverlaySurface {
  std::string key;
  wl_output* output = nullptr;
  // Destroyed in reverse order: the scene before the animations (~Node cancels them), the surface last of all.
  std::unique_ptr<LayerSurface> surface;
  AnimationManager animations;
  std::unique_ptr<Node> root;
  InputDispatcher dispatcher;
  GlassSurface glass;
  // Bottom to top; each keeps its node while the surface lives, so the glass's ink stays on it.
  Node* under = nullptr;
  desktop_edit::DropFrame drop;
  // In the tray of the tools: the gallery of the Widgets tab.
  Node* galleryGroup = nullptr;
  Node* galleryContent = nullptr;
  Input* search = nullptr;
  Node* popoverGroup = nullptr;
  Node* styleGroup = nullptr;
  Node* ringGroup = nullptr;
  ImageNode* ghost = nullptr;
  // The lists its controls open, and the controls; both go before the scene.
  std::unique_ptr<SelectDropdownPopup> selects;
  std::unique_ptr<WidgetStylePanel> style;
  std::unique_ptr<editor::EditorChrome> chrome;
  [[nodiscard]] bool toolFocused() const {
    return chrome->focused() && (search == nullptr || dispatcher.focusedArea() != search->inputArea());
  }
  // The pointer was over a control last: the style panel, the search field or a tool.
  bool controlHovered = false;
  // A press on a tool goes on until its release.
  bool toolPressed = false;
  desktop_edit::View view;
  // Set until everything on it is drawn anew.
  bool stale = true;
  // The gallery stands in the tray, also while that folds.
  bool galleryShown = false;
  std::vector<std::pair<WidgetBox, float>> openTileGlass;
  std::vector<Node*> glassFallbackNodes;
  // The content area last sent.
  std::vector<InputRect> contentRects;
  struct WidgetButton {
    desktop_edit::Part part;
    std::string id;
    Node* node;
  };
  // The close button and the handle of each widget: a drag shows and hides them.
  std::vector<WidgetButton> buttons;
  // The lines that what is dragged lies on.
  Box* guideX = nullptr;
  Box* guideY = nullptr;
  std::vector<float> chipWidths;
  Signal<>::ScopedConnection glassChanged;
};

struct WidgetEditOverlay::Preview {
  // Both before the widget and its nodes. ~Node cancels its animations.
  AnimationManager animations;
  // An image gives its texture back to the renderer of this still as it goes.
  std::unique_ptr<RenderTarget> still;
  std::unique_ptr<DesktopWidget> widget;
  std::unique_ptr<Node> root;
  TextureId texture;
  // The slot it is drawn into.
  float width = 0.0F;
  float height = 0.0F;
  // The glass under it, within the slot; no radius: it draws none.
  WidgetBox body;
  float radius = 0.0F;
  bool stale = true;
};

WidgetEditOverlay::WidgetEditOverlay(Services services, Actions actions)
    : m_services(services), m_actions(std::move(actions)),
      m_tools(std::make_unique<DesktopTools>(DesktopTools::Host{
          .wayland = services.wayland,
          .config = services.config,
          .widgets = services.host,
          .layout = services.layout,
          .state = [this]() -> const desktop_edit::State& { return m_state; },
          .dispatch = [this](const desktop_edit::Event& event) { dispatch(event); },
          .closePanels = [this] { closePopover(); },
          .refresh = [this] {
            if (isOpen()) {
              refresh();
            }
          },
          .tabShown = [this](std::optional<editor::Tab> tab) { tabShown(tab); },
          .done = [this] { done(); },
          .showLockScreen = [this](std::optional<editor::Tab> tab) {
            if (m_actions.showLockScreen) {
              m_actions.showLockScreen(tab);
            }
          },
          .screen = [this] { return m_activeScreen; },
          .add = [this](std::string_view type) { return addWidget(type); },
          .typeWords = [this] { typeWords(); },
          .announce = [this](const std::string& text) { announce(text); },
      })) {}

WidgetEditOverlay::~WidgetEditOverlay() {
  m_session.reset();
  if (!m_previews.empty()) {
    (void)m_services.renderContext.backend().makeCurrentNoSurface();
  }
  m_surfaces.clear();
  m_previews.clear();
}

bool WidgetEditOverlay::isOpen() const noexcept {
  return m_session != nullptr && !std::holds_alternative<desktop_edit::Closed>(m_state.mode);
}

void WidgetEditOverlay::enter(std::vector<Screen> screens, std::optional<editor::Tab> tab, bool fromLockScreen) {
  if (isOpen()) {
    if (fromLockScreen) {
      m_drawn = false;
      m_tools->showTab(tab);
    }
    return;
  }
  if (m_session != nullptr) {
    finish();
  }
  m_session = std::make_shared<int>(0);
  m_screens = std::move(screens);
  m_scale = uiScale();
  m_state = {};
  m_filter = desktop_edit::GalleryFilter::ForYou;
  m_query.clear();
  m_scroll = 0.0F;
  m_chipScroll = 0.0F;
  m_inPlace = fromLockScreen;
  m_drawn = false;
  m_focus.reset();
  m_hover.reset();
  m_keyboardFocus = false;
  m_activeScreen = m_screens.empty() ? std::string{} : m_screens.front().key;
  m_services.host.setEditing(true);
  // A clock that settles where nothing stands in front of it says so in its settings.
  m_services.host.setDepthNoteChanged([this] {
    if (std::holds_alternative<desktop_edit::Styling>(m_state.mode) || editor::opensCard(m_tools->tab())) {
      refresh();
    }
  });
  openGallery();
  m_tools->begin(tab);
  dispatch(desktop_edit::Enter{m_tools->shownPictures()});
  syncSurfaces();
}

void WidgetEditOverlay::showSettings(const std::string& id) {
  if (!isOpen()) {
    return;
  }
  const auto shown = m_services.layout.shown();
  const auto placed = std::ranges::find_if(shown, [&id](const auto& p) { return p.widget.id == id; });
  if (placed == shown.end()) {
    return;
  }
  m_activeScreen = placed->screen;
  dispatch(desktop_edit::Select{id});
  if (const auto tab = DesktopTools::tabOf(placed->widget)) {
    m_tools->showTab(tab);
    return;
  }
  // The panel needs the room, and nothing is to be added now.
  m_tools->showTab(std::nullopt);
  openStyle(id);
}

void WidgetEditOverlay::finish() {
  m_session.reset();
  m_press.reset();
  m_ghost.reset();
  m_dragPending = false;
  if (!m_previews.empty() || !m_surfaces.empty()) {
    (void)m_services.renderContext.backend().makeCurrentNoSurface();
  }
  m_surfaces.clear();
  m_previews.clear();
  m_previewsPending = false;
  m_offers.clear();
  m_styleSpecs.reset();
  m_state = {};
  m_services.host.setDepthNoteChanged({});
  m_services.host.setEditing(false);
  if (m_actions.ended) {
    m_actions.ended();
  }
}

void WidgetEditOverlay::done() {
  endPress(false);
  closeStyle();
  dispatch(desktop_edit::Done{});
}

void WidgetEditOverlay::locked() {
  endPress(false);
  dispatch(desktop_edit::ScreenLocked{});
}

void WidgetEditOverlay::saveFailed() {
  if (isOpen()) {
    dispatch(desktop_edit::SaveFailed{});
  }
}

void WidgetEditOverlay::dispatch(const desktop_edit::Event& event) {
  if (m_session == nullptr) {
    return;
  }
  const bool wasOpen = isOpen();
  const std::vector<std::string> dragged = dragScreens();
  const std::vector<GridWidgetState> before = m_services.layout.widgets();
  desktop_edit::Transition next = desktop_edit::transition(std::move(m_state), m_services.layout, event);
  m_state = std::move(next.state);

  std::vector<desktop_edit::Event> follow;
  for (const desktop_edit::Effect& effect : next.effects) {
    apply(effect, follow);
  }
  if (m_services.layout.widgets() != before) {
    m_services.host.rebuild(m_services.layout.shown());
  }
  if (std::holds_alternative<desktop_edit::Dragging>(m_state.mode) && typingSurface() != nullptr) {
    setSearchFocus(nullptr);
  }
  if (!std::holds_alternative<desktop_edit::Dragging>(m_state.mode)) {
    m_services.host.endLift(
        m_refused ? DskSurfaceClient::Curve::SpringRelease : DskSurfaceClient::Curve::SpringStandard
    );
    m_refused = false;
    m_ghost.reset();
    m_dragPending = false;
  }
  if (wasOpen && !isOpen()) {
    // This runs inside a surface's own event: it goes on the next turn.
    DeferredCall::callLaterIfAlive(m_session, [this] { finish(); });
    return;
  }
  for (const desktop_edit::Event& after : follow) {
    dispatch(after);
  }
  if (!std::holds_alternative<desktop_edit::DragMove>(event)) {
    refresh();
    return;
  }
  // A drag changes the screen it is on and the one it left, and nothing else.
  std::vector<std::string> passed = dragScreens();
  passed.insert(passed.end(), dragged.begin(), dragged.end());
  for (const auto& surface : m_surfaces) {
    if (surface.get() != m_preparing && std::ranges::contains(passed, surface->key)) {
      surface->surface->requestLayout();
    }
  }
}

std::vector<std::string> WidgetEditOverlay::dragScreens() const {
  const auto* dragging = std::get_if<desktop_edit::Dragging>(&m_state.mode);
  if (dragging == nullptr) {
    return {};
  }
  std::vector<std::string> screens{dragging->pointerScreen};
  if (dragging->drop) {
    screens.push_back(dragging->drop->screen);
  }
  return screens;
}

void WidgetEditOverlay::apply(const desktop_edit::Effect& effect, std::vector<desktop_edit::Event>& follow) {
  desktop_widgets::WidgetLayout& layout = m_services.layout;
  const auto typeOf = [&layout](const std::string& id) {
    const auto it = std::ranges::find(layout.widgets(), id, &GridWidgetState::id);
    return it == layout.widgets().end() ? std::string{} : it->type;
  };
  std::visit(
      Overload{
          [&](const desktop_edit::MoveWidget& move) {
            if (layout.move(move.id, move.screen, move.x, move.y)) {
              announce(placeText(move.id));
            }
          },
          [&](const desktop_edit::ResizeWidget& resize) {
            if (layout.resize(resize.id, resize.box)) {
              announce(placeText(resize.id));
            }
          },
          [&](const desktop_edit::AddWidget& add) {
            if (layout.add(add.widget, add.screen, add.size, add.x, add.y)) {
              const std::string id = layout.widgets().back().id;
              follow.emplace_back(desktop_edit::WidgetAdded{id});
              // Nothing to look at until it is told what to show.
              if (const desktop_edit::CatalogueEntry* entry = desktop_edit::entryOf(add.widget.type);
                  entry != nullptr && entry->setup) {
                follow.emplace_back(desktop_edit::OpenStyle{id});
              }
              announce(placeText(id));
            }
          },
          [&](const desktop_edit::RemoveWidget& remove) {
            const std::string name = desktop_edit::widgetName(typeOf(remove.id));
            if (layout.remove(remove.id)) {
              announce(i18n::tr("desktop-widgets.edit.removed", "name", name));
            }
          },
          [&](const desktop_edit::UpdateWidget& update) {
            (void)layout.update(update.id, update.type, update.enabled, update.settings);
          },
          [&](const desktop_edit::ApplyPlaces& apply) {
            if (layout.applyPlaces(apply.screen, apply.places)) {
              announce(
                  apply.places.size() == 1 ? placeText(apply.places.front().id)
                                           : i18n::tr("desktop-widgets.edit.tidied")
              );
            }
          },
          [&](const desktop_edit::HangPictures& hang) { m_tools->hang(hang.pictures); },
          [&](const desktop_edit::RestoreLayout& restore) { layout.load(restore.widgets, restore.schemaVersion); },
          [&](const desktop_edit::MoveLive& move) {
            if (move.id) {
              m_services.host.lift(*move.id, move.screen, move.x, move.y);
            } else {
              m_ghost = Pointer{move.screen, move.x, move.y};
            }
          },
          [&](const desktop_edit::SizeLive& size) {
            if (const auto placed = layout.resizedTo(size.id, size.box)) {
              m_services.host.stretch(*placed);
            }
          },
          [&](const desktop_edit::ReturnLive&) { m_refused = true; },
          [&](const desktop_edit::CancelPreview&) { m_ghost.reset(); },
          // The popover and the style panel are drawn from the session's mode; the crop panel has no entry yet.
          [](const desktop_edit::OpenPanel&) {},
          [](const desktop_edit::ClosePanel&) {},
          [&](const desktop_edit::Save&) {
            if (m_actions.save && !m_actions.save()) {
              follow.emplace_back(desktop_edit::SaveFailed{});
            }
          },
          [](const desktop_edit::Notice& notice) {
            switch (notice.kind) {
            case desktop_edit::NoticeKind::ReadOnly:
              notify::info(
                  kShellNotificationAppName, i18n::tr("desktop-widgets.edit.read-only-title"),
                  i18n::tr("desktop-widgets.edit.read-only-body"), NoticeTarget::SettingsPage{"updates-about"}
              );
              break;
            case desktop_edit::NoticeKind::SaveFailed:
              notify::error(
                  kShellNotificationAppName, i18n::tr("desktop-widgets.edit.save-failed-title"),
                  i18n::tr("desktop-widgets.edit.save-failed-body"), NoticeTarget::Nothing{}
              );
              break;
            }
          },
          [](const desktop_edit::End&) {},
      },
      effect
  );
}

void WidgetEditOverlay::screenRemoved(const std::string& key) {
  if (!isOpen()) {
    return;
  }
  endPress(false);
  dispatch(desktop_edit::ScreenRemoved{key});
}

void WidgetEditOverlay::setScreens(std::vector<Screen> screens) {
  if (!isOpen()) {
    return;
  }
  if (const float scale = uiScale(); screens != m_screens || scale != m_scale) {
    m_screens = std::move(screens);
    m_scale = scale;
    endPress(false);
    dispatch(desktop_edit::ScreensChanged{});
    (void)m_services.renderContext.backend().makeCurrentNoSurface();
    m_previews.clear();
    openGallery();
  }
  syncSurfaces();
  refresh();
}

void WidgetEditOverlay::configReloaded(std::vector<GridWidgetState> widgets, std::int32_t schemaVersion) {
  endPress(false);
  dispatch(desktop_edit::ConfigReload{std::move(widgets), schemaVersion});
}

std::optional<WidgetEditOverlay::Press> WidgetEditOverlay::endPress(bool drop) {
  if (drop && m_press && m_press->dragging) {
    moveDrag(); // where it was let go
  }
  std::optional<Press> press = std::exchange(m_press, std::nullopt);
  m_dragPending = false;
  if (!press) {
    return press;
  }
  if (press->dragging) {
    if (drop) {
      dispatch(desktop_edit::DragEnd{});
    } else {
      dispatch(desktop_edit::DragCancel{});
    }
  } else if (!drop) {
    // The search field's own hold on the pointer goes too.
    if (OverlaySurface* surface = surfaceFor(press->screen)) {
      surface->dispatcher.cancelPointerCapture();
    }
  }
  return press;
}

void WidgetEditOverlay::requestLayout() { refresh(); }

void WidgetEditOverlay::refresh() {
  for (auto& surface : m_surfaces) {
    invalidate(*surface);
  }
}

void WidgetEditOverlay::invalidate(OverlaySurface& surface) {
  surface.stale = true;
  surface.surface->requestLayout();
}

void WidgetEditOverlay::syncSurfaces() {
  if (!isOpen()) {
    return;
  }
  const auto gone = [this](const auto& surface) {
    const WaylandOutput* output = desktop_widgets::findOutputByKey(m_services.wayland, surface->key);
    return output == nullptr
        || output->output != surface->output
        || !std::ranges::contains(m_screens, surface->key, &Screen::key);
  };
  if (std::ranges::any_of(m_surfaces, gone)) {
    endPress(false);
    std::erase_if(m_surfaces, gone);
  }
  for (const Screen& screen : m_screens) {
    if (surfaceFor(screen.key) == nullptr) {
      createSurface(screen);
    }
  }
}

void WidgetEditOverlay::createSurface(const Screen& screen) {
  const WaylandOutput* output = desktop_widgets::findOutputByKey(m_services.wayland, screen.key);
  if (output == nullptr) {
    return;
  }
  auto overlay = std::make_unique<OverlaySurface>();
  overlay->key = screen.key;
  overlay->output = output->output;
  overlay->surface = std::make_unique<LayerSurface>(
      m_services.wayland,
      LayerSurfaceConfig{
          .nameSpace = std::string(kNamespace),
          .layer = LayerShellLayer::Bottom,
          .anchor = LayerShellAnchor::Top | LayerShellAnchor::Bottom | LayerShellAnchor::Left
              | LayerShellAnchor::Right,
          .width = 0,
          .height = 0,
          .exclusiveZone = -1,
          // Alone on the screen it has the keys from the start: Escape ends it, Delete removes, letters size.
          .keyboard = compositors::isAndromeda() ? LayerShellKeyboard::Exclusive : LayerShellKeyboard::OnDemand,
          .defaultWidth = static_cast<std::uint32_t>(screen.width),
          .defaultHeight = static_cast<std::uint32_t>(screen.height),
      }
  );
  OverlaySurface* raw = overlay.get();
  raw->surface->setRenderContext(&m_services.renderContext);
  raw->surface->setAnimationManager(&raw->animations);
  raw->surface->setConfigureCallback([raw](std::uint32_t, std::uint32_t) { invalidate(*raw); });
  raw->surface->setPrepareFrameCallback([this, raw](bool needsUpdate, bool needsLayout) {
    if (needsUpdate || needsLayout) {
      prepareFrame(*raw);
    }
  });
  raw->dispatcher.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
    m_services.wayland.setCursorShape(serial, std::to_underlying(shape));
  });
  raw->dispatcher.setTextInputContext(raw->surface.get(), m_services.wayland.textInputService());
  raw->selects = std::make_unique<SelectDropdownPopup>(m_services.wayland, m_services.renderContext);
  if (m_services.config != nullptr) {
    raw->selects->setShadowConfig(shadowSettings(m_services.config->config()));
  }
  raw->selects->setParent(raw->surface.get(), m_services.wayland.outputId(output->output));
  raw->chrome = std::make_unique<editor::EditorChrome>(editor::EditorChrome::Host{
      .dispatcher = raw->dispatcher,
      .animations = raw->animations,
      .listener = *m_tools,
      .redraw = [raw] { raw->surface->requestLayout(); },
      .relayout = [raw] { raw->surface->requestLayout(); },
  });
  raw->chrome->setInPlace(m_inPlace);
  raw->glassChanged = Style::glassChanged().connect([this, raw] { restyle(*raw); });
  if (!raw->surface->initialize(output->output)) {
    return;
  }
  m_surfaces.push_back(std::move(overlay));
}

void WidgetEditOverlay::restyle(OverlaySurface& surface) {
  // The stills are drawn in the style too; a sampled card watches nothing itself.
  for (auto& [type, preview] : m_previews) {
    preview->stale = true;
  }
  schedulePreviews();
  invalidate(surface);
}

WidgetEditOverlay::OverlaySurface* WidgetEditOverlay::surfaceFor(const std::string& key) const {
  const auto it = std::ranges::find_if(m_surfaces, [&key](const auto& surface) { return surface->key == key; });
  return it == m_surfaces.end() ? nullptr : it->get();
}

const WidgetEditOverlay::Screen* WidgetEditOverlay::screenAt(float x, float y) const {
  const auto it = std::ranges::find_if(m_screens, [x, y](const Screen& screen) {
    return x >= screen.originX && x < screen.originX + screen.width && y >= screen.originY
        && y < screen.originY + screen.height;
  });
  return it == m_screens.end() ? nullptr : &*it;
}

float WidgetEditOverlay::uiScale() const {
  return desktop_widgets::widgetContentScale(
      m_services.config != nullptr ? accessibilitySettings(m_services.config->config()).uiScale : 1.0F
  );
}

std::vector<std::string> WidgetEditOverlay::widgetOrder(const std::string& screen) const {
  std::vector<std::string> order;
  for (const auto& placed : m_services.layout.shown()) {
    if (placed.screen == screen && placed.widget.enabled) {
      order.push_back(placed.widget.id);
    }
  }
  return order;
}

std::optional<std::string> WidgetEditOverlay::selectedId() const {
  if (const auto* resting = std::get_if<desktop_edit::Resting>(&m_state.mode)) {
    return resting->selected;
  }
  if (const auto* choosing = std::get_if<desktop_edit::Choosing>(&m_state.mode)) {
    return choosing->id;
  }
  if (const auto* styling = std::get_if<desktop_edit::Styling>(&m_state.mode)) {
    return styling->id;
  }
  return std::nullopt;
}

const GridWidgetState* WidgetEditOverlay::savedWidget(const std::string& id) const {
  const auto& widgets = m_services.layout.widgets();
  const auto it = std::ranges::find(widgets, id, &GridWidgetState::id);
  return it == widgets.end() ? nullptr : &*it;
}

const std::vector<settings::WidgetSettingSpec>& WidgetEditOverlay::styleSpecsOf(const std::string& id) const {
  static const std::vector<settings::WidgetSettingSpec> kNone;
  const GridWidgetState* widget = savedWidget(id);
  if (widget == nullptr || m_services.config == nullptr) {
    return kNone;
  }
  if (!m_styleSpecs
      || m_styleSpecs->id != id
      || m_styleSpecs->settings != widget->settings
      || m_styleSpecs->spot != widget->spot) {
    m_styleSpecs = StyleSpecs{
        .id = id,
        .settings = widget->settings,
        .spot = widget->spot,
        .specs = desktop_edit::styleSpecs(widget->type, widget->settings, m_services.config->config()),
    };
    if (widget->type == "world_clock" && desktop_edit::shapeOf(*widget) == WidgetSize::Small) {
      // One dial has one place.
      std::erase_if(m_styleSpecs->specs, [](const settings::WidgetSettingSpec& spec) {
        return spec.schema.key != "zone";
      });
    }
  }
  return m_styleSpecs->specs;
}

std::vector<WidgetSize> WidgetEditOverlay::sizesOf(const std::string& id) const {
  return desktop_edit::sizesOf(m_services.layout, id);
}

std::string WidgetEditOverlay::placeText(const std::string& id) const {
  for (const auto& placed : m_services.layout.shown()) {
    if (placed.widget.id != id) {
      continue;
    }
    if (const auto* spot = std::get_if<FreeSpot>(&placed.widget.spot)) {
      const auto percent = [](float share) { return std::to_string(std::lround(share * 100.0F)); };
      return i18n::tr(
          "desktop-widgets.edit.place", "name", desktop_edit::widgetName(placed.widget.type), "across",
          percent(spot->x), "down", percent(spot->y)
      );
    }
  }
  return {};
}

void WidgetEditOverlay::announce(const std::string& text) const {
  if (!text.empty()) {
    Announcer::instance().say(text, false);
  }
}

void WidgetEditOverlay::openGallery() {
  m_plugins.clear();
  for (const auto& option : desktop_settings::desktopWidgetTypeOptions()) {
    if (scripting::isValidPluginEntryId(option.value)) {
      m_plugins.push_back({option.value, option.label});
    }
  }
  m_available.clear();
  const DesktopWidgetFactory* factory = m_services.host.factory();
  for (const desktop_edit::CatalogueEntry& entry : desktop_edit::catalogue()) {
    const std::string type(entry.type);
    const bool known = std::ranges::contains(
        desktop_settings::desktopWidgetTypeSpecs(), entry.type, &desktop_settings::DesktopWidgetTypeSpec::type
    );
    if (factory != nullptr && known
        && (factory->createCard(type, entry.previewSettings, 1.0F, entry.defaultSize) != nullptr
            || factory->create(type, entry.previewSettings, 1.0F) != nullptr)) {
      m_available.push_back(type);
    }
  }
  const auto available = [this](const desktop_edit::CatalogueEntry& entry) {
    return std::ranges::contains(m_available, entry.type);
  };
  m_filters = desktop_edit::galleryFilters(available, m_plugins);
  updateOffers();
}

void WidgetEditOverlay::updateOffers() {
  const auto available = [this](const desktop_edit::CatalogueEntry& entry) {
    return std::ranges::contains(m_available, entry.type);
  };
  m_offers = desktop_edit::galleryOffers(m_filter, m_query, available, m_plugins);
}

std::vector<float> WidgetEditOverlay::tileWidths() const {
  const desktop_widgets::GridSpec grid{.scale = uiScale()};
  const WidgetBox small = desktop_widgets::boxOf(grid, {}, WidgetSize::Small);
  const WidgetBox medium = desktop_widgets::boxOf(grid, {}, WidgetSize::Medium);
  // Every preview is as high as the strip: a large widget is drawn at half the size of a small one.
  const float shrink = Tokens::componentDesktopEditPreviewHeight * uiScale() / small.height;
  std::vector<float> widths;
  for (const desktop_edit::Offer& offer : m_offers) {
    const bool wide = offer.entry != nullptr && offer.size == WidgetSize::Medium;
    widths.push_back(std::round((wide ? medium : small).width * shrink));
  }
  return widths;
}

void WidgetEditOverlay::schedulePreviews() {
  if (m_previewsPending || m_session == nullptr) {
    return;
  }
  m_previewsPending = true;
  // Outside every surface's frame.
  DeferredCall::callLaterIfAlive(m_session, [this] { renderPreviews(); });
}

void WidgetEditOverlay::renderPreviews() {
  m_previewsPending = false;
  const DesktopWidgetFactory* factory = m_services.host.factory();
  if (!isOpen() || m_surfaces.empty() || factory == nullptr) {
    return;
  }
  RenderTarget& shown = m_surfaces.front()->surface->renderTarget();
  float contentScale = 1.0F;
  for (const auto& surface : m_surfaces) {
    contentScale = std::max(contentScale, surface->surface->renderTarget().contentScale());
  }
  m_services.renderContext.makeCurrent(shown);
  const float scale = uiScale();
  const desktop_widgets::GridSpec grid{.scale = scale};
  const std::vector<float> widths = tileWidths();
  bool drawn = false;

  for (std::size_t i = 0; i < m_offers.size(); ++i) {
    const desktop_edit::Offer& offer = m_offers[i];
    if (offer.entry == nullptr) {
      continue;
    }
    auto found = m_previews.find(offer.key());
    if (found != m_previews.end()) {
      if (found->second->stale && found->second->widget != nullptr) {
        renderPreview(*found->second);
        drawn = true;
      }
      continue;
    }
    auto preview = std::make_unique<Preview>();
    Preview* raw = preview.get();
    preview->width = widths[i];
    preview->height = Tokens::componentDesktopEditPreviewHeight * scale;
    const WidgetSize size = offer.size;
    auto settings = offer.previewSettings();
    if (offer.type == "photo") {
      // With no picture every shape would show the same empty frame.
      settings.insert_or_assign("path", paths::assetPath("andromeda-wallpaper.png").string());
    }
    auto widget = factory->createCard(offer.type, settings, scale, size);
    if (auto* card = dynamic_cast<desktop_cards::WidgetCard*>(widget.get()); card != nullptr) {
      const WidgetBox box = desktop_widgets::boxOf(grid, {}, size);
      card->showSample();
      card->setBox(box.width, box.height);
      card->setGlassDrawn(true);
    } else if (auto* clock = dynamic_cast<DesktopGlassClock*>(widget.get()); clock != nullptr) {
      // A still has no backdrop to make glass of.
      settings.insert_or_assign("material", std::string("solid"));
      widget = factory->createCard(offer.type, settings, scale, size);
      auto* solid = static_cast<DesktopGlassClock*>(widget.get());
      solid->showSample();
      solid->setBox(preview->width, preview->height);
      solid->setPlace(preview->width, preview->height, {0.0F, 0.0F, preview->width, preview->height});
    } else if (offer.entry->still) {
      widget = factory->create(offer.type, settings, scale);
      if (widget != nullptr) {
        widget->showSample();
        const WidgetBox box = desktop_widgets::boxOf(grid, {}, size);
        widget->setGridBox(box.width, box.height);
        widget->setEditorPreview(true);
      }
    } else {
      widget.reset();
    }
    if (widget != nullptr) {
      const auto stale = [this, raw] {
        raw->stale = true;
        schedulePreviews();
      };
      widget->setUpdateCallback(stale);
      widget->setLayoutCallback(stale);
      widget->setRedrawCallback(stale);
      preview->still = std::make_unique<RenderTarget>();
      preview->still->createOffscreen(m_services.renderContext);
      preview->still->setContentScale(contentScale);
      preview->still->setLogicalSize(
          static_cast<std::uint32_t>(std::ceil(preview->width)),
          static_cast<std::uint32_t>(std::ceil(preview->height))
      );
      preview->still->resize(
          static_cast<std::uint32_t>(std::ceil(preview->width * contentScale)),
          static_cast<std::uint32_t>(std::ceil(preview->height * contentScale))
      );
      widget->setAnimationManager(&preview->animations);
      widget->create();
      widget->setContentScale(scale);
      widget->update(preview->still->renderer());
      widget->layout(preview->still->renderer());
      preview->root = ui::node({});
      preview->root->setSize(preview->width, preview->height);
      Node* holder = preview->root->addChild(ui::node({}));
      holder->addChild(widget->releaseRoot());
      preview->widget = std::move(widget);
      renderPreview(*preview);
      drawn = true;
    }
    m_previews.emplace(offer.key(), std::move(preview));
  }
  if (drawn) {
    refresh();
  }
}

void WidgetEditOverlay::renderPreview(Preview& preview) {
  preview.stale = false;
  DesktopWidget& widget = *preview.widget;
  Renderer& renderer = preview.still->renderer();
  widget.update(renderer);
  widget.layout(renderer);
  const float width = std::max(1.0F, widget.intrinsicWidth());
  const float height = std::max(1.0F, widget.intrinsicHeight());
  const float fit = std::min({1.0F, preview.width / width, preview.height / height});
  Node& holder = *preview.root->children().front();
  holder.setFrameSize(width, height);
  holder.setPosition((preview.width - width) * 0.5F, (preview.height - height) * 0.5F);
  holder.setScale(fit);
  preview.radius = 0.0F;
  if (widget.hasVisibleBackground()) {
    const DesktopWidget::BackgroundRect covered = widget.backgroundRect();
    preview.body = {
        (preview.width - width * fit) * 0.5F + covered.x * fit,
        (preview.height - height * fit) * 0.5F + covered.y * fit, covered.width * fit, covered.height * fit
    };
    preview.radius = widget.backgroundRadius() * fit;
  }
  // A still shows where things end up.
  preview.animations.tick(10'000.0F);
  (void)m_services.renderContext.renderScene(*preview.still, preview.root.get());
  preview.texture = m_services.renderContext.finishedOffscreenTexture(*preview.still);
}

void WidgetEditOverlay::prepareFrame(OverlaySurface& surface) {
  if (!isOpen() || surface.surface->width() == 0 || surface.surface->height() == 0) {
    return;
  }
  // Once per frame, however often the pointer moved.
  if (m_dragPending && m_press && m_press->screen == surface.key) {
    m_preparing = &surface;
    moveDrag();
    m_preparing = nullptr;
  }
  m_services.renderContext.makeCurrent(surface.surface->renderTarget());
  draw(surface);
}

void WidgetEditOverlay::draw(OverlaySurface& surface) {
  const auto screen = std::ranges::find(m_screens, surface.key, &Screen::key);
  if (screen == m_screens.end()) {
    return;
  }
  Renderer& renderer = surface.surface->renderTarget().renderer();
  UiPhaseScope layoutPhase(UiPhase::Layout);
  const float scale = uiScale();
  const EditMetrics metrics = EditMetrics::at(scale);

  if (surface.root == nullptr) {
    surface.root = ui::node({});
    surface.root->setAnimationManager(&surface.animations);
    surface.under = surface.root->addChild(ui::node({}));
    surface.drop.create(*surface.root);
    surface.chrome->build(*surface.root);
    surface.galleryGroup = surface.chrome->trayNode()->addChild(ui::node({}));
    // Its stops are the overlay's own.
    surface.galleryGroup->setExcludeSubtreeFromTabOrder(true);
    surface.galleryContent = surface.galleryGroup->addChild(ui::node({}));
    auto search = std::make_unique<Input>();
    search->setFrameVisible(false);
    search->setPlaceholder(i18n::tr("desktop-widgets.edit.search"));
    search->setValue(m_query);
    search->setOnChange([this](const std::string& text) {
      m_query = text;
      m_scroll = 0.0F;
      updateOffers();
      refresh();
    });
    surface.search = static_cast<Input*>(surface.galleryGroup->addChild(std::move(search)));
    surface.popoverGroup = surface.root->addChild(ui::node({}));
    surface.styleGroup = surface.root->addChild(ui::node({}));
    surface.ringGroup = surface.root->addChild(ui::node({}));
    auto ghost = std::make_unique<ImageNode>();
    ghost->setPremultiplied(true);
    ghost->setUvRect({0.0F, 1.0F, 1.0F, -1.0F}); // a still's rows start at the bottom
    ghost->setVisible(false);
    surface.ghost = static_cast<ImageNode*>(surface.root->addChild(std::move(ghost)));
    for (Box** guide : {&surface.guideX, &surface.guideY}) {
      *guide = addBox(*surface.root, {}, 0.0F, fixedColorSpec(Color{1.0F, 1.0F, 1.0F, 0.8F}));
      (*guide)->setVisible(false);
    }
    // The dispatcher serves the tools, the search field and the style panel: nothing drawn above them takes a press.
    // The groups of the search field and the panel have no size of their own, so that they cover no tool.
    for (Node* above :
         {surface.galleryContent, surface.popoverGroup, surface.ringGroup, static_cast<Node*>(surface.ghost)}) {
      above->setHitTestVisible(false);
    }
    surface.root->setPopupContext(surface.selects.get());
    surface.dispatcher.setSceneRoot(surface.root.get());
    surface.surface->setSceneRoot(surface.root.get());
  }

  const auto width = static_cast<float>(surface.surface->width());
  const auto height = static_cast<float>(surface.surface->height());
  surface.root->setSize(width, height);
  for (Node* group :
       {surface.under, surface.galleryContent, surface.popoverGroup, surface.ringGroup}) {
    group->setSize(width, height);
  }

  const bool dragging = std::holds_alternative<desktop_edit::Dragging>(m_state.mode);
  const WidgetBox& area = screen->controls;
  surface.chrome->setTools(m_tools->tools(surface.key));
  surface.chrome->setAway(dragging);
  AuthRect clockAt;
  if (const GridWidgetState* clock = m_tools->subject(surface.key)) {
    const auto& shown = m_services.layout.shown();
    const auto at = std::ranges::find_if(shown, [&](const auto& placed) {
      return placed.screen == surface.key && placed.widget.id == clock->id;
    });
    if (at != shown.end()) {
      clockAt = {at->box.x, at->box.y, at->box.width, at->box.height};
    }
  }
  surface.chrome->setClockAt(clockAt);
  surface.chrome->layout(renderer, {area.x, area.y, area.width, area.height}, scale);
  desktop_edit::ToolsInput tools;
  if (!dragging) {
    tools.top = boxOf(surface.chrome->top());
    tools.tray = boxOf(surface.chrome->trayTarget());
    if (editor::opensCard(m_tools->tab())) {
      tools.card = boxOf(surface.chrome->card());
    }
    tools.gallery = m_tools->tab() == editor::Tab::Widgets;
    tools.body = boxOf(surface.chrome->body());
    tools.row = boxOf(surface.chrome->row());
  }
  const auto buttonWidth = [&](std::string_view key) {
    auto probe = ui::label({
        .text = i18n::tr(key),
        .fontSize = Tokens::typeBody.size * scale,
        .fontWeight = FontWeight::SemiBold,
        .maxLines = 1,
    });
    probe->measure(renderer);
    return std::ceil(probe->width()) + 2.0F * Tokens::spaceP12 * scale;
  };
  desktop_edit::ViewInput input{
      .screenWidth = screen->width,
      .screenHeight = screen->height,
      .usable = screen->controls,
      .scroll = m_scroll,
      .chipScroll = m_chipScroll,
      .tools = tools,
      .tidyWidth = buttonWidth("desktop-widgets.edit.tidy-up"),
      .rtl = Style::rtl(),
  };
  const float cardRadius = Style::scaledRadius(Tokens::radiusR24, scale);
  for (const auto& placed : m_services.layout.shown()) {
    if (placed.screen == surface.key && placed.widget.enabled) {
      input.widgets.push_back(
          {placed.widget.id, placed.box, m_services.host.cornerRadiusOf(placed.widget.id).value_or(cardRadius)}
      );
    }
  }
  if (const auto* drag = std::get_if<desktop_edit::Dragging>(&m_state.mode)) {
    std::visit(
        Overload{
            [&](const desktop_edit::DragExisting& existing) { input.lifted = existing.id; },
            [&](const desktop_edit::DragSize& sized) { input.lifted = sized.id; },
            [](const desktop_edit::DragNew&) {},
        },
        drag->source
    );
    if (drag->drop && drag->drop->screen == surface.key) {
      input.held = drag->drop->box;
    }
  }
  if (const auto* choosing = std::get_if<desktop_edit::Choosing>(&m_state.mode)) {
    input.popover =
        desktop_edit::PopoverInput{choosing->id, sizesOf(choosing->id), !styleSpecsOf(choosing->id).empty()};
  }
  input.panel = syncStylePanel(surface);
  for (const desktop_edit::GalleryFilter filter : m_filters) {
    input.chipWidths.push_back(buttonWidth(desktop_edit::filterNameKey(filter)));
  }
  input.tileWidths = tileWidths();
  surface.chipWidths = input.chipWidths;
  surface.view = desktop_edit::buildView(input, metrics);
  placeStylePanel(surface);

  if (std::exchange(surface.stale, false)) {
    input.held.reset();
    drawWidgets(surface, *surface.under, desktop_edit::buildView(input, metrics));
    if (tools.gallery) {
      drawGallery(surface, *surface.galleryContent);
    }
    drawPopover(surface, *surface.popoverGroup);
    drawFocusRing(surface, *surface.ringGroup);
  }
  placeGallery(surface);
  placeDrag(surface);
  updateGlass(surface);
  surface.dispatcher.syncPointerHover();
  if (!std::exchange(m_drawn, true) && m_actions.shown) {
    // Its first frame goes out as this one ends.
    DeferredCall::callLaterIfAlive(m_session, [this] { m_actions.shown(); });
  }
}

// The gallery goes with the tray: it fades as that grows and leaves with it while a widget is dragged.
void WidgetEditOverlay::placeGallery(OverlaySurface& surface) {
  const std::optional<editor::Tab> tab = m_tools->tab();
  if (tab == editor::Tab::Widgets) {
    surface.galleryShown = true;
  } else if ((tab.has_value() && !editor::opensCard(tab)) || surface.chrome->contentOpacity() <= 0.0F) {
    surface.galleryShown = false;
  }
  const AuthRect now = surface.chrome->trayNow();
  const AuthRect rest = surface.chrome->tray();
  surface.galleryGroup->setVisible(surface.galleryShown && surface.chrome->contentOpacity() > 0.0F);
  surface.galleryGroup->setHitTestVisible(tab == editor::Tab::Widgets);
  surface.galleryGroup->setOpacity(surface.chrome->contentOpacity());
  // Its nodes lie where they are on the screen, in a tray that moves.
  surface.galleryGroup->setPosition(-now.x, now.bottom() - rest.bottom() - now.y);
}

void WidgetEditOverlay::placeDrag(OverlaySurface& surface) {
  for (const auto& button : surface.buttons) {
    button.node->setVisible(std::ranges::any_of(surface.view.items, [&button](const ViewItem& item) {
      return item.part == button.part && item.id == button.id;
    }));
  }

  const Preview* held = nullptr;
  if (const auto it = m_previews.find(m_ghostKey); it != m_previews.end() && it->second->texture) {
    held = it->second.get();
  }
  const bool ghostHere = m_ghost && m_ghost->screen == surface.key && held != nullptr;
  surface.ghost->setVisible(ghostHere);
  if (ghostHere) {
    surface.ghost->setTextureId(held->texture);
    surface.ghost->setFrameSize(held->width, held->height);
    surface.ghost->setPosition(m_ghost->x - held->width * 0.5F, m_ghost->y - held->height * 0.5F);
  }

  const auto* dragging = std::get_if<desktop_edit::Dragging>(&m_state.mode);
  const desktop_edit::DropPlace* drop =
      dragging != nullptr && dragging->drop && dragging->drop->screen == surface.key ? &*dragging->drop : nullptr;
  // A widget that is there already shows where it goes by itself.
  if (drop != nullptr && std::holds_alternative<desktop_edit::DragNew>(dragging->source)) {
    surface.drop.show(surface.surface->renderTarget().renderer(), drop->box, uiScale());
  } else {
    surface.drop.hide();
  }
  const float line = std::max(1.0F, std::round(uiScale()));
  const bool upright = drop != nullptr && drop->guideX.has_value();
  surface.guideX->setVisible(upright);
  if (upright) {
    surface.guideX->setPosition(std::round(*drop->guideX - line * 0.5F), 0.0F);
    surface.guideX->setSize(line, surface.root->height());
  }
  const bool level = drop != nullptr && drop->guideY.has_value();
  surface.guideY->setVisible(level);
  if (level) {
    surface.guideY->setPosition(0.0F, std::round(*drop->guideY - line * 0.5F));
    surface.guideY->setSize(surface.root->width(), line);
  }
}

void WidgetEditOverlay::drawWidgets(OverlaySurface& surface, Node& parent, const desktop_edit::View& all) {
  surface.glassFallbackNodes.clear();
  clearChildren(parent);
  surface.buttons.clear();
  Renderer& renderer = surface.surface->renderTarget().renderer();
  const float scale = uiScale();
  const std::optional<std::string> selected = selectedId();
  const float cardRadius = Style::scaledRadius(Tokens::radiusR24, scale);
  const std::string key = surface.key;
  // The outline of a widget that lies under a tool or its style panel goes under that too.
  std::vector<WidgetBox> over;
  if (!std::holds_alternative<desktop_edit::Dragging>(m_state.mode)) {
    over = {boxOf(surface.chrome->top()), boxOf(surface.chrome->trayTarget())};
    if (editor::opensCard(m_tools->tab())) {
      over.push_back(boxOf(surface.chrome->card()));
    }
  }
  for (const ViewItem& item : surface.view.items) {
    if (item.part == Part::Panel) {
      over.push_back(item.rect);
    }
  }

  for (const ViewItem& item : surface.view.items) {
    if (item.part == Part::Widget) {
      addAccessible(parent, item.rect, placeText(item.id), [this, id = item.id, key] {
        click({.part = Part::Widget, .id = id}, key);
      });
      if (selected == item.id) {
        const float gap = Tokens::componentDesktopEditRingGap * scale;
        const WidgetBox ring{
            item.rect.x - gap, item.rect.y - gap, item.rect.width + 2.0F * gap, item.rect.height + 2.0F * gap
        };
        const float radius = m_services.host.cornerRadiusOf(item.id).value_or(cardRadius) + gap;
        for (const WidgetBox& part : around(ring, over)) {
          auto clip = ui::node({});
          clip->setPosition(part.x, part.y);
          clip->setSize(part.width, part.height);
          clip->setClipChildren(true);
          Box* box = addBox(
              *parent.addChild(std::move(clip)), {ring.x - part.x, ring.y - part.y, ring.width, ring.height},
              std::min(radius, ring.height * 0.5F), clearColorSpec()
          );
          box->setBorder(fixedColorSpec(Color{1.0F, 1.0F, 1.0F, 0.95F}), Tokens::componentDesktopEditRing * scale);
        }
      }
    }
  }
  // Over every selection outline.
  for (const ViewItem& item : all.items) {
    const bool handle = item.part == Part::Handle;
    if (!handle && item.part != Part::Close) {
      continue;
    }
    auto group = ui::node({});
    group->setSize(parent.width(), parent.height());
    Node& button = *parent.addChild(std::move(group));
    surface.buttons.push_back({item.part, item.id, &button});
    const bool hovered = m_hover && m_hover->part == item.part && m_hover->id == item.id;
    WidgetBox below = item.rect;
    below.y += scale;
    addBox(button, below, below.width * 0.5F, fixedColorSpec(Color{0.0F, 0.0F, 0.0F, 0.4F}))
        ->setShadow(4.0F * scale, scale);
    addBox(
        button, item.rect, item.rect.width * 0.5F,
        fixedColorSpec(Color{1.0F, 1.0F, 1.0F, hovered ? 1.0F : 0.94F})
    );
    Glyph* symbol = addGlyph(
        button, renderer, handle ? "arrows-diagonal-2" : "close", Tokens::componentDesktopEditCloseSymbol * scale,
        fixedColorSpec(Color{32.0F / 255.0F, 36.0F / 255.0F, 46.0F / 255.0F, 1.0F})
    );
    centre(*symbol, item.rect);
    if (handle) {
      continue;
    }
    const auto placed = std::ranges::find(m_services.layout.widgets(), item.id, &GridWidgetState::id);
    const std::string name = placed != m_services.layout.widgets().end() ? desktop_edit::widgetName(placed->type) : std::string{};
    addAccessible(button, item.rect, i18n::tr("desktop-widgets.edit.remove", "name", name), [this, id = item.id, key] {
      click({.part = Part::Close, .id = id}, key);
    });
  }
}

void WidgetEditOverlay::drawGallery(OverlaySurface& surface, Node& parent) {
  clearChildren(parent);
  surface.openTileGlass.clear();
  Renderer& renderer = surface.surface->renderTarget().renderer();
  const float scale = uiScale();
  const std::string key = surface.key;
  const float body = Tokens::typeBody.size * scale;
  const float footnote = Tokens::typeFootnote.size * scale;
  Node* strip = nullptr;
  Node* chips = nullptr;
  bool missing = false;

  for (const ViewItem& item : surface.view.items) {
    const bool hovered = m_hover && m_hover->part == item.part && m_hover->index == item.index;
    if (item.part == Part::Search) {
      addBox(parent, item.rect, item.rect.height * 0.5F, colorSpecFromRole(ColorRole::Fill1));
      const float inset = Tokens::spaceP12 * scale;
      Glyph* glass = addGlyph(
          parent, renderer, "search", Tokens::spaceP16 * scale, colorSpecFromRole(ColorRole::Label2)
      );
      // The symbol leads the field: on its right in a right-to-left language.
      glass->setPosition(
          Style::rtl() ? item.rect.x + item.rect.width - inset - glass->width() : item.rect.x + inset,
          std::round(item.rect.y + (item.rect.height - glass->height()) * 0.5F)
      );
      surface.search->setFontSize(body);
      surface.search->setControlHeight(item.rect.height);
      surface.search->setHorizontalPadding(Tokens::spaceP4 * scale);
      const float lead = inset + Tokens::spaceP16 * scale + Tokens::spaceP4 * scale;
      // Typed on another screen, or before this one opened.
      if (surface.search->value() != m_query) {
        surface.search->setValue(m_query);
      }
      surface.search->setSize(item.rect.width - lead - inset, item.rect.height);
      surface.search->setPosition(item.rect.x + (Style::rtl() ? inset : lead), item.rect.y);
      surface.search->layout(renderer);
    } else if (item.part == Part::Chip && static_cast<std::size_t>(item.index) < m_filters.size()) {
      if (chips == nullptr) {
        auto node = ui::node({});
        node->setPosition(surface.view.chips.x, surface.view.chips.y);
        node->setSize(surface.view.chips.width, surface.view.chips.height);
        node->setClipChildren(true);
        chips = parent.addChild(std::move(node));
      }
      const WidgetBox rect{
          item.rect.x - surface.view.chips.x, item.rect.y - surface.view.chips.y, item.rect.width, item.rect.height
      };
      const desktop_edit::GalleryFilter filter = m_filters[static_cast<std::size_t>(item.index)];
      const bool current = filter == m_filter;
      if (current || hovered) {
        addBox(*chips, rect, rect.height * 0.5F, colorSpecFromRole(current ? ColorRole::Label1 : ColorRole::Fill1));
      }
      const std::string name = i18n::tr(desktop_edit::filterNameKey(filter));
      Label* label = addLabel(
          *chips, renderer,
          {.text = name, .size = body, .color = current ? ColorRole::SolidRegular : ColorRole::Label2,
           .weight = FontWeight::SemiBold}
      );
      centre(*label, rect);
      addAccessible(*chips, rect, name, [this, index = item.index, key] {
        click({.part = Part::Chip, .index = index}, key);
      });
    } else if (item.part == Part::Tidy) {
      addBox(
          parent, item.rect, item.rect.height * 0.5F, colorSpecFromRole(hovered ? ColorRole::Fill2 : ColorRole::Fill1)
      );
      const std::string name = i18n::tr("desktop-widgets.edit.tidy-up");
      centre(*addLabel(parent, renderer, {.text = name, .size = body, .weight = FontWeight::SemiBold}), item.rect);
      addAccessible(parent, item.rect, name, [this, key] { click({.part = Part::Tidy}, key); });
    } else if (item.part == Part::Tile && static_cast<std::size_t>(item.index) < m_offers.size()) {
      if (strip == nullptr) {
        auto node = ui::node({});
        node->setPosition(surface.view.strip.x, surface.view.strip.y);
        node->setSize(surface.view.strip.width, surface.view.strip.height);
        node->setClipChildren(true);
        strip = parent.addChild(std::move(node));
      }
      const desktop_edit::Offer& offer = m_offers[static_cast<std::size_t>(item.index)];
      const WidgetBox slot{
          item.rect.x - surface.view.strip.x, item.rect.y - surface.view.strip.y, item.rect.width, item.rect.height
      };
      const auto preview = m_previews.find(offer.key());
      if (offer.entry != nullptr && preview == m_previews.end()) {
        missing = true;
      }
      if (preview != m_previews.end() && preview->second->radius > 0.0F) {
        WidgetBox tileBody = preview->second->body;
        tileBody.x += item.rect.x;
        tileBody.y += item.rect.y;
        const WidgetBox& stripBox = surface.view.strip;
        if (tileBody.x >= stripBox.x && tileBody.x + tileBody.width <= stripBox.x + stripBox.width) {
          surface.openTileGlass.emplace_back(tileBody, preview->second->radius);
        }
      }
      if (preview != m_previews.end() && preview->second->texture) {
        auto image = std::make_unique<ImageNode>();
        image->setTextureId(preview->second->texture);
        image->setPremultiplied(true);
        image->setUvRect({0.0F, 1.0F, 1.0F, -1.0F}); // a still's rows start at the bottom
        image->setPosition(slot.x, slot.y);
        image->setFrameSize(preview->second->width, preview->second->height);
        strip->addChild(std::move(image));
      } else if (offer.entry == nullptr || preview != m_previews.end()) {
        // Nothing of its own to show: its symbol and name.
        addBox(*strip, slot, Style::scaledRadius(Tokens::radiusR24, scale), colorSpecFromRole(ColorRole::Fill1));
        Glyph* symbol = addGlyph(
            *strip, renderer, offer.entry != nullptr && !offer.entry->symbol.empty() ? offer.entry->symbol : "apps",
            Tokens::spaceP32 * scale, colorSpecFromRole(ColorRole::Label1)
        );
        centre(*symbol, slot);
      }
      Label* caption = addLabel(
          *strip, renderer,
          {.text = offer.name, .size = footnote, .color = ColorRole::Label2, .maxWidth = slot.width}
      );
      centre(
          *caption,
          {slot.x, (Tokens::componentDesktopEditPreviewHeight + Tokens::componentDesktopEditCaptionGap) * scale,
           slot.width, Tokens::spaceP16 * scale}
      );
      addAccessible(
          parent, item.rect, i18n::tr("desktop-widgets.edit.add", "name", offer.name),
          [this, index = item.index, key] { addOffer(index, key); }
      );
    }
  }
  if (m_offers.empty()) {
    Label* none = addLabel(
        parent, renderer,
        {.text = i18n::tr("desktop-widgets.edit.no-results"), .size = body, .color = ColorRole::Label2}
    );
    centre(*none, surface.view.strip);
  }
  if (missing) {
    schedulePreviews();
  }
}

void WidgetEditOverlay::drawPopover(OverlaySurface& surface, Node& parent) {
  clearChildren(parent);
  Renderer& renderer = surface.surface->renderTarget().renderer();
  const float scale = uiScale();
  const std::string key = surface.key;
  const std::optional<std::string> selected = selectedId();
  if (!selected) {
    return;
  }
  const std::vector<WidgetSize> sizes = sizesOf(*selected);
  const auto shown = m_services.layout.shown();
  const auto placed = std::ranges::find_if(shown, [&](const auto& p) { return p.widget.id == *selected; });
  if (placed == shown.end()) {
    return;
  }
  std::vector<ViewItem> segments;
  std::ranges::copy_if(surface.view.items, std::back_inserter(segments), [](const ViewItem& item) {
    return item.part == Part::Size;
  });
  if (segments.empty()) {
    return;
  }
  // The segments lie either way round.
  const float left = std::min(segments.front().rect.x, segments.back().rect.x);
  const WidgetBox track{
      left, segments.front().rect.y,
      static_cast<float>(segments.size()) * segments.front().rect.width, segments.front().rect.height
  };
  addBox(parent, track, track.height * 0.5F, colorSpecFromRole(ColorRole::Fill1));
  for (const ViewItem& item : segments) {
    if (static_cast<std::size_t>(item.index) >= sizes.size()) {
      continue;
    }
    const WidgetSize size = sizes[static_cast<std::size_t>(item.index)];
    const bool current = desktop_edit::sizeNow(m_services.layout, *selected) == size;
    if (current) {
      addBox(parent, item.rect, item.rect.height * 0.5F, colorSpecFromRole(ColorRole::Label1));
    }
    Label* label = addLabel(
        parent, renderer,
        {.text = i18n::tr(sizeLetterKey(size)), .size = Tokens::typeBody.size * scale,
         .color = current ? ColorRole::SolidRegular : ColorRole::Label1, .weight = FontWeight::SemiBold}
    );
    centre(*label, item.rect);
    addAccessible(parent, item.rect, i18n::tr(sizeNameKey(size)), [this, size] { resizeSelected(size); });
  }
  const auto style = std::ranges::find(surface.view.items, Part::Style, &ViewItem::part);
  if (style == surface.view.items.end()) {
    return;
  }
  if (m_hover && m_hover->part == Part::Style) {
    addBox(parent, style->rect, style->rect.height * 0.5F, colorSpecFromRole(ColorRole::Fill1));
  }
  Glyph* symbol =
      addGlyph(parent, renderer, "settings", Tokens::sizeSymbol * scale, colorSpecFromRole(ColorRole::Label1));
  centre(*symbol, style->rect);
  addAccessible(parent, style->rect, i18n::tr("desktop-widgets.style.open"), [this, id = *selected, key] {
    click({.part = Part::Style, .id = id}, key);
  });
}

WidgetEditOverlay::OverlaySurface* WidgetEditOverlay::styleSurface() const {
  if (!std::holds_alternative<desktop_edit::Styling>(m_state.mode)) {
    return nullptr;
  }
  const auto it = std::ranges::find_if(m_surfaces, [](const auto& surface) { return surface->style != nullptr; });
  return it == m_surfaces.end() ? nullptr : it->get();
}

std::optional<desktop_edit::PanelInput> WidgetEditOverlay::syncStylePanel(OverlaySurface& surface) {
  const auto* styling = std::get_if<desktop_edit::Styling>(&m_state.mode);
  const GridWidgetState* widget = styling != nullptr ? savedWidget(styling->id) : nullptr;
  bool here = false;
  if (widget != nullptr) {
    here = std::ranges::any_of(m_services.layout.shown(), [&](const auto& placed) {
      return placed.widget.id == widget->id && placed.screen == surface.key;
    });
  }
  if (surface.style != nullptr && (!here || surface.style->id() != styling->id)) {
    surface.selects->closeSelectDropdown();
    surface.style.reset();
    surface.controlHovered = false;
  }
  if (!here) {
    return std::nullopt;
  }
  const bool opens = surface.style == nullptr;
  if (opens) {
    surface.style = std::make_unique<WidgetStylePanel>(
        *surface.styleGroup, surface.dispatcher,
        WidgetStylePanel::Actions{
            .change = [this](
                          const std::string& key, WidgetSettingValue value
                      ) { return changeSetting(key, std::move(value)); },
            .settle = [this](const std::string& key) { settleSetting(key); },
        }
    );
  }
  const float scale = uiScale();
  const auto screen = std::ranges::find(m_screens, surface.key, &Screen::key);
  const EditMetrics metrics = EditMetrics::at(scale);
  std::vector<settings::WidgetSettingSpec> specs = styleSpecsOf(widget->id);
  if (const auto depth = std::ranges::find(specs, "behind", [](const auto& spec) { return spec.schema.key; });
      depth != specs.end()) {
    const std::string_view note = m_services.host.depthNote(widget->id);
    depth->note = note.empty() ? std::string() : i18n::tr(note);
  }
  surface.style->sync(
      surface.surface->renderTarget().renderer(),
      {
          .id = widget->id,
          .title = desktop_edit::widgetName(widget->type),
          .specs = std::move(specs),
          .settings = widget->settings,
          .width = std::min(metrics.styleWidth, screen->controls.width - metrics.edge - metrics.edge),
          .scale = scale,
      }
  );
  if (opens && m_keyboardFocus) {
    surface.style->focusFirst();
  }
  desktop_edit::PanelInput panel{.id = widget->id, .height = surface.style->fullHeight()};
  if (const auto& box = surface.style->box()) {
    panel.at = desktop_edit::WidgetPoint{box->x, box->y};
    panel.held = surface.dispatcher.pointerCaptured();
  }
  return panel;
}

void WidgetEditOverlay::placeStylePanel(OverlaySurface& surface) {
  if (surface.style == nullptr) {
    return;
  }
  const auto panel = std::ranges::find(surface.view.items, Part::Panel, &ViewItem::part);
  if (panel != surface.view.items.end()) {
    surface.style->place(surface.surface->renderTarget().renderer(), panel->rect);
  }
}

void WidgetEditOverlay::changeSetting(const std::string& key, WidgetSettingValue value) {
  const auto* styling = std::get_if<desktop_edit::Styling>(&m_state.mode);
  const GridWidgetState* widget = styling != nullptr ? savedWidget(styling->id) : nullptr;
  if (widget == nullptr) {
    return;
  }
  const std::string id = widget->id;
  const std::string type = widget->type;
  const desktop_edit::WidgetSettings before = widget->settings;
  dispatch(desktop_edit::AdjustSettings{id, desktop_edit::withSetting(type, before, key, value), key, false});
}

void WidgetEditOverlay::settleSetting(const std::string& key) {
  const auto* styling = std::get_if<desktop_edit::Styling>(&m_state.mode);
  const GridWidgetState* widget = styling != nullptr ? savedWidget(styling->id) : nullptr;
  if (widget != nullptr) {
    dispatch(desktop_edit::AdjustSettings{widget->id, widget->settings, key, true});
  }
}

void WidgetEditOverlay::drawFocusRing(OverlaySurface& surface, Node& parent) {
  clearChildren(parent);
  if (!m_keyboardFocus || !m_focus || m_focus->part == Part::Widget || m_activeScreen != surface.key) {
    return;
  }
  for (const ViewItem& item : surface.view.items) {
    if (item.part != m_focus->part || item.index != m_focus->index) {
      continue;
    }
    // Scrolled out of its row, it has no ring outside the panel.
    const WidgetBox* row = item.part == Part::Chip ? &surface.view.chips
        : item.part == Part::Tile ? &surface.view.strip
                                  : nullptr;
    if (row != nullptr && (item.rect.x < row->x || item.rect.x + item.rect.width > row->x + row->width)) {
      break;
    }
    const float radius = item.part == Part::Tile ? Style::scaledRadius(Tokens::radiusR24, uiScale())
                                                 : item.rect.height * 0.5F;
    FocusRing ring;
    ring.sync(parent, true, {item.rect.x, item.rect.y, item.rect.width, item.rect.height, radius});
    break;
  }
}

void WidgetEditOverlay::tabShown(std::optional<editor::Tab> tab) {
  setSearchFocus(nullptr);
  if (m_focus && isGallery(m_focus->part)) {
    m_focus.reset();
  }
  m_hover.reset();
  if (tab.has_value()) {
    closePopover();
  }
  if (editor::opensCard(tab)) {
    // The outline says which widget the tools set.
    if (const GridWidgetState* set = m_tools->subject(m_activeScreen); set != nullptr && selectedId() != set->id) {
      dispatch(desktop_edit::Select{std::string(set->id)});
    } else if (set == nullptr && tab == editor::Tab::Text) {
      typeWords();
    }
  }
  refresh();
}

void WidgetEditOverlay::updateGlass(OverlaySurface& surface) {
  const float scale = uiScale();
  const glass::Material material = Style::islandGlass();
  std::vector<GlassCard> cards;
  const auto card = [&](const WidgetBox& rect, float radius, glass::Role role, Node* ink, bool shadow) {
    cards.push_back(
        GlassCard{
            .rect = GlassRect::from(inputRect(rect)),
            .radius = radius,
            .material = material,
            .node = ink,
            .role = role,
            .shadow = shadow,
            .inkRoot = ink,
        }
    );
  };
  // Shapes draw in this order, the first lowest.
  surface.chrome->addGlass(cards);
  if (surface.galleryGroup->visible() && surface.chrome->contentOpacity() >= 1.0F) {
    const float dy = surface.galleryGroup->y() + surface.chrome->trayNow().y;
    for (const auto& [tileBody, tileRadius] : surface.openTileGlass) {
      WidgetBox body = tileBody;
      body.y += dy;
      card(body, tileRadius, glass::Role::Module, surface.chrome->trayNode(), false);
    }
  }
  for (const ViewItem& item : surface.view.items) {
    if (item.part == Part::Popover) {
      card(item.rect, item.rect.height * 0.5F, glass::Role::Panel, surface.popoverGroup, true);
    } else if (item.part == Part::Panel) {
      card(item.rect, Style::scaledRadius(Tokens::radiusR20, scale), glass::Role::Panel, surface.styleGroup, true);
    }
  }
  for (Node* old : surface.glassFallbackNodes) {
    (void)surface.under->removeChild(old);
  }
  surface.glassFallbackNodes.clear();
  if (!surface.surface->setGlassCards(cards)) {
    // No compositor tint: each piece paints its own ground.
    std::size_t at = 0;
    for (const GlassCard& each : cards) {
      auto ground = ui::box({});
      ground->setPosition(each.rect.x, each.rect.y);
      ground->setSize(each.rect.width, each.rect.height);
      const auto* radius = std::get_if<float>(&each.radius);
      ground->setRadius(radius != nullptr ? *radius : each.rect.height * 0.5F);
      ground->setFill(colorSpecFromRole(materialRole(), material.tint));
      ground->setHitTestVisible(false);
      Node* raw = ground.get();
      (void)surface.under->insertChildAt(at++, std::move(ground));
      surface.glassFallbackNodes.push_back(raw);
    }
  }
  surface.glass.apply(*surface.surface, GlassSurface::Kind::Shape);
  updateContentRegion(surface);
}

void WidgetEditOverlay::updateContentRegion(OverlaySurface& surface) {
  DskSurfaceClient* dsk = surface.surface->dsk();
  if (dsk == nullptr) {
    return;
  }
  // The selection's outline, a focus ring and a button's shadow lie outside their item.
  const float pad = std::ceil(8.0F * uiScale());
  std::vector<InputRect> rects;
  const auto add = [&](const WidgetBox& box) {
    rects.push_back(inputRect({box.x - pad, box.y - pad, box.width + 2.0F * pad, box.height + 2.0F * pad}));
  };
  std::vector<GlassCard> tools;
  surface.chrome->addGlass(tools);
  for (const GlassCard& tool : tools) {
    add({tool.rect.x, tool.rect.y, tool.rect.width, tool.rect.height});
  }
  for (const ViewItem& item : surface.view.items) {
    if (item.part == Part::Widget
        || item.part == Part::Close
        || item.part == Part::Handle
        || item.part == Part::Popover
        || item.part == Part::Panel) {
      add(item.rect);
    }
  }
  for (const Node* node : {surface.drop.node(), static_cast<const Node*>(surface.ghost),
                           static_cast<const Node*>(surface.guideX), static_cast<const Node*>(surface.guideY)}) {
    if (node != nullptr && node->visible()) {
      add({node->x(), node->y(), node->width(), node->height()});
    }
  }
  if (rects != surface.contentRects && dsk->setContentRegion(m_services.wayland.compositor(), rects)) {
    surface.contentRects = std::move(rects);
  }
}

bool WidgetEditOverlay::onPointerEvent(const PointerEvent& event) {
  if (!isOpen()) {
    return false;
  }
  // An open list takes every press: one outside it closes it and does nothing else.
  for (const auto& surface : m_surfaces) {
    if (surface->selects == nullptr || !surface->selects->isSelectDropdownOpen()) {
      continue;
    }
    if (surface->selects->onPointerEvent(event)) {
      return true;
    }
    if (event.type == PointerEvent::Type::Button && event.pressed) {
      surface->selects->closeSelectDropdown();
      return true;
    }
  }
  auto* target = static_cast<wl_surface*>(event.nativeSurface);
  if (target == nullptr) {
    target = m_services.wayland.lastPointerSurface();
  }
  const auto it = std::ranges::find_if(m_surfaces, [target](const auto& surface) {
    return surface->surface->wlSurface() == target;
  });
  if (it == m_surfaces.end()) {
    return false;
  }
  OverlaySurface& surface = **it;
  if (surface.root == nullptr) {
    return true;
  }
  const auto x = static_cast<float>(event.sx);
  const auto y = static_cast<float>(event.sy);
  if (toolsPointer(surface, event)) {
    return true;
  }
  switch (event.type) {
  case PointerEvent::Type::Enter:
    surface.dispatcher.pointerEnter(x, y, event.serial);
    motion(surface, event);
    break;
  case PointerEvent::Type::Leave:
    surface.dispatcher.pointerLeave();
    surface.controlHovered = false;
    surface.toolPressed = false;
    // Also a cancelled touch: the release of this press never comes.
    if (m_press && m_press->screen == surface.key) {
      endPress(false);
    }
    if (m_hover) {
      m_hover.reset();
      invalidate(surface);
    }
    break;
  case PointerEvent::Type::Motion:
    motion(surface, event);
    break;
  case PointerEvent::Type::Button:
    if (event.button == BTN_RIGHT && event.pressed) {
      // What a right click on the desktop does: the widget's sizes and settings.
      endPress(false);
      const ViewItem* item = desktop_edit::hitTest(surface.view, x, y);
      if (item != nullptr && item->part == Part::Widget) {
        const ViewItem clicked = *item;
        click(clicked, surface.key);
      }
      break;
    }
    if (event.button != BTN_LEFT) {
      break;
    }
    if (event.pressed) {
      press(surface, event);
    } else {
      release(surface, event);
    }
    break;
  case PointerEvent::Type::Axis: {
    const ViewItem* item = desktop_edit::hitTest(surface.view, x, y);
    if (item != nullptr && item->part == Part::Panel) {
      surface.dispatcher.pointerAxis(
          x, y, event.axis, event.axisSource, event.axisValue, event.axisDiscrete, event.axisValue120, event.axisLines
      );
      break;
    }
    if (item != nullptr && (item->part == Part::Tile || item->part == Part::Gallery || item->part == Part::Chip)) {
      float step = event.axisLines != 0.0F ? event.axisLines * Tokens::spaceP48 * uiScale()
                                           : static_cast<float>(event.axisValue) * 4.0F;
      // Sideways, the next one lies on the left in a right-to-left language.
      if (Style::rtl() && event.axis == PointerAxis::Horizontal) {
        step = -step;
      }
      // One place for every screen; a narrower one scrolls further, so it starts from what this one shows.
      if (surface.view.overChips(x, y)) {
        m_chipScroll = std::clamp(
            std::min(m_chipScroll, surface.view.chipScrollMax) + step, 0.0F, surface.view.chipScrollMax
        );
      } else {
        m_scroll = std::clamp(std::min(m_scroll, surface.view.scrollMax) + step, 0.0F, surface.view.scrollMax);
      }
      refresh();
    }
    break;
  }
  }
  // Only the search field and the style panel draw anything of their own on input.
  if (m_session != nullptr && surface.style != nullptr && surface.style->layoutDirty()) {
    surface.surface->requestLayout();
  } else if (m_session != nullptr && surface.root->paintDirty()) {
    surface.surface->requestRedraw();
  }
  return true;
}

// The tools of the editor take what happens over them; the gallery in the tray is the overlay's own.
bool WidgetEditOverlay::toolsPointer(OverlaySurface& surface, const PointerEvent& event) {
  const auto x = static_cast<float>(event.sx);
  const auto y = static_cast<float>(event.sy);
  const ViewItem* item = desktop_edit::hitTest(surface.view, x, y);
  const bool gallery = item != nullptr && isGallery(item->part);
  const bool over = surface.toolPressed || (!m_press && !gallery && surface.chrome->covers(x, y));
  if (!over || event.type == PointerEvent::Type::Leave) {
    return false;
  }
  switch (event.type) {
  case PointerEvent::Type::Enter:
  case PointerEvent::Type::Motion:
    m_pointer = {surface.key, x, y};
    if (!std::exchange(surface.controlHovered, true)) {
      m_services.wayland.setCursorShape(event.serial, std::to_underlying(CursorShape::Default));
    }
    if (m_hover) {
      m_hover.reset();
      invalidate(surface);
    }
    if (event.type == PointerEvent::Type::Enter) {
      surface.dispatcher.pointerEnter(x, y, event.serial);
    } else {
      surface.dispatcher.pointerMotion(x, y, event.serial);
    }
    break;
  case PointerEvent::Type::Button:
    if (event.pressed) {
      m_activeScreen = surface.key;
      m_keyboardFocus = false;
      m_focus.reset();
      setSearchFocus(nullptr);
    }
    if (event.button == BTN_LEFT) {
      surface.toolPressed = event.pressed;
    }
    surface.dispatcher.pointerButton(x, y, event.button, event.pressed, event.serial, event.time, event.touch);
    break;
  case PointerEvent::Type::Axis:
    if (item != nullptr && item->part == Part::Gallery) {
      return false;
    }
    surface.dispatcher.pointerAxis(
        x, y, event.axis, event.axisSource, event.axisValue, event.axisDiscrete, event.axisValue120, event.axisLines
    );
    break;
  case PointerEvent::Type::Leave:
    break;
  }
  if (m_session != nullptr && surface.root != nullptr) {
    if (surface.root->layoutDirty()) {
      surface.surface->requestLayout();
    } else if (surface.root->paintDirty()) {
      surface.surface->requestRedraw();
    }
  }
  return true;
}

void WidgetEditOverlay::press(OverlaySurface& surface, const PointerEvent& event) {
  const auto x = static_cast<float>(event.sx);
  const auto y = static_cast<float>(event.sy);
  // A second finger or button takes over.
  endPress(false);
  const ViewItem* item = desktop_edit::hitTest(surface.view, x, y);
  m_activeScreen = surface.key;
  m_keyboardFocus = false;
  m_press = Press{surface.key, item != nullptr ? std::optional(*item) : std::nullopt, x, y, false};
  if (item != nullptr && item->part == Part::Search) {
    setSearchFocus(&surface);
    surface.dispatcher.pointerButton(x, y, event.button, true, event.serial, event.time, event.touch);
    return;
  }
  if (item != nullptr && item->part == Part::Panel) {
    if (typingSurface() != nullptr) {
      setSearchFocus(nullptr);
    }
    surface.dispatcher.pointerButton(x, y, event.button, true, event.serial, event.time, event.touch);
    return;
  }
  setSearchFocus(nullptr);
}

void WidgetEditOverlay::motion(OverlaySurface& surface, const PointerEvent& event) {
  const auto x = static_cast<float>(event.sx);
  const auto y = static_cast<float>(event.sy);
  m_pointer = {surface.key, x, y};
  const float scale = uiScale();
  if (m_press && m_press->screen == surface.key) {
    const bool draggable = m_press->item
        && (m_press->item->part == Part::Widget
            || m_press->item->part == Part::Handle
            || m_press->item->part == Part::Tile);
    if (!m_press->dragging && draggable && std::hypot(x - m_press->x, y - m_press->y) > kDragSlop * scale) {
      if (const auto screen = std::ranges::find(m_screens, surface.key, &Screen::key); screen != m_screens.end()) {
        beginDrag(*screen);
      }
    }
    if (m_press && m_press->dragging) {
      m_dragPending = true;
      const bool sizing = m_press->item && m_press->item->part == Part::Handle;
      m_services.wayland.setCursorShape(
          event.serial, std::to_underlying(sizing ? CursorShape::NwseResize : CursorShape::Grabbing)
      );
      surface.surface->requestLayout();
      return;
    }
  }
  if (surface.dispatcher.pointerCaptured() && m_press && m_press->item && m_press->item->part == Part::Panel) {
    // A held slider follows the pointer off the panel too.
    surface.dispatcher.pointerMotion(x, y, event.serial);
    return;
  }
  const ViewItem* item = desktop_edit::hitTest(surface.view, x, y);
  const auto same = [](const std::optional<ViewItem>& a, const ViewItem* b) {
    return a.has_value() == (b != nullptr)
        && (b == nullptr || (a->part == b->part && a->index == b->index && a->id == b->id));
  };
  if (!same(m_hover, item)) {
    m_hover = item != nullptr ? std::optional(*item) : std::nullopt;
    invalidate(surface);
  }
  const bool overStyle = item != nullptr && item->part == Part::Panel;
  // One motion past a control's edge, so that it hears that the pointer left it.
  const bool overControl = overStyle || (item != nullptr && item->part == Part::Search);
  if (std::exchange(surface.controlHovered, overControl) || overControl) {
    surface.dispatcher.pointerMotion(x, y, event.serial);
    if (overControl) {
      return;
    }
  }
  CursorShape shape = CursorShape::Default;
  if (item != nullptr && (item->part == Part::Widget || item->part == Part::Tile)) {
    shape = CursorShape::Grab;
  } else if (item != nullptr && item->part == Part::Handle) {
    shape = CursorShape::NwseResize;
  } else if (item != nullptr && item->part != Part::Gallery && item->part != Part::Popover) {
    shape = CursorShape::Pointer;
  }
  m_services.wayland.setCursorShape(event.serial, std::to_underlying(shape));
}

void WidgetEditOverlay::release(OverlaySurface& surface, const PointerEvent& event) {
  const auto x = static_cast<float>(event.sx);
  const auto y = static_cast<float>(event.sy);
  if (m_press && m_press->dragging) {
    m_pointer = {surface.key, x, y};
  }
  const std::optional<Press> press = endPress(true);
  if (!press || press->dragging) {
    return;
  }
  if (press->item && (press->item->part == Part::Search || press->item->part == Part::Panel)) {
    surface.dispatcher.pointerButton(x, y, event.button, false, event.serial, event.time, event.touch);
    return;
  }
  const ViewItem* item = desktop_edit::hitTest(surface.view, x, y);
  if (!press->item && item == nullptr) {
    // The first click beside a widget lets go of it, the next one folds the tray.
    const bool fold = !selectedId().has_value() && m_tools->tab().has_value();
    closePopover();
    m_focus.reset();
    dispatch(desktop_edit::Select{});
    if (fold) {
      m_tools->showTab(std::nullopt);
    }
  } else if (press->item && item != nullptr && item->part == press->item->part && item->index == press->item->index
             && item->id == press->item->id) {
    // A click may rebuild the view the item lies in.
    const ViewItem clicked = *item;
    click(clicked, surface.key);
  }
}

void WidgetEditOverlay::beginDrag(const Screen& screen) {
  const ViewItem item = *m_press->item;
  closePopover();
  if (item.part == Part::Widget) {
    dispatch(desktop_edit::BeginDragExisting{item.id, screen.key, m_press->x, m_press->y});
  } else if (item.part == Part::Handle) {
    dispatch(desktop_edit::BeginDragSize{item.id, m_press->x, m_press->y});
  } else if (static_cast<std::size_t>(item.index) < m_offers.size()) {
    const desktop_edit::Offer& offer = m_offers[static_cast<std::size_t>(item.index)];
    m_ghostKey = offer.key();
    GridWidgetState widget;
    widget.type = offer.type;
    widget.settings = offer.newSettings();
    dispatch(
        desktop_edit::BeginDragNew{
            std::move(widget), desktop_widgets::extentOf(offer.size), screen.key, m_press->x, m_press->y
        }
    );
  }
  if (m_press) {
    m_press->dragging = std::holds_alternative<desktop_edit::Dragging>(m_state.mode);
    if (!m_press->dragging) {
      // Refused, with its notice said once.
      m_press.reset();
    }
  }
}

void WidgetEditOverlay::moveDrag() {
  m_dragPending = false;
  const auto from = std::ranges::find(m_screens, m_pointer.screen, &Screen::key);
  if (from == m_screens.end()) {
    return;
  }
  const float x = from->originX + m_pointer.x;
  const float y = from->originY + m_pointer.y;
  const Screen* over = screenAt(x, y);
  const Screen& screen = over != nullptr ? *over : *from;
  m_activeScreen = screen.key;
  const bool loose = (m_services.wayland.keyboardModifiers() & KeyMod::Alt) != 0;
  dispatch(desktop_edit::DragMove{screen.key, x - screen.originX, y - screen.originY, loose});
}

void WidgetEditOverlay::click(const ViewItem& item, const std::string& screen) {
  if (!isOpen()) {
    return;
  }
  m_activeScreen = screen;
  m_focus = FocusStop{item.part, item.id, item.index};
  switch (item.part) {
  case Part::Widget:
    openWidget(item.id);
    break;
  case Part::Close:
    m_focus.reset();
    closeStyle();
    dispatch(desktop_edit::Remove{item.id});
    break;
  case Part::Handle:
    openWidget(item.id);
    break;
  case Part::Size:
    if (const auto selected = selectedId()) {
      const std::vector<WidgetSize> sizes = sizesOf(*selected);
      if (static_cast<std::size_t>(item.index) < sizes.size()) {
        resizeSelected(sizes[static_cast<std::size_t>(item.index)]);
      }
    }
    break;
  case Part::Style:
    openStyle(item.id);
    break;
  case Part::Tidy:
    closePopover();
    tidyUp(screen);
    break;
  case Part::Chip:
    if (static_cast<std::size_t>(item.index) < m_filters.size()) {
      m_filter = m_filters[static_cast<std::size_t>(item.index)];
      m_scroll = 0.0F;
      updateOffers();
      refresh();
    }
    break;
  case Part::Tile:
  case Part::Search:
  case Part::Gallery:
  case Part::Popover:
  case Part::Panel:
    refresh();
    break;
  }
}

void WidgetEditOverlay::openWidget(const std::string& id) {
  if (const auto* choosing = std::get_if<desktop_edit::Choosing>(&m_state.mode);
      choosing != nullptr && choosing->id == id) {
    return;
  }
  if (const auto* styling = std::get_if<desktop_edit::Styling>(&m_state.mode);
      styling != nullptr && styling->id == id) {
    return;
  }
  closeStyle();
  dispatch(desktop_edit::Select{id});
  if (const GridWidgetState* widget = savedWidget(id); widget != nullptr && DesktopTools::tabOf(*widget)) {
    if (const auto tab = DesktopTools::tabOf(*widget); m_tools->tab() != tab) {
      m_tools->showTab(tab);
    }
    return;
  }
  if (editor::opensCard(m_tools->tab())) {
    m_tools->showTab(std::nullopt);
  }
  if (sizesOf(id).size() >= 2) {
    dispatch(desktop_edit::OpenPopover{id});
  } else {
    openStyle(id);
  }
}

void WidgetEditOverlay::openStyle(const std::string& id) {
  m_styleSpecs.reset();
  if (!styleSpecsOf(id).empty()) {
    dispatch(desktop_edit::OpenStyle{id});
    announce(i18n::tr("desktop-widgets.style.open"));
  }
}

void WidgetEditOverlay::closeStyle() {
  if (!std::holds_alternative<desktop_edit::Styling>(m_state.mode)) {
    return;
  }
  // A text still being typed is taken as its field loses the focus.
  if (OverlaySurface* surface = styleSurface()) {
    surface->dispatcher.setFocus(nullptr);
  }
  dispatch(desktop_edit::Escape{});
}

void WidgetEditOverlay::walkHistory(bool on) {
  // The style panel stays open and shows what came back.
  if (std::holds_alternative<desktop_edit::Choosing>(m_state.mode)) {
    closePopover();
  }
  if (on) {
    dispatch(desktop_edit::Redo{});
  } else {
    dispatch(desktop_edit::Undo{});
  }
}

void WidgetEditOverlay::closePopover() {
  if (const auto* choosing = std::get_if<desktop_edit::Choosing>(&m_state.mode)) {
    dispatch(desktop_edit::Select{std::string(choosing->id)});
  }
  closeStyle();
}

void WidgetEditOverlay::resizeSelected(WidgetSize size) {
  const auto selected = selectedId();
  if (!selected || !std::ranges::contains(sizesOf(*selected), size)) {
    return;
  }
  dispatch(desktop_edit::Resize{*selected, desktop_widgets::extentOf(size)});
}

void WidgetEditOverlay::addOffer(int index, const std::string& screen) {
  if (static_cast<std::size_t>(index) < m_offers.size()) {
    // What it shows may change the offers.
    const desktop_edit::Offer offer = m_offers[static_cast<std::size_t>(index)];
    (void)addOffer(offer, screen);
  }
}

void WidgetEditOverlay::typeWords() {
  if (OverlaySurface* surface = surfaceFor(m_activeScreen); surface != nullptr && surface->chrome != nullptr) {
    surface->chrome->typeWords();
    surface->surface->requestLayout();
  }
}

bool WidgetEditOverlay::addWidget(std::string_view type) {
  const std::vector<desktop_edit::Offer> all = desktop_edit::galleryOffers(
      desktop_edit::GalleryFilter::ForYou, {},
      [this](const desktop_edit::CatalogueEntry& entry) { return std::ranges::contains(m_available, entry.type); }, {}
  );
  const auto offer = std::ranges::find(all, type, &desktop_edit::Offer::type);
  return offer != all.end() && addOffer(*offer, m_activeScreen);
}

bool WidgetEditOverlay::addOffer(const desktop_edit::Offer& offer, const std::string& screen) {
  const auto found = std::ranges::find(m_screens, screen, &Screen::key);
  // One drag at a time: this one would end the pointer's.
  if (!isOpen() || found == m_screens.end() || std::holds_alternative<desktop_edit::Dragging>(m_state.mode)) {
    return false;
  }
  GridWidgetState widget;
  widget.type = offer.type;
  widget.settings = offer.newSettings();
  closePopover();
  // The middle of the room above what is shown at the bottom, beside the card.
  float roomHeight = found->usable.height;
  float left = found->usable.x;
  float right = found->usable.x + found->usable.width;
  if (const OverlaySurface* surface = surfaceFor(screen); surface != nullptr && surface->root != nullptr) {
    roomHeight = std::min(roomHeight, std::max(0.0F, surface->chrome->trayTarget().y - found->usable.y));
    if (const AuthRect card = surface->chrome->card(); editor::opensCard(m_tools->tab()) && !card.empty()) {
      const bool onLeft = card.x - left < right - card.right();
      (onLeft ? left : right) = onLeft ? card.right() : card.x;
    }
  }
  float x = (left + right) * 0.5F;
  // Words are read best in the sky of a picture.
  float y = found->usable.y + roomHeight * (offer.type == desktop_clock::kWordsType ? 0.28F : 0.5F);
  // One added after another does not lie right on it.
  const float step = Tokens::spaceP24 * uiScale();
  const auto covered = [&] {
    return std::ranges::any_of(m_services.layout.shown(), [&](const auto& placed) {
      const WidgetBox& box = placed.box;
      return placed.screen == screen
          && std::abs(box.x + box.width * 0.5F - x) < step * 0.5F
          && std::abs(box.y + box.height * 0.5F - y) < step * 0.5F;
    });
  };
  while (covered() && x + step < right) {
    x += step;
    y += step;
  }
  m_ghostKey = offer.key();
  dispatch(desktop_edit::BeginDragNew{std::move(widget), desktop_widgets::extentOf(offer.size), screen, x, y});
  if (!std::holds_alternative<desktop_edit::Dragging>(m_state.mode)) {
    return false;
  }
  dispatch(desktop_edit::DragEnd{});
  return true;
}

void WidgetEditOverlay::tidyUp(const std::string& screen) {
  const WaylandOutput* output = desktop_widgets::findOutputByKey(m_services.wayland, screen);
  const auto found = std::ranges::find(m_screens, screen, &Screen::key);
  if (output == nullptr || found == m_screens.end()) {
    return;
  }
  ShownWallpaper shown = m_services.wallpaper != nullptr
      ? m_services.wallpaper->shownOn(output->connectorName)
      : ShownWallpaper{};
  const LatestRequest::Ticket request = m_tidyRequest.begin();
  if (shown.picture.empty()) {
    dispatch(desktop_edit::TidyUp{screen, std::move(shown.luma), std::nullopt});
    return;
  }
  const DepthView view{
      .screenWidth = found->width, .screenHeight = found->height, .fillMode = shown.fillMode, .span = shown.span
  };
  BlockingPool::instance().run<std::optional<desktop_edit::SubjectMask>>(
      shown.picture, m_session,
      [picture = shown.picture, view, cache = WallpaperDepth::defaultCacheDir()] {
        return readSubject(picture, view, cache);
      },
      [this, request, screen, luma = std::move(shown.luma)](std::optional<desktop_edit::SubjectMask> subject) {
        if (m_tidyRequest.current(request)) {
          dispatch(desktop_edit::TidyUp{screen, luma, std::move(subject)});
        }
      }
  );
}

WidgetEditOverlay::OverlaySurface* WidgetEditOverlay::typingSurface() const {
  const auto it = std::ranges::find_if(m_surfaces, [](const auto& surface) {
    return surface->search != nullptr && surface->dispatcher.focusedArea() == surface->search->inputArea();
  });
  return it == m_surfaces.end() ? nullptr : it->get();
}

void WidgetEditOverlay::setSearchFocus(OverlaySurface* surface) {
  for (auto& each : m_surfaces) {
    if (each->search != nullptr) {
      each->dispatcher.setFocus(each.get() == surface ? each->search->inputArea() : nullptr);
      each->surface->requestRedraw();
    }
  }
}

void WidgetEditOverlay::moveFocus(bool backwards) {
  OverlaySurface* surface = surfaceFor(m_activeScreen);
  if (surface == nullptr && !m_surfaces.empty()) {
    surface = m_surfaces.front().get();
  }
  if (surface == nullptr) {
    return;
  }
  const auto orderOf = [this](const OverlaySurface& on) {
    return desktop_edit::focusOrder(on.view, widgetOrder(on.key));
  };
  // The tools of a screen come after its widgets and its gallery, and after them the next screen.
  const auto walkTools = [this, backwards](OverlaySurface& on) {
    m_activeScreen = on.key;
    m_focus.reset();
    if (!on.chrome->moveFocus(backwards)) {
      return false;
    }
    m_keyboardFocus = true;
    refresh();
    return true;
  };
  const auto beside = [&] {
    const auto at = std::ranges::find(m_surfaces, surface, &std::unique_ptr<OverlaySurface>::get);
    const auto index = static_cast<std::size_t>(at - m_surfaces.begin());
    return m_surfaces[(index + (backwards ? m_surfaces.size() - 1 : 1)) % m_surfaces.size()].get();
  };
  std::vector<FocusStop> order = orderOf(*surface);
  std::optional<FocusStop> from;
  if (surface->toolFocused()) {
    if (walkTools(*surface)) {
      return;
    }
    if (!backwards || order.empty()) {
      surface = beside();
      order = orderOf(*surface);
      if (order.empty() || backwards) {
        (void)walkTools(*surface);
        return;
      }
    }
  } else {
    if (!m_focus && selectedId()) {
      m_focus = FocusStop{Part::Widget, *selectedId(), 0};
    }
    from = m_focus;
    const bool atEnd = order.empty() || (from ? *from == (backwards ? order.front() : order.back()) : backwards);
    if (atEnd) {
      setSearchFocus(nullptr);
      closePopover();
      dispatch(desktop_edit::Select{});
      if (backwards && from) {
        surface = beside();
      }
      if (walkTools(*surface)) {
        return;
      }
      order = orderOf(*surface);
      from.reset();
    }
  }
  if (order.empty()) {
    return;
  }
  m_activeScreen = surface->key;
  const FocusStop next = desktop_edit::nextStop(order, from, backwards);
  m_focus = next;
  m_keyboardFocus = true;
  setSearchFocus(next.part == Part::Search ? surface : nullptr);
  if (next.part == Part::Widget) {
    closePopover();
    dispatch(desktop_edit::Select{next.id});
    announce(placeText(next.id));
  } else if (next.part != Part::Size && next.part != Part::Style) {
    closePopover();
    dispatch(desktop_edit::Select{});
    const EditMetrics metrics = EditMetrics::at(uiScale());
    if (next.part == Part::Tile) {
      m_scroll = desktop_edit::scrollToShow(
          m_scroll, surface->view.strip.width, tileWidths(), metrics.previewGap, next.index
      );
    } else if (next.part == Part::Chip) {
      m_chipScroll = desktop_edit::scrollToShow(
          m_chipScroll, surface->view.chips.width, surface->chipWidths, metrics.chipGap, next.index
      );
    }
  }
  const auto index = static_cast<std::size_t>(next.index);
  if (next.part == Part::Tidy) {
    announce(i18n::tr("desktop-widgets.edit.tidy-up"));
  } else if (next.part == Part::Style) {
    announce(i18n::tr("desktop-widgets.style.open"));
  } else if (next.part == Part::Chip && index < m_filters.size()) {
    announce(i18n::tr(desktop_edit::filterNameKey(m_filters[index])));
  } else if (next.part == Part::Tile && index < m_offers.size()) {
    announce(i18n::tr("desktop-widgets.edit.add", "name", m_offers[index].name));
  }
  refresh();
}

void WidgetEditOverlay::activate(const FocusStop& stop, const std::string& screen) {
  if (stop.part == Part::Tile) {
    addOffer(stop.index, screen);
    return;
  }
  click({.part = stop.part, .id = stop.id, .index = stop.index}, screen);
  // Into the popover, on the size the widget has.
  if (stop.part == Part::Widget && std::holds_alternative<desktop_edit::Choosing>(m_state.mode)) {
    const std::vector<WidgetSize> sizes = sizesOf(stop.id);
    if (!sizes.empty()) {
      // The first one where it was given a size of its own.
      const auto now = desktop_edit::sizeNow(m_services.layout, stop.id);
      const auto current = now ? std::ranges::find(sizes, *now) : sizes.end();
      m_focus = FocusStop{
          Part::Size, stop.id, current != sizes.end() ? static_cast<int>(current - sizes.begin()) : 0
      };
      refresh();
    }
  }
}

void WidgetEditOverlay::onKeyboardEvent(const KeyboardEvent& event) {
  if (!isOpen()) {
    return;
  }
  for (const auto& each : m_surfaces) {
    if (each->selects != nullptr && each->selects->isSelectDropdownOpen()) {
      each->selects->onKeyboardEvent(event);
      return;
    }
  }
  OverlaySurface* surface = typingSurface();
  const bool typing = surface != nullptr;
  const bool tab = event.sym == XKB_KEY_Tab || event.sym == XKB_KEY_ISO_Left_Tab;
  const bool enter = event.sym == XKB_KEY_Return || event.sym == XKB_KEY_KP_Enter;
  if (typing && !tab && event.sym != XKB_KEY_Escape && !enter) {
    surface->dispatcher.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
    surface->surface->requestRedraw();
    return;
  }
  if (OverlaySurface* styled = styleSurface(); !typing && styled != nullptr && styleKey(*styled, event)) {
    return;
  }
  if (OverlaySurface* tools = surfaceFor(m_activeScreen); !typing && !tab && tools != nullptr && tools->toolFocused()) {
    const bool history = (event.modifiers & KeyMod::Ctrl) != 0;
    if (event.sym == XKB_KEY_Escape) {
      if (event.pressed) {
        tools->dispatcher.setFocus(nullptr);
        m_keyboardFocus = false;
        refresh();
      }
      return;
    }
    // The words' own field has a history and a clipboard.
    if (!history || tools->chrome->typing()) {
      tools->dispatcher.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
      if (m_session != nullptr) {
        tools->surface->requestLayout();
      }
      return;
    }
  }
  if (!event.pressed || event.preedit) {
    return;
  }
  if (tab) {
    moveFocus(event.sym == XKB_KEY_ISO_Left_Tab || (event.modifiers & KeyMod::Shift) != 0);
    return;
  }
  if (event.sym == XKB_KEY_Escape) {
    if (typing) {
      setSearchFocus(nullptr);
      m_focus.reset();
      refresh();
      return;
    }
    // With a drag, ending the press is all Escape does.
    if (const std::optional<Press> press = endPress(false); press && press->dragging) {
      return;
    }
    m_focus.reset();
    dispatch(desktop_edit::Escape{});
    return;
  }
  if (typing) {
    if (!m_offers.empty()) {
      addOffer(0, surface->key);
    }
    return;
  }

  const std::optional<std::string> selected = selectedId();
  const bool onControl = m_keyboardFocus && m_focus && m_focus->part != Part::Widget && m_focus->part != Part::Size;
  if (enter || event.sym == XKB_KEY_space) {
    if (m_keyboardFocus && m_focus) {
      activate(FocusStop(*m_focus), m_activeScreen);
    } else if (selected) {
      m_keyboardFocus = true;
      activate({Part::Widget, *selected, 0}, m_activeScreen);
    }
    return;
  }

  std::optional<desktop_edit::Direction> direction;
  switch (event.sym) {
  case XKB_KEY_Left:
    direction = desktop_edit::Direction::Left;
    break;
  case XKB_KEY_Right:
    direction = desktop_edit::Direction::Right;
    break;
  case XKB_KEY_Up:
    direction = desktop_edit::Direction::Up;
    break;
  case XKB_KEY_Down:
    direction = desktop_edit::Direction::Down;
    break;
  default:
    break;
  }
  if (direction) {
    if (onControl) {
      // Along a row, "back" is to the right in a right-to-left language.
      const auto back = Style::rtl() ? desktop_edit::Direction::Right : desktop_edit::Direction::Left;
      moveFocus(*direction == back || *direction == desktop_edit::Direction::Up);
    } else if (selected) {
      closePopover();
      m_focus = FocusStop{Part::Widget, *selected, 0};
      dispatch(desktop_edit::ArrowMove{.direction = *direction, .far = (event.modifiers & KeyMod::Shift) != 0});
    }
    return;
  }
  if ((event.modifiers & KeyMod::Ctrl) != 0) {
    if (event.sym == XKB_KEY_z || event.sym == XKB_KEY_Z) {
      walkHistory((event.modifiers & KeyMod::Shift) != 0);
    } else if (event.sym == XKB_KEY_y || event.sym == XKB_KEY_Y) {
      walkHistory(true);
    }
    return;
  }
  if (event.sym == XKB_KEY_s || event.sym == XKB_KEY_S) {
    resizeSelected(WidgetSize::Small);
  } else if (event.sym == XKB_KEY_m || event.sym == XKB_KEY_M) {
    resizeSelected(WidgetSize::Medium);
  } else if (event.sym == XKB_KEY_l || event.sym == XKB_KEY_L) {
    resizeSelected(WidgetSize::Large);
  } else if ((event.sym == XKB_KEY_Delete || event.sym == XKB_KEY_BackSpace) && selected) {
    m_focus.reset();
    closeStyle();
    dispatch(desktop_edit::Remove{*selected});
  }
}

bool WidgetEditOverlay::styleKey(OverlaySurface& surface, const KeyboardEvent& event) {
  const bool tab = event.sym == XKB_KEY_Tab || event.sym == XKB_KEY_ISO_Left_Tab;
  const InputArea* focused = surface.style->focused() ? surface.dispatcher.focusedArea() : nullptr;
  if (tab || event.sym == XKB_KEY_Escape) {
    if (!event.pressed || event.preedit) {
      return true;
    }
    if (tab) {
      m_keyboardFocus = true;
      surface.style->cycleFocus(event.sym == XKB_KEY_ISO_Left_Tab || (event.modifiers & KeyMod::Shift) != 0);
      surface.surface->requestLayout();
    } else {
      // Back on the widget it belongs to.
      m_focus = FocusStop{Part::Widget, surface.style->id(), 0};
      closeStyle();
    }
    return true;
  }
  const bool typing = focused != nullptr && focused->textInputClient() != nullptr;
  if (focused == nullptr
      || (!typing && (event.modifiers & KeyMod::Ctrl) != 0 && (event.sym == XKB_KEY_z || event.sym == XKB_KEY_Z))) {
    return false;
  }
  surface.dispatcher.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
  if (m_session != nullptr) {
    surface.surface->requestLayout();
  }
  return true;
}
