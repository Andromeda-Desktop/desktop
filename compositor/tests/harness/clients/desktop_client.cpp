// Drives dsk_output_manager_v1 for harness checks:
//   desktop-client state                     print "TARGET SOURCE" per output (SOURCE "-" when not mirroring)
//   desktop-client mirror TARGET SOURCE      exit 1 and print the reason if the compositor rejects it
//   desktop-client clear TARGET
//   desktop-client properties-state          print "TARGET KEY=VALUE" per output and display property
//   desktop-client properties-watch          print as properties-state, then every later property event, until killed
//   desktop-client property-set TARGET KEY VALUE  exit 1 and print the reason if the compositor rejects it
//   desktop-client settings-state            print "KEY=VALUE" per managed setting, with " customized" when the
//                                            settings file holds it
//   desktop-client settings-set KEY VALUE    exit 1 and print the reason if the compositor rejects it
//   desktop-client settings-devices          print "KIND:NAME" per input device
//   desktop-client settings-watch            print every "KEY=VALUE" event, as settings-state does, and "done" after
//                                            each batch, until killed
//   desktop-client settings-commit GEN REQ.. bind version 3 and send each REQ ("KEY=VALUE" sets, "LAYER/KEY=VALUE"
//                                            sets in a layer), print "pending", then after a stdin line commit GEN and
//                                            print "applied GEN"; hold the connection until stdin closes
//   desktop-client layer-hold LAYER KEY VALUE  set KEY in LAYER, print "ready", then hold the connection until killed
//                                            (DESKTOP_CLIENT_SETTINGS_VERSION=1 binds the v1 protocol;
//                                            DESKTOP_CLIENT_LAYER_REPEAT=1 sends the request again after a stdin line
//                                            and prints "repeated")
//   desktop-client keybinds-state            print "CHORD=ACTION" per effective keybind, " customized" as above
//   desktop-client keybind-set CHORD ACTION  exit 1 and print the reason if the compositor rejects it
//   desktop-client shell-events              bind dsk_shell_v1 as the shell does and print "ready", then
//                                            "action COMMAND","bell APP_ID", "text-input-state enabled=E purpose=P
//                                            hint=H rect=X,Y,W,H", "relock", "recovered" and "restarted" per event
//                                            until killed. Stdin lines send requests: "insert TEXT" (a backslash and n
//                                            sends a newline), "key KEYSYM STATE" (decimal), "activity PID FLAGS", and
//                                            "mark LABEL" prints "mark LABEL" after the compositor handled every
//                                            earlier request. DESKTOP_CLIENT_SHELL_VERSION=2 binds version 2. With
//                                            version 7: "freeze SERIAL" (prints "frozen SERIAL"), "thaw SERIAL". With
//                                            version 13: "peek WINDOW_ID" and "end-peek". Version 14
//                                            prints "text-input-tapped" and takes "follow-text-input 0|1". Version 16
//                                            prints "accessibility features=F latched=L locked=K",
//                                            "accessibility-toggled feature=F enabled=E" and "hover-click enabled=E
//                                            action=A sticky=S paused=P" and "zoom-follow sources=S". Version 17:
//                                            "dictation-state S", "large-text serial=N title=T at=X,Y output=O at=X,Y"
//                                            and "large-text-end". "dictate-start", "dictate-preedit TEXT",
//                                            "dictate-commit TEXT", "dictate-end" and "large-text-answer SERIAL SHOWN"
//                                            send those requests, as does "text-input-taps KINDS". Version 19:
//                                            "scroller X Y" (on the first output), "scroll NOTCHES" and
//                                            "scroller-destroy" drive an area scroller, which prints "scroller-gone".
//                                            "keyboard-open HEIGHT [X WIDTH] [early]"
//                                            maps an overlay that high at the bottom edge, reserves it and names it as
//                                            the on-screen keyboard, with X and WIDTH as its case (else all of it),
//                                            before its first commit with "early" and after it without (prints
//                                            "keyboard-open"); "keyboard-close" destroys it. With version 21
//                                            "keyboard-room 0|1" asks for room around it, "keyboard-float X Y WIDTH
//                                            HEIGHT" maps one that reserves nothing at a point of the screen,
//                                            "keyboard-move X Y" moves it there and "keyboard-rest" names it again.
//                                            "hover-pick CHOICE" picks on the panel; "hover-panel" maps a
//                                            40x200 overlay at the middle of the right edge as that panel (prints
//                                            "hover-panel"), "hover-panel-close" destroys it. With version 6:
//                                            "sleep-ready". With version 5: "shortcuts-open APP", "shortcut-add ID
//                                            DESCRIPTION TRIGGER"
//                                            ("-" for no trigger), "shortcuts-bind" and "shortcuts-close" drive one
//                                            global shortcuts session, which prints "shortcut ID TRIGGER CONFLICT",
//                                            "shortcuts-done", "shortcuts-cancelled", "shortcuts-revoked", "activated
//                                            ID" and "deactivated ID".
#include "desktop-unstable-v1-client-protocol.h"

#define namespace namespace_
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

#include <array>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>
#include <poll.h>
#include <print>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>
#include <wayland-client.h>

namespace {

  struct State {
    dsk_output_manager_v1* manager = nullptr;
    dsk_settings_manager_v1* input = nullptr;
    dsk_shell_v1* shell = nullptr;
    wl_compositor* compositor = nullptr;
    wl_shm* shm = nullptr;
    zwlr_layer_shell_v1* layerShell = nullptr;
    wl_seat* seat = nullptr;
    wl_output* output = nullptr; // the first one advertised
    bool inputDone = false;
    bool printDone = false;
    std::optional<uint32_t> applied;
    bool printInput = false;
    bool printKeybinds = false;
    bool printDevices = false;
    bool done = false;
    std::string failure;
    bool print = false;
    bool printProperties = false;
  };

  void onMirror(void* data, dsk_output_manager_v1*, const char* target, const char* source) {
    if (static_cast<State*>(data)->print) {
      std::println("{} {}", target, source[0] != '\0' ? source : "-");
    }
  }
  void onDone(void* data, dsk_output_manager_v1*) { static_cast<State*>(data)->done = true; }
  void onFailed(void* data, dsk_output_manager_v1*, const char*, const char* reason) {
    static_cast<State*>(data)->failure = reason;
  }
  void onProperty(void* data, dsk_output_manager_v1*, const char* target, const char* key, const char* value) {
    if (static_cast<State*>(data)->printProperties) {
      std::println("{} {}={}", target, key, value);
      std::fflush(stdout);
    }
  }
  const dsk_output_manager_v1_listener kManager = {
      .property = onProperty,
      .mirror = onMirror,
      .done = onDone,
      .failed = onFailed,
  };

  void onDeviceAdded(void* data, dsk_settings_manager_v1*, const char* name, uint32_t kind) {
    if (static_cast<State*>(data)->printDevices) {
      constexpr std::array<std::string_view, 6> kKinds{"unknown", "keyboard", "mouse", "touchpad", "touch", "tablet"};
      std::println("{}:{}", kKinds.at(kind), name);
    }
  }
  void onDeviceRemoved(void*, dsk_settings_manager_v1*, const char*) {}
  void onSetting(void* data, dsk_settings_manager_v1*, const char* key, const char* value, uint32_t customized) {
    if (static_cast<State*>(data)->printInput) {
      std::println("{}={}{}", key, value, customized != 0 ? " customized" : "");
      std::fflush(stdout);
    }
  }
  void onKeybind(void* data, dsk_settings_manager_v1*, const char* chord, const char* action, uint32_t customized) {
    if (static_cast<State*>(data)->printKeybinds) {
      std::println("{}={}{}", chord, action, customized != 0 ? " customized" : "");
    }
  }
  void onActionSpec(void*, dsk_settings_manager_v1*, const char*, const char*, const char*) {}
  void onChordCaptured(void*, dsk_settings_manager_v1*, const char* chord) {
    std::println("chord {}", chord[0] != '\0' ? chord : "-");
    std::fflush(stdout);
  }
  void onInputDone(void* data, dsk_settings_manager_v1*) {
    auto* state = static_cast<State*>(data);
    state->inputDone = true;
    if (state->printDone) {
      std::println("done");
      std::fflush(stdout);
    }
  }
  void onApplied(void* data, dsk_settings_manager_v1*, uint32_t generation) {
    static_cast<State*>(data)->applied = generation;
  }
  void onInputFailed(void* data, dsk_settings_manager_v1*, const char*, const char* reason) {
    static_cast<State*>(data)->failure = reason;
  }
  const dsk_settings_manager_v1_listener kInput = {
      .device_added = onDeviceAdded,
      .device_removed = onDeviceRemoved,
      .setting = onSetting,
      .keybind = onKeybind,
      .action_spec = onActionSpec,
      .chord_captured = onChordCaptured,
      .done = onInputDone,
      .failed = onInputFailed,
      .applied = onApplied,
  };

  void onShellAction(void*, dsk_shell_v1*, const char* command) {
    std::println("action {}", command);
    std::fflush(stdout);
  }
  void onShellLockKeys(void*, dsk_shell_v1*, uint32_t, uint32_t, uint32_t) {}
  void onShellBell(void*, dsk_shell_v1*, const char* appId) {
    std::println("bell {}", appId);
    std::fflush(stdout);
  }
  void onShellTextInputState(
      void*, dsk_shell_v1*, uint32_t enabled, uint32_t purpose, uint32_t hint, int32_t x, int32_t y, int32_t w, int32_t h
  ) {
    std::println("text-input-state enabled={} purpose={} hint={} rect={},{},{},{}", enabled, purpose, hint, x, y, w, h);
    std::fflush(stdout);
  }
  void onShellRelock(void*, dsk_shell_v1*) {
    std::println("relock");
    std::fflush(stdout);
  }
  void onShellRecovered(void*, dsk_shell_v1*) {
    std::println("recovered");
    std::fflush(stdout);
  }
  void onShellRestarted(void*, dsk_shell_v1*) {
    std::println("restarted");
    std::fflush(stdout);
  }
  void onShortcut(void*, dsk_global_shortcuts_session_v1*, const char* id, const char*, const char* trigger, uint32_t conflict) {
    std::println("shortcut {} {} {}", id, *trigger != '\0' ? trigger : "-", conflict);
    std::fflush(stdout);
  }
  void printLine(const char* text) {
    std::println("{}", text);
    std::fflush(stdout);
  }
  void onShortcutsDone(void*, dsk_global_shortcuts_session_v1*) { printLine("shortcuts-done"); }
  void onShortcutsCancelled(void*, dsk_global_shortcuts_session_v1*) { printLine("shortcuts-cancelled"); }
  void onShortcutsRevoked(void*, dsk_global_shortcuts_session_v1*) { printLine("shortcuts-revoked"); }
  void onShortcutActivated(void*, dsk_global_shortcuts_session_v1*, const char* id, uint32_t) {
    std::println("activated {}", id);
    std::fflush(stdout);
  }
  void onShortcutDeactivated(void*, dsk_global_shortcuts_session_v1*, const char* id, uint32_t) {
    std::println("deactivated {}", id);
    std::fflush(stdout);
  }
  const dsk_global_shortcuts_session_v1_listener kShortcuts = {
      .shortcut = onShortcut,
      .done = onShortcutsDone,
      .cancelled = onShortcutsCancelled,
      .revoked = onShortcutsRevoked,
      .activated = onShortcutActivated,
      .deactivated = onShortcutDeactivated,
  };

  void onShellFrameFrozen(void*, dsk_shell_v1*, uint32_t serial) {
    std::println("frozen {}", serial);
    std::fflush(stdout);
  }
  void onShellAccessibilityState(void*, dsk_shell_v1*, uint32_t features, uint32_t latched, uint32_t locked) {
    std::println("accessibility features={} latched={} locked={}", features, latched, locked);
    std::fflush(stdout);
  }
  void onShellAccessibilityToggled(void*, dsk_shell_v1*, uint32_t feature, uint32_t enabled) {
    std::println("accessibility-toggled feature={} enabled={}", feature, enabled);
    std::fflush(stdout);
  }

  void
  onShellHoverClickState(void*, dsk_shell_v1*, uint32_t enabled, uint32_t action, uint32_t sticky, uint32_t paused) {
    std::println("hover-click enabled={} action={} sticky={} paused={}", enabled, action, sticky, paused);
    std::fflush(stdout);
  }

  void onShellZoomFollow(void*, dsk_shell_v1*, uint32_t sources) {
    std::println("zoom-follow sources={}", sources);
    std::fflush(stdout);
  }

  void onShellDictationState(void*, dsk_shell_v1*, uint32_t state) {
    std::println("dictation-state {}", state);
    std::fflush(stdout);
  }

  void onShellLargeText(
      void*, dsk_shell_v1*, uint32_t serial, uint32_t, const char* title, int32_t x, int32_t y, const char* output,
      int32_t outputX, int32_t outputY
  ) {
    std::println("large-text serial={} title={} at={},{} output={} at={},{}", serial, title, x, y, output, outputX, outputY);
    std::fflush(stdout);
  }

  void onShellLargeTextEnd(void*, dsk_shell_v1*) {
    std::println("large-text-end");
    std::fflush(stdout);
  }

  constexpr int kPanelWidth = 40;
  constexpr int kPanelHeight = 200;

  struct HoverPanel {
    wl_surface* surface = nullptr;
    zwlr_layer_surface_v1* layer = nullptr;
    wl_buffer* buffer = nullptr;
  };

  void onPanelConfigure(void* data, zwlr_layer_surface_v1* layer, uint32_t serial, uint32_t, uint32_t) {
    auto* panel = static_cast<HoverPanel*>(data);
    zwlr_layer_surface_v1_ack_configure(layer, serial);
    wl_surface_attach(panel->surface, panel->buffer, 0, 0);
    wl_surface_commit(panel->surface);
  }
  void onPanelClosed(void*, zwlr_layer_surface_v1*) {}
  const zwlr_layer_surface_v1_listener kPanelListener = {.configure = onPanelConfigure, .closed = onPanelClosed};

  void onPanelEnter(void*, wl_pointer*, uint32_t, wl_surface*, wl_fixed_t, wl_fixed_t) {}
  void onPanelLeave(void*, wl_pointer*, uint32_t, wl_surface*) {}
  void onPanelMotion(void*, wl_pointer*, uint32_t, wl_fixed_t, wl_fixed_t) {}
  void onPanelButton(void*, wl_pointer*, uint32_t, uint32_t, uint32_t button, uint32_t state) {
    std::println("panel-button code={} state={}", button, state);
    std::fflush(stdout);
  }
  void onPanelAxis(void*, wl_pointer*, uint32_t, uint32_t, wl_fixed_t) {}
  // Bound at seat version 1, which sends none of the later events.
  constexpr wl_pointer_listener kPanelPointer = {
      .enter = onPanelEnter,
      .leave = onPanelLeave,
      .motion = onPanelMotion,
      .button = onPanelButton,
      .axis = onPanelAxis,
      .frame = nullptr,
      .axis_source = nullptr,
      .axis_stop = nullptr,
      .axis_discrete = nullptr,
      .axis_value120 = nullptr,
      .axis_relative_direction = nullptr,
#ifdef WL_POINTER_WARP_SINCE_VERSION
      .warp = nullptr,
#endif
  };

  bool openPanel(wl_display* display, const State& state, HoverPanel& panel) {
    if (state.compositor == nullptr || state.shm == nullptr || state.layerShell == nullptr || state.seat == nullptr) {
      return false;
    }
    constexpr int size = kPanelWidth * 4 * kPanelHeight;
    const int fd = memfd_create("hover-panel", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, size) != 0) {
      return false;
    }
    wl_shm_pool* pool = wl_shm_create_pool(state.shm, fd, size);
    panel.buffer =
        wl_shm_pool_create_buffer(pool, 0, kPanelWidth, kPanelHeight, kPanelWidth * 4, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_pointer_add_listener(wl_seat_get_pointer(state.seat), &kPanelPointer, nullptr);
    panel.surface = wl_compositor_create_surface(state.compositor);
    panel.layer = zwlr_layer_shell_v1_get_layer_surface(
        state.layerShell, panel.surface, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "hover-panel"
    );
    zwlr_layer_surface_v1_add_listener(panel.layer, &kPanelListener, &panel);
    zwlr_layer_surface_v1_set_size(panel.layer, kPanelWidth, kPanelHeight);
    zwlr_layer_surface_v1_set_anchor(panel.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(panel.layer, -1);
    wl_surface_commit(panel.surface);
    wl_display_roundtrip(display);
    dsk_shell_v1_set_hover_click_panel(state.shell, panel.surface);
    wl_display_roundtrip(display);
    return true;
  }

  void closePanel(wl_display* display, HoverPanel& panel) {
    zwlr_layer_surface_v1_destroy(panel.layer);
    wl_surface_destroy(panel.surface);
    wl_buffer_destroy(panel.buffer);
    panel = {};
    wl_display_roundtrip(display);
  }

  struct KeyboardSurface {
    wl_shm* shm = nullptr;
    wl_surface* surface = nullptr;
    zwlr_layer_surface_v1* layer = nullptr;
    wl_buffer* buffer = nullptr;
    int width = 0;
    int height = 0;
    bool failed = false;
  };

  void onKeyboardConfigure(
      void* data, zwlr_layer_surface_v1* layer, uint32_t serial, uint32_t width, uint32_t height
  ) {
    auto* keyboard = static_cast<KeyboardSurface*>(data);
    zwlr_layer_surface_v1_ack_configure(layer, serial);
    const int wide = static_cast<int>(width);
    const int high = static_cast<int>(height);
    if (keyboard->buffer == nullptr || wide != keyboard->width || high != keyboard->height) {
      const int size = wide * 4 * high;
      const int fd = memfd_create("keyboard", MFD_CLOEXEC);
      if (fd < 0 || ftruncate(fd, size) != 0) {
        keyboard->failed = true;
        return;
      }
      wl_shm_pool* pool = wl_shm_create_pool(keyboard->shm, fd, size);
      if (keyboard->buffer != nullptr) {
        wl_buffer_destroy(keyboard->buffer);
      }
      keyboard->buffer = wl_shm_pool_create_buffer(pool, 0, wide, high, wide * 4, WL_SHM_FORMAT_ARGB8888);
      wl_shm_pool_destroy(pool);
      close(fd);
      keyboard->width = wide;
      keyboard->height = high;
    }
    wl_surface_attach(keyboard->surface, keyboard->buffer, 0, 0);
    wl_surface_commit(keyboard->surface);
  }
  const zwlr_layer_surface_v1_listener kKeyboardListener = {.configure = onKeyboardConfigure, .closed = onPanelClosed};

  // `arguments` as keyboard-open takes them.
  bool openKeyboard(wl_display* display, const State& state, KeyboardSurface& keyboard, const char* arguments) {
    if (state.compositor == nullptr || state.shm == nullptr || state.layerShell == nullptr) {
      return false;
    }
    int height = 0;
    int caseX = 0;
    int caseWidth = 0;
    const int numbers = std::sscanf(arguments, "%d %d %d", &height, &caseX, &caseWidth);
    const bool early = std::string_view(arguments).ends_with("early");
    if (numbers != 1 && numbers != 3) {
      return false;
    }
    keyboard.shm = state.shm;
    keyboard.surface = wl_compositor_create_surface(state.compositor);
    keyboard.layer = zwlr_layer_shell_v1_get_layer_surface(
        state.layerShell, keyboard.surface, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "test-keyboard"
    );
    zwlr_layer_surface_v1_add_listener(keyboard.layer, &kKeyboardListener, &keyboard);
    zwlr_layer_surface_v1_set_size(keyboard.layer, 0, static_cast<uint32_t>(height));
    zwlr_layer_surface_v1_set_anchor(
        keyboard.layer,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT
    );
    zwlr_layer_surface_v1_set_exclusive_zone(keyboard.layer, height);
    // A case given by the whole surface is as wide as any output.
    const auto name = [&] {
      dsk_shell_v1_set_on_screen_keyboard(
          state.shell, keyboard.surface, numbers == 3 ? caseX : 0, 0, numbers == 3 ? caseWidth : 1 << 16, height
      );
    };
    if (early) {
      name();
    }
    wl_surface_commit(keyboard.surface);
    if (!early) {
      name();
    }
    // The configure maps the surface; the second roundtrip has the compositor handle that.
    wl_display_roundtrip(display);
    wl_display_roundtrip(display);
    return !keyboard.failed && keyboard.buffer != nullptr;
  }

  // `arguments` as keyboard-float takes them.
  bool floatKeyboard(wl_display* display, const State& state, KeyboardSurface& keyboard, const char* arguments) {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    if (state.compositor == nullptr
        || state.shm == nullptr
        || state.layerShell == nullptr
        || std::sscanf(arguments, "%d %d %d %d", &x, &y, &width, &height) != 4) {
      return false;
    }
    keyboard.shm = state.shm;
    keyboard.surface = wl_compositor_create_surface(state.compositor);
    keyboard.layer = zwlr_layer_shell_v1_get_layer_surface(
        state.layerShell, keyboard.surface, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "test-keyboard"
    );
    zwlr_layer_surface_v1_add_listener(keyboard.layer, &kKeyboardListener, &keyboard);
    zwlr_layer_surface_v1_set_size(keyboard.layer, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    zwlr_layer_surface_v1_set_anchor(
        keyboard.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT
    );
    zwlr_layer_surface_v1_set_margin(keyboard.layer, y, 0, 0, x);
    zwlr_layer_surface_v1_set_exclusive_zone(keyboard.layer, -1);
    dsk_shell_v1_set_on_screen_keyboard(state.shell, keyboard.surface, 0, 0, width, height);
    wl_surface_commit(keyboard.surface);
    wl_display_roundtrip(display);
    wl_display_roundtrip(display);
    return !keyboard.failed && keyboard.buffer != nullptr;
  }

  void closeKeyboard(wl_display* display, KeyboardSurface& keyboard) {
    zwlr_layer_surface_v1_destroy(keyboard.layer);
    wl_surface_destroy(keyboard.surface);
    wl_buffer_destroy(keyboard.buffer);
    keyboard = {};
    wl_display_roundtrip(display);
  }

  const dsk_shell_v1_listener kShell = {
      .action = onShellAction,
      .lock_keys = onShellLockKeys,
      .bell = onShellBell,
      .text_input_state = onShellTextInputState,
      .relock = onShellRelock,
      .recovered = onShellRecovered,
      .restarted = onShellRestarted,
      .frame_frozen = onShellFrameFrozen,
      .user_action = [](void* data, dsk_shell_v1* shell, const char* command,
                        uint32_t) { onShellAction(data, shell, command); },
      .drag_location = nullptr,
      .drag_ended = nullptr,
      .settings_shortcut = nullptr,
      .activity_shortcut = nullptr,
      .wallpaper_shortcut = nullptr,
      .text_input_tapped = [](void*, dsk_shell_v1*) { printLine("text-input-tapped"); },
      .accessibility_state = onShellAccessibilityState,
      .accessibility_toggled = onShellAccessibilityToggled,
      .hover_click_state = onShellHoverClickState,
      .zoom_follow = onShellZoomFollow,
      .dictation_state = onShellDictationState,
      .large_text = onShellLargeText,
      .large_text_end = onShellLargeTextEnd,
      .clipboard_blocked = nullptr,
      .clipboard_blocked_end = nullptr,
  };

  uint32_t gSettingsVersion = 2;

  uint32_t settingsVersion() {
    const char* forced = std::getenv("DESKTOP_CLIENT_SETTINGS_VERSION");
    return forced != nullptr ? static_cast<uint32_t>(std::atoi(forced)) : gSettingsVersion;
  }

  void global(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
    if (std::strcmp(interface, dsk_output_manager_v1_interface.name) == 0) {
      auto* state = static_cast<State*>(data);
      state->manager =
          static_cast<dsk_output_manager_v1*>(wl_registry_bind(registry, name, &dsk_output_manager_v1_interface, 1));
      dsk_output_manager_v1_add_listener(state->manager, &kManager, state);
    } else if (std::strcmp(interface, dsk_settings_manager_v1_interface.name) == 0) {
      auto* state = static_cast<State*>(data);
      state->input = static_cast<dsk_settings_manager_v1*>(
          wl_registry_bind(registry, name, &dsk_settings_manager_v1_interface, settingsVersion())
      );
      dsk_settings_manager_v1_add_listener(state->input, &kInput, state);
    } else if (std::strcmp(interface, dsk_shell_v1_interface.name) == 0) {
      auto* state = static_cast<State*>(data);
      const char* wanted = std::getenv("DESKTOP_CLIENT_SHELL_VERSION");
      state->shell = static_cast<dsk_shell_v1*>(wl_registry_bind(
          registry, name, &dsk_shell_v1_interface, std::min(version, wanted != nullptr ? static_cast<uint32_t>(std::atoi(wanted)) : 4U)
      ));
      dsk_shell_v1_add_listener(state->shell, &kShell, state);
    } else if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
      static_cast<State*>(data)->compositor =
          static_cast<wl_compositor*>(wl_registry_bind(registry, name, &wl_compositor_interface, 4));
    } else if (std::strcmp(interface, wl_output_interface.name) == 0 && static_cast<State*>(data)->output == nullptr) {
      static_cast<State*>(data)->output =
          static_cast<wl_output*>(wl_registry_bind(registry, name, &wl_output_interface, 1));
    } else if (std::strcmp(interface, wl_seat_interface.name) == 0) {
      static_cast<State*>(data)->seat = static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, 1));
    } else if (std::strcmp(interface, wl_shm_interface.name) == 0) {
      static_cast<State*>(data)->shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
    } else if (std::strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
      static_cast<State*>(data)->layerShell =
          static_cast<zwlr_layer_shell_v1*>(wl_registry_bind(registry, name, &zwlr_layer_shell_v1_interface, 1));
    }
  }
  void globalRemove(void*, wl_registry*, uint32_t) {}
  const wl_registry_listener kRegistry = {.global = global, .global_remove = globalRemove};

} // namespace

int main(int argc, char** argv) {
  const std::string_view command = argc > 1 ? argv[1] : "";
  const bool inputCommand = command == "settings-state"
      || command == "settings-devices"
      || command == "settings-set"
      || command == "layer-hold"
      || command == "settings-watch"
      || command == "settings-commit"
      || command == "keybinds-state"
      || command == "keybind-set"
      || command == "chord-capture";
  if (!(command == "state" && argc == 2)
      && !(command == "mirror" && argc == 4)
      && !(command == "clear" && argc == 3)
      && !(command == "properties-state" && argc == 2)
      && !(command == "properties-watch" && argc == 2)
      && !(command == "property-set" && argc == 5)
      && !(command == "settings-state" && argc == 2)
      && !(command == "settings-devices" && argc == 2)
      && !(command == "settings-set" && argc == 4)
      && !(command == "layer-hold" && argc == 5)
      && !(command == "settings-watch" && argc == 2)
      && !(command == "settings-commit" && argc >= 4)
      && !(command == "keybinds-state" && argc == 2)
      && !(command == "keybind-set" && argc == 4)
      && !(command == "chord-capture" && argc == 2)
      && !(command == "shell-events" && argc == 2)) {
    std::println(
        stderr,
        "usage: desktop-client state | mirror TARGET SOURCE | clear TARGET | properties-state | properties-watch | property-set TARGET KEY "
        "VALUE | settings-state | settings-devices | settings-set KEY VALUE | keybinds-state | keybind-set CHORD ACTION | chord-capture | shell-events"
    );
    return 2;
  }
  wl_display* display = wl_display_connect(nullptr);
  if (display == nullptr) {
    std::println(stderr, "desktop-client: cannot connect");
    return 1;
  }
  State state;
  state.print = command == "state";
  state.printProperties = command == "properties-state" || command == "properties-watch";
  state.printInput = command == "settings-state" || command == "settings-watch";
  state.printKeybinds = command == "keybinds-state";
  state.printDevices = command == "settings-devices";
  state.printDone = command == "settings-watch";
  if (command == "settings-commit") {
    gSettingsVersion = 3;
  }
  wl_registry* registry = wl_display_get_registry(display);
  wl_registry_add_listener(registry, &kRegistry, &state);
  wl_display_roundtrip(display);
  if (command == "shell-events") {
    if (state.shell == nullptr) {
      std::println(stderr, "desktop-client: dsk_shell_v1 is not advertised");
      return 1;
    }
    wl_display_roundtrip(display);
    std::println("ready");
    std::fflush(stdout);
    bool stdinOpen = true;
    std::string pending;
    dsk_global_shortcuts_session_v1* shortcuts = nullptr;
    dsk_area_scroller_v1* scroller = nullptr;
    static constexpr dsk_area_scroller_v1_listener kScroller = {
        .gone = [](void*, dsk_area_scroller_v1*) { printLine("scroller-gone"); },
    };
    HoverPanel panel;
    KeyboardSurface keyboard;
    while (wl_display_flush(display) >= 0) {
      while (wl_display_prepare_read(display) != 0) {
        wl_display_dispatch_pending(display);
      }
      pollfd fds[2] = {{wl_display_get_fd(display), POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
      if (poll(fds, stdinOpen ? 2 : 1, -1) < 0) {
        wl_display_cancel_read(display);
        return 1;
      }
      if ((fds[0].revents & POLLIN) == 0) {
        wl_display_cancel_read(display);
      } else if (wl_display_read_events(display) < 0) {
        return 1;
      }
      wl_display_dispatch_pending(display);
      if (stdinOpen && (fds[1].revents & (POLLIN | POLLHUP)) != 0) {
        char chunk[512];
        const ssize_t got = read(STDIN_FILENO, chunk, sizeof(chunk));
        if (got <= 0) {
          stdinOpen = false;
        } else {
          pending.append(chunk, static_cast<size_t>(got));
        }
      }
      for (size_t end; (end = pending.find('\n')) != std::string::npos;) {
        const std::string line = pending.substr(0, end);
        pending.erase(0, end + 1);
        const std::string_view text(line);
        if (text.starts_with("insert ")) {
          std::string inserted = line.substr(7);
          for (size_t at; (at = inserted.find("\\n")) != std::string::npos;) {
            inserted.replace(at, 2, "\n");
          }
          dsk_shell_v1_insert_text(state.shell, inserted.c_str());
        } else if (text.starts_with("key ")) {
          unsigned long keysym = 0;
          unsigned long keyState = 0;
          std::sscanf(line.c_str() + 4, "%lu %lu", &keysym, &keyState);
          dsk_shell_v1_key(state.shell, static_cast<uint32_t>(keysym), static_cast<uint32_t>(keyState));
        } else if (text.starts_with("activity ")) {
          unsigned long pid = 0;
          unsigned long flags = 0;
          std::sscanf(line.c_str() + 9, "%lu %lu", &pid, &flags);
          dsk_shell_v1_app_activity(state.shell, static_cast<uint32_t>(pid), static_cast<uint32_t>(flags));
        } else if (text.starts_with("shortcuts-open ")) {
          shortcuts = dsk_shell_v1_get_global_shortcuts_session(state.shell, line.c_str() + 15);
          dsk_global_shortcuts_session_v1_add_listener(shortcuts, &kShortcuts, nullptr);
        } else if (text.starts_with("shortcut-add ") && shortcuts != nullptr) {
          char id[128] = {};
          char description[128] = {};
          char trigger[128] = {};
          std::sscanf(line.c_str() + 13, "%127s %127s %127s", id, description, trigger);
          dsk_global_shortcuts_session_v1_add_shortcut(
              shortcuts, id, description, std::string_view(trigger) == "-" ? "" : trigger
          );
        } else if (text.starts_with("scroller ") && state.output != nullptr) {
          int x = 0;
          int y = 0;
          std::sscanf(line.c_str() + 9, "%d %d", &x, &y);
          scroller = dsk_shell_v1_get_area_scroller(state.shell, state.output, x, y);
          dsk_area_scroller_v1_add_listener(scroller, &kScroller, nullptr);
        } else if (text.starts_with("scroll ") && scroller != nullptr) {
          dsk_area_scroller_v1_step(scroller, std::stoi(std::string(text.substr(7))));
        } else if (text == "scroller-destroy" && scroller != nullptr) {
          dsk_area_scroller_v1_destroy(std::exchange(scroller, nullptr));
        } else if (text.starts_with("freeze ")) {
          dsk_shell_v1_freeze_frame(state.shell, static_cast<uint32_t>(std::stoul(std::string(text.substr(7)))));
        } else if (text.starts_with("thaw ")) {
          dsk_shell_v1_thaw_frame(state.shell, static_cast<uint32_t>(std::stoul(std::string(text.substr(5)))));
        } else if (text.starts_with("hover-pick ")) {
          dsk_shell_v1_pick_hover_click(state.shell, static_cast<uint32_t>(std::stoul(std::string(text.substr(11)))));
        } else if (text == "dictate-start") {
          dsk_shell_v1_dictate_start(state.shell);
        } else if (text.starts_with("dictate-preedit ")) {
          dsk_shell_v1_dictate_preedit(state.shell, line.c_str() + 16);
        } else if (text.starts_with("dictate-commit ")) {
          dsk_shell_v1_dictate_commit(state.shell, line.c_str() + 15);
        } else if (text == "dictate-end") {
          dsk_shell_v1_dictate_end(state.shell);
        } else if (text.starts_with("large-text-answer ")) {
          unsigned long serial = 0;
          unsigned long shown = 0;
          std::sscanf(line.c_str() + 18, "%lu %lu", &serial, &shown);
          dsk_shell_v1_large_text_answer(state.shell, static_cast<uint32_t>(serial), static_cast<uint32_t>(shown));
        } else if (text == "hover-panel" && panel.surface == nullptr) {
          if (!openPanel(display, state, panel)) {
            std::println(stderr, "desktop-client: cannot map the hover panel");
            return 1;
          }
          std::println("hover-panel");
          std::fflush(stdout);
        } else if (text == "hover-panel-close" && panel.surface != nullptr) {
          closePanel(display, panel);
        } else if (text == "sleep-ready") {
          dsk_shell_v1_sleep_ready(state.shell);
        } else if (text.starts_with("peek ")) {
          dsk_shell_v1_peek(state.shell, line.c_str() + 5);
        } else if (text == "end-peek") {
          dsk_shell_v1_end_peek(state.shell);
        } else if (text.starts_with("follow-text-input ")) {
          dsk_shell_v1_follow_text_input(state.shell, text.ends_with('1') ? 1 : 0);
        } else if (text.starts_with("text-input-taps ")) {
          dsk_shell_v1_set_text_input_taps(state.shell, static_cast<uint32_t>(std::stoul(std::string(text.substr(16)))));
        } else if (text.starts_with("keyboard-open ") && keyboard.surface == nullptr) {
          if (!openKeyboard(display, state, keyboard, line.c_str() + 14)) {
            std::println(stderr, "desktop-client: cannot map the keyboard");
            return 1;
          }
          printLine("keyboard-open");
        } else if (text == "keyboard-close" && keyboard.surface != nullptr) {
          closeKeyboard(display, keyboard);
        } else if (text.starts_with("keyboard-room ")) {
          dsk_shell_v1_set_on_screen_keyboard_room(state.shell, text.ends_with('1') ? 1 : 0);
        } else if (text.starts_with("keyboard-float ") && keyboard.surface == nullptr) {
          if (!floatKeyboard(display, state, keyboard, line.c_str() + 15)) {
            std::println(stderr, "desktop-client: cannot map the keyboard");
            return 1;
          }
          printLine("keyboard-open");
        } else if (text.starts_with("keyboard-move ") && keyboard.surface != nullptr) {
          int x = 0;
          int y = 0;
          if (std::sscanf(line.c_str() + 14, "%d %d", &x, &y) == 2) {
            zwlr_layer_surface_v1_set_margin(keyboard.layer, y, 0, 0, x);
            wl_surface_commit(keyboard.surface);
          }
        } else if (text == "keyboard-rest" && keyboard.surface != nullptr) {
          dsk_shell_v1_set_on_screen_keyboard(state.shell, keyboard.surface, 0, 0, keyboard.width, keyboard.height);
        } else if (text == "shortcuts-bind" && shortcuts != nullptr) {
          dsk_global_shortcuts_session_v1_bind(shortcuts);
        } else if (text == "shortcuts-close" && shortcuts != nullptr) {
          dsk_global_shortcuts_session_v1_destroy(std::exchange(shortcuts, nullptr));
        } else if (text.starts_with("mark ")) {
          wl_display_roundtrip(display);
          std::println("mark {}", line.c_str() + 5);
          std::fflush(stdout);
        }
      }
    }
    return 0;
  }
  if (inputCommand) {
    if (state.input == nullptr) {
      std::println(stderr, "desktop-client: dsk_settings_manager_v1 is not advertised");
      return 1;
    }
    while (!state.inputDone && wl_display_dispatch(display) >= 0) {
    }
    if (command == "settings-watch") {
      while (wl_display_dispatch(display) >= 0) {
      }
    } else if (command == "settings-commit") {
      state.printInput = false;
      for (int i = 3; i < argc; ++i) {
        const std::string_view request = argv[i];
        const size_t equals = request.find('=');
        if (equals == std::string_view::npos) {
          std::println(stderr, "desktop-client: settings-commit request '{}' has no '='", request);
          return 2;
        }
        const size_t slash = request.find('/');
        const std::string value(request.substr(equals + 1));
        if (slash != std::string_view::npos && slash < equals) {
          const std::string layer(request.substr(0, slash));
          const std::string key(request.substr(slash + 1, equals - slash - 1));
          dsk_settings_manager_v1_set_in_layer(state.input, layer.c_str(), key.c_str(), value.c_str());
        } else {
          const std::string key(request.substr(0, equals));
          dsk_settings_manager_v1_set(state.input, key.c_str(), value.c_str());
        }
      }
      wl_display_roundtrip(display);
      if (!state.failure.empty()) {
        std::println("failed {}", state.failure);
        return 1;
      }
      std::println("pending");
      std::fflush(stdout);
      std::string line;
      std::getline(std::cin, line);
      const auto generation = static_cast<uint32_t>(std::strtoul(argv[2], nullptr, 10));
      dsk_settings_manager_v1_commit(state.input, generation);
      while (state.applied != generation && wl_display_dispatch(display) >= 0) {
      }
      std::println("applied {}", generation);
      std::fflush(stdout);
      std::getline(std::cin, line);
    } else if (command == "settings-set") {
      state.printInput = false;
      dsk_settings_manager_v1_set(state.input, argv[2], argv[3]);
      wl_display_roundtrip(display);
    } else if (command == "layer-hold") {
      state.printInput = false;
      dsk_settings_manager_v1_set_in_layer(state.input, argv[2], argv[3], argv[4]);
      wl_display_roundtrip(display);
      if (state.failure.empty()) {
        std::println("ready");
        std::fflush(stdout);
        std::string line;
        if (std::getenv("DESKTOP_CLIENT_LAYER_REPEAT") != nullptr && std::getline(std::cin, line)) {
          dsk_settings_manager_v1_set_in_layer(state.input, argv[2], argv[3], argv[4]);
          wl_display_roundtrip(display);
          std::println("repeated");
          std::fflush(stdout);
        }
        while (wl_display_dispatch(display) >= 0) {
        }
      }
    } else if (command == "keybind-set") {
      dsk_settings_manager_v1_bind(state.input, argv[2], argv[3]);
      wl_display_roundtrip(display);
    } else if (command == "chord-capture") {
      dsk_settings_manager_v1_capture_chord(state.input);
      wl_display_roundtrip(display);
      std::println("capturing");
      std::fflush(stdout);
      while (wl_display_dispatch(display) >= 0) {
      }
    }
    if (!state.failure.empty()) {
      std::println(stderr, "{}", state.failure);
      return 1;
    }
    return 0;
  }
  if (state.manager == nullptr) {
    std::println(stderr, "desktop-client: dsk_output_manager_v1 is not advertised");
    return 1;
  }
  while (!state.done && wl_display_dispatch(display) >= 0) {
  }
  if (command == "properties-watch") {
    while (wl_display_dispatch(display) >= 0) {
    }
    return 0;
  }
  if (command == "mirror") {
    dsk_output_manager_v1_set_mirror(state.manager, argv[2], argv[3]);
  } else if (command == "clear") {
    dsk_output_manager_v1_clear_mirror(state.manager, argv[2]);
  } else if (command == "property-set") {
    dsk_output_manager_v1_set_property(state.manager, argv[2], argv[3], argv[4]);
  }
  // A rejection arrives before the roundtrip's callback.
  wl_display_roundtrip(display);
  if (!state.failure.empty()) {
    std::println(stderr, "{}", state.failure);
    return 1;
  }
  return 0;
}
