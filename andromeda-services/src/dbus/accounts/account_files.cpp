#include "dbus/accounts/account_files.h"

#include <array>
#include <filesystem>
#include <pwd.h>
#include <string_view>
#include <system_error>

std::string accountPicturePath(const std::string& login, const std::string& home) {
  std::error_code ec;
  if (!login.empty() && login.find('/') == std::string::npos) {
    const std::filesystem::path icon = std::filesystem::path("/var/lib/AccountsService/icons") / login;
    if (std::filesystem::is_regular_file(icon, ec)) {
      return icon.string();
    }
  }
  if (!home.empty()) {
    const std::filesystem::path face = std::filesystem::path(home) / ".face";
    if (std::filesystem::is_regular_file(face, ec)) {
      return face.string();
    }
  }
  return {};
}

std::string accountRealName(uid_t uid) {
  passwd pwd{};
  passwd* result = nullptr;
  std::array<char, 4096> buffer{};
  if (getpwuid_r(uid, &pwd, buffer.data(), buffer.size(), &result) != 0 || result == nullptr
      || result->pw_gecos == nullptr) {
    return {};
  }
  const std::string_view gecos = result->pw_gecos;
  return std::string(gecos.substr(0, gecos.find(',')));
}
