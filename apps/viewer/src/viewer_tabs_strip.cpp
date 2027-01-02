#include "viewer_tabs.h"

#include "app/app_window.h"
#include "app/command_table.h"
#include "core/deferred_call.h"
#include "core/input/cursor_shape.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "tokens/split.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "unsaved_dot.h"
#include "viewer_window.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <linux/input-event-codes.h>
#include <string>
#include <utility>

// The open files as tabs in the title line, where Office mode has them: under the toolbar the sidebar is for the pages.
namespace viewer {

  namespace {
    constexpr float kActiveWide = 220.0F; // the most a name takes
    constexpr float kOtherWide = 140.0F;
    constexpr float kLeastWide = 64.0F;

    // Shows as many as it has room for, the one in front always, and then how many are left.
    class TabRow final : public Flex {
    public:
      struct Tab {
        Node* node = nullptr;
        Label* name = nullptr;
        float most = 0.0F; // that the name takes
        std::string title;
        std::string brief; // without what kind of file it is: the words matter more when the name is cut
      };
      std::vector<Tab> tabs; // in their order
      std::size_t front = 0;
      Button* more = nullptr;
      Node* plus = nullptr;
      Node* cross = nullptr; // of the one in front, or its dot
      float least = 0.0F;    // of a name beside the one in front

    protected:
      LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override {
        measureTabs(renderer);
        return constraints.constrain({.width = m_all + m_end, .height = plus->measure(renderer, {}).height});
      }
      void doLayout(Renderer& renderer) override {
        fit(renderer, width());
        Flex::doLayout(renderer);
      }
      void doArrange(Renderer& renderer, const LayoutRect& rect) override {
        fit(renderer, rect.width);
        Flex::doArrange(renderer, rect);
      }

    private:
      std::vector<float> m_names; // as wide as they want to be; they stay as long as the row
      std::vector<float> m_around; // the rest of each tab
      float m_all = 0.0F;
      float m_end = 0.0F;
      float m_moreWide = 0.0F;

      // Once, while all of it shows: a hidden node has no size.
      void measureTabs(Renderer& renderer) {
        if (!m_names.empty() || tabs.empty()) {
          return;
        }
        for (const Tab& tab : tabs) {
          const float wide = tab.node->measure(renderer, {}).width + gap();
          m_names.push_back(std::min(tab.most, static_cast<Node*>(tab.name)->measure(renderer, {}).width));
          m_around.push_back(wide - m_names.back());
          m_all += wide;
        }
        m_end = plus->measure(renderer, {}).width;
        m_moreWide = more->measure(renderer, {}).width + gap();
      }
      // The names beside the one in front get shorter together, and when they are at their least the last ones go into
      // the menu. Then it is the plus, the words of the count and the cross, in this order: the name in front is cut last.
      void fit(Renderer& renderer, float room) {
        measureTabs(renderer);
        show(*more, false);
        show(*plus, true);
        show(*cross, true);
        for (const Tab& tab : tabs) {
          show(*tab.node, true);
          tab.name->setText(tab.title);
          tab.name->setMaxWidth(tab.most);
        }
        if (m_all + m_end <= room) {
          return;
        }
        float left = room - m_around[front] - m_names[front] - m_end;
        std::vector<std::size_t> beside;
        float needed = 0.0F;
        for (std::size_t i = 0; i < tabs.size(); ++i) {
          if (i != front) {
            beside.push_back(i);
            needed += m_around[i] + std::min(least, m_names[i]);
          }
        }
        if (needed > left) {
          left -= m_moreWide;
          while (!beside.empty() && needed > left) {
            const std::size_t last = beside.back();
            beside.pop_back();
            needed -= m_around[last] + std::min(least, m_names[last]);
            show(*tabs[last].node, false);
          }
        }
        if (const std::size_t out = tabs.size() - 1 - beside.size(); out > 0) {
          show(*more, true);
          more->setText(i18n::tr("viewer.tabs.more", "count", out));
        }
        if (!beside.empty()) {
          shorten(beside, left);
          return;
        }
        if (left >= 0.0F) {
          return;
        }
        show(*plus, false);
        left += m_end;
        if (left < 0.0F && tabs.size() > 1) {
          more->setText(std::to_string(tabs.size()));
          left += m_moreWide - (more->measure(renderer, {}).width + gap());
        }
        if (left < 0.0F) {
          show(*cross, false);
          left += cross->width() + Tokens::spaceP4; // and the gap before it
        }
        if (left < 0.0F) {
          cut(tabs[front], m_names[front] + left);
        }
      }
      // All to one length, but for those that are shorter anyway.
      void shorten(const std::vector<std::size_t>& beside, float room) {
        std::vector<float> names;
        for (const std::size_t i : beside) {
          names.push_back(m_names[i]);
          room -= m_around[i];
        }
        std::ranges::sort(names);
        float each = names.back();
        for (std::size_t i = 0; i < names.size(); ++i) {
          const float share = room / static_cast<float>(names.size() - i);
          if (names[i] > share) {
            each = std::floor(share);
            break;
          }
          room -= names[i];
        }
        for (const std::size_t i : beside) {
          if (m_names[i] > each) {
            cut(tabs[i], each);
          }
        }
      }
      static void cut(const Tab& tab, float wide) {
        tab.name->setText(tab.brief);
        tab.name->setMaxWidth(std::max(1.0F, std::floor(wide)));
      }
      static void show(Node& node, bool on) {
        node.setVisible(on);
        node.setParticipatesInLayout(on);
      }
    };
  } // namespace

  // One choice for the window: its files never change their place because another one comes forward.
  void ViewerTabs::setToolbar(bool on) {
    m_toolbar = on;
    for (auto& [id, doc] : m_docs) {
      doc->setOfficeWindow(on);
    }
  }

  bool ViewerTabs::syncBars() {
    ViewerWindow* tab = active();
    if (!m_toolbar && tab != nullptr && tab->isWord()) { // as this file was left
      setToolbar(tab->wantsOffice());
    }
    const bool on = tab != nullptr && m_set.visible().size() == 1 && m_toolbar.value_or(false);
    if (on == m_window.hasBars()) {
      return false;
    }
    if (!on) {
      m_window.setBars(std::nullopt);
      return true;
    }
    const auto of = [this](auto build) {
      ViewerWindow* shown = active();
      return shown != nullptr ? build(*shown) : std::unique_ptr<Node>{};
    };
    m_window.setBars(AppWindow::Bars{
        .lead = [of](float width, float) { return of([&](ViewerWindow& doc) { return doc.buildOfficeSearch(width); }); },
        .tools = [of](Renderer& renderer, float width) { return of([&](ViewerWindow& doc) { return doc.buildOffice(renderer, width); }); },
        .foot = [of](Renderer&, float width) { return of([&](ViewerWindow& doc) { return doc.buildOfficeFoot(width); }); },
    });
    return true;
  }

  // Null while the title shows.
  std::unique_ptr<Node> ViewerTabs::buildTabs() {
    if (!m_window.hasBars() || active() == nullptr) {
      return nullptr;
    }
    const float s = m_window.uiScale();
    const float high = Tokens::sizeControlM * s;
    const float pad = Tokens::spaceP8 * s;
    const float corner = Style::scaledRadius(Tokens::radiusR8, s);
    auto row = std::make_unique<TabRow>();
    row->least = kLeastWide * s;
    row->setDirection(FlexDirection::Horizontal);
    row->setAlign(FlexAlign::Center);
    row->setGap(Tokens::spaceP2 * s);
    for (const std::uint64_t id : m_set.tabs()) {
      const bool on = id == m_set.focused();
      if (on) {
        row->front = row->tabs.size();
      }
      const std::string title = m_docs.at(id)->title();
      auto tab = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s,
                          .fill = on ? colorSpecFromRole(ColorRole::Fill2) : clearColorSpec(), .radius = corner, .height = high});
      tab->setPadding(0.0F, Tokens::spaceP4 * s, 0.0F, pad);
      Label* name = nullptr;
      tab->addChild(ui::label({.out = &name, .text = title, .fontSize = Style::fontSizeBody * s, .fontWeight = on ? FontWeight::SemiBold : FontWeight::Normal,
                               .color = colorSpecFromRole(on ? ColorRole::Label1 : ColorRole::Label2), .maxWidth = (on ? kActiveWide : kOtherWide) * s,
                               .maxLines = 1, .ellipsize = TextEllipsize::End}));
      // The dot of what is not saved and the cross stand at one place: the cross while the pointer is on the tab.
      const float side = Tokens::sizeControlS * s;
      auto end = ui::node({.width = side, .height = side});
      const float size = 7.0F * s;
      auto dot = std::make_unique<UnsavedDot>(m_unsavedDots, id);
      dot->setFill(colorSpecFromRole(ColorRole::Accent));
      dot->setRadius(size / 2.0F);
      dot->setSize(size, size);
      dot->setPosition((side - size) / 2.0F, (side - size) / 2.0F);
      dot->setHitTestVisible(false);
      dot->setVisible(m_docs.at(id)->unsaved());
      Node* mark = end->addChild(std::move(dot));
      Button* close = nullptr;
      end->addChild(ui::button({.out = &close, .glyph = std::string("x"), .glyphSize = Tokens::sizeSymbolInline * s, .variant = ButtonVariant::Ghost,
                                .tooltip = i18n::tr("viewer.tabs.close"), .radius = side / 2.0F, .width = side, .height = side, .onClick = [this, id] {
                                  DeferredCall::callLaterIfAlive(m_alive, [this, id] { closeRows({id}); });
                                }}));
      close->setOpacity(0.0F);
      auto area = ui::inputArea({.cursorShape = ::CursorShape::Pointer, .participatesInLayout = false});
      wireDocument(*area, *tab, id);
      const auto hover = [mark, close](bool over) {
        close->setOpacity(over ? 1.0F : 0.0F);
        mark->setOpacity(over ? 0.0F : 1.0F);
      };
      area->setOnEnter([hover](const InputArea::PointerData&) { hover(true); });
      area->setOnLeave([hover] { hover(false); });
      close->setOnEnter([hover] { hover(true); });
      close->setOnLeave([hover] { hover(false); });
      Accessible& a = area->accessibleState();
      a.role = AccessibleRole::Tab;
      a.name = title;
      a.selected = on;
      tab->setCover(std::move(area));
      Node* cross = tab->addChild(std::move(end));
      if (on) {
        row->cross = cross;
      }
      row->tabs.push_back({.node = row->addChild(std::move(tab)), .name = name, .most = (on ? kActiveWide : kOtherWide) * s, .title = title,
                           .brief = std::filesystem::path(title).stem().string()});
    }
    row->addChild(ui::button({.out = &row->more, .text = i18n::tr("viewer.tabs.more", "count", m_set.tabs().size()), .glyph = std::string("chevron-down"), .fontSize = Style::fontSizeCaption * s,
                              .glyphSize = Tokens::sizeSymbolInline * s, .variant = ButtonVariant::Ghost, .paddingH = Tokens::spaceP8 * s, .radius = corner, .height = high,
                              .onClick = [this] { otherTabs(); }, .configure = [](Button& b) { b.setGlyphTrailing(true); }}));
    m_moreTabs = row->more;
    row->plus = row->addChild(ui::button({.out = &m_newTab, .glyph = std::string("plus"), .glyphSize = Tokens::sizeSymbolInline * s,
                                          .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.tabs.new"), .radius = corner, .width = high, .height = high,
                                          .onClick = [this] { newTabMenu(); }}));
    return row;
  }

  // Every file by name, as the row hides some.
  void ViewerTabs::otherTabs() {
    std::vector<ContextMenuControlEntry> entries;
    const std::vector<std::uint64_t> all = m_set.tabs();
    for (std::size_t i = 0; i < all.size(); ++i) {
      entries.push_back({.id = static_cast<std::int32_t>(i), .label = m_docs.at(all[i])->title(), .radio = true, .toggleState = all[i] == m_set.focused() ? 1 : 0});
    }
    menuUnder(m_moreTabs, std::move(entries), [this, all](std::int32_t i) {
      if (const auto at = static_cast<std::size_t>(i); at < all.size() && m_docs.contains(all[at])) {
        select(all[at]);
      }
    });
  }

  void ViewerTabs::newTabMenu() {
    std::vector<ContextMenuControlEntry> entries;
    for (const char* id : {"file.new", "file.open"}) {
      if (const auto* command = m_window.commands().find(id)) {
        entries.push_back({.id = static_cast<std::int32_t>(entries.size()), .label = command->label,
                           .shortcut = command->shortcut ? keyChordDisplayLabel(*command->shortcut) : std::string{},
                           .glyph = entries.empty() ? "file-plus" : "folder-open"});
      }
    }
    menuUnder(m_newTab, std::move(entries), [this](std::int32_t i) { m_window.commands().run(i == 0 ? "file.new" : "file.open"); });
  }

  void ViewerTabs::menuUnder(Node* button, std::vector<ContextMenuControlEntry> entries, std::function<void(std::int32_t)> picked) {
    float x = 0.0F;
    float y = 0.0F;
    Node::mapToScene(button, 0.0F, button->height(), x, y);
    m_window.openContextMenu(std::move(entries), x, y, [alive = std::weak_ptr<bool>(m_alive), picked = std::move(picked)](std::int32_t id) {
      if (!alive.expired()) {
        picked(id);
      }
    }, AppWindow::ContextMenuOrigin::Button);
  }

  // A press shows the document, a drag takes it to a half of a pane, a middle press closes it and a right one opens its menu.
  void ViewerTabs::wireDocument(InputArea& area, Node& row, std::uint64_t id) {
    enum class Phase : std::uint8_t { Idle, Pressed, Dragging, Dropped };
    struct Drag {
      Phase phase = Phase::Idle;
      float x = 0.0F;
      float y = 0.0F;
    };
    auto drag = std::make_shared<Drag>();
    area.setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_MIDDLE, BTN_RIGHT}));
    area.setOnPress([this, drag, node = &row, id](const InputArea::PointerData& d) {
      if (d.button != BTN_LEFT) {
        return;
      }
      if (d.pressed) {
        *drag = {.phase = Phase::Pressed, .x = d.sceneX, .y = d.sceneY};
        // A drag whose row went away mid-drag never dropped: its ghost goes now.
        if (std::exchange(m_dragGhost, false)) {
          m_window.clearDragGhost();
          m_split.showDropPreview({});
        }
        return;
      }
      const bool dropped = drag->phase == Phase::Dragging;
      drag->phase = dropped ? Phase::Dropped : Phase::Idle;
      if (dropped) {
        node->setOpacity(1.0F);
        rowDrag(id, true, d.sceneX, d.sceneY);
      }
    });
    area.setOnMotion([this, drag, node = &row, id, s = m_window.uiScale()](const InputArea::PointerData& d) {
      if (drag->phase == Phase::Pressed && std::hypot(d.sceneX - drag->x, d.sceneY - drag->y) > Tokens::spaceP4 * s) {
        drag->phase = Phase::Dragging;
        node->setOpacity(Tokens::componentSplitDragSourceOpacity);
      }
      if (drag->phase == Phase::Dragging) {
        rowDrag(id, false, d.sceneX, d.sceneY);
      }
    });
    area.setOnClick([this, drag, id](const InputArea::PointerData& d) {
      if (d.button == BTN_RIGHT) {
        openRowMenu(id, d.sceneX, d.sceneY);
      } else if (d.button == BTN_MIDDLE) {
        DeferredCall::callLaterIfAlive(m_alive, [this, id] { closeRows({id}); });
      } else if (d.button == BTN_LEFT && std::exchange(drag->phase, Phase::Idle) != Phase::Dropped) {
        DeferredCall::callLaterIfAlive(m_alive, [this, id] {
          if (m_docs.contains(id)) {
            clickRow(id);
            m_window.sidebarChosen();
          }
        });
      }
    });
  }

} // namespace viewer
