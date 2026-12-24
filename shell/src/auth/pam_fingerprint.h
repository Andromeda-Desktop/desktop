#pragma once

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string>
#include <string_view>

// Finds pam_fprintd in the auth part of a PAM stack that can also go on without a finger, as Debian's
// pam-auth-update adds it to common-auth ("[success=2 default=ignore] pam_fprintd.so"). A `required` one is the
// administrator's second factor and does not count.
namespace pam_fingerprint {

  [[nodiscard]] inline bool goesOnWithoutFinger(std::string_view control) {
    return control.starts_with('[') ? control.contains("default=ignore")
                                    : control == "sufficient" || control == "optional";
  }

  // `dirs` in the order libpam looks: the first one that has the service counts.
  [[nodiscard]] inline bool
  optionalIn(std::initializer_list<std::filesystem::path> dirs, const std::string& service, int depth = 0) {
    if (depth > 8 || service.empty() || service.contains('/')) {
      return false;
    }
    std::ifstream file;
    for (const auto& dir : dirs) {
      file.open(dir / service);
      if (file.is_open()) {
        break;
      }
      file.clear();
    }
    for (std::string line; std::getline(file, line);) {
      line.resize(std::min(line.find('#'), line.size()));
      std::istringstream words(line);
      std::string type;
      std::string control;
      std::string module;
      words >> type >> control;
      if (type == "@include") {
        if (optionalIn(dirs, control, depth + 1)) {
          return true;
        }
        continue;
      }
      if (type != "auth" && type != "-auth") {
        continue;
      }
      if (control.starts_with('[')) {
        for (std::string part; !control.ends_with(']') && words >> part;) {
          control += " " + part;
        }
      }
      words >> module;
      if (control == "include" || control == "substack") {
        if (optionalIn(dirs, module, depth + 1)) {
          return true;
        }
      } else if (module.contains("pam_fprintd") && goesOnWithoutFinger(control)) {
        return true;
      }
    }
    return false;
  }

} // namespace pam_fingerprint
