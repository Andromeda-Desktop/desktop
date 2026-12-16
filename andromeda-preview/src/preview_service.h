#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>

namespace preview {

  // org.gnome.NautilusPreviewer2 on /org/gnome/NautilusPreviewer (the GNOME Sushi interface), so the space bar
  // in Nautilus, our apps and the launcher all open the same preview (docs/search.md §5).
  class PreviewService {
  public:
    struct Handlers {
      std::function<std::string(const std::string& uri)> localPath;
      std::function<void(const std::string& path, const std::string& windowHandle, bool closeIfShown,
                         std::uint32_t index, std::uint32_t total)> showFile;
      std::function<void()> close;
    };

    PreviewService(sdbus::IConnection& connection, Handlers handlers);
    ~PreviewService();
    PreviewService(const PreviewService&) = delete;
    PreviewService& operator=(const PreviewService&) = delete;

    // Owns org.gnome.NautilusPreviewer; false when another previewer holds it.
    bool start();

    // Arrow keys in the preview: the caller moves its selection and calls ShowFile again.
    void emitSelectionEvent(std::int32_t direction);
    void emitClosed();

  private:
    // Bus sender is authoritative. New clients supply per-instance and per-show numbers so two windows or
    // two parentless surfaces sharing one connection cannot receive each other's events.
    struct Request {
      std::string sender;
      std::string legacyHandle; // legacy clients have no other per-window identifier
      std::uint64_t requester = 0; // zero denotes a legacy call
      std::uint64_t serial = 0;

      [[nodiscard]] bool sameRequester(const Request& other) const noexcept;
    };

    [[nodiscard]] std::string sender() const;
    void show(Request request, const std::string& uri, const std::string& handle, bool toggle,
              std::uint32_t index, std::uint32_t total, std::uint64_t previous = 0);
    void close(std::uint64_t requester, std::uint64_t serial);
    void notifyClosed(const Request& request);

    std::optional<Request> m_active;
    sdbus::IConnection& m_connection;
    Handlers m_handlers;
    std::unique_ptr<sdbus::IObject> m_object;
  };

  // Keyboard directions for SelectionEvent (GtkDirectionType values, as Sushi sends them).
  namespace direction {
    inline constexpr std::int32_t Up = 2;
    inline constexpr std::int32_t Down = 3;
    inline constexpr std::int32_t Left = 4;
    inline constexpr std::int32_t Right = 5;
  } // namespace direction

} // namespace preview
