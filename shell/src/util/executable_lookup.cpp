#include "util/executable_lookup.h"

#include "util/string_utils.h"

#include <algorithm>
#include <cstdlib>
#include <format>
#include <string_view>
#include <unistd.h>

bool executableExists(const std::string& program) {
  if (program.contains('/')) {
    return ::access(program.c_str(), X_OK) == 0;
  }
  const char* path = std::getenv("PATH");
  return std::ranges::any_of(
      StringUtils::split(path != nullptr ? path : "/usr/local/bin:/usr/bin", ':'), [&](std::string_view dir) {
        return !dir.empty() && ::access(std::format("{}/{}", dir, program).c_str(), X_OK) == 0;
      }
  );
}
