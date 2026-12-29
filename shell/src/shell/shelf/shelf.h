#pragma once

#include "shell/shelf/shelf_edge.h"
#include "shelf/shelf_store.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>

class ToastOverlay;

namespace shelf {
  // The Shelf with or without its panel: the held files, the drop surface at the screen edge and the dock's stacks.
  class Shelf {
  public:
    // What the panel hears while it exists.
    struct Listener {
      std::function<void()> changed;
      std::function<void()> locked;
    };
    Shelf(ShellWaylandConnection&, ConfigService&, RenderContext&, DockHooks, ToastOverlay&);
    void start(DirectoryWatcher&);
    // Lets go of the dock and the drags, while they are still there.
    void stop();
    void lock(bool);
    [[nodiscard]] Store& store() noexcept { return m_store; }
    void setListener(Listener listener) { m_listener = std::move(listener); }
    // Runs after the held files changed.
    void setChangedCallback(std::function<void()> callback) { m_onChanged = std::move(callback); }
    bool pointer(const PointerEvent& event) { return m_edge.pointer(event); }
    void syncEdge() { m_edge.sync(); }
    // The Shelf's toasts: a result, something that did not work, and the undo of what the last removal notice offers.
    void say(std::string text);
    void warn(std::string text);
    bool undo();

  private:
    void changed();
    void onDrag(const ShellWaylandConnection::ShelfDrag&);

    ShellWaylandConnection& m_wayland;
    DockHooks m_dock;
    ToastOverlay& m_toast;
    std::uint64_t m_undoReceipt = 0;
    std::function<void()> m_onChanged;
    Listener m_listener;
    Store m_store;
    Edge m_edge;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };
}
