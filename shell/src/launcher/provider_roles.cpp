#include "launcher/provider_roles.h"

std::string LauncherAppRole::actionResultId(std::string_view desktopEntryPath, std::string_view desktopActionId) {
  constexpr std::string_view prefix = "desktop-action:";
  const std::string pathLength = std::to_string(desktopEntryPath.size());
  std::string result;
  result.reserve(prefix.size() + pathLength.size() + 2 + desktopEntryPath.size() + desktopActionId.size());
  result.append(prefix);
  result.append(pathLength);
  result.push_back(':');
  result.append(desktopEntryPath);
  result.push_back(':');
  result.append(desktopActionId);
  return result;
}
