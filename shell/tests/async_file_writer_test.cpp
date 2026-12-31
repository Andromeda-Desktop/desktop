// The file writer reports every result on the main loop: a replaced write's caller gets the newer write's result, an
// operation runs after the writes queued before it, a failed write reports false, and a directory's first write
// removes only the temporary files no writer holds, and a private write makes private files. A replacement keeps the
// old file's mode, attributes and links, and a failure or a dead or second writer leaves one whole version. A file
// system that keeps no modes and a name of the longest length still save. A state file that cannot be used is kept
// as it was before anything takes its place, and nothing is written over one that could not be read.

#include "core/deferred_call.h"
#include "protocols/async_file_writer.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <mutex>
#include <optional>
#include <print>
#include <string>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <fcntl.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

  template <typename Pred> bool pumpUntil(Pred done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done()) {
      if (std::chrono::steady_clock::now() > deadline) {
        return false;
      }
      DeferredCall::drainWakeFd();
      for (auto& fn : DeferredCall::takePending()) {
        fn();
      }
      std::this_thread::yield();
    }
    return true;
  }

  std::string readFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }

  void touch(const std::filesystem::path& path) { std::ofstream(path) << "x"; }

  // Holds the writer thread until release(), so later posts stay queued.
  struct Gate {
    std::mutex mutex;
    std::condition_variable cv;
    bool open = false;
    void release() {
      {
        std::scoped_lock lock(mutex);
        open = true;
      }
      cv.notify_all();
    }
    bool wait() {
      std::unique_lock lock(mutex);
      return cv.wait_for(lock, std::chrono::seconds(5), [this] { return open; });
    }
  };

  void age(const std::filesystem::path& path) {
    std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now() - std::chrono::minutes(1));
  }

  // A writer in another process (or PID namespace): it holds the temporary's flock until `release` closes.
  struct OtherWriter {
    pid_t pid = -1;
    int release = -1;
    explicit OtherWriter(const std::filesystem::path& path) {
      int locked[2];
      int hold[2];
      TEST_CHECK(::pipe(locked) == 0 && ::pipe(hold) == 0);
      pid = ::fork();
      if (pid == 0) {
        ::close(hold[1]);
        const int fd = ::open(path.c_str(), O_RDONLY);
        ::flock(fd, LOCK_EX);
        char c = 0;
        [[maybe_unused]] auto w = ::write(locked[1], &c, 1);
        [[maybe_unused]] auto r = ::read(hold[0], &c, 1);
        ::_exit(0);
      }
      ::close(hold[0]);
      ::close(locked[1]);
      char c = 0;
      TEST_CHECK(::read(locked[0], &c, 1) == 1);
      ::close(locked[0]);
      release = hold[1];
    }
    ~OtherWriter() {
      ::close(release);
      ::waitpid(pid, nullptr, 0);
    }
  };

  unsigned mode(const std::filesystem::path& path) {
    struct stat st{};
    ::stat(path.c_str(), &st);
    return st.st_mode & 0777U;
  }

  void writeText(const std::filesystem::path& path, std::string_view text) {
    std::ofstream(path, std::ios::binary) << text;
  }

  std::ptrdiff_t entries(const std::filesystem::path& dir) {
    return std::ranges::distance(std::filesystem::directory_iterator(dir));
  }

  bool isLink(const std::filesystem::path& path) {
    return std::filesystem::is_symlink(std::filesystem::symlink_status(path));
  }

  std::optional<std::string> attribute(const std::filesystem::path& path, const char* name) {
    char value[256];
    const ssize_t size = ::getxattr(path.c_str(), name, value, sizeof(value));
    if (size < 0) {
      return std::nullopt;
    }
    return std::string(value, static_cast<std::size_t>(size));
  }

  // False where the file system has no such attribute.
  bool setAttribute(const std::filesystem::path& path, const char* name, std::string_view value) {
    if (::setxattr(path.c_str(), name, value.data(), value.size(), 0) == 0) {
      return true;
    }
    TEST_CHECK(errno == ENOTSUP);
    std::println("async_file_writer_test: no {} here, that part is skipped", name);
    return false;
  }

  // The kernel's form of an access list of mode 0640 that also lets one named user read (little-endian).
  std::string accessList(std::uint32_t user) {
    std::string list;
    const auto put = [&list](auto value) { list.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
    const auto entry = [&put](std::uint16_t tag, std::uint16_t allows, std::uint32_t id) {
      put(tag);
      put(allows);
      put(id);
    };
    constexpr std::uint32_t kNobody = 0xffffffffU;
    put(std::uint32_t{2});
    entry(0x01, 6, kNobody); // owner
    entry(0x02, 4, user);
    entry(0x04, 4, kNobody); // owning group
    entry(0x10, 4, kNobody); // mask
    entry(0x20, 0, kNobody); // others
    return list;
  }

  void keepsModeUnlessGivenOne(const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir);
    const auto file = dir / "file";
    writeText(file, "old");
    for (const unsigned kept : {0600U, 0640U, 0755U, 0400U}) {
      TEST_CHECK(::chmod(file.c_str(), kept) == 0);
      TEST_CHECK(andromeda::writeFileReplacing(file, "new"));
      TEST_CHECK(mode(file) == kept);
      TEST_CHECK(readFile(file) == "new");
    }
    TEST_CHECK(::chmod(file.c_str(), 04755) == 0);
    TEST_CHECK(andromeda::writeFileReplacing(file, "new"));
    struct stat st{};
    TEST_CHECK(::stat(file.c_str(), &st) == 0 && (st.st_mode & 07777U) == 0755U);

    const mode_t umask = ::umask(027);
    TEST_CHECK(::chmod(file.c_str(), 0644) == 0);
    TEST_CHECK(andromeda::writeFileReplacing(file, "private", 0600));
    TEST_CHECK(mode(file) == 0600U);
    TEST_CHECK(andromeda::writeFileReplacing(file, "shared", 0644));
    TEST_CHECK(mode(file) == 0644U);
    TEST_CHECK(andromeda::writeFileReplacing(dir / "fresh", "x"));
    TEST_CHECK(mode(dir / "fresh") == 0640U);
    ::umask(umask);
  }

  void keepsAttributes(const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir);

    const auto tagged = dir / "tagged";
    writeText(tagged, "old");
    if (setAttribute(tagged, "user.xdg.tags", "red")) {
      TEST_CHECK(::chmod(tagged.c_str(), 0400) == 0);
      TEST_CHECK(andromeda::writeFileReplacing(tagged, "new"));
      TEST_CHECK(attribute(tagged, "user.xdg.tags") == "red" && mode(tagged) == 0400U);
      TEST_CHECK(andromeda::writeFileReplacing(tagged, "newer", 0600));
      TEST_CHECK(attribute(tagged, "user.xdg.tags") == "red" && mode(tagged) == 0600U);
    }

    const auto listed = dir / "listed";
    const std::string list = accessList(::geteuid());
    writeText(listed, "old");
    if (setAttribute(listed, "system.posix_acl_access", list)) {
      TEST_CHECK(andromeda::writeFileReplacing(listed, "new"));
      TEST_CHECK(attribute(listed, "system.posix_acl_access") == list && mode(listed) == 0640U);
      TEST_CHECK(andromeda::writeFileReplacing(listed, "private", 0600));
      TEST_CHECK(!attribute(listed, "system.posix_acl_access") && mode(listed) == 0600U);
    }

    // A folder's default list is not handed to a file that had none.
    const auto shared = dir / "shared";
    std::filesystem::create_directories(shared);
    if (setAttribute(shared, "system.posix_acl_default", list)) {
      const auto plain = shared / "plain";
      writeText(plain, "old");
      TEST_CHECK(::removexattr(plain.c_str(), "system.posix_acl_access") == 0);
      TEST_CHECK(::chmod(plain.c_str(), 0640) == 0);
      TEST_CHECK(andromeda::writeFileReplacing(plain, "new"));
      TEST_CHECK(!attribute(plain, "system.posix_acl_access") && mode(plain) == 0640U);
    }
  }

  void keepsLinks(const std::filesystem::path& dir) {
    const auto real = dir / "dotfiles" / "real";
    std::filesystem::create_directories(real.parent_path());
    writeText(real, "old");
    const auto link = dir / "link";
    std::filesystem::create_symlink("dotfiles/real", link);
    std::filesystem::create_symlink(link, dir / "chain");
    TEST_CHECK(andromeda::writeFileReplacing(link, "new"));
    TEST_CHECK(isLink(link) && readFile(real) == "new");
    TEST_CHECK(andromeda::writeFileReplacing(dir / "chain", "newer"));
    TEST_CHECK(isLink(dir / "chain") && isLink(link) && readFile(real) == "newer");

    // What may refuse is asked about the file, not the link.
    std::filesystem::path asked;
    TEST_CHECK(!andromeda::writeFileReplacing(
        link, "refused", {.mayReplace = [&asked](const std::filesystem::path& target) {
          asked = target;
          return false;
        }}
    ));
    TEST_CHECK(std::filesystem::equivalent(asked, real));
    TEST_CHECK(isLink(link) && readFile(real) == "newer" && entries(real.parent_path()) == 1);

    std::filesystem::create_symlink("missing/deeper/file", dir / "dangling");
    TEST_CHECK(andromeda::writeFileReplacing(dir / "dangling", "made"));
    TEST_CHECK(isLink(dir / "dangling") && readFile(dir / "missing" / "deeper" / "file") == "made");

    std::filesystem::create_symlink("round", dir / "about");
    std::filesystem::create_symlink("about", dir / "round");
    TEST_CHECK(!andromeda::writeFileReplacing(dir / "round", "x"));
    TEST_CHECK(isLink(dir / "round") && isLink(dir / "about"));

    std::filesystem::create_symlink("dotfiles", dir / "folder");
    TEST_CHECK(!andromeda::writeFileReplacing(dir / "folder", "x"));
    TEST_CHECK(isLink(dir / "folder") && readFile(real) == "newer");

    TEST_CHECK(::mkfifo((dir / "pipe").c_str(), 0600) == 0);
    TEST_CHECK(!andromeda::writeFileReplacing(dir / "pipe", "x"));
    TEST_CHECK(std::filesystem::is_fifo(dir / "pipe"));
  }

  void failuresLeaveTheOldFile(const std::filesystem::path& dir) {
    const auto full = dir / "full";
    std::filesystem::create_directories(full);
    writeText(full / "file", "old");
    const pid_t child = ::fork();
    if (child == 0) {
      // A write past the size limit fails like one to a full disk.
      ::signal(SIGXFSZ, SIG_IGN);
      const rlimit limit{.rlim_cur = 4, .rlim_max = 4};
      const bool refused = ::setrlimit(RLIMIT_FSIZE, &limit) == 0
          && !andromeda::writeFileReplacing(full / "file", "much longer than four bytes");
      ::_exit(refused ? 0 : 1);
    }
    int status = 0;
    TEST_CHECK(::waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    TEST_CHECK(readFile(full / "file") == "old" && entries(full) == 1);

    if (::geteuid() == 0) {
      std::println("async_file_writer_test: root writes to read-only folders, that part is skipped");
      return;
    }
    const auto sealed = dir / "sealed";
    std::filesystem::create_directories(sealed);
    writeText(sealed / "file", "old");
    std::filesystem::create_symlink("sealed/file", dir / "into-sealed");
    TEST_CHECK(::chmod(sealed.c_str(), 0500) == 0);
    TEST_CHECK(!andromeda::writeFileReplacing(sealed / "file", "new"));
    TEST_CHECK(!andromeda::writeFileReplacing(dir / "into-sealed", "new"));
    TEST_CHECK(isLink(dir / "into-sealed") && readFile(sealed / "file") == "old" && entries(sealed) == 1);
    TEST_CHECK(::chmod(sealed.c_str(), 0700) == 0);
  }

  // From here on fchmod answers `error` in this process, as on a file system that keeps no modes.
  bool refuseModes(int error) {
    sock_filter filter[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_fchmod, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | static_cast<std::uint32_t>(error)),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    const sock_fprog program{.len = std::size(filter), .filter = filter};
    return ::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 && ::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) == 0;
  }

  void savesWhereModesAreRefused(const std::filesystem::path& dir) {
    for (const int error : {EPERM, ENOTSUP, ENOSYS, EIO}) {
      const auto here = dir / std::to_string(error);
      std::filesystem::create_directories(here);
      writeText(here / "old", "old");
      const bool saves = error != EIO;
      const pid_t child = ::fork();
      if (child == 0) {
        const bool ok = refuseModes(error)
            && andromeda::writeFileReplacing(here / "old", "new") == saves
            && andromeda::writeFileReplacing(here / "export", "new", 0600) == saves;
        ::_exit(ok ? 0 : 1);
      }
      int status = 0;
      TEST_CHECK(::waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
      TEST_CHECK(readFile(here / "old") == (saves ? "new" : "old"));
      TEST_CHECK(entries(here) == (saves ? 2 : 1));
    }
  }

  // Names of 255 bytes, the most a file system takes, in one-byte and three-byte characters. The shifts move where the
  // characters start, so a cut by bytes alone would split one.
  void keepsLongNames(const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir);
    std::vector<std::string> names{std::string(255, 'n')};
    for (const std::size_t shift : {0U, 1U, 2U}) {
      std::string name(shift, 'n');
      while (name.size() + 3 <= 255) {
        name += "€";
      }
      name.resize(255, 'n');
      names.push_back(name);
    }
    for (const std::string& name : names) {
      const auto file = dir / name;
      std::string temporary;
      const andromeda::ReplaceOptions looking{.mayReplace = [&](const std::filesystem::path&) {
        for (const auto& entry : std::filesystem::directory_iterator(dir)) {
          if (const std::string seen = entry.path().filename().string(); seen.ends_with(".tmp")) {
            temporary = seen;
          }
        }
        return true;
      }};
      for (const std::string_view text : {"first", "second"}) {
        temporary.clear();
        TEST_CHECK(andromeda::writeFileReplacing(file, text, looking));
        TEST_CHECK(readFile(file) == text && entries(dir) == 1);
        const std::size_t cut = temporary.find(".andro-");
        TEST_CHECK(temporary.size() <= 255 && cut != std::string::npos && name.starts_with(temporary.substr(0, cut)));
        TEST_CHECK((static_cast<unsigned char>(name[cut]) & 0xC0U) != 0x80U);
      }
      std::filesystem::remove(file);
    }

    // A writer that dies before the rename leaves the shortened temporary, which the sweep knows.
    const auto left = dir / "left";
    std::filesystem::create_directories(left);
    const pid_t writer = ::fork();
    if (writer == 0) {
      const andromeda::ReplaceOptions dies{.mayReplace = [](const std::filesystem::path&) -> bool { ::_exit(0); }};
      (void)andromeda::writeFileReplacing(left / names.back(), "x", dies);
      ::_exit(1);
    }
    int status = 0;
    TEST_CHECK(::waitpid(writer, &status, 0) == writer && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    TEST_CHECK(entries(left) == 1);
    age(std::filesystem::directory_iterator(left)->path());
    TEST_CHECK(andromeda::writeFileReplacing(left / names.back(), "x"));
    TEST_CHECK(entries(left) == 1 && readFile(left / names.back()) == "x");
  }

  void keepsDamagedFiles(const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir);
    const auto file = dir / "state";
    const auto side = [&dir](std::string_view name) { return dir / name; };
    const std::string first("\0\xff{ one", 7);
    const std::string second = "{ two";
    writeText(file, first);
    TEST_CHECK(::chmod(file.c_str(), 0600) == 0);
    const andromeda::StateFile damaged(file);
    TEST_CHECK(damaged.read() == first && damaged.whole());
    damaged.damaged("it does not parse");
    TEST_CHECK(!damaged.whole() && entries(dir) == 1); // finding the damage moves nothing
    TEST_CHECK(damaged.write("new"));
    TEST_CHECK(readFile(file) == "new" && readFile(side("state.broken")) == first);
    TEST_CHECK(mode(file) == 0600U && mode(side("state.broken")) == 0600U);
    TEST_CHECK(damaged.write("newer") && entries(dir) == 2); // once per damage, not per write

    writeText(file, second);
    const andromeda::StateFile again(file);
    TEST_CHECK(again.read() == second);
    again.damaged("it does not parse");
    // A write that fails leaves the damaged file where it is, and the next try keeps it once.
    TEST_CHECK(!again.write([] { return false; }) && readFile(file) == second);
    TEST_CHECK(again.write("third"));
    TEST_CHECK(readFile(side("state.broken")) == first && readFile(side("state.broken-2")) == second);
    TEST_CHECK(readFile(file) == "third" && entries(dir) == 3);

    // Longer than what it can be: damaged, without being read whole.
    const andromeda::StateFile longer(file);
    TEST_CHECK(!longer.read(4).has_value() && !longer.whole() && !longer.unreadable());
    TEST_CHECK(longer.write("tiny") && readFile(side("state.broken-3")) == "third");

    // Behind a link the file it names is kept, and the link stays.
    writeText(dir / "target", "{ linked");
    std::filesystem::create_symlink("target", dir / "link");
    const andromeda::StateFile linked(dir / "link");
    TEST_CHECK(linked.read() == std::string("{ linked"));
    linked.damaged("it does not parse");
    TEST_CHECK(linked.write("whole") && isLink(dir / "link"));
    TEST_CHECK(readFile(dir / "target") == "whole" && readFile(side("target.broken")) == "{ linked");
  }

  void writesOnlyOverWhatItRead(const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir);
    TEST_CHECK(!andromeda::StateFile().write("x"));
    const andromeda::StateFile unread(dir / "there");
    writeText(dir / "there", "old");
    TEST_CHECK(!unread.write("new") && readFile(dir / "there") == "old");
    TEST_CHECK(andromeda::StateFile(dir / "not-there").write("new"));

    // The name it would be kept under is too long, so a damaged file stays and nothing is written over it.
    const auto longName = dir / std::string(250, 'n');
    writeText(longName, "{ old");
    const andromeda::StateFile stuck(longName);
    TEST_CHECK(stuck.read() == std::string("{ old"));
    stuck.damaged("it does not parse");
    TEST_CHECK(!stuck.write("new") && readFile(longName) == "{ old");

    // A folder at the path is a read error for everyone, root too.
    std::filesystem::create_directories(dir / "folder");
    const andromeda::StateFile folder(dir / "folder");
    TEST_CHECK(!folder.read().has_value() && folder.unreadable() && !folder.whole());
    folder.damaged("not what it is");
    TEST_CHECK(folder.unreadable() && !folder.write("new") && std::filesystem::is_empty(dir / "folder"));

    if (::geteuid() == 0) {
      std::println("async_file_writer_test: root reads and writes everything, that part is skipped");
      return;
    }
    const auto secret = dir / "secret";
    writeText(secret, "old");
    TEST_CHECK(::chmod(secret.c_str(), 0) == 0);
    const andromeda::StateFile sealed(secret);
    TEST_CHECK(!sealed.read().has_value() && sealed.unreadable());
    TEST_CHECK(::chmod(secret.c_str(), 0600) == 0);
    TEST_CHECK(!sealed.write("new") && readFile(secret) == "old");
    TEST_CHECK(!std::filesystem::exists(dir / "secret.broken"));

    // A damaged file that cannot be kept yet is kept by a later write.
    const auto locked = dir / "locked";
    std::filesystem::create_directories(locked);
    writeText(locked / "state", "{ old");
    const andromeda::StateFile later(locked / "state");
    TEST_CHECK(later.read() == std::string("{ old"));
    later.damaged("it does not parse");
    TEST_CHECK(::chmod(locked.c_str(), 0500) == 0);
    TEST_CHECK(!later.write("new") && readFile(locked / "state") == "{ old" && entries(locked) == 1);
    TEST_CHECK(::chmod(locked.c_str(), 0700) == 0);
    TEST_CHECK(later.write("new") && readFile(locked / "state") == "new");
    TEST_CHECK(readFile(locked / "state.broken") == "{ old");
  }

  // Of two writes queued for a damaged file only the newer one runs, and it keeps the old file first.
  void keepsBeforeAQueuedWrite(const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir);
    const auto file = dir / "state";
    writeText(file, "{ damaged");
    const andromeda::StateFile state(file);
    TEST_CHECK(state.read() == std::string("{ damaged"));
    state.damaged("it does not parse");
    Gate gate;
    andromeda::runFileOpAsync([&gate] { return gate.wait(); });
    std::vector<bool> results;
    state.writeAsync("older", {}, [&results](bool ok) { results.push_back(ok); });
    state.writeAsync("newer", {}, [&results](bool ok) { results.push_back(ok); });
    TEST_CHECK(readFile(file) == "{ damaged" && entries(dir) == 1);
    gate.release();
    TEST_CHECK(pumpUntil([&] { return results.size() == 2; }));
    TEST_CHECK((results == std::vector<bool>{true, true}));
    TEST_CHECK(readFile(file) == "newer" && readFile(dir / "state.broken") == "{ damaged" && entries(dir) == 2);

    // After a read error a queued write reports false.
    std::filesystem::create_directories(dir / "folder");
    const andromeda::StateFile folder(dir / "folder");
    TEST_CHECK(!folder.read().has_value());
    std::optional<bool> wrote;
    folder.writeAsync("x", {}, [&wrote](bool ok) { wrote = ok; });
    TEST_CHECK(pumpUntil([&] { return wrote.has_value(); }));
    TEST_CHECK(wrote == false);
  }

  // A write on its way to the disk stalls no other call, and damage or a read error found meanwhile outlasts it.
  void waitsForNoWrite(const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir);
    const auto file = dir / "state";
    writeText(file, "old");
    const andromeda::StateFile state(file);
    TEST_CHECK(state.read() == std::string("old"));

    // Runs one write on another thread and holds it just before it puts `text` there, while `meanwhile` runs here.
    const auto whileWriting = [&](const std::string& text, const auto& meanwhile) {
      Gate inside;
      Gate done;
      bool wrote = false;
      std::jthread writer([&] {
        wrote = state.write([&] {
          inside.release();
          // Times out, and the write fails, when a call below waits for this write.
          if (!done.wait()) {
            return false;
          }
          return text.empty() || andromeda::writeFileReplacing(file, text);
        });
      });
      TEST_CHECK(inside.wait());
      meanwhile();
      done.release();
      writer.join();
      TEST_CHECK(wrote);
    };

    Gate ahead;
    andromeda::runFileOpAsync([&ahead] { return ahead.wait(); });
    std::optional<bool> queued;
    whileWriting("new", [&] {
      state.writeAsync("later", {}, [&queued](bool ok) { queued = ok; });
      TEST_CHECK(state.whole() && !state.unreadable());
      TEST_CHECK(state.read() == std::string("old"));
      state.damaged("it does not parse");
      TEST_CHECK(!state.whole());
    });
    TEST_CHECK(!state.whole() && !state.unreadable() && !queued);
    ahead.release();
    TEST_CHECK(pumpUntil([&] { return queued.has_value(); }));
    TEST_CHECK(queued == true && state.whole());
    TEST_CHECK(readFile(file) == "later" && readFile(dir / "state.broken") == "new");

    whileWriting("", [&] {
      std::filesystem::remove(file);
      std::filesystem::create_directory(file);
      TEST_CHECK(!state.read().has_value());
      TEST_CHECK(state.unreadable() && !state.whole());
    });
    TEST_CHECK(state.unreadable() && !state.write("x"));
  }

  // A cleared store leaves no copy of its old text, whichever way the copy was made.
  void removesCopies(const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir);
    const auto file = dir / "history";
    writeText(dir / "history.bad", "secret 1");
    writeText(dir / "history.broken", "secret 2");
    writeText(dir / "history.broken-12", "secret 3");
    writeText(dir / "history.broken-old", "not ours");
    writeText(dir / "history.broken-", "not ours");
    writeText(dir / "history2.broken", "not ours");
    writeText(file, "secret 4");
    const andromeda::StateFile state(file);
    TEST_CHECK(state.read().has_value());
    state.damaged("it does not parse");
    state.removeCopies();
    TEST_CHECK(state.write("cleared"));
    std::optional<bool> ran;
    andromeda::runFileOpAsync([] { return true; }, [&ran](bool ok) { ran = ok; });
    TEST_CHECK(pumpUntil([&] { return ran.has_value(); }));
    TEST_CHECK(readFile(file) == "cleared" && entries(dir) == 4);
    TEST_CHECK(std::filesystem::exists(dir / "history.broken-old") && std::filesystem::exists(dir / "history2.broken"));

    // Behind a link the copies beside the target and the older one beside the link both go.
    std::filesystem::create_directories(dir / "elsewhere");
    writeText(dir / "elsewhere" / "kept", "{}");
    writeText(dir / "elsewhere" / "kept.broken", "secret");
    std::filesystem::create_symlink("elsewhere/kept", dir / "linked");
    writeText(dir / "linked.bad", "secret");
    andromeda::StateFile(dir / "linked").removeCopies();
    ran.reset();
    andromeda::runFileOpAsync([] { return true; }, [&ran](bool ok) { ran = ok; });
    TEST_CHECK(pumpUntil([&] { return ran.has_value(); }));
    TEST_CHECK(entries(dir / "elsewhere") == 1 && !std::filesystem::exists(dir / "linked.bad"));
    TEST_CHECK(isLink(dir / "linked"));
  }

  void otherProcessesSeeWholeFiles(const std::filesystem::path& dir) {
    const auto together = dir / "together";
    std::filesystem::create_directories(together);
    const std::string ours(256 * 1024, 'a');
    const std::string theirs(192 * 1024, 'b');
    writeText(together / "file", ours);
    int ready[2];
    int go[2];
    TEST_CHECK(::pipe(ready) == 0 && ::pipe(go) == 0);
    const pid_t other = ::fork();
    if (other == 0) {
      char c = 0;
      bool ok = ::write(ready[1], &c, 1) == 1 && ::read(go[0], &c, 1) == 1;
      for (int i = 0; ok && i < 100; ++i) {
        ok = andromeda::writeFileReplacing(together / "file", theirs);
      }
      ::_exit(ok ? 0 : 1);
    }
    char c = 0;
    TEST_CHECK(::read(ready[0], &c, 1) == 1 && ::write(go[1], &c, 1) == 1);
    for (int i = 0; i < 100; ++i) {
      TEST_CHECK(andromeda::writeFileReplacing(together / "file", ours));
      const std::string now = readFile(together / "file");
      TEST_CHECK(now == ours || now == theirs);
    }
    int status = 0;
    TEST_CHECK(::waitpid(other, &status, 0) == other && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    const std::string last = readFile(together / "file");
    TEST_CHECK((last == ours || last == theirs) && entries(together) == 1);
    for (const int fd : {ready[0], ready[1], go[0], go[1]}) {
      ::close(fd);
    }

    // This process writes to the folder first after the death, so that write is the one that sweeps.
    const auto killed = dir / "killed";
    std::filesystem::create_directories(killed);
    writeText(killed / "file", "old");
    const pid_t writer = ::fork();
    if (writer == 0) {
      // The size limit's signal kills it in the middle of the write.
      ::prctl(PR_SET_DUMPABLE, 0);
      ::signal(SIGXFSZ, SIG_DFL);
      const rlimit limit{.rlim_cur = 4, .rlim_max = 4};
      if (::setrlimit(RLIMIT_FSIZE, &limit) == 0) {
        (void)andromeda::writeFileReplacing(killed / "file", "much longer than four bytes");
      }
      ::_exit(0);
    }
    TEST_CHECK(::waitpid(writer, &status, 0) == writer && WIFSIGNALED(status) && WTERMSIG(status) == SIGXFSZ);
    TEST_CHECK(readFile(killed / "file") == "old" && entries(killed) == 2);
    for (const auto& entry : std::filesystem::directory_iterator(killed)) {
      age(entry.path());
    }
    TEST_CHECK(andromeda::writeFileReplacing(killed / "file", "new"));
    TEST_CHECK(readFile(killed / "file") == "new" && entries(killed) == 1);
  }

} // namespace

TEST_MAIN(async_file_writer) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / ("async-file-writer-test-" + std::to_string(::getpid()));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);

  // Before the writer thread starts: these fork.
  keepsModeUnlessGivenOne(dir / "mode");
  keepsAttributes(dir / "attributes");
  keepsLinks(dir / "links");
  failuresLeaveTheOldFile(dir / "failures");
  savesWhereModesAreRefused(dir / "no-modes");
  keepsLongNames(dir / "names");
  keepsDamagedFiles(dir / "damaged");
  writesOnlyOverWhatItRead(dir / "read-first");
  removesCopies(dir / "cleared");
  otherProcessesSeeWholeFiles(dir / "processes");

  // The sweep runs on a directory's first write in this process, so its fixture goes in before any write there.
  const std::filesystem::path sweepDir = dir / "sweep";
  std::filesystem::create_directories(sweepDir);
  // Pid 2 in two names: the sweep must not judge a writer by its pid, which another namespace may reuse.
  const auto dead = sweepDir / "a.json.andro-2-0000000000000001.tmp";
  const auto live = sweepDir / "a.json.andro-2-0000000000000002.tmp";
  const auto fresh = sweepDir / "a.json.andro-3-0000000000000003.tmp";
  const auto foreign = sweepDir / "notes.2.tmp";
  const auto foreignTag = sweepDir / "notes.andro-backup.tmp";
  const auto foreignNonce = sweepDir / "notes.andro-2-abcd-0.tmp";
  const auto counted = sweepDir / "a.json.andro-2-0000000000000004-0.tmp";
  const auto foreignDir = sweepDir / "dir.andro-2-0000000000000005-0.tmp";
  std::filesystem::create_directory(foreignDir);
  age(foreignDir);
  for (const auto& path : {dead, live, fresh, foreign, foreignTag, foreignNonce, counted}) {
    touch(path);
  }
  for (const auto& path : {dead, live, foreign, foreignTag, foreignNonce, counted}) {
    age(path);
  }
  const OtherWriter liveWriter(live);

  // Replace: two writes to one path queued behind a held operation; both callers get the landed (newer) write.
  Gate gate;
  bool opRan = false;
  andromeda::runFileOpAsync([&gate] { return gate.wait(); }, [&opRan](bool ok) { opRan = ok; });
  const auto target = dir / "state.json";
  std::vector<std::string> results;
  andromeda::writeFileAsync(target, "first", {}, [&](bool ok) { results.push_back(std::string("first:") + (ok ? "ok" : "fail")); });
  andromeda::writeFileAsync(target, "second", {}, [&](bool ok) { results.push_back(std::string("second:") + (ok ? "ok" : "fail")); });
  TEST_CHECK(andromeda::pendingFileText(target) == std::optional<std::string>("second"));
  // An operation queued after the writes sees the file they left.
  std::optional<std::string> seenByOp;
  andromeda::runFileOpAsync([&] {
    seenByOp = readFile(target);
    return true;
  });
  gate.release();
  TEST_CHECK(pumpUntil([&] { return opRan && results.size() == 2; }));
  TEST_CHECK(results == (std::vector<std::string>{"first:ok", "second:ok"}));
  TEST_CHECK(readFile(target) == "second");

  // A write the disk refuses reports false: the parent is a file, so no directory can be made.
  std::optional<bool> failed;
  andromeda::writeFileAsync(target / "child.json", "x", {}, [&failed](bool ok) { failed = ok; });
  TEST_CHECK(pumpUntil([&] { return failed.has_value(); }));
  TEST_CHECK(failed == false);
  TEST_CHECK(seenByOp == std::optional<std::string>("second"));

  // A write posted after an operation must not coalesce into a write before it.
  {
    Gate barrierGate;
    const auto barrierFile = dir / "barrier.json";
    std::vector<std::string> completions;
    std::string beforeRemove;
    auto done = [&](std::string name) {
      return [&, name = std::move(name)](bool ok) {
        completions.push_back(name + (ok ? ":ok" : ":fail"));
      };
    };
    andromeda::runFileOpAsync([&barrierGate] { return barrierGate.wait(); });
    andromeda::writeFileAsync(barrierFile, "before", {}, done("before"));
    andromeda::runFileOpAsync([&] {
      beforeRemove = readFile(barrierFile);
      return std::filesystem::remove(barrierFile);
    }, done("remove"));
    andromeda::writeFileAsync(barrierFile, "after", {}, done("after"));
    andromeda::writeFileAsync(barrierFile, "newest", {}, done("newest"));
    const auto pending = andromeda::pendingFileText(barrierFile);
    barrierGate.release();
    TEST_CHECK(pumpUntil([&] { return completions.size() == 4; }));
    TEST_CHECK(pending == std::optional<std::string>("newest"));
    TEST_CHECK(beforeRemove == "before");
    TEST_CHECK(readFile(barrierFile) == "newest");
    TEST_CHECK(completions == (std::vector<std::string>{"before:ok", "remove:ok", "after:ok", "newest:ok"}));
  }

  // Sweep: the old unlocked temporary goes; a locked one, one just made (its writer locks it next) and a name
  // without our tag stay.
  std::optional<bool> swept;
  andromeda::writeFileAsync(sweepDir / "a.json", "y", {}, [&swept](bool ok) { swept = ok; });
  TEST_CHECK(pumpUntil([&] { return swept.has_value(); }));
  TEST_CHECK(swept == true);
  TEST_CHECK(!std::filesystem::exists(dead));
  TEST_CHECK(std::filesystem::exists(live));
  TEST_CHECK(std::filesystem::exists(fresh));
  TEST_CHECK(std::filesystem::exists(foreign));
  TEST_CHECK(std::filesystem::exists(foreignTag));
  TEST_CHECK(std::filesystem::exists(foreignNonce));
  TEST_CHECK(!std::filesystem::exists(counted));
  TEST_CHECK(std::filesystem::is_directory(foreignDir));
  TEST_CHECK(readFile(sweepDir / "a.json") == "y");

  // A private write makes its missing directories 0700 and its file 0600.
  const auto privateFile = dir / "cache" / "programs" / "blob";
  std::optional<bool> wrotePrivate;
  andromeda::writeFileAsync(
      privateFile, "z",
      [](const std::filesystem::path& file, const std::string& text) {
        return andromeda::writeFileReplacing(file, text, 0600, 0700);
      },
      [&wrotePrivate](bool ok) { wrotePrivate = ok; }
  );
  TEST_CHECK(pumpUntil([&] { return wrotePrivate.has_value(); }));
  TEST_CHECK(wrotePrivate == true);
  TEST_CHECK(mode(dir / "cache") == 0700U && mode(dir / "cache" / "programs") == 0700U);
  TEST_CHECK(mode(privateFile) == 0600U);

  keepsBeforeAQueuedWrite(dir / "queued");
  waitsForNoWrite(dir / "held");

  // A sync write counts only on a thread inside a running loop, and only to a disk: tmpfs (/dev/shm) is memory.
  const auto disk = std::filesystem::path("/var/tmp") / ("async-file-writer-loop-" + std::to_string(::getpid()));
  const auto memory = std::filesystem::path("/dev/shm") / ("async-file-writer-loop-" + std::to_string(::getpid()));
  const std::uint64_t before = andromeda::blockingLoopWrites();
  TEST_CHECK(andromeda::writeFileReplacing(disk / "off-loop", "x"));
  TEST_CHECK(andromeda::blockingLoopWrites() == before);
  {
    const andromeda::LoopThreadScope loop;
    TEST_CHECK(andromeda::writeFileReplacing(memory / "marker", "x"));
    TEST_CHECK(andromeda::blockingLoopWrites() == before);
    std::thread([&] { TEST_CHECK(andromeda::writeFileReplacing(disk / "worker", "x")); }).join();
    TEST_CHECK(andromeda::blockingLoopWrites() == before);
    TEST_CHECK(andromeda::writeFileReplacing(disk / "state", {"head:", "body"}));
    TEST_CHECK(andromeda::blockingLoopWrites() == before + 1);
  }
  TEST_CHECK(readFile(disk / "state") == "head:body");
  TEST_CHECK(andromeda::writeFileReplacing(disk / "after-loop", "x"));
  TEST_CHECK(andromeda::blockingLoopWrites() == before + 1);
  std::filesystem::remove_all(disk);
  std::filesystem::remove_all(memory);

  std::filesystem::remove_all(dir);
  return 0;
}
