#include "config/keybind_parse.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/input_capture.h"
#include "input/keybinds.h"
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
#include "server/global_shortcut_service.h"
#include "server/greeter_mode.h"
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

  Workspace* Server::utilityShortcutTarget(View& view) const {
    // Re-run before commit: during a shell round trip we may lock, start a grab, move a window,
    // unplug an output or replace the bindings. Never activate an inactive workspace as a fallback.
    if (stopping()
        || m_sessionExit != SessionExit::Idle
        || activity() != SessionActivity::Active
        || !seat()
        || !cursor()
        || !cursor()->canCaptureInput()
        || exclusiveKeyboardLayer()
        || m_keybinds->keyboardShortcutsInhibited()
        || m_outputConfigurator->applying()
        || (snapFlyout() && snapFlyout()->active())
        || (snapAssist() && snapAssist()->active())
        || (focusGrabs() && focusGrabs()->active())
        || (inputCapture() && inputCapture()->active())) {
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

  void Server::refreshKeyboardShortcutsInhibitors() { m_keybinds->refreshKeyboardShortcutsInhibitors(); }

} // namespace andromeda
