#include "shell/launcher/launcher_panel.h"

#include "config/shadow_settings.h"
#include "net/uri.h"
#include "shell/launcher/launcher_adapters.h"
#include "shell/launcher/launcher_panel_detail.h"
#include "core/deferred_call.h"
#include "core/files/file_info.h"
#include "render/render_context.h"
#include "ui/builders.h"
#include "ui/controls/image.h"
#include "ui/controls/virtual_grid_view.h"
#include "ui/controls/virtual_list_view.h"
#include "ui/files/file_icon.h"
#include "wayland/drag_and_drop.h"
#include "wayland/drag_icon_surface.h"
#include "wayland/wayland_connection.h"
#include "wayland/wayland_seat.h"
#include "tokens/menu.h"

#include <cmath>

#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon.h>


bool LauncherPanel::handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) {
  if (!pressed) {
    m_confirm.keyReleased();
    return false;
  }
  if (preedit) {
    return false;
  }
  auto& dispatcher = PanelManager::instance().inputDispatcher();
  if (dispatcher.focusedArea() == nullptr && m_ui.input != nullptr) { // a press on bare glass took it
    dispatcher.setFocus(m_ui.input->inputArea());
    if (isPlainPrintableKey(xkb_keysym_to_utf32(sym), modifiers, preedit)) {
      return false; // the field types it: Space is also the key that opens
    }
  }
  if (m_actions.open) {
    return handleActionsKey(sym, modifiers);
  }
  if (m_adjusting.has_value() && handleAdjustingKey(sym, modifiers)) {
    return true;
  }

  const bool nextCategory = KeybindMatcher::matches(KeybindAction::CategoryNext, sym, modifiers);
  if ((nextCategory || KeybindMatcher::matches(KeybindAction::CategoryPrevious, sym, modifiers))
      && !m_categoryFilterSlots.empty() && !filesScope() && modeProviderId().empty()) {
    const std::size_t count = m_categoryFilterSlots.size();
    setActiveCategorySlot((m_activeCategorySlotIndex + (nextCategory ? 1 : count - 1)) % count);
    return true;
  }

  InputArea* const focused = dispatcher.focusedArea();
  if (focused != nullptr) {
    const bool onInput = (m_ui.input != nullptr && focused == m_ui.input->inputArea());
    const bool inResults = (m_ui.grid != nullptr && isDescendantOf(focused, m_ui.grid))
        || (m_ui.launcherSections != nullptr && isDescendantOf(focused, m_ui.launcherSections));
    if (!onInput && !inResults) {
      return false;
    }
  }

  if (m_ui.categoryFilter != nullptr && m_ui.categoryFilter->visible() && focused == m_ui.categoryFilter->focusArea()) {
    return false;
  }

  return handleKeyEvent(sym, modifiers);
}

bool LauncherPanel::openMenu(
    std::vector<ContextMenuControlEntry> entries, float anchorX, float anchorY,
    std::function<void(const ContextMenuControlEntry&)> onActivate, bool fromKeyboard,
    std::function<std::optional<std::size_t>(std::uint32_t sym, std::uint32_t modifiers)> rowForKey
) {
  WaylandConnection* wl = PanelManager::instance().wayland();
  RenderContext* rc = PanelManager::instance().renderContext();
  if (wl == nullptr || rc == nullptr) {
    return false;
  }
  const auto parentCtx = PanelManager::instance().fallbackPopupParentContext();
  if (!parentCtx.has_value()) {
    return false;
  }
  if (m_actionsMenu == nullptr) {
    m_actionsMenu = std::make_unique<ContextMenuPopup>(*wl, *rc);
  }
  const float scale = contentScale();
  constexpr float kMenuWidth = 240.0F;
  const float minMenuWidth = kMenuWidth * scale;
  if (m_config != nullptr) {
    m_actionsMenu->setShadowConfig(shadowSettings(m_config->config()));
  }
  PanelManager::instance().beginAttachedPopup(parentCtx->surface);
  PanelManager::instance().setActivePopup(m_actionsMenu.get());
  m_actionsMenu->setOnDismissed([parentSurface = parentCtx->surface] {
    PanelManager::instance().clearActivePopup();
    PanelManager::instance().endAttachedPopup(parentSurface);
  });
  m_actionsMenu->setOnActivate(std::move(onActivate));
  m_actionsMenu->setRowForKey(std::move(rowForKey));

  const float inset = std::round(std::max(4.0F, Style::spaceXs * scale));
  const auto ax = static_cast<std::int32_t>(std::round(anchorX - inset));
  const auto ay = static_cast<std::int32_t>(std::round(anchorY - inset));
  const auto aw = static_cast<std::int32_t>(std::round(inset * 2.0F));
  const auto ah = static_cast<std::int32_t>(std::round(inset * 2.0F));

  m_actionsMenu->open(
      ContextMenuPopupRequest{
          .entries = std::move(entries),
          .minMenuWidth = minMenuWidth,
          .maxMenuWidth = Tokens::componentMenuMaxWidth * scale,
          .contentScale = scale,
          .maxVisible = 12,
          .initialHighlight = fromKeyboard ? 0 : static_cast<std::size_t>(-1),
          .anchor =
              PopupAnchorRect{
                  .x = ax,
                  .y = ay,
                  .width = std::max(1, aw),
                  .height = std::max(1, ah),
              },
          .parent = PopupParent{.surface = parentCtx->surface, .output = parentCtx->output},
      }
  );
  return true;
}

void LauncherPanel::activateAt(std::size_t index) {
  if (index >= m_results.size()) {
    return;
  }
  selectResult(index, false);
  activateSelected();
}

void LauncherPanel::openDefaultFiles(const Node& source) {
  if (!m_defaultFiles) {
    return;
  }
  const auto target = m_defaultFiles();
  const auto provider = std::ranges::find(m_providers, kApplicationsProviderId, [](const auto& p) { return p->id(); });
  auto* app = provider == m_providers.end() ? nullptr : dynamic_cast<LauncherAppRole*>(provider->get());
  if (!target.has_value() || app == nullptr) {
    return;
  }
  PanelManager::instance().launchFrom(source);
  app->launchEntry(target->entry, target->action ? &*target->action : nullptr);
  const auto result = std::ranges::find_if(m_allResults, [&](const LauncherResult& r) {
    return r.providerId == kApplicationsProviderId && r.desktopActionId.empty() && r.desktopEntryPath == target->entry.path;
  });
  if (result != m_allResults.end()) {
    finishActivation(**provider, result->id, false, true);
    return;
  }
  PanelManager::instance().closePanel(false);
  if (m_onAppLaunch) {
    m_onAppLaunch();
  }
}

void LauncherPanel::activateSelected() {
  if (m_selectedIndex >= m_results.size()) {
    return;
  }

  const auto& result = m_results[m_selectedIndex];
  if (result.providerId == "Files" && result.id == LauncherFilesRole::kShowAllId) {
    setFilesScope(true);
    return;
  }
  if (result.providerId == kPastSearchProviderId) {
    setQuery(std::string(result.id));
    return;
  }
  if (result.providerId == kProviderOverviewProviderId && result.id.starts_with(kProviderOverviewResultPrefix)) {
    std::string prefix = result.id.substr(kProviderOverviewResultPrefix.size());
    if (!prefix.empty()) {
      prefix += ' ';
    }
    if (m_ui.input != nullptr) {
      m_ui.input->setValue(prefix);
    }
    if (m_ui.grid != nullptr) {
      m_ui.grid->scrollView().setScrollOffset(0.0F);
    }
    onInputChanged(prefix);
    return;
  }

  if (result.control.has_value()) {
    activateControl(m_selectedIndex);
    return;
  }

  // Dispatch only to the provider that produced this result. Providers can use
  // overlapping id shapes, so probing every provider risks side effects.
  for (auto& provider : m_providers) {
    if (provider->id() != std::string_view(result.providerId)) {
      continue;
    }

    if (provider->asksAgain(result) && !confirmPick(m_selectedIndex, result.id)) {
      return;
    }
    if (provider->opensWindow(result)) {
      const Node* cell = m_ui.launcherSections != nullptr && m_ui.launcherSections->visible()
          ? sectionCellForResult(*m_ui.launcherSections, m_selectedIndex)
          : nullptr;
      if (cell == nullptr && m_ui.grid != nullptr) {
        cell = m_ui.grid->nodeForIndex(m_selectedIndex);
      }
      const Node* icon = cell != nullptr ? cellIcon(*cell) : nullptr;
      if (icon != nullptr) {
        PanelManager::instance().launchFrom(*icon);
      } else {
        kLog.debug("launch from: no icon cell for result {}", m_selectedIndex);
      }
    }
    if (!provider->activate(result)) {
      return;
    }

    finishActivation(*provider, result.id, provider->supportsAutoPaste(), !result.desktopEntryPath.empty());
    return;
  }
}

void LauncherPanel::showKeyFocus() {
  if (InputDispatcher* dispatcher = InputDispatcher::owning(m_ui.input); dispatcher != nullptr) {
    dispatcher->setKeyboardFocus(dispatcher->focusedArea());
  }
}

bool LauncherPanel::openSelectedActions() {
  float anchorX = 0.0F;
  float anchorY = 0.0F;
  if (shouldUseLauncherSections() && m_launcherSectionsAdapter != nullptr && m_ui.launcherSections != nullptr) {
    Node::absolutePosition(m_ui.launcherSections, anchorX, anchorY);
    anchorX += m_ui.launcherSections->width() * 0.5F;
    anchorY += m_ui.launcherSections->height() * 0.5F;
  } else if (m_ui.grid != nullptr && !m_ui.grid->absoluteAnchorForIndex(m_selectedIndex, anchorX, anchorY)) {
    Node::absolutePosition(m_ui.grid, anchorX, anchorY);
    anchorX += m_ui.grid->width() * 0.5F;
    anchorY += m_ui.grid->height() * 0.5F;
  }
  return openActionsMenu(m_selectedIndex, anchorX, anchorY, true);
}

bool LauncherPanel::handleKeyEvent(std::uint32_t sym, std::uint32_t modifiers) {
  if (m_actions.open) {
    return handleActionsKey(sym, modifiers);
  }
  if (m_adjusting.has_value() && handleAdjustingKey(sym, modifiers)) {
    return true;
  }
  const bool sectionNav =
      shouldUseLauncherSections() && m_launcherSectionsAdapter != nullptr && m_ui.launcherSections != nullptr;
  const bool gridNav = !sectionNav && m_usingAppGrid && m_ui.grid != nullptr;
  if (filesScope() && sym == XKB_KEY_BackSpace && m_query.empty()) {
    setFilesScope(false);
    return true;
  }
  if (!m_view.quicklink().empty() && m_query.empty()) {
    if (sym == XKB_KEY_BackSpace) {
      leaveQuicklink(std::string(m_view.quicklink()));
      return true;
    }
    if (KeybindMatcher::matches(KeybindAction::Cancel, sym, modifiers)) {
      leaveQuicklink({});
      return true;
    }
  }
  if (!m_query.empty() && KeybindMatcher::matches(KeybindAction::Cancel, sym, modifiers)) {
    setQuery("");
    return true;
  }
  const int columns = gridNav ? static_cast<int>(std::max<std::size_t>(1, m_ui.grid->layoutColumnCount())) : 1;

  const auto moveSelection = [this](int delta) {
    if (m_results.empty()) {
      return;
    }
    const int last = static_cast<int>(m_results.size() - 1);
    const int next = std::clamp(static_cast<int>(m_selectedIndex) + delta, 0, last);
    if (next == static_cast<int>(m_selectedIndex)) {
      return;
    }
    showKeyFocus();
    selectResult(static_cast<std::size_t>(next), true);
  };

  // False when the selection stayed, so Left and Right can move the text cursor instead.
  const auto moveSectionSelection = [this](bool vertical, int direction, std::size_t rows) {
    if (m_launcherSectionsAdapter == nullptr || m_results.empty()) {
      return false;
    }
    const std::optional<std::size_t> next = vertical
        ? m_launcherSectionsAdapter->moveVertical(m_selectedIndex, direction, rows)
        : m_launcherSectionsAdapter->moveHorizontal(m_selectedIndex, direction);
    if (!next.has_value() || *next == m_selectedIndex) {
      return false;
    }
    showKeyFocus();
    selectResult(*next, true);
    return true;
  };

  if (sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab) {
    const bool back = sym == XKB_KEY_ISO_Left_Tab || (modifiers & KeyMod::Shift) != 0;
    // Ctrl+Tab steps inside the mode (file kinds, provider tabs); Tab steps search -> the 4 mode drops, as the buttons.
    if ((modifiers & KeyMod::Ctrl) != 0) {
      if (filesScope()) {
        setFilesKind(m_kindIndex + (back ? kFileKinds.size() - 1 : 1));
      } else if (!modeProviderId().empty()) {
        cycleMode(back ? -1 : 1);
      }
      return true;
    }
    constexpr std::size_t kRing = 5;
    std::size_t current = 0;
    for (std::size_t i = 0; i + 1 < kRing; ++i) {
      if (modeDropOn(i)) {
        current = i + 1;
      }
    }
    const std::size_t next = (current + (back ? kRing - 1 : 1)) % kRing;
    toggleModeDrop(next == 0 ? current - 1 : next - 1);
    return true;
  }

  if (KeySymbol::isPageUp(sym)) {
    if (sectionNav) {
      const std::size_t rows = m_launcherSectionsAdapter->estimatedVisibleApplicationRows(
          m_ui.launcherSections->scrollView().contentViewportHeight()
      );
      moveSectionSelection(true, -1, rows);
      return true;
    }
    const int stride = m_ui.grid != nullptr ? static_cast<int>(m_ui.grid->pageItemStride()) : 1;
    moveSelection(-stride);
    return true;
  }

  if (KeySymbol::isPageDown(sym)) {
    if (sectionNav) {
      const std::size_t rows = m_launcherSectionsAdapter->estimatedVisibleApplicationRows(
          m_ui.launcherSections->scrollView().contentViewportHeight()
      );
      moveSectionSelection(true, 1, rows);
      return true;
    }
    const int stride = m_ui.grid != nullptr ? static_cast<int>(m_ui.grid->pageItemStride()) : 1;
    moveSelection(stride);
    return true;
  }

  if (KeybindMatcher::matches(KeybindAction::Up, sym, modifiers)) {
    if (m_selectedIndex == 0 && suggesting()) {
      closeSuggestions();
      return true;
    }
    if (m_selectedIndex == 0 && recallSearch()) {
      return true;
    }
    if (sectionNav) {
      moveSectionSelection(true, -1, 1);
      return true;
    }
    moveSelection(gridNav ? -columns : -1);
    return true;
  }

  if (KeybindMatcher::matches(KeybindAction::Down, sym, modifiers)) {
    if (openSuggestions()) {
      return true;
    }
    if (sectionNav) {
      moveSectionSelection(true, 1, 1);
      return true;
    }
    moveSelection(gridNav ? columns : 1);
    return true;
  }

  if ((gridNav || sectionNav) && KeybindMatcher::matches(KeybindAction::Left, sym, modifiers)) {
    if (sectionNav) {
      return moveSectionSelection(false, -1, 1);
    }
    moveSelection(-1);
    return true;
  }

  // Right at the end of the text goes into the selected folder.
  if (KeybindMatcher::matches(KeybindAction::Right, sym, modifiers) && m_selectedIndex < m_results.size()
      && m_results[m_selectedIndex].providerId == "Files" && m_ui.input != nullptr && !m_ui.input->hasSelection()
      && m_ui.input->caret() >= m_ui.input->value().size() && runAction(m_selectedIndex, "look-inside")) {
    return true;
  }

  if ((gridNav || sectionNav) && KeybindMatcher::matches(KeybindAction::Right, sym, modifiers)) {
    if (sectionNav) {
      return moveSectionSelection(false, 1, 1);
    }
    moveSelection(1);
    return true;
  }

  // Validate+Shift or Ctrl+K (the key hint) opens the actions of the selected result. Menu navigation uses the
  // Up/Down/Validate/Cancel keybinds.
  if (((modifiers & KeyMod::Shift) != 0
       && KeybindMatcher::matches(KeybindAction::Validate, sym, modifiers & ~KeyMod::Shift))
      || (modifiers == KeyMod::Ctrl && (sym == XKB_KEY_k || sym == XKB_KEY_K))) {
    return openSelectedActions();
  }

  // Validate+Ctrl runs the second action; Ctrl+C, Ctrl+Y, Ctrl+. and Ctrl+Delete run the action that carries the key.
  if ((modifiers & KeyMod::Ctrl) != 0
      && KeybindMatcher::matches(KeybindAction::Validate, sym, modifiers & ~KeyMod::Ctrl)) {
    return runSecondAction(m_selectedIndex);
  }
  const launcher_actions::TextState text{
      .selection = m_ui.input != nullptr && m_ui.input->hasSelection(),
      .caretAtEnd = m_ui.input == nullptr || m_ui.input->caret() >= m_ui.input->value().size(),
  };
  if (const LauncherActionKey key = launcher_actions::keyFor(sym, modifiers, text); key != LauncherActionKey::None) {
    return runActionKey(m_selectedIndex, key);
  }

  if (KeybindMatcher::matches(KeybindAction::Validate, sym, modifiers)) {
    activateSelected();
    return true;
  }

  return false;
}

bool LauncherPanel::interceptPointerEvent(const PointerEvent& event, float width, float height) {
  if (event.type == PointerEvent::Type::Button && event.button == BTN_LEFT) {
    if (event.pressed) {
      m_confirm.keyReleased(); // a new press, not a held one
    }
    // Only a press on a result row arms it (not the search field); the scene selects that row after this, and the
    // first motion reads it.
    const auto onResults = [&](const Node* view) {
      if (view == nullptr || !view->visible() || view->width() <= 0.0F) {
        return false;
      }
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(view, x, y);
      return event.sx >= x && event.sx < x + view->width() && event.sy >= y && event.sy < y + view->height();
    };
    m_dragArmed = event.pressed && (onResults(m_ui.launcherSections) || onResults(m_ui.grid));
    if (event.pressed) {
      kLog.debug("launcher press {:.0f},{:.0f} on results {}", event.sx, event.sy, m_dragArmed);
    }
    m_dragIndex.reset();
    m_dragSerial = event.serial;
    return false;
  }
  if (event.type == PointerEvent::Type::Enter && m_selectedIndex < m_results.size()) {
    // Test hook (E2E desktop_shortcuts.sh): where the selected row is, in surface coordinates.
    const Node* cell = m_ui.launcherSections != nullptr && m_ui.launcherSections->visible()
        ? sectionCellForResult(*m_ui.launcherSections, m_selectedIndex)
        : nullptr;
    if (cell == nullptr && m_ui.grid != nullptr) {
      cell = m_ui.grid->nodeForIndex(m_selectedIndex);
    }
    if (cell != nullptr) {
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(cell, x, y);
      kLog.debug("launcher selected row {} at {:.0f},{:.0f} {} {} {} {}", Private{m_results[m_selectedIndex].title}, event.sx,
                 event.sy, x, y, cell->width(), cell->height());
    }
  }
  if (event.type != PointerEvent::Type::Motion || !m_dragArmed) {
    return false;
  }
  if (!m_dragIndex.has_value()) {
    m_dragIndex = m_selectedIndex;
  }
  // Inside the launcher a drag reorders pinned apps or swipes grid pages; past its edge it carries the app or file out.
  const bool outside = event.sx < 0.0 || event.sy < 0.0 || event.sx >= width || event.sy >= height;
  if (outside) {
    kLog.debug("launcher drag left the panel with row {}", *m_dragIndex);
  }
  if (!outside || *m_dragIndex >= m_results.size() || dragPath(m_results[*m_dragIndex]).empty()) {
    return false;
  }
  m_dragArmed = false;
  startResultDrag(m_results[*m_dragIndex]);
  return true;
}

std::string LauncherPanel::dragPath(const LauncherResult& result) {
  const bool file = result.providerId == "Files" && result.id.starts_with('/');
  return file ? result.id : result.desktopEntryPath;
}

void LauncherPanel::startResultDrag(const LauncherResult& result) {
  WaylandConnection* wl = PanelManager::instance().wayland();
  RenderContext* rc = PanelManager::instance().renderContext();
  wl_surface* origin = PanelManager::instance().wlSurface();
  DragAndDrop* dnd = wl != nullptr ? wl->dragAndDrop() : nullptr;
  if (dnd == nullptr || rc == nullptr || origin == nullptr) {
    return;
  }
  const std::string path = dragPath(result);
  const bool app = path == result.desktopEntryPath;
  const std::string uris = uri::joinUriList({uri::fileUri(path)});
  // Drag image: the app icon, a file's picture or its Files icon, at the 64 desktop icon size.
  constexpr int kIcon = 64;
  m_dragIcon.reset();
  m_dragImage.reset();
  if (!app || !result.iconPath.empty()) {
    auto icon = std::make_unique<DragIconSurface>(*wl, kIcon, kIcon, std::max(1, static_cast<int>(std::ceil(contentScale()))));
    icon->setRenderContext(rc);
    m_dragImage = ui::node({});
    m_dragImage->setSize(static_cast<float>(kIcon), static_cast<float>(kIcon));
    icon->setPrepareFrameCallback([this, rc, raw = icon.get(), file = result.iconPath, path, loaded = false](bool, bool) mutable {
      rc->makeCurrent(raw->renderTarget());
      if (loaded || m_dragImage == nullptr) {
        return;
      }
      loaded = true;
      if (file.empty()) {
        if (const auto info = statFile(path)) {
          auto drawn = std::make_unique<FileIcon>(static_cast<float>(kIcon));
          drawn->setParticipatesInLayout(false);
          drawn->bind(raw->renderTarget().renderer(), *info, path, nullptr);
          drawn->layout(raw->renderTarget().renderer());
          m_dragImage->addChild(std::move(drawn));
        }
      } else {
        auto image = ui::image({.fit = ImageFit::Contain, .width = static_cast<float>(kIcon),
                                .height = static_cast<float>(kIcon), .participatesInLayout = false});
        if (image->load(raw->renderTarget().renderer(), file, {.targetSize = kIcon, .mipmap = true})
            != ImageLoad::Failed) {
          m_dragImage->addChild(std::move(image));
        }
      }
    });
    icon->setSceneRoot(m_dragImage.get());
    if (icon->initialize()) {
      m_dragIcon = std::move(icon);
    }
  }
  // The shield under the launcher would take the drop: the desktop must see the drag.
  PanelManager::instance().dropClickShield();
  const bool started = dnd->startDrag(
      origin, m_dragSerial,
      {.mimeTypes = {uri::kUriListMime, "text/plain;charset=utf-8", "text/plain"},
       .data = [uris, path](const std::string& mime) { return mime == uri::kUriListMime ? uris : path; },
       .actions = DragAndDrop::Copy,
       .icon = m_dragIcon != nullptr ? m_dragIcon->wlSurface() : nullptr,
       .finished =
           [this](std::uint32_t /*action*/, bool dropped) {
             kLog.debug("launcher drag ended dropped {}", dropped);
             // The compositor may still draw the icon this frame: drop it after. The launcher closes either way
             // (Launchpad does): its outside-click shield is gone.
             DeferredCall::callLaterIfAlive(m_alive, [this] {
               m_dragIcon.reset();
               m_dragImage.reset();
               PanelManager::instance().closePanel();
             });
           }}
  );
  kLog.debug("launcher {} drag {} {}", app ? "app" : "file", started ? "started" : "failed", path);
  if (!started) {
    m_dragIcon.reset();
    m_dragImage.reset();
    PanelManager::instance().closePanel();
  }
}
