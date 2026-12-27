#pragma once

#include <cstdint>
#include <functional>
#include <string>

struct ConfigNotice {
  std::string title;
  std::string body;
  bool critical = false;
};

struct ConfigNotices {
  std::function<std::uint32_t(ConfigNotice)> show;
  std::function<void(std::uint32_t)> close;
};
