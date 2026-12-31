#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// How a program is pointed at andromeda-proxy, the relay on 127.0.0.1: one rule for the shell and the compositor.
namespace relay_proxy {

  using Environment = std::vector<std::pair<const char*, std::string>>;

  // What to set for a child so that it uses the relay at `address`: nothing when that is empty or this process's
  // environment names another proxy. An own list of direct hosts is kept.
  [[nodiscard]] inline Environment environment(const std::string& address) {
    constexpr std::array kProxy{"http_proxy", "HTTP_PROXY", "https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY"};
    constexpr std::array kDirect{"no_proxy", "NO_PROXY"};
    constexpr std::string_view kOwnMachine = "localhost,127.0.0.1,::1";
    Environment env;
    const auto foreign = [&address](const char* name) {
      const char* value = std::getenv(name);
      return value != nullptr && *value != '\0' && address != value;
    };
    if (address.empty() || std::ranges::any_of(kProxy, foreign)) {
      return env;
    }
    for (const char* name : kProxy) {
      env.emplace_back(name, address);
    }
    for (const char* name : kDirect) {
      const char* value = std::getenv(name);
      if (value == nullptr || *value == '\0' || kOwnMachine == value) {
        env.emplace_back(name, kOwnMachine);
      }
    }
    return env;
  }

  // The address in the content of the relay's address file, which is exactly http://127.0.0.1:<port> and at most the
  // ending newline; anything else gives an empty one.
  [[nodiscard]] inline std::string fileAddress(std::string_view content) {
    constexpr std::string_view kStart = "http://127.0.0.1:";
    if (content.ends_with('\n')) {
      content.remove_suffix(1);
    }
    if (!content.starts_with(kStart)) {
      return {};
    }
    const std::string_view digits = content.substr(kStart.size());
    std::uint16_t port = 0;
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), port);
    if (error != std::errc{} || end != digits.data() + digits.size() || digits.front() == '0') {
      return {};
    }
    return std::string(content);
  }

} // namespace relay_proxy
