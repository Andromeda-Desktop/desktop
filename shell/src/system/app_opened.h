#pragma once

#include "protocols/app_opened_log.h"

#include <cstdint>
#include <string>

class CompositorPlatform;

// Writes down the day each app was last in front (protocol/app_opened_log.h). One small write per app and day.
class AppOpened {
public:
  void initialize(CompositorPlatform* platform);
  // The front window may be another one.
  void onFocusChange();

private:
  CompositorPlatform* m_platform = nullptr;
  AppOpenedLog m_log;
  // What was in front at the last look, so that most changes cost nothing.
  std::string m_front;
  std::int64_t m_day = 0;
};
