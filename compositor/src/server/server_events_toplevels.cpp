#include "config/config_watcher.h"
#include "core/cpu_boost.h"
#include "core/log.h"
#include "desktop-unstable-v1-protocol.h"
#include "input/agent_focus.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/gestures.h"
#include "input/input_capture.h"
#include "input/keyboard.h"
#include "input/keyboard_leds.h"
#include "input/seat.h"
#include "input/system_keymap.h"
#include "input/text_input.h"
#include "layer/layer_surface.h"
#include "layout/scrolling.h"
#include "lock/session_lock.h"
#include "output/display_store.h"
#include "output/identity.h"
#include "output/mirror.h"
#include "output/output.h"
#include "overview/app_icons.h"
#include "overview/overview.h"
#include "qos/controller.h"
#include "scene/effect_registry.h"
#include "scene/hint_rect.h"
#include "scene/launch_feedback.h"
#include "scene/quit_confirm.h"
#include "server/allocator.h"
#include "server/backend_manager.h"
#include "server/desktop_output_manager.h"
#include "server/desktop_settings_manager.h"
#include "server/desktop_shell.h"
#include "server/dsk_surface.h"
#include "server/ipc.h"
#include "server/server.h"
#include "server/server_events_internal.h"
#include "server/session_settings.h"
#include "view/popup.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace andromeda {

  namespace {
    constexpr Logger kLog("server");
    using server_events::viewForToplevel;

    View* viewForSurface(Server& server, wlr_surface* surface) {
      if (surface == nullptr) {
        return nullptr;
      }
      if (View* view = View::fromSurface(surface)) {
        return view;
      }
      wlr_surface* root = wlr_surface_get_root_surface(surface);
      return viewForToplevel(server, wlr_xdg_toplevel_try_from_wlr_surface(root));
    }

    bool documentOriginCurrent(
        const FirstMapLaunchReceipt<View, Workspace, Output>::Origin& origin, const Server& server
    ) {
      return !server.sessionLocked()
          && origin.sessionTicket == server.sessionActivityTicket()
          && origin.deadline > std::chrono::steady_clock::now()
          && origin.source && origin.source->mapped() && origin.source->activated()
          && origin.workspace && origin.workspace->active()
          && origin.workspace->activationCurrent(origin.workspaceActivation)
          && origin.output && origin.source->workspace() == origin.workspace.get()
          && origin.source->currentOutput() == origin.output.get();
    }

    bool sameWaylandClient(const wlr_surface* first, const wlr_surface* second) {
      if (first == nullptr || second == nullptr || first->resource == nullptr || second->resource == nullptr) {
        return false;
      }
      return wl_resource_get_client(first->resource) == wl_resource_get_client(second->resource);
    }

    std::optional<std::string> processEnvironmentValue(pid_t pid, std::string_view name) {
      if (pid <= 0 || name.empty()) {
        return std::nullopt;
      }
      constexpr size_t kMaximumEnvironmentSize = 1024 * 1024;
      std::ifstream stream("/proc/" + std::to_string(pid) + "/environ", std::ios::binary);
      if (!stream) {
        return std::nullopt;
      }
      std::string environment;
      std::array<char, 16 * 1024> chunk{};
      while (stream.read(chunk.data(), chunk.size()) || stream.gcount() > 0) {
        environment.append(chunk.data(), static_cast<size_t>(stream.gcount()));
        if (environment.size() > kMaximumEnvironmentSize) {
          return std::nullopt;
        }
      }
      const std::string prefix = std::string(name) + "=";
      size_t offset = 0;
      while (offset < environment.size()) {
        const size_t end = environment.find('\0', offset);
        const size_t length = (end == std::string::npos ? environment.size() : end) - offset;
        const std::string_view entry(environment.data() + offset, length);
        if (entry.starts_with(prefix)) {
          return std::string(entry.substr(prefix.size()));
        }
        if (end == std::string::npos) {
          break;
        }
        offset = end + 1;
      }
      return std::nullopt;
    }

    wlr_xdg_toplevel_decoration_v1_mode resolvedDecorationMode(wlr_xdg_toplevel_decoration_v1* decoration) {
      // Only clients whose connection prefers SSD can see the manager. Honor
      // an explicit request, otherwise keep the server-side preference.
      wlr_xdg_toplevel_decoration_v1_mode mode = decoration->requested_mode;
      if (mode == WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_NONE) {
        mode = WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
      }
      return mode;
    }

    struct XdgDecorationWatch {
      wlr_xdg_toplevel_decoration_v1* decoration = nullptr;
      wlr_xdg_toplevel_decoration_v1_mode pendingMode = WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
      wl_listener requestMode{};
      wl_listener surfaceCommit{};
      wl_listener destroy{};
    };

    void clearDecorationCommit(XdgDecorationWatch* watch) {
      if (watch->surfaceCommit.notify == nullptr) {
        return;
      }
      wl_list_remove(&watch->surfaceCommit.link);
      watch->surfaceCommit.notify = nullptr;
    }

    void onDecorationSurfaceCommit(wl_listener* listener, void* /*data*/) {
      XdgDecorationWatch* watch;
      watch = wl_container_of(listener, watch, surfaceCommit);
      if (watch->decoration == nullptr
          || watch->decoration->toplevel == nullptr
          || !watch->decoration->toplevel->base->initial_commit) {
        return;
      }
      wlr_xdg_toplevel_decoration_v1_set_mode(watch->decoration, watch->pendingMode);
      clearDecorationCommit(watch);
    }

    void applyXdgDecorationMode(XdgDecorationWatch* watch) {
      if (watch == nullptr || watch->decoration == nullptr || watch->decoration->toplevel == nullptr) {
        return;
      }
      wlr_xdg_surface* surface = watch->decoration->toplevel->base;
      if (surface == nullptr) {
        return;
      }
      watch->pendingMode = resolvedDecorationMode(watch->decoration);
      View* view = View::fromSurface(surface->surface);
      if (view != nullptr)
        view->setXdgDecorationPreference(watch->pendingMode == WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
      // set_mode schedules a configure; that asserts unless the xdg_surface is ready.
      if (surface->initialized) {
        clearDecorationCommit(watch);
        wlr_xdg_toplevel_decoration_v1_set_mode(watch->decoration, watch->pendingMode);
        if (view != nullptr)
          view->transitionConfigure(ConfigureEvent::Scheduled);
        return;
      }
      if (watch->surfaceCommit.notify != nullptr) {
        return;
      }
      watch->surfaceCommit.notify = onDecorationSurfaceCommit;
      wl_signal_add(&surface->surface->events.commit, &watch->surfaceCommit);
    }

    void onDecorationRequestMode(wl_listener* listener, void* /*data*/) {
      XdgDecorationWatch* watch;
      watch = wl_container_of(listener, watch, requestMode);
      applyXdgDecorationMode(watch);
    }

    void onDecorationDestroy(wl_listener* listener, void* /*data*/) {
      XdgDecorationWatch* watch;
      watch = wl_container_of(listener, watch, destroy);
      if (watch->decoration != nullptr) {
        if (watch->decoration->toplevel != nullptr && watch->decoration->toplevel->base != nullptr) {
          if (View* view = View::fromSurface(watch->decoration->toplevel->base->surface))
            view->setXdgDecorationPreference(std::nullopt);
        }
        watch->decoration->data = nullptr;
      }
      wl_list_remove(&watch->requestMode.link);
      clearDecorationCommit(watch);
      wl_list_remove(&watch->destroy.link);
      delete watch;
    }

    struct LegacyDecorationWatch {
      wlr_server_decoration* decoration = nullptr;
      wl_listener mode{};
      wl_listener destroy{};
    };

    void applyLegacyDecorationMode(wlr_server_decoration* decoration) {
      if (View* view = View::fromSurface(decoration->surface))
        view->setLegacyDecorationPreference(decoration->mode == WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
    }

    void onLegacyDecorationMode(wl_listener* listener, void*) {
      LegacyDecorationWatch* watch;
      watch = wl_container_of(listener, watch, mode);
      applyLegacyDecorationMode(watch->decoration);
    }

    void onLegacyDecorationDestroy(wl_listener* listener, void*) {
      LegacyDecorationWatch* watch;
      watch = wl_container_of(listener, watch, destroy);
      if (View* view = View::fromSurface(watch->decoration->surface))
        view->setLegacyDecorationPreference(std::nullopt);
      wl_list_remove(&watch->mode.link);
      wl_list_remove(&watch->destroy.link);
      delete watch;
    }
  } // namespace

  namespace server_events {
    View* viewForToplevel(Server& server, wlr_xdg_toplevel* toplevel) {
      if (toplevel == nullptr) {
        return nullptr;
      }
      for (const auto& entry : server.registry().all()) {
        if (entry->toplevel() == toplevel) {
          return entry.get();
        }
      }
      return nullptr;
    }
  } // namespace server_events

  ov::AppIcons& Server::appIcons() {
    if (!m_appIcons) {
      m_appIcons = std::make_unique<ov::AppIcons>(wl_display_get_event_loop(m_display));
    }
    return *m_appIcons;
  }

  void Server::onNewXdgToplevel(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newXdgToplevel);
    View& view = self->adoptView(std::make_unique<View>(*self, static_cast<wlr_xdg_toplevel*>(data)));
    wlr_server_decoration* decoration = nullptr;
    wl_list_for_each(decoration, &self->m_serverDecorationManager->decorations, link) {
      if (decoration->surface == view.rootSurface()) {
        view.setLegacyDecorationPreference(decoration->mode == WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
        break;
      }
    }
  }

  View& Server::adoptView(std::unique_ptr<View> view) {
    View& adopted = m_registry.add(std::move(view));
    assignLaunchOriginFromEnvironment(adopted);
    return adopted;
  }

  void Server::onSetXdgToplevelTag(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_setXdgToplevelTag);
    const auto* event = static_cast<wlr_xdg_toplevel_tag_manager_v1_set_tag_event*>(data);
    if (View* view = viewForToplevel(*self, event->toplevel)) {
      view->setXdgTag(event->tag != nullptr ? event->tag : "");
    }
  }

  void Server::onSetXdgToplevelIcon(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_setXdgToplevelIcon);
    const auto* event = static_cast<wlr_xdg_toplevel_icon_manager_v1_set_icon_event*>(data);
    if (View* view = viewForToplevel(*self, event->toplevel)) {
      view->setIconName(event->icon != nullptr && event->icon->name != nullptr ? event->icon->name : "");
    }
  }

  void Server::onSystemBellRing(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_systemBellRing);
    const auto* event = static_cast<wlr_xdg_system_bell_v1_ring_event*>(data);
    const View* view = event->surface != nullptr ? View::fromSurface(event->surface) : nullptr;
    const char* appId = view != nullptr ? view->toplevel()->app_id : nullptr;
    if (self->m_desktopShell == nullptr || !self->m_desktopShell->sendBell(appId != nullptr ? appId : "")) {
      kLog.debug("system bell from '{}' with no shell to ring it", appId != nullptr ? appId : "");
    }
  }

  void Server::onNewXdgDialog(wl_listener* /*listener*/, void* data) {
    auto* dialog = static_cast<wlr_xdg_dialog_v1*>(data);
    if (View* view = View::fromSurface(dialog->xdg_toplevel->base->surface)) {
      view->setDialog(dialog);
    }
  }

  void Server::onNewXdgPopup(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newXdgPopup);
    auto* popup = static_cast<wlr_xdg_popup*>(data);
    // Layer-shell popups (and any popup without a parent yet) are handled
    // elsewhere; parent can be null when xdg_shell emits new_popup.
    if (popup->parent == nullptr || wlr_xdg_surface_try_from_wlr_surface(popup->parent) == nullptr) {
      return;
    }
    View* owner = View::fromSurface(popup->parent);
    new Popup(popup, nullptr, owner != nullptr ? owner->captureTree() : nullptr, self);
  }

  void Server::onNewXdgDecoration(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newXdgDecoration);
    auto* decoration = static_cast<wlr_xdg_toplevel_decoration_v1*>(data);
    auto* watch = new XdgDecorationWatch{.decoration = decoration};
    decoration->data = watch;
    watch->requestMode.notify = onDecorationRequestMode;
    wl_signal_add(&decoration->events.request_mode, &watch->requestMode);
    watch->destroy.notify = onDecorationDestroy;
    wl_signal_add(&decoration->events.destroy, &watch->destroy);
    applyXdgDecorationMode(watch);
    (void)self;
  }

  void Server::onNewLegacyDecoration(wl_listener*, void* data) {
    auto* decoration = static_cast<wlr_server_decoration*>(data);
    auto* watch = new LegacyDecorationWatch{.decoration = decoration};
    watch->mode.notify = onLegacyDecorationMode;
    wl_signal_add(&decoration->events.mode, &watch->mode);
    watch->destroy.notify = onLegacyDecorationDestroy;
    wl_signal_add(&decoration->events.destroy, &watch->destroy);
    applyLegacyDecorationMode(decoration);
  }

  void Server::onRequestActivate(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_requestActivate);
    auto* event = static_cast<wlr_xdg_activation_v1_request_activate_event*>(data);
    wlr_xdg_activation_token_v1* token = event->token;
    const char* tokenName = token != nullptr ? wlr_xdg_activation_token_v1_get_name(token) : nullptr;
    const auto* watch = token != nullptr ? static_cast<ActivationTokenWatch*>(token->data) : nullptr;
    const bool trusted = watch != nullptr && (watch->compositorIssued || watch->inputBacked);
    const auto now = self->activationContext();
    const auto origin = watch != nullptr ? watch->context : now;
    const bool current = origin.current(now);
    const auto age = watch != nullptr
        ? std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - watch->createdAt)
              .count()
        : -1;
    View* source = token != nullptr ? viewForSurface(*self, token->surface) : nullptr;
    View* target = viewForSurface(*self, event->surface);
    Workspace* targetWorkspace = target != nullptr ? target->workspace() : nullptr;
    const bool targetKeyboardFocused = self->m_seat != nullptr
        && self->m_seat->wlr()->keyboard_state.focused_surface != nullptr
        && wlr_surface_get_root_surface(self->m_seat->wlr()->keyboard_state.focused_surface)
            == wlr_surface_get_root_surface(event->surface);
    const bool targetPointerFocused = self->m_seat != nullptr
        && self->m_seat->wlr()->pointer_state.focused_surface != nullptr
        && wlr_surface_get_root_surface(self->m_seat->wlr()->pointer_state.focused_surface)
            == wlr_surface_get_root_surface(event->surface);
    kLog.debug(
        "xdg-activation activate token='{}' age_ms={} serial={} seat={} source_surface={} source_pid={} "
        "source_app_id='{}' app_id_hint='{}' target_surface={} target_pid={} target_app_id='{}' mapped={} "
        "visible={} keyboard_focused={} pointer_focused={} workspace='{}' workspace_active={} other_workspace={} "
        "locked={}",
        tokenName != nullptr ? tokenName : "<unknown>", age, token != nullptr ? token->serial : 0,
        static_cast<const void*>(token != nullptr ? token->seat : nullptr),
        static_cast<const void*>(token != nullptr ? token->surface : nullptr),
        surfaceClientPid(token != nullptr ? token->surface : nullptr),
        source != nullptr && source->appId() != nullptr ? source->appId() : "",
        token != nullptr && token->app_id != nullptr ? token->app_id : "", static_cast<const void*>(event->surface),
        surfaceClientPid(event->surface), target != nullptr && target->appId() != nullptr ? target->appId() : "",
        target != nullptr && target->mapped(), target != nullptr && target->onActiveWorkspace(), targetKeyboardFocused,
        targetPointerFocused, Private{targetWorkspace != nullptr ? targetWorkspace->name() : ""},
        targetWorkspace != nullptr && targetWorkspace->active(),
        targetWorkspace != nullptr && !targetWorkspace->active(), self->sessionLocked()
    );
    // A purpose-marked token is no longer an ordinary activation. If the
    // exact receiver is no longer ready, do not let legacy policy choose a
    // different target. Non-guarded activations never enter this check.
    if (watch != nullptr && watch->documentOpenMarked && !documentOpenTargetCurrent(target, event->surface, *token)) {
      if (const auto reply = watch->documentReply.lock()) {
        reply->publish(false, self->sessionActivityTicket());
      }
      return;
    }
    if (target != nullptr && target->mapped() && tokenName != nullptr) {
      self->endLaunchBusy(std::string(tokenName)); // the launch raised a running app
    }
    bool launchStartup = false;
    if (target != nullptr && !target->mapped() && tokenName != nullptr) {
      target->noteLaunchToken(tokenName);
    }
    if (target != nullptr && token != nullptr) {
      const bool assigned = self->claimLaunchOrigin(*target, token);
      const bool associated = tokenName != nullptr && target->consumeLaunchActivation(tokenName);
      launchStartup = assigned || associated;
      if (assigned && associated && event->surface != nullptr && !self->sessionLocked()) {
        observeDocumentOpenPlacement(*target, *event->surface, *token);
      }
    }
    if (watch != nullptr && watch->agentBacked && target != nullptr) {
      if (target->mapped()) {
        target->setUrgent(!target->activated());
      } else {
        target->deferBackgroundActivation();
      }
      return;
    }
    if (target != nullptr && !target->mapped() && (launchStartup || !current)) {
      // Honor a placement already assigned above, but retain a no-focus
      // decision for a retired request so startup focus cannot revive it.
      target->deferActivation(trusted, origin);
      return;
    }
    if (!current) {
      return;
    }

    wlr_surface* root = wlr_surface_get_root_surface(event->surface);
    wlr_xdg_toplevel* toplevel = wlr_xdg_toplevel_try_from_wlr_surface(root);
    if (toplevel == nullptr) {
      return;
    }

    for (const auto& entry : self->m_registry.all()) {
      if (entry->toplevel() == toplevel) {
        const std::optional<bool> rulePolicy = entry->resolvedRules().focusOnActivate;
        const bool focusOnActivate = rulePolicy.value_or(trusted || generalSettings().focusOnActivate);
        Output* preferredOutput = self->outputFromWlr(self->preferredOutput());
        Workspace* preferredWorkspace = preferredOutput != nullptr && preferredOutput->workspaceGroup() != nullptr
            ? preferredOutput->workspaceGroup()->active()
            : nullptr;
        const bool launchAway = launchStartup
            && (self->m_scratchpadManager != nullptr && self->m_scratchpadManager->contains(entry.get())
                    ? self->m_scratchpadManager->activeOn(preferredOutput)
                        != self->m_scratchpadManager->nameFor(entry.get())
                    : entry->workspace() != preferredWorkspace);
        const bool alreadyFocused = entry->activated();
        kLog.debug(
            "xdg-activation policy target_app_id='{}' trusted={} compositor_issued={} input_backed={} mapped={} "
            "focus_on_activate={} already_focused={} action={}",
            entry->appId() != nullptr ? entry->appId() : "", trusted, watch != nullptr && watch->compositorIssued,
            watch != nullptr && watch->inputBacked, entry->mapped(), focusOnActivate, alreadyFocused,
            alreadyFocused ? "none"
                           : (entry->mapped() ? (focusOnActivate && !launchAway ? "focus" : "urgent") : "defer")
        );
        if (alreadyFocused) {
          entry->setUrgent(false);
        } else if (!entry->mapped()) {
          entry->deferActivation(trusted, origin);
        } else if (focusOnActivate && !launchAway) {
          self->focusView(entry.get(), FocusReason::XdgActivation);
        } else {
          entry->setUrgent(true);
        }
        return;
      }
    }
  }

  void Server::onNewActivationToken(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newActivationToken);
    auto* token = static_cast<wlr_xdg_activation_token_v1*>(data);
    self->trackActivationToken(token, false);

    View* source = viewForSurface(*self, token->surface);
    const char* tokenName = wlr_xdg_activation_token_v1_get_name(token);
    kLog.debug(
        "xdg-activation token token='{}' serial={} seat={} source_surface={} source_pid={} source_app_id='{}' "
        "app_id_hint='{}' source_mapped={} source_visible={} source_keyboard_focused={} source_pointer_focused={}",
        tokenName != nullptr ? tokenName : "<unknown>", token->serial, static_cast<const void*>(token->seat),
        static_cast<const void*>(token->surface), surfaceClientPid(token->surface),
        source != nullptr && source->appId() != nullptr ? source->appId() : "",
        token->app_id != nullptr ? token->app_id : "", source != nullptr && source->mapped(),
        source != nullptr && source->onActiveWorkspace(),
        source != nullptr
            && self->m_seat != nullptr
            && self->m_seat->wlr()->keyboard_state.focused_surface != nullptr
            && wlr_surface_get_root_surface(self->m_seat->wlr()->keyboard_state.focused_surface)
                == wlr_surface_get_root_surface(token->surface),
        source != nullptr
            && self->m_seat != nullptr
            && self->m_seat->wlr()->pointer_state.focused_surface != nullptr
            && wlr_surface_get_root_surface(self->m_seat->wlr()->pointer_state.focused_surface)
                == wlr_surface_get_root_surface(token->surface)
    );
  }

  void Server::beginLaunchBusy(std::string token, std::string appId) {
    constexpr auto kBusyLimit = std::chrono::seconds(5);
    const auto now = std::chrono::steady_clock::now();
    m_launchBusy.push_back(
        {.token = std::move(token), .appId = std::move(appId), .requestedAt = now, .deadline = now + kBusyLimit}
    );
    syncLaunchBusy();
  }

  std::optional<wlr_box> Server::layerBoxToLayout(wlr_surface* surface, const wlr_box& box) const {
    const LayerSurface* layer = surface != nullptr ? LayerSurface::fromSurface(surface) : nullptr;
    if (layer == nullptr || layer->scene() == nullptr || box.width <= 0 || box.height <= 0) {
      return std::nullopt;
    }
    int x = 0;
    int y = 0;
    wlr_scene_node_coords(&layer->scene()->tree->node, &x, &y);
    return wlr_box{x + box.x, y + box.y, box.width, box.height};
  }

  void Server::setLaunchFrom(wlr_surface* surface, const wlr_box& box) {
    const LayerSurface* layer = LayerSurface::fromSurface(surface);
    if (layer == nullptr || layer->scene() == nullptr) {
      return;
    }
    int x = 0;
    int y = 0;
    wlr_scene_node_coords(&layer->scene()->tree->node, &x, &y);
    m_launchFrom = LaunchFrom{
        .from = {x + box.x, y + box.y, box.width, box.height},
        .output = layer->output(),
        .at = std::chrono::steady_clock::now(),
    };
    kLog.debug("launch from {},{} {}x{}", m_launchFrom->from.x, m_launchFrom->from.y, box.width, box.height);
  }

  void Server::dropLaunchFrom() { m_launchFrom.reset(); }

  void Server::beginLaunchFeedback(const std::string& token, const std::string& appId) {
    constexpr auto kLaunchFromLimit = std::chrono::seconds(1);
    if (!m_launchFrom || m_launchFrom->output == nullptr
        || std::chrono::steady_clock::now() - m_launchFrom->at > kLaunchFromLimit) {
      dropLaunchFrom();
      return;
    }
    kLog.debug("launch feedback for token '{}'", token);
    appIcons().refreshTheme();
    m_launchFeedback.emplace_back(
        token, std::make_unique<LaunchFeedback>(
                   *m_animationLoop, m_launchFrom->output.get(), shellLayerTree(ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY),
                   appIcons(), appId, m_launchFrom->from, m_launchFrom->output->usableArea()
               )
    );
    dropLaunchFrom();
  }

  std::optional<wlr_box> Server::finishLaunchFeedback(const std::string& token) {
    for (auto& [name, feedback] : m_launchFeedback) {
      if (name == token) {
        if (feedback->finished()) {
          return std::nullopt;
        }
        const wlr_box icon = feedback->box();
        feedback->finish();
        return icon;
      }
    }
    return std::nullopt;
  }

  // token: the launch token of the window; a window without one ends the oldest launch that has an app id hint.
  std::optional<wlr_box> Server::endLaunchBusy(const std::optional<std::string>& token, std::string_view windowAppId) {
    if (token && m_cpuBoost != nullptr) {
      m_cpuBoost->launchMapped(*token);
    }
    const auto match = token ? std::ranges::find(m_launchBusy, *token, &LaunchBusy::token)
                             : std::ranges::find_if(m_launchBusy, [](const LaunchBusy& b) { return !b.appId.empty(); });
    // Without a token the window ends the feedback of the launch it ends here, not the first one listed, which may be
    // another launch's that is already growing out.
    std::optional<wlr_box> icon;
    if (token) {
      icon = finishLaunchFeedback(*token);
    } else if (match != m_launchBusy.end()) {
      icon = finishLaunchFeedback(match->token);
    }
    if (match != m_launchBusy.end()) {
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - match->requestedAt
      );
      kLog.info(
          "launch {} {} in {} ms ({})", match->appId.empty() ? windowAppId : std::string_view(match->appId),
          windowAppId.empty() ? "raised" : "mapped", ms.count(), token ? "token" : "unmatched"
      );
      m_launchBusy.erase(match);
      syncLaunchBusy();
    }
    return icon;
  }

  void Server::syncLaunchBusy() {
    const auto now = std::chrono::steady_clock::now();
    // A launch without a window by its deadline loses its launch CPU weight.
    std::erase_if(m_launchBusy, [this, now](const LaunchBusy& busy) {
      if (busy.deadline > now) {
        return false;
      }
      if (m_cpuBoost != nullptr && !busy.appId.empty()) {
        m_cpuBoost->expireLaunch(busy.appId);
      }
      finishLaunchFeedback(busy.token);
      return true;
    });
    if (m_launchBusyTimer != nullptr) {
      int delayMs = 0;
      if (!m_launchBusy.empty()) {
        const auto next = std::ranges::min(m_launchBusy, {}, &LaunchBusy::deadline).deadline;
        delayMs = static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(next - now).count()) + 1;
      }
      wl_event_source_timer_update(m_launchBusyTimer, delayMs);
    }
    if (m_cursor != nullptr) {
      m_cursor->setLaunchBusy(std::ranges::any_of(m_launchBusy, [](const LaunchBusy& b) { return !b.appId.empty(); }));
    }
  }

  int Server::onLaunchBusyTimer(void* data) {
    static_cast<Server*>(data)->syncLaunchBusy();
    return 0;
  }

  void Server::trackActivationToken(wlr_xdg_activation_token_v1* token, bool compositorIssued) {
    auto* watch = new ActivationTokenWatch();
    watch->server = this;
    watch->createdAt = std::chrono::steady_clock::now();
    watch->context = activationContext();
    watch->compositorIssued = compositorIssued;
    // wlroots has checked that the seat serial went to this client, not that it is recent. The seat's latest click or
    // touch counts; any other serial only from the client that holds the keyboard (a key in the focused window), so a
    // background client cannot steal focus with a serial it got long ago.
    const bool latestClick = token->seat != nullptr
        && token->serial != 0
        && (token->seat->pointer_state.grab_serial == token->serial
            || token->seat->touch_state.grab_serial == token->serial);
    const bool fromKeyboardFocus = token->seat != nullptr
        && token->serial != 0
        && sameWaylandClient(token->seat->keyboard_state.focused_surface, token->surface);
    watch->inputBacked = !compositorIssued && (latestClick || fromKeyboardFocus);
    watch->pointerBacked = watch->inputBacked && latestClick;
    watch->agentBacked =
        !compositorIssued && token->serial != 0 && m_agentFocus != nullptr && m_agentFocus->sent(token->serial);
    if (const char* tokenName = wlr_xdg_activation_token_v1_get_name(token)) {
      watch->tokenName = tokenName;
    }

    Workspace* launchWorkspace = nullptr;
    if (compositorIssued) {
      if (Output* output = outputFromWlr(preferredOutput()); output != nullptr && output->workspaceGroup() != nullptr) {
        launchWorkspace = output->workspaceGroup()->active();
        if (m_scratchpadManager != nullptr) {
          watch->launchScratchpad = m_scratchpadManager->activeOn(output);
        }
      }
    } else if (watch->inputBacked && token->surface != nullptr) {
      if (View* source = viewForSurface(*this, token->surface); source != nullptr) {
        if (m_scratchpadManager != nullptr) {
          watch->launchScratchpad = m_scratchpadManager->nameFor(source);
        }
        launchWorkspace = source->workspace();
        if (source->pinned() || launchWorkspace == nullptr) {
          if (Output* output = source->currentOutput(); output != nullptr && output->workspaceGroup() != nullptr) {
            launchWorkspace = output->workspaceGroup()->active();
          }
        }
      } else if (
          LayerSurface* source = LayerSurface::fromSurface(token->surface);
          source != nullptr && source->output() != nullptr && source->output()->workspaceGroup() != nullptr
      ) {
        launchWorkspace = source->output()->workspaceGroup()->active();
        if (m_scratchpadManager != nullptr) {
          watch->launchScratchpad = m_scratchpadManager->activeOn(source->output());
        }
      }
    }
    if (launchWorkspace != nullptr && launchWorkspace->group() != nullptr) {
      watch->launchWorkspace = launchWorkspace->reserveForLaunch();
      watch->launchWorkspaceId = launchWorkspace->id();
      if (Output* output = launchWorkspace->group()->output(); output != nullptr && output->wlr()->name != nullptr) {
        watch->launchOutputName = output->wlr()->name;
      }
    }
    // Only regular input-backed roots may later mark this same token as an
    // Open. Store compositor facts at issuance, not when Player finishes loading.
    if (watch->inputBacked && !sessionLocked() && launchWorkspace != nullptr && launchWorkspace->active()
        && launchWorkspace->group() != nullptr && watch->launchScratchpad.empty() && token->surface != nullptr
        && token->activation != nullptr && token->activation->token_timeout_msec > 0) {
      if (View* source = viewForSurface(*this, token->surface);
          source != nullptr && source->toplevel() != nullptr && source->rootSurface() == token->surface
          && source->mapped() && !source->pinned() && !source->attached() && source->workspace() == launchWorkspace
          && source->currentOutput() == launchWorkspace->group()->output()) {
        watch->documentOrigin.emplace(ActivationTokenWatch::DocumentOrigin{
            .source = source,
            .workspace = launchWorkspace,
            .output = launchWorkspace->group()->output(),
            .workspaceActivation = launchWorkspace->activationTicket(),
            .sessionTicket = sessionActivityTicket(),
            .deadline = watch->createdAt + std::chrono::milliseconds(token->activation->token_timeout_msec),
        });
      }
    }
    // A launch shows the busy cursor: the shell's dock and launcher set the app id hint. Compositor spawns do not:
    // most spawn keybinds run commands without a window (volume, brightness).
    if (!watch->tokenName.empty()) {
      beginLaunchBusy(watch->tokenName, token->app_id != nullptr ? token->app_id : "");
      if (token->app_id != nullptr) {
        beginLaunchFeedback(watch->tokenName, token->app_id);
      }
    }
    watch->destroy.notify = onActivationTokenDestroy;
    wl_signal_add(&token->events.destroy, &watch->destroy);
    token->data = watch;
    if (watch->inputBacked) {
      const std::string_view target = token->app_id != nullptr ? token->app_id : "";
      const View* source = token->surface != nullptr ? viewForSurface(*this, token->surface) : nullptr;
      // Some toolkits put the requesting app's own id in the token: that names no target either.
      if (target.empty() || (source != nullptr && source->appId() != nullptr && source->appId() == target)) {
        watch->opensUnknown = true;
      } else {
        watch->openTarget = target;
      }
      if (m_qos != nullptr) {
        m_qos->schedule();
      }
    }
  }

  void Server::trustActivationToken(std::string_view tokenName) {
    if (m_xdgActivation == nullptr || tokenName.empty()) {
      return;
    }
    wlr_xdg_activation_token_v1* token;
    wl_list_for_each(token, &m_xdgActivation->tokens, link) {
      auto* watch = static_cast<ActivationTokenWatch*>(token->data);
      if (watch == nullptr || watch->tokenName != tokenName) {
        continue;
      }
      if (token->app_id == nullptr || *token->app_id == '\0') {
        kLog.debug("shell token '{}' names no app", tokenName);
        return;
      }
      watch->openTarget = token->app_id;
      if (m_qos != nullptr) {
        m_qos->schedule();
      }
      return;
    }
    kLog.debug("shell token '{}' is not live", tokenName);
  }

  bool Server::claimLaunchOrigin(View& view, wlr_xdg_activation_token_v1* token) {
    auto* watch = token != nullptr ? static_cast<ActivationTokenWatch*>(token->data) : nullptr;
    if (watch == nullptr || watch->launchClaimed || watch->launchWorkspace == nullptr) {
      return false;
    }
    watch->launchClaimed = true;
    std::shared_ptr<WorkspaceLaunchAnchor> launchWorkspace = watch->launchWorkspace;
    Workspace* workspace = launchWorkspace->workspace;
    WorkspaceGroup* sourceGroup = workspace != nullptr ? workspace->group() : nullptr;
    WorkspaceGroup* targetGroup = sourceGroup;
    std::string launchOutputName = watch->launchOutputName;
    std::string launchWorkspaceId = watch->launchWorkspaceId;
    bool pointerDrop = false;
    if (watch->launchScratchpad.empty()
        && watch->pointerBacked
        && sameWaylandClient(token->surface, view.rootSurface())) {
      Output* output = outputFromWlr(preferredOutput());
      Workspace* pointerWorkspace =
          output != nullptr && output->workspaceGroup() != nullptr ? output->workspaceGroup()->active() : nullptr;
      if (pointerWorkspace != nullptr
          && pointerWorkspace->group() != nullptr
          && pointerWorkspace->group() != sourceGroup) {
        launchWorkspace = pointerWorkspace->reserveForLaunch();
        workspace = pointerWorkspace;
        targetGroup = pointerWorkspace->group();
        launchWorkspaceId = pointerWorkspace->id();
        launchOutputName = output->wlr()->name != nullptr ? output->wlr()->name : "";
        pointerDrop = true;
      }
    }
    const char* tokenName = wlr_xdg_activation_token_v1_get_name(token);
    uint32_t timeoutMsec = 0;
    if (token->activation != nullptr && token->activation->token_timeout_msec > 0) {
      const auto age =
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - watch->createdAt)
              .count();
      const uint32_t configured = token->activation->token_timeout_msec;
      timeoutMsec = age >= 0 && static_cast<uint64_t>(age) < configured ? configured - static_cast<uint32_t>(age) : 1;
    }
    const bool assigned = workspace != nullptr
        && tokenName != nullptr
        && view.assignLaunchOrigin(tokenName, std::move(launchWorkspace), timeoutMsec, watch->launchScratchpad);
    watch->launchWorkspace.reset();
    if (sourceGroup != nullptr && !m_stopping) {
      sourceGroup->reconcileDynamic();
    }
    if (targetGroup != nullptr && targetGroup != sourceGroup && !m_stopping) {
      targetGroup->reconcileDynamic();
    }
    kLog.debug(
        "launch placement token='{}' output='{}' workspace='{}' scratchpad='{}' target_app_id='{}' pointer_drop={} "
        "assigned={}",
        tokenName != nullptr ? tokenName : "<unknown>", launchOutputName, launchWorkspaceId, watch->launchScratchpad,
        view.appId() != nullptr ? view.appId() : "", pointerDrop, assigned
    );
    return assigned;
  }

  std::vector<Ref<View>> Server::committedDocumentRoots(const View& receiver) const {
    std::vector<Ref<View>> roots;
    if (!receiver.mapped() || receiver.toplevel() == nullptr) return roots;
    const auto* root = receiver.rootSurface();
    for (const auto& view : m_registry.all()) {
      if (view->mapped() && sameWaylandClient(root, view->rootSurface())) roots.emplace_back(view.get());
    }
    return roots;
  }

  Server::DocumentOffer Server::markDocumentOpen(
      std::string_view tokenName, wl_client& issuer, View& source, std::string_view receiverRegistration
  ) {
    if (m_xdgActivation == nullptr || m_dskSurfaces == nullptr || tokenName.empty() || sessionLocked()) {
      return DocumentOffer::Rejected;
    }
    const std::string name(tokenName);
    auto* token = wlr_xdg_activation_v1_find_token(m_xdgActivation, name.c_str());
    auto* watch = token != nullptr ? static_cast<ActivationTokenWatch*>(token->data) : nullptr;
    const auto* root = source.rootSurface();
    if (watch == nullptr || watch->launchClaimed || watch->documentOpenMarked || !watch->documentOrigin
        || watch->documentOrigin->source != &source || root == nullptr || root != token->surface
        || root->resource == nullptr || wl_resource_get_client(root->resource) != &issuer
        || !documentOriginCurrent(*watch->documentOrigin, *this)) {
      return DocumentOffer::Rejected;
    }
    auto* receiver = viewForSurface(*this, m_dskSurfaces->registeredDocumentReceiver(receiverRegistration));
    if (receiver == nullptr || sameWaylandClient(root, receiver->rootSurface())
        || receiver->workspace() == nullptr || receiver->currentOutput() == nullptr) {
      return DocumentOffer::Rejected;
    }
    auto roots = committedDocumentRoots(*receiver);
    if (roots.empty()) return DocumentOffer::Rejected;
    watch->documentReceiver = receiver;
    watch->documentRoots = std::move(roots);
    watch->documentReceiverWorkspace = receiver->workspace();
    watch->documentReceiverOutput = receiver->currentOutput();
    watch->documentOpenMarked = true;
    return DocumentOffer::GuardedFresh;
  }

  bool Server::bindDocumentOpenPlacement(
      std::string_view tokenName, View& candidate,
      const std::shared_ptr<FirstMapPlacementReply>& reply
  ) {
    if (m_xdgActivation == nullptr || tokenName.empty() || sessionLocked()) {
      return false;
    }
    const std::string name(tokenName);
    auto* token = wlr_xdg_activation_v1_find_token(m_xdgActivation, name.c_str());
    auto* watch = token != nullptr ? static_cast<ActivationTokenWatch*>(token->data) : nullptr;
    // The receiver was resolved from its registration at mark time, never
    // from the candidate's app id or a client-supplied PID.
    if (watch == nullptr || watch->launchClaimed || !watch->documentOpenMarked || !watch->documentOrigin
        || watch->documentOpenBound || !documentOriginCurrent(*watch->documentOrigin, *this)
        || !watch->documentReceiver || committedDocumentRoots(*watch->documentReceiver) != watch->documentRoots
        || !watch->documentReceiverWorkspace || !watch->documentReceiverOutput
        || watch->documentReceiver->workspace() != watch->documentReceiverWorkspace.get()
        || watch->documentReceiver->currentOutput() != watch->documentReceiverOutput.get()
        || candidate.toplevel() == nullptr
        || watch->documentReceiver == &candidate || candidate.mapped() || candidate.m_hasEverMapped
        || !sameWaylandClient(watch->documentReceiver->rootSurface(), candidate.rootSurface())
        || !reply || !reply->arm()) {
      return false;
    }
    watch->documentOpenBound = true;
    watch->documentTarget = &candidate;
    candidate.m_guardedOpening = true;
    watch->documentReply = reply;
    return true;
  }

  bool Server::documentOpenTargetCurrent(
      const View* target, const wlr_surface* activationSurface, const wlr_xdg_activation_token_v1& token
  ) {
    const auto* watch = static_cast<const ActivationTokenWatch*>(token.data);
    return watch != nullptr
        && watch->documentOpenBound && !watch->documentReply.expired() && watch->documentOrigin && watch->server != nullptr
        && documentOriginCurrent(*watch->documentOrigin, *watch->server)
        && target != nullptr && watch->documentTarget == target && target->rootSurface() == activationSurface
        && watch->documentReceiver && watch->server->committedDocumentRoots(*watch->documentReceiver) == watch->documentRoots
        && watch->documentReceiverWorkspace && watch->documentReceiverOutput
        && watch->documentReceiver->workspace() == watch->documentReceiverWorkspace.get()
        && watch->documentReceiver->currentOutput() == watch->documentReceiverOutput.get()
        && sameWaylandClient(watch->documentReceiver->rootSurface(), activationSurface);
  }

  void Server::observeDocumentOpenPlacement(
      View& target, wlr_surface& activationSurface, wlr_xdg_activation_token_v1& token
  ) {
    if (!documentOpenTargetCurrent(&target, &activationSurface, token)) return;
    auto* watch = static_cast<ActivationTokenWatch*>(token.data);
    if (const auto reply = watch->documentReply.lock()) {
      if (target.watchVerifiedLaunchPlacement(*watch->documentOrigin, reply)) {
        watch->documentReply.reset(); // Ownership of the result transfers to the View, not the activation grant.
      }
    }
  }

  void Server::assignLaunchOriginFromEnvironment(View& view) {
    if (m_xdgActivation == nullptr || view.pid() <= 0) {
      return;
    }
    // Only a compositor-issued token is claimed, so with none outstanding the environment read is skipped.
    bool issued = false;
    wlr_xdg_activation_token_v1* pending = nullptr;
    wl_list_for_each(pending, &m_xdgActivation->tokens, link) {
      const auto* pendingWatch = static_cast<const ActivationTokenWatch*>(pending->data);
      issued = issued || (pendingWatch != nullptr && pendingWatch->compositorIssued);
    }
    if (!issued) {
      return;
    }
    const std::optional<std::string> tokenName = processEnvironmentValue(view.pid(), kLaunchTokenEnvironment);
    if (!tokenName || tokenName->empty()) {
      return;
    }
    wlr_xdg_activation_token_v1* token = wlr_xdg_activation_v1_find_token(m_xdgActivation, tokenName->c_str());
    const auto* watch = token != nullptr ? static_cast<ActivationTokenWatch*>(token->data) : nullptr;
    if (watch == nullptr || !watch->compositorIssued) {
      return;
    }
    const auto origin = watch->context;
    view.noteLaunchToken(*tokenName);
    claimLaunchOrigin(view, token);
    // Some startup clients honor placement from the environment without an
    // activate call. Don't fall back to normal startup focus for these old launches.
    if (!origin.current(activationContext())) {
      view.deferActivation(true, origin);
    }
  }

  void Server::completeIpcLaunch(std::string_view tokenName, pid_t pid) {
    if (m_xdgActivation == nullptr || tokenName.empty() || pid <= 0) {
      return;
    }
    const std::string name(tokenName);
    wlr_xdg_activation_token_v1* token = wlr_xdg_activation_v1_find_token(m_xdgActivation, name.c_str());
    const auto* watch = token != nullptr ? static_cast<ActivationTokenWatch*>(token->data) : nullptr;
    // A CLI helper inside a launch script must leave the script's application placement intact.
    if (watch != nullptr && watch->compositorIssued && !watch->launchClaimed && watch->launchPid == pid) {
      wlr_xdg_activation_token_v1_destroy(token);
    }
  }

  void Server::onActivationTokenDestroy(wl_listener* listener, void* /*data*/) {
    ActivationTokenWatch* watch;
    watch = wl_container_of(listener, watch, destroy);
    Workspace* workspace = watch->launchWorkspace != nullptr ? watch->launchWorkspace->workspace : nullptr;
    WorkspaceGroup* group = workspace != nullptr ? workspace->group() : nullptr;
    Server* server = watch->server;
    const std::string tokenName = watch->tokenName;
    const bool opened = watch->opensUnknown || !watch->openTarget.empty();
    if (const auto reply = watch->documentReply.lock(); reply && server != nullptr) {
      reply->publish(false, server->sessionActivityTicket());
    }
    watch->launchWorkspace.reset();
    wl_list_remove(&watch->destroy.link);
    delete watch;
    // wlroots unlinks the token after this signal; the evaluation runs once the dispatch ends.
    if (opened && server != nullptr && server->m_qos != nullptr && !server->m_stopping) {
      server->m_qos->schedule();
    }
    if (server != nullptr && !tokenName.empty()) {
      for (const auto& entry : server->m_registry.all()) {
        if (entry->cancelLaunchOrigin(tokenName)) {
          break;
        }
      }
    }
    if (group != nullptr && server != nullptr && !server->m_stopping) {
      group->reconcileDynamic();
    }
  }

  void Server::removeView(View* view) {
    if (view == nullptr) {
      return;
    }
    view->invalidateRefs();
    for (const auto& output : m_outputs) {
      output->onViewRemoved(view);
    }
    const bool hadKeyboardFocus = m_seat->wlr()->keyboard_state.focused_surface == view->rootSurface();
    if (m_scratchpadManager != nullptr) {
      m_scratchpadManager->remove(view);
    }
    View* replacement = nullptr;
    Output* output = nullptr;
    if (Workspace* workspace = view->workspace()) {
      if (workspace->group() != nullptr) {
        output = workspace->group()->output();
      }
      replacement = workspace->removeView(view);
      view->detachWorkspace();
    }
    const bool restoreAfterRemoval = view->displacedHome().has_value();
    m_registry.remove(view);
    if (restoreAfterRemoval) {
      scheduleDisplacedViewRestore();
    }
    if (hadKeyboardFocus) {
      notifyKeyboardClearFocus();
      if (replacement != nullptr) {
        focusView(replacement, FocusReason::Directional);
      } else {
        refocus(output);
      }
    }
  }

  void Server::onToplevelCaptureRequest(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_toplevelCaptureRequest);
    auto* request = static_cast<wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request*>(data);

    // An inert source: the client's capture session gets `stopped` at once.
    if (request->toplevel_handle == nullptr || request->toplevel_handle->data == nullptr || self->sessionLocked()) {
      wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, nullptr);
      return;
    }
    auto* view = static_cast<View*>(request->toplevel_handle->data);

    // Reuse a cached capture source when one already exists for this view.
    if (view->m_captureSource == nullptr) {
      wlr_scene_tree* captureTree = view->captureTree();
      if (captureTree == nullptr) {
        return;
      }
      view->m_captureSource = wlr_ext_image_capture_source_v1_create_with_scene_node(
          &captureTree->node, wl_display_get_event_loop(self->m_display), self->m_allocator, self->m_renderer
      );
      if (view->m_captureSource == nullptr) {
        return;
      }
      view->m_captureSourceDestroy.notify = View::onCaptureSourceDestroy;
      wl_signal_add(&view->m_captureSource->events.destroy, &view->m_captureSourceDestroy);
    }

    if (Output* output = view->currentOutput()) {
      andromedafx_scene_capture_source_set_scale(view->m_captureSource, output->wlr()->scale);
    }

    view->refreshCaptureHidden();
    wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, view->m_captureSource);
  }

} // namespace andromeda
