#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace sdbus {
  class IConnection;
  class IProxy;
  class Variant;
} // namespace sdbus

namespace xdpu {

  // "Remember for this app": the share an app starts with next time, kept by the portal because browsers drop their
  // restore tokens when they quit. One entry per app in the permission store's screencast table, next to the
  // frontend's tokens, so Settings lists and revokes both.
  class ShareGrants {
  public:
    explicit ShareGrants(sdbus::IConnection& connection);
    ~ShareGrants();

    ShareGrants(const ShareGrants&) = delete;
    ShareGrants& operator=(const ShareGrants&) = delete;

    // The ScreenCast restore data saved for `appId`, or nullopt.
    void load(const std::string& appId, std::function<void(std::optional<sdbus::Variant>)> done);
    void save(const std::string& appId, const sdbus::Variant& restoreData);
    void forget(const std::string& appId);

  private:
    std::unique_ptr<sdbus::IProxy> m_store;
  };

} // namespace xdpu
