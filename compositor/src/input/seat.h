#pragma once

#include <cstdint>
#include <string>
#include <memory>
#include <wayland-server-core.h>

struct wlr_cursor_shape_manager_v1;
struct wlr_keyboard;
struct wlr_seat;
struct wlr_seat_client;

namespace andromeda {

  class Server;
  class ToplevelDragManager;

  class Seat {
  public:
    explicit Seat(Server& server);
    ~Seat();

    Seat(const Seat&) = delete;
    Seat& operator=(const Seat&) = delete;

    [[nodiscard]] wlr_seat* wlr() const { return m_seat; }

    [[nodiscard]] ToplevelDragManager& toplevelDrags() const { return *m_toplevelDrags; }

    void applyConfig();
    // The keyboard clients get their keymap from; null when no device has one yet.
    [[nodiscard]] wlr_keyboard* keyboard() const;
    // Null when the last keyboard left: clients then keep a keymap of the configured layout.
    void setKeyboard(wlr_keyboard* keyboard);
    // The configured layout, for clients that bind the keyboard while no device is there.
    void applyKeymap();
    void updateCapabilities(bool hasTouch);
    void updateShelfDrag();
    void notifyPointerModifiers(bool clear = false);
    // An event that an agent's focus sent, not the seat.
    [[nodiscard]] bool sentByAgent(uint32_t serial) const;
    // Ends a pointer data drag without a drop; the source client hears it was cancelled. False when there is none.
    bool cancelPointerDrag();

  private:
    static void onRequestCursor(wl_listener* listener, void* data);
    static void onRequestSetShape(wl_listener* listener, void* data);
    static void onPointerFocusChange(wl_listener* listener, void* data);
    static void onRequestSetSelection(wl_listener* listener, void* data);
    static void onRequestSetPrimarySelection(wl_listener* listener, void* data);
    static void onRequestStartDrag(wl_listener* listener, void* data);
    static void onStartDrag(wl_listener* listener, void* data);
    static void onDragDestroy(wl_listener* listener, void* data);
    static void onDragFocus(wl_listener* listener, void* data);
    static void onDragDrop(wl_listener* listener, void* data);
    static void onDragModifierClientDestroy(wl_listener* listener, void* data);

    bool ownsPointerCursor(const wlr_seat_client* client) const;
    void handleRequestCursor(void* data);
    void handleRequestSetShape(void* data);
    void handlePointerFocusChange(void* data);
    void handleRequestSetSelection(void* data);
    void handleRequestSetPrimarySelection(void* data);
    void handleRequestStartDrag(void* data);
    void handleStartDrag(void* data);
    void handleDragDestroy();
    void handleDragFocus();
    void handleDragDrop();
    void finishShelfDrag(bool dropped);
    void handleDragModifierClientDestroy();
    void sendPointerModifiers(wlr_seat_client* client, bool clear);
    void updateDragModifierClient(wlr_seat_client* client);

    struct KeyboardDeleter {
      void operator()(wlr_keyboard* keyboard) const;
    };

    std::unique_ptr<ToplevelDragManager> m_toplevelDrags;
    std::unique_ptr<wlr_keyboard, KeyboardDeleter> m_standIn; // the seat's keyboard while no device has a keymap
    Server* m_server = nullptr;
    wlr_seat* m_seat = nullptr;
    wlr_cursor_shape_manager_v1* m_cursorShapeManager = nullptr;
    bool m_primarySelectionEnabled = true;

    wl_listener m_requestCursor{};
    wl_listener m_requestSetShape{};
    wl_listener m_pointerFocusChange{};
    wl_listener m_requestSetSelection{};
    wl_listener m_requestSetPrimarySelection{};
    wl_listener m_requestStartDrag{};
    wl_listener m_startDrag{};
    uint32_t m_shelfKinds = 0;
    uint32_t m_shelfId = 0;
    bool m_shelfAnnounced = false;
    bool m_shelfRight = false;
    std::string m_shelfOutput;
    wl_listener m_dragDestroy{};
    wl_listener m_dragFocus{};
    wl_listener m_dragDrop{};
    wl_listener m_dragModifierClientDestroy{};
    wlr_seat_client* m_dragModifierClient = nullptr;
  };

} // namespace andromeda
