#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sdbus {
  class IConnection;
  class IProxy;
} // namespace sdbus

struct DbusMenuNode {
  std::int32_t id = 0;
  std::string label;
  // Shortcut text as the board shows it ("Ctrl+Shift+Z").
  std::string shortcut;
  bool enabled = true;
  bool visible = true;
  bool separator = false;
  bool submenu = false;
  bool checkmark = false;
  bool radio = false;
  std::int32_t toggleState = -1;
  std::vector<DbusMenuNode> children;
};

// One window's menubar for the top bar, whatever channel it comes over.
class AppMenuSource {
public:
  virtual ~AppMenuSource() = default;
  [[nodiscard]] virtual const DbusMenuNode& root() const noexcept = 0;
  [[nodiscard]] virtual bool loaded() const noexcept = 0;
  // A menu opens or closes: an app may fill it in first (dbusmenu AboutToShow).
  using Ready = std::function<void(const DbusMenuNode&)>;
  virtual void prepare(const DbusMenuNode& menu, Ready ready) { ready(menu); }
  // The menus' rows come with prepare() and not before.
  [[nodiscard]] virtual bool fillsOnOpen() const noexcept { return false; }
  virtual void retryLoad() {}
  virtual void closed(std::int32_t /*id*/) {}
  virtual void activate(std::int32_t id) = 0;
};

// The bar opens one level at a time. Launcher search needs the tree.
class DbusMenuClient : public AppMenuSource {
public:
  enum class Depth : std::int32_t { Children = 1, Tree = -1 };

  DbusMenuClient(sdbus::IConnection& bus, std::string service, std::string path, std::function<void()> onChanged,
                 Depth depth = Depth::Children);
  ~DbusMenuClient() override;
  DbusMenuClient(const DbusMenuClient&) = delete;
  DbusMenuClient& operator=(const DbusMenuClient&) = delete;

  [[nodiscard]] const DbusMenuNode& root() const noexcept override { return m_root; }
  [[nodiscard]] bool loaded() const noexcept override { return m_loaded; }
  [[nodiscard]] const std::string& service() const noexcept { return m_service; }
  [[nodiscard]] const std::string& path() const noexcept { return m_path; }
  void prepare(const DbusMenuNode& menu, Ready ready) override;
  [[nodiscard]] bool fillsOnOpen() const noexcept override { return true; }
  void retryLoad() override;
  void closed(std::int32_t id) override;
  void activate(std::int32_t id) override;

private:
  using LayoutReply = std::function<void(std::optional<DbusMenuNode>)>;
  // First: a short wait, then one long wait after a NoReply (an app still starting). Once: a short wait only, for a
  // menu the user is waiting to see.
  enum class Attempt : std::uint8_t { First, Retry, Once };
  void getLayout(std::int32_t id, LayoutReply reply, Attempt attempt = Attempt::First);
  void load();
  void event(std::int32_t id, const char* name);

  std::string m_service;
  std::string m_path;
  std::function<void()> m_onChanged;
  Depth m_depth;
  std::unique_ptr<sdbus::IProxy> m_proxy;
  DbusMenuNode m_root;
  bool m_loaded = false;
  bool m_loading = false;
  bool m_invalidated = false;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
