#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>

namespace pdfSave {
  struct Identity {
    std::uint64_t device = 0;
    std::uint64_t inode = 0;
    bool operator==(const Identity&) const = default;
  };

  struct Revision {
    Identity object;
    std::int64_t size = 0;
    std::int64_t modifiedSeconds = 0;
    long modifiedNsec = 0;
    std::int64_t changedSeconds = 0;
    long changedNsec = 0;
    bool operator==(const Revision&) const = default;
  };

  // Captured by the picker. Print only writes create-only targets; regular Save can prompt for an existing revision.
  struct Target {
    std::filesystem::path path;
    Identity directory;
    std::optional<Revision> replace;
    bool operator==(const Target&) const = default;
  };

  enum class Result { Saved, Cancelled, Changed, Failed };

  // An explicit Close or shutdown can cancel up to the moment that the worker claims publication.
  class CommitGate {
  public:
    bool cancel() noexcept;
    [[nodiscard]] bool cancelled() const noexcept;
    [[nodiscard]] bool beginCommit() noexcept;

  private:
    enum class Stage { Staging, Cancelled, Committing };
    std::atomic<Stage> m_stage{Stage::Staging};
  };

  // An endless traverse, inaccessible parent, or nonregular target is not an absent file.
  [[nodiscard]] std::optional<Target> inspectTarget(const std::filesystem::path& path);
  // Reads from offset zero without modifying the input fd's position or taking ownership of it.
  [[nodiscard]] Result write(int input, const Target& target, CommitGate& gate);
} // namespace pdfSave
