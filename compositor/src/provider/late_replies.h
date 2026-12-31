#pragma once

#include "compositor_actions.h"
#include "shell_link/shared_buffer.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct wl_event_source;

namespace andromeda {

  struct ModelContext;
  class View;

  // Holds window.changes calls until their window changed and went quiet, or their time is over. It wakes only for a
  // change of such a window and for the end of a wait.
  class ChangeWaits {
  public:
    explicit ChangeWaits(const ModelContext& model) : m_model(model) {}
    ~ChangeWaits();
    ChangeWaits(const ChangeWaits&) = delete;
    ChangeWaits& operator=(const ChangeWaits&) = delete;

    void add(const View& view, uint64_t since, uint32_t waitMs, idl::Reply reply);
    // `view` changed, or can no longer be observed.
    void windowChanged(const View& view);

  private:
    struct Wait {
      std::string window; // ext-foreign-toplevel identifier
      uint64_t since = 0;
      uint64_t deadlineMs = 0;
      idl::Reply reply;
    };

    static int onTimer(void* data);
    // Answers the waits that are over and sets the timer for the next.
    void settle();

    const ModelContext& m_model;
    std::vector<Wait> m_waits;
    wl_event_source* m_timer = nullptr;
  };

  // Draws windows into files for window.capture. The reader removes a file; one that nobody took goes after a while.
  class WindowPictures {
  public:
    explicit WindowPictures(const ModelContext& model);
    ~WindowPictures();
    WindowPictures(const WindowPictures&) = delete;
    WindowPictures& operator=(const WindowPictures&) = delete;

    void take(View& view, uint64_t since, idl::Reply reply);

  private:
    struct Job;
    struct Handed {
      std::string path;
      uint64_t expiresMs = 0;
    };

    static void onCopied(void* data, bool ok);
    static int onExpiry(void* data);
    static void dropFinished(void* data);
    void expire();

    const ModelContext& m_model;
    std::vector<std::unique_ptr<Job>> m_jobs;
    std::vector<Handed> m_handed;
    wl_event_source* m_expiry = nullptr;
    wl_event_source* m_finishedIdle = nullptr;
  };

  // The window's changes since `since`, or why it cannot be observed now.
  [[nodiscard]] std::expected<idl::WindowChanges, idl::Error>
  observeWindow(const ModelContext& model, View& view, uint64_t since, std::string_view example);

} // namespace andromeda
