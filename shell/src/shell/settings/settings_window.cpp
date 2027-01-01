#include "scripting/plugins_config.h"
#include "shell/settings/settings_window.h"
#include "shell/settings/agents_model.h"
#include "shell/settings/settings_window_setup.h"

#include "auth/biometric_enrollment.h"
#include "calendar/calendar_service.h"
#include "compositors/compositor_platform.h"
#include "compositors/shell_wayland_connection.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/config_types.h"
#include "core/clamp.h"
#include "core/deferred_call.h"
#include "core/files/file_watcher.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/scoped_timer.h"
#include "core/shared_worker.h"
#include "core/ui_phase.h"
#include "i18n/i18n.h"
#include "keyboard-shortcuts-inhibit-unstable-v1-client-protocol.h"
#include "net/url_open.h"
#include "render/core/async_texture_cache.h"
#include "render/render_context.h"
#include "scripting/plugin_registry.h"
#include "shell/chrome_edges.h"
#include "shell/settings/android_model.h"
#include "shell/settings/bar_shown_lanes.h"
#include "widgets/font_family_catalog.h"
#include "shell/settings/keybind_recorder.h"
#include "shell/settings/printers_model.h"
#include "shell/settings/proxy_page.h"
#include "shell/settings/settings_alert.h"
#include "shell/settings/settings_content_plugins.h"
#include "shell/settings/settings_dialog_presenter.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_places.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/settings/speaker_tuning.h"
#include "shell/settings/vpn_page.h"
#include "shell/tooltip/tooltip_manager.h"
#include "picture_text/picture_text_models.h"
#include "speech/speech_models.h"
#include "system/app_permissions.h"
#include "system/dependency_service.h"
#include "ui/controls/box.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/select_dropdown_popup.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/palette.h"
#include "ui/split_pane_focus.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "wayland/drag_and_drop.h"
#include "wayland/toplevel_surface.h"
#include "tokens/settings.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <linux/input-event-codes.h>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  constexpr Logger kLog("settings");

  // The least size the window insists on is at most this much of the room.
  constexpr float kWindowOutputFraction = 0.66F;
  // The sidebar shows every name at this size.
  constexpr const float& kWindowWidth = Tokens::componentSettingsWindowWidth;
  constexpr const float& kWindowHeight = Tokens::componentSettingsWindowHeight;
  constexpr float kWindowRoom = 0.92F; // of the output
  constexpr float kWindowMinWidth = 360.0F;
  constexpr float kWindowMinHeight = 500.0F;

  // What the bars and the dock leave of an output: the window neither opens nor insists on more.
  [[nodiscard]] std::pair<float, float> freeSize(const Config& config, const WaylandOutput& output) {
    const shell::ChromeEdges chrome = shell::chromeEdges(config, output);
    return {
        static_cast<float>(std::max(1, output.effectiveLogicalWidth() - chrome.left - chrome.right)),
        static_cast<float>(std::max(1, output.effectiveLogicalHeight() - chrome.top - chrome.bottom)),
    };
  }

  // The compositor's gaps come out of the free area too: a hint near all of it makes the window reach under the dock.
  [[nodiscard]] std::pair<float, float> settingsWindowMinSize(float roomW, float roomH, float scale) {
    float minW = kWindowMinWidth * scale;
    float minH = kWindowMinHeight * scale;
    if (roomW <= 0.0F || roomH <= 0.0F) {
      return {minW, minH};
    }
    minW = std::min(minW, roomW * kWindowOutputFraction);
    minH = std::min(minH, roomH * kWindowOutputFraction);
    return {minW, minH};
  }

  // Build the {"bar", name, <lane>} path the widget inspector expects, resolving which lane the widget
  // currently lives in (the inspector keys off the bar name at index 1 and the lane at the tail).
  std::vector<std::string>
  barWidgetLanePath(const Config& cfg, const std::string& barName, const std::string& widgetName) {
    for (const std::string lane : {"start", "end"}) {
      const std::vector<std::string> path{"bar", barName, lane};
      if (std::ranges::contains(settings::shownLane(cfg, path), widgetName)) {
        return path;
      }
    }
    return {"bar", barName, "center"};
  }

  [[nodiscard]] bool isSettingsSearchTypingKey(const KeyboardEvent& event) {
    if (!event.pressed || event.preedit) {
      return false;
    }
    if ((event.modifiers & (KeyMod::Ctrl | KeyMod::Alt | KeyMod::Super)) != 0) {
      return false;
    }
    if (KeybindMatcher::matches(KeybindAction::Cancel, event.sym, event.modifiers)
        || KeybindMatcher::matches(KeybindAction::TabPrevious, event.sym, event.modifiers)
        || KeybindMatcher::matches(KeybindAction::TabNext, event.sym, event.modifiers)
        || KeybindMatcher::matches(KeybindAction::Up, event.sym, event.modifiers)
        || KeybindMatcher::matches(KeybindAction::Down, event.sym, event.modifiers)
        || KeybindMatcher::matches(KeybindAction::Left, event.sym, event.modifiers)
        || KeybindMatcher::matches(KeybindAction::Right, event.sym, event.modifiers)
        || KeybindMatcher::matches(KeybindAction::Validate, event.sym, event.modifiers)) {
      return false;
    }
    if (KeySymbol::isBackspace(event.sym)) {
      return true;
    }
    return event.utf32 > 0x20U && event.utf32 != 0x7FU;
  }

  void requestSceneInvalidation(Node* sceneRoot, ToplevelSurface* surface) {
    if (sceneRoot == nullptr || surface == nullptr) {
      return;
    }
    if (sceneRoot->layoutDirty()) {
      surface->requestLayout();
    } else if (sceneRoot->paintDirty()) {
      surface->requestRedraw();
    }
  }

  class SettingsProfileWatch {
  public:
    SettingsProfileWatch() {
      if (noctalia::profiling::enabled()) {
        m_watch.emplace();
      }
    }

    void reset() {
      if (m_watch.has_value()) {
        m_watch->reset();
      }
    }

    [[nodiscard]] bool active() const noexcept { return m_watch.has_value(); }
    [[nodiscard]] double elapsedMs() const { return m_watch.has_value() ? m_watch->elapsedMs() : 0.0; }

  private:
    std::optional<noctalia::profiling::StopWatch> m_watch;
  };

  void logSettingsProfile(std::string_view label, const SettingsProfileWatch& watch) {
    if (watch.active()) {
      kLog.info("profile {}: {:.1F}ms", label, watch.elapsedMs());
    }
  }

} // namespace

SettingsWindow::SettingsWindow() = default;

SettingsWindow::~SettingsWindow() {
  setCalendarService(nullptr);
  m_onClosed = nullptr;
  destroyWindow();
  KeybindRecorder::setRecordingObserver(nullptr);
}

void SettingsWindow::setCalendarService(CalendarService* service) {
  if (m_calendarService != nullptr && m_calendarCallbackId.has_value()) {
    m_calendarService->removeChangeCallback(*m_calendarCallbackId);
  }
  m_calendarCallbackId.reset();
  m_calendarService = service;
  if (service == nullptr) {
    return;
  }
  m_calendarSyncStatusRevision = service->syncStatusRevision();
  m_calendarCallbackId = service->addChangeCallback([this] {
    const std::uint64_t revision = m_calendarService->syncStatusRevision();
    if (revision == m_calendarSyncStatusRevision) {
      return;
    }
    m_calendarSyncStatusRevision = revision;
    if (isOpen()) {
      requestContentRebuild(true);
    }
  });
}

void SettingsWindow::initialize(
    ShellWaylandConnection& wayland, ConfigService* config, RenderContext* renderContext, DependencyService* dependencies,
    UPowerService* upower, CompositorPlatform* platform, AccountsService* accounts
) {
  m_wayland = &wayland;
  m_platform = platform;
  m_config = config;
  m_renderContext = renderContext;
  m_dependencies = dependencies;
  m_upower = upower;
  m_accounts = accounts;
  if (m_config != nullptr) {
    m_config->addSaveFailedCallback(m_aliveGuard, [this] {
      if (isOpen()) {
        markSettingsWriteError(i18n::tr("settings.errors.write"));
      }
    });
    // The last shell ended before the user kept what it had applied.
    m_displayUndo = settings::readDisplayUndo(m_config->stateString("displays", "undo").value_or(""));
    if (!m_displayUndo.empty()) {
      bindDisplays();
    }
  }
  settings::prefetchFontFamilies();
  KeybindRecorder::setRecordingObserver([this](bool recording) {
    if (m_shortcutsInhibitor != nullptr) {
      zwp_keyboard_shortcuts_inhibitor_v1_destroy(m_shortcutsInhibitor);
      m_shortcutsInhibitor = nullptr;
    }
    if (recording && m_wayland != nullptr) {
      m_shortcutsInhibitor = m_wayland->inhibitShortcuts(wlSurface());
    }
  });
  m_modalHost.setOnPush([this] { m_pluginStoreRequest.cancel(); });
  m_modalHost.initialize(
      m_inputDispatcher,
      [this] {
        if (m_surface != nullptr) {
          m_surface->requestLayout();
        }
      },
      [this] {
        if (m_surface != nullptr) {
          m_surface->requestUpdateOnly();
        }
      },
      [this] { return uiScale(); }
  );
}

void SettingsWindow::initializeDialogPresenter(
    ColorPickerDialogPresenter& colorFallback, GlyphPickerDialogPresenter& glyphFallback,
    FileDialogPresenter& fileFallback, ThumbnailService& thumbnails
) {
  m_dialogPresenter = std::make_unique<settings::SettingsDialogPresenter>();
  m_dialogPresenter->initialize(
      m_modalHost, m_animations, thumbnails, colorFallback, glyphFallback, fileFallback,
      [this] { return shouldUseModalDialogs(); }, [this] { return uiScale(); }, [this] { dismissOpenSelectDropdown(); }
  );
}

void SettingsWindow::shutdownDialogPresenter() {
  if (m_dialogPresenter != nullptr) {
    m_dialogPresenter->shutdown();
  }
}

ColorPickerDialogPresenter* SettingsWindow::colorPickerDialogPresenter() noexcept { return m_dialogPresenter.get(); }

GlyphPickerDialogPresenter* SettingsWindow::glyphPickerDialogPresenter() noexcept { return m_dialogPresenter.get(); }

FileDialogPresenter* SettingsWindow::fileDialogPresenter() noexcept { return m_dialogPresenter.get(); }

bool SettingsWindow::shouldUseModalDialogs() const noexcept {
  if (!isOpen() || m_wayland == nullptr) {
    return false;
  }
  wl_surface* source = m_wayland->lastInputSource() == WaylandSeat::InputSource::Keyboard
      ? m_wayland->lastKeyboardSurface()
      : m_wayland->lastPointerSurface();
  return source != nullptr && ownsKeyboardSurface(source);
}

float SettingsWindow::uiScale() const {
  if (m_config == nullptr) {
    return 1.0F;
  }
  return std::max(0.1F, accessibilitySettings(m_config->config()).uiScale);
}

bool SettingsWindow::headerDragRegionContains(float sceneX, float sceneY) const {
  if (m_sceneRoot == nullptr || m_headerRow == nullptr) {
    return false;
  }

  float left = 0.0F;
  float top = 0.0F;
  float right = 0.0F;
  float bottom = 0.0F;
  Node::transformedBounds(m_headerRow, left, top, right, bottom);

  const float sceneWidth = m_sceneRoot->width();
  const float sceneHeight = m_sceneRoot->height();
  const float dragLeft = std::min(0.0F, left);
  const float dragTop = std::min(0.0F, top);
  const float dragRight = std::max(sceneWidth, right);
  const float dragBottom = std::clamp(bottom, 0.0F, sceneHeight);
  return sceneX >= dragLeft && sceneX < dragRight && sceneY >= dragTop && sceneY < dragBottom;
}

bool SettingsWindow::ownsKeyboardSurface(wl_surface* surface) const noexcept {
  if (!isOpen() || surface == nullptr || m_surface == nullptr) {
    return false;
  }
  if (surface == m_surface->wlSurface()) {
    return true;
  }
  if (m_widgetAddPopup != nullptr && WaylandSurface::wlOf(m_widgetAddPopup->surface()) == surface) {
    return true;
  }
  if (m_searchPickerPopup != nullptr && WaylandSurface::wlOf(m_searchPickerPopup->surface()) == surface) {
    return true;
  }
  if (m_enrollSheet != nullptr && WaylandSurface::wlOf(m_enrollSheet->surface()) == surface) {
    return true;
  }
  return m_selectPopup != nullptr && m_selectPopup->isSelectDropdownOpen()
      && WaylandSurface::wlOf(m_selectPopup->surface()) == surface;
}

std::optional<LayerPopupParentContext> SettingsWindow::topmostPopupParentContext() const {
  if (!isOpen() || m_surface == nullptr) {
    return std::nullopt;
  }

  const auto makeContext = [this](Surface* surface, std::uint32_t width, std::uint32_t height)
      -> std::optional<LayerPopupParentContext> {
    if (surface == nullptr || width == 0 || height == 0) {
      return std::nullopt;
    }
    OutputId output = m_wayland->outputForSurface(*surface);
    if (output == OutputId::None) {
      output = m_wayland->outputId(m_output);
    }
    return LayerPopupParentContext{
        .surface = surface,
        .output = output,
        .width = width,
        .height = height,
    };
  };

  const auto selectContext = [this, &makeContext] -> std::optional<LayerPopupParentContext> {
    if (m_selectPopup == nullptr || !m_selectPopup->isSelectDropdownOpen()) {
      return std::nullopt;
    }
    return makeContext(
        m_selectPopup->surface(), m_selectPopup->popupWidth(),
        m_selectPopup->popupHeight()
    );
  };

  if (auto context = selectContext(); context.has_value()) {
    return context;
  }
  if (m_searchPickerPopup != nullptr && m_searchPickerPopup->isOpen()) {
    return makeContext(
        m_searchPickerPopup->surface(), m_searchPickerPopup->width(),
        m_searchPickerPopup->height()
    );
  }
  if (m_widgetAddPopup != nullptr && m_widgetAddPopup->isOpen()) {
    return makeContext(
        m_widgetAddPopup->surface(), m_widgetAddPopup->width(),
        m_widgetAddPopup->height()
    );
  }
  if (m_enrollSheet != nullptr && m_enrollSheet->isOpen()) {
    return makeContext(m_enrollSheet->surface(), m_enrollSheet->width(), m_enrollSheet->height());
  }
  return makeContext(m_surface.get(), m_surface->width(), m_surface->height());
}

std::optional<LayerPopupParentContext> SettingsWindow::fallbackPopupParentContext() const {
  auto context = topmostPopupParentContext();
  if (context.has_value()) {
    context->usedFallback = true;
  }
  return context;
}

std::optional<LayerPopupParentContext> SettingsWindow::popupParentContextForSurface(Surface* surface) const {
  if (!isOpen() || surface == nullptr || m_surface == nullptr) {
    return std::nullopt;
  }

  const auto makeContext = [this](Surface* surface, std::uint32_t width, std::uint32_t height)
      -> std::optional<LayerPopupParentContext> {
    if (surface == nullptr) {
      return std::nullopt;
    }
    OutputId output = m_wayland->outputForSurface(*surface);
    if (output == OutputId::None) {
      output = m_wayland->outputId(m_output);
    }
    return LayerPopupParentContext{
        .surface = surface,
        .output = output,
        .width = width,
        .height = height,
    };
  };

  if (surface == m_surface.get()) {
    return topmostPopupParentContext();
  }
  if (m_widgetAddPopup != nullptr && surface == m_widgetAddPopup->surface()) {
    return makeContext(
        m_widgetAddPopup->surface(), m_widgetAddPopup->width(),
        m_widgetAddPopup->height()
    );
  }
  if (m_searchPickerPopup != nullptr && surface == m_searchPickerPopup->surface()) {
    return makeContext(
        m_searchPickerPopup->surface(), m_searchPickerPopup->width(),
        m_searchPickerPopup->height()
    );
  }
  if (m_enrollSheet != nullptr && surface == m_enrollSheet->surface()) {
    return makeContext(m_enrollSheet->surface(), m_enrollSheet->width(), m_enrollSheet->height());
  }
  if (m_selectPopup != nullptr && m_selectPopup->isSelectDropdownOpen() && surface == m_selectPopup->surface()) {
    return makeContext(
        m_selectPopup->surface(), m_selectPopup->popupWidth(),
        m_selectPopup->popupHeight()
    );
  }
  return std::nullopt;
}

bool SettingsWindow::hasPendingInteraction() const {
  const bool creatingUser = m_detail.starts_with("users:")
      && (!m_newUser.fullName.empty() || !m_newUser.login.empty() || !m_newUser.password.empty()
          || !m_newUser.verify.empty() || m_newUser.admin);
  return m_displayConfirmSecondsLeft > 0
      || hasPendingDisplayEdits()
      || (m_outputManagement != nullptr && m_outputManagement->busy())
      || m_wifiJoin.isOpen()
      || m_modalHost.isOpen()
      || m_passwordDraft.busy
      || !m_passwordDraft.current.empty()
      || !m_passwordDraft.next.empty()
      || !m_passwordDraft.verify.empty()
      || creatingUser
      || m_newUser.busy
      || m_userDeleteBusy
      || (m_detail.starts_with("user:") && m_renaming)
      || !m_renamingWidgetName.empty()
      || !m_creatingBarName.empty()
      || !m_renamingBarName.empty()
      || !m_renamingMonitorOverrideBarName.empty()
      || !m_renamingDockMonitorOverride.empty()
      || !m_pendingGestureKey.empty()
      || (pageHasPart("shortcuts") && m_shortcutDraft.adding)
      || !m_recordingShortcutRow.empty()
      || m_pendingEncryptedStorageReset
      || (m_actionsMenuPopup != nullptr && m_actionsMenuPopup->isOpen())
      || (m_selectPopup != nullptr && m_selectPopup->isSelectDropdownOpen())
      || (m_widgetAddPopup != nullptr && m_widgetAddPopup->isOpen())
      || (m_searchPickerPopup != nullptr && m_searchPickerPopup->isOpen())
      || (m_enrollSheet != nullptr && m_enrollSheet->isOpen());
}

void SettingsWindow::toggle(std::string context, wl_output* output, const std::string& activationToken) {
  if (context.empty() && isOpen() && m_surface->hasRootKeyboardFocus() && !m_surface->state().fullscreen
      && output != nullptr && m_wayland->outputForSurface(m_surface->wlSurface()) == output
      && !hasPendingInteraction()) {
    close();
    return;
  }
  open(std::move(context), activationToken);
}

void SettingsWindow::open(std::string context, const std::string& activationToken) {
  if (isOpen() && !activationToken.empty()) {
    m_wayland->activateSurface(m_surface->wlSurface(), activationToken);
  }
  // A link to another Settings page must not replace a live confirmation or draft.
  if (isOpen() && !context.empty() && hasPendingInteraction()) {
    return;
  }
  TooltipManager::instance().forceDestroy();

  // Context forms: "bar:<name>", "window-rule:<app id>", "search:<query>", "place:<page>/<label key>",
  // "date-time:add-account", "android" or "android:<package>" for the pages of Android apps, "<page or legacy section id>".
  std::string page;
  std::string bar;
  std::string search;
  std::string detail;
  std::string windowRule;
  bool openedEntry = false;
  if (context.starts_with("entry:") && m_config != nullptr) {
    const auto key = std::string_view(context).substr(6);
    const auto& config = m_config->config();
    const auto registry = settings::buildSettingsRegistry(config, nullptr, nullptr, buildRegistryEnvironment());
    const auto hit = std::ranges::find_if(registry, [&](const auto& entry) {
      return (!entry.visibleWhen || entry.visibleWhen(config)) && settings::settingEntryKey(entry) == key;
    });
    if (hit != registry.end()) {
      openSearchResult(*hit);
      openedEntry = true;
    }
  } else if (const auto* place = settings::settingsPlaceFromId(context); place != nullptr) {
    openPlace(*place);
    openedEntry = true;
  } else if (context == "android" || context.starts_with("android:")) {
    openAndroid(std::string_view(context).substr(std::min(context.size(), std::string_view("android:").size())));
    openedEntry = true;
  } else if (context.starts_with("printer:")) {
    // "printer:<queue>" from a print notification opens that queue's details.
    page = "printers";
    detail = context + "\t" + context.substr(8);
  } else if (context == "date-time:add-account") {
    page = "date-time";
    m_pendingAddCalendarAccount = true;
  } else if (context.starts_with("window-rule:")) {
    // "window-rule:<app id>" from a window's menu opens that app's sheet over the page.
    page = "windows";
    windowRule = context.substr(std::string_view("window-rule:").size());
  } else if (context.starts_with("bar:")) {
    page = "bar";
    bar = context.substr(4);
  } else if (context.starts_with("search:")) {
    search = context.substr(7);
  } else if (context == settings::kSettingsHome) {
    page = context;
  } else if (!context.empty()) {
    if (settings::settingsPageFromId(context) != nullptr) {
      page = context;
    }
  }
  const bool navigate = openedEntry || !page.empty() || !search.empty();
  if (!isOpen() && !openedEntry && page.empty()) {
    page = lastPage();
  }
  if (!page.empty()) {
    navigateTo(page, bar);
  }
  if (!detail.empty()) {
    openDetail(std::move(detail));
  }
  // After navigateTo, which drops what an earlier request left pending.
  m_pendingOpenWindowRule = std::move(windowRule);
  if (!search.empty()) {
    m_searchQuery = std::move(search);
    m_focusSearchOnRebuild = false;
  }

  if (m_wayland == nullptr || m_renderContext == nullptr || !m_wayland->hasXdgShell()) {
    return;
  }

  if (m_dependencies != nullptr) {
    m_dependencies->rescan();
  }

  if (isOpen()) {
    // Route the page in place. An XDG activation can switch to this window's old workspace.
    if (navigate) {
      requestSceneRebuild();
    }
    // E2E hook: a second settings-open shows a modal, since headless tests have no pointer to reach the menus.
    if (const char* modal = (std::getenv("ANDROMEDA_SETTINGS_TEST_MODAL") ? std::getenv("ANDROMEDA_SETTINGS_TEST_MODAL") : std::getenv("NOCTALIA_SETTINGS_TEST_MODAL")); modal != nullptr && !m_modalHost.isOpen()) {
      DeferredCall::callLaterIfAlive(m_aliveGuard, [this, kind = std::string(modal)] {
        if (kind == "export") {
          openConfigExportDialog();
        } else if (kind == "file") {
          // Grid view of ANDROMEDA_SETTINGS_TEST_DIR: the tiles that load thumbnails.
          const char* dir = (std::getenv("ANDROMEDA_SETTINGS_TEST_DIR") ? std::getenv("ANDROMEDA_SETTINGS_TEST_DIR") : std::getenv("NOCTALIA_SETTINGS_TEST_DIR"));
          (void)FileDialog::open(
              {.defaultViewMode = FileDialogViewMode::Grid, .startDirectory = dir != nullptr ? dir : ""},
              [](const std::optional<std::filesystem::path>&) {}
          );
        } else if (kind == "alert") {
          settings::showSettingsAlert(
              m_modalHost,
              settings::SettingsAlertRequest{
                  .title = i18n::tr("settings.users.delete-confirm", "name", "test"),
                  .body = i18n::tr("settings.users.delete-body"),
                  .buttons = {{.text = i18n::tr("common.actions.cancel")},
                              {.text = i18n::tr("settings.users.delete"), .variant = ButtonVariant::Destructive}},
                  .scale = uiScale(),
              }
          );
        }
      });
    }
    return;
  }

  wl_output* output = m_wayland->lastPointerOutput();
  if (output == nullptr) {
    const auto& outs = m_wayland->outputs();
    if (!outs.empty() && outs.front().output != nullptr) {
      output = outs.front().output;
    }
  }
  m_output = output;

  m_surface = std::make_unique<ToplevelSurface>(*m_wayland);
  m_surface->setOwner();
  m_surface->setRenderContext(m_renderContext);
  m_surface->setPresenceChangedCallback([this](SurfacePresence presence) {
    syncPageHolds();
    if (m_agents != nullptr && pageHasPart("agents")) {
      if (presence != SurfacePresence::Shown) {
        m_agents->hide();
      } else {
        onAgentsPageChanged();
      }
    }
    // A window that is not drawn steps no animation, so the microphone check ends here.
    if (presence != SurfacePresence::Shown && m_soundPage.microphone != nullptr) {
      m_soundPage.stopMicrophone();
      requestContentRebuild();
    }
  });
  m_surface->setAnimationManager(&m_animations);

  m_surface->setClosedCallback([this] { destroyWindow(); });

  m_surface->setOutputChangedCallback([this](wl_output* currentOutput) {
    m_output = currentOutput;
    if (currentOutput != nullptr && m_surface != nullptr) {
      m_surface->requestLayout();
    }
  });

  m_surface->setConfigureCallback([this](std::uint32_t /*width*/, std::uint32_t /*height*/) {
    if (m_surface != nullptr) {
      m_surface->requestLayout();
    }
  });

  m_surface->setPrepareFrameCallback([this](bool needsUpdate, bool needsLayout) {
    prepareFrame(needsUpdate, needsLayout);
  });

  m_surface->setUpdateCallback([] {});

  const float scale = uiScale();
  float desiredWidth = kWindowWidth * scale;
  float desiredHeight = kWindowHeight * scale;
  float minWidthF = kWindowMinWidth * scale;
  float minHeightF = kWindowMinHeight * scale;
  if (const WaylandOutput* info = m_wayland->findOutputByWl(output);
      info != nullptr && info->hasUsableGeometry() && m_config != nullptr) {
    const auto [roomW, roomH] = freeSize(m_config->config(), *info);
    std::tie(minWidthF, minHeightF) = settingsWindowMinSize(roomW, roomH, scale);
    // It opens no lower than the usual minimum where the room is there, whatever the hint lets the user shrink it to.
    const float openHeight = std::min(kWindowMinHeight * scale, roomH);
    // Less room than kWindowWidth by kWindowHeight leaves a margin around the window.
    desiredHeight = util::clampOrdered(kWindowHeight * scale, openHeight, roomH * kWindowRoom);
    desiredWidth = util::clampOrdered(kWindowWidth * scale, std::min(minWidthF, roomW), roomW * kWindowRoom);
  }
  const auto width = static_cast<std::uint32_t>(std::round(desiredWidth));
  const auto height = static_cast<std::uint32_t>(std::round(desiredHeight));
  const auto minWidth = static_cast<std::uint32_t>(std::round(minWidthF));
  const auto minHeight = static_cast<std::uint32_t>(std::round(minHeightF));

  ToplevelSurfaceConfig cfg{
      .width = std::max<std::uint32_t>(1, width),
      .height = std::max<std::uint32_t>(1, height),
      .minWidth = minWidth,
      .minHeight = minHeight,
      .title = i18n::tr("settings.window.native-title"),
      .appId = "dev.andromeda.Settings",
      .contentCard = true,
  };

  if (!m_surface->initialize(output, cfg)) {
    kLog.warn("settings: failed to create toplevel surface");
    m_surface.reset();
    return;
  }
  m_wayland->registerSettings(m_surface->wlSurface());
  attachDropTarget();
  // The maximize button shows restore while maximized.
  m_surface->setStateCallback([this, maximized = false, activated = false](const ToplevelState& state) mutable {
    if (state.activated != activated) {
      activated = state.activated;
      m_activeChanged.emit(activated);
    }
    if (state.maximized != maximized) {
      maximized = state.maximized;
      requestSceneRebuild();
    }
  });
  m_minWidthHint = minWidth;
  m_minHeightHint = minHeight;
  m_pointerInside = false;
  m_lastSceneWidth = 0;
  m_lastSceneHeight = 0;
  m_openedAt = static_cast<std::int64_t>(std::time(nullptr));
}

void SettingsWindow::openToBarWidget(std::string barName, std::string widgetName) {
  if (isOpen() && hasPendingInteraction()) {
    return;
  }
  clearStatusMessage();
  navigateTo("bar", std::move(barName));
  m_pendingOpenWidgetInspectorName = std::move(widgetName);
  m_contentScrollState.offset = 0.0F;

  const bool wasOpen = isOpen();
  open();
  if (wasOpen && isOpen()) {
    requestSceneRebuild();
  }
}

bool SettingsWindow::openToPlugin(std::string pluginId) {
  const auto* manifest = scripting::PluginRegistry::instance().findManifest(pluginId);
  if (manifest == nullptr || !settings::pluginHasSettings(*manifest)) {
    return false;
  }

  if (isOpen() && hasPendingInteraction()) {
    return true;
  }
  clearStatusMessage();
  navigateTo("plugins");
  m_pendingOpenPluginSettingsId = std::move(pluginId);
  m_contentScrollState.offset = 0.0F;

  const bool wasOpen = isOpen();
  open();
  if (wasOpen && isOpen()) {
    requestSceneRebuild();
  }
  return true;
}

void SettingsWindow::close() {
  if (!isOpen()) {
    return;
  }
  destroyWindow();
}

void SettingsWindow::closeForWidgetEditor() {
  if (!isOpen()) {
    return;
  }
  m_reopenAfterWidgetEditorSection = m_selectedSection;
  DeferredCall::callLaterIfAlive(m_aliveGuard, [this] { close(); });
}

void SettingsWindow::reopenAfterWidgetEditor() {
  if (m_reopenAfterWidgetEditorSection.empty()) {
    return;
  }
  open(std::exchange(m_reopenAfterWidgetEditorSection, {}));
  if (!isOpen() && m_onClosed) {
    m_onClosed();
  }
}

void SettingsWindow::dismissOpenSelectDropdown() {
  if (m_selectPopup != nullptr && m_selectPopup->isSelectDropdownOpen()) {
    m_selectPopup->closeSelectDropdown();
  }
}

// By value: the token request dispatches Wayland events, which can destroy the button owning the caller's string.
// NOLINTNEXTLINE(performance-unnecessary-value-param)
void SettingsWindow::openBrowserUrl(std::string url) {
  if (m_platform == nullptr || m_surface == nullptr) {
    return;
  }
  const auto token = m_platform->requestActivationToken(m_surface->wlSurface());
  (void)net::openInBrowser(url, token);
}

void SettingsWindow::onModelsChanged() {
  if (isOpen()) {
    requestContentRebuild(true);
  }
}

void SettingsWindow::destroyWindow() {
  const bool hadWindow = m_surface != nullptr;
  m_selectedSection.clear();
  m_detail.clear();
  syncPageHolds();
  releaseHiddenParts();
  leavePrivacy();
  leaveSignIn();
  if (m_agents != nullptr) {
    m_agents->hide();
  }
  m_printers.reset();
  m_android.reset();
  m_colorProfiles = {};
  m_localeNames = {};
  m_localeNamesRequested = false;
  m_replacedWallpapers = {};
  if (!m_newUser.busy) {
    clearNewUser();
  }
  m_wifiSearch.stop();
  m_bluetoothSearch.stop();
  m_wifiJoin.close();
  closeSignIn();
  m_wifiPage.reset();
  m_bluetoothPage.reset();
  m_soundPage.reset();
  m_displaysPage = {};
  m_dockPage = {};
  m_barMore = false;
  m_barRemoval.reset();
  m_openPart.clear();
  m_gameRuleFailed.clear();
  releaseHostedContent(false);
  if (SpeechModels* models = m_speechModels ? m_speechModels() : nullptr) {
    models->setWatched(false);
  }
  if (PictureTextModels* models = m_pictureTextModels ? m_pictureTextModels() : nullptr) {
    models->setWatched(false);
  }
  // The next open reads the update service again.
  m_softwareUpdateRead = false;
  if (m_speakerTuning != nullptr) {
    m_speakerTuning->leave();
  }
  // Closing the window answers the display question with "Go back".
  if (m_displayConfirmSecondsLeft > 0) {
    finishDisplayConfirm(/*keep=*/false);
  }
  // A display that may have to go back keeps the binding after the window closes.
  if (!displaysInUse()) {
    m_outputManagement.reset();
    m_mirrorControl.reset();
    m_displayEdits.clear();
    m_displayBaseline.clear();
  }
  m_compositorSettings.reset();
  m_compositorPagesShown = false;
  m_recordingShortcutRow.clear();
  m_modalHost.closeAll();
  m_setup.reset();
  m_configExportDialogModal.reset();
  m_editorSheetModal.reset();
  m_modalHost.detach();
  if (m_mimeAppsWatchId >= 0) {
    m_fileWatcher->unwatch(std::exchange(m_mimeAppsWatchId, -1));
  }
  if (m_surface != nullptr) {
    // Drop stale pointer coords before tearing down the scene. Otherwise the next open
    // replays hover at the last click (often the close button) and paints it hovered.
    m_inputDispatcher.pointerLeave();
    m_inputDispatcher.setSceneRoot(nullptr);
    m_surface->setSceneRoot(nullptr);
  }
  m_displayConfirmLabel = nullptr;
  m_displayBrightness = nullptr;
  m_mainContainer = nullptr;
  m_headerRow = nullptr;
  m_contentContainer = nullptr;
  m_pageFooter = nullptr;
  m_groupJumpRow = nullptr;
  m_contentScrollView = nullptr;
  forgetHome();
  m_actionsMenuButton = nullptr;
  // Handlers test these to decide whether the UI exists; the scene they point into goes below.
  m_settingsSearchInput = nullptr;
  m_panelBackground = nullptr;
  m_soundOutputSlider = nullptr;
  m_soundInputSlider = nullptr;
  m_soundProgramSliders.clear();
  m_sessionActionSummaryLabels.clear();
  if (m_actionsMenuPopup != nullptr) {
    m_actionsMenuPopup->close();
    m_actionsMenuPopup.reset();
  }
  if (m_widgetAddPopup != nullptr) {
    m_widgetAddPopup->close();
    m_widgetAddPopup.reset();
  }
  // Before the window surface goes: an xdg_popup must not outlive its parent. Its close stops the enrollment.
  if (m_enrollSheet != nullptr) {
    m_enrollSheet->close();
    m_enrollSheet.reset();
  }
  if (m_searchPickerPopup != nullptr) {
    m_searchPickerPopup->close();
    m_searchPickerPopup.reset();
  }
  if (m_selectPopup != nullptr) {
    m_selectPopup->closeSelectDropdown();
  }
  m_sceneRoot.reset();
  m_vpnPage.reset();
  m_proxyPage.reset();
  m_vpnDropping = false;
  if (DragAndDrop* dnd = m_surface != nullptr ? m_wayland->dragAndDrop() : nullptr; dnd != nullptr) {
    dnd->clearTarget(m_surface->wlSurface());
  }
  m_surface.reset();
  m_pointerInside = false;
  m_output = nullptr;
  m_minWidthHint = 0;
  m_minHeightHint = 0;
  m_lastSceneWidth = 0;
  m_lastSceneHeight = 0;
  // clear() would keep the buffers.
  m_settingsRegistry = std::vector<settings::SettingEntry>();
  m_defaultsRegistry = std::vector<settings::SettingEntry>();
  m_rebuildRequested = false;
  m_contentRebuildRequested = false;
  m_rebuildHeld = false;
  m_settingsRegistryRefreshRequested = false;
  m_filterRowRefreshRequested = false;
  m_focusSearchOnRebuild = false;
  m_scrollToPendingContentTarget = false;
  m_pendingContentScrollTarget = nullptr;
  m_statusMessage.clear();
  m_statusIsError = false;
  m_creatingBarName.clear();
  m_renamingBarName.clear();
  m_renamingMonitorOverrideBarName.clear();
  m_renamingMonitorOverrideMatch.clear();
  m_renamingDockMonitorOverride.clear();
  m_pendingResetPageScope.clear();
  m_pendingEncryptedStorageReset = false;
  m_searchQuery.clear();
  m_selectedSection.clear();
  m_selectedBarName.clear();
  m_selectedMonitorOverride.clear();
  m_navHistory.clear();
  m_navIndex = 0;
  m_detail.clear();
  m_highlightKey.clear();
  m_pendingOpenWidgetInspectorName.clear();
  m_pendingOpenPluginSettingsId.clear();
  m_pendingAddCalendarAccount = false;
  m_pendingOpenWindowRule.clear();
  m_editingWidgetName.clear();
  m_editingCapsuleGroupId.clear();
  m_pendingDeleteWidgetSettingPath.clear();
  m_renamingWidgetName.clear();
  m_pendingGestureKey.clear();
  m_pendingGestureVerb.clear();
  m_actionsExpandedFor.clear();
  m_searchOpen = false;
  m_sidebarHidden = false;
  m_sidebarScrollState = {};
  m_sceneWasHome = false;
  m_openedAt = 0;
  m_contentScrollState = {};
  m_expandedSettingGroups.clear();

  // Plugin-store thumbnails are the only async textures this window holds; drop the
  // zero-ref residents once the scene (and with it every Image) is gone.
  if (m_asyncTextures != nullptr) {
    DeferredCall::callLater([asyncTextures = m_asyncTextures] { asyncTextures->trimUnused(0); });
  }
  if (hadWindow && m_reopenAfterWidgetEditorSection.empty() && m_onClosed) {
    m_onClosed();
  }
}

void SettingsWindow::prepareFrame(bool needsUpdate, bool needsLayout) {
  if (m_renderContext == nullptr || m_surface == nullptr) {
    return;
  }
  SettingsProfileWatch totalProfileWatch;

  const auto width = m_surface->width();
  const auto height = m_surface->height();
  if (width == 0 || height == 0) {
    return;
  }

  SettingsProfileWatch phaseProfileWatch;
  m_renderContext->makeCurrent(m_surface->renderTarget());
  Renderer& renderer = m_surface->renderTarget().renderer();
  logSettingsProfile("prepareFrame makeCurrent", phaseProfileWatch);
  if (needsUpdate && m_modalHost.isOpen()) {
    UiPhaseScope updatePhase(UiPhase::Update);
    m_modalHost.update(renderer);
  }
  if (needsUpdate) {
    UiPhaseScope updatePhase(UiPhase::Update);
    updateAgentAtWork(renderer);
    updateProxyPage();
  }

  // Rebuild the entire scene only on first build or when something explicitly
  // requested it (config change, nav click, etc.). Pure size changes — which
  // niri delivers at refresh rate during window animations (slide-in on focus
  // return, workspace transitions) — should just re-layout the existing tree.
  // Rebuilding on every configure causes a 25+ rebuild storm during niri
  // animations, freezing input response for ~150 ms.
  const bool firstBuild = m_sceneRoot == nullptr;
  const bool sizeChanged = !firstBuild && (m_lastSceneWidth != width || m_lastSceneHeight != height);
  const float scale = uiScale();
  if (!pageInBox() && sidebarShown()) {
    leaveHomeForPage();
  }
  // A change of ui_scale reaches every part of the window, the header and open sheets too.
  const bool menuOpen = m_selectPopup != nullptr && m_selectPopup->isSelectDropdownOpen();
  const bool needRebuild = firstBuild || (m_rebuildRequested && !menuOpen) || scale != m_builtScale;
  m_rebuildHeld = !needRebuild && menuOpen && (m_rebuildHeld || m_rebuildRequested || m_contentRebuildRequested);
  const float logicalWidth = static_cast<float>(width) / scale;
  // The sidebar gives way in a narrow window.
  if (const bool shown = sidebarShown(); !firstBuild && shown != m_sidebarBuilt) {
    requestSceneRebuild();
  }
  if (sizeChanged && m_selectedSection == settings::kSettingsHome) {
    m_columnRebuildTimer.start(std::chrono::milliseconds(120), [this] { requestSceneRebuild(); });
  }
  // The page follows the window at once (layout only); pages with art sized to the column (charts) rebuild once the
  // size rests, so a window animation causes no rebuild storm.
  if (const float column = settings::metrics::pageColumnFor(logicalWidth, sidebarShown());
      column != settings::metrics::livePageColumn()) {
    settings::metrics::livePageColumn() = column;
    applyPageLayout(scale);
    if (sizeChanged && m_selectedSection != settings::kSettingsHome) {
      m_columnRebuildTimer.start(std::chrono::milliseconds(200), [this] { requestContentRebuild(); });
    }
  }
  float minWidthF = kWindowMinWidth * scale;
  float minHeightF = kWindowMinHeight * scale;
  wl_output* currentOutput = nullptr;
  if (m_wayland != nullptr && m_surface != nullptr) {
    currentOutput = m_wayland->outputForSurface(m_surface->wlSurface());
  }
  if (currentOutput == nullptr) {
    currentOutput = m_output;
  }
  if (const WaylandOutput* info = m_wayland->findOutputByWl(currentOutput);
      info != nullptr && info->hasUsableGeometry() && m_config != nullptr) {
    const auto [roomW, roomH] = freeSize(m_config->config(), *info);
    std::tie(minWidthF, minHeightF) = settingsWindowMinSize(roomW, roomH, scale);
  }
  const auto newMinW = static_cast<std::uint32_t>(std::round(minWidthF));
  const auto newMinH = static_cast<std::uint32_t>(std::round(minHeightF));
  if (newMinW != m_minWidthHint || newMinH != m_minHeightHint) {
    phaseProfileWatch.reset();
    m_surface->setMinSize(newMinW, newMinH);
    m_minWidthHint = newMinW;
    m_minHeightHint = newMinH;
    logSettingsProfile("prepareFrame updateMinSize", phaseProfileWatch);
  }

  if (needRebuild) {
    phaseProfileWatch.reset();
    UiPhaseScope layoutPhase(UiPhase::Layout);
    m_inputDispatcher.stashTabFocus();
    buildScene(width, height);
    m_inputDispatcher.restoreStashedTabFocus();
    if (m_focusSearchOnRebuild) {
      if (m_settingsSearchInput != nullptr && m_settingsSearchInput->inputArea() != nullptr) {
        m_inputDispatcher.setFocus(m_settingsSearchInput->inputArea());
      }
      m_focusSearchOnRebuild = false;
    }
    logSettingsProfile("prepareFrame buildScene", phaseProfileWatch);
    m_lastSceneWidth = width;
    m_lastSceneHeight = height;
    m_rebuildRequested = false;
    m_contentRebuildRequested = false;
    m_settingsRegistryRefreshRequested = false;
    m_filterRowRefreshRequested = false;
  } else if ((m_contentRebuildRequested || sizeChanged || needsLayout) && m_sceneRoot != nullptr) {
    phaseProfileWatch.reset();
    UiPhaseScope layoutPhase(UiPhase::Layout);
    const auto w = static_cast<float>(width);
    const auto h = static_cast<float>(height);
    m_sceneRoot->setSize(w, h);
    if (m_panelBackground != nullptr) {
      m_panelBackground->setSize(w, h);
    }
    if (m_mainContainer != nullptr) {
      m_mainContainer->setSize(w, h);
    }
    if (sizeChanged) {
      fitSidebar(h);
    }
    m_modalHost.resize(w, h);
    if (m_contentRebuildRequested && !menuOpen) {
      m_inputDispatcher.stashTabFocus();
      if (m_settingsRegistryRefreshRequested) {
        const Config fallbackCfg{};
        const Config& cfg = m_config != nullptr ? m_config->config() : fallbackCfg;
        refreshSettingsRegistry(cfg);
        m_settingsRegistryRefreshRequested = false;
      }
      if (m_filterRowRefreshRequested) {
        rebuildFilterRow(uiScale());
        m_filterRowRefreshRequested = false;
      }
      rebuildSettingsContent();
      m_deferFocusScrollToLayout = true;
      m_inputDispatcher.restoreStashedTabFocus();
      m_deferFocusScrollToLayout = false;
      m_contentRebuildRequested = false;
    }
    logSettingsProfile("prepareFrame rebuildContent", phaseProfileWatch);
    phaseProfileWatch.reset();
    m_sceneRoot->layout(renderer);
    syncBlur();
    logSettingsProfile("prepareFrame layout", phaseProfileWatch);
    phaseProfileWatch.reset();
    applyPendingContentScrollTarget(Style::spaceMd * uiScale());
    logSettingsProfile("prepareFrame scrollTarget", phaseProfileWatch);
    m_lastSceneWidth = width;
    m_lastSceneHeight = height;
  }

  maybeOpenPendingEditor();
  logSettingsProfile("prepareFrame total", totalProfileWatch);
}

void SettingsWindow::maybeOpenPendingEditor() {
  const bool pending = m_pendingAddCalendarAccount
      || !m_pendingOpenWidgetInspectorName.empty()
      || !m_pendingOpenPluginSettingsId.empty()
      || !m_pendingOpenWindowRule.empty();
  if (!pending || m_surface == nullptr || m_wayland == nullptr || m_config == nullptr) {
    return;
  }
  if (m_pendingAddCalendarAccount) {
    m_pendingAddCalendarAccount = false;
    openNewCalendarAccountEditor();
    return;
  }
  if (!m_pendingOpenWindowRule.empty()) {
    openWindowRuleSheet(std::exchange(m_pendingOpenWindowRule, {}));
    return;
  }
  if (!m_pendingOpenPluginSettingsId.empty()) {
    std::string pluginId = std::move(m_pendingOpenPluginSettingsId);
    m_pendingOpenPluginSettingsId.clear();
    openPluginSettingsEditor(std::move(pluginId));
    return;
  }

  std::string widgetName = std::move(m_pendingOpenWidgetInspectorName);
  m_pendingOpenWidgetInspectorName.clear();
  // The inspector takes a per-lane path {"bar", name, <lane>} (same shape the lane-card gear passes);
  // resolve which lane this widget lives in so it isn't a 2-element path that mislocates the bar name.
  std::vector<std::string> lanePath = barWidgetLanePath(m_config->config(), m_selectedBarName, widgetName);
  openWidgetInspectorEditor(std::move(lanePath), std::move(widgetName));
}

void SettingsWindow::requestSceneRebuild() {
  m_deferredSceneRebuild = true;
  scheduleDeferredRebuild();
}

void SettingsWindow::requestContentRebuild(bool refreshRegistry, bool refreshFilterRow, bool rebuildEditorSheet) {
  m_deferredRefreshRegistry = m_deferredRefreshRegistry || refreshRegistry;
  m_deferredRefreshFilterRow = m_deferredRefreshFilterRow || refreshFilterRow;
  m_deferredRebuildEditorSheet = m_deferredRebuildEditorSheet || rebuildEditorSheet;
  scheduleDeferredRebuild();
}

void SettingsWindow::scheduleDeferredRebuild() {
  if (m_deferredRebuildQueued) {
    return;
  }
  m_deferredRebuildQueued = true;
  DeferredCall::callLaterIfAlive(m_aliveGuard, [this] {
    m_deferredRebuildQueued = false;
    if (m_selectPopup != nullptr && m_selectPopup->isSelectDropdownOpen()) {
      m_rebuildHeld = true;
      return;
    }
    const bool sceneRebuild = m_deferredSceneRebuild || m_sceneLanguage != i18n::Service::instance().language();
    const bool refreshRegistry = m_deferredRefreshRegistry;
    const bool refreshFilterRow = m_deferredRefreshFilterRow;
    const bool rebuildEditorSheet = m_deferredRebuildEditorSheet;
    m_deferredSceneRebuild = false;
    m_deferredRefreshRegistry = false;
    m_deferredRefreshFilterRow = false;
    m_deferredRebuildEditorSheet = false;
    if (m_surface == nullptr) {
      return;
    }

    if (sceneRebuild) {
      m_rebuildRequested = true;
      m_contentRebuildRequested = false;
      m_settingsRegistryRefreshRequested = false;
      m_filterRowRefreshRequested = false;
    } else {
      if (refreshRegistry) {
        m_settingsRegistryRefreshRequested = true;
      }
      if (refreshFilterRow) {
        m_filterRowRefreshRequested = true;
      }
      if (m_sceneRoot == nullptr || m_contentContainer == nullptr) {
        m_rebuildRequested = true;
        m_settingsRegistryRefreshRequested = false;
        m_filterRowRefreshRequested = false;
      } else if (!m_rebuildRequested) {
        m_contentRebuildRequested = true;
      }
    }
    m_surface->requestLayout();
    if ((sceneRebuild || rebuildEditorSheet) && m_editorSheetModal != nullptr && m_editorSheetModal->isOpen()) {
      m_editorSheetModal->rebuildBody();
    }
    if (sceneRebuild && m_setup != nullptr) {
      m_setup->rebuildSheet();
    }
  });
}

void SettingsWindow::markPluginListDirty() {
  m_pluginListDirty = true;
  m_pluginListRefresh.advance();
}

void SettingsWindow::refreshPluginListIfNeeded() {
  if (m_pluginManager == nullptr || m_config == nullptr || !m_pluginListDirty || m_pluginListRefreshInFlight) {
    return;
  }

  m_pluginListRefreshInFlight = true;
  const LatestRequest::Ticket ticket = m_pluginListRefresh.ticket();
  auto* manager = m_pluginManager;
  PluginsConfig pluginsSnapshot = m_config->config().features.get<PluginsConfig>();
  // Refresh the browsable catalog (throttled) so newly published plugins and update
  // badges appear on open, then list against the fetched revision.
  auto fetchSources = manager->claimStaleCatalogFetches(pluginsSnapshot);
  SharedWorker::instance().post<std::vector<scripting::PluginStatus>>(
      std::weak_ptr<void>(m_aliveGuard),
      [fetchSources = std::move(fetchSources), pluginsSnapshot = std::move(pluginsSnapshot)] {
        scripting::PluginManager::fetchCatalogSources(fetchSources);
        return scripting::PluginManager::list(pluginsSnapshot, scripting::CatalogAccess::Network);
      },
      [this, ticket](std::vector<scripting::PluginStatus> plugins) mutable {
        m_pluginListRefreshInFlight = false;
        if (!m_pluginListRefresh.current(ticket)) {
          refreshPluginListIfNeeded();
          return;
        }
        m_pluginList = std::move(plugins);
        m_pluginListDirty = false;
        if (isOpen() && pageHasPart("plugins")) {
          requestContentRebuild(
              /*refreshRegistry=*/false, /*refreshFilterRow=*/false, /*rebuildEditorSheet=*/m_pluginStoreSheetOpen
          );
        }
      }
  );
}

void SettingsWindow::clearStatusMessage() {
  m_statusMessage.clear();
  m_statusIsError = false;
}

void SettingsWindow::clearTransientSettingsState() {
  m_pluginStoreRequest.cancel();
  m_pendingOpenWidgetInspectorName.clear();
  m_pendingOpenPluginSettingsId.clear();
  m_pendingOpenWindowRule.clear();
  m_gameRuleFailed.clear();
  m_editingWidgetName.clear();
  m_editingCapsuleGroupId.clear();
  m_renamingWidgetName.clear();
  m_pendingDeleteWidgetSettingPath.clear();
  m_creatingBarName.clear();
  m_renamingBarName.clear();
  m_renamingMonitorOverrideBarName.clear();
  m_renamingMonitorOverrideMatch.clear();
  m_renamingDockMonitorOverride.clear();
  m_pendingGestureKey.clear();
  m_pendingGestureVerb.clear();
  m_actionsExpandedFor.clear();
  m_pendingResetPageScope.clear();
  m_pendingEncryptedStorageReset = false;
  m_detail.clear();
  m_highlightKey.clear();
  if (m_widgetAddPopup != nullptr && m_widgetAddPopup->isOpen()) {
    m_widgetAddPopup->close();
  }
  if (m_configExportDialogModal != nullptr && m_configExportDialogModal->isOpen()) {
    m_configExportDialogModal->close();
  }
  if (m_searchPickerPopup != nullptr && m_searchPickerPopup->isOpen()) {
    m_searchPickerPopup->close();
  }
  // The remaining overlays belong to the page that opened them; closing the enrollment sheet stops its enrollment.
  dismissOpenSelectDropdown();
  if (m_actionsMenuPopup != nullptr && m_actionsMenuPopup->isOpen()) {
    m_actionsMenuPopup->close();
  }
  m_enrollAuth.cancel();
  if (m_enrollSheet != nullptr && m_enrollSheet->isOpen()) {
    m_enrollSheet->close();
  }
}

bool SettingsWindow::onPointerEvent(const PointerEvent& event) {
  if (!isOpen() || m_surface == nullptr) {
    return false;
  }

  if (m_widgetAddPopup != nullptr && m_widgetAddPopup->onPointerEvent(event)) {
    return true;
  }
  if (m_widgetAddPopup != nullptr
      && m_widgetAddPopup->isOpen()
      && !m_widgetAddPopup->isInitializing()
      && event.type == PointerEvent::Type::Button
      && event.pressed) {
    m_widgetAddPopup->close();
    return true;
  }
  if (m_enrollSheet != nullptr && m_enrollSheet->onPointerEvent(event)) {
    return true;
  }
  // The enrollment sheet is modal: a click on the window under it does nothing.
  if (m_enrollSheet != nullptr
      && m_enrollSheet->isOpen()
      && event.type == PointerEvent::Type::Button
      && event.pressed) {
    return true;
  }
  if (m_searchPickerPopup != nullptr && m_searchPickerPopup->onPointerEvent(event)) {
    return true;
  }
  if (m_searchPickerPopup != nullptr
      && m_searchPickerPopup->isOpen()
      && !m_searchPickerPopup->isInitializing()
      && event.type == PointerEvent::Type::Button
      && event.pressed) {
    m_searchPickerPopup->close();
    return true;
  }
  if (m_selectPopup != nullptr && m_selectPopup->isSelectDropdownOpen()) {
    if (m_selectPopup->onPointerEvent(event)) {
      return true;
    }
    if (event.type == PointerEvent::Type::Button && event.pressed) {
      m_selectPopup->closeSelectDropdown();
      return true;
    }
  }

  if (m_actionsMenuPopup != nullptr && m_actionsMenuPopup->onPointerEvent(event)) {
    return true;
  }
  if (m_actionsMenuPopup != nullptr
      && m_actionsMenuPopup->isOpen()
      && event.type == PointerEvent::Type::Button
      && event.pressed) {
    m_actionsMenuPopup->close();
    return true;
  }

  const bool onThis = (event.surface != nullptr && event.surface == m_surface.get());
  bool consumed = false;

  switch (event.type) {
  case PointerEvent::Type::Enter:
    if (onThis) {
      m_pointerInside = true;
      m_inputDispatcher.pointerEnter(static_cast<float>(event.sx), static_cast<float>(event.sy), event.serial);
    }
    break;
  case PointerEvent::Type::Leave:
    if (onThis) {
      m_pointerInside = false;
      m_inputDispatcher.pointerLeave();
    }
    break;
  case PointerEvent::Type::Motion:
    if (onThis || m_pointerInside) {
      if (onThis) {
        m_pointerInside = true;
      }
      const std::uint32_t serial = m_wayland != nullptr ? m_wayland->lastInputSerial() : 0;
      m_inputDispatcher.pointerMotion(static_cast<float>(event.sx), static_cast<float>(event.sy), serial);
      consumed = m_pointerInside;
    }
    break;
  case PointerEvent::Type::Button: {
    const bool pressed = event.pressed;
    if (onThis || m_pointerInside) {
      if (onThis) {
        m_pointerInside = true;
      }
      m_inputDispatcher.pointerMotion(static_cast<float>(event.sx), static_cast<float>(event.sy), event.serial);
      const bool back = event.button == BTN_SIDE || event.button == BTN_BACK;
      if (back || event.button == BTN_EXTRA || event.button == BTN_FORWARD) {
        if (pressed) {
          navigateHistory(back ? -1 : 1);
        }
        consumed = true;
        break;
      }
      if (pressed
          && event.button == BTN_LEFT
          && m_inputDispatcher.hoveredArea() == nullptr
          && headerDragRegionContains(static_cast<float>(event.sx), static_cast<float>(event.sy))) {
        m_surface->beginMove(event.serial);
        consumed = true;
        break;
      }
      m_inputDispatcher.pointerButton(
          static_cast<float>(event.sx), static_cast<float>(event.sy), event.button, pressed, event.serial, event.time,
          event.touch
      );
      consumed = m_pointerInside;
    }
    break;
  }
  case PointerEvent::Type::Axis:
    if (m_pointerInside) {
      m_inputDispatcher.pointerAxis(
          static_cast<float>(event.sx), static_cast<float>(event.sy), event.axis, event.axisSource, event.axisValue,
          event.axisDiscrete, event.axisValue120, event.axisLines
      );
      consumed = true;
    }
    break;
  }

  if (m_sceneRoot != nullptr && (m_sceneRoot->paintDirty() || m_sceneRoot->layoutDirty())) {
    if (m_sceneRoot->layoutDirty()) {
      m_surface->requestLayout();
    } else {
      m_surface->requestRedraw();
    }
  }

  return consumed;
}

void SettingsWindow::onKeyboardEvent(const KeyboardEvent& event) {
  if (!isOpen()) {
    return;
  }

  // An overlay inside its opening roundtrip takes no keys yet, and they are not the page's either.
  for (const DialogPopupHost* overlay : {static_cast<const DialogPopupHost*>(m_widgetAddPopup.get()),
                                         static_cast<const DialogPopupHost*>(m_enrollSheet.get()),
                                         static_cast<const DialogPopupHost*>(m_searchPickerPopup.get())}) {
    if (overlay != nullptr && overlay->isOpen() && overlay->isInitializing()) {
      return;
    }
  }

  if (m_widgetAddPopup != nullptr && m_widgetAddPopup->isOpen() && !m_widgetAddPopup->isInitializing()) {
    if (event.pressed && KeybindMatcher::matches(KeybindAction::Cancel, event.sym, event.modifiers)) {
      m_widgetAddPopup->close();
      return;
    }
    m_widgetAddPopup->onKeyboardEvent(event);
    return;
  }

  // The sheet takes the keys while it is open (Escape cancels it there).
  if (m_enrollSheet != nullptr && m_enrollSheet->isOpen() && !m_enrollSheet->isInitializing()) {
    m_enrollSheet->onKeyboardEvent(event);
    return;
  }

  if (m_searchPickerPopup != nullptr && m_searchPickerPopup->isOpen() && !m_searchPickerPopup->isInitializing()) {
    if (event.pressed && KeybindMatcher::matches(KeybindAction::Cancel, event.sym, event.modifiers)) {
      m_searchPickerPopup->close();
      return;
    }
    m_searchPickerPopup->onKeyboardEvent(event);
    return;
  }

  if (m_selectPopup != nullptr && m_selectPopup->isSelectDropdownOpen()) {
    m_selectPopup->onKeyboardEvent(event);
    return;
  }

  if (m_modalHost.onKeyboardEvent(event)) {
    return;
  }

  // "Keep these display settings?": Enter keeps, Escape goes back.
  if (event.pressed && m_displayConfirmSecondsLeft > 0 && m_selectedSection == "displays") {
    const bool keep = KeybindMatcher::matches(KeybindAction::Validate, event.sym, event.modifiers);
    if (keep || KeybindMatcher::matches(KeybindAction::Cancel, event.sym, event.modifiers)) {
      finishDisplayConfirm(keep);
      return;
    }
  }

  if (const InputArea* focused = m_inputDispatcher.focusedArea(); focused != nullptr && focused->capturesAllKeys()) {
    m_inputDispatcher.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
    requestSceneInvalidation(m_sceneRoot.get(), m_surface.get());
    return;
  }

  const auto requestRebuild = [this] {
    if (m_surface != nullptr) {
      m_rebuildRequested = true;
      m_surface->requestLayout();
    }
  };
  if (event.pressed && KeybindMatcher::matches(KeybindAction::Cancel, event.sym, event.modifiers)) {
    if (m_actionsMenuPopup != nullptr && m_actionsMenuPopup->isOpen()) {
      m_actionsMenuPopup->close();
      return;
    }
    if (!m_editingWidgetName.empty()
        || !m_editingCapsuleGroupId.empty()
        || !m_renamingWidgetName.empty()
        || !m_pendingDeleteWidgetSettingPath.empty()
        || !m_creatingBarName.empty()
        || !m_renamingBarName.empty()
        || !m_renamingMonitorOverrideBarName.empty()
        || !m_renamingDockMonitorOverride.empty()
        || !m_pendingGestureKey.empty()) {
      m_editingWidgetName.clear();
      m_editingCapsuleGroupId.clear();
      m_renamingWidgetName.clear();
      m_pendingDeleteWidgetSettingPath.clear();
      m_creatingBarName.clear();
      m_renamingBarName.clear();
      m_renamingMonitorOverrideBarName.clear();
      m_renamingMonitorOverrideMatch.clear();
      m_renamingDockMonitorOverride.clear();
      m_pendingGestureKey.clear();
      m_pendingGestureVerb.clear();
      requestRebuild();
      return;
    }
    if (m_searchOpen || !m_searchQuery.empty()) {
      goBack();
      return;
    }
    const InputArea* focused = m_inputDispatcher.focusedArea();
    if (m_searchQuery.empty() && (focused == nullptr || focused->textInputClient() == nullptr) && navigateUp()) {
      return;
    }
  }
  if (event.pressed && !event.preedit && event.modifiers == KeyMod::Alt
      && (event.sym == XKB_KEY_Left || event.sym == XKB_KEY_Right)) {
    navigateHistory((event.sym == XKB_KEY_Left) != Style::rtl() ? -1 : 1);
    return;
  }
  if (event.pressed && !m_modalHost.isOpen() && event.modifiers == 0 && event.sym == XKB_KEY_F9) {
    m_sidebarHidden = !m_sidebarHidden;
    requestSceneRebuild();
    return;
  }
  if (event.pressed
      && !event.preedit
      && (event.modifiers & KeyMod::Ctrl) != 0
      && (event.sym == XKB_KEY_f || event.sym == XKB_KEY_F)) {
    if (m_settingsSearchInput != nullptr && m_settingsSearchInput->inputArea() != nullptr) {
      m_inputDispatcher.setFocus(m_settingsSearchInput->inputArea());
    } else {
      openSearch({});
    }
    if (m_surface != nullptr) {
      m_surface->requestRedraw();
    }
    return;
  }
  // A text field keeps its own undo.
  if (event.pressed
      && !event.preedit
      && (event.modifiers == KeyMod::Ctrl || event.modifiers == (KeyMod::Ctrl | KeyMod::Shift))
      && (event.sym == XKB_KEY_z || event.sym == XKB_KEY_Z)) {
    const InputArea* focused = m_inputDispatcher.focusedArea();
    if (focused == nullptr || focused->textInputClient() == nullptr) {
      if ((event.modifiers & KeyMod::Shift) != 0) {
        redoChange();
      } else {
        undoLastChange();
      }
      return;
    }
  }
  if (event.pressed
      && !event.preedit
      && (event.modifiers & KeyMod::Ctrl) != 0
      && (event.sym == XKB_KEY_Tab || event.sym == XKB_KEY_ISO_Left_Tab)) {
    openNeighbourPage((event.modifiers & KeyMod::Shift) != 0 ? -1 : 1);
    return;
  }
  if (event.pressed
      && !event.preedit
      && m_inputDispatcher.focusedArea() == nullptr
      && (m_actionsMenuPopup == nullptr || !m_actionsMenuPopup->isOpen())
      && isSettingsSearchTypingKey(event)) {
    if (m_settingsSearchInput == nullptr || m_settingsSearchInput->inputArea() == nullptr) {
      // A page shows only the search button: the field opens with what was typed.
      openSearch(event.sym == XKB_KEY_slash ? std::string{} : StringUtils::utf32ToUtf8(event.utf32));
      return;
    }
    m_inputDispatcher.setFocus(m_settingsSearchInput->inputArea());
    // "/" is the field's keycap hint: it only focuses, every other key also types.
    if (event.sym != XKB_KEY_slash || event.modifiers != 0) {
      m_inputDispatcher.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
    }
    requestSceneInvalidation(m_sceneRoot.get(), m_surface.get());
    return;
  }
  m_inputDispatcher.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
  if (m_sceneRoot != nullptr && m_surface != nullptr && (m_sceneRoot->paintDirty() || m_sceneRoot->layoutDirty())) {
    if (m_sceneRoot->layoutDirty()) {
      m_surface->requestLayout();
    } else {
      m_surface->requestRedraw();
    }
  }
}

void SettingsWindow::onThemeChanged() {
  if (isOpen() && !(settings::frameColors().cardFill == m_builtCardFill)) {
    requestContentRebuild();
  }
  requestRedraw();
}

void SettingsWindow::onWindowButtonsChanged() {
  if (isOpen()) {
    requestSceneRebuild();
  }
}

void SettingsWindow::requestRedraw() {
  if (isOpen()) {
    if (m_widgetAddPopup != nullptr && m_widgetAddPopup->isOpen()) {
      m_widgetAddPopup->requestRedraw();
    }
    if (m_configExportDialogModal != nullptr && m_configExportDialogModal->isOpen()) {
      m_configExportDialogModal->requestRedraw();
    }
    if (m_editorSheetModal != nullptr && m_editorSheetModal->isOpen()) {
      m_editorSheetModal->requestRedraw();
    }
    m_surface->requestRedraw();
  }
}

void SettingsWindow::onFontChanged() {
  if (isOpen()) {
    if (m_widgetAddPopup != nullptr && m_widgetAddPopup->isOpen()) {
      m_widgetAddPopup->requestLayout();
    }
    if (m_configExportDialogModal != nullptr && m_configExportDialogModal->isOpen()) {
      m_configExportDialogModal->requestLayout();
    }
    if (m_editorSheetModal != nullptr && m_editorSheetModal->isOpen()) {
      m_editorSheetModal->requestLayout();
    }
    requestSceneRebuild();
  }
}

void SettingsWindow::onExternalOptionsChanged() { requestSceneRebuild(); }

void SettingsWindow::onPluginsChanged() {
  markPluginListDirty();
  if (isOpen() && pageHasPart("plugins")) {
    // The plugin store's body shows install progress, so it needs the rebuild; any other
    // editor sheet would just lose its focus for an unrelated plugin event.
    requestContentRebuild(
        /*refreshRegistry=*/false, /*refreshFilterRow=*/false, /*rebuildEditorSheet=*/m_pluginStoreSheetOpen
    );
  }
}

void SettingsWindow::invalidatePluginSourceCache(const std::string& sourceName) {
  m_pluginFileCache.invalidateSource(sourceName);
}

void SettingsWindow::syncBlur() {
  if (m_surface == nullptr) {
    return;
  }
  if (!m_glassWindow || m_panelBackground == nullptr) {
    if (m_blurSent.has_value()) {
      m_surface->clearBlurRegion();
      m_blurSent.reset();
    }
    return;
  }
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(m_panelBackground, x, y);
  const InputRect rect{
      .x = static_cast<int>(std::floor(x)),
      .y = static_cast<int>(std::floor(y)),
      .width = static_cast<int>(std::ceil(m_panelBackground->width())),
      .height = static_cast<int>(std::ceil(m_panelBackground->height())),
  };
  if (m_blurSent.has_value()
      && m_blurSent->x == rect.x
      && m_blurSent->y == rect.y
      && m_blurSent->width == rect.width
      && m_blurSent->height == rect.height) {
    return;
  }
  m_blurSent = rect;
  m_surface->setBlurRegion({rect});
}
