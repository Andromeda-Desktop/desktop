#pragma once

#include "compositors/screencopy_capture.h"
#include "markup/markup_wire.h"

#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

class SessionBus;
namespace sdbus {
  class IProxy;
} // namespace sdbus

namespace capture {

  // Asks for the mark-up window, an app of its own that the bus starts: one picture goes in, one comes back.
  class MarkupClient {
  public:
    struct Edited {
      markup_wire::How how = markup_wire::How::Cancelled;
      ScreencopyImage image; // empty when cancelled
    };
    struct Job {
      ScreencopyImage image;
      std::string title;            // what the picture shows; the window names it when empty
      std::filesystem::path folder; // where the earlier pictures are
      bool onDisk = false;          // the picture is a file already
    };
    // The error comes with the picture that was to be marked, so that it isn't lost.
    struct Failed {
      std::string reason;
      // The window may have been open: something may have been hidden in the picture since, so it must not be delivered
      // as it was.
      bool opened = true;
      ScreencopyImage image;
    };
    using Done = std::function<void(std::expected<Edited, Failed>)>;

    explicit MarkupClient(SessionBus& bus);
    ~MarkupClient();
    MarkupClient(const MarkupClient&) = delete;
    MarkupClient& operator=(const MarkupClient&) = delete;

    // `done` runs on the main loop, after as long as the window is open. It never runs once this object is gone.
    void edit(Job job, Done done);

  private:
    std::unique_ptr<sdbus::IProxy> m_proxy;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace capture
