#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <wayland-server-core.h>

struct wlr_data_source;

namespace andromeda {

  // Reads everything a client offers on a clipboard into a source of the compositor's own, so the client can stop
  // owning it without the contents being lost.
  class SelectionCopy {
  public:
    // The copy, which the callee owns; null when the source went away, was too large or too slow, or gave nothing.
    using Done = std::function<void(wlr_data_source* copy)>;

    explicit SelectionCopy(wl_display* display);
    ~SelectionCopy();
    SelectionCopy(const SelectionCopy&) = delete;
    SelectionCopy& operator=(const SelectionCopy&) = delete;

    // `source` stays whose it is. A copy that is still under way is dropped.
    void start(wlr_data_source* source, int timeoutMs, Done done);
    // Drops it without a call to `done`.
    void cancel();
    // What is being read now.
    [[nodiscard]] const wlr_data_source* source() const { return m_source; }

  private:
    struct Part;
    struct Writers;
    struct Memory;

    static void onSourceDestroy(wl_listener* listener, void* data);
    static int onReadable(int fd, uint32_t mask, void* data);
    static int onTimeout(void* data);
    void finish(bool whole);

    wl_display* m_display;
    std::shared_ptr<Writers> m_writers; // shared with the copies, which may outlive this
    wlr_data_source* m_source = nullptr;
    wl_listener m_sourceDestroy{};
    wl_event_source* m_timer = nullptr;
    std::vector<std::unique_ptr<Part>> m_parts;
    size_t m_size = 0;
    Done m_done;
  };

} // namespace andromeda
