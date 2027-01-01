#pragma once

#include "model/model_context.h"
#include "policy/part_ref.h"

#include <memory>

namespace andromeda {

  namespace qos {
    class Controller;
  }

  class AgentFocus;
  class AgentPart;
  class AssistKeyboard;
  class ColorManager;
  class Cursor;
  class CursorPart;
  class DesktopSettingsManager;
  class DesktopShell;
  class DesktopShellPart;
  class EisInput;
  class EisPart;
  class FocusGrabManager;
  class FocusManager;
  class Gestures;
  class GesturesPart;
  class GlobalShortcutService;
  class GlobalShortcutsPart;
  class HoverClicker;
  class InputCapture;
  class InputCapturePart;
  class InputMethodRelay;
  class KeyEntry;
  class Keybinds;
  class KeyboardLift;
  class Keyboards;
  class LargeTextPart;
  class LargeTextReader;
  class Magnifier;
  class Overview;
  class OverviewPart;
  class QuitConfirm;
  class ScreenReader;
  class Seat;
  class SeatPart;
  class ServerRequests;
  class SessionLock;
  class ShellNotice;
  class SnapAssist;
  class SnapFlyout;
  class StillCapture;
  class TextInputPart;
  class Xwayland;
  class XwaylandPart;

  // Each refers to the pointer Server owns: null before the part exists and after teardown dropped it. For the parts
  // below the one that asks; a part above it is in PolicyAbove.
  struct PolicyParts {
    const std::unique_ptr<AgentFocus>& agentFocus;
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

  // The parts that lower ones call too, each seen through the few functions they need. Null as in PolicyParts.
  struct PolicyAbove {
    PartRef<AgentPart> agentFocus;
    PartRef<CursorPart> cursor;
    PartRef<DesktopShellPart> desktopShell;
    PartRef<EisPart> eisInput;
    PartRef<GesturesPart> gestures;
    PartRef<GlobalShortcutsPart> globalShortcuts;
    PartRef<InputCapturePart> inputCapture;
    PartRef<TextInputPart> inputMethodRelay;
    PartRef<LargeTextPart> largeText;
    PartRef<OverviewPart> overview;
    PartRef<SeatPart> seat;
    PartRef<XwaylandPart> xwayland;
  };

  // What the parts above the model stand on. It holds no state and no function, and outlives every part.
  struct PolicyContext {
    const ModelContext& model;
    ModelPorts& ports; // for a part that puts itself in and takes itself out
    PolicyParts parts;
    PolicyAbove above;
    FocusManager& focus;
    Keybinds& keybinds;
    Keyboards& keyboards;
    ServerRequests& requests;
    KeyEntry& keys;
  };

} // namespace andromeda
