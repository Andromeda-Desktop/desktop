#include "config/keybind_parse.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/input_capture.h"
#include "input/keyboard.h"
#include "input/seat.h"
#include "input/text_input.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "output/output_configurator.h"
#include "overview/overview.h"
#include "overview/snap_assist.h"
#include "overview/snap_flyout.h"
#include "protocols/action_trail.h"
#include "scene/quit_confirm.h"
#include "server/actions.h"
#include "server/focus_grab.h"
#include "server/greeter_mode.h"
#include "server/global_shortcut_service.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <format>
#include <string>
#include <string_view>

namespace andromeda {
  namespace {
    constexpr Logger kLog("action");

    // "window-close (Super+Q)", as the log shows an action and what ran it. A command's arguments and the names the user
    // gave a workspace, a scratchpad or a mode stay out.
    struct Trail {
      std::string line;
      bool whole = true; // nothing was left out
    };

    Trail trailOf(const Keybind& bind, KeybindSource source) {
      std::string text;
      bool whole = false;
      Keybind bare = bind;
      if (const auto* arg = payloadIf<SpawnArg>(bind); arg != nullptr) {
        bare.payload = SpawnArg{};
        const std::string what =
            bind.action == KeybindAction::Shell ? trail::commandName(arg->command) : trail::programName(arg->command);
        text = std::format("{} {}", formatAction(bare), what);
        whole = what == arg->command;
      } else if (const auto* workspace = payloadIf<WorkspaceArg>(bind);
                 workspace != nullptr && std::holds_alternative<WorkspaceName>(workspace->reference)
                 && std::get<WorkspaceName>(workspace->reference).value.find_first_not_of("0123456789") != std::string::npos) {
        bare.payload = WorkspaceArg{.reference = WorkspaceName{"…"}, .output = workspace->output, .window = workspace->window};
        text = formatAction(bare);
      } else if (const auto* scratchpad = payloadIf<ScratchpadArg>(bind); scratchpad != nullptr && !scratchpad->name.empty()) {
        bare.payload = ScratchpadArg{"…"};
        text = formatAction(bare);
      } else if (payloadIf<SubmapArg>(bind) != nullptr) {
        bare.payload = SubmapArg{"…"};
        text = formatAction(bare);
      } else {
        text = formatAction(bind);
        whole = true;
      }
      if (source == KeybindSource::Program) {
        return {text + " (a program)", whole};
      }
      const std::string chord = formatChord(bind);
      return {std::format("{} ({})", text, chord.empty() ? "a gesture" : chord), whole};
    }

    uint32_t modifierMaskForKeysym(uint32_t keysym) {
      switch (keysym) {
      case XKB_KEY_Shift_L:
      case XKB_KEY_Shift_R:
        return WLR_MODIFIER_SHIFT;
      case XKB_KEY_Control_L:
      case XKB_KEY_Control_R:
        return WLR_MODIFIER_CTRL;
      case XKB_KEY_Alt_L:
      case XKB_KEY_Alt_R:
        return WLR_MODIFIER_ALT;
      case XKB_KEY_Super_L:
      case XKB_KEY_Super_R:
        return WLR_MODIFIER_LOGO;
      default:
        return 0;
      }
    }
  } // namespace

  unsigned Server::vtSwitchTarget(uint32_t keysym, uint32_t modifiers) {
    if (keysym >= XKB_KEY_XF86Switch_VT_1 && keysym <= XKB_KEY_XF86Switch_VT_12) {
      return 1 + (keysym - XKB_KEY_XF86Switch_VT_1);
    }
    if ((modifiers & (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT)) == (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT)
        && keysym >= XKB_KEY_F1
        && keysym <= XKB_KEY_F12) {
      return 1 + (keysym - XKB_KEY_F1);
    }
    return 0;
  }

  bool Server::handleVtSwitch(uint32_t keysym, uint32_t modifiers) {
    if (m_device.session() == nullptr) {
      return false;
    }

    const unsigned vt = vtSwitchTarget(keysym, modifiers);
    if (vt == 0) {
      return false;
    }

    if (m_inputCapture != nullptr) {
      m_inputCapture->suspend();
    }
    if (!wlr_session_change_vt(m_device.session(), vt)) {
      wlr_log(WLR_ERROR, "failed to switch to VT %u", vt);
    }
    return true;
  }

  bool Server::cooldownAllows(const Keybind& bind) {
    if (bind.cooldownMs <= 0) {
      return true;
    }
    using Clock = std::chrono::steady_clock;
    const Clock::time_point now = Clock::now();
    const auto it = std::ranges::find_if(m_bindCooldowns, [&bind](const BindCooldown& cooldown) {
      return cooldown.submap == bind.submap
          && cooldown.modifiers == bind.modifiers
          && cooldown.useMod == bind.useMod
          && cooldown.modifierOnly == bind.modifierOnly
          && cooldown.keysym == bind.keysym
          && cooldown.wheel == bind.wheel
          && cooldown.mouseButton == bind.mouseButton;
    });
    if (it != m_bindCooldowns.end()) {
      const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - it->lastTriggered).count();
      if (elapsed < bind.cooldownMs) {
        return false;
      }
      it->lastTriggered = now;
      return true;
    }
    m_bindCooldowns.push_back({
        .submap = bind.submap,
        .modifiers = bind.modifiers,
        .useMod = bind.useMod,
        .modifierOnly = bind.modifierOnly,
        .keysym = bind.keysym,
        .wheel = bind.wheel,
        .mouseButton = bind.mouseButton,
        .lastTriggered = now,
    });
    return true;
  }

  // An action's reply and the inspection after it see alone rules for its final layout, before the arrange that a
  // sleeping output may not run for a while. Running once per action keeps intermediate layouts out of the rules.
  void Server::refreshPendingAloneRules() {
    for (const auto& output : outputs()) {
      WorkspaceGroup* group = output->workspaceGroup();
      if (group == nullptr) {
        continue;
      }
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        if (Workspace* workspace = group->workspaceAt(index); workspace != nullptr && workspace->arrangePending()) {
          workspace->refreshAloneRuleStates();
        }
      }
    }
  }

  bool Server::executeKeybindAction(
      const Keybind& bind, KeybindSource source, std::string* error, bool* cooldownBlocked
  ) {
    struct SourceScope {
      KeybindSource& slot;
      KeybindSource outer;
      ~SourceScope() { slot = outer; }
    } const sourceScope{m_keybindSource, std::exchange(m_keybindSource, source)};
    if (error != nullptr) {
      error->clear();
    }
    if (cooldownBlocked != nullptr) {
      *cooldownBlocked = false;
    }
    if (bind.action == KeybindAction::None) {
      return !bind.releaseAction.empty();
    }
    if (bind.cooldownMs > 0 && !cooldownAllows(bind)) {
      if (cooldownBlocked != nullptr) {
        *cooldownBlocked = true;
      }
      return false;
    }
    const ActionHandlerFn handler = actionHandlerFor(bind.action);
    if (handler == nullptr) {
      if (error != nullptr) {
        *error = "action has no handler";
      }
      return false;
    }
    // Config reload may replace the keybind storage while its action runs, so
    // retain the transition before dispatching the primary action.
    const std::optional<SubmapArg> submapAfter = bind.submapAfter;
    // Before the action runs: a freeze or a crash in it then has its name as the last line.
    const Trail trail = trailOf(bind, source);
    const bool logged = m_actionRepeats.pass(trail.line, trail::kHeldKey);
    if (logged) {
      kLog.info("{}", trail.line);
    }
    Overview* overview = this->overview();
    bool handled = overview != nullptr && overview->handleKeybindAction(bind.action);
    if (!handled) {
      handled = handler(*this, bind, error);
    }
    if (!handled && logged) {
      // An error can repeat what the action was given.
      const bool shown = trail.whole && error != nullptr && !error->empty();
      kLog.info("{} did nothing: {}", trail.line, shown ? *error : "no reason given");
    }
    refreshPendingAloneRules();
    if (!submapAfter.has_value()) {
      return handled;
    }
    if (isSubmapReset(*submapAfter)) {
      if (inSubmap()) {
        popSubmap();
      }
    } else {
      pushSubmap(submapAfter->name);
    }
    return true;
  }

  const Keybind* Server::modifierTapBind(std::span<const uint32_t> keysyms, uint32_t modifiers) const {
    uint32_t pressedModifier = 0;
    for (const uint32_t keysym : keysyms) {
      pressedModifier |= modifierMaskForKeysym(keysym);
    }
    if (pressedModifier == 0) {
      return nullptr;
    }

    const std::string_view currentSubmap = m_activeSubmaps.empty() ? std::string_view{} : m_activeSubmaps.back();
    for (const Keybind& bind : keybindSettings()) {
      if (!bind.modifierOnly) {
        continue;
      }
      if (sessionLocked() && !bind.allowWhenLocked) {
        continue;
      }
      if (keyboardShortcutsInhibited() && !bind.allowWhenInhibited) {
        continue;
      }
      if (bind.submap != currentSubmap) {
        if (m_activeSubmaps.empty() || !bind.submap.empty() || !isSubmapResetBind(bind)) {
          continue;
        }
      }
      const uint32_t expected = bind.modifiers | (bind.useMod ? modKey() : 0);
      if (modifierTapPressMatches(modifiers, pressedModifier, expected)) {
        return &bind;
      }
    }
    return nullptr;
  }

  void
  Server::armModifierTap(const void* source, uint32_t keycode, std::span<const uint32_t> keysyms, uint32_t modifiers) {
    if (m_modifierTap.cancelForKeyPress()) {
      return;
    }
    if (const Keybind* bind = modifierTapBind(keysyms, modifiers); bind != nullptr) {
      m_modifierTap.arm(*bind, source, keycode);
    }
  }

  std::optional<Keybind> Server::releaseModifierTap(const void* source, uint32_t keycode) {
    std::optional<Keybind> bind = m_modifierTap.release(source, keycode);
    if (bind && sessionLocked() && !bind->allowWhenLocked) {
      return std::nullopt;
    }
    if (bind && keyboardShortcutsInhibited() && !bind->allowWhenInhibited) {
      return std::nullopt;
    }
    return bind;
  }

  bool Server::keyboardShortcutsInhibited() const {
    if (m_seat == nullptr) {
      return false;
    }
    wlr_seat* seat = m_seat->wlr();
    wlr_surface* focused = seat->keyboard_state.focused_surface;
    if (!sessionLocked() && m_manualShortcutsInhibit.enabled(focused)) {
      return true;
    }
    return focused != nullptr
        && clientShortcutsInhibitAllowed(focused)
        && std::ranges::any_of(m_shortcutsInhibitors, [seat, focused](const auto& watch) {
             const wlr_keyboard_shortcuts_inhibitor_v1* inhibitor = watch->inhibitor;
             return inhibitor->active && inhibitor->seat == seat && inhibitor->surface == focused;
           });
  }

  bool Server::clientShortcutsInhibitAllowed(wlr_surface* surface) const {
    View* view = surface != nullptr ? View::fromSurface(wlr_surface_get_root_surface(surface)) : nullptr;
    return view == nullptr || view->allowsShortcutsInhibit();
  }

  void Server::refreshKeyboardShortcutsInhibitors() {
    for (const auto& watch : m_shortcutsInhibitors) {
      wlr_keyboard_shortcuts_inhibitor_v1* inhibitor = watch->inhibitor;
      const bool active = watch->requestedActive && clientShortcutsInhibitAllowed(inhibitor->surface);
      if (active && !inhibitor->active) {
        wlr_keyboard_shortcuts_inhibitor_v1_activate(inhibitor);
      } else if (!active && inhibitor->active) {
        wlr_keyboard_shortcuts_inhibitor_v1_deactivate(inhibitor);
      }
    }
    if (m_globalShortcutService != nullptr && keyboardShortcutsInhibited()) {
      m_globalShortcutService->suspend();
    }
  }

  bool Server::toggleKeyboardShortcutsInhibit() {
    if (m_seat == nullptr || sessionLocked()) {
      return false;
    }
    wlr_seat* seat = m_seat->wlr();
    wlr_surface* focused = seat->keyboard_state.focused_surface;
    if (focused == nullptr) {
      return false;
    }

    const bool enable = !keyboardShortcutsInhibited();
    // A client may have created an inhibitor after manual passthrough began.
    // Disable both sources together so a single escape always restores binds.
    m_manualShortcutsInhibit.disable(focused);
    bool clientInhibitor = false;
    for (const auto& watch : m_shortcutsInhibitors) {
      wlr_keyboard_shortcuts_inhibitor_v1* inhibitor = watch->inhibitor;
      if (inhibitor->seat != seat || inhibitor->surface != focused) {
        continue;
      }
      watch->requestedActive = enable;
      clientInhibitor = clientShortcutsInhibitAllowed(focused);
    }
    refreshKeyboardShortcutsInhibitors();
    if (enable && !clientInhibitor) {
      m_manualShortcutsInhibit.enable(focused);
      if (m_globalShortcutService != nullptr) {
        m_globalShortcutService->suspend();
      }
    }
    return true;
  }

  const Keybind* Server::matchKeybind(uint32_t keysym, uint32_t rawKeysym, uint32_t modifiers) const {
    const uint32_t effective = modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
    const uint32_t lowered = xkb_keysym_to_lower(keysym);
    const std::string_view currentSubmap = m_activeSubmaps.empty() ? std::string_view{} : m_activeSubmaps.back();

    for (const Keybind& bind : keybindSettings()) {
      if (bind.submap != currentSubmap) {
        // Allow submap:reset from the default context to always match, so users
        // can define a global emergency exit.
        if (!m_activeSubmaps.empty() && bind.submap.empty() && isSubmapResetBind(bind)) {
          // Fall through to match below.
        } else {
          continue;
        }
      }
      if (sessionLocked() && !bind.allowWhenLocked) {
        continue;
      }
      if (keyboardShortcutsInhibited() && !bind.allowWhenInhibited) {
        continue;
      }
      if (bind.modifierOnly) {
        continue;
      }
      if (bind.wheel != WheelDirection::None || bind.mouseButton != 0) {
        continue;
      }
      const uint32_t expected = bind.modifiers | (bind.useMod ? modKey() : 0);
      if (effective != expected || (lowered != bind.keysym && rawKeysym != bind.keysym)) {
        continue;
      }
      return &bind;
    }

    return nullptr;
  }

  uint32_t Server::keyboardModifiers(bool includeCaptured) const {
    if (!includeCaptured && m_inputCapture != nullptr && (m_inputCapture->capabilities() & 1U) != 0) {
      return 0;
    }
    uint32_t modifiers = 0;
    for (const auto& keyboard : m_keyboards) {
      if (keyboard == nullptr
          || keyboard->wlr() == nullptr
          || (m_inputMethodRelay != nullptr && m_inputMethodRelay->ownsKeyboard(keyboard->wlr()))) {
        continue;
      }
      // Input-method-owned virtual keyboards mirror events that already ran
      // through shortcut matching. Their last mask can also outlive the grab,
      // so folding it back in can turn a later plain key into a stale chord.
      modifiers |= wlr_keyboard_get_modifiers(keyboard->wlr());
    }
    return modifiers;
  }

  std::optional<Keybind> Server::handleKeybind(
      uint32_t keysym, uint32_t rawKeysym, uint32_t modifiers, const Keyboard& keyboard
  ) {
    // The login screen runs no compositor actions; VT switching has its own path (handleVtSwitch).
    if (greeterMode()) {
      return std::nullopt;
    }
    const Keybind* bind = matchKeybind(keysym, rawKeysym, modifiers);
    if (bind == nullptr) {
      return std::nullopt;
    }
    m_cursor->flushMotion();
    const Keybind matched = *bind;
    bool cooldownBlocked = false;
    // Match using the normal seat-wide mask. Only a complete chord from this keyboard carries
    // placement intent; a modifier held on a virtual device must not upgrade a plain key.
    const uint32_t chord = modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
    const bool local = !keyboard.virtualDevice() && (wlr_keyboard_get_modifiers(keyboard.wlr()) & chord) == chord;
    const auto source = local ? KeybindSource::SeatPress : KeybindSource::Input;
    const bool handled = executeKeybindAction(matched, source, nullptr, &cooldownBlocked);
    return handled || cooldownBlocked ? std::optional<Keybind>{matched} : std::nullopt;
  }

  Workspace* Server::utilityShortcutTarget(View& view) const {
    // Re-run before commit: during a shell round trip we may lock, start a grab, move a window,
    // unplug an output or replace the bindings. Never activate an inactive workspace as a fallback.
    if (stopping() || m_sessionExit != SessionExit::Idle || activity() != SessionActivity::Active
        || !seat() || !cursor() || !cursor()->canCaptureInput() || exclusiveKeyboardLayer()
        || keyboardShortcutsInhibited() || m_outputConfigurator->applying()
        || (snapFlyout() && snapFlyout()->active()) || (snapAssist() && snapAssist()->active())
        || (focusGrabs() && focusGrabs()->active()) || (inputCapture() && inputCapture()->active())) {
      return nullptr;
    }
    wlr_seat* input = seat()->wlr();
    if (input->pointer_state.grab != input->pointer_state.default_grab
        || input->touch_state.grab != input->touch_state.default_grab) {
      return nullptr;
    }
    Output* output = input->keyboard_state.focused_surface ? focusedOutput()
        : outputAt(cursor()->wlr()->x, cursor()->wlr()->y);
    const auto usable = [](const Output* candidate) {
      return candidate && candidate->onDesktop() && !candidate->dpmsOff() && !candidate->mirrorSource();
    };
    Workspace* target = usable(output) && output->workspaceGroup()
        ? output->workspaceGroup()->active() : nullptr;
    Workspace* source = view.workspace();
    if (!source || !source->group() || !usable(source->group()->output())
        || !target || !target->active() || source->switchTransitionActive() || target->switchTransitionActive()
        || source->displacedWorkspace() || target->displacedWorkspace()) {
      return nullptr;
    }
    if (!view.mapped() || !view.toplevel() || view.placementRoot() != &view || view.inputDelegate() != &view
        || view.shellParent() || !view.acceptsKeyboardFocus() || view.pinned() || view.displacedHome()
        || view.minimized() || view.tabHidden() || view.tiledOpeningDeferred() || view.floatingMaximized()
        || view.maximizedToEdges() || view.snapSpot() || view.namedScrollingColumnName()
        || (scratchpadManager() && scratchpadManager()->contains(&view))) {
      return nullptr;
    }
    const auto& rule = view.resolvedRules();
    if (!rule.focusOnActivate.value_or(true) || !rule.defaultFocused.value_or(true) || rule.defaultOutput
        || rule.defaultWorkspace || rule.defaultScratchpad || rule.defaultScrollingColumn || rule.defaultPosition
        || rule.defaultPinned.value_or(false) || rule.defaultFullscreen.value_or(false)) {
      return nullptr;
    }
    for (const auto& candidate : views()) {
      if (!candidate->mapped()) {
        continue;
      }
      if (candidate->shellParent() == &view || ((candidate->workspace() == source || candidate->workspace() == target)
          && (candidate->scheduledFullscreen() || candidate->currentFullscreen() || candidate->layoutFullscreen()))) {
        return nullptr;
      }
    }
    if (source->active()) {
      return view.onActiveWorkspace() && view.shown() ? target : nullptr;
    }
    if (view.onActiveWorkspace() || view.shown()) {
      return nullptr;
    }
    // MovedView auto-floats tiles in a floating layout; addView can also retile a
    // layout-floated view. A shortcut must not silently change placement in either direction.
    if (source->layoutMode() != target->layoutMode()
        || (view.tiled() && target->layoutMode() == LayoutMode::Floating)
        || (view.layoutFloated() && target->layoutMode() != LayoutMode::Floating)) {
      return nullptr;
    }
    // A selected tab isn't itself hidden. Don't pull it out of a group either.
    const auto& columns = source->layout().columns();
    if (std::ranges::any_of(columns, [&view](const Column& column) { return tabGroupOf(column, &view) != nullptr; })) {
      return nullptr;
    }
    return target;
  }

  bool Server::handleWheelBind(WheelDirection direction, uint32_t modifiers) {
    if (greeterMode()) {
      return false;
    }
    const uint32_t effective = modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
    const std::string_view currentSubmap = m_activeSubmaps.empty() ? std::string_view{} : m_activeSubmaps.back();

    for (const Keybind& bind : keybindSettings()) {
      if (bind.submap != currentSubmap) {
        continue;
      }
      if (sessionLocked() && !bind.allowWhenLocked) {
        continue;
      }
      if (bind.wheel != direction) {
        continue;
      }
      const uint32_t expected = bind.modifiers | (bind.useMod ? modKey() : 0);
      if (effective != expected) {
        continue;
      }
      return executeKeybindAction(bind, KeybindSource::Input);
    }

    return false;
  }

  std::optional<Keybind> Server::releasePhase(const Keybind& press) const {
    if (press.releaseAction.empty()) {
      return std::nullopt;
    }
    Keybind release;
    release.allowWhenLocked = press.allowWhenLocked;
    release.allowWhenInhibited = press.allowWhenInhibited;
    if (!parseAction(press.releaseAction, release)) {
      return std::nullopt;
    }
    return release;
  }

  void Server::runReleasePhase(const Keybind& release) {
    // Only a press confirms the visible dialog; a release that would confirm it does nothing.
    if (confirmsVisibleDialog(release.action)) {
      return;
    }
    executeKeybindAction(release, KeybindSource::Input);
  }

  bool Server::confirmsVisibleDialog(KeybindAction action) const {
    const QuitConfirm* confirm = quitConfirm();
    if (confirm == nullptr || !confirm->visible()) {
      return false;
    }
    if (confirm->kind() == QuitConfirm::Kind::SessionQuit) {
      return action == KeybindAction::SessionQuit;
    }
    return confirm->kind() == QuitConfirm::Kind::ScreenCastDynamic
        && (action == KeybindAction::ScreenCastSetOutput
            || action == KeybindAction::ScreenCastSetWindow
            || action == KeybindAction::ScreenCastFollowWindow
            || action == KeybindAction::ScreenCastFollowOutput);
  }

  std::optional<Keybind> Server::handleMouseBind(uint32_t button, uint32_t modifiers, bool* actionExecuted) {
    if (actionExecuted != nullptr) {
      *actionExecuted = false;
    }
    const uint32_t effective = modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
    const std::string_view currentSubmap = m_activeSubmaps.empty() ? std::string_view{} : m_activeSubmaps.back();

    for (const Keybind& bind : keybindSettings()) {
      if (bind.submap != currentSubmap) {
        continue;
      }
      if (sessionLocked() && !bind.allowWhenLocked) {
        continue;
      }
      // Key and wheel binds carry 0 here, and a virtual pointer can send button 0.
      if (bind.mouseButton == 0 || bind.mouseButton != canonicalMouseButton(button)) {
        continue;
      }
      const uint32_t expected = bind.modifiers | (bind.useMod ? modKey() : 0);
      if (effective != expected) {
        continue;
      }
      bool cooldownBlocked = false;
      const bool handled = executeKeybindAction(bind, KeybindSource::Input, nullptr, &cooldownBlocked);
      if (!handled && !cooldownBlocked) {
        return std::nullopt;
      }
      if (actionExecuted != nullptr) {
        *actionExecuted = handled;
      }
      return bind;
    }

    return std::nullopt;
  }

  void Server::pushSubmap(const std::string& name) {
    cancelModifierTap();
    m_activeSubmaps.push_back(name);
    notifySubmapChanged();
  }

  void Server::popSubmap() {
    cancelModifierTap();
    if (!m_activeSubmaps.empty()) {
      m_activeSubmaps.pop_back();
      notifySubmapChanged();
    }
  }

} // namespace andromeda
