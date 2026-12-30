#include "pdf_save.h"

#include "protocols/async_file_writer.h"

#include <array>
#include <cerrno>
#include <fcntl.h>
#include <format>
#include <stdio.h>
#include <string>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

namespace pdfSave {
  namespace {
    class Fd {
    public:
      explicit Fd(int number) noexcept : m_number(number) {}
      ~Fd() {
        if (m_number >= 0)
          (void)::close(m_number);
      }
      Fd(const Fd&) = delete;
      Fd& operator=(const Fd&) = delete;
      [[nodiscard]] int get() const noexcept { return m_number; }

    private:
      int m_number;
    };

    Identity identity(const struct stat& st) {
      return {static_cast<std::uint64_t>(st.st_dev), static_cast<std::uint64_t>(st.st_ino)};
    }

    std::optional<Target> inspect(int dir, const std::filesystem::path& path) {
      struct stat st{};
      if (::fstat(dir, &st) < 0)
        return {};
      Target out{.path = path, .directory = identity(st)};
      if (::fstatat(dir, path.filename().c_str(), &st, AT_SYMLINK_NOFOLLOW) < 0)
        return errno == ENOENT ? std::optional{std::move(out)} : std::nullopt;
      if (!S_ISREG(st.st_mode))
        return {};
      out.replace = Revision{identity(st), st.st_size, st.st_mtim.tv_sec, st.st_mtim.tv_nsec,
                             st.st_ctim.tv_sec, st.st_ctim.tv_nsec};
      return out;
    }

    int openDirectory(const std::filesystem::path& path) {
      if (!path.is_absolute() || !path.has_filename() || path.filename() == "." || path.filename() == "..")
        return -1;
      return ::open(path.parent_path().c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC);
    }

    class Temporary {
    public:
      explicit Temporary(int dir) : m_directory(dir), m_fd(create()) {}
      ~Temporary() {
        // Do not unlink a file placed at the staging name after the name was published or removed.
        if (stillOwned())
          (void)::unlinkat(m_directory, m_name.c_str(), 0);
      }
      Temporary(const Temporary&) = delete;
      Temporary& operator=(const Temporary&) = delete;
      [[nodiscard]] int fd() const noexcept { return m_fd.get(); }
      [[nodiscard]] const char* name() const noexcept { return m_name.c_str(); }
      [[nodiscard]] bool stillOwned() const {
        struct stat file{};
        struct stat entry{};
        return fd() >= 0 && ::fstat(fd(), &file) == 0
            && ::fstatat(m_directory, name(), &entry, AT_SYMLINK_NOFOLLOW) == 0
            && identity(file) == identity(entry);
      }

    private:
      int create() {
        for (int attempt = 0; attempt < 8; ++attempt) {
          std::uint64_t entropy = 0;
          ssize_t bytes;
          do {
            bytes = ::getrandom(&entropy, sizeof entropy, 0);
          } while (bytes < 0 && errno == EINTR);
          if (bytes != static_cast<ssize_t>(sizeof entropy))
            return -1;
          m_name = std::format(".andromeda-pdf-{:016x}", entropy);
          const int number = ::openat(m_directory, name(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
          if (number >= 0 || errno != EEXIST)
            return number;
        }
        return -1;
      }

      int m_directory;
      std::string m_name;
      Fd m_fd;
    };

    bool copy(int input, int output, const CommitGate& gate) {
      std::array<char, 65536> buffer;
      for (off_t offset = 0; !gate.cancelled();) {
        ssize_t bytes;
        do {
          bytes = ::pread(input, buffer.data(), buffer.size(), offset);
        } while (bytes < 0 && errno == EINTR);
        if (bytes <= 0)
          return bytes == 0 && ::fsync(output) == 0;
        offset += bytes;
        for (ssize_t used = 0; used < bytes && !gate.cancelled();) {
          const ssize_t n = ::write(output, buffer.data() + used, static_cast<std::size_t>(bytes - used));
          if (n < 0 && errno == EINTR)
            continue;
          if (n <= 0)
            return false;
          used += n;
        }
      }
      return false;
    }

    Result publishNew(int dir, const char* staged, const char* name) {
      if (::renameat2(dir, staged, dir, name, RENAME_NOREPLACE) == 0)
        return Result::Saved;
      if (errno == EINVAL || errno == EOPNOTSUPP || errno == ENOSYS) {
        // linkat is also atomic no-clobber. Never fall back to an unguarded rename.
        if (::linkat(dir, staged, dir, name, 0) == 0)
          return Result::Saved;
      }
      return errno == EEXIST ? Result::Changed : Result::Failed;
    }
  } // namespace

  bool CommitGate::cancel() noexcept {
    Stage expected = Stage::Staging;
    return m_stage.compare_exchange_strong(expected, Stage::Cancelled);
  }

  bool CommitGate::cancelled() const noexcept { return m_stage.load() == Stage::Cancelled; }

  bool CommitGate::beginCommit() noexcept {
    Stage expected = Stage::Staging;
    return m_stage.compare_exchange_strong(expected, Stage::Committing);
  }

  std::optional<Target> inspectTarget(const std::filesystem::path& path) {
    const Fd dir(openDirectory(path));
    return inspect(dir.get(), path);
  }

  Result write(int input, const Target& target, CommitGate& gate) {
    if (gate.cancelled())
      return Result::Cancelled;
    if (input < 0)
      return Result::Failed;
    if (target.replace)
      return Result::Changed;
    andromeda::noteBlockingWrite(target.path);
    const auto name = target.path.filename();
    const Fd dir(openDirectory(target.path));
    if (inspect(dir.get(), target.path) != target)
      return Result::Changed;
    const Temporary staged(dir.get());
    if (staged.fd() < 0 || !copy(input, staged.fd(), gate))
      return gate.cancelled() ? Result::Cancelled : Result::Failed;
    // Check directory reachability and our staging ownership. The no-replace operation also
    // covers files appearing after this check, without displacing any other writer's data.
    if (!staged.stillOwned() || inspectTarget(target.path) != target || inspect(dir.get(), target.path) != target)
      return Result::Changed;
    if (!gate.beginCommit())
      return Result::Cancelled;
    const Result published = publishNew(dir.get(), staged.name(), name.c_str());
    if (published == Result::Saved && !andromeda::syncPublishedPath(target.path.parent_path())) {
      (void)::unlinkat(dir.get(), name.c_str(), 0); // the new file of this call
      return Result::Failed;
    }
    return published;
  }
} // namespace pdfSave
