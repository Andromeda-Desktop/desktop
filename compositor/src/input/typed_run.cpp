#include "input/typed_run.h"

#include "core/log.h"
#include "wlr.h"

#include <optional>

namespace andromeda {

  namespace {
    constexpr Logger kLog("keyboard");
    constexpr wlr_keyboard_impl kTypedKeymapImpl{.name = "typed text", .led_update = nullptr};

    // A keymap as clients take it: wlroots writes it into the descriptor they map. Never a device of the seat.
    class ClientKeymap {
    public:
      explicit ClientKeymap(const std::string& text) {
        wlr_keyboard_init(&m_keyboard, &kTypedKeymapImpl, kTypedKeymapImpl.name);
        xkb_context* context = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES);
        xkb_keymap* keymap = context != nullptr
            ? xkb_keymap_new_from_string(context, text.c_str(), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS)
            : nullptr;
        m_ready = keymap != nullptr && wlr_keyboard_set_keymap(&m_keyboard, keymap);
        xkb_keymap_unref(keymap);
        xkb_context_unref(context);
      }
      ~ClientKeymap() { wlr_keyboard_finish(&m_keyboard); }
      ClientKeymap(const ClientKeymap&) = delete;
      ClientKeymap& operator=(const ClientKeymap&) = delete;

      [[nodiscard]] bool ready() const { return m_ready; }
      [[nodiscard]] const wlr_keyboard& wlr() const { return m_keyboard; }

    private:
      wlr_keyboard m_keyboard{};
      bool m_ready = false;
    };
  } // namespace

  bool sendTypedRun(
      const TypedRun& run, wlr_seat_client* client, const wlr_keyboard& own, xkb_layout_index_t layout,
      const TypingRoute& route
  ) {
    const auto sendKeymap = [client](const wlr_keyboard& keyboard) {
      wl_resource* resource = nullptr;
      wl_resource_for_each(resource, &client->keyboards) {
        wl_keyboard_send_keymap(resource, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, keyboard.keymap_fd, keyboard.keymap_size);
      }
    };
    std::optional<ClientKeymap> temporary;
    if (!run.keymap.empty()) {
      temporary.emplace(run.keymap);
      if (!temporary->ready()) {
        kLog.warn("typing dropped {} characters: their keymap does not compile", run.keys.size());
        return false;
      }
      sendKeymap(temporary->wlr());
      layout = 0;
    }
    std::optional<xkb_mod_mask_t> sent;
    for (const TypedKey& key : run.keys) {
      if (sent != key.mods) {
        route.modifiers({.depressed = key.mods, .latched = 0, .locked = 0, .group = layout});
        sent = key.mods;
      }
      route.key(key.keycode, WL_KEYBOARD_KEY_STATE_PRESSED);
      route.key(key.keycode, WL_KEYBOARD_KEY_STATE_RELEASED);
    }
    if (temporary) {
      sendKeymap(own);
    }
    return true;
  }

} // namespace andromeda
