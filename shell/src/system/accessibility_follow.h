#pragma once

#include "core/poll_source.h"
#include "dbus/name_owner_watch.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <vector>

// Tells the screen magnifier where the focused control and the text caret are, from the events of the accessibility
// bus. It reads rectangles only, never text, and holds no connection while nothing is wanted.
class AccessibilityFollow final : public PollSource {
public:
  // A rectangle in the coordinates of its window; `source` is one dsk_shell_v1 zoom_source bit.
  using Report = std::function<void(
      std::uint32_t source, std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height
  )>;

  explicit AccessibilityFollow(Report report) : m_report(std::move(report)) {}
  ~AccessibilityFollow() override;
  AccessibilityFollow(const AccessibilityFollow&) = delete;
  AccessibilityFollow& operator=(const AccessibilityFollow&) = delete;

  // `sources`: dsk_shell_v1 zoom_source bits; none disconnects.
  void setSources(sdbus::IConnection& sessionBus, std::uint32_t sources);

  [[nodiscard]] int pollTimeoutMs() const override;
  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override;

private:
  struct Object {
    std::string app; // bus name
    std::string path;
    [[nodiscard]] bool empty() const { return app.empty(); }
  };

  void start();
  void disconnect();
  void stop();
  void enableAccessibility();
  void connect(const std::string& address);
  void listen();
  void registerEvents();
  // Finds out whether anyone else listens to the accessibility bus.
  void queryListeners();
  void onRegistryChanged(sdbus::Message message);
  void onStateChanged(sdbus::Message message);
  void onCaretMoved(sdbus::Message message);
  void onWindow(sdbus::Message message);
  void reportFocus(const Object& object);
  void reportCaret(const Object& object, std::int32_t offset);
  // `after`: `offset` is the character before the caret, which lies past it.
  void queryCaret(std::int32_t offset, bool after);
  void send(std::uint32_t source, std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height);

  Report m_report;
  std::uint32_t m_sources = 0;
  // Replies of an earlier connection are dropped.
  std::uint64_t m_generation = 0;
  // This listener turned org.a11y.Status IsEnabled on, so it turns it off again unless m_shared.
  bool m_enabledHere = false;
  // Another listener, such as a screen reader, is registered.
  bool m_shared = false;
  std::unique_ptr<sdbus::IProxy> m_status;
  NameOwnerWatch m_busWatch;
  std::unique_ptr<sdbus::IConnection> m_connection;
  NameOwnerWatch m_registryWatch;
  std::unique_ptr<sdbus::IProxy> m_registry;
  std::vector<sdbus::Slot> m_matches;
  // One query per source in flight: a newer one replaces its proxy, which drops the older reply.
  std::unique_ptr<sdbus::IProxy> m_focusQuery;
  std::unique_ptr<sdbus::IProxy> m_caretQuery;
  std::unique_ptr<sdbus::IProxy> m_stateQuery;
  Object m_focused;
  // A focus heard from an app that is not active yet; its window may be activated right after.
  Object m_early;
  std::string m_activeApp;
};
