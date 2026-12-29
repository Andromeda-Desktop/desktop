#pragma once

#include <cstdint>
#include <optional>

struct wl_event_loop;
struct wl_event_source;

namespace andromeda {

  // Decides when a client's own maximize requests count. Saved client state often asks for maximize while the window
  // opens; layout policy owns that transition, so requests count only once the client has seen the opening layout.
  class ClientMaximizeGate {
  public:
    ClientMaximizeGate() = default;
    ~ClientMaximizeGate() { reset(); }
    ClientMaximizeGate(const ClientMaximizeGate&) = delete;
    ClientMaximizeGate& operator=(const ClientMaximizeGate&) = delete;

    // At map: open at once when the restored maximize is honored, else after `onDispatched` runs. False when the idle
    // source could not be added; the gate is then open.
    bool begin(bool honorRestored, bool requested, wl_event_loop* loop, void (*onDispatched)(void*), void* data);
    // The map dispatch is over. A configure still on its way keeps the gate closed until the client answers `serial`.
    void dispatched(std::optional<uint32_t> serial);
    // At every root commit. The first one behind an open gate settles the restore sequence.
    template <class Settled> void committed(const Settled& settled) {
      if (m_step == Step::AwaitAck && settled(m_serial)) {
        m_step = Step::Open;
      }
      if (m_step == Step::Open) {
        m_restoreHeld = false;
      }
    }
    void reset();

    [[nodiscard]] bool open() const { return m_step == Step::Open; }
    // The client's restored maximize, which is dropped once instead of followed.
    [[nodiscard]] bool restoreHeld() const { return m_restoreHeld; }
    void holdRestore() { m_restoreHeld = true; }
    void dropRestore() { m_restoreHeld = false; }

  private:
    enum class Step : uint8_t { Closed, AwaitDispatch, AwaitAck, Open };

    void removeIdle();

    Step m_step = Step::Closed;
    bool m_restoreHeld = false;
    uint32_t m_serial = 0;
    wl_event_source* m_idle = nullptr;
  };

} // namespace andromeda
