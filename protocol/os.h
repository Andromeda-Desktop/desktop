#pragma once

#include <cstdio>
#include <ctime>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <optional>
#include <string_view>
#include <system_error>
#include <thread>

// The OS calls of the shared log and file writer (log.cpp, async_file_writer.cpp): os_posix.cpp, os_windows.cpp.
namespace andromeda::os {

  [[nodiscard]] long processId();
  [[nodiscard]] std::tm localTime(std::time_t time);

  // stderr takes a write now without blocking. Windows: always true, so a write blocks while a pipe on stderr is full.
  [[nodiscard]] bool stderrWritable();
  void writeStderr(std::string_view text);
  // stderr is the systemd journal stream ($JOURNAL_STREAM names its device and inode).
  [[nodiscard]] bool stderrIsJournal();
  // A TTY on stdout or stderr is pointed at dir/andromeda-stderr.log, or at the null device when dir is empty or
  // cannot hold it. Windows: nothing; a GUI process has no console.
  void redirectStdioIfTty(const std::filesystem::path& dir);
  // Starts fn on a thread with every signal blocked, so the main thread's signal handling keeps them.
  [[nodiscard]] std::thread startThreadSignalsBlocked(void (*fn)());
  // Runs the callbacks around fork(); Windows has no fork.
  void atFork(void (*prepare)(), void (*parent)(), void (*child)());

  // Binary, not inherited by child processes.
  [[nodiscard]] std::FILE* openAppend(const std::filesystem::path& path);
  // Forces what was flushed to the file onto the disk; blocks until the disk has it.
  void syncToDisk(std::FILE* file);
  // One directory; true when it exists afterwards. Windows ignores mode: the parent's ACL applies.
  [[nodiscard]] bool makeDirectory(const std::filesystem::path& dir, unsigned mode);
  // Forces an existing file, or on POSIX a directory's new names, onto the disk. True where the file system cannot
  // do that (some FUSE mounts): it promises nothing more. False when the disk did not take it.
  [[nodiscard]] bool syncPath(const std::filesystem::path& path);
  // andromeda::resolveWriteTarget (async_file_writer.h).
  [[nodiscard]] std::optional<std::filesystem::path> resolveTarget(const std::filesystem::path& path);
  // Copies the user.* attributes of one open file to another and, with accessList, its POSIX access list, after which
  // `to` has none that `from` lacks. False when one could not be read or set. Windows: nothing to copy.
  [[nodiscard]] bool copyAttributes(int from, int to, bool accessList);
  // Writes parts to temporary, held exclusively while open, then replaces path (never a link: see resolveTarget) with
  // it; removes it on failure. The other arguments are those of andromeda::ReplaceOptions; Windows ignores fileMode.
  // POSIX: rename(2) is atomic. Windows: MoveFileExW, for which Microsoft states no atomicity; it fails while another
  // handle holds path open without FILE_SHARE_DELETE, so readers of these files open with it.
  [[nodiscard]] bool writeAndReplace(const std::filesystem::path& temporary, const std::filesystem::path& path,
                                     std::initializer_list<std::string_view> parts, std::optional<unsigned> fileMode,
                                     bool synced, const std::function<bool(const std::filesystem::path&)>& mayReplace);
  // Atomically exchange two existing entries, retaining both. Never emulate with a series of renames.
  [[nodiscard]] bool exchangeExisting(const std::filesystem::path& a, const std::filesystem::path& b);
  // Removes a temporary that no writer holds.
  void removeIfUnheld(const std::filesystem::path& temporary);
  // Writes value to an existing file (a kernel attribute), never creating it. Empty on success, else the OS error
  // (errno on POSIX, GetLastError on Windows) of the open or the write.
  [[nodiscard]] std::error_code writeExisting(const std::filesystem::path& path, std::string_view value);

} // namespace andromeda::os
