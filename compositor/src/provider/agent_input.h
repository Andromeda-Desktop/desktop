#pragma once

#include "compositor_actions.h"

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>
#include <xkbcommon/xkbcommon.h>

struct wl_event_source;
struct wlr_keyboard;

namespace andromeda {

  class AgentFocus;
  class AssistPointer;
  class Keyboard;
  class ProviderContext;
  class View;

  // The pointer and keyboard of an agent. On its own desktop they are the seat's; in the user's windows they are an
  // AgentFocus, beside the seat's. A call names a window and the look its places come from; it is refused when those
  // places no longer hold. Every key and button that a call presses is released by that same call, so nothing stays
  // down when the agent goes away.
  class AgentInput {
  public:
    explicit AgentInput(ProviderContext& context) : m_context(context) {}
    ~AgentInput();
    AgentInput(const AgentInput&) = delete;
    AgentInput& operator=(const AgentInput&) = delete;

    void point(const idl::window_point::Args& args, idl::Reply reply);
    void type(const idl::window_type::Args& args, idl::Reply reply);
    void press(const idl::window_press::Args& args, idl::Reply reply);
    // The agent works in the user's windows no more: what it does is let go, and calls it sent before are dropped.
    void stop();
    // The same for one agent; another agent's work goes on.
    void release(std::string_view agent);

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
      pid_t app = 0;                    // only its windows count; 0 for all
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
      bool later = false; // X11 moves its focus first: the call has to run again
    };

    struct Drag {
      double fromX = 0; // in the layout on the agent's own desktop, in the window elsewhere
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
        const std::optional<std::string>& agent, bool typing, std::string_view example
    );
    // The focus of an agent in the user's windows; null on its own desktop.
    [[nodiscard]] AgentFocus* focus() const;
    [[nodiscard]] std::vector<idl::Window> windowsOf(pid_t app);
    void runLater(std::function<void()> call, idl::Reply reply);
    static int onLater(void* data);
    Keyboard* keyboard();
    AssistPointer& pointer();
    void moveTo(double lx, double ly);

    void hold(const std::vector<xkb_keysym_t>& modifiers);
    void release(const std::vector<xkb_keysym_t>& modifiers);
    void button(uint32_t button, bool pressed);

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
    struct Later {
      std::function<void()> call;
      idl::Reply reply; // to refuse it
    };
    std::optional<Later> m_later;
    wl_event_source* m_laterTimer = nullptr;
    uint64_t m_stoppedMs = 0; // CLOCK_BOOTTIME
    std::vector<Wait> m_waits;
    wl_event_source* m_timer = nullptr;
  };

} // namespace andromeda
