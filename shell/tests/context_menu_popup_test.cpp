#include "core/deferred_call.h"
#include "render/render_context.h"
#include "shell/panel/panel.h"
#include "shell/panel/panel_manager.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/context_menu_popup.h"
#include "wayland/popup_surface.h"
#include "wayland/wayland_connection.h"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

class ContextMenuPopupTestAccess {
public:
  // Mount the real menu control without a GPU or compositor. The public popup
  // still owns the surface, animation, keyboard dispatch and deferred work.
  static void mountRows(ContextMenuPopup& popup, RenderContext& context, std::vector<ContextMenuControlEntry> entries) {
    auto rows = std::make_unique<ContextMenuControl>();
    rows->setEntries(std::move(entries));
    rows->setOnActivate([&popup](const auto& entry) { popup.deferActivation(entry); });
    ScaledRenderer renderer(context, 1.0F);
    rows->layout(renderer);
    rows->setHighlightedIndex(0);
    popup.m_menu = rows.get();
    popup.m_sceneRoot = std::move(rows);
  }

  static ContextMenuPopup& child(ContextMenuPopup& popup) { return *popup.m_child; }
  static std::size_t highlighted(const ContextMenuPopup& popup) { return popup.m_menu->highlightedIndex(); }
};

namespace {

  class MenuTestSurface final : public PopupSurface {
  public:
    using PopupSurface::PopupSurface;

    bool initialize(const PopupParent&, PopupSurfaceConfig) override {
      setRunning(true);
      return true;
    }

    void setDismissedCallback(std::function<void()> callback) override { m_dismiss = std::move(callback); }
    void compositorDismiss() {
      setRunning(false);
      if (auto callback = std::exchange(m_dismiss, {})) {
        callback();
      }
    }

  private:
    std::function<void()> m_dismiss;
  };

  class MenuTestDisplay final : public WaylandConnection {
  public:
    std::unique_ptr<Popup> createPopup() override {
      ++createdPopups;
      return std::make_unique<MenuTestSurface>(*this);
    }
    int createdPopups = 0;
  };

  void press(std::uint32_t key) {
    TEST_CHECK(ContextMenuPopup::dispatchKeyboardEvent({.sym = key, .pressed = true}));
  }

  void openMenu(ContextMenuPopup& popup, RenderContext& context, const std::vector<ContextMenuControlEntry>& entries) {
    popup.open({.entries = entries, .menuWidth = 220.0F, .grow = false});
    TEST_CHECK(popup.isOpen());
    ContextMenuPopupTestAccess::mountRows(popup, context, entries);
  }

  void drainDeferredCalls() {
    for (auto callbacks = DeferredCall::takePending(); !callbacks.empty(); callbacks = DeferredCall::takePending()) {
      for (auto& callback : callbacks) {
        callback();
      }
    }
  }

  class PopupOwningPanel final : public Panel {
  public:
    PopupOwningPanel(MenuTestDisplay& display, RenderContext& context, int& activations) : m_popup(display, context) {
      m_popup.setOnActivate([&activations](const ContextMenuControlEntry&) { ++activations; });
      openMenu(m_popup, context, {{.id = 2, .label = "Delete"}});
    }

    void create() override {}
    [[nodiscard]] float preferredWidth() const override { return 1.0F; }
    [[nodiscard]] float preferredHeight() const override { return 1.0F; }

    void queueActivation() { press(XKB_KEY_Return); }

  protected:
    void doLayout(Renderer&, float, float) override {}

  private:
    ContextMenuPopup m_popup;
  };

} // namespace

TEST_MAIN(context_menu_popup) {
  MenuTestDisplay display;
  RenderContext context;
  context.initializeText();

  const std::vector<ContextMenuControlEntry> first{{.id = 1, .label = "Copy"}};
  const std::vector<ContextMenuControlEntry> replacement{{.id = 2, .label = "Paste"}};
  const std::vector<ContextMenuControlEntry> submenu{{.id = 3, .label = "Move", .hasSubmenu = true, .children = first}};
  std::vector<int> picked;

  for (const auto secondKey : {XKB_KEY_Return, XKB_KEY_Escape}) {
    ContextMenuPopup popup(display, context);
    popup.setOnActivate([&](const auto& entry) { picked.push_back(entry.id); });
    popup.setOnNavigate([&](int) { openMenu(popup, context, replacement); });
    openMenu(popup, context, first);
    // Both events are in one input dispatch. The menu bar replaces the popup
    // from its queued navigation callback before the old selection/close drains.
    press(XKB_KEY_Left);
    press(secondKey);
    drainDeferredCalls();
    TEST_CHECK(popup.isOpen() && picked.empty());

    // The replacement still accepts a selection, exactly once after closing. No animation frame runs in this test:
    // the pick must not wait for the way out.
    press(XKB_KEY_Return);
    drainDeferredCalls();
    TEST_CHECK(!popup.isOpen() && picked == std::vector<int>{2});
    picked.clear();
  }

  // A row's own key picks it, whichever row is selected.
  {
    ContextMenuPopup popup(display, context);
    popup.setOnActivate([&](const auto& entry) { picked.push_back(entry.id); });
    popup.setRowForKey([](std::uint32_t sym, std::uint32_t) {
      return sym == XKB_KEY_period ? std::optional<std::size_t>(1) : std::nullopt;
    });
    openMenu(popup, context, {{.id = 1, .label = "Look on Flathub"}, {.id = 2, .label = "Don't Ask Again"}});
    press(XKB_KEY_period);
    drainDeferredCalls();
    TEST_CHECK(!popup.isOpen() && picked == std::vector<int>{2});
    picked.clear();
  }

  {
    ContextMenuPopup popup(display, context);
    popup.setOnActivate([&](const auto& entry) { picked.push_back(entry.id); });
    openMenu(popup, context, first);
    press(XKB_KEY_Return);
    openMenu(popup, context, replacement);
    drainDeferredCalls();
    TEST_CHECK(popup.isOpen() && picked.empty());
  }

  for (const bool compositorDismissal : {false, true}) {
    ContextMenuPopup popup(display, context);
    popup.setOnActivate([&](const auto& entry) { picked.push_back(entry.id); });
    openMenu(popup, context, first);
    press(XKB_KEY_Return);
    if (compositorDismissal) {
      dynamic_cast<MenuTestSurface*>(popup.surface())->compositorDismiss();
    } else {
      popup.close();
    }
    drainDeferredCalls();
    TEST_CHECK(!popup.isOpen());
    TEST_CHECK(compositorDismissal ? picked.empty() : picked == std::vector<int>{1});
    picked.clear();
  }

  for (const bool dismissAfterEscape : {false, true}) {
    ContextMenuPopup popup(display, context);
    popup.setOnNavigate([&](int) { openMenu(popup, context, replacement); });
    openMenu(popup, context, first);
    const int before = display.createdPopups;
    press(XKB_KEY_Left);
    if (dismissAfterEscape) {
      press(XKB_KEY_Escape);
    }
    auto* surface = dynamic_cast<MenuTestSurface*>(popup.surface());
    TEST_CHECK(surface != nullptr);
    surface->compositorDismiss();
    drainDeferredCalls();
    TEST_CHECK(!popup.isOpen() && display.createdPopups == before);
  }

  for (const bool dismiss : {false, true}) {
    ContextMenuPopup popup(display, context);
    popup.setOnActivate([&](const auto& entry) {
      TEST_CHECK(!popup.isOpen());
      picked.push_back(entry.id);
    });
    openMenu(popup, context, submenu);
    press(XKB_KEY_Right);
    auto& child = ContextMenuPopupTestAccess::child(popup);
    ContextMenuPopupTestAccess::mountRows(child, context, first);
    press(XKB_KEY_Return);
    if (dismiss) {
      dynamic_cast<MenuTestSurface*>(child.surface())->compositorDismiss();
    }
    drainDeferredCalls();
    TEST_CHECK(!popup.isOpen());
    TEST_CHECK(dismiss ? picked.empty() : picked == std::vector<int>{1});
    picked.clear();
  }

  {
    ContextMenuPopup popup(display, context);
    ContextMenuPopup::SubmenuReady ready;
    popup.setSubmenuLoader([&](int, auto callback) { ready = std::move(callback); }, {});
    openMenu(popup, context, submenu);
    press(XKB_KEY_Right);
    TEST_CHECK(ready);
    const int before = display.createdPopups;
    dynamic_cast<MenuTestSurface*>(popup.surface())->compositorDismiss();
    ready(first);
    drainDeferredCalls();
    TEST_CHECK(!popup.isOpen() && display.createdPopups == before);
  }

  // An app adds a row above the highlighted one while its submenu is open: both stay with their row, and a pick
  // returns the id the app sent last.
  {
    ContextMenuPopup popup(display, context);
    std::vector<int> closed;
    popup.setOnActivate([&](const auto& entry) { picked.push_back(entry.id); });
    popup.setSubmenuLoader(
        [&](int, auto ready) { ready(first); }, [&](int id) { closed.push_back(id); }
    );
    openMenu(popup, context, submenu);
    press(XKB_KEY_Right);
    popup.updateEntries({{.id = 9, .label = "New"}, submenu.front()});
    TEST_CHECK(ContextMenuPopupTestAccess::highlighted(popup) == 1);
    auto& child = ContextMenuPopupTestAccess::child(popup);
    TEST_CHECK(child.isOpen() && closed.empty());
    ContextMenuPopupTestAccess::mountRows(child, context, first);
    popup.updateSubmenu(3, {{.id = 7, .label = "Copy"}});
    ContextMenuPopupTestAccess::mountRows(child, context, {{.id = 7, .label = "Copy"}});

    // The row that owns the submenu goes away: the submenu goes with it, the menu stays.
    popup.updateEntries({{.id = 9, .label = "New"}});
    TEST_CHECK(popup.isOpen() && !child.isOpen() && closed == std::vector<int>{3});
    press(XKB_KEY_Down);
    press(XKB_KEY_Return);
    drainDeferredCalls();
    TEST_CHECK(!popup.isOpen() && picked == std::vector<int>{9});
    picked.clear();
  }

  // Plugin unregistration destroys its popup before the deferred activation,
  // which must neither dereference it nor invoke its action.
  int activations = 0;
  {
    PanelManager panels;
    auto panel = std::make_unique<PopupOwningPanel>(display, context, activations);
    panel->queueActivation();
    panels.registerPanel("test/plugin:panel", std::move(panel));
    panels.unregisterPanel("test/plugin:panel");
  }
  drainDeferredCalls();
  TEST_CHECK(activations == 0);
  return 0;
}
