#pragma once

#include "system/accessibility_bus.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <vector>

// Tells the screen magnifier where the focused control and the text caret are, from the events of the accessibility
// bus. It reads rectangles only, never text, and is detached from the bus while nothing is wanted.
class AccessibilityFollow final : public AccessibilityBus::Client {
public:
  // A rectangle in the coordinates of its window; `source` is one dsk_shell_v1 zoom_source bit.
  using Report = std::function<void(
      std::uint32_t source, std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height
  )>;

  AccessibilityFollow(AccessibilityBus& bus, Report report) : m_bus(bus), m_report(std::move(report)) {}
  ~AccessibilityFollow();
  AccessibilityFollow(const AccessibilityFollow&) = delete;
  AccessibilityFollow& operator=(const AccessibilityFollow&) = delete;

  // `sources`: dsk_shell_v1 zoom_source bits; none detaches.
  void setSources(sdbus::IConnection& sessionBus, std::uint32_t sources);

  void accessibilityConnected(sdbus::IConnection& bus) override;
  void accessibilityRegistryStarted() override;
  void accessibilityDisconnected() override;

private:
  struct Object {
    std::string app; // bus name
    std::string path;
    [[nodiscard]] bool empty() const { return app.empty(); }
  };

  void stop();
  void onStateChanged(sdbus::Message message);
  void onCaretMoved(sdbus::Message message);
  void onWindow(sdbus::Message message);
  void reportFocus(const Object& object);
  void reportCaret(const Object& object, std::int32_t offset);
  // `after`: `offset` is the character before the caret, which lies past it.
  void queryCaret(std::int32_t offset, bool after);
  void send(std::uint32_t source, std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height);

  AccessibilityBus& m_bus;
  Report m_report;
  std::uint32_t m_sources = 0;
  sdbus::IConnection* m_connection = nullptr;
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
