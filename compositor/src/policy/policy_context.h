#pragma once

#include "model/model_context.h"

#include <memory>

namespace andromeda {

  namespace qos {
    class Controller;
  }

  class AssistKeyboard;
  class ColorManager;
  class Cursor;
  class DesktopSettingsManager;
  class DesktopShell;
  class EisInput;
  class FocusGrabManager;
  class FocusManager;
  class Gestures;
  class GlobalShortcutService;
  class HoverClicker;
  class InputCapture;
  class InputMethodRelay;
  class Keybinds;
  class KeyboardLift;
  class Keyboards;
  class LargeTextReader;
  class Magnifier;
  class Overview;
  class QuitConfirm;
  class ScreenReader;
  class Seat;
  class ServerRequests;
  class SessionLock;
  class ShellNotice;
  class SnapAssist;
  class SnapFlyout;
  class StillCapture;
  class Xwayland;

  // The parts that input, overview, lock and Xwayland reach each other through. Each refers to the pointer Server owns,
  // so it is null before the part exists and once teardown dropped it. Ask here for every call.
  struct PolicyParts {
    const std::unique_ptr<AssistKeyboard>& assistKeyboard;
    const std::unique_ptr<ColorManager>& colors;
    const std::unique_ptr<Cursor>& cursor;
    const std::unique_ptr<DesktopSettingsManager>& desktopSettings;
    const std::unique_ptr<DesktopShell>& desktopShell;
    const std::unique_ptr<EisInput>& eisInput;
    const std::unique_ptr<FocusGrabManager>& focusGrabs;
    const std::unique_ptr<Gestures>& gestures;
    const std::unique_ptr<GlobalShortcutService>& globalShortcuts;
    const std::unique_ptr<HoverClicker>& hoverClicker;
    const std::unique_ptr<InputCapture>& inputCapture;
    const std::unique_ptr<InputMethodRelay>& inputMethodRelay;
    const std::unique_ptr<KeyboardLift>& keyboardLift;
    const std::unique_ptr<LargeTextReader>& largeText;
    const std::unique_ptr<Magnifier>& magnifier;
    const std::unique_ptr<Overview>& overview;
    const std::unique_ptr<qos::Controller>& qos;
    const std::unique_ptr<QuitConfirm>& quitConfirm;
    const std::unique_ptr<ScreenReader>& screenReader;
    const std::unique_ptr<Seat>& seat;
    const std::unique_ptr<SessionLock>& sessionLock;
    const std::unique_ptr<ShellNotice>& shellNotice;
    const std::unique_ptr<SnapAssist>& snapAssist;
    const std::unique_ptr<SnapFlyout>& snapFlyout;
    const std::unique_ptr<StillCapture>& stillCapture;
    const std::unique_ptr<Xwayland>& xwayland;
  };

  // What input, overview, lock and Xwayland stand on: the model, the other parts and the owners above the model. It
  // holds no state and has no function, so nothing can be decided here. It outlives every part.
  struct PolicyContext {
    const ModelContext& model;
    ModelPorts& ports; // for a part that puts itself in and takes itself out
    PolicyParts parts;
    FocusManager& focus;
    Keybinds& keybinds;
    Keyboards& keyboards;
    ServerRequests& requests;
  };

} // namespace andromeda
