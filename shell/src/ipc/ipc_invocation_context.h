#pragma once

#include <cstdint>
#include <string>

struct wl_output;

// Origin of an IPC command that was invoked in-process rather than over the socket. Handlers that
// need to know where a command came from, such as opening the settings window at the invoking
// widget, read it through IpcService::invocationContext(), which is only populated for the
// duration of an IpcService::InvocationScope.
//
// Producers: bar widget gesture actions (the widget fields) and compositor actions the user's own
// input ran (actionGrant only). Panel actions do not travel this way: they re-enter through the
// bar's panel callback so they anchor at the widget.
struct IpcInvocationContext {
  std::string widgetName; // [widget.<name>] instance id
  std::string widgetType;
  std::string barName;
  wl_output* output = nullptr;
  // dsk_shell_v1 user_action grant: an activation token the command makes may wake its app.
  std::uint32_t actionGrant = 0;
  // The user's own click or key press in a shell surface ran the command: an app window it opens that already exists
  // may come forward. Never set for a socket command or one a script or plugin ran.
  bool userInput = false;
  // The xdg-activation token a socket caller was started with, such as a keybind spawn: an app window the command
  // opens that already exists comes forward with it. The compositor refuses a stale or forged one.
  std::string activationToken;
};
