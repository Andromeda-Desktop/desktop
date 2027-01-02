#include "app/app_window.h"
#include "app/floating_sidebar.h"
#include "app/pane_slide.h"
#include "app/window_header.h"

#include <array>

#include "i18n/i18n.h"
#include "render/render_context.h"
#include "render/text/glyph_registry.h"
#include "render/render_target.h"
#include "render/core/image_file_loader.h"
#include "render/scene/shader_scene_node.h"
#include "ui/controls/image.h"
#include "ui/contrast.h"
#include "platform/subsurface.h"

#include "app/app_loop.h"
#include "app/command_palette.h"
#include "app/command_table.h"
#include "app/state_store.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/render_context.h"
#include "ui/builders.h"
#include "ui/controls/glyph.h"
#include "ui/controls/spinner.h"
#include "ui/controls/window_buttons.h"
#include "ui/controls/alert.h"
#include "ui/controls/box.h"
#include "core/input/key_chord.h"
#include "ui/controls/button.h"
#include "app/app_popover.h"
#include "ui/controls/context_menu_popup.h"
#include "core/text_clipboard.h"
#include "ui/controls/input.h"
#include "ui/controls/select_dropdown_popup.h"
#include "ui/tooltip/tooltip_manager.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"
#include "core/input/cursor_shape.h"
#include "tokens/dialog.h"
#include "tokens/terminal.h"
#include "tokens/window.h"

#include <algorithm>
#include <chrono>
#include <numbers>
#include <cmath>
#include <cstdlib>
#include <format>
#include <filesystem>
#include <fstream>
#include "core/input/input_codes.h"
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>

namespace {
  constexpr float kContextMenuMinWidth = 240.0F; // logical px: labels and their shortcut column fit
  constexpr Logger kLog("app-window");

  // Rulebook §9.12 app header.
  // The narrowest and the widest a drag makes the sidebar: names stay readable, and at the compact width the content
  // keeps more than half the window.
  constexpr float kSidebarMin = 180.0F;
  constexpr float kSidebarMax = 360.0F;
  constexpr float kSidebarGrip = 8.0F;
  constexpr std::uint32_t kGripDoubleClickMs = 400;
  constexpr float kRailWidth = 56.0F;
  constexpr float kNavInset = 8.0F;
  constexpr float kHeaderGap = 8.0F;
  constexpr float kTitleExtra = 4.0F; // mockup .title margin-left
  constexpr float kWindowButtonInset = 12.0F;
  constexpr float kMoreDot = 2.0F;         // mockup #more: three small points 7 apart
  constexpr float kMoreDotGap = 5.0F;
  // Rulebook §9.12: an 8 px band outside the window, 16 x 16 corners. The compositor starts an edge resize only with
  // Mod held (cursor.cpp), so the band is a transparent surface margin outside the xdg window geometry.
  constexpr float kResizeBand = 8.0F;
  constexpr float kResizeCorner = 16.0F;

  // The sidebar fills the panel height, so a list in it that grows into the rest scrolls instead of running past it.
  void addSidebarContent(Flex& list, std::unique_ptr<Node> content) {
    if (content == nullptr) {
      return;
    }
    content->setFlexGrow(1.0F);
    list.addChild(std::move(content));
  }

  CursorShape cursorForEdges(std::uint32_t edges) {
    switch (edges) {
    case ResizeEdge::Top:
      return CursorShape::NResize;
    case ResizeEdge::Bottom:
      return CursorShape::SResize;
    case ResizeEdge::Left:
      return CursorShape::WResize;
    case ResizeEdge::Right:
      return CursorShape::EResize;
    case ResizeEdge::Top | ResizeEdge::Left:
      return CursorShape::NwResize;
    case ResizeEdge::Top | ResizeEdge::Right:
      return CursorShape::NeResize;
    case ResizeEdge::Bottom | ResizeEdge::Left:
      return CursorShape::SwResize;
    default:
      return CursorShape::SeResize;
    }
  }

  // The header row (rulebook 9.12): the title keeps its natural width while the accessory (search) shrinks to its
  // minWidth; only past that does the title ellipsize.
  class HeaderRow final : public Flex {
  public:
    Label* title = nullptr;
    Node* const* slot = nullptr; // the app's node in the title row; then there is no title
    Flex* titleRow = nullptr;
    InputArea* titleArea = nullptr; // over the whole title row when the app takes title clicks
    Node* accessory = nullptr;
    float accessoryMin = 0.0F; // the accessory's own minimum; fit() lowers it so the row never overflows
    float titleMin = 0.0F;     // the title keeps this much (or its natural width) before the accessory folds more
    const Toplevel* surface = nullptr;
    std::function<AppWindow::HeaderAccessoryWidths(Renderer&)> accessoryWidths;
    // The Restart to Update button and its icon-only fold; fit() shows the fold once the title and the accessory
    // floor no longer fit beside the labelled one.
    Node* update = nullptr;
    Node* updateFolded = nullptr;
    Flex* lead = nullptr;   // holds the app's controls before the title; out of the row while there are none
    Node* yields = nullptr; // leaves the row when the title needs the room

    Node* spacer = nullptr; // holds the accessory's place while it is on the line under the header

    // Lays the row out at this width at the next frame: its pane has another width on screen than in the layout.
    void showWidth(float width) {
      m_shownWidth = width;
      markLocalLayoutDirty();
    }

    // What a row `w` wide leaves the accessory beside every part but `aside`.
    [[nodiscard]] float accessoryRoom(Renderer& renderer, float w, std::span<const Node* const> aside) const {
      float room = w - paddingLeft() - paddingRight();
      for (const auto& child : children()) {
        if (!child->visible() || !child->participatesInLayout() || child.get() == accessory || child.get() == spacer ||
            std::ranges::contains(aside, child.get())) {
          continue;
        }
        room -= gap() + child->measure(renderer, {}).width;
      }
      return room;
    }

    // Moves the accessory to `line`, a spacer in its place, or back.
    void moveAccessory(Flex& line, bool under) {
      if (under) {
        const auto at = std::ranges::find(children(), accessory, &std::unique_ptr<Node>::get);
        const auto index = static_cast<std::size_t>(at - children().begin());
        auto moved = removeChild(accessory);
        if (auto* flex = dynamic_cast<Flex*>(moved.get())) {
          flex->setMinWidth(accessoryMin);
        }
        line.addChild(std::move(moved));
        spacer = insertChildAt(index, ui::row({.flexGrow = 1.0F}));
        return;
      }
      const auto at = std::ranges::find(children(), spacer, &std::unique_ptr<Node>::get);
      const auto index = static_cast<std::size_t>(at - children().begin());
      (void)removeChild(std::exchange(spacer, nullptr));
      insertChildAt(index, line.removeChild(accessory));
    }

  protected:
    void doLayout(Renderer& renderer) override {
      if (m_shownWidth) {
        arrange(renderer, LayoutRect{.x = x(), .y = y(), .width = *m_shownWidth, .height = height()});
        return;
      }
      fit(renderer, width());
      Flex::doLayout(renderer);
    }
    void doArrange(Renderer& renderer, const LayoutRect& rect) override {
      m_shownWidth.reset();
      fit(renderer, rect.width);
      Flex::doArrange(renderer, rect);
      if (titleArea != nullptr) {
        titleArea->setSize(titleRow->width(), titleRow->height());
      }
      logParts();
    }

  private:
    std::optional<float> m_shownWidth;

    // E2E (DESK_FILES_GEOMETRY=1, tests/e2e/files_layout.sh): each visible header part's scene x and width on one line,
    // the accessory split into its own parts, so a script can check that no two overlap.
    void logParts() const {
      static const bool enabled = std::getenv("DESK_FILES_GEOMETRY") != nullptr;
      if (!enabled) {
        return;
      }
      std::string out;
      const auto add = [&out](const std::string& name, const Node* node) {
        float x = 0.0F;
        float y = 0.0F;
        Node::mapToScene(node, 0.0F, 0.0F, x, y);
        out += std::format(" {}:{}:{}", name, static_cast<int>(x), static_cast<int>(node->width()));
      };
      int part = 0;
      for (const auto& child : children()) {
        if (!child->visible() || !child->participatesInLayout()) {
          continue;
        }
        if (child.get() == accessory) {
          int k = 0;
          for (const auto& inner : accessory->children()) {
            if (inner->visible() && inner->participatesInLayout()) {
              add(std::format("accessory{}", k++), inner.get());
            }
          }
        } else {
          add(child.get() == titleRow ? std::string("title") : std::format("part{}", part), child.get());
        }
        ++part;
      }
      // Scene x starts at the resize band, a window's x in `andromeda windows` after it.
      kLog.debug("geometry surface-margin {}", surface->margin());
      kLog.debug("geometry header-row{}", out);
    }

    void fit(Renderer& renderer, float w) {
      if ((title == nullptr && slot == nullptr) || w <= 0.0F) {
        return;
      }
      float used = paddingLeft() + paddingRight();
      int shown = 0;
      auto* flex = spacer == nullptr ? dynamic_cast<Flex*>(accessory) : nullptr;
      for (const auto& child : children()) {
        if (!child->visible() || !child->participatesInLayout()) {
          continue;
        }
        if (child.get() == update || child.get() == updateFolded || child.get() == yields) {
          continue;
        }
        ++shown;
        if (child.get() == titleRow) {
          used += titleRow->paddingLeft();
        } else if (child.get() != accessory) {
          used += child->measure(renderer, {}).width;
        } else if (flex == nullptr) {
          used += child->measure(renderer, {}).width;
        }
      }
      const bool fitUpdate = update != nullptr && update->participatesInLayout();
      if (fitUpdate) {
        ++shown;
      }
      // Measured while it shows: a hidden node has no size.
      if (yields != nullptr) {
        yields->setVisible(true);
        yields->setParticipatesInLayout(true);
      }
      used += gap() * static_cast<float>(std::max(0, shown - 1));
      if (title != nullptr) {
        title->setMaxWidth(0.0F);
      }
      const bool slotShown = slot != nullptr && *slot != nullptr && titleRow->visible();
      const float natural = title != nullptr ? static_cast<Node*>(title)->measure(renderer, {}).width
                            : slotShown      ? (*slot)->measure(renderer, {}).width
                                             : 0.0F;
      const AppWindow::HeaderAccessoryWidths widths =
          flex != nullptr && accessoryWidths ? accessoryWidths(renderer) : AppWindow::HeaderAccessoryWidths{};
      if (fitUpdate) {
        const float wide = update->measure(renderer, {}).width;
        const bool fold = w - used - wide < std::min(natural, titleMin) + widths.floor;
        update->setVisible(!fold);
        updateFolded->setVisible(fold);
        used += fold ? updateFolded->measure(renderer, {}).width : wide;
      }
      if (yields != nullptr) {
        const float wide = yields->measure(renderer, {}).width + gap();
        // The title comes first, until it has half as much again as its minimum.
        const bool room = w - used - wide >= std::min(natural, 1.5F * titleMin) + widths.floor;
        yields->setVisible(room);
        yields->setParticipatesInLayout(room);
        used += room ? wide : 0.0F;
      }
      // Narrow windows: the accessory gives up room down to nothing before the title drops under its minimum, and
      // the window buttons never leave the row.
      float allowed = 0.0F;
      if (slot != nullptr) {
        if (flex != nullptr) {
          // One that can't fold keeps its width, whatever the slot would take.
          const bool rigid = widths.keep > 0.0F && widths.floor == widths.keep;
          allowed = slotShown ? window_header::slotAccessoryWidth(w - used, natural, titleMin, rigid ? widths.keep : accessoryMin,
                                                                  rigid ? widths.keep : std::max(widths.keep, accessoryMin), widths.floor)
                              : std::max(0.0F, w - used);
          flex->setMinWidth(allowed);
        }
        if (slotShown) {
          const float room = std::max(1.0F, w - used - allowed) + titleRow->paddingLeft();
          titleRow->setMinWidth(room);
          titleRow->setMaxWidth(room);
        }
        return;
      }
      if (flex != nullptr) {
        allowed = window_header::accessoryWidth(w - used, natural, titleMin, accessoryMin, widths.keep, widths.floor);
        flex->setMinWidth(allowed);
      }
      title->setMaxWidth(std::max(1.0F, w - used - allowed));
    }
  };

  // The title click and drag around the app's slot node: a press that no control of the slot takes climbs to here.
  class TitleSlotArea final : public InputArea {
  protected:
    void doLayout(Renderer& renderer) override {
      if (!children().empty()) {
        children().front()->arrange(renderer, LayoutRect{.x = 0.0F, .y = 0.0F, .width = width(), .height = height()});
      }
    }
    LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override {
      return children().empty() ? constraints.constrain({}) : children().front()->measure(renderer, constraints);
    }
  };

  // Holds the title panel: under the title slot and as wide as it, whatever moved the header (a resize, the sidebar).
  class TitlePanelLayer final : public Node {
  public:
    Node* const* slot = nullptr;
    Node* const* under = nullptr; // in its place while there is one
    float gap = 0.0F;
    float minWidth = 0.0F; // a narrow header's slot is too small for a list of paths

  protected:
    // The layer covers the window; only the panel takes the pointer.
    [[nodiscard]] bool containsLocalPoint(float, float, bool) const override { return false; }
    void doLayout(Renderer& renderer) override {
      const Node* over = under != nullptr && *under != nullptr ? *under : slot != nullptr ? *slot : nullptr;
      if (over == nullptr || children().empty()) {
        return;
      }
      float x = 0.0F;
      float y = 0.0F;
      float left = 0.0F;
      float top = 0.0F;
      Node::absolutePosition(over, x, y);
      Node::absolutePosition(this, left, top);
      Node* panel = children().front().get();
      const float room = std::max(0.0F, width() - (x - left) - gap);
      const float w = std::max(over->width(), std::min(minWidth, room));
      const float below = y - top + over->height() + gap;
      const LayoutSize size = panel->measure(renderer, LayoutConstraints::available(w, std::max(0.0F, height() - below)));
      panel->arrange(renderer, LayoutRect{.x = x - left, .y = below, .width = w, .height = size.height});
    }
  };

  // Holds the command palette over the content: its root is out of the layout, and its lens follows the laid-out rows.
  class PaletteLayer final : public Node {
  public:
    std::shared_ptr<CommandPalette> palette;
    const Node* over = nullptr; // the main pane; the palette covers it below `inset`
    float inset = 0.0F;
    LayoutRect shown;
    bool travel = false;

  protected:
    // The layer covers the window; a press beside the palette reaches the content, which takes the keys and closes it.
    [[nodiscard]] bool containsLocalPoint(float, float, bool) const override { return false; }
    void doLayout(Renderer& renderer) override {
      if (!children().empty()) {
        float x = 0.0F;
        float y = 0.0F;
        float left = 0.0F;
        float top = 0.0F;
        Node::absolutePosition(over, x, y);
        Node::absolutePosition(this, left, top);
        const LayoutRect area{.x = 0.0F, .y = 0.0F, .width = over->width(), .height = over->height() - inset};
        if (area.width != shown.width || area.height != shown.height) {
          palette->place(area.width, area.height, area, area); // the window took another size
          shown = area;
        }
        children().front()->setPosition(x - left, y - top + inset);
        children().front()->layout(renderer);
        palette->afterLayout(std::exchange(travel, false));
      }
    }
  };

  // Select dropdowns of the window's controls: scene coordinates include the shadow margin, xdg anchors do not.
  class WindowSelectPopup final : public SelectDropdownPopup {
  public:
    WindowSelectPopup(Display& display, RenderContext& context, std::function<int()> margin,
                      std::function<void(WindowSelectPopup&)> reparent, std::function<void()> closed)
        : SelectDropdownPopup(display, context), m_margin(std::move(margin)), m_reparent(std::move(reparent)),
          m_closed(std::move(closed)) {}
    void openSelectDropdown(const DropdownRequest& request, DropdownCallbacks callbacks) override {
      m_reparent(*this); // the window's current output: the dropdown renders at its scale
      DropdownRequest local = request;
      local.anchorX -= m_margin();
      local.anchorY -= m_margin();
      // The menu reports its dismissal after its surface is gone, on every close path.
      callbacks.onDismiss = [dismissed = std::move(callbacks.onDismiss), closed = m_closed] {
        if (dismissed) {
          dismissed();
        }
        closed();
      };
      SelectDropdownPopup::openSelectDropdown(local, std::move(callbacks));
    }

  private:
    std::function<int()> m_margin;
    std::function<void(WindowSelectPopup&)> m_reparent;
    std::function<void()> m_closed;
  };

// top over bottom, both straight alpha.
Color stacked(const Color& top, const Color& bottom) {
  const float a = top.a + bottom.a * (1.0F - top.a);
  if (a <= 0.0F) {
    return Color{0.0F, 0.0F, 0.0F, 0.0F};
  }
  const float under = bottom.a * (1.0F - top.a);
  return Color{(top.r * top.a + bottom.r * under) / a, (top.g * top.a + bottom.g * under) / a,
               (top.b * top.a + bottom.b * under) / a, a};
}

  // Menu order of the command groups: File, Edit, View, Go, the app's own groups as registered, then Window.
  // "Ctrl+Shift+P" as keycaps; the key itself can be a plus.
  std::vector<std::string> menuGroups(const std::vector<const AppCommand*>& commands) {
    std::vector<std::string> groups{"File", "Edit", "View", "Go"};
    for (const AppCommand* c : commands) {
      if (c->group != "Window" && std::ranges::find(groups, c->group) == groups.end()) {
        groups.push_back(c->group);
      }
    }
    groups.emplace_back("Window");
    return groups;
  }
} // namespace

std::vector<std::string> AppWindow::keycapTexts(const KeyChord& chord) {
  std::vector<std::string> keys;
  const std::string label = keyChordDisplayLabel(chord); // "Ctrl + Shift + P"
  for (std::size_t at = 0; at < label.size();) {
    const std::size_t end = std::min(label.find(" + ", at), label.size());
    keys.push_back(label.substr(at, end - at));
    at = end + 3;
  }
  return keys;
}

AppWindow::AppWindow(AppLoop& loop, CommandTable& commands, StateStore& state, Config config)
    : m_loop(loop), m_commands(commands), m_state(state), m_config(std::move(config)) {
  m_sidebarVisible = m_state.get<bool>(key("sidebar"), true);
  m_sidebarMix = m_sidebarVisible ? 1.0F : 0.0F;
  m_sidebarWide = m_config.sidebarWidth;
  if (m_config.sidebarResizable) {
    m_sidebarWide = std::clamp(m_state.get<float>(key("sidebar_width"), m_config.sidebarWidth), kSidebarMin, kSidebarMax);
  }
}

AppWindow::~AppWindow() { close(); }

std::string AppWindow::key(const char* field) const { return "/window/" + m_config.stateKey + "/" + field; }

std::string AppWindow::activationToken(const std::string& appId) {
  return m_surface != nullptr ? m_loop.display().requestActivationToken(*m_surface, appId) : std::string();
}

std::uint32_t AppWindow::keyboardModifiers() const noexcept { return m_loop.display().keyboardModifiers(); }

void AppWindow::exportHandle(std::function<void(const std::string& handle)> ready) {
  if (m_surface == nullptr) {
    ready({});
    return;
  }
  m_surface->exportHandle(std::move(ready));
}

bool AppWindow::ownsSurface(const Surface* surface) const noexcept {
  return surface != nullptr &&
         (surface == m_surface.get() || (m_menu != nullptr && m_menu->ownsSurface(surface)) ||
          (m_select != nullptr && m_select->isSelectDropdownOpen() && m_select->surface() == surface) ||
          (m_popover != nullptr && m_popover->isOpen() && m_popover->surface() == surface));
}

void AppWindow::syncMenuBar() {
  if (m_surface == nullptr) {
    return;
  }
  std::vector<const AppCommand*> commands;
  for (const AppCommand& c : m_commands.commands()) {
    if (c.run && !c.label.empty()) {
      commands.push_back(&c);
    }
  }
  // Command rows use ids 1..n (index + 1), group rows the ids after them. An app's own group (a dialog's Picker or
  // Conflict commands) shows only while one of its commands is enabled.
  std::vector<MenuBarItem> items;
  const std::vector<std::string> groups = menuGroups(commands);
  for (std::size_t g = 0; g < groups.size(); ++g) {
    const auto groupId = static_cast<std::uint32_t>(commands.size() + g + 1);
    const std::size_t groupStart = items.size();
    bool anyEnabled = false;
    for (std::size_t i = 0; i < commands.size(); ++i) {
      const AppCommand& c = *commands[i];
      if (c.group != groups[g]) {
        continue;
      }
      if (items.size() == groupStart) {
        items.push_back({.id = groupId, .label = m_commands.groupTitle(groups[g])});
      }
      const bool enabled = !c.enabled || c.enabled();
      anyEnabled = anyEnabled || enabled;
      items.push_back({.id = static_cast<std::uint32_t>(i + 1),
                       .parent = groupId,
                       .label = c.label,
                       .shortcut = c.shortcut ? keyChordDisplayLabel(*c.shortcut) : std::string(),
                       .enabled = enabled});
    }
    constexpr std::array kStandard{"File", "Edit", "View", "Go", "Window"};
    if (!anyEnabled && std::ranges::find(kStandard, groups[g]) == kStandard.end()) {
      items.resize(groupStart);
    }
  }
  if (items == m_menuBar) {
    return;
  }
  m_menuBar = items;
  std::vector<std::string> ids;
  ids.reserve(commands.size());
  for (const AppCommand* c : commands) {
    ids.push_back(c->id);
  }
  m_surface->setMenuBar(items, [this, ids = std::move(ids), alive = std::weak_ptr<bool>(m_alive)](std::uint32_t id) {
    if (id == 0 || id > ids.size()) {
      return;
    }
    DeferredCall::callLaterIfAlive(alive, [this, command = ids[id - 1]] {
      m_commands.run(command);
      syncMenuBar();
    });
  });
}

void AppWindow::openMoreMenu() {
  if (m_surface == nullptr || m_moreButton == nullptr) {
    return;
  }
  if (m_menu == nullptr) {
    m_menu = std::make_unique<ContextMenuPopup>(m_loop.display(), m_loop.renderContext());
    m_menu->setOnDismissed([this] { updateFloatingSidebar(); });
  }
  std::vector<const AppCommand*> commands;
  for (const AppCommand& c : m_commands.commands()) {
    if (c.run && !c.label.empty() && c.group != "Window") {
      commands.push_back(&c);
    }
  }
  const bool grouped = !m_config.moreTop.empty(); // the groups as submenus, under the commands people open this for
  for (const std::string& id : m_config.moreTop) {
    if (const AppCommand* c = m_commands.find(id); c != nullptr && !std::ranges::contains(commands, c)) {
      commands.push_back(c); // a Window command such as Find a Command
    }
  }
  std::vector<ContextMenuControlEntry> entries;
  const auto row = [&](std::size_t i) {
    const AppCommand& c = *commands[i];
    return ContextMenuControlEntry{.id = static_cast<std::int32_t>(i + 1),
                                   .label = c.label,
                                   .shortcut = c.shortcut ? keyChordDisplayLabel(*c.shortcut) : std::string(),
                                   .enabled = !c.enabled || c.enabled()};
  };
  for (const std::string& id : m_config.moreTop) {
    if (const auto it = std::ranges::find(commands, id, &AppCommand::id); it != commands.end()) {
      entries.push_back(row(static_cast<std::size_t>(it - commands.begin())));
    }
  }
  if (grouped) {
    entries.push_back({.separator = true});
  }
  // Each group in menu-bar order with its commands in registration order, under a header or in its own submenu.
  for (const std::string& group : menuGroups(commands)) {
    std::vector<ContextMenuControlEntry> rows;
    for (std::size_t i = 0; i < commands.size(); ++i) {
      if (commands[i]->group == group && group != "Window") {
        rows.push_back(row(i));
      }
    }
    if (rows.empty()) {
      continue;
    }
    if (grouped) {
      if (std::ranges::any_of(rows, &ContextMenuControlEntry::enabled)) { // Conflict, Picker: only while they apply
        entries.push_back({.label = m_commands.groupTitle(group), .hasSubmenu = true, .children = std::move(rows)});
      }
      continue;
    }
    if (!entries.empty()) {
      entries.push_back({.separator = true});
    }
    entries.push_back({.label = m_commands.groupTitle(group), .header = true});
    std::ranges::move(rows, std::back_inserter(entries));
  }
  if (entries.empty()) {
    return;
  }
  std::vector<std::string> ids;
  ids.reserve(commands.size());
  for (const AppCommand* c : commands) {
    ids.push_back(c->id);
  }
  m_menu->setOnActivate([this, ids, alive = std::weak_ptr<bool>(m_alive)](const ContextMenuControlEntry& entry) {
    if (entry.id > 0 && static_cast<std::size_t>(entry.id) <= ids.size()) {
      DeferredCall::callLaterIfAlive(alive, [this, id = ids[static_cast<std::size_t>(entry.id) - 1]] {
        kLog.debug("menu command {}", id);
        m_commands.run(id);
      });
    }
  });
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(m_moreButton, x, y);
  const auto margin = static_cast<float>(m_surface->margin());
  TooltipManager::instance().onHoverChange(nullptr, nullptr, OutputId::None);
  m_menu->open(ContextMenuPopupRequest{
      .entries = std::move(entries),
      .contentScale = m_uiScale,
      .maxVisible = 24,
      .anchor = PopupAnchorRect{.x = static_cast<std::int32_t>(x - margin), .y = static_cast<std::int32_t>(y - margin),
                                .width = static_cast<std::int32_t>(m_moreButton->width()),
                                .height = static_cast<std::int32_t>(m_moreButton->height())},
      .parent = PopupParent{.surface = m_surface.get()},
  });
}

void AppWindow::openCommandPalette(std::function<void()> closed) {
  if (m_paletteLayer != nullptr) {
    closeCommandPalette();
    return;
  }
  if (m_surface == nullptr || m_root == nullptr || m_mainNode == nullptr || m_sheetBuilder) {
    return;
  }
  const std::string recentKey = "/palette/recent";
  const auto recent = m_state.get<std::vector<std::string>>(recentKey, {});
  std::vector<const AppCommand*> listed;
  for (const AppCommand& c : m_commands.commands()) {
    if (c.run && !c.label.empty() && c.id != kFindCommand) {
      listed.push_back(&c);
    }
  }
  // While nothing is typed the list stands in this order from the line up: the last picks, the top of More, the groups.
  const auto groups = menuGroups(listed);
  const auto place = [](const auto& list, const std::string& value) { return std::ranges::find(list, value) - list.begin(); };
  std::ranges::stable_sort(listed, {}, [&](const AppCommand* c) {
    return std::tuple{place(recent, c->id), place(m_config.moreTop, c->id), place(groups, c->group)};
  });
  std::vector<desk::palette::Item> items;
  for (const AppCommand* command : listed) {
    const AppCommand& c = *command;
    const bool on = !c.enabled || c.enabled();
    items.push_back({.id = c.id, .label = c.label, .sub = m_commands.groupTitle(c.group),
                     .keys = c.shortcut ? keycapTexts(*c.shortcut) : std::vector<std::string>{},
                     .off = on ? std::string() : i18n::tr("desk.find-command.off"), .glyph = "player-play"});
  }
  m_paletteClosed = std::move(closed);
  m_palette = std::make_shared<CommandPalette>(
      m_animations, std::move(items), std::vector<std::string>{},
      CommandPalette::Host{
          .run =
              [this, recentKey](const desk::palette::Item& item) {
                auto picks = m_state.get<std::vector<std::string>>(recentKey, {});
                std::erase(picks, item.id);
                picks.insert(picks.begin(), item.id);
                picks.resize(std::min<std::size_t>(picks.size(), 10));
                m_state.set(recentKey, picks);
                closeCommandPalette();
                DeferredCall::callLaterIfAlive(m_alive, [this, id = item.id] { m_commands.run(id); });
              },
          .noMatch =
              [](const std::string& query) {
                return CommandPalette::NoMatch{.title = i18n::tr("desk.find-command.no-match", "query", query), .hint = {}};
              },
          .close = [this] { closeCommandPalette(); },
          .relayout =
              [this] {
                if (auto* layer = static_cast<PaletteLayer*>(m_paletteLayer)) {
                  layer->travel = true;
                  layer->markLayoutDirty();
                  m_surface->requestLayout();
                }
              },
          .placeholder = i18n::tr("desk.find-command.placeholder"),
          .list = true,
      });
  kLog.debug("command palette open, {} commands", m_commands.commands().size());
  updateInPlace([this](Renderer& renderer) {
    attachCommandPalette(renderer);
    m_palette->grow();
  });
  m_input.setFocus(m_palette->focusArea());
}

void AppWindow::attachCommandPalette(Renderer& renderer) {
  const float header = m_headerNode != nullptr && !m_config.contentCard ? headerHeight() : 0.0F;
  const LayoutRect area{.x = 0.0F, .y = 0.0F, .width = m_mainNode->width(), .height = m_mainNode->height() - header};
  auto layer = std::make_unique<PaletteLayer>();
  layer->palette = m_palette;
  layer->over = m_mainNode;
  layer->shown = area;
  layer->inset = header;
  const auto margin = static_cast<float>(m_surface->margin());
  layer->setPosition(margin, margin);
  layer->setSize(m_root->width() - 2.0F * margin, m_root->height() - 2.0F * margin);
  layer->addChild(m_palette->build(m_uiScale, area.width, area.height, area, area));
  m_paletteLayer = m_root->addChild(std::move(layer));
  m_paletteLayer->layout(renderer);
}

void AppWindow::closeCommandPalette() {
  if (m_palette == nullptr) {
    return;
  }
  const std::shared_ptr<CommandPalette> palette = std::exchange(m_palette, nullptr);
  Node* layer = std::exchange(m_paletteLayer, nullptr);
  kLog.debug("command palette closed");
  const bool focused = m_input.focusedArea() == palette->focusArea();
  palette->shrink([this, palette, layer, alive = std::weak_ptr<bool>(m_alive)] {
    // Later: the root's destructor cancels the animation that runs this.
    DeferredCall::callLaterIfAlive(alive, [this, palette, layer] {
      if (m_root != nullptr && std::ranges::any_of(m_root->children(), [&](const auto& child) { return child.get() == layer; })) {
        const auto removed = m_root->removeChild(layer);
        m_input.forgetDetached();
        invalidate();
      }
    });
  });
  if (focused) {
    m_input.setFocus(nullptr);
    if (m_paletteClosed) {
      m_paletteClosed();
    }
  }
}

void AppWindow::openShortcuts(std::vector<ShortcutRow> extra) {
  std::vector<std::pair<std::string, std::vector<ShortcutRow>>> groups;
  const auto add = [&](ShortcutRow row) {
    auto it = std::ranges::find(groups, row.group, &std::pair<std::string, std::vector<ShortcutRow>>::first);
    if (it == groups.end()) {
      it = groups.insert(groups.end(), {row.group, {}});
    }
    it->second.push_back(std::move(row));
  };
  std::vector<const AppCommand*> commands;
  for (const AppCommand& c : m_commands.commands()) {
    if (c.run && c.shortcut && !c.label.empty()) {
      commands.push_back(&c);
    }
  }
  for (const std::string& group : menuGroups(commands)) {
    for (const AppCommand* c : commands) {
      if (c->group == group) {
        add({.group = group, .label = c->label, .keys = keycapTexts(*c->shortcut)});
      }
    }
  }
  for (ShortcutRow& row : extra) {
    add(std::move(row));
  }
  kLog.debug("shortcut list open, {} groups", groups.size());
  auto scrolled = std::make_shared<ScrollViewState>();
  presentSheet(
      [this, groups = std::move(groups), scrolled](float s) -> std::unique_ptr<Node> {
        constexpr float kSheetWidth = 480.0F;
        constexpr float kListHeight = 440.0F;
        const auto pad = Tokens::componentDialogPadding * s;
        auto sheet = ui::column({.align = FlexAlign::Stretch, .width = kSheetWidth * s});
        auto header = ui::row({.align = FlexAlign::Center, .paddingH = pad, .height = Tokens::componentDialogHeader * s});
        header->addChild(ui::label({.text = i18n::tr("desk.shortcuts.title"), .fontSize = Tokens::typeTitle3.size * s,
                                    .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label1)}));
        sheet->addChild(std::move(header));
        // A short window keeps the footer in view.
        const float room = m_surface == nullptr ? kListHeight * s
                                                : static_cast<float>(m_surface->height()) - 2.0F * m_surface->margin() -
                                                      (Tokens::componentDialogHeader + 2.0F * Tokens::componentDialogPadding +
                                                       2.0F * Tokens::spaceP40) * s;
        auto scroll = ui::scrollView({.state = scrolled.get(), .contentScale = s,
                                      .height = std::clamp(room, Tokens::sizeControlM * s, kListHeight * s)});
        scroll->content()->setGap(0.0F);
        scroll->content()->setAlign(FlexAlign::Stretch);
        for (const auto& [group, rows] : groups) {
          auto title = ui::row({.align = FlexAlign::End, .paddingH = pad, .height = Tokens::sizeControlL * s});
          title->setPadding(0.0F, pad, Tokens::spaceP4 * s, pad);
          title->addChild(ui::label({.text = m_commands.groupTitle(group), .fontSize = Style::fontSizeCaption * s,
                                     .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label2)}));
          scroll->content()->addChild(std::move(title));
          for (const ShortcutRow& shortcut : rows) {
            auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .paddingH = pad,
                                .height = Tokens::sizeControlM * s});
            row->addChild(ui::label({.text = shortcut.label, .fontSize = Style::fontSizeBody * s,
                                     .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1,
                                     .ellipsize = TextEllipsize::End, .flexGrow = 1.0F}));
            for (const std::string& key : shortcut.keys) {
              row->addChild(ui::keycap({.text = key, .scale = s}));
            }
            scroll->content()->addChild(std::move(row));
          }
        }
        sheet->addChild(std::move(scroll));
        auto footer = ui::row({.align = FlexAlign::Center, .padding = pad});
        footer->addChild(ui::spacer());
        footer->addChild(ui::button({.text = i18n::tr("desk.shortcuts.done"), .variant = ButtonVariant::Primary,
                                     .onClick = [this] { dismissSheet(); }}));
        sheet->addChild(std::move(footer));
        return sheet;
      },
      [this] { dismissSheet(); });
}

bool AppWindow::openTextMenu(Input& input, float sceneX, float sceneY) {
  if (InputDispatcher::owning(&input) != &m_input || input.inputArea() == nullptr) {
    return false;
  }
  m_input.setFocus(input.inputArea());
  const bool selection = input.hasSelection();
  const bool paste = (Input::textClipboard() != nullptr && Input::textClipboard()->clipboardText().has_value()) ||
                     (m_pasteElse && m_pasteElse(input));
  std::vector<ContextMenuControlEntry> entries{
      {.id = XKB_KEY_x, .label = i18n::tr("desk.edit.cut"), .shortcut = "Ctrl+X", .enabled = selection},
      {.id = XKB_KEY_c, .label = i18n::tr("desk.edit.copy"), .shortcut = "Ctrl+C", .enabled = selection},
      {.id = XKB_KEY_v, .label = i18n::tr("desk.edit.paste"), .shortcut = "Ctrl+V", .enabled = paste},
      {.separator = true},
      {.id = XKB_KEY_a, .label = i18n::tr("desk.edit.select-all"), .shortcut = "Ctrl+A"},
  };
  // Each row runs the field's own editing chord, so undo, password rules and change callbacks stay the same.
  openContextMenu(std::move(entries), sceneX, sceneY, [this](std::int32_t sym) {
    const auto key = static_cast<std::uint32_t>(sym);
    m_input.keyEvent(key, 0, KeyMod::Ctrl, true);
    m_input.keyEvent(key, 0, KeyMod::Ctrl, false);
    invalidate();
  });
  return true;
}

void AppWindow::openContextMenu(std::vector<ContextMenuControlEntry> entries, float sceneX, float sceneY,
                                std::function<void(std::int32_t id)> activated, ContextMenuOrigin origin) {
  if (m_surface == nullptr || entries.empty()) {
    return;
  }
  if (m_menu == nullptr) {
    m_menu = std::make_unique<ContextMenuPopup>(m_loop.display(), m_loop.renderContext());
    m_menu->setOnDismissed([this] { updateFloatingSidebar(); });
  }
  m_menu->setOnActivate([this, activated = std::move(activated)](const ContextMenuControlEntry& entry) {
    // The popup is still in its own callback: the command runs after it.
    DeferredCall::callLater([activated, id = entry.id, alive = std::weak_ptr<bool>(m_alive)] {
      if (!alive.expired()) {
        activated(id);
      }
    });
  });
  const auto margin = static_cast<float>(m_surface->margin());
  TooltipManager::instance().onHoverChange(nullptr, nullptr, OutputId::None);
  const auto x = static_cast<std::int32_t>(sceneX - margin);
  const auto y = static_cast<std::int32_t>(sceneY - margin);
  const bool pointer = origin == ContextMenuOrigin::Pointer || origin == ContextMenuOrigin::PopupButton;
  m_menu->open(ContextMenuPopupRequest{
      .entries = std::move(entries),
      .minMenuWidth = kContextMenuMinWidth * m_uiScale,
      .contentScale = m_uiScale,
      .maxVisible = 24,
      .anchor = pointer ? ContextMenuPopup::pointerAnchor(x, y) : PopupAnchorRect{.x = x, .y = y},
      .parent = PopupParent{.surface = m_surface.get()},
      .placement = origin == ContextMenuOrigin::PopupButton ? std::optional{ContextMenuPopup::popupButtonPlacement()}
          : origin == ContextMenuOrigin::Above ? std::optional{ContextMenuPopup::edgePlacement("bottom", static_cast<std::int32_t>(Tokens::spaceP8 * m_uiScale))}
          : pointer                                          ? std::optional{ContextMenuPopup::pointerPlacement()}
                                                             : std::nullopt,
  });
}

bool AppWindow::contextMenuOpen() const noexcept { return m_menu != nullptr && m_menu->isOpen(); }

void AppWindow::openPopover(const Node* anchor, float width, float height,
                            std::function<std::unique_ptr<Node>(float scale)> content, AppPopover::Side side,
                            SourceOpen sourceOpen) {
  if (anchor == nullptr) {
    return;
  }
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(anchor, x, y);
  openPopover(LayoutRect{.x = x, .y = y, .width = anchor->width(), .height = anchor->height()}, width, height,
              std::move(content), side, std::move(sourceOpen));
}

void AppWindow::openPopover(LayoutRect anchor, float width, float height,
                            std::function<std::unique_ptr<Node>(float scale)> content, AppPopover::Side side,
                            SourceOpen sourceOpen) {
  if (m_surface == nullptr) {
    return;
  }
  if (m_popover == nullptr) {
    m_popover = std::make_unique<AppPopover>(m_loop.display(), m_loop.renderContext());
    // The popover also closes with this window, when the sidebar is gone.
    m_popover->setOnClosed([this, alive = std::weak_ptr<bool>(m_alive)] {
      if (const SourceOpen source = std::exchange(m_popoverSource, {})) {
        source(false);
      }
      DeferredCall::callLaterIfAlive(alive, [this] { updateFloatingSidebar(); });
    });
  }
  const auto margin = static_cast<float>(m_surface->margin());
  TooltipManager::instance().forceDestroy();
  m_popover->open({.parent = m_surface.get(),
                   .serial = m_loop.display().lastInputSerial(),
                   .anchorX = static_cast<std::int32_t>(anchor.x - margin),
                   .anchorY = static_cast<std::int32_t>(anchor.y - margin),
                   .anchorWidth = static_cast<std::int32_t>(anchor.width),
                   .anchorHeight = static_cast<std::int32_t>(anchor.height), .width = width * m_uiScale,
                   .height = height * m_uiScale, .scale = m_uiScale, .content = std::move(content), .side = side});
  // A popover it replaced has closed by now and cleared its own source.
  if (sourceOpen && m_popover->isOpen()) {
    m_popoverSource = std::move(sourceOpen);
    m_popoverSource(true);
  }
}

void AppWindow::resizePopover(const Node* anchor, float width, float height, AppPopover::Content content) {
  if (anchor == nullptr) {
    return;
  }
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(anchor, x, y);
  resizePopover(LayoutRect{.x = x, .y = y, .width = anchor->width(), .height = anchor->height()}, width, height,
                content);
}

void AppWindow::resizePopover(LayoutRect anchor, float width, float height, AppPopover::Content content) {
  if (m_popover == nullptr || !m_popover->isOpen() || m_surface == nullptr) {
    return;
  }
  const auto margin = static_cast<float>(m_surface->margin());
  m_popover->resize(static_cast<std::int32_t>(anchor.x - margin), static_cast<std::int32_t>(anchor.y - margin),
                    static_cast<std::int32_t>(anchor.width), static_cast<std::int32_t>(anchor.height),
                    width * m_uiScale, height * m_uiScale, content);
}

void AppWindow::refreshPopover() {
  if (m_popover != nullptr) {
    m_popover->refresh();
  }
}

void AppWindow::setDragGhost(std::unique_ptr<Node> ghost) {
  clearDragGhost();
  if (m_overlay != nullptr) {
    m_ghost = m_overlay->addChild(std::move(ghost));
    invalidate();
  }
}

void AppWindow::moveDragGhost(float sceneX, float sceneY) {
  if (m_ghost == nullptr) {
    return;
  }
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(m_overlay, x, y);
  m_ghost->setPosition(sceneX - x, sceneY - y);
  invalidate();
}

void AppWindow::clearDragGhost() {
  if (m_ghost != nullptr) {
    m_overlay->removeChild(m_ghost);
    m_ghost = nullptr;
    invalidate();
  }
}

void AppWindow::invalidatePopover() {
  if (m_popover != nullptr && m_popover->isOpen()) {
    m_popover->requestLayout();
  }
}

void AppWindow::closePopover() {
  if (m_popover != nullptr) {
    m_popover->close();
  }
}

bool AppWindow::popoverOpen() const noexcept { return m_popover != nullptr && m_popover->isOpen(); }

bool AppWindow::open() {
  if (m_surface != nullptr) {
    return true;
  }
  m_closeRequested = false;
  Display& display = m_loop.display();
  OutputId output = display.lastPointerOutputId();
  if (output == OutputId::None) {
    output = display.firstOutputId();
  }

  const bool fixed = m_config.fixedSize;
  m_minimum = fixed ? Size{m_config.width, m_config.height} : Size{m_config.minWidth, m_config.minHeight};
  const std::uint32_t minW = scaled(m_minimum.width);
  const std::uint32_t minH = scaled(m_minimum.height);
  const auto savedW = fixed ? 0 : m_state.get<std::uint32_t>(key("width"), 0);
  const auto savedH = fixed ? 0 : m_state.get<std::uint32_t>(key("height"), 0);
  const auto firstW = savedW == 0 && !fixed ? m_config.firstWidth : FirstSizeAxis{};
  const auto firstH = savedH == 0 && !fixed ? m_config.firstHeight : FirstSizeAxis{};
  const auto fromBounds = [this](FirstSizeAxis axis, std::uint32_t limit) {
    if (axis.fraction <= 0.0F || limit == 0) {
      return std::uint32_t{0};
    }
    const auto preferred = static_cast<std::uint32_t>(std::lround(static_cast<float>(limit) * std::min(1.0F, axis.fraction)));
    const auto minimum = scaled(axis.minimum);
    const auto maximum = axis.maximum ? scaled(axis.maximum) : limit;
    return std::min(limit, std::clamp(preferred, minimum, std::max(minimum, maximum)));
  };
  const auto out = display.outputInfo(output);
  const auto outW = out ? static_cast<std::uint32_t>(std::max(0, out->logicalWidth)) : 0;
  const auto outH = out ? static_cast<std::uint32_t>(std::max(0, out->logicalHeight)) : 0;
  const auto defaultW = fromBounds(firstW, outW);
  const auto defaultH = fromBounds(firstH, outH);
  const auto width = fixed ? minW : std::max(minW, savedW ? savedW : defaultW ? defaultW : scaled(m_config.width));
  const auto height = fixed ? minH : std::max(minH, savedH ? savedH : defaultH ? defaultH : scaled(m_config.height));
  const bool maximized = !fixed && m_state.get<bool>(key("maximized"), false);

  m_frameRadius.reset();
  m_blur.clear(); // a new surface has no blur region yet
  m_surface = display.createToplevel();
  m_surface->setRenderContext(&m_loop.renderContext());
  m_surface->setGlassBackdrop(m_scene ? Surface::GlassBackdrop::Own : Surface::GlassBackdrop::Compositor);
  m_surface->callOnNextPresent([opened = std::chrono::steady_clock::now()] {
    kLog.info("window first frame {} ms after open",
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - opened).count());
  });
  m_surface->setBeforePresentCallback([this] { return prepareSceneLayerForPresent(); });
  m_surface->setPresentedCallback([this] {
    if (std::exchange(m_sceneAwaitsParent, false) && m_sceneLayer != nullptr) {
      m_sceneLayer->setSynchronized(false); // ordinary backdrop animation doesn't have to repaint the window
    }
  });
  m_surface->setAnimationManager(&m_animations);
  m_surface->setClosedCallback([this] { onClosedByCompositor(); });
  m_surface->setConfigureCallback([this](std::uint32_t, std::uint32_t) {
    saveGeometry();
    if (m_surface != nullptr) {
      m_surface->requestLayout();
    }
  });
  // Not the active window until the compositor says so.
  m_activated = false;
  m_input.setWindowActive(false);
  m_surface->setStateCallback([this, wasMaximized = maximized, wasFullscreen = false,
                               wasActive = false](const ToplevelState& st) mutable {
    saveGeometry();
    if (st.activated != wasActive) {
      wasActive = st.activated;
      m_activated = st.activated;
      m_input.setWindowActive(m_activated);
      m_activeChanged.emit(st.activated);
      if (m_activated) {
        static std::uint64_t focusCount = 0;
        m_focusOrder = ++focusCount;
        m_focusedAt = std::chrono::steady_clock::now();
        noteSceneActivity();
        syncMenuBar();
      } else if (sidebarOverlays()) {
        m_sidebarPointer.reset();
        updateFloatingSidebar();
      }
      if (m_onActive) {
        m_onActive(st.activated);
      }
    }
    if (st.maximized != wasMaximized || st.fullscreen != wasFullscreen ||
        st.nativeControlsInset != m_nativeControlsInset) {
      wasMaximized = st.maximized;
      wasFullscreen = st.fullscreen;
      m_rebuild = true;
      m_surface->requestLayout();
      if (m_sizeDue && !st.maximized && !st.fullscreen) {
        m_sizeTimer.start(std::chrono::milliseconds(0), [this] { returnSize(); }); // after the size this state brings
      }
    }
  });
  m_surface->setPrepareFrameCallback([this](bool /*needsUpdate*/, bool needsLayout) { prepareFrame(needsLayout); });
  m_surface->setUpdateCallback([] {});
  m_surface->setPresenceChangedCallback([this](SurfacePresence presence) {
    m_shownTimers.setShown(presence == SurfacePresence::Shown);
    if (presence == SurfacePresence::Shown) {
      wakeScene(); // ends at once when its awake time ran out while hidden
      updateFloatingSidebar();
    } else {
      m_sidebarPointer.reset();
      m_floatingSidebarTimer.stop();
      m_sectionTimer.stop();
      m_sectionDue.reset();
    }
  });

  const ToplevelSurfaceConfig cfg{
      .width = width,
      .height = height,
      .minWidth = minW,
      .minHeight = minH,
      .maxWidth = fixed ? minW : 0,
      .maxHeight = fixed ? minH : 0,
      .title = m_config.title,
      .appId = m_config.appId.c_str(),
      .tag = m_config.tag,
      .maximized = maximized,
      .resizeMargin = static_cast<std::uint32_t>(std::lround(kResizeBand * m_uiScale)),
      .parentWindow = m_config.parentWindow,
      .closeRequested = [this] { noteCloseRequested(); },
      .parentLost = m_onParentLost,
      .contentCard = m_config.contentCard && !m_config.transparentContent,
      .frameChanged = [this](int radius) {
        if (m_frameRadius != radius) {
          m_frameRadius = radius;
          requestRebuild();
        }
      },
      .sizeFromBounds = [firstW, firstH, fromBounds](std::uint32_t maxW, std::uint32_t maxH) {
        return std::pair{fromBounds(firstW, maxW), fromBounds(firstH, maxH)};
      },
  };
  if (!m_surface->initialize(output, cfg)) {
    kLog.warn("failed to create the {} toplevel", m_config.appId);
    m_surface.reset();
    return false;
  }
  m_shownTimers.setShown(m_surface->presence() == SurfacePresence::Shown);
  syncMenuBar();
  m_input.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
    m_loop.display().setCursorShape(serial, std::to_underlying(shape));
  });
  // Input methods (fcitx5, IBus): preedit and commits reach the focused text field.
  m_input.setTextInputContext(m_surface.get(), display.textInputService());
  m_input.setHoverChangeCallback([this](InputArea* /*old*/, InputArea* next) {
    if (m_surface == nullptr) {
      return;
    }
    if (m_buttonDown || (m_menu != nullptr && m_menu->isOpen()) || (m_popover != nullptr && m_popover->isOpen()) ||
        (m_select != nullptr && m_select->isSelectDropdownOpen())) {
      next = nullptr;
    }
    // A symbol of the strip says its name by the section that opens beside it.
    for (const Node* node = next; m_strip != nullptr && node != nullptr; node = node->parent()) {
      if (node == m_strip) {
        next = nullptr;
        break;
      }
    }
    const auto margin = static_cast<float>(m_surface->margin());
    TooltipManager::instance().onHoverChange(next, m_surface.get(), m_loop.display().outputForSurface(*m_surface),
                                             margin, margin);
  });
  m_rebuild = true;
  return true;
}

void AppWindow::noteCloseRequested() {
  if (m_onCloseRequested && !std::exchange(m_closeRequested, true))
    m_onCloseRequested();
}

void AppWindow::close() {
  if (m_surface == nullptr) {
    return;
  }
  m_state.save();
  m_input.setTextInputContext(nullptr, nullptr);
  m_input.setHoverChangeCallback({});
  TooltipManager::instance().forceDestroy(); // a tooltip popup must go before its parent surface
  m_input.setSceneRoot(nullptr);
  m_surface->setSceneRoot(nullptr);
  m_menu.reset();
  m_select.reset();
  m_popoverSource = {}; // its control goes with the scene
  m_popover.reset();
  // Sheet and sidebar animations write through raw node pointers and have no node owner; a reopen starts at
  // their end state.
  m_animations.cancelAll();
  m_sheetAnim = 0;
  m_sheetMix = 1.0F;
  m_sidebarAnim = 0;
  m_floatingSidebarTimer.stop();
  m_floatingSidebarShown = m_sidebarFloating && m_floatingSidebarPinned;
  m_floatingSidebarSuppressReveal = false;
  m_sidebarPointer.reset();
  m_sidebarMix = m_sidebarVisible ? 1.0F : 0.0F;
  m_panelAnim = 0;
  m_panelMix = m_floatingSidebarShown ? 1.0F : 0.0F;
  m_sectionTimer.stop();
  m_sectionDue.reset();
  // Nodes unload their textures through the surface's renderer: they go first.
  m_root.reset();
  m_sheetsLeaving.clear();
  m_overlay = nullptr;
  m_panelLayer = nullptr;
  m_paletteLayer = nullptr;
  m_ghost = nullptr;
  m_titleLabel = nullptr;
  m_titleRow = nullptr;
  m_titleSlot = nullptr;
  m_titleSlotArea = nullptr;
  m_captionSymbol = nullptr;
  m_captionSpinner = nullptr;
  m_captionState = nullptr;
  m_navButtons = {};
  m_sidebarButton = nullptr;
  m_moreButton = nullptr;
  m_floatingSidebar = nullptr;
  m_floatingCard = nullptr;
  m_dockNode = nullptr;
  m_strip = nullptr;
  m_sidebarNode = nullptr;
  m_sidebarList = nullptr;
  m_sidebarGrip = nullptr;
  m_bodyNode = m_stageNode = m_headNode = m_headPlane = m_leadNode = m_toolsNode = m_footNode = nullptr;
  m_mainNode = nullptr;
  m_headerNode = nullptr;
  m_headerLine = nullptr;
  m_headerLineHeight = 0.0F;
  m_headerTrail = nullptr;
  m_holderNode = nullptr;
  m_paneTail = nullptr;
  m_sidebarUnder = nullptr;
  m_cardFrame = nullptr;
  m_sceneNode = nullptr;
  m_scenePicture = nullptr;
  m_sceneClip = nullptr;
  m_sceneBase = nullptr;
  m_sceneTimer.stop();
  m_sceneLayer.reset(); // a subsurface must go before its parent
  m_sceneAwaitsParent = false;
  m_sceneTicking = false;
  m_sceneRoot.reset();
  m_sheetCard = nullptr;
  m_sheetShade = nullptr;
  m_sheetScrim = nullptr;
  m_captureSecure = false;
  m_shownTimers.setShown(false);
  m_surface.reset();
  m_maximizeButton = nullptr;
  m_buttonDown = false;
  m_buttonsHeld = 0;
  m_pointerInside = false;
  m_inResizeBand = false;
}

void AppWindow::onClosedByCompositor() {
  // Out of the surface's own callback: destroying it inside would free the listener that runs.
  deferClose([this] {
    if (closeAllowed()) {
      finishClose();
    }
  });
}

void AppWindow::finishClose() {
  // Two windows can close in one dispatch; the first reap may destroy this one before its lambda runs.
  deferClose([this] {
    // The callback may destroy this window: keep a copy and touch no member after it.
    const auto onClosed = m_onClosed;
    close();
    if (onClosed) {
      onClosed();
    }
  });
}

void AppWindow::saveGeometry() {
  if (m_surface == nullptr) {
    return;
  }
  const ToplevelState& st = m_surface->state();
  m_state.set(key("maximized"), st.maximized);
  // A maximized or fullscreen size is the compositor's, not the user's: keep the last free size. Tiled edges do not
  // tell: Andromeda with prefer_no_csd marks floating windows tiled on all four edges (view_lifecycle.cpp).
  if (!st.maximized && !st.fullscreen && m_surface->windowWidth() > 0 && m_surface->windowHeight() > 0) {
    Size size{m_surface->windowWidth(), m_surface->windowHeight()};
    if (m_borrowed && size == m_borrowed->shown) {
      size = m_borrowed->own;
    }
    m_state.set(key("width"), size.width);
    m_state.set(key("height"), size.height);
  }
}

void AppWindow::setTitle(std::string title) {
  m_config.title = std::move(title);
  if (m_surface != nullptr) {
    m_surface->setTitle(m_config.title);
  }
  if (m_titleLabel != nullptr && m_titleLabel->setText(m_config.title)) {
    invalidate();
  }
}

void AppWindow::requestRebuild() {
  m_rebuild = true;
  if (m_surface != nullptr) {
    m_surface->requestLayout();
  }
}

void AppWindow::setMaterial(Material material) {
  if (material != m_config.material) {
    m_config.material = material;
    requestRebuild();
  }
}

void AppWindow::setGlassAlpha(std::optional<float> alpha) {
  if (alpha != m_config.glassAlpha) {
    m_config.glassAlpha = alpha;
    requestRebuild();
  }
}

bool AppWindow::glassSidebar() const noexcept {
  return m_config.material == Material::Glass || m_config.material == Material::GlassSidebar;
}

bool AppWindow::glassContent() const noexcept {
  return m_config.material == Material::Glass || m_config.material == Material::GlassContent;
}

void AppWindow::setSceneSource(std::function<std::optional<Scene>()> source) {
  m_sceneSource = std::move(source);
  requestRebuild();
}

void AppWindow::applyScene(std::optional<Scene> scene) {
  if (scene == m_scene) {
    return;
  }
  if (scene && !m_scene) {
    m_sceneStepped = std::chrono::steady_clock::now();
  }
  if (m_scene && scene && m_scene->backdrop != scene->backdrop) {
    // The layer holds one shader node or one picture: a new backdrop builds a new layer.
    m_sceneNode = nullptr;
    m_scenePicture = nullptr;
    m_sceneClip = nullptr;
    m_sceneBase = nullptr;
    m_sceneTicking = false;
    m_sceneTimer.stop();
    m_sceneLayer.reset();
    m_sceneRoot.reset();
  }
  m_scene = std::move(scene);
  if (m_surface != nullptr) {
    m_surface->setGlassBackdrop(m_scene ? Surface::GlassBackdrop::Own : Surface::GlassBackdrop::Compositor);
  }
}

constexpr auto kSceneStep = std::chrono::milliseconds(33); // 30 scene frames a second

void AppWindow::noteSceneActivity() {
  m_sceneAwakeUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(Tokens::componentWindowSceneIdleMs);
  wakeScene();
}

void AppWindow::setSceneHeld(bool held) {
  if (held != m_sceneHeld) {
    m_sceneHeld = held;
    if (!held) {
      noteSceneActivity();
    }
  }
}

void AppWindow::pulseScene(ScenePulse pulse) {
  m_scenePulses[static_cast<std::size_t>(pulse)] = std::chrono::steady_clock::now();
  noteSceneActivity();
}

void AppWindow::setSceneBusy(bool busy) {
  if (busy != m_sceneBusy) {
    m_sceneBusy = busy;
    noteSceneActivity();
  }
}

void AppWindow::setSceneSecret(bool secret) {
  if (secret != m_sceneSecret) {
    m_sceneSecret = secret;
    noteSceneActivity();
  }
}

void AppWindow::setSceneRemote(bool remote) {
  if (remote != m_sceneRemote) {
    m_sceneRemote = remote;
    noteSceneActivity();
  }
}

void AppWindow::setCaptureSecure(bool secure) {
  if (secure == m_captureSecure || m_surface == nullptr) {
    return;
  }
  if (m_surface->setCaptureSecure(secure)) {
    m_captureSecure = secure;
    invalidate(); // the request applies on the next commit
  }
}

void AppWindow::setShortcutsInhibited(bool inhibited) {
  if (m_surface != nullptr) {
    m_surface->setShortcutsInhibited(inhibited);
  }
}

void AppWindow::wakeScene() {
  if (m_sceneNode != nullptr && m_activated && !m_sceneHeld && !m_sceneTicking && m_surface != nullptr
      && m_surface->ticks()) {
    m_sceneTicking = true;
    m_sceneStepped = std::chrono::steady_clock::now(); // resume where the motion stopped
    m_sceneTimer.start(kSceneStep, [this] { sceneTick(); });
  }
}

void AppWindow::sceneTick() {
  const auto now = std::chrono::steady_clock::now();
  if (m_sceneNode == nullptr || !m_activated || m_sceneHeld || now >= m_sceneAwakeUntil || m_surface == nullptr
      || !m_surface->ticks()) {
    m_sceneTicking = false; // no new step until wakeScene
    return;
  }
  const float elapsed = std::chrono::duration<float>(now - m_sceneStepped).count();
  m_sceneSeconds += std::min(elapsed, 0.133F); // a stall resumes the motion instead of jumping
  m_sceneNode->setTime(m_sceneSeconds);
  const float busyStep = elapsed * 1000.0F / static_cast<float>(Tokens::componentWindowSceneBusyMs);
  m_sceneBusyLevel = std::clamp(m_sceneBusyLevel + (m_sceneBusy ? busyStep : -busyStep), 0.0F, 1.0F);
  m_sceneSecretLevel = std::clamp(m_sceneSecretLevel + (m_sceneSecret ? busyStep : -busyStep), 0.0F, 1.0F);
  m_sceneRemoteLevel = std::clamp(m_sceneRemoteLevel + (m_sceneRemote ? busyStep : -busyStep), 0.0F, 1.0F);
  const auto pulse = [&](ScenePulse kind, int durationMs) {
    auto& at = m_scenePulses[static_cast<std::size_t>(kind)];
    const float t = at ? std::chrono::duration<float, std::milli>(now - *at).count() / static_cast<float>(durationMs) : 1.0F;
    if (t >= 1.0F) {
      at.reset();
      return 0.0F;
    }
    const float s = std::sin(std::numbers::pi_v<float> * t);
    return s * s;
  };
  m_sceneNode->setSignals({.busy = m_sceneBusyLevel,
                           .success = pulse(ScenePulse::Success, Tokens::componentWindowScenePulseMs),
                           .failure = pulse(ScenePulse::Failure, Tokens::componentWindowSceneFailurePulseMs),
                           .bell = pulse(ScenePulse::Bell, Tokens::componentWindowScenePulseMs),
                           .cwd = pulse(ScenePulse::Cwd, Tokens::componentWindowScenePulseMs),
                           .host = pulse(ScenePulse::Host, Tokens::componentWindowScenePulseMs),
                           .remote = m_sceneRemoteLevel,
                           .secret = m_sceneSecretLevel});
  m_sceneStepped = now;
  // The timer paces the scene, not frame ticks: a redraw re-arms a frame tick, which would step it at the output rate.
  // The next step waits until this one is presented, so a hidden window stops stepping.
  m_sceneLayer->callOnNextPresent([this] { m_sceneTimer.start(kSceneStep, [this] { sceneTick(); }); });
}

namespace {
  // A w x h rect at (x, y) without its rounded corners, as opaque-region rects.
  std::vector<InputRect> cornerlessRect(int x, int y, int w, int h, float radius) {
    const int r = std::min(static_cast<int>(std::ceil(radius)), std::min(w, h) / 2);
    return {{.x = x, .y = y + r, .width = w, .height = h - 2 * r},
            {.x = x + r, .y = y, .width = w - 2 * r, .height = r},
            {.x = x + r, .y = y + h - r, .width = w - 2 * r, .height = r}};
  }
} // namespace

void AppWindow::syncSceneLayer(float width, float height, float margin, float radius) {
  if (m_surface != nullptr) {
    // Solid without a scene paints every pixel of the frame but its corners, so the compositor draws nothing below it.
    const bool opaque = !m_scene && m_config.material == Material::Solid && !m_config.transparentContent;
    const int m = static_cast<int>(std::lround(margin));
    m_surface->setOpaqueRegion(opaque ? cornerlessRect(m, m, static_cast<int>(std::lround(width)),
                                                       static_cast<int>(std::lround(height)), radius)
                                      : std::vector<InputRect>{});
  }
  if (!m_scene || m_surface == nullptr) {
    m_sceneNode = nullptr;
    m_scenePicture = nullptr;
    m_sceneClip = nullptr;
    m_sceneBase = nullptr;
    m_sceneTicking = false;
    m_sceneTimer.stop();
    m_sceneLayer.reset();
    m_sceneRoot.reset();
    return;
  }
  const auto w = static_cast<std::uint32_t>(std::lround(width));
  const auto h = static_cast<std::uint32_t>(std::lround(height));
  if (w == 0 || h == 0) {
    return;
  }
  const bool firstLayerFrame = m_sceneLayer == nullptr;
  const SceneGeometry geometry{width, height, margin, radius};
  const bool syncWithParent = firstLayerFrame || geometry != m_sceneGeometry;
  if (firstLayerFrame) {
    m_sceneRoot = std::make_unique<Node>();
    m_sceneClip = m_sceneRoot->addChild(std::make_unique<Node>());
    if (std::holds_alternative<Scene::Picture>(m_scene->backdrop)) {
      // The child advertises an opaque region. Keep that promise on image decode
      // failure and for transparent pixels in an otherwise valid theme image.
      auto base = ui::box({});
      m_sceneBase = base.get();
      m_sceneClip->addChild(std::move(base));
      m_scenePicture = static_cast<Image*>(m_sceneClip->addChild(std::make_unique<Image>()));
      m_scenePicture->setFit(ImageFit::Cover);
      m_scenePictureLoadAttempted = false;
    } else {
      m_sceneNode = static_cast<ShaderSceneNode*>(m_sceneClip->addChild(std::make_unique<ShaderSceneNode>()));
      m_sceneNode->setSecretDim(Tokens::componentWindowSceneSecretDim);
    }
    m_sceneLayer = m_loop.display().createSubsurface();
    m_sceneLayer->setDebugName("scene");
    m_sceneLayer->setRenderContext(&m_loop.renderContext());
    m_sceneLayer->setResolutionScale(Tokens::componentWindowSceneResolution);
    if (!m_sceneLayer->initialize(
            *m_surface, SubsurfaceConfig{.width = w, .height = h, .x = static_cast<std::int32_t>(margin),
                                         .y = static_cast<std::int32_t>(margin), .stacking = SubsurfaceStacking::BelowParent,
                                         .desynchronized = false}
        )) {
      m_sceneLayer.reset();
      m_sceneRoot.reset();
      m_sceneNode = nullptr;
      m_scenePicture = nullptr;
      m_sceneClip = nullptr;
      m_sceneBase = nullptr;
      return;
    }
    m_sceneLayer->setInputRegion({});
    m_sceneLayer->setSceneRoot(m_sceneRoot.get());
    wakeScene();
  }
  if (syncWithParent) {
    m_sceneLayer->setSynchronized(true);
    m_sceneAwaitsParent = true;
    m_sceneGeometry = geometry;
  }
  m_sceneLayer->setPosition(static_cast<std::int32_t>(margin), static_cast<std::int32_t>(margin));
  m_sceneLayer->resize(w, h);
  // Opaque but the rounded corners, so the compositor draws nothing below the scene.
  m_sceneLayer->setOpaqueRegion(cornerlessRect(0, 0, static_cast<int>(w), static_cast<int>(h), radius));
  m_sceneRoot->setSize(width, height);
  m_sceneClip->setSize(width, height);
  // The frame owner already clips the whole surface tree, including this synchronized scene. A second mask
  // would attenuate the same edge twice and would round the square seam under a forced server title bar.
  m_sceneClip->setClipRadii(m_frameRadius ? Radii{} : Radii{radius, radius, radius, radius});
  if (m_scenePicture != nullptr) {
    m_sceneBase->setSize(width, height);
    m_sceneBase->setFill(fixedColorSpec(withAlpha(m_scene->surface, 1.0F)));
    m_scenePicture->setSize(width, height);
  } else {
    m_sceneNode->setSource(std::get<Scene::Shader>(m_scene->backdrop).source);
    m_sceneNode->setColors(m_scene->surface, m_scene->text, m_scene->accent, m_scene->dark);
    m_sceneNode->setTime(m_sceneSeconds);
    m_sceneNode->setFrameSize(width, height);
  }
  if (!m_sceneAwaitsParent) m_sceneLayer->requestRedraw();
}

bool AppWindow::prepareSceneLayerForPresent() {
  if (!m_sceneAwaitsParent || m_sceneLayer == nullptr) return false;
  auto& context = m_loop.renderContext();
  if (m_scenePicture != nullptr && !m_scenePictureLoadAttempted && context.makeCurrent(m_surface->renderTarget())) {
    // The startup layout can run before EGL is ready. Decode and upload once, at the first
    // real frame, rather than losing the picture until the window is reopened.
    m_scenePictureLoadAttempted = true;
    const auto& picture = std::get<Scene::Picture>(m_scene->backdrop);
    const auto side = static_cast<int>(std::ceil(std::max(m_sceneGeometry.width, m_sceneGeometry.height)
                                               * Tokens::componentWindowSceneResolution));
    if (!m_scenePicture->setSourceFile(m_surface->renderTarget().renderer(), picture.path, side)) {
      kLog.warn("theme background {} does not load", picture.path);
    }
  }
  // Commit the child buffer in synchronized mode before the parent swaps. The compositor
  // gets the geometry and both buffers as a unit, not a window with an old or absent scene.
  m_sceneLayer->renderNow();
  return true;
}

namespace {
  // Bump when the measurement changes (sample times, signals, contrast rule): older cached tints then miss.
  constexpr std::uint64_t kSceneTintVersion = 1;

  // FNV-1a over everything measureScene reads, stable across runs and builds.
  std::uint64_t sceneTintKey(const AppWindow::Scene& scene) {
    std::uint64_t h = 1469598103934665603ULL;
    const auto mix = [&h](const void* data, std::size_t size) {
      for (std::size_t i = 0; i < size; ++i) {
        h = (h ^ static_cast<const unsigned char*>(data)[i]) * 1099511628211ULL;
      }
    };
    const auto mixColor = [&mix](const Color& c) {
      for (const float v : {c.r, c.g, c.b, c.a}) {
        mix(&v, sizeof v);
      }
    };
    mix(&kSceneTintVersion, sizeof kSceneTintVersion);
    const std::size_t kind = scene.backdrop.index();
    mix(&kind, sizeof kind);
    if (const auto* shader = std::get_if<AppWindow::Scene::Shader>(&scene.backdrop)) {
      mix(shader->source.data(), shader->source.size());
    } else {
      const auto& picture = std::get<AppWindow::Scene::Picture>(scene.backdrop);
      mix(picture.path.data(), picture.path.size());
      mix(&picture.stamp, sizeof picture.stamp);
    }
    for (const Color& c : {scene.surface, scene.text, scene.accent}) {
      mixColor(c);
    }
    for (const Color& c : scene.inks) {
      mixColor(c);
    }
    const unsigned char dark = scene.dark ? 1 : 0;
    mix(&dark, 1);
    mix(&scene.tint, sizeof scene.tint);
    return h;
  }

  // The measured tint of each theme survives the process, so a start renders no samples (8 offscreen renders and
  // read-backs on the first-frame path). Empty when there is no cache directory.
  std::filesystem::path sceneTintPath(const AppWindow::Scene& scene) {
    const std::string cache = xdg::cacheHome();
    if (cache.empty()) {
      return {};
    }
    return std::filesystem::path(cache) / "andromeda" / "scene-tint" / std::format("{:016x}", sceneTintKey(scene));
  }

  std::optional<float> loadSceneTint(const std::filesystem::path& path) {
    std::ifstream in(path);
    float tint = -1.0F;
    if (path.empty() || !(in >> tint) || !(tint >= 0.0F && tint <= 1.0F)) {
      return std::nullopt;
    }
    return tint;
  }

  void saveSceneTint(const std::filesystem::path& path, float tint) {
    if (path.empty()) {
      return;
    }
    andromeda::writeFileAsync(path, std::format("{:.6f}\n", tint));
  }
} // namespace

void AppWindow::measureScene() {
  // Every window of the app shows the same theme: one measurement each.
  static std::vector<std::pair<Scene, float>> measured;
  if (const auto it = std::ranges::find(measured, *m_scene, &std::pair<Scene, float>::first); it != measured.end()) {
    m_sceneMeasured = m_scene;
    m_sceneTextTint = it->second;
    return;
  }
  const auto remember = [this] {
    m_sceneMeasured = m_scene;
    constexpr std::size_t kKept = 8; // themes switched in one session
    if (measured.size() == kKept) {
      measured.erase(measured.begin());
    }
    measured.emplace_back(*m_scene, m_sceneTextTint);
  };
  const auto start = std::chrono::steady_clock::now();
  const std::filesystem::path cachePath = sceneTintPath(*m_scene);
  if (const std::optional<float> cached = loadSceneTint(cachePath)) {
    m_sceneTextTint = *cached;
    remember();
    kLog.debug("scene text tint {:.2f} from the cache", m_sceneTextTint);
    return;
  }
  std::vector<Color> backdrop;
  const auto* picture = std::get_if<Scene::Picture>(&m_scene->backdrop);
  if (picture != nullptr) {
    // A 32 px copy stands for the picture; Cover shows only a part of it, so the tint can only be stricter.
    if (auto image = loadImageFile(picture->path, 32)) {
      for (std::size_t i = 0; i + 3 < image->rgba.size(); i += 4) {
        backdrop.push_back(Color{static_cast<float>(image->rgba[i]) / 255.0F, static_cast<float>(image->rgba[i + 1]) / 255.0F,
                                 static_cast<float>(image->rgba[i + 2]) / 255.0F, 1.0F});
      }
    }
  } else {
    // A 32x20 render at four times stands for the scene's whole loop; it runs once per theme.
    constexpr std::uint32_t kWidth = 32;
    constexpr std::uint32_t kHeight = 20;
    constexpr std::array<float, 4> kTimes{0.0F, 7.0F, 19.0F, 31.0F};
    RenderContext& context = m_loop.renderContext();
    RenderTarget target;
    target.createOffscreen(context);
    target.setContentScale(1.0F);
    target.setLogicalSize(kWidth, kHeight);
    target.resize(kWidth, kHeight);
    Node root;
    root.setSize(kWidth, kHeight);
    auto node = std::make_unique<ShaderSceneNode>();
    node->setSource(std::get<Scene::Shader>(m_scene->backdrop).source);
    node->setColors(m_scene->surface, m_scene->text, m_scene->accent, m_scene->dark);
    node->setFrameSize(kWidth, kHeight);
    auto* scene = static_cast<ShaderSceneNode*>(root.addChild(std::move(node)));
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(kWidth) * kHeight * 4);
    // Rest and every reaction at its peak: text keeps its contrast through a pulse.
    constexpr std::array<SceneSignals, 2> kSignals{
      SceneSignals{},
      SceneSignals{.busy = 1.0F, .success = 1.0F, .failure = 1.0F, .bell = 1.0F, .cwd = 1.0F, .host = 1.0F, .remote = 1.0F}};
    for (std::size_t n = 0; n < kTimes.size() * kSignals.size(); ++n) {
      scene->setTime(kTimes[n % kTimes.size()]);
      scene->setSignals(kSignals[n / kTimes.size()]);
      if (!context.renderScene(target, &root) || !context.readPixels(target, pixels)) {
        break;
      }
      for (std::size_t i = 0; i < pixels.size(); i += 4) {
        const float a = static_cast<float>(pixels[i + 3]) / 255.0F;
        if (a > 0.0F) { // premultiplied
          backdrop.push_back(Color{static_cast<float>(pixels[i]) / 255.0F / a, static_cast<float>(pixels[i + 1]) / 255.0F / a,
                                   static_cast<float>(pixels[i + 2]) / 255.0F / a, 1.0F});
        }
      }
    }
    target.destroy();
  }
  m_sceneTextTint = backdrop.empty() ? 1.0F : m_scene->tint;
  if (!backdrop.empty()) {
    for (const Color& ink : m_scene->inks) {
      m_sceneTextTint = std::max(m_sceneTextTint, tintForContrast(ink, m_scene->surface, backdrop, m_scene->tint));
    }
  }
  // An empty shader sample means GL is not up: the next build measures again, opaque until then. A picture that does
  // not load stays opaque.
  if (!backdrop.empty() || picture != nullptr) {
    remember();
  }
  if (!backdrop.empty()) {
    saveSceneTint(cachePath, m_sceneTextTint);
  }
  kLog.debug("scene text tint {:.2f} from {} samples in {:.1f} ms", m_sceneTextTint,
             backdrop.size(), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
}

void AppWindow::setSceneContentBacked(bool backed) {
  if (backed != m_sceneContentBacked) {
    m_sceneContentBacked = backed;
    applySceneFills();
    invalidate();
  }
}

float AppWindow::sceneTextBacking() const noexcept {
  // A card shows the scene at the light tint with unbacked text, as the theme preview does.
  if (!m_scene || m_scene->tint >= 1.0F || m_config.contentCard) {
    return 0.0F;
  }
  // Two layers of alpha a and b cover 1 - (1 - a)(1 - b).
  return 1.0F - (1.0F - m_sceneTextTint) / (1.0F - m_scene->tint);
}

void AppWindow::applySceneFills() {
  if (!m_scene || m_mainNode == nullptr || m_config.transparentContent) {
    return;
  }
  const auto fill = [this](float alpha) {
    Color tint = m_scene->surface;
    tint.a = alpha;
    return fixedColorSpec(tint);
  };
  // Content that backs its own text shows the scene at the light tint; otherwise the pane backs text like the sidebar.
  // A card lies on the frame, which keeps the sidebar tint all around it.
  const float paneTint = m_sceneContentBacked ? m_scene->tint : m_sceneTextTint;
  if (m_config.contentCard) {
    m_mainNode->setFill(m_sceneContentBacked ? fill(paneTint) : clearColorSpec());
    if (m_cardFrame != nullptr) {
      // The ring around the card is the sidebar layer, so the card reads as sitting on it; under the card the frame
      // paints nothing, so only the card's own tint lies on the scene.
      m_cardFrame->setFill(fill(m_sceneTextTint));
      const float r = cardRadius();
      m_cardFrame->setFillPaddingRing(Radii{r, r, r, r});
    }
  } else {
    m_mainNode->setFill(fill(paneTint));
  }
  // Over the light tint the header backs its own text up to the text tint.
  for (Flex* band : {m_headerNode, m_headerLine}) {
    if (band != nullptr) {
      band->setFill(m_sceneContentBacked ? fixedColorSpec(withAlpha(m_scene->surface, sceneTextBacking())) : clearColorSpec());
    }
  }
}

float AppWindow::headerHeight() const noexcept {
  const float row = m_config.contentCard ? Tokens::componentWindowCaption : Tokens::componentWindowHeader;
  return row * m_uiScale;
}

void AppWindow::setMainFill(std::optional<ColorSpec> fill) {
  m_mainFill = std::move(fill);
  applyMainFill();
  invalidate();
}

// Solid content: the main pane takes the content's plane. Glass content: the main pane keeps the glass and the header band takes the
// plane, as the content draws it over the same glass, so band and content read as one plane.
void AppWindow::applyMainFill() {
  if (m_mainNode == nullptr || m_config.transparentContent || m_scene || m_contentCards) {
    return;
  }
  if (!glassContent()) {
    m_mainNode->setFill(m_mainFill.value_or(colorSpecFromRole(ColorRole::SolidRegular)));
  } else {
    for (Flex* band : {m_headerNode, m_headerLine}) {
      if (band != nullptr) {
        band->setFill(m_mainFill.value_or(clearColorSpec()));
      }
    }
  }
  if (m_bodyNode != nullptr) {
    m_bodyNode->setPaletteTone(chromeTone());
  }
  if (m_floatingSidebar != nullptr) {
    m_floatingSidebar->setPaletteTone(chromeTone());
  }
  // The band's ink follows the plane it sits on, not the system scheme.
  for (Flex* band : {m_headerNode, m_headerLine}) {
    if (band != nullptr) {
      band->setPaletteTone(m_mainFill ? std::optional(toneOn(resolveColorSpec(*m_mainFill))) : std::nullopt);
    }
  }
}

// The window takes the tone of its content plane, so the sidebar, solid or glass, reads as one surface with it: a light
// terminal theme under a dark system scheme gets a light sidebar, not a dark one with low-contrast ink beside it.
std::optional<PaletteTone> AppWindow::chromeTone() const {
  if (!m_mainFill || m_scene || m_config.transparentContent) {
    return std::nullopt;
  }
  return toneOn(resolveColorSpec(*m_mainFill));
}

// The content plane stacked on the sidebar glass, so sidebar and content read as one surface over any wallpaper. Opaque
// content (glass sidebar only) lends its plane at the alpha a glass grid takes.
ColorSpec AppWindow::sidebarGlass(const ColorSpec& glassFill) const {
  const std::optional<PaletteTone> tone = chromeTone();
  if (!tone || !glassSidebar()) {
    return glassFill;
  }
  Color plane = resolveColorSpec(*m_mainFill);
  if (!glassContent()) {
    plane.a = Style::reduceTransparency() ? 1.0F : Style::glassTint(glass::Kind::Sheet, Tokens::componentTerminalGlassAlpha);
  }
  Color glass = colorForRole(panelMaterialRole(), *tone);
  glass.a *= glassFill.alpha;
  ColorSpec spec = fixedColorSpec(stacked(plane, glass));
  spec.dense = glassFill.dense;
  return spec;
}

void AppWindow::invalidate() {
  if (m_surface == nullptr || m_root == nullptr || m_layoutAhead) {
    return;
  }
  if (m_root->layoutDirty()) {
    m_surface->requestLayout();
  } else if (m_root->paintDirty() || m_animations.hasActive()) {
    // An animation an input event started ticks only on frame callbacks.
    m_surface->requestRedraw();
  }
}

float AppWindow::pixelScale() const {
  return m_surface != nullptr ? m_surface->renderTarget().renderer().renderScale() : 1.0F;
}

void AppWindow::updateInPlace(const std::function<void(Renderer&)>& change) {
  if (m_surface == nullptr || m_root == nullptr) {
    return;
  }
  // Before the first frame the EGL surface may not exist yet: the scene rebuilds from state on that frame instead.
  if (!m_surface->renderTarget().isReady() && !m_surface->parked()) {
    requestRebuild();
    return;
  }
  m_loop.renderContext().makeCurrentIfGlReady();
  change(m_surface->renderTarget().renderer());
  invalidate();
}

void AppWindow::toggleFullscreen() {
  if (m_surface != nullptr) {
    m_surface->setFullscreen(!m_surface->state().fullscreen);
  }
}

bool AppWindow::fullscreen() const noexcept { return m_surface != nullptr && m_surface->state().fullscreen; }

bool AppWindow::contentSizeMoving() const noexcept {
  return m_surface != nullptr && m_surface->state().resizing;
}

void AppWindow::activate(const std::string& token) {
  if (m_surface != nullptr) {
    m_loop.display().activateSurface(*m_surface, token);
  }
}

void AppWindow::toggleMaximized() {
  if (m_surface != nullptr) {
    m_surface->setMaximized(!m_surface->state().maximized);
  }
}

void AppWindow::prepareFrame(bool needsLayout) {
  if (m_surface == nullptr) {
    return;
  }
  const auto width = static_cast<float>(m_surface->width());
  const auto height = static_cast<float>(m_surface->height());
  if (width <= 0.0F || height <= 0.0F) {
    return;
  }
  m_loop.renderContext().makeCurrentIfGlReady();
  Renderer& renderer = m_surface->renderTarget().renderer();
  // A rebuild drops the pressed area: hold it until the button is released, so no click or drag is lost.
  // Crossing the narrow width swaps the sidebar between its full list and the strip, in place: a full rebuild
  // would tear down the whole file grid (thousands of nodes, 50-80 ms).
  const bool narrow = width - 2.0F * static_cast<float>(m_surface->margin()) < m_config.narrowBelow * m_uiScale;
  // A strip of sections has the whole sidebar beside it: that rebuilds the scene, which waits for the button too.
  if (m_sections && !m_buttonDown) {
    setSidebarFloating(narrow);
  }
  const bool compact = narrow && !m_sections && !m_sidebarFloating && m_sidebarBuilder != nullptr;
  // During an interactive resize the scene only relayouts; the size it ends at rebuilds once.
  if (m_config.contentFollowsSize && !m_surface->state().resizing && m_builtSize != std::pair{width, height}) {
    m_rebuild = true;
  }
  if (m_root == nullptr || (m_rebuild && !m_buttonDown)) {
    m_rebuild = false;
    if (compact != m_compact) {
      foldSidebar();
      m_compact = compact;
    }
    buildScene(renderer, width, height);
    syncBlur();
    return;
  }
  const bool windowLayout = m_root->layoutDirty() || m_root->width() != width || m_root->height() != height;
  // A sheet in the place of another keeps the focus on the control with the same key, as a rebuild does.
  InputDispatcher::TabFocusSnapshot sheetFocus;
  if (m_sheetAttach && focusInside(m_sheetScrim)) {
    sheetFocus = m_input.captureTabFocus();
    sheetFocus.index.reset();
  }
  // Held while a button is down, as a rebuild is: a press under the sheet must end where it started.
  if (!m_buttonDown && std::exchange(m_sheetDetach, false)) {
    detachSheet();
  }
  if (!m_buttonDown && std::exchange(m_sheetAttach, false) && m_sheetBuilder && m_sheetScrim == nullptr) {
    const auto margin = static_cast<float>(m_surface->margin());
    m_input.setFocus(nullptr); // the sheet takes the keys, as after a rebuild
    attachSheet(renderer, width - 2.0F * margin, height - 2.0F * margin, margin); // the card lays itself out
    if (m_input.focusedArea() == nullptr) {
      m_input.restoreTabFocus(std::move(sheetFocus));
    }
    focusSheetDefault();
    m_input.syncPointerHover(); // the scrim is under the pointer now, not the view
    m_surface->requestRedraw();
    if (!windowLayout) {
      return;
    }
  }
  const auto margin = static_cast<float>(m_surface->margin());
  const float bodyHeight = this->bodyHeight(height - 2.0F * margin);
  if (compact != m_compact ||
      (m_floatingSidebar != nullptr && !m_surface->state().resizing &&
       floatingSidebarHeight(bodyHeight) != m_floatingSidebarBuildHeight)) {
    if (compact != m_compact) {
      foldSidebar();
      m_compact = compact;
    }
    swapSidebar(renderer, bodyHeight);
    needsLayout = true;
  }
  if (needsLayout || m_root->width() != width || m_root->height() != height) {
    m_root->setSize(width, height);
    placeFloatingSidebar(bodyHeight, margin);
    for (const auto& child : m_root->children()) {
      if (child.get() == m_floatingSidebar) {
        continue;
      }
      child->setPosition(margin, margin);
      child->setSize(width - 2.0F * margin, height - 2.0F * margin);
    }
    const float paneWidth = pane(width - 2.0F * margin, m_sidebarVisible ? 1.0F : 0.0F).width;
    const float lineAdded = fitHeaderLine(renderer, paneWidth);
    m_contentRect.y += lineAdded;
    m_contentRect.height = std::max(0.0F, m_contentRect.height - lineAdded);
    const std::pair contentSize{paneWidth, std::max(0.0F, height - margin - m_footHeight - cardFoot() - m_contentRect.y)};
    if (std::exchange(m_contentSize, contentSize) != contentSize && m_onContentSize) {
      m_layoutAhead = true;
      m_onContentSize(contentSize.first, contentSize.second);
      m_layoutAhead = false;
    }
    m_root->layout(renderer);
    showSidebar();
    syncSceneLayer(width - 2.0F * margin, height - 2.0F * margin, margin, frameRadius());
    if (m_onLayout) {
      m_onLayout();
    }
    if (std::exchange(m_hoverStale, false)) {
      m_input.syncPointerHover();
    }
  }
  syncBlur();
}

float AppWindow::frameRadius() const noexcept {
  if (m_frameRadius) {
    return static_cast<float>(*m_frameRadius);
  }
  const bool square = m_surface->state().maximized || m_surface->state().fullscreen;
  return square ? 0.0F : Style::scaledRadius(Tokens::componentWindowRadius, m_uiScale);
}

float AppWindow::cardRadius() const noexcept {
  if (!m_frameRadius || (*m_frameRadius == 0 && (m_surface->state().maximized || m_surface->state().fullscreen))) {
    return Style::scaledRadius(Tokens::componentWindowCardRadius, m_uiScale);
  }
  return *m_frameRadius == 0 ? 0.0F : std::max(Style::scaledRadius(Tokens::radiusR4, m_uiScale), frameRadius() - m_cardGap);
}

void AppWindow::syncBlur() {
  std::vector<InputRect> rects;
  if (m_config.material != Material::Solid && !m_scene && !Style::reduceTransparency() && m_contentRect.width > 0.0F && m_contentRect.height > 0.0F) {
    const auto margin = static_cast<int>(m_surface->margin());
    if (m_frameRadius) {
      rects.push_back({margin, margin, static_cast<int>(m_surface->windowWidth()), static_cast<int>(m_surface->windowHeight())});
    } else {
      const float r = frameRadius();
      const auto inset = static_cast<float>(margin);
      rects = Surface::tessellateRoundedRect(margin, margin,
                                             static_cast<int>(std::lround(m_root->width() - 2.0F * inset - m_cardGap)),
                                             static_cast<int>(std::lround(m_contentRect.y + m_contentRect.height + m_footHeight - inset)),
                                             r, r, r, r);
    }
  }
  if (rects == m_blur) {
    return;
  }
  m_blur = std::move(rects);
  if (m_blur.empty()) {
    m_surface->clearBlurRegion();
  } else {
    m_surface->setBlurRegion(m_blur);
  }
}

void AppWindow::rebuildSidebar() {
  if (m_surface == nullptr || m_root == nullptr) {
    return;
  }
  updateInPlace([this](Renderer& renderer) {
    swapSidebar(renderer, bodyHeight(m_root->height() - 2.0F * static_cast<float>(m_surface->margin())));
  });
}

void AppWindow::swapSidebar(Renderer& renderer, float height) {
  if (!m_sidebarBuilder || (m_dockNode == nullptr && m_floatingSidebar == nullptr)) {
    return;
  }
  const auto margin = static_cast<float>(m_surface->margin());
  swapPart([&] {
    auto gone = std::make_unique<Node>();
    const bool over = m_sidebarFloating || unfolded();
    if (m_floatingSidebar != nullptr && !over) {
      m_sidebarList = nullptr; // goes with it
      m_floatingCard = nullptr;
      gone->addChild(m_root->removeChild(std::exchange(m_floatingSidebar, nullptr)));
    } else if (m_sidebarList != nullptr) {
      gone->addChild(m_sidebarNode->removeChild(std::exchange(m_sidebarList, nullptr)));
    }
    if (!m_sidebarFloating) {
      m_dockNode->setMinWidth(dockWidth());
      m_dockNode->setMaxWidth(dockWidth());
      m_dockNode->setPadding(dockTop(), 0.0F, dockBottom(), 0.0F);
    }
    if (over && m_floatingSidebar == nullptr) {
      attachFloatingSidebar(renderer, height, margin);
    } else if (over) {
      m_floatingSidebarBuildHeight = floatingSidebarHeight(height);
      m_sidebarNode->addChild(buildSidebarList(renderer, m_sidebarWide * m_uiScale, m_floatingSidebarBuildHeight));
      m_sidebarNode->markLayoutDirty();
    } else {
      m_sidebarNode = m_dockNode;
      m_dockNode->addChild(buildSidebarList(renderer, dockWidth() - 0.5F * m_uiScale, std::max(0.0F, height - dockTop() - dockBottom())));
    }
    return gone;
  });
  dockSidebar();
}

std::unique_ptr<Flex> AppWindow::buildSidebarList(Renderer& renderer, float width, float height) {
  auto list = ui::column({.out = &m_sidebarList, .align = FlexAlign::Stretch, .clipChildren = true, .width = width});
  addSidebarContent(*list, m_sidebarBuilder(renderer, width, height));
  return list;
}

void AppWindow::attachFloatingSidebar(Renderer& renderer, float height, float margin) {
  const float wide = m_sidebarWide * m_uiScale;
  const float tall = floatingSidebarHeight(height);
  m_floatingSidebarBuildHeight = tall;
  auto panel = ui::inputArea({.focusable = false, .participatesInLayout = false});
  m_floatingSidebar = panel.get();
  panel->setPaletteTone(chromeTone());
  const float radius = m_cardGap > 0.0F ? cardRadius() : Style::scaledRadius(Tokens::componentWindowCardRadius, m_uiScale);
  const ColorSpec shade = colorSpecFromRole(ColorRole::Shadow, isResolvedLightTheme() ? Tokens::elevationE3.keyLight
                                                                                      : Tokens::elevationE3.keyDark);
  m_floatingSlot = panel->addChild(ui::node({}));
  m_floatingSlot->addChild(ui::box({.out = &m_floatingShade, .fill = shade, .radius = radius}));
  m_floatingShade->setShadow(Tokens::elevationE3.keyBlur * m_uiScale, Tokens::elevationE3.keyY * m_uiScale);
  m_floatingView = m_floatingSlot->addChild(ui::node({}));
  m_floatingView->setClipChildren(true);
  m_floatingView->setClipRadii(Radii{radius, radius, radius, radius});
  // This panel sits *over text* rather than beside it: an opaque surface, for legibility.
  m_floatingView->addChild(ui::box({.out = &m_floatingCard, .fill = colorSpecFromRole(ColorRole::SolidRegular),
                                    .border = colorSpecFromRole(ColorRole::Stroke), .borderWidth = 0.5F * m_uiScale,
                                    .radius = radius}));
  auto sidebar = ui::row({.out = &m_sidebarNode, .align = FlexAlign::Stretch, .minWidth = wide, .maxWidth = wide,
                          .clipChildren = true, .width = wide, .height = tall});
  sidebar->addChild(buildSidebarList(renderer, wide, tall));
  m_floatingView->addChild(std::move(sidebar));
  placeFloatingSidebar(height, margin);
  panel->layout(renderer);
  // Above the content, below sheets and drag overlays.
  const auto body = std::ranges::find(m_root->children(), static_cast<Node*>(m_stageNode), &std::unique_ptr<Node>::get);
  m_root->insertChildAt(static_cast<std::size_t>(body - m_root->children().begin()) + 1, std::move(panel));
}

void AppWindow::swapPart(const std::function<std::unique_ptr<Node>()>& swap) {
  // Only a keyed control gets focus back: an index can point at a different control in the new part.
  InputDispatcher::TabFocusSnapshot focus = m_input.captureTabFocus();
  focus.index.reset();
  const std::unique_ptr<Node> removed = swap();
  m_input.forgetDetached(); // while the removed areas still live
  if (m_input.focusedArea() == nullptr) {
    m_input.restoreTabFocus(std::move(focus));
  }
  m_hoverStale = true;
}

void AppWindow::rebuildHeaderAccessory() {
  if (m_headerNode == nullptr || !m_headerAccessory) {
    return;
  }
  updateInPlace([this](Renderer& /*renderer*/) {
    auto* header = static_cast<HeaderRow*>(m_headerNode);
    // The new accessory goes in the header; the next layout gives it the line again if it needs it.
    if (header->spacer != nullptr) {
      header->moveAccessory(*m_headerLine, false);
      m_headerTrail = header->accessory;
    }
    swapPart([&] {
      const auto at = std::ranges::find(header->children(), header->accessory, &std::unique_ptr<Node>::get);
      const auto index = static_cast<std::size_t>(at - header->children().begin());
      auto removed = header->removeChild(header->accessory);
      header->insertChildAt(index, takeHeaderAccessory(*header));
      return removed;
    });
    if (header->lead != nullptr) {
      swapPart([&] {
        auto removed = header->lead->children().empty() ? nullptr : header->lead->removeChild(header->lead->children().front().get());
        fillHeaderLead(*header);
        return removed;
      });
    }
  });
}

void AppWindow::setSidebarWidth(float width) {
  const float next = std::round(std::clamp(width, kSidebarMin, kSidebarMax));
  if (next != m_sidebarWide) {
    m_sidebarWide = next;
    rebuildSidebar();
  }
}

void AppWindow::buildSidebarGrip() {
  struct Drag {
    std::optional<std::pair<float, float>> from; // the pointer's x and the width at the press
    std::uint32_t pressed = 0;                   // when, for the double click
  };
  auto drag = std::make_shared<Drag>();
  auto grip = ui::inputArea({.out = &m_sidebarGrip, .cursorShape = CursorShape::ColResize, .focusable = false,
                             .width = kSidebarGrip * m_uiScale, .zIndex = 3, .participatesInLayout = false});
  grip->setOnPress([this, drag](const InputArea::PointerData& d) {
    if (d.button != BTN_LEFT) {
      return;
    }
    if (d.pressed) {
      if (drag->pressed != 0 && d.time - drag->pressed < kGripDoubleClickMs) {
        setSidebarWidth(m_config.sidebarWidth);
      }
      drag->pressed = d.time;
      drag->from = std::pair{d.sceneX, m_sidebarWide};
    } else if (std::exchange(drag->from, std::nullopt).has_value()) {
      m_state.set(key("sidebar_width"), m_sidebarWide);
      kLog.debug("sidebar width {}", m_sidebarWide);
    }
  });
  grip->setOnMotion([this, drag](const InputArea::PointerData& d) {
    if (drag->from.has_value()) {
      const float moved = (d.sceneX - drag->from->first) / m_uiScale;
      setSidebarWidth(drag->from->second + (Style::rtl() ? -moved : moved));
    }
  });
  m_bodyNode->addChild(std::move(grip));
}

float AppWindow::dockWidth() const noexcept {
  if (!m_sidebarBuilder || (m_sidebarFloating && !m_sections)) {
    return 0.0F;
  }
  return (stripped() ? kRailWidth : m_sidebarWide) * m_uiScale;
}

// Window buttons that the desktop draws stand over it.
float AppWindow::dockTop() const noexcept {
  return m_nativeControlsInset > 0.0F && m_headNode == nullptr ? m_cardGap + headerHeight() : 0.0F;
}

// A strip ends where the sidebar that opens from it does, so that an icon at the bottom stays in place too.
float AppWindow::dockBottom() const noexcept { return m_compact ? Tokens::componentWindowCardGap * m_uiScale : 0.0F; }

AppWindow::Pane AppWindow::pane(float bodyWidth, float sidebarMix) const noexcept {
  // The sidebar's own padding separates it from the card, so the card has no gap beside a shown sidebar.
  const float dock = dockWidth();
  const float gap = dock > 0.0F ? m_cardGap * (1.0F - sidebarMix) : m_cardGap;
  const float lead = dock * sidebarMix + gap;
  return {.x = Style::rtl() ? m_cardGap : lead, .width = std::max(0.0F, bodyWidth - lead - m_cardGap), .gap = gap};
}

// The layout the sidebar ends at, from the start of its slide: beside the pane, or out of its way.
void AppWindow::dockSidebar() {
  const float full = dockWidth();
  if (m_dockNode == nullptr || m_bodyNode == nullptr || full <= 0.0F) {
    return;
  }
  m_dockNode->setParticipatesInLayout(m_sidebarVisible);
  if (m_sidebarVisible) {
    m_dockNode->setVisible(true);
  } else {
    m_dockNode->setSize(full, m_bodyNode->height());
  }
  if (m_cardFrame != nullptr) {
    m_cardFrame->setPadding(m_cardGap, m_cardGap, cardFoot(), m_sidebarVisible ? 0.0F : m_cardGap);
  }
  if (m_leadNode != nullptr) {
    m_leadNode->setMinWidth(full);
    m_leadNode->setMaxWidth(full);
  } else {
    updateHeaderInset(m_sidebarVisible ? full : 0.0F);
  }
  m_bodyNode->markLayoutDirty();
}

// Draws the docked sidebar and the pane beside it at m_sidebarMix over the layout dockSidebar() asked for.
void AppWindow::showSidebar() {
  if (m_bodyNode == nullptr || m_mainNode == nullptr) {
    return;
  }
  const float width = m_bodyNode->width();
  const float height = m_bodyNode->height();
  const auto margin = static_cast<float>(m_surface->margin());
  const Pane shown = pane(width, m_sidebarMix);
  m_contentRect.x = margin + shown.x;
  m_contentRect.width = shown.width;
  m_contentRect.height = m_contentSize.second;
  const float full = dockWidth();
  if (m_dockNode == nullptr || full <= 0.0F) {
    return;
  }
  const bool rtl = Style::rtl();
  const float dock = full * m_sidebarMix;
  if (m_sidebarGrip != nullptr) {
    m_sidebarGrip->setVisible(m_sidebarVisible && m_sidebarMix == 1.0F && !stripped());
    m_sidebarGrip->setSize(m_sidebarGrip->width(), height);
    m_sidebarGrip->setPosition((rtl ? width - dock : dock) - m_sidebarGrip->width() / 2.0F, 0.0F);
  }
  if (m_sidebarUnder != nullptr) {
    // Concave edge: the pane's corners at the sidebar round into it, as far as the sidebar is out.
    const float edge = m_sidebarUnder->width();
    const float r = std::min(edge, dock);
    m_sidebarUnder->setFrameSize(edge, height);
    m_sidebarUnder->setPosition(rtl ? width - dock - edge : dock, 0.0F);
    m_sidebarUnder->setVisible(dock > 0.0F);
    const Radii corners = rtl ? Radii{0.0F, r, r, 0.0F} : Radii{r, 0.0F, 0.0F, r};
    m_mainNode->setRadii(corners);
    m_mainNode->setClipRadii(corners);
  }
  m_dockNode->setVisible(dock > 0.0F || m_sidebarVisible);
  const float docked = m_sidebarVisible ? 1.0F : 0.0F;
  const bool sliding = m_sidebarMix != docked;
  if (!sliding && !m_sidebarSliding) {
    return;
  }
  m_sidebarSliding = sliding;
  m_bodyNode->setClipChildren(sliding);
  m_dockNode->setHitTestVisible(m_sidebarVisible);
  m_dockNode->setPosition(rtl ? width - full : 0.0F, 0.0F);
  m_dockNode->setTranslation(rtl ? full - dock : dock - full, 0.0F);
  const Pane laid = pane(width, docked);
  if (m_cardFrame != nullptr) {
    m_cardFrame->setPosition(rtl ? 0.0F : dock, 0.0F);
    m_cardFrame->showFrameSize(width - dock, height);
    m_cardFrame->showPaddingRing({.left = rtl ? m_cardGap : shown.gap, .top = m_cardGap,
                                  .right = rtl ? shown.gap : m_cardGap, .bottom = cardFoot()});
    m_mainNode->setPosition(rtl ? m_cardGap : shown.gap, m_mainNode->y());
  } else {
    m_mainNode->setPosition(shown.x, m_mainNode->y());
  }
  const PaneContent content =
      m_contentSlide ? m_contentSlide(shown.width, pane(width, 1.0F - docked).width) : PaneContent::Leading;
  showPaneWidth({.pane = m_mainNode, .holder = m_holderNode}, laid.width, shown.width, content);
  if (m_headerNode != nullptr && m_headNode == nullptr) {
    static_cast<HeaderRow*>(m_headerNode)->showWidth(shown.width);
    if (m_nativeControlsInset > 0.0F) {
      const float lead = headerLeading(dock) - headerLeading(full * docked);
      slideRow(*m_headerNode, rtl ? -lead : lead, 0.0F, m_headerTrail);
    }
  }
  if (m_paneTail != nullptr) {
    const float room = shown.width - laid.width;
    m_paneTail->setTranslation(0.0F, 0.0F);
    m_paneTail->setPosition(rtl ? 0.0F : laid.width, 0.0F);
    m_paneTail->setFrameSize(std::max(0.0F, room), m_holderNode->height());
    m_paneTail->setFill(m_mainFill.value_or(clearColorSpec()));
    m_paneTail->setVisible(room > 0.0F && m_mainFill.has_value());
  }
}

void AppWindow::refreshNavigation() {
  const std::array<const char*, 2> commands{"go.back", "go.forward"};
  for (std::size_t i = 0; i < m_navButtons.size(); ++i) {
    if (m_navButtons[i] != nullptr) {
      m_navButtons[i]->setEnabled(m_commands.isEnabled(commands[i]));
    }
  }
  if (m_sidebarButton != nullptr) {
    m_sidebarButton->setEnabled(m_commands.isEnabled("view.toggle-sidebar"));
  }
  invalidate();
}

std::unique_ptr<Node> AppWindow::buildSidebarToggle() {
  if (!m_config.sidebarToggle || !m_sidebarBuilder) {
    return nullptr;
  }
  const float s = m_uiScale;
  return ui::button({
      .out = &m_sidebarButton,
      .glyph = std::string("layout-sidebar"),
      .glyphSize = Tokens::sizeSymbol * s,
      .enabled = m_commands.isEnabled("view.toggle-sidebar"),
      .variant = ButtonVariant::Ghost,
      .tooltip = i18n::tr("desk.window.sidebar"),
      // A card caption has square-ish tools; the app header's are circles, as Back and Forward beside it.
      .radius = m_config.contentCard ? Style::scaledRadius(Tokens::radiusR8, s) : Tokens::sizeControlM * s / 2.0F,
      .width = Tokens::sizeControlM * s,
      .height = Tokens::sizeControlM * s,
      .onClick = [this] { m_commands.run("view.toggle-sidebar"); },
  });
}

void AppWindow::setUpdateReady(std::string version, std::function<void()> onRestart) {
  m_updateVersion = std::move(version);
  m_onUpdateRestart = std::move(onRestart);
  requestRebuild();
}

std::unique_ptr<Node> AppWindow::buildUpdateButton(bool folded) {
  if (!m_updateVersion) {
    return nullptr;
  }
  const float s = m_uiScale;
  const float side = Tokens::sizeControlS * s;
  // Small secondary button (rulebook 9.5): fill_2, hover and pressed fill_3; the accent_text glyph stays legible.
  const Button::ButtonStateColors idle{.bg = colorSpecFromRole(ColorRole::Fill2),
                                       .border = colorSpecFromRole(ColorRole::Stroke),
                                       .label = colorSpecFromRole(ColorRole::Label1)};
  const Button::ButtonStateColors lit{.bg = colorSpecFromRole(ColorRole::Fill3), .border = clearColorSpec(),
                                      .label = idle.label};
  const Button::ButtonPalette colors{.borderWidth = Style::borderWidth, .normal = idle, .hover = lit, .pressed = lit,
                                      .disabled = idle};
  auto button = ui::button({
      .text = folded ? std::nullopt : std::optional(i18n::tr("desk.window.update-restart")),
      .glyph = std::string("circle-arrow-down"),
      .fontSize = Tokens::typeFootnote.size * s,
      .glyphSize = Tokens::sizeSymbolInline * s,
      .controlHeight = side,
      .customPalette = colors,
      .tooltip = i18n::tr("desk.window.update-ready", "version", *m_updateVersion),
      .paddingH = folded ? 0.0F : Tokens::spaceP8 * s,
      .radius = Style::scaledRadius(Tokens::radiusR8, s),
      .width = folded ? std::optional(side) : std::nullopt,
      .onClick = [this] { m_onUpdateRestart(); },
  });
  button->setGlyphColor(colorSpecFromRole(ColorRole::AccentText));
  return button;
}

std::unique_ptr<Button> AppWindow::buildMoreButton(std::string tooltip,
                                                   std::function<void(float sceneX, float sceneY)> open) {
  const float s = m_uiScale;
  const ColorSpec clear = clearColorSpec();
  Button::ButtonPalette ib;
  ib.normal = {.bg = clear, .border = clear, .label = colorSpecFromRole(ColorRole::Label1)};
  ib.hover = {.bg = colorSpecFromRole(ColorRole::Fill1), .border = clear, .label = ib.normal.label};
  ib.pressed = {.bg = colorSpecFromRole(ColorRole::Fill2), .border = clear, .label = ib.normal.label};
  ib.disabled = ib.normal;
  Button* out = nullptr;
  auto button = ui::button({
      .out = &out,
      .variant = ButtonVariant::Ghost,
      .customPalette = ib,
      .tooltip = std::move(tooltip),
      .radius = Tokens::sizeControlM * s / 2.0F,
      .width = Tokens::sizeControlM * s,
      .height = Tokens::sizeControlM * s,
  });
  button->setOnClick([out, open = std::move(open)] {
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(out, x, y);
    open(x, y + out->height());
  });
  // The tabler "dots" glyph draws heavy points; the mockup's are small label_2 points.
  auto dots = ui::row({.align = FlexAlign::Center, .gap = kMoreDotGap * s});
  for (int i = 0; i < 3; ++i) {
    dots->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Label2), .radius = kMoreDot * s / 2.0F,
                            .width = kMoreDot * s, .height = kMoreDot * s}));
  }
  button->addChild(std::move(dots));
  return button;
}

std::unique_ptr<Node> AppWindow::buildWindowButtons() {
  const auto command = [this](const char* id) { return [this, id] { m_commands.run(id); }; };
  return std::make_unique<WindowButtons>(WindowButtons::Spec{
      .scale = m_uiScale,
      .paddingH = (kWindowButtonInset - kNavInset) * m_uiScale,
      .maximized = m_surface != nullptr && m_surface->state().maximized,
      .active = m_activated,
      .activeChanged = &m_activeChanged,
      .close = command("window.close"),
      .minimize = command("window.minimize"),
      .maximize = m_config.fixedSize ? std::function<void()>{} : command("window.maximize"),
      .maximizeOut = &m_maximizeButton,
  });
}

void AppWindow::setBars(std::optional<Bars> bars) {
  if (!bars && !m_bars) {
    return;
  }
  m_bars = std::move(bars);
  requestRebuild();
}

void AppWindow::fillLead() {
  const float inset = std::max(0.0F, m_nativeControlsInset - m_cardGap);
  const float room = dockWidth() - inset;
  m_leadNode->setPadding(0.0F, 0.0F, 0.0F, inset);
  if (auto node = m_bars->lead && room > 0.0F ? m_bars->lead(room, headerHeight()) : nullptr) {
    node->setFlexGrow(1.0F);
    m_barParts[0] = m_leadNode->addChild(std::move(node));
  }
}

float AppWindow::windowWidth() const noexcept {
  return m_surface != nullptr ? static_cast<float>(m_surface->width()) - 2.0F * static_cast<float>(m_surface->margin()) : 0.0F;
}

float AppWindow::headHeight() const noexcept {
  return m_headNode != nullptr ? m_cardGap + headerHeight() + m_toolsHeight : 0.0F;
}

float AppWindow::contentTop() const noexcept {
  const float header = m_headerNode != nullptr && m_headNode == nullptr ? headerHeight() : 0.0F;
  return headHeight() + m_cardGap + header + m_headerLineHeight;
}

void AppWindow::fillBars(Renderer& renderer, float width) {
  const auto fill = [&](Flex* into, const auto& builder, Node*& made) {
    std::unique_ptr<Node> node = builder ? builder(renderer, width) : nullptr;
    if (node == nullptr) {
      into->setMinHeight(0.0F);
      into->setMaxHeight(0.0F);
      return 0.0F;
    }
    LayoutConstraints constraints;
    constraints.setExactWidth(width);
    const float height = std::round(node->measure(renderer, constraints).height);
    into->setMinHeight(height);
    into->setMaxHeight(height);
    made = into->addChild(std::move(node));
    return height;
  };
  m_toolsHeight = fill(m_toolsNode, m_bars->tools, m_barParts[1]);
  m_footHeight = fill(m_footNode, m_bars->foot, m_barParts[2]);
}

void AppWindow::rebuildBars() {
  if (m_headNode == nullptr || !m_bars) {
    return;
  }
  if (m_panelUnder != nullptr) {
    setTitlePanel(nullptr);
  }
  updateInPlace([this](Renderer& renderer) {
    const float top = contentTop();
    const float foot = m_footHeight;
    swapPart([&] {
      auto gone = std::make_unique<Node>();
      std::size_t at = 0;
      for (Flex* part : {m_leadNode, m_toolsNode, m_footNode}) {
        if (Node* made = std::exchange(m_barParts[at++], nullptr)) {
          gone->addChild(part->removeChild(made));
        }
      }
      fillLead();
      fillBars(renderer, m_stageNode->width());
      return gone;
    });
    m_contentRect.y += contentTop() - top;
    m_contentRect.height = std::max(0.0F, m_contentRect.height - (contentTop() - top) - (m_footHeight - foot));
    m_stageNode->markLayoutDirty();
  });
}

void AppWindow::setContentCards(bool on) {
  if (on == m_contentCards) {
    return;
  }
  m_contentCards = on;
  requestRebuild();
}

void AppWindow::beginMove(std::uint32_t serial) {
  m_buttonDown = false;
  m_buttonsHeld = 0;
  m_surface->beginMove(serial);
}

float AppWindow::headerLeading(float sidebarWidth) const noexcept {
  const float left = (m_config.contentCard ? Tokens::spaceP16 : kNavInset) * m_uiScale;
  return window_header::leadingPadding(m_nativeControlsInset, sidebarWidth, left);
}

void AppWindow::updateHeaderInset(float sidebarWidth) {
  if (m_headerNode == nullptr || m_nativeControlsInset <= 0.0F) {
    return;
  }
  const float top = Tokens::componentWindowHeaderTop * m_uiScale;
  m_headerNode->setPadding(top, kNavInset * m_uiScale, 0.0F, headerLeading(sidebarWidth));
}

float AppWindow::fitHeaderLine(Renderer& renderer, float width) {
  if (m_headerNode == nullptr || m_headerLine == nullptr) {
    return 0.0F;
  }
  auto& header = static_cast<HeaderRow&>(*m_headerNode);
  const float need = headerAccessoryWidths(renderer).line;
  // Searching in the header, these make room for the accessory (applyHeaderSearchMode).
  const std::array<const Node*, 9> aside{m_navButtons[0], m_navButtons[1],  m_titleRow,
                                         m_moreButton,    m_updateButtons[0], m_updateButtons[1],
                                         m_captionSymbol, m_captionSpinner, m_captionState};
  const bool under = need > 0.0F && header.accessoryRoom(renderer, width, aside) < need;
  const bool moved = under != (header.spacer != nullptr);
  if (moved) {
    header.moveAccessory(*m_headerLine, under);
    m_headerTrail = under ? header.spacer : header.accessory;
  }
  float height = 0.0F;
  if (under) {
    const float s = m_uiScale;
    LayoutConstraints constraints;
    constraints.setExactWidth(width - m_headerLine->paddingLeft() - m_headerLine->paddingRight());
    const float content = header.accessory->measure(renderer, constraints).height;
    height = std::max(Tokens::componentWindowCaption * s, content + Tokens::spaceP4 * s);
  }
  m_headerLine->setVisible(under);
  m_headerLine->setParticipatesInLayout(under);
  m_headerLine->setMinHeight(height);
  m_headerLine->setMaxHeight(height);
  const float added = height - std::exchange(m_headerLineHeight, height);
  if (moved) {
    applyHeaderSearchMode(); // the header keeps its title and buttons while the accessory is under it
  }
  return added;
}

// The accessory takes the free room (its search grows up to its maximum, then it right-aligns).
std::unique_ptr<Node> AppWindow::takeHeaderAccessory(Flex& row) {
  auto& header = static_cast<HeaderRow&>(row);
  auto accessory = m_headerAccessory();
  accessory->setFlexGrow(1.0F);
  const auto* flex = dynamic_cast<const Flex*>(accessory.get());
  header.accessoryMin = flex != nullptr ? flex->minWidth() : 0.0F;
  m_headerTrail = header.accessory = accessory.get();
  return accessory;
}

void AppWindow::fillHeaderLead(Flex& row) {
  Flex& lead = *static_cast<HeaderRow&>(row).lead;
  auto controls = m_headerLead();
  lead.setVisible(controls != nullptr);
  lead.setParticipatesInLayout(controls != nullptr);
  if (controls != nullptr) {
    lead.addChild(std::move(controls));
  }
}

void AppWindow::wireTitleArea(InputArea& area) {
  const float s = m_uiScale;
  area.setCursorShape(CursorShape::Text);
  // A drag on the title still moves the window (the header's own drag needs an empty spot); a click edits.
  struct Press {
    bool down = false;
    bool moved = false;
    std::uint32_t serial = 0;
    float x = 0.0F;
    float y = 0.0F;
  };
  auto press = std::make_shared<Press>();
  area.setOnPress([press](const InputArea::PointerData& data) {
    if (data.button == BTN_LEFT) {
      *press = {.down = data.pressed, .moved = false, .serial = data.serial, .x = data.localX, .y = data.localY};
    }
  });
  area.setOnMotion([this, press, s](const InputArea::PointerData& data) {
    if (press->down && !press->moved && std::hypot(data.localX - press->x, data.localY - press->y) > 4.0F * s) {
      press->moved = true;
      press->down = false;
      m_buttonDown = false;
      m_buttonsHeld = 0;
      m_surface->beginMove(press->serial);
    }
  });
  area.setOnClick([this, press](const InputArea::PointerData& data) {
    if (data.button == BTN_LEFT && !press->moved && m_titleClick) {
      m_titleClick();
    }
  });
}

void AppWindow::refreshTitleSlot() {
  if (m_titleSlotArea == nullptr || m_surface == nullptr) {
    return;
  }
  if (m_titleSlot != nullptr) {
    (void)m_titleSlotArea->removeChild(std::exchange(m_titleSlot, nullptr));
  }
  m_titleSlot = m_titleSlotArea->addChild(m_titleSlotBuilder());
  m_titleSlotArea->markLayoutDirty();
  m_surface->requestLayout();
}

void AppWindow::setTitlePanel(std::unique_ptr<Node> panel, Node* under) {
  if (m_panelLayer == nullptr || m_surface == nullptr) {
    return;
  }
  while (!m_panelLayer->children().empty()) {
    (void)m_panelLayer->removeChild(m_panelLayer->children().back().get());
  }
  m_panelUnder = under;
  if (panel != nullptr) {
    m_panelLayer->addChild(std::move(panel));
  }
  m_panelLayer->markLayoutDirty();
  m_surface->requestLayout();
}

std::unique_ptr<Flex> AppWindow::buildHeader() {
  const float s = m_uiScale;
  auto header = std::make_unique<HeaderRow>();
  header->surface = m_surface.get();
  header->setDirection(FlexDirection::Horizontal);
  header->setAlign(FlexAlign::Center);
  header->setGap(kHeaderGap * s);
  // A card's header is its caption: 0 8 0 16 (split mockup .cap); window buttons on the left take the 8 there.
  const float top = Tokens::componentWindowHeaderTop * s;
  const float left = m_config.contentCard && !Style::windowButtonsLeft() ? Tokens::spaceP16 : kNavInset;
  header->setPadding(top, kNavInset * s, 0.0F, left * s);
  header->setFillWidth(true);
  header->setMinHeight(headerHeight());
  header->setMaxHeight(headerHeight());
  m_buildingHeader = true;
  const bool buttonsLeft = Style::windowButtonsLeft();
  if (m_nativeControlsInset <= 0.0F && buttonsLeft) {
    header->addChild(buildWindowButtons());
  }
  if (!m_config.contentCard) {
    if (auto toggle = buildSidebarToggle()) {
      header->addChild(std::move(toggle));
    }
  }
  if (m_config.navigation) {
    std::size_t slot = 0;
    // Mockup .ib: 32 circles, label_1, disabled label_3.
    const ColorSpec clear = clearColorSpec();
    Button::ButtonPalette nav;
    nav.normal = {.bg = clear, .border = clear, .label = colorSpecFromRole(ColorRole::Label1)};
    nav.hover = {.bg = colorSpecFromRole(ColorRole::Fill1), .border = clear, .label = nav.normal.label};
    nav.pressed = {.bg = colorSpecFromRole(ColorRole::Fill2), .border = clear, .label = nav.normal.label};
    nav.disabled = {.bg = clear, .border = clear, .label = colorSpecFromRole(ColorRole::Label3)};
    for (const auto& [glyph, command] : {std::pair{"chevron-left", "go.back"}, std::pair{"chevron-right", "go.forward"}}) {
      header->addChild(ui::button({
          .out = &m_navButtons[slot++],
          .glyph = std::string(glyph),
          // A thin chevron reads small at 16 next to the toolbar symbols: back and forward use the large symbol.
          .glyphSize = Tokens::sizeSymbolL * s,
          .enabled = m_commands.isEnabled(command),
          .variant = ButtonVariant::Ghost,
          .customPalette = nav,
          .radius = Tokens::sizeControlM * s / 2.0F,
          .width = Tokens::sizeControlM * s,
          .height = Tokens::sizeControlM * s,
          .onClick = [this, id = std::string(command)] { m_commands.run(id); },
      }));
    }
  }
  // A strip opens by itself: under the bars the files need the room more.
  if (m_config.contentCard && !(m_bars && !m_contentCards && stripped())) {
    if (auto toggle = buildSidebarToggle()) {
      header->addChild(std::move(toggle));
    }
  }
  if (m_headerLead) {
    header->addChild(ui::row({.out = &header->lead, .align = FlexAlign::Center}));
    fillHeaderLead(*header);
  }
  const auto& titleType = m_config.contentCard ? Tokens::typeHeadline : Tokens::typeTitle3;
  auto title = ui::row({.align = FlexAlign::Center, .clipChildren = true});
  header->titleRow = title.get();
  m_titleRow = title.get();
  const float inset = header->children().empty() ? std::max(0.0F, m_titleInset - left) : 0.0F;
  title->setPadding(0.0F, 0.0F, 0.0F, (m_config.navigation ? kTitleExtra : inset) * s);
  std::unique_ptr<Node> slot = m_titleSlotBuilder ? m_titleSlotBuilder() : nullptr;
  if (slot != nullptr) {
    header->slot = &m_titleSlot;
  } else {
    title->addChild(ui::label({
        .out = &m_titleLabel,
        .text = m_config.title,
        .fontSize = titleType.size * s,
        .fontWeight = FontWeight::SemiBold,
        .color = colorSpecFromRole(ColorRole::Label1),
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
    }));
    m_titleLabel->setLineHeight(titleType.line * s);
    header->title = m_titleLabel;
  }
  header->titleMin = 96.0F * s;
  if (slot != nullptr) {
    auto area = std::make_unique<TitleSlotArea>();
    wireTitleArea(*area);
    if (!m_titleClick) {
      area->setCursorShape(CursorShape::Default);
    }
    area->setFlexGrow(1.0F);
    m_titleSlot = area->addChild(std::move(slot));
    m_titleSlotArea = title->addChild(std::move(area));
  } else if (m_titleClick) {
    auto area = ui::inputArea({.participatesInLayout = false});
    wireTitleArea(*area);
    header->titleArea = area.get();
    title->addChild(std::move(area));
  }
  // A card caption: status symbol, title, state footnote (split mockup .cap); siblings, so fit() measures them.
  if (m_config.contentCard) {
    header->addChild(ui::glyph({.out = &m_captionSymbol, .glyphSize = Tokens::sizeSymbol * s}));
    header->addChild(ui::spinner({.out = &m_captionSpinner, .color = colorSpecFromRole(ColorRole::Label2),
                                  .spinnerSize = Tokens::sizeSymbol * s, .visible = false, .participatesInLayout = false}));
  }
  header->addChild(std::move(title));
  if (m_config.contentCard) {
    header->addChild(ui::label({
        .out = &m_captionState,
        .fontSize = Tokens::typeFootnote.size * s,
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
    }));
    m_captionState->setLineHeight(Tokens::typeFootnote.line * s);
  }
  applyCaption();
  if (m_headerAccessory) {
    header->accessoryWidths = m_headerAccessoryWidths;
    header->addChild(takeHeaderAccessory(*header));
  } else {
    m_headerTrail = header->addChild(ui::row({.flexGrow = 1.0F}));
  }
  m_updateButtons[0] = m_updateButtons[1] = nullptr;
  if (auto update = buildUpdateButton(false)) {
    header->update = m_updateButtons[0] = header->addChild(std::move(update));
    header->updateFolded = m_updateButtons[1] = header->addChild(buildUpdateButton(true));
    header->updateFolded->setVisible(false);
  }
  m_moreButton = nullptr;
  if (m_config.moreMenu) {
    auto more = buildMoreButton(i18n::tr("desk.window.more"), [this](float, float) { openMoreMenu(); });
    m_moreButton = more.get();
    header->yields = m_config.moreMenuYields ? m_moreButton : nullptr;
    header->addChild(std::move(more));
  }

  if (m_config.contentCard && m_captionMenu) {
    header->addChild(buildMoreButton(i18n::tr("desk.window.session-menu"), m_captionMenu));
  }
  if (m_nativeControlsInset <= 0.0F && !buttonsLeft) {
    header->addChild(buildWindowButtons());
  }
  m_buildingHeader = false;
  applyHeaderSearchMode();
  return header;
}

void AppWindow::setHeaderSearchMode(bool on) {
  m_headerSearch = on;
  // While the header builds, its old nodes are gone and the new ones not all made: buildHeader applies the mode.
  if (m_root != nullptr && !m_buildingHeader) {
    applyHeaderSearchMode();
    invalidate();
  }
}

void AppWindow::applyHeaderSearchMode() {
  const bool aside = searchTakesHeader();
  for (Node* node : {static_cast<Node*>(m_navButtons[0]), static_cast<Node*>(m_navButtons[1]), static_cast<Node*>(m_titleRow),
                     static_cast<Node*>(m_moreButton)}) {
    if (node != nullptr) {
      node->setVisible(!aside);
      node->setParticipatesInLayout(!aside);
    }
  }
  // Out of the row while searching; fit() picks the labelled button or the fold again after it.
  for (Node* node : m_updateButtons) {
    if (node != nullptr) {
      node->setParticipatesInLayout(!aside);
      if (aside) {
        node->setVisible(false);
      }
    }
  }
  applyCaption();
}

void AppWindow::setCaption(Caption caption) {
  if (caption == m_caption) {
    return;
  }
  m_caption = std::move(caption);
  applyCaption();
  invalidate();
}

void AppWindow::applyCaption() {
  const ColorSpec ink = colorSpecFromRole(m_caption.danger ? ColorRole::DangerText : ColorRole::Label2);
  if (m_captionSymbol != nullptr) {
    const bool shown = !searchTakesHeader() && !m_caption.spinning && GlyphRegistry::contains(m_caption.symbol);
    if (shown) {
      m_captionSymbol->setGlyph(m_caption.symbol);
    }
    m_captionSymbol->setColor(ink);
    m_captionSymbol->setVisible(shown);
    m_captionSymbol->setParticipatesInLayout(shown);
  }
  if (m_captionSpinner != nullptr) {
    const bool shown = !searchTakesHeader() && m_caption.spinning;
    m_captionSpinner->setVisible(shown);
    m_captionSpinner->setParticipatesInLayout(shown);
    if (shown != m_captionSpinner->spinning()) {
      shown ? m_captionSpinner->start() : m_captionSpinner->stop();
    }
  }
  if (m_captionState != nullptr) {
    const bool shown = !searchTakesHeader() && !m_caption.state.empty();
    m_captionState->setText(m_caption.state);
    m_captionState->setColor(ink);
    m_captionState->setVisible(shown);
    m_captionState->setParticipatesInLayout(shown);
  }
}

void AppWindow::buildScene(Renderer& renderer, float width, float height) {
  m_builtSize = {width, height};
  // A rebuild runs inside a frame: each part's cost is logged so a slow one shows by name.
  const auto since = [](std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
  };
  const auto buildStart = std::chrono::steady_clock::now();
  double contentMs = 0.0;
  applyScene(m_sceneSource ? m_sceneSource() : std::nullopt);
  double sidebarMs = 0.0;
  double sheetMs = 0.0;
  double headerMs = 0.0;
  double layoutMs = 0.0;
  double hookMs = 0.0;
  // Only a keyed control gets focus back: an index can point at a different control after the rebuild.
  InputDispatcher::TabFocusSnapshot focus = m_input.captureTabFocus();
  focus.index.reset();
  m_input.setSceneRoot(nullptr);
  // The new root can reuse the old one's address; the surface must see it as new to hook its invalidation.
  m_surface->setSceneRoot(nullptr);
  m_titleLabel = nullptr;
  m_titleRow = nullptr;
  m_titleSlot = nullptr;
  m_titleSlotArea = nullptr;
  m_captionSymbol = nullptr;
  m_captionSpinner = nullptr;
  m_captionState = nullptr;
  m_maximizeButton = nullptr;
  m_navButtons = {};
  m_sidebarButton = nullptr;
  m_floatingSidebar = nullptr;
  m_floatingCard = nullptr;
  m_dockNode = nullptr;
  m_strip = nullptr;
  m_sidebarNode = nullptr;
  m_sidebarList = nullptr;
  m_sidebarGrip = nullptr;
  m_bodyNode = m_stageNode = m_headNode = m_headPlane = m_leadNode = m_toolsNode = m_footNode = nullptr;
  m_mainNode = nullptr;
  m_headerNode = nullptr;
  m_headerLine = nullptr;
  m_headerLineHeight = 0.0F;
  m_headerTrail = nullptr;
  m_holderNode = nullptr;
  m_paneTail = nullptr;
  m_sidebarUnder = nullptr;
  m_cardFrame = nullptr;
  const auto teardownStart = std::chrono::steady_clock::now();
  m_root.reset();
  m_overlay = nullptr;
  m_panelLayer = nullptr;
  m_paletteLayer = nullptr;
  m_ghost = nullptr;
  m_sheetsLeaving.clear();
  const double teardownMs = since(teardownStart);
  m_root = ui::node({});
  m_root->setSize(width, height);
  m_root->setAnimationManager(&m_animations);
  // The scene covers the surface; the window body sits inside the transparent resize margin.
  const auto margin = static_cast<float>(m_surface->margin());
  width -= 2.0F * margin;
  height -= 2.0F * margin;

  // Responsive (user, 2026-11-08): narrow windows show the sidebar as an icon rail.
  const float sidebarWidth = dockWidth();
  const float dock = m_sidebarVisible ? sidebarWidth : 0.0F;
  const bool card = m_config.contentCard && !m_config.transparentContent;
  m_cardGap = card ? Tokens::componentWindowCardGap * m_uiScale : 0.0F;
  const Pane place = pane(width, m_sidebarVisible ? 1.0F : 0.0F);
  const float mainWidth = place.width;
  m_contentSize.first = mainWidth; // what the app builds for the header may depend on it
  auto main = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
  const bool header = m_config.header && !m_contentCards && (m_config.headerWhenFullscreen || !fullscreen());
  auto stage = ui::column({.out = &m_stageNode, .align = FlexAlign::Stretch, .width = width, .height = height});
  m_toolsHeight = m_footHeight = 0.0F;
  m_barParts = {};
  const bool wide = header && card && m_bars.has_value();
  const bool native = header && !fullscreen() && !m_config.fixedSize && m_config.parentWindow.empty();
  m_nativeControlsInset = m_surface->setNativeWindowControls(
      native ? headerHeight() + Tokens::componentWindowHeaderTop * m_uiScale + 2.0F * m_cardGap : 0.0F);
  if (header) {
    const auto headerStart = std::chrono::steady_clock::now();
    auto bar = buildHeader();
    headerMs = since(headerStart);
    if (m_config.transparentContent) {
      bar->setFill(colorSpecFromRole(ColorRole::SolidRegular));
    }
    if (wide) {
      // The same place as in the card, so nothing of it moves when the band comes or goes.
      auto lead = ui::row({.out = &m_leadNode, .align = FlexAlign::Center, .minWidth = sidebarWidth, .maxWidth = sidebarWidth});
      fillLead();
      bar->setFlexGrow(1.0F);
      auto line = ui::row({.align = FlexAlign::Center, .minHeight = headerHeight(), .maxHeight = headerHeight()});
      line->setPadding(0.0F, m_cardGap, 0.0F, sidebarWidth > 0.0F ? 0.0F : m_cardGap);
      line->addChild(std::move(lead));
      m_headerNode = static_cast<Flex*>(line->addChild(std::move(bar)));
      // The plane of the card, and under it that of the window, as the card has it.
      auto plane = ui::column({.out = &m_headPlane, .align = FlexAlign::Stretch});
      plane->setPadding(m_cardGap, 0.0F, 0.0F, 0.0F);
      plane->addChild(std::move(line));
      plane->addChild(ui::column({.out = &m_toolsNode, .align = FlexAlign::Stretch}));
      auto head = ui::column({.out = &m_headNode, .align = FlexAlign::Stretch});
      head->addChild(std::move(plane));
      stage->addChild(std::move(head));
    } else {
      m_headerNode = static_cast<Flex*>(main->addChild(std::move(bar)));
      updateHeaderInset(dock);
    }
    if (m_headerAccessory && !wide) {
      auto line = ui::row({.out = &m_headerLine, .align = FlexAlign::Center, .paddingH = kNavInset * m_uiScale,
                           .visible = false, .participatesInLayout = false});
      if (m_config.transparentContent) {
        line->setFill(colorSpecFromRole(ColorRole::SolidRegular));
      }
      main->addChild(std::move(line));
      // Before the content builds: it takes the height the line leaves.
      (void)fitHeaderLine(renderer, mainWidth);
    }
  }
  // Glass has no concave edge: a sidebar-tint strip under the translucent main pane would stack two tints.
  // A scene shows through both panes, so a strip under the main corners would show as a darker band.
  const bool concave = !card && sidebarWidth > 0.0F && !m_config.transparentContent && m_config.material == Material::Solid && !m_scene;
  const bool squareState = m_surface->state().maximized || m_surface->state().fullscreen;
  const float edgeRadius = m_frameRadius && !(squareState && *m_frameRadius == 0)
                               ? static_cast<float>(*m_frameRadius)
                               : Style::scaledRadius(Tokens::componentWindowRadius, m_uiScale);
  const ColorSpec glassFill = Style::windowGlassFill(m_config.glassAlpha);
  if (m_scene && m_sceneMeasured != m_scene) {
    measureScene();
  }
  const auto sceneFill = [this, &glassFill](float alpha) {
    Color tint = m_scene->surface;
    tint.a = alpha;
    ColorSpec spec = fixedColorSpec(tint);
    spec.dense = glassFill.dense;
    return spec;
  };
  if (!m_scene && !m_config.transparentContent && !m_contentCards) {
    main->setFill(glassContent() ? glassFill : m_mainFill.value_or(colorSpecFromRole(ColorRole::SolidRegular)));
  }
  m_mainNode = main.get();
  if (wide && !m_scene) {
    m_headPlane->setFill(glassContent() ? glassFill : m_mainFill.value_or(colorSpecFromRole(ColorRole::SolidRegular)));
  }
  applyMainFill();
  applySceneFills();
  if (card && !m_contentCards) {
    const float r = cardRadius();
    main->setRadii(Radii{r, r, r, r});
    main->setClipRadii(Radii{r, r, r, r});
    // Over the card: the content fills its whole rect and would cover a border of the card itself.
    main->setCover(ui::box({.fill = clearColorSpec(), .border = colorSpecFromRole(ColorRole::Stroke),
                            .borderWidth = 0.5F * m_uiScale, .radius = r,
                            .configure = [](Box& edge) { edge.setHitTestVisible(false); }}));
  }
  auto foot = ui::column({.out = &m_footNode, .align = FlexAlign::Stretch});
  if (wide) {
    fillBars(renderer, width);
  } else {
    m_footNode = nullptr;
    foot.reset();
  }
  const float contentHeight = std::max(0.0F, height - contentTop() - m_footHeight - cardFoot());
  m_contentRect = {.x = margin + place.x, .y = margin + contentTop(), .width = mainWidth, .height = contentHeight};
  m_contentSize = {mainWidth, contentHeight};
  auto partStart = std::chrono::steady_clock::now();
  std::unique_ptr<Node> content = m_builder ? m_builder(renderer, mainWidth, contentHeight) : ui::node({});
  contentMs = since(partStart);
  auto holder = ui::column({.out = &m_holderNode, .align = FlexAlign::Stretch, .clipChildren = true, .flexGrow = 1.0F});
  holder->addChild(std::move(content));
  if (glassContent() && !m_scene && !m_config.transparentContent && !m_contentCards) {
    // Glass content draws its own plane: this strip draws it where a sliding pane is wider than the content.
    holder->addChild(ui::box({.out = &m_paneTail, .visible = false, .participatesInLayout = false}));
  }
  main->addChild(std::move(holder));

  const float windowHeight = std::exchange(height, bodyHeight(height));
  auto body = ui::row({.out = &m_bodyNode, .align = FlexAlign::Stretch, .width = width, .height = height, .flexGrow = 1.0F});
  body->setPaletteTone(chromeTone());
  const ColorSpec sideGlass = sidebarGlass(glassFill);
  if (sidebarWidth > 0.0F) {
    const ColorSpec sidebarFill = m_scene ? sceneFill(m_sceneTextTint)
                                  : glassSidebar() ? sideGlass : colorSpecFromRole(ColorRole::SolidThin);
    auto sidebar = ui::row({.out = &m_dockNode, .align = FlexAlign::Stretch, .minWidth = sidebarWidth,
                            .maxWidth = sidebarWidth, .clipChildren = true, .width = sidebarWidth, .height = height});
    sidebar->setPadding(dockTop(), 0.0F, dockBottom(), 0.0F);
    sidebar->setFill(sidebarFill);
    partStart = std::chrono::steady_clock::now();
    if (m_sidebarFloating) {
      auto strip = std::make_unique<SidebarStrip>(m_uiScale, [this](std::size_t i) {
        const bool again = m_floatingSidebarPinned && m_sections().selected == i;
        chooseSection(i);
        if (again) {
          closeSidebarOverlay();
        } else {
          revealSidebar();
        }
      });
      strip->setFlexGrow(1.0F);
      (void)strip->show(m_sections());
      m_strip = static_cast<SidebarStrip*>(sidebar->addChild(std::move(strip)));
    } else if (!unfolded()) {
      m_sidebarNode = m_dockNode;
      sidebar->addChild(buildSidebarList(renderer, sidebarWidth, std::max(0.0F, height - dockTop() - dockBottom())));
    }
    sidebarMs = since(partStart);
    // Built while hidden so the app's handles to its rows stay valid.
    sidebar->setVisible(m_sidebarVisible);
    sidebar->setParticipatesInLayout(m_sidebarVisible);
    body->addChild(std::move(sidebar));
    if (concave) {
      // The sidebar tint continues under the main pane, so its rounded corners show the sidebar, not the wallpaper.
      body->addChild(ui::box({.out = &m_sidebarUnder, .fill = sidebarFill, .width = edgeRadius, .height = height,
                              .participatesInLayout = false}));
    }
  }
  if (card) {
    // The material under the card is the sidebar's, so the window reads as one surface with the card on it.
    auto frame = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
    frame->setPadding(m_cardGap, m_cardGap, cardFoot(), place.gap);
    frame->setFill(m_scene ? sceneFill(m_sceneTextTint)
                           : glassSidebar() ? sideGlass : colorSpecFromRole(ColorRole::SolidThin));
    if (m_scene) {
      const float r = cardRadius();
      frame->setFillPaddingRing(Radii{r, r, r, r});
    }
    m_cardFrame = frame.get();
    frame->addChild(std::move(main));
    body->addChild(std::move(frame));
  } else {
    body->addChild(std::move(main));
  }
  if (m_config.sidebarResizable && sidebarWidth > 0.0F && !m_sidebarFloating) {
    buildSidebarGrip();
  }
  if (wide) {
    const ColorSpec side = m_scene ? sceneFill(m_sceneTextTint) : glassSidebar() ? sideGlass : colorSpecFromRole(ColorRole::SolidThin);
    m_headNode->setFill(side);
    foot->setFill(side);
  }
  stage->addChild(std::move(body));
  if (foot != nullptr) {
    stage->addChild(std::move(foot));
  }
  stage->setPaletteTone(chromeTone());
  stage->setSize(width, windowHeight);
  stage->setPosition(margin, margin);
  const auto layoutStart = std::chrono::steady_clock::now();
  stage->layout(renderer);
  layoutMs = since(layoutStart);
  showSidebar();
  syncSceneLayer(width, windowHeight, margin, frameRadius());
  m_root->addChild(std::move(stage));
  if (m_sidebarBuilder && (m_sidebarFloating || unfolded())) {
    attachFloatingSidebar(renderer, height, margin);
  }
  height = windowHeight;
  if (m_titleSlotBuilder) {
    // Above the content, below sheets and drag overlays; empty until the owner shows a panel.
    auto layer = std::make_unique<TitlePanelLayer>();
    layer->slot = &m_titleSlot;
    layer->under = &m_panelUnder;
    m_panelUnder = nullptr;
    layer->gap = Tokens::spaceP4 * m_uiScale;
    layer->minWidth = 320.0F * m_uiScale;
    layer->setPosition(margin, margin);
    layer->setSize(width, height);
    m_panelLayer = m_root->addChild(std::move(layer));
  }
  if (m_palette != nullptr) {
    attachCommandPalette(renderer);
  }
  m_sheetCard = nullptr;
  m_sheetShade = nullptr;
  m_sheetScrim = nullptr;
  m_sheetAttach = false;
  m_sheetDetach = false;
  if (m_sheetBuilder) {
    partStart = std::chrono::steady_clock::now();
    attachSheet(renderer, width, height, margin);
    sheetMs = since(partStart);
  }
  auto overlay = std::make_unique<Node>();
  overlay->setHitTestVisible(false);
  overlay->setPosition(margin, margin);
  m_overlay = m_root->addChild(std::move(overlay));

  if (m_select == nullptr) {
    m_select = std::make_unique<WindowSelectPopup>(
        m_loop.display(), m_loop.renderContext(),
        [this] { return m_surface != nullptr ? static_cast<int>(m_surface->margin()) : 0; },
        [this](WindowSelectPopup& popup) {
          popup.setParent(m_surface.get(), m_loop.display().outputForSurface(*m_surface));
        },
        [this] { updateFloatingSidebar(); });
  }
  m_root->setPopupContext(m_select.get());
  m_input.setSceneRoot(m_root.get());
  if (m_input.focusedArea() == nullptr)
    m_input.restoreTabFocus(std::move(focus));
  if (m_palette != nullptr && !m_sheetBuilder) {
    m_input.setFocus(m_palette->focusArea());
  }
  focusSheetDefault();
  m_surface->setSceneRoot(m_root.get());
  if (m_onLayout) {
    const auto hookStart = std::chrono::steady_clock::now();
    m_onLayout();
    hookMs = since(hookStart);
  }
  kLog.debug("rebuild {:.1f} ms (teardown {:.1f}, content {:.1f}, sidebar {:.1f}, sheet {:.1f}, header {:.1f}, layout {:.1f}, "
             "on-layout {:.1f})",
             since(buildStart), teardownMs, contentMs, sidebarMs, sheetMs, headerMs, layoutMs, hookMs);
}

std::uint32_t AppWindow::resizeEdgesAt(float x, float y) const {
  // The margin is the band; maximized and fullscreen windows have none.
  const auto band = static_cast<float>(m_surface->margin());
  if (band <= 0.0F) {
    return 0;
  }
  const auto w = static_cast<float>(m_surface->width());
  const auto h = static_cast<float>(m_surface->height());
  const float corner = kResizeCorner * m_uiScale;
  const bool left = x < band;
  const bool right = x >= w - band;
  const bool top = y < band;
  const bool bottom = y >= h - band;
  // Corners are 16 x 16 even where the edge band is 8 deep.
  const bool nearLeft = x < corner;
  const bool nearRight = x >= w - corner;
  const bool nearTop = y < corner;
  const bool nearBottom = y >= h - corner;
  std::uint32_t edges = 0;
  if (top || ((left || right) && nearTop)) {
    edges |= ResizeEdge::Top;
  } else if (bottom || ((left || right) && nearBottom)) {
    edges |= ResizeEdge::Bottom;
  }
  if (left || ((top || bottom) && nearLeft)) {
    edges |= ResizeEdge::Left;
  } else if (right || ((top || bottom) && nearRight)) {
    edges |= ResizeEdge::Right;
  }
  return edges;
}

void AppWindow::onAxisStop() {
  if (isOpen()) {
    invalidate();
  }
}

void AppWindow::onPointerEvent(const PointerEvent& event) {
  if (!isOpen()) {
    return;
  }
  noteSceneActivity();
  if (sidebarOverlays()) {
    const bool onWindow = event.surface == nullptr || event.surface == m_surface.get();
    if (!onWindow || event.type == PointerEvent::Type::Leave || event.touch) {
      m_sidebarPointer.reset();
    } else if (event.type == PointerEvent::Type::Enter || event.type == PointerEvent::Type::Motion ||
               event.type == PointerEvent::Type::Button) {
      m_sidebarPointer = {static_cast<float>(event.sx), static_cast<float>(event.sy)};
    }
  }
  pressBesideSidebar(event);
  dispatchPointerEvent(event);
  // A popup or resize grab can consume the event before the ordinary dispatch path reaches its end.
  updateFloatingSidebar();
}

void AppWindow::dispatchPointerEvent(const PointerEvent& event) {
  if (event.type == PointerEvent::Type::Button || event.type == PointerEvent::Type::Axis) {
    m_surface->land();
  }
  if (event.type == PointerEvent::Type::Button) {
    // Counted before any popup takes the event, as a release often lands on a popover opened by the press. Counted,
    // not the last event: left held + right pressed and released is still a held button.
    m_buttonsHeld = std::max(0, m_buttonsHeld + (event.pressed ? 1 : -1));
    m_buttonDown = m_buttonsHeld > 0;
    if (event.pressed) {
      TooltipManager::instance().onHoverChange(nullptr, nullptr, OutputId::None);
    }
    if (!event.pressed && (m_rebuild || m_sheetAttach || m_sheetDetach)) {
      m_surface->requestLayout();
    }
  }
  if (m_popover != nullptr && m_popover->isOpen()) {
    if (m_popover->onPointerEvent(event)) {
      return;
    }
    // The compositor dismisses the grab only for presses outside this client. Consuming the press keeps its release
    // from clicking the anchor, which would open the popover again.
    if (event.type == PointerEvent::Type::Button && event.pressed && event.surface == m_surface.get()) {
      m_popover->close();
      return;
    }
  }
  if (m_select != nullptr && m_select->isSelectDropdownOpen()) {
    if (m_select->onPointerEvent(event)) {
      return;
    }
    if (event.type == PointerEvent::Type::Button && event.pressed) {
      m_select->closeSelectDropdown();
    }
  }
  if (m_menu != nullptr && m_menu->isOpen()) {
    if (m_menu->onPointerEvent(event)) {
      return;
    }
    if (event.type == PointerEvent::Type::Button && event.pressed) {
      m_menu->close();
    }
  }
  if (event.surface != nullptr && event.surface != m_surface.get()) {
    return;
  }
  const auto x = static_cast<float>(event.sx);
  const auto y = static_cast<float>(event.sy);
  // A held button keeps its motion in the scene (the pressed area's drag), also past the window edge.
  const std::uint32_t edges = event.type == PointerEvent::Type::Motion && m_buttonsHeld > 0 ? 0 : resizeEdgesAt(x, y);
  if (event.type == PointerEvent::Type::Button || event.type == PointerEvent::Type::Enter) {
    kLog.debug("pointer {} at {:.0f},{:.0f} of {}x{}, edges {}", event.type == PointerEvent::Type::Enter ? "enter" : "button",
               x, y, m_surface->windowWidth(), m_surface->windowHeight(), edges);
  }
  if (edges != 0 && (event.type == PointerEvent::Type::Enter || event.type == PointerEvent::Type::Motion)) {
    m_input.pointerLeave();
    m_loop.display().setCursorShape(event.serial, std::to_underlying(cursorForEdges(edges)));
    m_inResizeBand = true;
    return;
  }
  if (edges != 0 && event.type == PointerEvent::Type::Button && event.pressed && event.button == BTN_LEFT) {
    m_buttonDown = false;
    m_buttonsHeld = 0;
    m_surface->beginResize(event.serial, edges);
    return;
  }
  if (m_inResizeBand && event.type == PointerEvent::Type::Motion) {
    m_inResizeBand = false;
    m_pointerInside = true; // an Enter in the band stopped there
    m_loop.display().setCursorShape(event.serial, std::to_underlying(CursorShape::Default));
    m_input.pointerEnter(x, y, event.serial);
  }
  switch (event.type) {
  case PointerEvent::Type::Enter:
    m_pointerInside = true;
    m_input.pointerEnter(x, y, event.serial);
    // After a drag the pointer comes back with no release event: a rebuild held for the press runs now.
    m_buttonDown = false;
    m_buttonsHeld = 0;
    if (m_rebuild || m_sheetAttach || m_sheetDetach) {
      m_surface->requestLayout();
    }
    break;
  case PointerEvent::Type::Leave:
    m_pointerInside = false;
    m_input.pointerLeave();
    // A held button keeps the pointer here (implicit grab): a leave means a grab took it, and its release never comes.
    m_buttonDown = false;
    m_buttonsHeld = 0;
    break;
  case PointerEvent::Type::Motion:
    m_input.pointerMotion(x, y, event.serial);
    break;
  case PointerEvent::Type::Button: {
    if (m_config.navigation && !hasSheet() &&
        (event.button == BTN_SIDE || event.button == BTN_EXTRA || event.button == BTN_BACK || event.button == BTN_FORWARD)) {
      // Mouse back / forward buttons, as in every browser and file manager.
      const char* command = event.button == BTN_SIDE || event.button == BTN_BACK ? "go.back" : "go.forward";
      if (event.pressed && m_commands.isEnabled(command)) {
        m_commands.run(command);
      }
      break;
    }
    m_input.pointerMotion(x, y, event.serial);
    const float windowY = y - static_cast<float>(m_surface->margin());
    // Content cards start below a card gap; their captions are the header band.
    const float band = headerHeight() + (m_contentCards ? m_cardGap : 0.0F);
    const bool inHeader = windowY >= 0.0F && windowY < band && m_input.hoveredArea() == nullptr;
    if (event.pressed && inHeader && event.button == BTN_LEFT) {
      m_buttonDown = false;
      m_buttonsHeld = 0;
      m_surface->beginMove(event.serial);
    } else if (event.pressed && inHeader && event.button == BTN_RIGHT) {
      m_buttonDown = false;
      m_buttonsHeld = 0;
      // The point counts from the window, not from the shadow around it.
      const auto margin = static_cast<std::int32_t>(m_surface->margin());
      m_surface->showWindowMenu(event.serial, static_cast<std::int32_t>(x) - margin, static_cast<std::int32_t>(y) - margin);
    } else {
      m_input.pointerButton(x, y, event.button, event.pressed, event.serial, event.time, event.touch);
    }
    break;
  }
  case PointerEvent::Type::Axis:
    if (m_pointerInside) {
      m_input.pointerAxis(
          x, y, event.axis, event.axisSource, event.axisValue, event.axisDiscrete, event.axisValue120, event.axisLines
      );
    }
    break;
  }
  invalidate();
}

void AppWindow::onPinchEvent(const PinchEvent& event) {
  if (!isOpen() || (m_menu != nullptr && m_menu->isOpen()) || (m_popover != nullptr && m_popover->isOpen())) {
    return;
  }
  const auto phase = event.phase == PinchEvent::Phase::Begin  ? InputArea::PinchData::Phase::Begin
                     : event.phase == PinchEvent::Phase::End ? InputArea::PinchData::Phase::End
                                                              : InputArea::PinchData::Phase::Update;
  m_input.pointerPinch(static_cast<float>(event.sx), static_cast<float>(event.sy),
                       {.phase = phase, .scale = event.scale, .dx = event.dx, .dy = event.dy, .cancelled = event.cancelled});
  invalidate();
}

bool AppWindow::requestSize(std::uint32_t width, std::uint32_t height) {
  if (m_surface == nullptr) {
    return false;
  }
  if (m_config.fixedSize) {
    // setUiScale() scales the size the window has now, not the one it opened with.
    m_config.width = width;
    m_config.height = height;
  }
  if (m_surface->requestWindowSize(scaled(width), scaled(height))) {
    return true;
  }
  // The compositor sizes this window: a larger minimum makes it grow (it stays the floor afterwards).
  m_minimum = {width, height};
  m_surface->setMinSize(scaled(width), scaled(height));
  m_surface->requestRedraw();
  return false;
}

std::uint32_t AppWindow::scaled(std::uint32_t logical) const noexcept {
  return static_cast<std::uint32_t>(std::lround(static_cast<float>(logical) * m_uiScale));
}

void AppWindow::setUiScale(float scale) {
  if (scale == m_uiScale) {
    return;
  }
  m_uiScale = scale;
  if (m_surface == nullptr) {
    return;
  }
  if (!m_config.fixedSize) {
    m_surface->setMinSize(scaled(m_minimum.width), scaled(m_minimum.height));
    return;
  }
  const std::uint32_t width = scaled(m_config.width);
  const std::uint32_t height = scaled(m_config.height);
  // Both limits go before the new size: they take effect together with the next commit.
  m_surface->setMinSize(width, height);
  m_surface->setMaxSize(width, height);
  (void)m_surface->requestWindowSize(width, height);
}

bool AppWindow::borrowShape(float aspect) {
  if (m_surface == nullptr || !(aspect > 0.0F) || !std::isfinite(aspect)) {
    return false;
  }
  const ToplevelState& st = m_surface->state();
  const Size now{m_surface->windowWidth(), m_surface->windowHeight()};
  if (st.maximized || st.fullscreen || now.width == 0 || now.height == 0 || (m_borrowed && now != m_borrowed->shown)) {
    return false;
  }
  const Size own = m_borrowed ? m_borrowed->own : now;
  const auto across = static_cast<float>(own.width);
  const auto down = static_cast<float>(own.height);
  const float width = std::max(std::min(across, down * aspect), std::min(across, static_cast<float>(m_config.minWidth) * m_uiScale));
  const float height = std::max(std::min(down, width / aspect), std::min(down, static_cast<float>(m_config.minHeight) * m_uiScale));
  const Size shape{static_cast<std::uint32_t>(std::lround(width)), static_cast<std::uint32_t>(std::lround(height))};
  const auto before = std::exchange(m_borrowed, BorrowedSize{.own = own, .shown = shape});
  m_sizeDue = false;
  if (shape != now && !m_surface->requestWindowSize(shape.width, shape.height)) {
    m_borrowed = before;
    return false;
  }
  return true;
}

void AppWindow::returnSize() {
  if (!m_borrowed || m_surface == nullptr) {
    return;
  }
  const ToplevelState& st = m_surface->state();
  if (st.maximized || st.fullscreen) {
    m_sizeDue = true;
    return;
  }
  m_sizeDue = false;
  const BorrowedSize borrowed = *std::exchange(m_borrowed, std::nullopt);
  if (borrowed.shown != borrowed.own && borrowed.shown == Size{m_surface->windowWidth(), m_surface->windowHeight()}) {
    (void)m_surface->requestWindowSize(borrowed.own.width, borrowed.own.height);
  }
}

void AppWindow::setStateKey(std::string stateKey) {
  saveGeometry();
  m_config.stateKey = std::move(stateKey);
}

void AppWindow::setSidebarFloating(bool floating) {
  if (m_sidebarFloating == floating) {
    return;
  }
  foldSidebar();
  m_compact = false;
  m_sidebarFloating = floating;
  // The pin belongs to a sidebar that floats by choice, not to one that a narrow window put over the content.
  m_floatingSidebarPinned = floating && !m_sections && m_state.get<bool>(key("sidebar_pinned"), false);
  m_floatingSidebarShown = m_floatingSidebarPinned;
  m_panelMix = m_floatingSidebarShown ? 1.0F : 0.0F;
  requestRebuild();
}

void AppWindow::foldSidebar() {
  m_floatingSidebarTimer.stop();
  m_sectionTimer.stop();
  m_sectionDue.reset();
  m_animations.cancel(std::exchange(m_panelAnim, 0));
  m_floatingSidebarShown = false;
  m_floatingSidebarPinned = false;
  m_floatingSidebarSuppressReveal = false;
  m_sidebarPointer.reset();
  m_panelMix = 0.0F;
}

bool AppWindow::focusInside(const Node* subtree) const noexcept {
  if (subtree == nullptr) {
    return false;
  }
  for (const Node* focus = m_input.focusedArea(); focus != nullptr; focus = focus->parent()) {
    if (focus == subtree) {
      return true;
    }
  }
  return false;
}

bool AppWindow::focusInFloatingSidebar() const noexcept { return focusInside(m_floatingSidebar); }

float AppWindow::floatingSidebarTop() const noexcept {
  // Leave the title bar (and its sidebar toggle) accessible, including the first split's caption.
  const bool caption = m_contentCards || (m_config.header && (m_config.headerWhenFullscreen || !fullscreen()));
  return m_cardGap + (caption && m_headNode == nullptr ? headerHeight() : 0.0F);
}

// Of what the builder makes: an unfolded sidebar begins where the strip does, so that its icons stay in place.
float AppWindow::floatingSidebarHeight(float bodyHeight) const noexcept {
  return std::max(0.0F, bodyHeight - (m_compact ? dockTop() + dockBottom() : floatingSidebarTop() + cardFoot()));
}

void AppWindow::placeFloatingSidebar(float height, float margin) {
  if (m_floatingSidebar == nullptr) {
    return;
  }
  const bool rtl = Style::rtl();
  const float width = m_root->width() - 2.0F * margin;
  const float strip = dockWidth() * m_sidebarMix;
  const float wide = m_sidebarWide * m_uiScale;
  const float tall = floatingSidebarHeight(height);
  const MotionService::Reveal look = MotionService::instance().reveal(m_panelMix);
  const float out = 1.0F - look.away;
  // The card grows out of the strip while what it holds stands still, or comes out from behind the strip or the window's
  // edge. The fixed slot clips it there; its shadow falls on the content.
  const float gap = Tokens::componentWindowCardGap * m_uiScale;
  const float lead = m_compact ? gap : strip > 0.0F ? strip : m_cardGap;
  const float shown = m_compact ? std::max(0.0F, strip + (wide - strip) * out - gap) : wide;
  const float slide = m_compact ? 0.0F : (rtl ? -1.0F : 1.0F) * floating_sidebar::slideOffset(wide, out);
  const float top = m_compact ? gap : floatingSidebarTop();
  const float high = m_compact ? std::max(0.0F, height - 2.0F * gap) : tall;
  const float x = rtl ? width - lead - shown : lead;
  m_floatingSidebar->setPosition(margin + x, margin + headHeight() + top);
  m_floatingSidebar->setFrameSize(shown, high);
  const float spread = m_compact ? 0.0F : 2.0F * Tokens::elevationE3.keyBlur * m_uiScale;
  const float before = rtl ? spread : 0.0F;
  m_floatingSlot->setPosition(-before, -spread);
  m_floatingSlot->setFrameSize(shown + spread, high + 2.0F * spread);
  m_floatingSlot->setClipChildren(!m_compact);
  m_floatingView->setPosition(before + slide, spread);
  m_floatingView->setFrameSize(shown, high);
  m_floatingCard->setFrameSize(shown, high);
  m_floatingShade->setPosition(before + slide, spread + Tokens::elevationE3.keyY * m_uiScale);
  m_floatingShade->setFrameSize(shown, high);
  m_sidebarNode->setSize(wide, tall);
  if (m_compact) {
    // The strip's own ground gives way to the card in the first quarter of the way.
    m_floatingCard->setOpacity(std::min(1.0F, 4.0F * out));
    const float inset = m_config.stripInset * m_uiScale * (1.0F - out);
    m_sidebarNode->setPosition(rtl ? width - wide + inset - x : -inset - x, dockTop() - gap);
  }
  m_floatingShade->setOpacity(std::min(1.0F, 4.0F * out));
  m_floatingSidebar->setOpacity(look.opacity);
  m_floatingSidebar->setVisible(tall > 0.0F && (m_floatingSidebarShown || m_panelMix > 0.0F));
  m_floatingSidebar->setHitTestVisible(m_floatingSidebarShown);
}

AppWindow::SidebarSpot AppWindow::sidebarSpot(float x, float y) const {
  SidebarSpot spot;
  if (m_surface == nullptr || m_root == nullptr) {
    return spot;
  }
  const auto margin = static_cast<float>(m_surface->margin());
  const float right = m_root->width() - margin;
  const float in = Style::rtl() ? right - x : x - margin; // from the edge the sidebar is at
  if (stripped()) {
    spot.strip = in >= 0.0F && in < dockWidth() * m_sidebarMix && y >= margin && y < m_root->height() - margin;
  }
  if (m_floatingSidebar == nullptr || y < m_floatingSidebar->y() || y >= m_floatingSidebar->y() + m_floatingSidebar->height()) {
    return spot;
  }
  const float wide = m_floatingSidebar->width();
  const float before = Style::rtl() ? right - m_floatingSidebar->x() - wide : m_floatingSidebar->x() - margin;
  if (m_floatingSidebarShown) {
    spot.panel = in >= (spot.strip || !stripped() ? 0.0F : before) && in < before + wide;
  } else {
    spot.panel = m_panelMix > 0.0F && floating_sidebar::overSlidingPanel(in - before, wide, m_compact ? 1.0F : m_panelMix);
  }
  spot.edge = !stripped() && in >= 0.0F && in < m_cardGap + Tokens::componentWindowFloatingSidebarEdge * m_uiScale;
  return spot;
}

void AppWindow::updateFloatingSidebar(bool timerFired) {
  using floating_sidebar::Hover;
  if (!sidebarOverlays() || (m_floatingSidebar == nullptr && !m_compact) || m_surface == nullptr || !m_shownTimers.shown()) {
    return;
  }
  const bool menuOpen = (m_menu != nullptr && m_menu->isOpen()) ||
                        (m_popover != nullptr && m_popover->isOpen()) ||
                        (m_select != nullptr && m_select->isSelectDropdownOpen());
  const auto* focused = m_input.focusedArea();
  const bool editing = m_activated && focusInFloatingSidebar() &&
                       (focused->textInputClient() != nullptr || InputDispatcher::focusVisible());
  const bool blocked = m_buttonDown || hasSheet() || menuOpen || editing;
  const SidebarSpot spot = m_sidebarPointer ? sidebarSpot(m_sidebarPointer->first, m_sidebarPointer->second) : SidebarSpot{};
  // A button in the strip does its own thing, and what opens would lie over it.
  const auto onButton = [this] {
    const Node* node = m_input.hoveredArea();
    while (node != nullptr && node != m_dockNode && dynamic_cast<const Button*>(node) == nullptr) {
      node = node->parent();
    }
    return node != nullptr && node != m_dockNode;
  };
  if (!spot.strip && !spot.edge && !spot.panel) {
    m_floatingSidebarSuppressReveal = false;
  }
  const Hover action =
      floating_sidebar::decide(m_floatingSidebarShown, m_floatingSidebarPinned, blocked,
                               spot.panel || (spot.strip && (m_floatingSidebarShown || !onButton())), spot.edge,
                               m_floatingSidebarSuppressReveal);
  // The section whose symbol the pointer is on is the one that shows.
  const std::optional<std::size_t> pointed =
      m_strip != nullptr && spot.strip ? m_strip->at(m_sidebarPointer->first, m_sidebarPointer->second) : std::nullopt;
  const bool turn = m_floatingSidebarShown && !m_floatingSidebarPinned && !blocked && pointed.has_value();
  if (!turn || m_sections().selected == *pointed) {
    m_sectionDue.reset();
    m_sectionTimer.stop();
  } else if (m_sectionDue != pointed) {
    m_sectionDue = pointed;
    m_sectionTimer.start(std::chrono::milliseconds{Tokens::componentWindowSidebarStripShowMs}, [this] {
      if (const auto due = std::exchange(m_sectionDue, std::nullopt)) {
        chooseSection(*due);
      }
    });
  }
  const auto show = [this, pointed](bool shown) {
    if (shown && pointed) {
      chooseSection(*pointed);
    }
    showFloatingSidebar(shown);
  };
  if (action == Hover::Reveal && m_panelMix > 0.0F) {
    // Reverse from the current spring position instead of making the pointer wait through a second dwell.
    m_floatingSidebarTimer.stop();
    show(true);
    return;
  }
  using floating_sidebar::TimerAction;
  const auto pending = m_floatingSidebarPendingReveal ? Hover::Reveal : Hover::Hide;
  switch (floating_sidebar::timerAction(action, pending, m_floatingSidebarTimer.active(), timerFired)) {
  case TimerAction::Cancel:
    m_floatingSidebarTimer.stop();
    break;
  case TimerAction::Wait:
    break;
  case TimerAction::Commit:
    show(action == Hover::Reveal);
    break;
  case TimerAction::Restart: {
    // A change in direction gets its own full delay, not the other direction's leftover time.
    const bool reveal = action == Hover::Reveal;
    m_floatingSidebarPendingReveal = reveal;
    const int ms = stripped() ? (reveal ? Tokens::componentWindowSidebarStripShowMs : Tokens::componentWindowSidebarStripHideMs)
                              : (reveal ? Tokens::componentWindowFloatingSidebarShowMs : Tokens::componentWindowFloatingSidebarHideMs);
    m_floatingSidebarTimer.start(std::chrono::milliseconds{ms}, [this] { updateFloatingSidebar(true); });
    break;
  }
  }
}

// A press beside a sidebar that lies over the content closes it and lands where it is. One on an icon of the strip is that
// icon's: the sidebar does not open under the pointer after it.
void AppWindow::pressBesideSidebar(const PointerEvent& event) {
  if (!stripped() || event.type != PointerEvent::Type::Button || !event.pressed || hasSheet() ||
      (event.surface != nullptr && event.surface != m_surface.get()) || (m_menu != nullptr && m_menu->isOpen()) ||
      (m_popover != nullptr && m_popover->isOpen()) || (m_select != nullptr && m_select->isSelectDropdownOpen())) {
    return;
  }
  const auto x = static_cast<float>(event.sx);
  const auto y = static_cast<float>(event.sy);
  const SidebarSpot spot = sidebarSpot(x, y);
  if (!m_floatingSidebarShown) {
    m_floatingSidebarSuppressReveal = m_floatingSidebarSuppressReveal || spot.strip;
    return;
  }
  float toggleX = 0.0F;
  float toggleY = 0.0F;
  const bool toggles = m_sidebarButton != nullptr && Node::mapFromScene(m_sidebarButton, x, y, toggleX, toggleY) &&
                       toggleX >= 0.0F && toggleX < m_sidebarButton->width() && toggleY >= 0.0F &&
                       toggleY < m_sidebarButton->height();
  if (!spot.strip && !spot.panel && !toggles) {
    closeSidebarOverlay();
  }
}

void AppWindow::chooseSection(std::size_t section) {
  if (section != m_sections().selected) {
    kLog.debug("sidebar section {}", section);
    m_chooseSection(section);
  }
  refreshSidebarStrip();
}

void AppWindow::refreshSidebarStrip() {
  if (m_strip != nullptr) {
    const std::unique_ptr<Node> dropped = m_strip->show(m_sections());
    if (dropped != nullptr) {
      m_input.forgetDetached();
      m_hoverStale = true;
    }
    invalidate();
  }
}

void AppWindow::dragOverSidebar(std::optional<std::pair<float, float>> at) {
  if (sidebarOverlays()) {
    m_sidebarPointer = at;
    updateFloatingSidebar();
  }
}

void AppWindow::showFloatingSidebar(bool shown) {
  if (shown == m_floatingSidebarShown) {
    return;
  }
  m_floatingSidebarShown = shown;
  kLog.debug("floating sidebar {}", shown ? "shown" : "hidden");
  const auto swap = [this] {
    updateInPlace([this](Renderer& renderer) {
      swapSidebar(renderer, bodyHeight(m_root->height() - 2.0F * static_cast<float>(m_surface->margin())));
    });
  };
  if (shown && m_compact && m_floatingSidebar == nullptr) {
    swap(); // the whole sidebar takes the strip's place, with its icons where they were
  }
  if (m_surface == nullptr || m_floatingSidebar == nullptr) {
    m_panelMix = shown ? 1.0F : 0.0F;
    return;
  }
  if (!shown && focusInFloatingSidebar()) {
    m_input.setFocus(nullptr);
    if (m_contentFocus) {
      m_contentFocus();
    }
  }
  const auto place = [this] {
    const auto margin = static_cast<float>(m_surface->margin());
    placeFloatingSidebar(static_cast<float>(m_surface->height()) - 2.0F * margin, margin);
    m_surface->requestRedraw();
  };
  place();
  const MotionTraceLabel trace("window.floating-sidebar");
  m_panelAnim = m_animations.driveReveal(
      m_panelAnim, m_panelMix, shown, Style::spring(shown ? Tokens::springOpen : Tokens::springClose),
      m_sidebarWide * m_uiScale,
      [this, place](float v) {
        m_panelMix = std::clamp(v, 0.0F, 1.0F);
        place();
      },
      [this, swap, shown] {
        m_panelAnim = 0;
        if (!shown && m_compact) {
          m_panelMix = 0.0F;
          swap();
        }
        m_input.syncPointerHover();
        updateFloatingSidebar();
      });
}

bool AppWindow::closeSidebarOverlay() {
  if (!sidebarOverlays() || !m_floatingSidebarShown) {
    return false;
  }
  toggleSidebar();
  return true;
}

void AppWindow::sidebarChosen() {
  if (!stripped() || !m_floatingSidebarShown) {
    return;
  }
  if (focusInFloatingSidebar() && InputDispatcher::focusVisible()) {
    return; // the arrow keys go on through its list
  }
  if (focusInFloatingSidebar()) {
    m_input.setFocus(nullptr);
    if (m_contentFocus) {
      m_contentFocus();
    }
  }
  m_floatingSidebarPinned = false;
  if (m_sidebarPointer) {
    const SidebarSpot spot = sidebarSpot(m_sidebarPointer->first, m_sidebarPointer->second);
    if (spot.strip || spot.panel) {
      return; // the next one may follow; it goes when the pointer leaves
    }
  }
  m_floatingSidebarTimer.stop();
  showFloatingSidebar(false);
}

void AppWindow::revealSidebar() {
  if (!sidebarOverlays()) {
    setSidebarVisible(true);
    return;
  }
  m_floatingSidebarPinned = m_floatingSidebarPinned || stripped();
  m_floatingSidebarTimer.stop();
  showFloatingSidebar(true);
}

void AppWindow::toggleSidebar() {
  if (sidebarOverlays()) {
    setSidebarVisible(!m_floatingSidebarShown);
    if (!stripped()) {
      m_state.set(key("sidebar_pinned"), m_floatingSidebarPinned);
    }
    return;
  }
  setSidebarVisible(!m_sidebarVisible);
  m_state.set(key("sidebar"), m_sidebarVisible);
}

void AppWindow::setSidebarVisible(bool visible) {
  if (!sidebarOverlays()) {
    setSidebarDocked(visible);
    return;
  }
  m_floatingSidebarPinned = visible;
  m_floatingSidebarSuppressReveal = !visible;
  m_floatingSidebarTimer.stop();
  showFloatingSidebar(visible);
}

void AppWindow::setSidebarDocked(bool docked) {
  if (docked == m_sidebarVisible) {
    return;
  }
  m_sidebarVisible = docked;
  kLog.debug("sidebar {}", docked ? "shown" : "hidden");
  if (m_surface == nullptr || m_root == nullptr || m_dockNode == nullptr) {
    m_animations.cancel(std::exchange(m_sidebarAnim, 0));
    m_sidebarMix = docked ? 1.0F : 0.0F; // the first scene already has the final layout
    return;
  }
  if (!docked && focusInside(m_dockNode)) {
    m_input.setFocus(nullptr);
    if (m_contentFocus) {
      m_contentFocus();
    }
  }
  dockSidebar();
  MotionTraceLabel trace("window.sidebar");
  m_sidebarAnim = m_animations.drive(
      m_sidebarAnim, m_sidebarMix, docked ? 1.0F : 0.0F, Style::spring(Tokens::springPage),
      [this](float v) {
        m_sidebarMix = std::clamp(v, 0.0F, 1.0F);
        if (m_surface == nullptr) {
          return;
        }
        showSidebar();
        if (m_floatingSidebar != nullptr) {
          const auto margin = static_cast<float>(m_surface->margin());
          placeFloatingSidebar(m_root->height() - 2.0F * margin, margin); // it stands beside the strip
        }
        // What a window with transparent content shows lies under it and follows contentRect().
        if (m_config.transparentContent && m_onLayout) {
          m_onLayout();
        }
        m_surface->requestRedraw();
      },
      [this] {
        m_sidebarAnim = 0;
        m_input.syncPointerHover(); // the pane moved under a still pointer
        kLog.debug("sidebar rests"); // tests/e2e/files_photo_edit.sh
      },
      nullptr, 0.0F, Threshold::px(dockWidth()), true);
  m_surface->requestLayout();
}

void AppWindow::attachSheet(Renderer& renderer, float width, float height, float margin) {
  const float s = m_uiScale;
  const float frame = m_frameRadius ? 0.0F : frameRadius();
  auto scrim = ui::inputArea({});
  m_sheetScrim = scrim.get();
  scrim->setPosition(margin, margin);
  scrim->setSize(width, height);
  scrim->setClipRadii(Radii{frame, frame, frame, frame}); // the card's shadow stays on this window
  auto shade = ui::box({.fill = colorSpecFromRole(ColorRole::Shadow, isResolvedLightTheme() ? 0.20F : 0.40F),
                        .radius = frame});
  shade->setSize(width, height);
  m_sheetShade = shade.get();
  scrim->addChild(std::move(shade));
  m_sheetDefault = nullptr;
  std::unique_ptr<Node> card;
  if (m_sheetKind == SheetKind::Alert) {
    card = m_sheetBuilder(s);
  } else {
    // The content clips to the card inside the node that draws the card's shadow.
    auto content = ui::column({.align = FlexAlign::Stretch, .clipChildren = true});
    content->addChild(m_sheetBuilder(s));
    auto dialog = ui::column({.align = FlexAlign::Stretch, .fill = colorSpecFromRole(ColorRole::Popover),
                              .radius = Style::scaledRadius(Tokens::componentDialogRadius, s)});
    dialog->setElevation(&Tokens::elevationE4, s);
    dialog->addChild(std::move(content));
    card = std::move(dialog);
  }
  card->layout(renderer);
  card->setPosition(std::round((width - card->width()) / 2.0F), std::round((height - card->height()) / 2.0F));
  card->setTransformOrigin(card->width() / 2.0F, card->height() / 2.0F);
  m_sheetCard = card.get();
  scrim->addChild(std::move(card));
  setSheetMix(m_sheetMix);
  // The sheet is modal: Tab walks only its own controls, never the window behind it.
  for (const auto& child : m_root->children()) {
    child->setExcludeSubtreeFromTabOrder(true);
  }
  m_root->addChild(std::move(scrim));
}

void AppWindow::focusSheetDefault() {
  Button* button = std::exchange(m_sheetDefault, nullptr);
  if (button != nullptr && m_input.focusedArea() == nullptr) {
    m_input.setFocus(button->inputArea()); // rulebook 9.10: Enter answers with the default button
  }
}

void AppWindow::detachSheet() {
  Node* scrim = std::exchange(m_sheetScrim, nullptr);
  if (scrim == nullptr) {
    return; // a rebuild dropped it already
  }
  m_sheetCard = nullptr;
  m_sheetShade = nullptr;
  auto removed = m_root->removeChild(scrim);
  for (const auto& child : m_root->children()) {
    child->setExcludeSubtreeFromTabOrder(false);
  }
  m_input.forgetDetached(); // hover or focus inside the sheet goes while its nodes still live
  removed.reset();
  m_sheetsLeaving.clear();
  m_input.syncPointerHover();
  m_surface->requestRedraw();
}

void AppWindow::presentAlert(const ui::AlertProps& alert, std::function<void()> onCancel) {
  presentSheetOf(
      SheetKind::Alert,
      [this, alert](float s) -> std::unique_ptr<Node> {
        ui::AlertProps props = alert;
        props.scale = s;
        props.defaultButton = &m_sheetDefault;
        return ui::alertCard(props);
      },
      std::move(onCancel)
  );
}

void AppWindow::presentSheetOf(SheetKind kind, std::function<std::unique_ptr<Node>(float)> builder,
                               std::function<void()> onCancel) {
  // A sheet that another replaces is cancelled, so its owner never waits for an answer that cannot come.
  if (auto replaced = std::exchange(m_sheetCancel, {}); replaced && m_sheetBuilder) {
    replaced();
  }
  const bool replacing = static_cast<bool>(m_sheetBuilder);
  if (replacing) {
    m_sheetsLeaving.push_back(std::move(m_sheetBuilder));
  }
  m_sheetKind = kind;
  m_sheetBuilder = std::move(builder);
  m_sheetCancel = std::move(onCancel);
  const bool handoff = std::exchange(m_sheetHandoff, false) || replacing;
  if (handoff && m_sheetAnim == 0) {
    m_sheetMix = 1.0F; // one sheet hands over to the next: the dim and the card stay up
  } else {
    if (m_sheetAnim == 0) {
      m_sheetMix = 0.0F;
    }
    MotionTraceLabel trace("window.sheet");
    driveSheet(true, [this] { m_sheetAnim = 0; });
  }
  if (m_root == nullptr) {
    requestRebuild();
    return;
  }
  // Only the sheet joins the scene, in the place of one that is still in it: the window under it stays as it is (no
  // teardown of a large view).
  m_sheetDetach = m_sheetScrim != nullptr;
  m_sheetAttach = true;
  m_surface->requestLayout();
}

void AppWindow::setSheetMix(float mix) {
  m_sheetMix = mix;
  if (m_sheetCard != nullptr) {
    m_sheetCard->setOpacity(mix);
    m_sheetCard->setScale(MotionService::instance().reduced() ? 1.0F : std::lerp(Tokens::motionReturnScale, 1.0F, mix));
  }
  if (m_sheetShade != nullptr) {
    m_sheetShade->setOpacity(mix);
  }
}

void AppWindow::driveSheet(bool shown, std::function<void()> settled) {
  const bool reduced = MotionService::instance().reduced();
  const auto& in = reduced ? Tokens::springFade : Tokens::springOpen;
  const auto& out = reduced ? Tokens::springFadeOut : Tokens::springClose;
  m_sheetAnim = m_animations.drive(
      m_sheetAnim, m_sheetMix, shown ? 1.0F : 0.0F, Style::spring(shown ? in : out),
      [this](float v) {
        setSheetMix(v);
        invalidate();
      },
      std::move(settled), nullptr
  );
}

void AppWindow::dismissSheet() {
  if (!m_sheetBuilder) {
    return;
  }
  m_sheetsLeaving.push_back(std::exchange(m_sheetBuilder, {}));
  m_sheetCancel = {};
  m_sheetHandoff = true;
  // Input already queued behind the dismiss (a click right after Escape) reaches the window, and the card's buttons
  // cannot run twice; a hand-off's rebuild makes fresh parts.
  if (m_sheetCard != nullptr && m_sheetShade != nullptr) {
    for (Node* part : {static_cast<Node*>(m_sheetScrim), m_sheetShade, m_sheetCard}) {
      if (part != nullptr) {
        part->setHitTestVisible(false);
      }
    }
    m_input.setFocus(nullptr); // keys must not reach the leaving sheet's field (Enter twice = submit twice)
  }
  // The next sheet may come in the same turn (a hand-off): only when none does, the card leaves on spring.close and
  // the scene drops it after.
  DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
    if (alive.expired()) {
      return;
    }
    m_sheetHandoff = false;
    if (m_sheetBuilder) {
      return;
    }
    updateFloatingSidebar();
    if (m_sheetScrim == nullptr) { // it never joined the scene
      m_animations.cancel(m_sheetAnim);
      m_sheetAnim = 0;
      m_sheetMix = 1.0F;
      m_sheetAttach = false;
      m_sheetsLeaving.clear();
      return;
    }
    // A sheet that waited to take this one's place is gone too: the one in the scene leaves.
    m_sheetAttach = false;
    m_sheetDetach = false;
    MotionTraceLabel trace("window.sheet.close");
    driveSheet(false, [this] {
      m_sheetAnim = 0;
      m_sheetMix = 1.0F;
      m_sheetCard = nullptr;
      m_sheetShade = nullptr;
      m_sheetDetach = true;
      m_surface->requestLayout();
    });
    m_surface->requestRedraw(); // the spring ticks on frames: an idle window has none running
  });
}

void AppWindow::onKeyboardEvent(const KeyboardEvent& event) {
  if (!isOpen()) {
    return;
  }
  m_surface->land();
  noteSceneActivity();
  if (m_select != nullptr && m_select->isSelectDropdownOpen()) {
    m_select->onKeyboardEvent(event);
    return;
  }
  if (m_menu != nullptr && m_menu->isOpen()) {
    // The topmost open menu takes the keys, so an open submenu gets Up, Down and Enter.
    if (!ContextMenuPopup::dispatchKeyboardEvent(event)) {
      m_menu->onKeyboardEvent(event);
    }
    return;
  }
  if (m_popover != nullptr && m_popover->isOpen()) {
    m_popover->onKeyboardEvent(event);
    return;
  }
  if (m_sheetBuilder) {
    if (event.pressed && !event.preedit && event.sym == XKB_KEY_Escape) {
      if (auto cancel = m_sheetCancel) {
        cancel();
      } else {
        dismissSheet();
      }
      return;
    }
    m_input.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
    invalidate();
    return;
  }
  if (m_firstKeyHandler && m_firstKeyHandler(event)) {
    return;
  }
  if (event.pressed && !event.preedit && event.sym == XKB_KEY_Escape && stripped() && m_floatingSidebarShown &&
      !(focusInFloatingSidebar() && m_input.focusedArea()->textInputClient() != nullptr)) {
    closeSidebarOverlay(); // a field in it has its own use for Escape
    return;
  }
  const InputArea* focused = m_input.focusedArea();
  const bool typing = focused != nullptr && (focused->capturesAllKeys() || focused->textInputClient() != nullptr);
  // A focused text field owns plain keys and its editing chords (Ctrl+A/C/X/V/Z/Y, Shift+Insert); other commands
  // with Ctrl or Alt still run (Ctrl+W closes while typing).
  const auto editChord = [&event] {
    const std::uint32_t mods = event.modifiers & (KeyMod::Ctrl | KeyMod::Alt | KeyMod::Shift);
    const xkb_keysym_t sym = xkb_keysym_to_lower(event.sym);
    if (mods == KeyMod::Shift && (sym == XKB_KEY_Insert || sym == XKB_KEY_Delete)) {
      return true;
    }
    if ((mods & ~KeyMod::Shift) != KeyMod::Ctrl) {
      return false;
    }
    return sym == XKB_KEY_a || sym == XKB_KEY_c || sym == XKB_KEY_x || sym == XKB_KEY_v || sym == XKB_KEY_z ||
           sym == XKB_KEY_y || sym == XKB_KEY_Insert || sym == XKB_KEY_Left || sym == XKB_KEY_Right ||
           sym == XKB_KEY_BackSpace || sym == XKB_KEY_Delete || sym == XKB_KEY_Home || sym == XKB_KEY_End;
  };
  const bool commandKey = !typing || ((event.modifiers & (KeyMod::Ctrl | KeyMod::Alt)) != 0 && !editChord());
  if (event.pressed && !event.preedit && commandKey && m_commands.handleKey(event.sym, event.modifiers)) {
    return;
  }
  if (!typing && m_keyHandler && m_keyHandler(event)) {
    invalidate();
    return;
  }
  m_input.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
  updateFloatingSidebar();
  invalidate();
}
