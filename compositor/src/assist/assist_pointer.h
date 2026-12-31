#pragma once

#include <cstdint>
#include <memory>

struct wlr_pointer;

namespace andromeda {

  struct PolicyContext;

  // The compositor's own pointer, for mouse keys, hover to click and an agent on its own desktop; the cursor treats it
  // as hardware.
  class AssistPointer {
  public:
    explicit AssistPointer(const PolicyContext& context);
    ~AssistPointer();

    AssistPointer(const AssistPointer&) = delete;
    AssistPointer& operator=(const AssistPointer&) = delete;

    void move(double dx, double dy);
    void button(uint32_t button, bool pressed);
    // Wheel notches; positive goes down or right.
    void wheel(bool vertical, int notches);
    // The device is made at the first move or button and leaves the seat here. Not from its own events: wlroots
    // cannot finish a pointer that is emitting.
    void remove();

  private:
    struct Deleter {
      void operator()(wlr_pointer* pointer) const;
    };

    wlr_pointer& device();

    const PolicyContext& m_context;
    std::unique_ptr<wlr_pointer, Deleter> m_pointer;
  };

} // namespace andromeda
