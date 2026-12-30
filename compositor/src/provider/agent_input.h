#pragma once

#include "compositor_actions.h"

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <xkbcommon/xkbcommon.h>

struct wl_event_source;
struct wlr_keyboard;

namespace andromeda {

  class AssistPointer;
  class Keyboard;
  class ProviderContext;
  class View;

  // The pointer and keyboard of an agent on its own desktop. A call names a window and the look its places come from;
  // it is refused when those places no longer hold. Every key and button that a call presses is released by that same
  // call, so nothing stays down when the agent goes away.
  class AgentInput {
  public:
    explicit AgentInput(ProviderContext& context) : m_context(context) {}
    ~AgentInput();
    AgentInput(const AgentInput&) = delete;
    AgentInput& operator=(const AgentInput&) = delete;

    void point(const idl::window_point::Args& args, idl::Reply reply);
    void type(const idl::window_type::Args& args, idl::Reply reply);
    void press(const idl::window_press::Args& args, idl::Reply reply);

    // An observed window drew, or the list of windows changed.
    void changed();

  private:
    struct KeyboardDeleter {
      void operator()(wlr_keyboard* keyboard) const;
    };

    // An input that was sent and waits to see what it does.
    struct Wait {
      std::string window;
      uint64_t rev = 0;
      std::vector<std::string> windows; // ids from before the input
      uint32_t settleMs = 0;
      uint64_t deadlineMs = 0;
      uint64_t listChangedMs = 0; // 0 while the same windows are open
      bool unsure = false;        // the window was drawing already
      idl::Reply reply;
    };

    struct Admitted {
      View* view = nullptr;
      idl::WindowChanges before;
      Wait wait; // without its reply
    };

    struct Drag {
      double fromX = 0; // in the layout
      double fromY = 0;
      double toX = 0;
      double toY = 0;
      int tick = 0;
      uint64_t tickedMs = 0;
      uint32_t button = 0;
      std::vector<xkb_keysym_t> held;
      Wait wait;
    };

    // Every check that comes before an input; the window has the focus afterwards.
    std::expected<Admitted, idl::Error> admit(
        const idl::Id& id, int64_t rev, int64_t sentMs, const std::optional<uint32_t>& settleMs,
        std::string_view example
    );
    Keyboard* keyboard();
    AssistPointer& pointer();
    void moveTo(double lx, double ly);
    void hold(const std::vector<xkb_keysym_t>& modifiers);
    void release(const std::vector<xkb_keysym_t>& modifiers);

    void startDrag(Drag drag);
    static int onDragTick(void* data);
    void tickDrag();
    void endDrag(bool drop);

    void await(Wait wait, idl::Reply reply);
    static int onSettle(void* data);
    void settle();

    ProviderContext& m_context;
    std::unique_ptr<wlr_keyboard, KeyboardDeleter> m_keyboard;
    std::optional<Drag> m_drag;
    wl_event_source* m_dragTimer = nullptr;
    std::vector<Wait> m_waits;
    wl_event_source* m_timer = nullptr;
  };

} // namespace andromeda
