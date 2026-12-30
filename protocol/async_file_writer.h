#pragma once

#include <filesystem>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>

namespace andromeda {

  // Writes `text` to `path`; false when the write failed.
  using WriteFn = std::function<bool(const std::filesystem::path& path, const std::string& text)>;
  // Gets the result of a write or file operation, on the main loop.
  using WriteDone = std::function<void(bool ok)>;
  // Runs a closure on the process's main loop; callable from any thread.
  using MainLoopPoster = std::function<void(std::function<void()>)>;

  // Set once per process before any write with a `done`; a write with a `done` and no poster is a programming error.
  void setFileWriteDonePoster(MainLoopPoster poster);

  // Replaces `path` whole on a background thread, so a slow disk never stalls the main thread: an empty `write`
  // keeps the default (writeFileReplacing); a caller passes its own for permissions or a check. Writes keep
  // their order; a newer write to the same path replaces a pending one, with its `write`, and the replaced write's
  // `done` gets the newer write's result. Pending writes finish at exit. The default writer removes temporary files
  // that dead processes left in the directory, once per directory and process.
  void writeFileAsync(std::filesystem::path path, std::string text, WriteFn write = {}, WriteDone done = {});

  // The long form of writeFileReplacing.
  struct ReplaceOptions {
    // The file gets this mode; without one an existing file keeps its own and a new one gets 0666 less the umask.
    std::optional<unsigned> fileMode = std::nullopt;
    // For missing folders, less the umask.
    unsigned dirMode = 0777;
    // For text that is nowhere else: on the disk before it replaces the old file, a new name before the call returns.
    // Costs a disk flush, so never on a loop thread.
    bool synced = false;
    // Asked with the resolved target just before the rename; false leaves the old file.
    std::function<bool(const std::filesystem::path& target)> mayReplace = {};
  };

  // The default write: a temporary file in the same directory, then rename; a failure leaves the old file whole.
  // A symbolic link stays and its target is written. An existing regular file of the same owner hands on its group,
  // its user.* attributes and, without a mode, its access list; the write fails when one of them cannot be kept.
  // A WriteFn for private files passes 0600 and 0700.
  bool writeFileReplacing(
      const std::filesystem::path& path, std::string_view text, std::optional<unsigned> fileMode = std::nullopt,
      unsigned dirMode = 0777, bool synced = false
  );
  // The same, for a file written from several buffers in order (a header and a payload) without joining them.
  bool writeFileReplacing(
      const std::filesystem::path& path, std::initializer_list<std::string_view> parts,
      std::optional<unsigned> fileMode = std::nullopt, unsigned dirMode = 0777, bool synced = false
  );
  bool writeFileReplacing(const std::filesystem::path& path, std::string_view text, const ReplaceOptions& options);
  bool writeFileReplacing(
      const std::filesystem::path& path, std::initializer_list<std::string_view> parts, const ReplaceOptions& options
  );

  // Where a write to `path` lands: the end of its symbolic links, which need not exist. nullopt for an empty path, a
  // loop of links or a link that cannot be followed. Windows: `path` itself.
  [[nodiscard]] std::optional<std::filesystem::path> resolveWriteTarget(const std::filesystem::path& path);

  // A file that holds a program's state. What is on the disk and cannot be used is never written over: a damaged file
  // gets the name <name>.broken (.broken-2 and on) before a new one takes its place, and after a read error, or when
  // it was never read, nothing replaces it. Copies share what was found, so a write that waits carries it too. Only
  // write() waits for another write; every other call returns while one is on its way to the disk.
  class StateFile {
  public:
    StateFile() = default; // of no file: nothing is written
    explicit StateFile(std::filesystem::path path);

    [[nodiscard]] const std::filesystem::path& path() const;
    // The file's bytes; nullopt when there is no file, or when it cannot be read or is longer than maxBytes (logged).
    [[nodiscard]] std::optional<std::string> read(std::size_t maxBytes = std::numeric_limits<std::size_t>::max()) const;
    // What was read is not all it should be: not this kind of file, of an unknown version, or with a bad entry.
    void damaged(std::string_view why) const;
    // The caller holds all there was: read and not found damaged, or no file.
    [[nodiscard]] bool whole() const;
    [[nodiscard]] bool unreadable() const;
    // The person cleared the store: no copy of its old text stays (.broken and the older .bad), and a damaged file is
    // replaced without being kept. The copies go on the background writer, after the writes before this call; the
    // caller writes the cleared state.
    void removeCopies() const;

    // Runs `replace`, which puts a new file at path() by a rename, once a damaged one has its other name. False when
    // nothing was written; `replace` does not run when the old file has to stay as it is.
    bool write(const std::function<bool()>& replace) const;
    // writeFileReplacing in that order.
    bool write(std::string_view text, const ReplaceOptions& options = {}) const;
    // The same on the background writer.
    void writeAsync(std::string text, ReplaceOptions options = {}, WriteDone done = {}) const;

  private:
    struct Shared;
    std::shared_ptr<Shared> m_shared;
  };

  // Atomic swap for conditional saves. The caller owns and verifies the displaced file before cleanup.
  // A missing destination, a cross-directory operation or an unsupported backend never replaces anything.
  [[nodiscard]] bool exchangeExistingFiles(const std::filesystem::path& staged, const std::filesystem::path& destination);

  // Waits until a file's bytes, or a directory's new names, are on the disk; true where the file system cannot sync.
  // For a save that then removes the only other copy.
  [[nodiscard]] bool syncPublishedPath(const std::filesystem::path& path);

  // Writes `value` to a kernel attribute file (sysfs, cgroupfs) in place: no create, no truncate, no temporary file.
  // These files live in memory, so the write never waits on a disk. Empty on success, else the OS error (errno on POSIX).
  [[nodiscard]] std::error_code writeKernelAttribute(const std::filesystem::path& path, std::string_view value);

  // Marks the calling thread as a running main loop while it lives; a loop's run function holds one. A synchronous
  // disk write on a marked thread stalls every frame and event behind it.
  class LoopThreadScope {
  public:
    LoopThreadScope() noexcept;
    ~LoopThreadScope();
    LoopThreadScope(const LoopThreadScope&) = delete;
    LoopThreadScope& operator=(const LoopThreadScope&) = delete;
  };

  // Every synchronous write owner calls this before it writes `path`: a write on a running loop thread to a directory
  // that is not tmpfs is logged once per path and counted.
  void noteBlockingWrite(const std::filesystem::path& path);
  // Writes noteBlockingWrite counted in this process.
  [[nodiscard]] std::uint64_t blockingLoopWrites() noexcept;

  // Runs `op` on the same background thread, after every write and operation posted before it; it is never replaced
  // or merged. For file work that is not one whole-file replace (a download streamed in pieces, a rename).
  void runFileOpAsync(std::function<bool()> op, WriteDone done = {});

  // The text a queued or running writeFileAsync will leave at `path`, or nullopt when none is pending: a reader that
  // must see its own write reads this before the disk.
  [[nodiscard]] std::optional<std::string> pendingFileText(const std::filesystem::path& path);

  // The WriteFn of text that is nowhere else: writeFileReplacing with `synced`.
  bool writeSynced(const std::filesystem::path& path, const std::string& text);

  // Defined by each binary's platform layer (andromeda-ui core/sys, the compositor's core/log_wlr.cpp).
  namespace file_writer_platform {
    // Runs first on the writer thread: name it, give it the crash handler's stack.
    void writerThreadStarted();
    // The nearest existing directory of `path` is in memory (tmpfs): its writes never wait on a disk.
    [[nodiscard]] bool inMemory(const std::filesystem::path& path);
  } // namespace file_writer_platform

} // namespace andromeda
