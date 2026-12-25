#include "capture/code_reader.h"

#include "capture/code_engine.h"
#include "core/log.h"

#include <algorithm>
#include <cstddef>
#include <dlfcn.h>
#include <filesystem>
#include <system_error>
#include <utility>

namespace capture {
  namespace {

    constexpr Logger kLog("codes");
    using Engine = decltype(&engineReadCodes);

    // Beside the program in a build directory, else where it is installed.
    [[nodiscard]] Engine loadEngine() {
      std::error_code ec;
      const std::filesystem::path built =
          std::filesystem::read_symlink("/proc/self/exe", ec).parent_path() / "andromeda-codes.so";
      const std::filesystem::path installed =
          std::filesystem::path(NOCTALIA_INSTALL_PREFIX) / NOCTALIA_INSTALL_LIBDIR / "noctalia/andromeda-codes.so";
      const std::filesystem::path& path = !ec && std::filesystem::exists(built, ec) ? built : installed;
      void* module = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
      if (module == nullptr) {
        kLog.warn("codes can't be read: {}", dlerror());
        return nullptr;
      }
      return reinterpret_cast<Engine>(dlsym(module, "engineReadCodes"));
    }

  } // namespace

  std::expected<std::vector<ReadCode>, CodeReadError>
  readCodes(const ScreencopyImage& picture, std::optional<PictureArea> area, std::stop_token stop) {
    // ZXing is a few megabytes that most sessions never need. Once loaded it stays.
    static const Engine engine = loadEngine();
    if (engine == nullptr) {
      return std::unexpected(CodeReadError::Unavailable);
    }
    return engine(picture, area, stop);
  }

  std::optional<WebAddress> webAddress(std::string_view text) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    const auto startsWith = [&](std::string_view prefix) {
      return text.size() > prefix.size() && std::ranges::equal(text.substr(0, prefix.size()), prefix, {}, lower);
    };
    std::size_t hostStart = 0;
    if (startsWith("https://")) {
      hostStart = 8;
    } else if (startsWith("http://")) {
      hostStart = 7;
    } else {
      return std::nullopt;
    }
    if (!std::ranges::all_of(text, [](char c) { return c > ' ' && c <= '~' && c != '\\'; })) {
      return std::nullopt;
    }
    const std::string_view rest = text.substr(hostStart);
    std::string_view host = rest.substr(0, rest.find_first_of("/?#"));
    if (host.contains('@')) {
      return std::nullopt;
    }
    if (const std::size_t port = host.starts_with('[') ? host.find(':', host.find(']')) : host.find(':');
        port != std::string_view::npos) {
      host = host.substr(0, port);
    }
    if (host.empty()) {
      return std::nullopt;
    }
    WebAddress address{.full = std::string(text), .host = std::string(host)};
    std::ranges::transform(address.host, address.host.begin(), lower);
    return address;
  }

} // namespace capture
