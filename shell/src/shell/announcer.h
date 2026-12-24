#pragma once

#include "core/timer_manager.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <string_view>

struct OsdContent;

// What the shell says to a screen reader (rulebook 11): only what is on the screen, with what it hides hidden.
// Critical notifications interrupt; everything else is polite.
class Announcer {
public:
  static Announcer& instance();

  // Nothing is said while `hidden` holds: the screen does not show the shell (a locked session).
  void setHidden(std::function<bool()> hidden) { m_hidden = std::move(hidden); }

  // The banner the island shows: said once, however often it comes back from behind something else.
  void banner(std::uint32_t id, std::string_view title, std::string_view body, bool critical);
  // An island activity that starts or changes what it says; a repeat of the last is not said.
  void status(std::string_view text);
  // An OSD the island took; a held key says only where it ends.
  void osd(const OsdContent& content);

private:
  [[nodiscard]] bool listening() const;
  void say(std::string_view text, bool assertive);

  std::function<bool()> m_hidden;
  std::deque<std::string> m_banners; // the last said, each with its notification id
  std::string m_status;
  std::string m_osd;
  Timer m_osdTimer;
};
