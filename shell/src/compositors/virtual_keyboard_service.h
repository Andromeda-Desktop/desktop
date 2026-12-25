#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

struct wl_seat;
struct zwp_virtual_keyboard_manager_v1;
struct zwp_virtual_keyboard_v1;
struct xkb_context;
struct xkb_keymap;

enum class VirtualPasteShortcut : std::uint8_t {
  CtrlV = 0,
  CtrlShiftV = 1,
  ShiftInsert = 2,
};

// One key of the on-screen keyboard.
struct VirtualKey {
  std::uint32_t code = 0;      // evdev
  std::uint32_t modifiers = 0; // KeyMod held with it
  bool pressed = false;
  std::uint32_t group = 0; // the layout's group in its keymap
};

class VirtualKeyboardService {
public:
  VirtualKeyboardService();
  ~VirtualKeyboardService();

  VirtualKeyboardService(const VirtualKeyboardService&) = delete;
  VirtualKeyboardService& operator=(const VirtualKeyboardService&) = delete;

  bool bind(zwp_virtual_keyboard_manager_v1* manager, wl_seat* seat);
  void cleanup();

  [[nodiscard]] bool isAvailable() const noexcept;
  [[nodiscard]] bool sendPasteShortcut(VirtualPasteShortcut shortcut);
  // Presses or releases a key in keymap `keymapId`; `keymapText` gives its text when it is not the one in use. The
  // modifiers go down before the first key that needs them and up with the last key. A second virtual keyboard: pasting
  // keeps its own.
  [[nodiscard]] bool type(const VirtualKey& key, std::size_t keymapId, const std::function<std::string()>& keymapText);

private:
  struct Typing {
    zwp_virtual_keyboard_v1* keyboard = nullptr;
    xkb_keymap* keymap = nullptr;
    std::optional<std::size_t> keymapId;
    std::uint32_t modifiers = 0;
    std::uint32_t group = 0;
    int keysDown = 0;
  };
  [[nodiscard]] bool useKeymap(std::size_t id, const std::function<std::string()>& keymapText);
  void holdModifiers(std::uint32_t modifiers, std::uint32_t group);
  [[nodiscard]] bool ensureKeyboard();
  [[nodiscard]] bool ensureKeymap();
  void pressChord(std::uint32_t key, bool ctrlPressed, bool shiftPressed);
  void sendKey(std::uint32_t key, bool pressed);
  void updateModifiers(bool ctrlPressed, bool shiftPressed);

  zwp_virtual_keyboard_manager_v1* m_manager = nullptr;
  wl_seat* m_seat = nullptr;
  zwp_virtual_keyboard_v1* m_keyboard = nullptr;
  xkb_context* m_xkbContext = nullptr;
  xkb_keymap* m_xkbKeymap = nullptr;
  std::uint32_t m_ctrlMask = 0;
  std::uint32_t m_shiftMask = 0;
  bool m_keymapUploaded = false;
  Typing m_typing;
};
