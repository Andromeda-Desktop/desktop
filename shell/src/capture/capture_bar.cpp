#include "capture/capture_bar.h"

#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/node.h"
#include "tokens/capture.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/surface.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace capture {
  namespace {

    using capture_selection::Mode;

    enum class Choice : std::uint8_t { Area, Window, Screen, Page, Photo, Text };
    // What is captured, then what kind of picture it gives, then what else can be taken from the screen. A choice of one
    // kind is no choice, so it has no button.
    enum class Group : std::uint8_t { Target, Kind, Content };

    struct Entry {
      Choice choice;
      Group group;
      const char* glyph;
      const char* label;
    };

    // The choices of the bar in the order they show. A mode that does not work yet has no entry.
    constexpr std::array kEntries{
        Entry{Choice::Area, Group::Target, "maximize", "capture.area"},
        Entry{Choice::Window, Group::Target, "app-window", "capture.window"},
        Entry{Choice::Screen, Group::Target, "device-desktop", "capture.screen"},
        Entry{Choice::Page, Group::Target, "andromeda-scroll", "capture.page"},
        Entry{Choice::Photo, Group::Kind, "camera", "capture.photo"},
        Entry{Choice::Text, Group::Content, "text-recognition", "capture.text"},
    };

    std::optional<Mode> modeOf(Choice choice) {
      switch (choice) {
      case Choice::Area:
        return Mode::Area;
      case Choice::Window:
        return Mode::Window;
      case Choice::Screen:
        return Mode::Screen;
      case Choice::Text:
        return Mode::Text;
      case Choice::Page:
        return Mode::Page;
      case Choice::Photo:
        return std::nullopt;
      }
      return std::nullopt;
    }

    bool offered(const Entry& entry, const CaptureBar::View& view) {
      switch (entry.choice) {
      case Choice::Area:
      case Choice::Screen:
      case Choice::Page:
        return true;
      case Choice::Window:
        return view.windows;
      case Choice::Text:
        return view.text;
      case Choice::Photo:
        return std::ranges::count(kEntries, Group::Kind, &Entry::group) > 1;
      }
      return false;
    }

    // The chosen mode sits on a round ground, not on the accent: the accent is Capture's.
    Button::ButtonPalette modePalette() {
      Button::ButtonPalette palette = Button::defaultPalette(ButtonVariant::Ghost);
      Button::ButtonStateColors chosen = palette.normal;
      chosen.bg = colorSpecFromRole(ColorRole::Fill3);
      palette.selected = chosen;
      return palette;
    }

    std::unique_ptr<Node> separator(float s) {
      const float width = Tokens::componentCaptureSeparatorWidth * s;
      const float height = Tokens::componentCaptureSeparatorHeight * s;
      auto holder = ui::node({.width = width, .height = height});
      holder->addChild(ui::box({
          .fill = colorSpecFromRole(ColorRole::Separator),
          .width = Style::borderWidth,
          .height = height,
          .configure = [width](Box& box) { box.setPosition(std::floor(width * 0.5F), 0.0F); },
      }));
      return holder;
    }

    std::string timerLabel(std::uint8_t seconds) {
      return seconds == 0 ? i18n::tr("common.states.off")
                          : i18n::tr("capture.seconds", "seconds", std::to_string(seconds));
    }

    std::string folderLabel(const BarSettings& settings) {
      const auto found = std::ranges::find(settings.folders, settings.directory, &FolderChoice::path);
      return found != settings.folders.end() ? found->label : settings.directory;
    }

    std::string onOff(bool on) { return i18n::tr(on ? "common.states.on" : "common.states.off"); }

  } // namespace

  float barBottom(float taken, float uiScale) {
    return taken > 0.0F ? taken + Tokens::componentCaptureDockGap * uiScale
                        : Tokens::componentCaptureBarBottom * uiScale;
  }

  float barReach(const BarSettings& settings, float bottom, float uiScale) {
    constexpr std::size_t kMainRows = 6;
    // The way back and the other folder stand around the folders.
    const std::size_t rows = std::max({kMainRows, std::size(kTimerSeconds) + 1, settings.folders.size() + 2});
    const float bar = Tokens::componentCaptureButton + 2.0F * Tokens::componentCaptureBarPadding;
    const float menu = static_cast<float>(rows) * Tokens::componentCaptureButton
        + 2.0F * Tokens::componentCaptureMenuPadding;
    return bottom + (bar + Tokens::componentCaptureMenuGap + menu) * uiScale + Tokens::componentCaptureEdge;
  }

  CaptureBar::CaptureBar(Actions actions) : m_actions(std::move(actions)) {}

  CaptureBar::~CaptureBar() = default;

  void CaptureBar::attach(Node& parent, float uiScale) {
    m_parent = &parent;
    m_uiScale = uiScale;
    m_bar = nullptr;
    m_menu = nullptr;
    m_options = nullptr;
    m_saving.clear();
    m_barStale = true;
    m_menuStale = m_page != Page::Closed;
  }

  void CaptureBar::detach() {
    m_parent = nullptr;
    m_bar = nullptr;
    m_menu = nullptr;
    m_options = nullptr;
    m_saving.clear();
  }

  void CaptureBar::setView(const View& view) {
    const bool rebuild = view.windows != m_view.windows || view.text != m_view.text;
    const bool menuChanged = view.settings != m_view.settings
        || view.allScreensChosen != m_view.allScreensChosen
        || view.severalScreens != m_view.severalScreens
        || (view.mode == Mode::Page) != (m_view.mode == Mode::Page);
    m_view = view;
    if (m_view.mode == Mode::Page && m_page == Page::Timer) {
      m_page = Page::Main;
    }
    m_barStale = m_barStale || rebuild;
    m_menuStale = m_menuStale || menuChanged;
    if (m_view.mode == Mode::Text && m_page != Page::Closed) {
      m_page = Page::Closed;
      m_menuStale = true;
    }
    if (m_bar == nullptr || rebuild) {
      return;
    }
    showSaving();
    // Chosen and enabled states change in place, so a focused button keeps its focus.
    std::size_t index = 0;
    for (const auto& child : m_bar->children()) {
      auto* button = dynamic_cast<Button*>(child.get());
      if (button == nullptr) {
        continue;
      }
      while (index < kEntries.size() && !offered(kEntries[index], m_view)) {
        ++index;
      }
      if (index < kEntries.size()) {
        const Entry& entry = kEntries[index++];
        const auto mode = modeOf(entry.choice);
        const bool chosen = mode ? *mode == m_view.mode : true;
        button->setSelected(chosen);
        button->setAccessible(
            {.role = AccessibleRole::ToggleButton, .name = i18n::tr(entry.label), .checked = chosen,
             .actionName = "press"}
        );
        continue;
      }
      if (button->variant() == ButtonVariant::Primary) {
        button->setEnabled(m_view.canCapture);
      }
    }
  }

  void CaptureBar::showSaving() {
    for (Node* node : m_saving) {
      node->setVisible(m_view.mode != Mode::Text);
    }
  }

  void CaptureBar::setVisible(bool visible) {
    if (m_bar != nullptr) {
      m_bar->setVisible(visible);
    }
    if (m_menu != nullptr) {
      m_menu->setVisible(visible && m_page != Page::Closed);
    }
  }

  void CaptureBar::act(std::function<void()> action) {
    DeferredCall::callLaterIfAlive(m_alive, std::move(action));
  }

  void CaptureBar::buildBar() {
    if (m_bar != nullptr) {
      (void)m_parent->removeChild(m_bar);
    }
    const float s = m_uiScale * m_fit;
    auto bar = ui::row({
        .align = FlexAlign::Center,
        .gap = Tokens::componentCaptureBarGap * s,
        .padding = Tokens::componentCaptureBarPadding * s,
        .radius = Style::scaledRadius((Tokens::componentCaptureButton * 0.5F + Tokens::componentCaptureBarPadding) * s),
    });
    bar->setAccessible({.role = AccessibleRole::Panel, .name = i18n::tr("capture.name")});

    bool first = true;
    std::optional<Group> group;
    for (const Entry& entry : kEntries) {
      if (!offered(entry, m_view)) {
        continue;
      }
      if (!first && group != entry.group) {
        bar->addChild(separator(s));
      }
      first = false;
      group = entry.group;
      const auto mode = modeOf(entry.choice);
      const bool chosen = mode ? *mode == m_view.mode : true;
      auto button = ui::button({
          .glyph = entry.glyph,
          .glyphSize = Tokens::sizeSymbol * s,
          .controlHeight = Tokens::componentCaptureButton * s,
          .selected = chosen,
          .variant = ButtonVariant::Ghost,
          .customPalette = modePalette(),
          .tooltip = i18n::tr(entry.label),
          .minWidth = Tokens::componentCaptureButton * s,
          .minHeight = Tokens::componentCaptureButton * s,
          .padding = 0.0F,
          .radius = Style::scaledRadius(Tokens::componentCaptureButton * 0.5F * s),
          .width = Tokens::componentCaptureButton * s,
          .height = Tokens::componentCaptureButton * s,
          .onClick =
              [this, mode] {
                if (mode) {
                  act([this, mode] { m_actions.choose(*mode); });
                }
              },
      });
      button->setAccessible(
          {.role = AccessibleRole::ToggleButton, .name = i18n::tr(entry.label), .checked = chosen, .actionName = "press"}
      );
      bar->addChild(std::move(button));
    }
    m_saving = {bar->addChild(separator(s))};

    auto options = ui::button({
        .out = &m_options,
        .text = m_labels ? std::optional(i18n::tr("capture.options")) : std::nullopt,
        .glyph = m_labels ? "chevron-down" : "adjustments-horizontal",
        .fontSize = Tokens::typeHeadline.size * s,
        .glyphSize = (m_labels ? Tokens::sizeSymbolInline : Tokens::sizeSymbol) * s,
        .controlHeight = Tokens::componentCaptureButton * s,
        .variant = ButtonVariant::Ghost,
        .tooltip = m_labels ? std::nullopt : std::optional(i18n::tr("capture.options")),
        .minWidth = Tokens::componentCaptureButton * s,
        .minHeight = Tokens::componentCaptureButton * s,
        .paddingH = m_labels ? Tokens::spaceP12 * s : 0.0F,
        .gap = Tokens::componentCaptureBarGap * s,
        .radius = Style::scaledRadius(Tokens::componentCaptureButton * 0.5F * s),
        .height = Tokens::componentCaptureButton * s,
        .onClick = [this] { act([this] { open(m_page == Page::Closed ? Page::Main : Page::Closed); }); },
    });
    if (m_labels) {
      options->setGlyphTrailing(true);
      options->label()->setFontWeight(FontWeight::SemiBold);
    }
    m_saving.push_back(bar->addChild(std::move(options)));
    m_saving.push_back(bar->addChild(
        ui::node({.width = (m_labels ? Tokens::componentCaptureTakeSpacer : 0.0F) * s, .height = 1.0F})
    ));

    auto capture = ui::button({
        .text = m_labels ? std::optional(i18n::tr("capture.capture")) : std::nullopt,
        .glyph = m_labels ? std::nullopt : std::optional<std::string>("camera"),
        .fontSize = Tokens::typeHeadline.size * s,
        .glyphSize = Tokens::sizeSymbol * s,
        .controlHeight = Tokens::componentCaptureButton * s,
        .enabled = m_view.canCapture,
        .variant = ButtonVariant::Primary,
        .tooltip = m_labels ? std::nullopt : std::optional(i18n::tr("capture.capture")),
        .minWidth = Tokens::componentCaptureButton * s,
        .minHeight = Tokens::componentCaptureButton * s,
        .paddingH = m_labels ? Tokens::componentCaptureTakePadding * s : 0.0F,
        .radius = Style::scaledRadius(Tokens::componentCaptureButton * 0.5F * s),
        .height = Tokens::componentCaptureButton * s,
        .onClick = [this] { act([this] { m_actions.capture(); }); },
    });
    if (m_labels) {
      capture->label()->setFontWeight(FontWeight::SemiBold);
    }
    m_saving.push_back(bar->addChild(std::move(capture)));

    m_bar = static_cast<Flex*>(m_parent->addChild(std::move(bar)));
    m_barStale = false;
  }

  void CaptureBar::open(Page page) {
    m_page = page;
    m_menuStale = true;
    m_actions.relayout();
  }

  void CaptureBar::closeMenu() {
    if (m_page != Page::Closed) {
      open(Page::Closed);
    }
  }

  bool CaptureBar::back() {
    if (m_page == Page::Closed) {
      return false;
    }
    open(m_page == Page::Main ? Page::Closed : Page::Main);
    return true;
  }

  void CaptureBar::buildMenu() {
    if (m_menu != nullptr) {
      (void)m_parent->removeChild(m_menu);
      m_menu = nullptr;
    }
    m_menuStale = false;
    if (m_options != nullptr) {
      m_options->setAccessible(
          {.role = AccessibleRole::Button, .name = i18n::tr("capture.options"), .expanded = m_page != Page::Closed,
           .expandable = true, .actionName = "press"}
      );
    }
    if (m_page == Page::Closed) {
      return;
    }

    const float s = m_uiScale * m_fit;
    auto menu = ui::column({
        .align = FlexAlign::Stretch,
        .padding = Tokens::componentCaptureMenuPadding * s,
        .radius = Style::scaledRadius(Tokens::componentCaptureMenuRadius, s),
        .minWidth = Tokens::componentCaptureMenuWidth * s,
    });
    menu->setAccessible({.role = AccessibleRole::Menu, .name = i18n::tr("capture.options")});

    const auto row = [&](const std::string& label, const std::string& value, const char* glyph,
                         std::function<void()> onClick) {
      auto button = ui::button({
          .text = label,
          .glyph = glyph != nullptr ? std::optional<std::string>(glyph) : std::nullopt,
          .fontSize = Tokens::typeBody.size * s,
          .glyphSize = Tokens::sizeSymbol * s,
          .controlHeight = Tokens::componentCaptureButton * s,
          .contentAlign = ButtonContentAlign::Start,
          .variant = ButtonVariant::Ghost,
          .minWidth = (Tokens::componentCaptureMenuWidth - 2.0F * Tokens::componentCaptureMenuPadding) * s,
          .minHeight = Tokens::componentCaptureButton * s,
          .paddingH = Tokens::spaceP8 * s,
          .gap = Tokens::spaceP8 * s,
          .radius = Style::scaledRadius(Tokens::radiusR8, s),
          .height = Tokens::componentCaptureButton * s,
          .onClick = [this, onClick = std::move(onClick)] { act(onClick); },
      });
      if (!value.empty()) {
        button->addChild(ui::node({.width = 0.0F, .height = 1.0F, .flexGrow = 1.0F}));
        // In a row of its own: a button gives its own colour to the labels that are its children.
        auto quiet = ui::row({.align = FlexAlign::Center});
        quiet->addChild(ui::label({
            .text = value,
            .fontSize = Tokens::typeBody.size * s,
            .color = colorSpecFromRole(ColorRole::Label2),
        }));
        button->addChild(std::move(quiet));
      }
      button->setAccessible(
          {.role = AccessibleRole::MenuItem, .name = value.empty() ? label : label + ", " + value,
           .actionName = "press"}
      );
      menu->addChild(std::move(button));
    };
    const auto change = [this](auto edit) {
      BarSettings next = m_view.settings;
      edit(next);
      m_actions.change(next);
    };

    const BarSettings& settings = m_view.settings;
    switch (m_page) {
    case Page::Closed:
      break;
    case Page::Main:
      // A page is scrolled by hand: no timer counts to it, its pictures never hold the pointer, and its area is never
      // kept for another time.
      if (m_view.mode != Mode::Page) {
        row(i18n::tr("capture.timer"), timerLabel(settings.timer), nullptr, [this] { open(Page::Timer); });
        row(i18n::tr("capture.pointer"), i18n::tr(settings.pointer ? "capture.shown" : "capture.hidden"), nullptr,
            [change] { change([](BarSettings& b) { b.pointer = !b.pointer; }); });
      }
      row(i18n::tr("capture.save-in"), folderLabel(settings), nullptr, [this] { open(Page::Folder); });
      if (!settings.copyFixed) {
        row(i18n::tr("capture.copy"), onOff(settings.copy), nullptr,
            [change] { change([](BarSettings& b) { b.copy = !b.copy; }); });
      }
      if (m_view.severalScreens) {
        row(i18n::tr("capture.all-screens"), {}, m_view.allScreensChosen ? "check" : nullptr, [this] {
          open(Page::Closed);
          m_actions.allScreens();
        });
      }
      if (m_view.mode != Mode::Page) {
        row(i18n::tr("capture.same-area"), onOff(settings.sameArea), nullptr,
            [change] { change([](BarSettings& b) { b.sameArea = !b.sameArea; }); });
      }
      break;
    case Page::Timer:
      row(i18n::tr("capture.timer"), {}, "chevron-left", [this] { open(Page::Main); });
      for (const std::uint8_t seconds : kTimerSeconds) {
        row(timerLabel(seconds), {}, settings.timer == seconds ? "check" : nullptr, [this, change, seconds] {
          open(Page::Main);
          change([seconds](BarSettings& b) { b.timer = seconds; });
        });
      }
      break;
    case Page::Folder:
      row(i18n::tr("capture.save-in"), {}, "chevron-left", [this] { open(Page::Main); });
      for (const FolderChoice& folder : settings.folders) {
        row(folder.label, {}, folder.path == settings.directory ? "check" : nullptr,
            [this, change, path = folder.path] {
              open(Page::Main);
              change([path](BarSettings& b) { b.directory = path; });
            });
      }
      row(i18n::tr("capture.other-folder"), {}, nullptr, [this] {
        open(Page::Closed);
        m_actions.otherFolder();
      });
      break;
    }
    m_menu = static_cast<Flex*>(m_parent->addChild(std::move(menu)));
  }

  void CaptureBar::layout(Renderer& renderer, float width, float height, float bottom) {
    if (m_parent == nullptr) {
      return;
    }
    if (width != m_surfaceWidth) {
      m_surfaceWidth = width;
      m_barStale = true;
    }
    if (m_barStale) {
      const float room = width - 2.0F * Tokens::componentCaptureEdge;
      m_fit = 1.0F;
      m_labels = true;
      buildBar();
      m_bar->layout(renderer);
      if (m_bar->width() > room) {
        m_labels = false;
        buildBar();
        m_bar->layout(renderer);
      }
      if (m_bar->width() > room) {
        m_fit = room / m_bar->width();
        buildBar();
      }
      // The bar is fitted with every button, so that it keeps its size when they come back.
      showSaving();
      m_menuStale = m_page != Page::Closed;
    }
    m_bar->layout(renderer);
    const float s = m_uiScale * m_fit;
    m_bar->setPosition(std::round((width - m_bar->width()) * 0.5F), std::round(height - bottom - m_bar->height()));

    if (m_menuStale) {
      buildMenu();
    }
    if (m_menu == nullptr || m_options == nullptr) {
      return;
    }
    m_menu->layout(renderer);
    // Under the Options label, on the side that the text starts from.
    const float optionsX = m_bar->x() + m_options->x();
    const float inset = Tokens::componentCaptureMenuInset * s;
    const float edge = Tokens::componentCaptureEdge;
    const float x = Style::rtl() ? optionsX + m_options->width() - inset - m_menu->width() : optionsX + inset;
    m_menu->setPosition(
        std::round(std::clamp(x, edge, std::max(edge, width - edge - m_menu->width()))),
        std::round(std::max(edge, m_bar->y() - Tokens::componentCaptureMenuGap * s - m_menu->height()))
    );
  }

  BarRect CaptureBar::barRect() const {
    if (m_bar == nullptr || !m_bar->visible()) {
      return {};
    }
    return {.x = m_bar->x(), .y = m_bar->y(), .width = m_bar->width(), .height = m_bar->height()};
  }

  BarRect CaptureBar::menuRect() const {
    if (m_menu == nullptr || !m_menu->visible()) {
      return {};
    }
    return {.x = m_menu->x(), .y = m_menu->y(), .width = m_menu->width(), .height = m_menu->height()};
  }

  Node* CaptureBar::focusRoot() const noexcept {
    return m_menu != nullptr && m_menu->visible() ? static_cast<Node*>(m_menu) : static_cast<Node*>(m_bar);
  }

  Node* CaptureBar::bar() const noexcept { return m_bar; }

  void CaptureBar::glass(std::vector<GlassCard>& cards) const {
    const float s = m_uiScale * m_fit;
    const auto card = [&](Flex* node, float radius, glass::Role role) {
      if (node == nullptr || !node->visible()) {
        return;
      }
      cards.push_back(GlassCard{
          .rect = {node->x(), node->y(), node->width(), node->height()},
          .radius = std::min(radius, node->height() * 0.5F),
          .material = Style::islandGlass(),
          .node = node,
          .role = role,
          .shadow = true,
          .inkRoot = node,
      });
    };
    const float round = Tokens::componentCaptureButton * 0.5F + Tokens::componentCaptureBarPadding;
    card(m_bar, Style::scaledRadius(round * s), glass::Role::Panel);
    card(m_menu, Style::scaledRadius(Tokens::componentCaptureMenuRadius, s), glass::Role::Menu);
  }

} // namespace capture
