#pragma once

#include "input/agent_clipboard.h"
#include "policy/agent_part.h"

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <wayland-server-core.h>
#include <xkbcommon/xkbcommon.h>

struct wl_client;
struct wlr_data_source;
struct wlr_seat;
struct wlr_seat_client;
struct wlr_seat_second_focus;
struct wlr_surface;

namespace andromeda {

  struct PolicyContext;
  class View;

  // The focus of an agent in the user's windows, beside the seat's own. It speaks to one client at a time through that
  // client's seat resources, so the user's focus, pointer, cursor and clipboard stay as they are. In the client that has
  // the user's focus it borrows that focus. The user comes first: it gives a client back before a click, a wheel step, a
  // key or a touch of theirs arrives there, and takes it again once they have done nothing in it for kUserQuietMs. Moving
  // the pointer is no such action.
  class AgentFocus final : public AgentPart {
  public:
    explicit AgentFocus(const PolicyContext& context);
    ~AgentFocus();
    AgentFocus(const AgentFocus&) = delete;
    AgentFocus& operator=(const AgentFocus&) = delete;

    enum class Taken : uint8_t {
      Held,   // it was there already
      New,    // the window heard of its focus just now
      Settle, // X11 moves its focus, or the user's clipboard its owner, first: take it again after kX11SettleMs
    };
    static constexpr int kX11SettleMs = 50;
    static constexpr int kUserQuietMs = 3000;
    // Gives `view` the focus for `agent`, or says why not. `typing` when keys follow.
    std::expected<Taken, std::string_view> take(View& view, std::string_view agent, bool typing);
    // Leaves the window it is in. `forget` also drops what the agent copied.
    void leave(bool forget);
    // Empty while no agent has worked in the user's windows.
    [[nodiscard]] const std::string& agent() const { return m_agent; }

    // The rest needs a take() first. Places are in the window's content.
    std::expected<void, std::string_view> pointAt(View& view, double x, double y);
    // Moves on the surface of the last pointAt(), as a held button keeps it.
    void pointBy(double dx, double dy);
    void button(uint32_t button, bool pressed);
    void wheel(bool vertical, int notches);
    // Gives a client that also has the user's pointer that pointer back. To be called once a gesture is over.
    void rest();
    [[nodiscard]] bool pointing() const { return m_pointer.surface != nullptr; }
    // Whether the client of `view` has the user's keyboard, and so what they last selected.
    [[nodiscard]] bool sharesKeyboard(const View& view) const;

    // Holds or lets go of modifier keys.
    void modifiers(const std::vector<xkb_keysym_t>& keys, bool pressed);
    // False when the user's keyboard has no such key.
    bool press(xkb_keysym_t key, uint32_t count);
    // Returns how many characters it could not type.
    size_t type(std::string_view text);

    [[nodiscard]] bool drives(const wlr_surface* surface) const override;
    [[nodiscard]] bool typesInX11() const override;
    [[nodiscard]] bool sent(uint32_t serial) const override;
    void copied(wlr_data_source* source) override;

  private:
    struct Watch {
      wl_listener destroy{};
      wlr_surface* surface = nullptr;
    };
    struct Serials {
      uint32_t first = 0;
      uint32_t last = 0;
    };

    static void onKeyboardDestroy(wl_listener* listener, void* data);
    static void onPointerDestroy(wl_listener* listener, void* data);
    static void watch(Watch& watch, wlr_surface* surface);
    static void onSeatEnters(wlr_surface* surface, bool keyboard, void* data);
    static void onUserActs(wlr_seat_client* client, wlr_surface* surface, void* data);
    static bool holdsPointer(wlr_seat_client* client, void* data);
    // Why the user keeps the client of `root` for now, or empty.
    [[nodiscard]] std::string_view keptByUser(wlr_seat_client* client, wlr_surface* root) const;
    void returnKeyboard(wlr_seat_client* client, wlr_surface* surface);
    [[nodiscard]] wlr_seat* seat() const;
    [[nodiscard]] wlr_seat_client* clientOf(const wlr_surface* surface) const;
    uint32_t nextSerial(wlr_seat_client* client);
    static void sendEnter(wlr_seat_client* client, uint32_t serial, wlr_surface* surface, double sx, double sy);
    void sendLeave(wlr_seat_client* client, wlr_surface* surface);
    void sendModifiers(wlr_seat_client* client, xkb_mod_mask_t mods, xkb_layout_index_t layout);
    void sendKey(wlr_seat_client* client, uint32_t keycode, uint32_t state);
    [[nodiscard]] xkb_layout_index_t layout() const;
    // Whether the app of `root` owns the user's clipboard no more. It would let the agent read it, and lose it with
    // the next copy, so the compositor takes the contents over first. Unset when that failed.
    std::optional<bool> setClipboardAside(wlr_surface* root);
    void offerClipboard();
    void leavePointer();
    // `next` is the surface that takes the seat's keyboard now, if that is why.
    void leaveKeyboard(const wlr_surface* next = nullptr);

    const PolicyContext& m_context;
    AgentClipboard m_clipboard;
    SelectionCopy m_users; // the user's clipboard on its way out of an app
    bool m_usersFailed = false;
    std::unique_ptr<wlr_seat_second_focus> m_hook;
    std::string m_agent;
    Watch m_keyboard;
    Watch m_pointer;
    double m_x = 0; // on the pointer's surface
    double m_y = 0;
    bool m_borrowed = false; // the pointer's client also has the user's pointer
    std::vector<uint32_t> m_buttons;
    xkb_mod_mask_t m_mods = 0;
    uint64_t m_x11AskedMs = 0; // when X11 was last asked to move its focus here
    wl_client* m_userClient = nullptr; // where the user acted last, only compared
    uint64_t m_userActedMs = 0;
    std::vector<Serials> m_serials;
  };

} // namespace andromeda
