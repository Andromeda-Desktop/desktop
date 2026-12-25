#include "compositors/virtual_keyboard_service.h"
#include "core/input/key_modifiers.h"

#include "core/log.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <linux/input-event-codes.h>
#include <string_view>
#include <unistd.h>
#include <utility>
#include <wayland-client-core.h>
#include <xkbcommon/xkbcommon.h>

namespace {

  constexpr Logger kLog("virtual-keyboard");

  std::uint32_t modifierMask(xkb_keymap* keymap, const char* name) {
    if (keymap == nullptr || name == nullptr) {
      return 0;
    }
    const xkb_mod_index_t index = xkb_keymap_mod_get_index(keymap, name);
    if (index == XKB_MOD_INVALID || index >= 32) {
      return 0;
    }
    return 1U << index;
  }

  std::uint32_t eventTimeMs() {
    using namespace std::chrono;
    return static_cast<std::uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
  }

  bool sendKeymap(zwp_virtual_keyboard_v1* keyboard, std::string_view text) {
    char path[] = "/tmp/andromeda-virtual-keyboard-XXXXXX";
    const int fd = mkstemp(path);
    if (fd < 0) {
      kLog.warn("failed to allocate temporary keymap file");
      return false;
    }
    unlink(path);
    // The text and the NUL after it.
    const std::size_t size = text.size() + 1;
    if (write(fd, text.data(), text.size()) != static_cast<ssize_t>(text.size()) || write(fd, "", 1) != 1) {
      close(fd);
      kLog.warn("failed to write virtual keyboard keymap");
      return false;
    }
    zwp_virtual_keyboard_v1_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, static_cast<std::uint32_t>(size));
    close(fd);
    return true;
  }

  struct Held {
    std::uint32_t mask; // KeyMod
    std::uint32_t code;
    const char* name;
  };
  constexpr std::array<Held, 4> kHeld{{
      {KeyMod::Shift, KEY_LEFTSHIFT, XKB_MOD_NAME_SHIFT},
      {KeyMod::Ctrl, KEY_LEFTCTRL, XKB_MOD_NAME_CTRL},
      {KeyMod::Alt, KEY_LEFTALT, XKB_MOD_NAME_ALT},
      {KeyMod::Super, KEY_LEFTMETA, XKB_MOD_NAME_LOGO},
  }};

} // namespace

VirtualKeyboardService::VirtualKeyboardService() = default;

VirtualKeyboardService::~VirtualKeyboardService() { cleanup(); }

bool VirtualKeyboardService::bind(zwp_virtual_keyboard_manager_v1* manager, wl_seat* seat) {
  if (manager == nullptr || seat == nullptr) {
    cleanup();
    return false;
  }

  if (m_manager == manager && m_seat == seat && m_keyboard != nullptr) {
    return true;
  }

  cleanup();
  m_manager = manager;
  m_seat = seat;
  return ensureKeyboard();
}

void VirtualKeyboardService::cleanup() {
  if (m_keyboard != nullptr) {
    zwp_virtual_keyboard_v1_destroy(m_keyboard);
    m_keyboard = nullptr;
  }
  if (m_typing.keyboard != nullptr) {
    zwp_virtual_keyboard_v1_destroy(m_typing.keyboard);
  }
  xkb_keymap_unref(m_typing.keymap);
  m_typing = {};
  if (m_xkbKeymap != nullptr) {
    xkb_keymap_unref(m_xkbKeymap);
    m_xkbKeymap = nullptr;
  }
  if (m_xkbContext != nullptr) {
    xkb_context_unref(m_xkbContext);
    m_xkbContext = nullptr;
  }
  m_manager = nullptr;
  m_seat = nullptr;
  m_ctrlMask = 0;
  m_shiftMask = 0;
  m_keymapUploaded = false;
}

bool VirtualKeyboardService::isAvailable() const noexcept { return m_manager != nullptr && m_seat != nullptr; }

bool VirtualKeyboardService::sendPasteShortcut(VirtualPasteShortcut shortcut) {
  if (!ensureKeyboard() || !ensureKeymap()) {
    return false;
  }

  switch (shortcut) {
  case VirtualPasteShortcut::CtrlV:
    pressChord(KEY_V, true, false);
    break;
  case VirtualPasteShortcut::CtrlShiftV:
    pressChord(KEY_V, true, true);
    break;
  case VirtualPasteShortcut::ShiftInsert:
    pressChord(KEY_INSERT, false, true);
    break;
  }

  auto* display = wl_proxy_get_display(reinterpret_cast<wl_proxy*>(m_keyboard));
  if (display != nullptr) {
    (void)wl_display_flush(display);
  }
  return true;
}

bool VirtualKeyboardService::type(
    const VirtualKey& key, std::size_t keymapId, const std::function<std::string()>& keymapText
) {
  if (m_manager == nullptr || m_seat == nullptr) {
    return false;
  }
  if (m_typing.keyboard == nullptr) {
    m_typing.keyboard = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(m_manager, m_seat);
    if (m_typing.keyboard == nullptr) {
      return false;
    }
  }
  // A keymap changes only between keys, so a key goes up in the keymap it went down in.
  if (key.pressed && m_typing.keysDown == 0 && !useKeymap(keymapId, keymapText)) {
    return false;
  }
  if (m_typing.keymap == nullptr) {
    return false;
  }
  if (key.pressed) {
    holdModifiers(key.modifiers, key.group);
    ++m_typing.keysDown;
  }
  zwp_virtual_keyboard_v1_key(
      m_typing.keyboard, eventTimeMs(), key.code,
      key.pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED
  );
  if (!key.pressed) {
    m_typing.keysDown = std::max(0, m_typing.keysDown - 1);
    if (m_typing.keysDown == 0) {
      holdModifiers(0, m_typing.group);
    }
  }
  if (auto* display = wl_proxy_get_display(reinterpret_cast<wl_proxy*>(m_typing.keyboard)); display != nullptr) {
    (void)wl_display_flush(display);
  }
  return true;
}

bool VirtualKeyboardService::useKeymap(std::size_t id, const std::function<std::string()>& keymapText) {
  if (m_typing.keymapId == id) {
    return true;
  }
  const std::string text = keymapText();
  if (m_xkbContext == nullptr) {
    m_xkbContext = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  }
  // Compiled here first: a keymap the compositor cannot read would leave the keyboard without one.
  xkb_keymap* keymap = m_xkbContext != nullptr
      ? xkb_keymap_new_from_string(m_xkbContext, text.c_str(), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS)
      : nullptr;
  if (keymap == nullptr || !sendKeymap(m_typing.keyboard, text)) {
    xkb_keymap_unref(keymap);
    kLog.warn("the on-screen keyboard's keymap cannot be used");
    return false;
  }
  xkb_keymap_unref(m_typing.keymap);
  m_typing.keymap = keymap;
  m_typing.keymapId = id;
  // A new keymap starts with no modifier down.
  m_typing.modifiers = 0;
  m_typing.group = 0;
  return true;
}

void VirtualKeyboardService::holdModifiers(std::uint32_t modifiers, std::uint32_t group) {
  if (m_typing.modifiers == modifiers && m_typing.group == group) {
    return;
  }
  std::uint32_t mask = 0;
  for (const Held& held : kHeld) {
    const bool down = (modifiers & held.mask) != 0;
    if (down != ((m_typing.modifiers & held.mask) != 0)) {
      zwp_virtual_keyboard_v1_key(
          m_typing.keyboard, eventTimeMs(), held.code,
          down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED
      );
    }
    mask |= down ? modifierMask(m_typing.keymap, held.name) : 0U;
  }
  m_typing.modifiers = modifiers;
  m_typing.group = group;
  zwp_virtual_keyboard_v1_modifiers(m_typing.keyboard, mask, 0, 0, group);
}

bool VirtualKeyboardService::ensureKeyboard() {
  if (m_keyboard != nullptr) {
    return true;
  }
  if (m_manager == nullptr || m_seat == nullptr) {
    return false;
  }

  m_keyboard = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(m_manager, m_seat);
  if (m_keyboard == nullptr) {
    kLog.warn("failed to create virtual keyboard");
    return false;
  }
  return true;
}

bool VirtualKeyboardService::ensureKeymap() {
  if (m_keymapUploaded) {
    return true;
  }
  if (m_keyboard == nullptr) {
    return false;
  }
  if (m_xkbContext == nullptr) {
    m_xkbContext = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  }
  if (m_xkbContext == nullptr) {
    kLog.warn("failed to create xkb context");
    return false;
  }
  if (m_xkbKeymap == nullptr) {
    // Build a fixed, minimal US keymap rather than the session default. We only ever press v/Insert
    // plus Ctrl/Shift, so the active layout is irrelevant; pinning rules/model/layout and clearing
    // options keeps the serialized keymap small and free of locale-specific symbols. The compositor
    // recompiles the text we send, and a default keymap carrying exotic compose options can fail that
    // round-trip on an xkbcommon/xkeyboard-config version skew, leaving the virtual keyboard with no
    // keymap and crashing the session on the first key event.
    const xkb_rule_names names = {
        .rules = "evdev", .model = "pc105", .layout = "us", .variant = nullptr, .options = ""
    };
    m_xkbKeymap = xkb_keymap_new_from_names(m_xkbContext, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
  }
  if (m_xkbKeymap == nullptr) {
    kLog.warn("failed to compile virtual keyboard keymap");
    return false;
  }

  char* keymapString = xkb_keymap_get_as_string(m_xkbKeymap, XKB_KEYMAP_FORMAT_TEXT_V1);
  if (keymapString == nullptr) {
    kLog.warn("failed to serialize virtual keyboard keymap");
    return false;
  }

  const bool sent = sendKeymap(m_keyboard, keymapString);
  std::free(keymapString);
  if (!sent) {
    return false;
  }

  m_ctrlMask = modifierMask(m_xkbKeymap, XKB_MOD_NAME_CTRL);
  m_shiftMask = modifierMask(m_xkbKeymap, XKB_MOD_NAME_SHIFT);
  m_keymapUploaded = true;
  return true;
}

void VirtualKeyboardService::pressChord(std::uint32_t key, bool ctrlPressed, bool shiftPressed) {
  if (ctrlPressed) {
    sendKey(KEY_LEFTCTRL, true);
  }
  if (shiftPressed) {
    sendKey(KEY_LEFTSHIFT, true);
  }
  updateModifiers(ctrlPressed, shiftPressed);
  sendKey(key, true);
  sendKey(key, false);
  if (shiftPressed) {
    sendKey(KEY_LEFTSHIFT, false);
  }
  if (ctrlPressed) {
    sendKey(KEY_LEFTCTRL, false);
  }
  updateModifiers(false, false);
}

void VirtualKeyboardService::sendKey(std::uint32_t key, bool pressed) {
  if (m_keyboard == nullptr) {
    return;
  }
  zwp_virtual_keyboard_v1_key(
      m_keyboard, eventTimeMs(), key, pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED
  );
}

void VirtualKeyboardService::updateModifiers(bool ctrlPressed, bool shiftPressed) {
  if (m_keyboard == nullptr) {
    return;
  }
  std::uint32_t depressed = 0;
  if (ctrlPressed) {
    depressed |= m_ctrlMask;
  }
  if (shiftPressed) {
    depressed |= m_shiftMask;
  }
  zwp_virtual_keyboard_v1_modifiers(m_keyboard, depressed, 0, 0, 0);
}
