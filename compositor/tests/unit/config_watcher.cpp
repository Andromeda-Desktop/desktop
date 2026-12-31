#include "config/config_watcher.h"

#include "check.h"
#include "config/loader.h"
#include "config/store.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <unistd.h>
#include <wayland-server-core.h>

using andromeda::ConfigStore;
using andromeda::ConfigWatcher;

namespace {
  class ScopedEnvironment {
  public:
    ScopedEnvironment(const char* name, const std::string& value) : m_name(name) {
      if (const char* previous = std::getenv(name)) {
        m_previous = previous;
      }
      setenv(name, value.c_str(), 1);
    }

    ~ScopedEnvironment() {
      if (m_previous) {
        setenv(m_name.c_str(), m_previous->c_str(), 1);
      } else {
        unsetenv(m_name.c_str());
      }
    }

  private:
    std::string m_name;
    std::optional<std::string> m_previous;
  };

  class DefaultConfigTree {
  public:
    DefaultConfigTree()
        : m_base(
              std::filesystem::temp_directory_path() / ("andromeda-config-watcher-priority-" + std::to_string(getpid()))
          ),
          m_userHome(m_base / "user"), m_systemDir(m_base / "system") {
      std::filesystem::remove_all(m_base);
      std::filesystem::create_directories(m_userHome);
      write(m_systemDir / "andromeda/config.toml", 17);
    }

    ~DefaultConfigTree() { std::filesystem::remove_all(m_base); }

    DefaultConfigTree(const DefaultConfigTree&) = delete;
    DefaultConfigTree& operator=(const DefaultConfigTree&) = delete;

    void writeUser(int gap) const { write(userConfig(), gap); }
    void writeUserTarget(int gap) const { write(userTarget(), gap); }

    void linkUserToTarget(int gap) const {
      writeUserTarget(gap);
      std::filesystem::create_directories(userConfig().parent_path());
      std::filesystem::create_symlink(userTarget(), userConfig());
    }

    void removeUserTarget() const { std::filesystem::remove(userTarget()); }

    [[nodiscard]] const std::filesystem::path& userHome() const { return m_userHome; }
    [[nodiscard]] const std::filesystem::path& systemDir() const { return m_systemDir; }
    [[nodiscard]] std::filesystem::path userConfig() const { return m_userHome / "andromeda/config.toml"; }
    [[nodiscard]] std::filesystem::path userTarget() const { return m_base / "target/config.toml"; }
    [[nodiscard]] std::filesystem::path systemConfig() const { return m_systemDir / "andromeda/config.toml"; }

  private:
    static void write(const std::filesystem::path& path, int gap) {
      std::filesystem::create_directories(path.parent_path());
      std::ofstream stream(path);
      stream << "[layout]\ngap = " << gap << '\n';
    }

    std::filesystem::path m_base;
    std::filesystem::path m_userHome;
    std::filesystem::path m_systemDir;
  };

  class SymlinkedConfigTree {
  public:
    SymlinkedConfigTree()
        : m_base(std::filesystem::temp_directory_path() / ("andromeda-config-watcher-" + std::to_string(getpid()))),
          m_realDir(m_base / "z-real"), m_nextDir(m_base / "y-next"), m_linkDir(m_base / "a-link") {
      std::filesystem::remove_all(m_base);
      std::filesystem::create_directories(m_realDir);
      std::filesystem::create_directories(m_nextDir);
      std::filesystem::create_directory_symlink(m_realDir, m_linkDir);
      writeRoot(5);
      writeInclude(2);
      std::ofstream stream(m_nextDir / "config.toml");
      stream << "[layout]\ngap = 13\n";
    }

    ~SymlinkedConfigTree() { std::filesystem::remove_all(m_base); }

    SymlinkedConfigTree(const SymlinkedConfigTree&) = delete;
    SymlinkedConfigTree& operator=(const SymlinkedConfigTree&) = delete;

    void writeRoot(int gap) const {
      std::ofstream stream(m_realDir / "config.toml");
      stream << "[include]\nfiles = [\"noctalia.toml\"]\n\n[layout]\ngap = " << gap << '\n';
    }

    void writeInclude(int borderWidth) const {
      std::ofstream stream(m_realDir / "noctalia.toml");
      stream << "[appearance]\nborder_width = " << borderWidth << '\n';
    }

    void retarget() const {
      const std::filesystem::path replacement = m_base / "replacement-link";
      std::filesystem::create_directory_symlink(m_nextDir, replacement);
      std::filesystem::rename(replacement, m_linkDir);
    }

    [[nodiscard]] std::filesystem::path root() const { return m_linkDir / "config.toml"; }

  private:
    std::filesystem::path m_base;
    std::filesystem::path m_realDir;
    std::filesystem::path m_nextDir;
    std::filesystem::path m_linkDir;
  };

  bool dispatchUntil(wl_event_loop* loop, int& reloads, int expected) {
    // A limit in time, not in dispatches: with HOME=/tmp the store watches /tmp, and each file that another test writes
    // there ends a dispatch.
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (reloads < expected && std::chrono::steady_clock::now() < end) {
      if (wl_event_loop_dispatch(loop, 50) < 0) {
        return false;
      }
    }
    return reloads >= expected;
  }

  // A loaded config of a root file and two includes. `linked` puts the root in another folder, behind a symlink.
  class WatchedConfig {
  public:
    explicit WatchedConfig(bool linked = false)
        : m_base(
              std::filesystem::temp_directory_path() / ("andromeda-config-watcher-writers-" + std::to_string(getpid()))
          ) {
      std::filesystem::remove_all(m_base);
      std::filesystem::create_directories(m_base / "dotfiles");
      std::filesystem::create_directories(m_base / "config");
      if (linked) {
        std::filesystem::create_symlink(m_base / "dotfiles/config.toml", root());
      }
      std::ofstream(root()) << rootText(5);
      std::ofstream(include("one")) << "[appearance]\nborder_width = 2\n";
      std::ofstream(include("two")) << "[appearance]\nouter_border_width = 2\n";
      andromeda::configLoader().load(root().c_str());
      m_loop = wl_event_loop_create();
      m_watcher = std::make_unique<ConfigWatcher>(m_loop, [this] {
        ++m_reloads;
        (void)andromeda::configLoader().reload();
        m_watcher->watch(andromeda::configStore().watchPaths());
      });
      m_watcher->watch(andromeda::configStore().watchPaths());
    }

    ~WatchedConfig() {
      m_watcher.reset();
      wl_event_loop_destroy(m_loop);
      std::filesystem::remove_all(m_base);
    }

    WatchedConfig(const WatchedConfig&) = delete;
    WatchedConfig& operator=(const WatchedConfig&) = delete;

    static std::string rootText(int gap) {
      return "[include]\nfiles = [\"one.toml\", \"two.toml\"]\n\n[layout]\ngap = " + std::to_string(gap) + '\n';
    }
    [[nodiscard]] std::filesystem::path root() const { return m_base / "config/config.toml"; }
    [[nodiscard]] std::filesystem::path include(const std::string& name) const {
      return m_base / "config" / (name + ".toml");
    }

    [[nodiscard]] int reloads() const { return m_reloads; }
    bool reloaded(int times) { return dispatchUntil(m_loop, m_reloads, times); }
    // Longer than a finished write waits for its reload.
    void pause() {
      const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
      while (std::chrono::steady_clock::now() < end) {
        wl_event_loop_dispatch(m_loop, 20);
      }
    }

  private:
    std::filesystem::path m_base;
    wl_event_loop* m_loop = nullptr;
    std::unique_ptr<ConfigWatcher> m_watcher;
    int m_reloads = 0;
  };

  void writeInPieces(WatchedConfig& config) {
    ConfigStore& store = andromeda::configStore();
    std::ofstream stream(config.root());
    config.pause();
    stream << "[include]\nfiles = [\"one.toml\", \"two.toml\"]\n" << std::flush;
    config.pause();
    CHECK_EQ(config.reloads(), 0);
    CHECK_EQ(store.config().layout.gap, 5);
    stream << "[layout]\ngap = 9\n";
    stream.close();
    CHECK(config.reloaded(1));
    CHECK_EQ(store.config().layout.gap, 9);
  }
} // namespace

ANDROMEDA_TEST(aConfigWrittenInPiecesReloadsOnceItsWriterClosesIt) {
  WatchedConfig config;
  writeInPieces(config);
}

ANDROMEDA_TEST(aConfigBehindASymlinkReloadsOnceItsWriterClosesIt) {
  WatchedConfig config(true);
  writeInPieces(config);
}

ANDROMEDA_TEST(aNewFileRenamedOverTheConfigReloads) {
  WatchedConfig config;
  const std::filesystem::path fresh = config.root().string() + ".tmp";
  std::ofstream(fresh) << WatchedConfig::rootText(9);
  std::filesystem::rename(fresh, config.root());
  CHECK(config.reloaded(1));
  CHECK_EQ(andromeda::configStore().config().layout.gap, 9);
}

ANDROMEDA_TEST(aWriterThatKeepsTheConfigOpenStillGetsItsReload) {
  WatchedConfig config;
  std::ofstream stream(config.root());
  stream << WatchedConfig::rootText(9) << std::flush;
  CHECK(config.reloaded(1));
  CHECK_EQ(andromeda::configStore().config().layout.gap, 9);

  std::ofstream(config.include("one")) << "[appearance]\nborder_width = 7\n";
  CHECK(config.reloaded(2));
  CHECK_EQ(andromeda::configStore().config().appearance.borderWidth, 7);
}

ANDROMEDA_TEST(anIncludeStillBeingWrittenHoldsTheReloadOfTheOthers) {
  WatchedConfig config;
  std::ofstream slow(config.include("one"));
  std::ofstream(config.include("two")) << "[appearance]\nouter_border_width = 6\n";
  std::ofstream(config.root()) << WatchedConfig::rootText(9);
  config.pause();
  CHECK_EQ(config.reloads(), 0);
  slow << "[appearance]\nborder_width = 7\n";
  slow.close();
  CHECK(config.reloaded(1));
  const andromeda::Config& read = andromeda::configStore().config();
  CHECK_EQ(read.layout.gap, 9);
  CHECK_EQ(read.appearance.borderWidth, 7);
  CHECK_EQ(read.appearance.outerBorderWidth, 6);
}

ANDROMEDA_TEST(anIncludedFileReloadsThroughASymlinkedConfigDirectory) {
  const SymlinkedConfigTree tree;
  const std::string root = tree.root().string();
  ConfigStore& store = andromeda::configStore();
  andromeda::configLoader().load(root.c_str());

  CHECK_EQ(store.config().layout.gap, 5);
  CHECK_EQ(store.config().appearance.borderWidth, 2);

  wl_event_loop* loop = wl_event_loop_create();
  CHECK(loop != nullptr);
  if (loop == nullptr) {
    return;
  }

  int reloads = 0;
  std::unique_ptr<ConfigWatcher> watcher;
  watcher = std::make_unique<ConfigWatcher>(loop, [&] {
    const andromeda::ConfigReloadResult result = andromeda::configLoader().reload();
    if (result.success) {
      ++reloads;
    }
    watcher->watch(store.watchPaths());
  });
  watcher->watch(store.watchPaths());

  tree.writeRoot(9);
  CHECK(dispatchUntil(loop, reloads, 1));
  CHECK_EQ(store.config().layout.gap, 9);

  tree.writeInclude(7);
  CHECK(dispatchUntil(loop, reloads, 2));
  CHECK_EQ(store.config().appearance.borderWidth, 7);

  watcher.reset();
  wl_event_loop_destroy(loop);
}

ANDROMEDA_TEST(aWriteThatAnExplicitReloadAppliedDoesNotReloadAgain) {
  const SymlinkedConfigTree tree;
  const std::string root = tree.root().string();
  ConfigStore& store = andromeda::configStore();
  andromeda::configLoader().load(root.c_str());

  wl_event_loop* loop = wl_event_loop_create();
  CHECK(loop != nullptr);
  if (loop == nullptr) {
    return;
  }

  int events = 0;
  int reloads = 0;
  std::unique_ptr<ConfigWatcher> watcher;
  watcher = std::make_unique<ConfigWatcher>(loop, [&] {
    ++events;
    if (const std::optional<andromeda::ConfigReloadResult> result = andromeda::configLoader().reloadIfChanged();
        result && result->success) {
      ++reloads;
    }
    watcher->watch(store.watchPaths());
  });
  watcher->watch(store.watchPaths());

  tree.writeRoot(9);
  CHECK(dispatchUntil(loop, events, 1));
  CHECK_EQ(reloads, 1);
  CHECK_EQ(store.config().layout.gap, 9);

  // A managed settings write: the writer reloads at once, then the watcher sees its own write.
  tree.writeRoot(11);
  CHECK(andromeda::configLoader().reload().success);
  CHECK(dispatchUntil(loop, events, 2));
  CHECK_EQ(reloads, 1);
  CHECK_EQ(store.config().layout.gap, 11);

  tree.writeInclude(7);
  CHECK(dispatchUntil(loop, events, 3));
  CHECK_EQ(reloads, 2);
  CHECK_EQ(store.config().appearance.borderWidth, 7);

  watcher.reset();
  wl_event_loop_destroy(loop);
}

ANDROMEDA_TEST(aRetargetedSymlinkedConfigDirectoryReloadsFromTheNewTarget) {
  const SymlinkedConfigTree tree;
  const std::string root = tree.root().string();
  ConfigStore& store = andromeda::configStore();
  andromeda::configLoader().load(root.c_str());

  CHECK_EQ(store.config().layout.gap, 5);

  wl_event_loop* loop = wl_event_loop_create();
  CHECK(loop != nullptr);
  if (loop == nullptr) {
    return;
  }

  int reloads = 0;
  std::unique_ptr<ConfigWatcher> watcher;
  watcher = std::make_unique<ConfigWatcher>(loop, [&] {
    const andromeda::ConfigReloadResult result = andromeda::configLoader().reload();
    if (result.success) {
      ++reloads;
    }
    watcher->watch(store.watchPaths());
  });
  watcher->watch(store.watchPaths());

  tree.retarget();
  const bool reloaded = dispatchUntil(loop, reloads, 1);
  CHECK(reloaded);
  if (reloaded) {
    CHECK_EQ(store.config().layout.gap, 13);
  }

  watcher.reset();
  wl_event_loop_destroy(loop);
}

ANDROMEDA_TEST(aNewHigherPriorityUserConfigIsAdoptedWithoutRestart) {
  const DefaultConfigTree tree;
  const ScopedEnvironment configHome("XDG_CONFIG_HOME", tree.userHome().string());
  const ScopedEnvironment configDirs("XDG_CONFIG_DIRS", tree.systemDir().string());

  ConfigStore& store = andromeda::configStore();
  andromeda::configLoader().load(nullptr);

  CHECK_EQ(store.rootPath(), tree.systemConfig());
  CHECK_EQ(store.config().layout.gap, 17);

  wl_event_loop* loop = wl_event_loop_create();
  CHECK(loop != nullptr);
  if (loop == nullptr) {
    return;
  }

  int adoptions = 0;
  std::unique_ptr<ConfigWatcher> watcher;
  watcher = std::make_unique<ConfigWatcher>(loop, [&] {
    const andromeda::ConfigReloadResult result = andromeda::configLoader().reload();
    if (result.success && store.rootPath() == tree.userConfig() && store.config().layout.gap == 19) {
      ++adoptions;
    }
    watcher->watch(store.watchPaths());
  });
  watcher->watch(store.watchPaths());

  tree.writeUser(19);
  CHECK(dispatchUntil(loop, adoptions, 1));

  watcher.reset();
  wl_event_loop_destroy(loop);
}

ANDROMEDA_TEST(aDeletedSymlinkTargetIsRewatchedWhenItReappears) {
  const DefaultConfigTree tree;
  tree.linkUserToTarget(19);
  const ScopedEnvironment configHome("XDG_CONFIG_HOME", tree.userHome().string());
  const ScopedEnvironment configDirs("XDG_CONFIG_DIRS", tree.systemDir().string());

  ConfigStore& store = andromeda::configStore();
  andromeda::configLoader().load(nullptr);

  CHECK_EQ(store.rootPath(), tree.userConfig());
  CHECK_EQ(store.config().layout.gap, 19);

  wl_event_loop* loop = wl_event_loop_create();
  CHECK(loop != nullptr);
  if (loop == nullptr) {
    return;
  }

  int reloads = 0;
  std::unique_ptr<ConfigWatcher> watcher;
  watcher = std::make_unique<ConfigWatcher>(loop, [&] {
    const andromeda::ConfigReloadResult result = andromeda::configLoader().reload();
    if (result.success) {
      ++reloads;
    }
    watcher->watch(store.watchPaths());
  });
  watcher->watch(store.watchPaths());

  tree.removeUserTarget();
  CHECK(dispatchUntil(loop, reloads, 1));
  CHECK_EQ(store.rootPath(), tree.systemConfig());
  CHECK_EQ(store.config().layout.gap, 17);

  tree.writeUserTarget(23);
  const bool reloaded = dispatchUntil(loop, reloads, 2);
  CHECK(reloaded);
  if (reloaded) {
    CHECK_EQ(store.rootPath(), tree.userConfig());
    CHECK_EQ(store.config().layout.gap, 23);
  }

  watcher.reset();
  wl_event_loop_destroy(loop);
}

int main() { return RUN_TESTS(); }
