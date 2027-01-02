#include "shell/dock_context_menu.h"

#include "compositors/compositor_platform.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/shadow_settings.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "dock/dock_settings.h"
#include "i18n/i18n.h"
#include "render/render_context.h"
#include "system/pinned_apps.h"
#include "app_catalog/desktop_entry.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/style.h"
#include "wayland/wayland_connection.h"
#include "compositors/wayland_toplevels.h"
#include "tokens/menu.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace shell::dock {
  namespace {

    constexpr Logger kLog("dock");

    constexpr float kMenuWidth = 240.0F;
    constexpr std::int32_t kMenuCloseId = -1;
    constexpr std::int32_t kMenuCloseAllId = -2;
    constexpr std::int32_t kMenuSeparatorId = -3;
    constexpr std::int32_t kMenuPinToggleId = -4;
    constexpr std::int32_t kMenuOpenTrashId = -5;
    constexpr std::int32_t kMenuHideTrashId = -6;
    constexpr std::int32_t kMenuDockSettingsId = -7;
    constexpr std::int32_t kMenuOpenFastGraphicsId = -8;
    constexpr std::int32_t kMenuAlwaysFastGraphicsId = -9;
    constexpr std::int32_t kMenuContinueOnPhoneId = -10;

    bool isWindowClosable(const ToplevelInfo& window) {
      if (window.handle != nullptr) {
        return true;
      }
      // Exact-identity ext toplevels close through `closeToplevelInfo` via the backend, without a wlr handle.
      return window.exactIdentity && !window.identifier.empty();
    }


  } // namespace

  DockPopup::DockPopup() = default;
  DockPopup::~DockPopup() = default;

  bool routePopupEvent(DockPopup& popup, const PointerEvent& event) {
    return popup.menu != nullptr && popup.menu->isOpen() && popup.menu->onPointerEvent(event);
  }

  namespace {
    // Shows `entries` as a menu beside `place`; `onActivate` gets the chosen entry id, then the menu closes.
    std::unique_ptr<DockPopup> showMenu(
        std::unique_ptr<DockPopup> menu, CompositorPlatform& platform, ConfigService& config,
        RenderContext& renderContext, Surface* parent, wl_output* output, const DockMenuPlace& place,
        std::vector<ContextMenuControlEntry> entries, const std::function<void(std::int32_t)>& onActivate,
        const std::function<void()>& closeMenu, std::function<void()> onFirstPresent = {}
    ) {
      if (parent == nullptr) {
        kLog.warn("dock: no dock surface for the item menu");
        return nullptr;
      }
      const float scale = std::max(0.1F, accessibilitySettings(config.config()).uiScale);

      menu->menu = std::make_unique<ContextMenuPopup>(platform.wayland(), renderContext);
      menu->menu->setShadowConfig(shadowSettings(config.config()));
      menu->menu->setOnActivate([onActivate](const ContextMenuControlEntry& e) { onActivate(e.id); });
      menu->menu->setOnDismissed([closeMenu, lifetime = std::weak_ptr<int>(menu->lifetime)] {
        DeferredCall::callLater([closeMenu, lifetime] {
          if (!lifetime.expired() && closeMenu) {
            closeMenu();
          }
        });
      });
      menu->menu->open(ContextMenuPopupRequest{
          .entries = std::move(entries),
          .minMenuWidth = kMenuWidth * scale,
          .maxMenuWidth = Tokens::componentMenuMaxWidth * scale,
          .contentScale = scale,
          .anchor = place.anchor,
          .parent = PopupParent{.surface = parent, .output = platform.wayland().outputId(output)},
          .inputSerial = platform.lastInputSerial(),
          .placement = ContextMenuPopup::edgePlacement(
              place.edge, static_cast<std::int32_t>(std::lround(Tokens::spaceChromeGap * scale))
          ),
          .onFirstPresent = std::move(onFirstPresent),
      });
      return menu->menu->isOpen() ? std::move(menu) : nullptr;
    }
  } // namespace

  std::unique_ptr<DockPopup> createItemMenu(
      CompositorPlatform& platform, ConfigService& config, RenderContext& renderContext,
      Surface* parent, wl_output* output, const DockMenuPlace& place, const DockSettings& dockConfig,
      const DesktopEntry& entry, const std::vector<ToplevelInfo>& windows, const DockMenuCallbacks& callbacks
  ) {
    auto menu = std::make_unique<DockPopup>();

    // Collect running windows for the close actions.
    menu->windows = windows;

    // IDs 0..N-1 -> desktop actions; negative constants -> pin and close commands.
    std::vector<ContextMenuControlEntry> entries;
    entries.reserve(entry.actions.size() + 5);

    const bool isPinned = pinned_apps::containsEntry(dockConfig.pinned, entry);
    entries.push_back(
        ContextMenuControlEntry{
            .id = kMenuPinToggleId,
            .label = i18n::tr(isPinned ? "tray.menu.unpin" : "tray.menu.pin"),
            .enabled = callbacks.setEntryPinned != nullptr,
            .separator = false,
            .hasSubmenu = false,
        }
    );

    const auto& alwaysFast = callbacks.alwaysFastGraphics;
    if (alwaysFast.has_value()) {
      entries.push_back({.id = kMenuAlwaysFastGraphicsId, .label = i18n::tr("app-graphics.always-fast"),
                         .checkmark = true, .toggleState = *alwaysFast ? 1 : 0});
    }

    std::vector<ContextMenuControlEntry> bodyEntries;
    bodyEntries.reserve(entry.actions.size() + 4);

    // An app that is already open stays on its card, so opening it on the other one shows only before that.
    const bool offerOpenFast = alwaysFast == false && windows.empty();
    const bool hasActionEntries = !entry.actions.empty() || offerOpenFast || !callbacks.phone.empty();
    std::vector<std::size_t> closableWindowIndices;
    closableWindowIndices.reserve(menu->windows.size());
    for (std::size_t i = 0; i < menu->windows.size(); ++i) {
      if (isWindowClosable(menu->windows[i])) {
        closableWindowIndices.push_back(i);
      }
    }
    const std::size_t closableCount = closableWindowIndices.size();

    for (std::int32_t i = 0; i < static_cast<std::int32_t>(entry.actions.size()); ++i) {
      bodyEntries.push_back(
          ContextMenuControlEntry{
              .id = i,
              .label = entry.actions[static_cast<std::size_t>(i)].name,
              .enabled = true,
              .separator = false,
              .hasSubmenu = false,
          }
      );
    }

    if (offerOpenFast) {
      bodyEntries.push_back({.id = kMenuOpenFastGraphicsId, .label = i18n::tr("app-graphics.open-fast")});
    }

    if (!callbacks.phone.empty()) {
      bodyEntries.push_back({.id = kMenuContinueOnPhoneId,
                             .label = i18n::tr("dock.actions.continue-on", "device", callbacks.phone),
                             .glyph = "device-mobile"});
    }

    if (closableCount > 0) {
      if (hasActionEntries) {
        bodyEntries.push_back(
            ContextMenuControlEntry{
                .id = kMenuSeparatorId, .label = {}, .enabled = false, .separator = true, .hasSubmenu = false
            }
        );
      }
      if (closableCount == 1) {
        bodyEntries.push_back(
            ContextMenuControlEntry{
                .id = kMenuCloseId,
                .label = i18n::tr("dock.actions.close"),
                .enabled = true,
                .separator = false,
                .hasSubmenu = false
            }
        );
      } else {
        bodyEntries.push_back(
            ContextMenuControlEntry{
                .id = kMenuCloseAllId,
                .label = i18n::tr("dock.actions.close-all"),
                .enabled = true,
                .separator = false,
                .hasSubmenu = false
            }
        );
      }
    }

    if (!bodyEntries.empty()) {
      entries.push_back(
          ContextMenuControlEntry{
              .id = kMenuSeparatorId, .label = {}, .enabled = false, .separator = true, .hasSubmenu = false
          }
      );
      entries.insert(entries.end(), bodyEntries.begin(), bodyEntries.end());
    }

    if (entries.empty()) {
      return nullptr;
    }

    // Capture by value; the entry may be rebuilt before the callback fires.
    auto onActivate = [entryActions = entry.actions, callbacks, isPinned, menuWindows = menu->windows,
                       closableWindowIndices](std::int32_t id) {
      if (id == kMenuPinToggleId) {
        if (callbacks.setEntryPinned) {
          callbacks.setEntryPinned(!isPinned);
        }
      } else if (id == kMenuOpenFastGraphicsId) {
        callbacks.openOnFastGraphics();
      } else if (id == kMenuContinueOnPhoneId) {
        callbacks.continueOnPhone();
      } else if (id == kMenuAlwaysFastGraphicsId) {
        callbacks.setAlwaysFastGraphics(!callbacks.alwaysFastGraphics.value_or(false));
      } else if (id >= 0) {
        const auto idx = static_cast<std::size_t>(id);
        if (idx < entryActions.size() && callbacks.launchAction) {
          callbacks.launchAction(entryActions[idx]);
        }
      } else if (id == kMenuCloseId && !closableWindowIndices.empty()) {
        if (callbacks.closeWindow) {
          callbacks.closeWindow(closableWindowIndices[0]);
        }
      } else if (id == kMenuCloseAllId) {
        if (callbacks.closeWindow) {
          for (std::size_t windowIndex : closableWindowIndices) {
            if (windowIndex < menuWindows.size()) {
              callbacks.closeWindow(windowIndex);
            }
          }
        }
      }
    };
    return showMenu(
        std::move(menu), platform, config, renderContext, parent, output, place, entries, onActivate,
        callbacks.closeMenu, callbacks.onFirstPresent
    );
  }

  std::unique_ptr<DockPopup> createDockMenu(
      CompositorPlatform& platform, ConfigService& config, RenderContext& renderContext,
      Surface* parent, wl_output* output, const DockMenuPlace& place, const DockOwnMenuCallbacks& callbacks
  ) {
    std::vector<ContextMenuControlEntry> entries;
    if (callbacks.openTrash) {
      entries.push_back({.id = kMenuOpenTrashId, .label = i18n::tr("dock.trash-menu.open")});
      entries.push_back({.id = kMenuSeparatorId, .label = {}, .enabled = false, .separator = true});
      entries.push_back({.id = kMenuHideTrashId, .label = i18n::tr("dock.trash-menu.hide")});
    }
    entries.push_back({.id = kMenuDockSettingsId, .label = i18n::tr("dock.settings")});
    auto onActivate = [callbacks](std::int32_t id) {
      if (id == kMenuOpenTrashId && callbacks.openTrash) {
        callbacks.openTrash();
      } else if (id == kMenuHideTrashId && callbacks.hideTrash) {
        callbacks.hideTrash();
      } else if (id == kMenuDockSettingsId) {
        callbacks.openSettings();
      }
    };
    return showMenu(
        std::make_unique<DockPopup>(), platform, config, renderContext, parent, output, place,
        entries, onActivate, callbacks.closeMenu
    );
  }

} // namespace shell::dock
