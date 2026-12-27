#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace sdbus {
  class IConnection;
  class IProxy;
} // namespace sdbus

// Switch user: an app that films must not go on filming the next person at the screen. While this session is away, the
// apps that hold a camera stand still (systemd's freezer); they go on when their person is back.
class AwayCameras {
public:
  explicit AwayCameras(sdbus::IConnection& userBus);
  ~AwayCameras();

  AwayCameras(const AwayCameras&) = delete;
  AwayCameras& operator=(const AwayCameras&) = delete;

  // `clients`: processes that get a camera through PipeWire. false also frees what an earlier shell left standing still.
  void setAway(bool away, std::vector<std::uint32_t> clients = {});

private:
  void call(const char* method, const std::string& unit);

  std::unique_ptr<sdbus::IProxy> m_systemd;
  bool m_away = false;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};

// The processes that have a /dev/video* open, of those whose files this user can read in `proc`.
[[nodiscard]] std::vector<std::uint32_t> cameraHolders(const std::filesystem::path& proc);

// `units` and those that `state` lists already: a shell that starts while its person is away adds to the list of the
// one before it, whose units may not show up as camera holders again.
[[nodiscard]] std::vector<std::string>
withListedUnits(std::vector<std::string> units, const std::filesystem::path& state);
