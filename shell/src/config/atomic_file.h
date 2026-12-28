#pragma once

#include "protocols/async_file_writer.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

struct AtomicWriteTarget {
  std::filesystem::path path;
  bool throughSymlink = false;
};

[[nodiscard]] std::optional<AtomicWriteTarget> resolveAtomicWriteTarget(const std::filesystem::path& path);
// Durable fsyncs the file and its directory, so a crash keeps the old or the new content; it blocks on disk, so
// only worker-thread callers use it.
enum class AtomicWrite : bool { Fast, Durable };

[[nodiscard]] bool writeTextFileAtomic(
    const std::filesystem::path& path, std::string_view content,
    std::optional<std::filesystem::perms> mode = std::nullopt, AtomicWrite durability = AtomicWrite::Fast
);

// writeTextFileAtomic on the shared background writer (protocols/async_file_writer.h): the caller never waits on the
// disk and pendingFileText(path) shows the content until it lands. `done` gets the result on the main loop.
void writeTextFileAtomicAsync(
    std::filesystem::path path, std::string content, std::optional<std::filesystem::perms> mode = std::nullopt,
    andromeda::WriteDone done = {}
);

// A file that other programs edit too: what this process last saw in it, shared with the background writer.
class GuardedFile {
public:
  // Refused: the file held something else, so it was left as it is.
  enum class Write : std::uint8_t { Written, Failed, Refused };
  struct State {
    std::optional<std::string> text; // nullopt while there is no file
    // The newest text of a refused write; empty once a write landed or a read took the file over.
    std::optional<std::string> refused;
  };

  // The main thread read `text` from the file with no write of it queued. Returns what stood until now.
  State seen(std::optional<std::string> text);
  [[nodiscard]] std::optional<std::string> held() const;
  [[nodiscard]] bool refused() const;

private:
  friend void writeTextFileUnlessChangedAsync(
      std::shared_ptr<GuardedFile> file, std::filesystem::path path, std::string content,
      std::function<void(Write)> done
  );
  [[nodiscard]] Write replace(const std::filesystem::path& path, std::string_view content);

  mutable std::mutex m_mutex;
  State m_state;
};

// writeTextFileAtomicAsync that replaces the file only while it holds what `file` last saw, or already `content`,
// checked just before the rename. `done` gets the result on the main loop, but not for a write that a newer one
// replaced in the queue.
void writeTextFileUnlessChangedAsync(
    std::shared_ptr<GuardedFile> file, std::filesystem::path path, std::string content,
    std::function<void(GuardedFile::Write)> done
);
