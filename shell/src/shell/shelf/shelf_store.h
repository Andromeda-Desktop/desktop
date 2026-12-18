#pragma once
#include "core/files/directory_watcher.h"
#include "core/timer_manager.h"
#include "shell/shelf/held_files.h"
#include "wayland/drag_and_drop.h"
#include <map>

namespace shelf {
  class Store {
  public:
    using Notice = std::function<void(std::string, std::function<void()>)>;
    Store(Notice notice, std::function<void()> changed);
    ~Store();
    void start(DirectoryWatcher& dirs);
    void validate();
    void setLocked(bool locked);
    [[nodiscard]] bool enabled() const { return m_ready && !m_locked; }
    [[nodiscard]] const HeldFiles& files() const { return m_files; }
    void remember(std::string output, bool right, double position);
    [[nodiscard]] DragAndDrop::Receiver receiver(std::function<bool(float, float)> contains,
                                                 std::function<void(bool)> settled = {});
    void paste(std::string bytes);
    bool draggingOut = false;
    [[nodiscard]] bool canReceive() const { return enabled() && !draggingOut; }
    [[nodiscard]] const std::vector<std::string>& fan() const { return m_fan; }
    [[nodiscard]] std::uint64_t fanRevision() const { return m_fanRevision; }
    void remove(const std::vector<Id>& ids);
    void finish(Transfer& transfer, bool performed, bool finished, std::uint32_t action);
  private:
    void complete(Undo removed);
    void changed();
    void flush(std::function<void(bool)> done = {});
    void accept(std::string mime, std::string bytes, std::function<void(bool)> done,
                std::function<void()> fallback = {});
    void syncWatches();
    DirectoryWatcher* m_dirs = nullptr;
    std::map<std::filesystem::path, DirectoryWatcher::WatchId> m_watches;
    bool m_syncQueued = false;
    bool m_validating = false;
    bool m_validateAgain = false;
    HeldFiles m_files;
    void updateFan();
    std::vector<std::string> m_fan;
    std::vector<Id> m_faces;
    std::uint64_t m_fanRevision = 0;
    void scheduleExpiry();
    Timer m_expiry;
    bool m_purging = false;
    Timer m_save;
    Notice m_notice;
    std::function<void()> m_changed;
    bool m_ready = false;
    bool m_locked = false;
    bool m_dirty = false;
    std::uint64_t m_epoch = 0;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };
}
