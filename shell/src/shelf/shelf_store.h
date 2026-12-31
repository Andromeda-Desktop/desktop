#pragma once
#include "core/files/directory_watcher.h"
#include "core/timer_manager.h"
#include "shelf/held_files.h"
#include "wayland/drag_and_drop.h"
#include <map>
#include <set>

namespace shelf {
  class Store {
  public:
    // On the main thread: what happened, the file it is about (Unpinned only) and what Undo does, if it can be undone.
    using Notice = std::function<void(Reason, std::string name, std::function<void()> undo)>;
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
    void paste(std::string mime, std::string bytes);
    // The receiver's types, best first; also what a clipboard paste reads.
    [[nodiscard]] static const std::vector<std::string>& acceptedTypes();
    // What a held path is and the facts its card shows; File with no facts until the first pass over it finishes.
    [[nodiscard]] const Detail& detail(const std::filesystem::path& path) const;
    [[nodiscard]] Payload payload(const std::vector<Id>& ids) const;
    // Drags ids out of origin; settled runs once the drop is over and the held items reflect it.
    // ids are the held items it carries (none for a listing file), payload what it offers.
    bool dragOut(DragAndDrop& dnd, wl_surface* origin, std::uint32_t serial, std::vector<Id> ids, Payload payload,
                 wl_surface* icon, std::function<void()> settled);
    // A seat drag event; true when it belongs to the drag out.
    bool outgoing(std::uint32_t id, bool own, bool ended, bool dropped, bool alt);
    [[nodiscard]] bool draggingOut() const { return m_out != nullptr; }
    [[nodiscard]] bool canReceive() const { return enabled() && !draggingOut(); }
    [[nodiscard]] const std::vector<std::string>& fan() const { return m_fan; }
    [[nodiscard]] std::uint64_t fanRevision() const { return m_fanRevision; }
    void remove(const std::vector<Id>& ids);
    // Removes every item, and no copy of an older manifest stays.
    void clear();
  private:
    std::shared_ptr<Transfer> m_out;
    void complete(Undo removed);
    void changed();
    void flush(std::function<void(bool)> done = {});
    void accept(std::string mime, std::string bytes, std::function<void(bool)> done,
                std::function<void()> fallback = {});
    void syncWatches();
    void describeHeld();
    struct Import;
    void importPieces(std::string mime, std::string bytes, std::shared_ptr<Import> result,
                      std::function<void(bool)> finish);
    std::map<std::filesystem::path, Detail> m_details;
    std::set<std::filesystem::path> m_describing;
    std::set<std::filesystem::path> m_away; // held files whose drive was not mounted at the last look
    std::shared_ptr<bool> m_drop;
    DirectoryWatcher* m_dirs = nullptr;
    std::map<std::filesystem::path, DirectoryWatcher::WatchId> m_watches;
    bool m_syncQueued = false;
    bool m_validating = false;
    bool m_validateAgain = false;
    andromeda::StateFile m_file;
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
