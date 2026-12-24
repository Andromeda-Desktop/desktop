#pragma once

#include <algorithm>
#include <pwd.h>
#include <string>
#include <string_view>
#include <vector>

struct UserEntry {
  std::string login;
  std::string display;
};

// The accounts the greeter offers: UID 1000-59999 with a login shell. Main thread only (getpwent).
[[nodiscard]] inline std::vector<UserEntry> listUsers() {
  std::vector<UserEntry> users;
  setpwent();
  while (const passwd* pw = getpwent()) {
    const std::string_view shell = pw->pw_shell != nullptr ? pw->pw_shell : "";
    if (pw->pw_uid < 1000 || pw->pw_uid >= 60000 || shell.ends_with("nologin") || shell.ends_with("false")) {
      continue;
    }
    std::string gecos = pw->pw_gecos != nullptr ? pw->pw_gecos : "";
    gecos = gecos.substr(0, gecos.find(','));
    users.push_back({pw->pw_name, gecos.empty() ? pw->pw_name : gecos});
  }
  endpwent();
  std::ranges::sort(users, {}, &UserEntry::login);
  return users;
}
