#pragma once

#include "core/files/directory_watcher.h"
#include "core/timer_manager.h"
#include "shell/panel/panel.h"
#include "shell/setup/setup_client.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace setup {

  // "Keep this setup?": shown while the setup in use is not yet kept. The helper's own timer undoes a timed one; the
  // shell only counts down to it.
  class KeepPrompt {
  public:
    struct Host {
      std::function<void()> open;
      std::function<void()> close;
      std::function<void()> refresh;
      std::function<bool()> isOpen;
      std::function<void(StepList)> kept; // with what now runs
      std::function<void(bool kept)> settled; // undone, or answered elsewhere: kept or undone
      // The words the prompt shows.
      std::function<std::string(const Entry&)> title;
      std::function<std::string(const Entry&, long seconds)> text;
      std::function<std::string(const Error&)> error;
    };

    KeepPrompt(DirectoryWatcher& dirs, Host host);
    ~KeepPrompt();
    KeepPrompt(const KeepPrompt&) = delete;
    KeepPrompt& operator=(const KeepPrompt&) = delete;

    // At start and on every config reload: asks the helper again when the current setup's link has changed.
    void sync();
    // The dialog, registered once; this prompt outlives it.
    [[nodiscard]] std::unique_ptr<Panel> makePanel();

    [[nodiscard]] std::string title() const;
    [[nodiscard]] std::string text() const;
    [[nodiscard]] bool busy() const noexcept { return m_busy; }
    void keep();
    void undo();

  private:
    void ask();
    void listed(const Result<std::vector<Entry>>& entries);
    void show(const Entry& entry);
    void hide();
    void watch(const Entry& entry);
    void unwatch();
    void tick();
    void retry();
    void answered(const Result<void>& result);
    [[nodiscard]] long secondsLeft() const;

    DirectoryWatcher& m_dirs;
    Host m_host;
    Client m_client;
    std::filesystem::path m_link; // where `current` pointed at the last sync
    std::optional<Entry> m_entry; // the setup the dialog asks about
    std::optional<DirectoryWatcher::WatchId> m_watch; // its folder: it can be answered elsewhere
    std::string m_error;
    bool m_busy = false;
    int m_tries = 0;
    Timer m_tick;
    Timer m_retry;
  };

} // namespace setup
