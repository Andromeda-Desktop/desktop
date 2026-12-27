#include "idle/away_cameras.h"

#include "core/blocking_pool.h"
#include "core/log.h"
#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"
#include "system/cgroup_stats.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string_view>
#include <system_error>
#include <utility>

namespace {

  constexpr Logger kLog("away");

  // The frozen units, one per line: a shell that restarts meanwhile must still free them.
  std::filesystem::path statePath() {
    const std::string runtime = xdg::runtimeDir();
    return runtime.empty() ? std::filesystem::path{} : std::filesystem::path(runtime) / "andromeda/away-cameras";
  }

  // Only apps: never the desktop's own services, which hold cameras for the apps (PipeWire).
  std::vector<std::string> appUnits(const std::vector<std::uint32_t>& pids) {
    std::vector<std::string> units;
    for (const std::uint32_t pid : pids) {
      std::string unit = unitForPid(static_cast<int>(pid));
      if (unit.starts_with("app-") && !std::ranges::contains(units, unit)) {
        units.push_back(std::move(unit));
      }
    }
    return units;
  }

} // namespace

std::vector<std::uint32_t> cameraHolders(const std::filesystem::path& proc) {
  std::vector<std::uint32_t> holders;
  std::error_code ec;
  for (const auto& process : std::filesystem::directory_iterator(proc, ec)) {
    const std::string name = process.path().filename().string();
    std::uint32_t pid = 0;
    if (std::from_chars(name.data(), name.data() + name.size(), pid).ptr != name.data() + name.size()) {
      continue;
    }
    std::error_code fdError; // another user's process, or one that ended
    std::filesystem::directory_iterator fds(process.path() / "fd", fdError);
    for (; !fdError && fds != std::filesystem::directory_iterator{}; fds.increment(fdError)) {
      std::error_code linkError;
      if (std::filesystem::read_symlink(fds->path(), linkError).string().starts_with("/dev/video")) {
        holders.push_back(pid);
        break;
      }
    }
  }
  return holders;
}

std::vector<std::string> withListedUnits(std::vector<std::string> units, const std::filesystem::path& state) {
  std::ifstream listed(state);
  for (std::string unit; std::getline(listed, unit);) {
    if (!std::ranges::contains(units, unit)) {
      units.push_back(std::move(unit));
    }
  }
  return units;
}

AwayCameras::AwayCameras(sdbus::IConnection& userBus)
    : m_systemd(sdbus::createProxy(
          userBus, sdbus::ServiceName{"org.freedesktop.systemd1"}, sdbus::ObjectPath{"/org/freedesktop/systemd1"}
      )) {}

AwayCameras::~AwayCameras() = default;

void AwayCameras::setAway(bool away, std::vector<std::uint32_t> clients) {
  m_away = away;
  const std::filesystem::path path = statePath();
  if (path.empty()) {
    return;
  }
  if (!away) {
    std::ifstream state(path);
    for (std::string unit; std::getline(state, unit);) {
      call("ThawUnit", unit);
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
    return;
  }
  BlockingPool::instance().run<std::vector<std::string>>(
      std::weak_ptr<const void>(m_alive),
      [clients = std::move(clients)] {
        std::vector<std::uint32_t> pids = cameraHolders("/proc");
        pids.insert(pids.end(), clients.begin(), clients.end());
        return appUnits(pids);
      },
      [this, path](std::vector<std::string> units) {
        if (!m_away || units.empty()) {
          return;
        }
        std::string text;
        for (const std::string& unit : withListedUnits(units, path)) {
          text += unit + '\n';
        }
        // Written first: an app that nothing would free again must not be stopped.
        if (!andromeda::writeFileReplacing(path, text)) {
          kLog.warn("cannot save the apps that hold a camera; they go on");
          return;
        }
        for (const std::string& unit : units) {
          kLog.info("{} holds a camera: it stands still until this user is back", unit);
          call("FreezeUnit", unit);
        }
      }
  );
}

void AwayCameras::call(const char* method, const std::string& unit) {
  m_systemd->callMethodAsync(method)
      .onInterface("org.freedesktop.systemd1.Manager")
      .withArguments(unit)
      .uponReplyInvoke([method, unit](std::optional<sdbus::Error> error) {
        if (error) {
          kLog.warn("{} {}: {}", method, unit, error->what());
        }
      });
}
