#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>

class SessionBus;

namespace sdbus {
  class IProxy;
}

// Quick Look through andromeda-preview (org.gnome.NautilusPreviewer2; docs/search.md §5). D-Bus activation starts
// the previewer on the first call. Calls are async; a failure is logged, not shown.
class QuickLookClient {
public:
  explicit QuickLookClient(SessionBus& bus);
  ~QuickLookClient();
  QuickLookClient(const QuickLookClient&) = delete;
  QuickLookClient& operator=(const QuickLookClient&) = delete;

  // `uri` is a file:// URI; `parentHandle` an xdg-foreign handle, or "" for an unparented preview. With `toggle`, a
  // repeat from this requester for the file currently shown closes it. Older previewers only support open here.
  // Returns true once sent. For selection replies, pass previous to require the exact predecessor request.
  bool show(const std::string& uri, const std::string& parentHandle, bool toggle);
  bool show(const std::string& uri, const std::string& parentHandle, bool toggle,
            std::uint32_t index, std::uint32_t total, std::uint64_t previous = 0);
  // Only close our current scoped request. Do not send a global Close to an older previewer.
  void close();
  void setOnClosed(std::function<void()> callback) { m_onClosed = std::move(callback); }
  // The preview's arrow keys: -1 for the previous item, 1 for the next.
  static constexpr std::int32_t selectionStep(std::int32_t direction) noexcept {
    switch (direction) {
    case 2: // GTK_DIR_UP
    case 4: // GTK_DIR_LEFT
      return -1;
    case 3: // GTK_DIR_DOWN
    case 5: // GTK_DIR_RIGHT
      return 1;
    default:
      return 0;
    }
  }
  // Pass a selection event's serial back as previous when opening its next item.
  void setOnSelection(std::function<void(std::int32_t direction, std::uint64_t serial)> onSelection);

private:
  sdbus::IProxy* proxy();

  void showLegacy(const std::string& uri, const std::string& parentHandle,
                  std::uint32_t index, std::uint32_t total, std::uint64_t request, const std::string& owner);
  void finish(std::uint64_t request);

  const std::uint64_t m_requester;
  std::uint64_t m_serial = 0;
  std::uint64_t m_activeRequest = 0;
  SessionBus& m_bus;
  std::unique_ptr<sdbus::IProxy> m_proxy;
  std::function<void(std::int32_t, std::uint64_t)> m_onSelection;
  std::function<void()> m_onClosed;
};
