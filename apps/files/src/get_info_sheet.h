#pragma once

#include "permission_change_feedback.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <variant>
#include <vector>

class FileOpsClient;
class Label;
class Node;

// Get Info sheet (mockup files-v2-live.html §11): General (kind, size counted live on a worker, where, dates, Open
// With), Permissions in plain words (written through FileOps1.SetPermissions, with undo), and SHA-256 / MD5 on demand
// (FileOps1.Checksum, cancellable). Several items: one summary with shared values or "Mixed"; a change applies to all.
class GetInfoSheet : public std::enable_shared_from_this<GetInfoSheet> {
public:
  GetInfoSheet(std::vector<std::filesystem::path> items, FileOpsClient* ops, std::function<void()> close,
               std::function<void()> rebuild, std::function<void()> invalidate);
  ~GetInfoSheet();
  GetInfoSheet(const GetInfoSheet&) = delete;
  GetInfoSheet& operator=(const GetInfoSheet&) = delete;

  [[nodiscard]] std::unique_ptr<Node> build(float scale);
  // Restore copies a previous version back into the file's folder; the host runs it as a job (conflict sheet).
  void setRestore(std::function<void(const std::filesystem::path& version, const std::filesystem::path& folder)> restore) {
    m_restore = std::move(restore);
  }
  void setOpen(std::function<void(const std::filesystem::path& version)> open) { m_open = std::move(open); }
  // Opens the Always Open With rows for `file` at a scene point; `changed` runs when a pick changed the default app.
  // Set: a single file shows "Opens with" as a pop-up button.
  using OpenWithMenu = std::function<void(const std::filesystem::path& file, float sceneX, float sceneY,
                                           std::function<void()> changed)>;
  void setOpenWithMenu(OpenWithMenu menu) { m_openWithMenu = std::move(menu); }

  // A permission or owner change: FileOps1 makes it, else (another user's items, a new owner) the root helper.
  struct ModeChange {
    std::uint32_t mode = 0;
    std::uint32_t mask = 0;
  };
  struct OwnerChange {
    std::optional<std::uint32_t> uid;
    std::optional<std::uint32_t> gid;
  };
  struct AdminChange {
    std::vector<std::filesystem::path> paths;
    std::variant<ModeChange, OwnerChange> what;
    bool recursive = false;
  };
  // Set in an administrator tab: every change goes here, not to FileOps1. done gets the error, empty on success.
  using AdminSink = std::function<void(const AdminChange&, std::function<void(const std::string& error)> done)>;
  void setAdmin(AdminSink admin) { m_adminSink = std::move(admin); }
  // The sheet left the window. It lives on until every chosen change is made, and reports a failure through `report`.
  void dismissed();
  void setReport(std::function<void(const std::string& error)> report) { m_report = std::move(report); }

  // Previous Versions (FB-INFO): the file in btrfs snapshots (snapper layout <dir>/.snapshots/<n>/snapshot/<rel>,
  // looked up in each ancestor on the same device), newest first, only versions that differ from the file.
  struct Version {
    std::filesystem::path path;
    std::int64_t modifiedNs = 0;
    std::uint64_t size = 0;
  };
  [[nodiscard]] static std::vector<Version> previousVersions(const std::filesystem::path& file);

private:
  struct Item {
    std::filesystem::path path;
    std::uint32_t mode = 0;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    bool isDir = false;
    bool isRegular = false;
    std::uint64_t size = 0;
    std::int64_t createdNs = 0; // 0 when the file system has no birth time
    std::int64_t modifiedNs = 0;
    std::int64_t openedNs = 0;
  };
  struct Sum {
    // Cancelling: the user cancelled; the job is cancelled as soon as its path is known.
    enum class State : std::uint8_t { Idle, Running, Cancelling, Done, Failed };
    State state = State::Idle;
    std::string job;
    std::string hex;
    std::string error;
  };

  void load();
  void stopReading();
  void startCount();
  void updateSize();
  [[nodiscard]] std::string sizeText() const;
  void runChecksum(Sum& sum, const char* algorithm);
  [[nodiscard]] std::unique_ptr<Node> buildGeneral(float s);
  [[nodiscard]] std::unique_ptr<Node> buildPermissions(float s);
  [[nodiscard]] std::unique_ptr<Node> buildChecksums(float s);
  [[nodiscard]] std::unique_ptr<Node> buildVersions(float s);
  void later(std::function<void()> fn);
  // Applies the choice now, or after the running edit: never two edits at once.
  void choose(PermissionControl control, std::uint32_t value, bool recursive);
  void run(const PermissionChoice& choice, bool following);
  [[nodiscard]] std::vector<AdminChange>
  changesFor(const PermissionChoice& choice, const std::vector<Item>& items) const;
  // The items as they will be once every chosen change is made: what the controls show.
  [[nodiscard]] std::vector<Item> wantedItems() const;
  void changeFinished(std::size_t group, std::string error, bool denied, bool changed);
  void changeAsAdmin(std::size_t group);
  void settle();
  void advance();

  std::vector<Item> m_items;
  FileOpsClient* m_ops;
  std::function<void()> m_close;
  std::function<void()> m_rebuild;
  std::function<void()> m_invalidate;
  std::vector<AdminChange> m_changes;
  PermissionChangeFeedback m_permissionFeedback;
  std::function<void(const std::filesystem::path&, const std::filesystem::path&)> m_restore;
  std::function<void(const std::filesystem::path&)> m_open;
  OpenWithMenu m_openWithMenu;
  AdminSink m_adminSink;
  std::function<void(const std::string&)> m_report;
  std::shared_ptr<GetInfoSheet> m_self; // set while a chosen change is not made yet
  bool m_dismissed = false;
  std::vector<Version> m_versions;
  Sum m_sha;
  Sum m_md5;
  std::string m_compare;

  // Folder walk, updated from the worker.
  // The folder walk's tally. The walk runs detached (a hung mount must not block closing the sheet) and owns a share.
  struct Count {
    std::atomic<std::uint64_t> bytes{0};
    std::atomic<std::uint64_t> items{0};
    std::atomic<bool> done{false};
    std::atomic<bool> posted{false};
    std::atomic<bool> stop{false};
  };
  std::shared_ptr<Count> m_count = std::make_shared<Count>();
  Label* m_size = nullptr;
  Label* m_compareResult = nullptr;
  void updateCompare();
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
