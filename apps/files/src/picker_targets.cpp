#include "picker_targets.h"

#include "protocols/xdg_dirs.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <format>
#include <gio/gio.h>
#include <set>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace pickerTargets {
  namespace {
    class Directory {
    public:
      explicit Directory(const std::filesystem::path& folder) : fd(::open(folder.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC)) {}
      ~Directory() {
        if (fd >= 0)
          (void)::close(fd);
      }
      Directory(const Directory&) = delete;
      Directory& operator=(const Directory&) = delete;
      const int fd;
    };

    std::string caseKey(std::string_view name) {
      // A batch must not return alternate spellings of the same name on a case-insensitive mount.
      if (!g_utf8_validate(name.data(), static_cast<gssize>(name.size()), nullptr))
        return std::string(name);
      gchar* folded = g_utf8_casefold(name.data(), static_cast<gssize>(name.size()));
      gchar* normalized = g_utf8_normalize(folded, -1, G_NORMALIZE_NFC);
      std::string key = normalized ? normalized : folded;
      g_free(normalized);
      g_free(folded);
      return key;
    }

    bool valid(const std::filesystem::path& name, std::size_t limit) {
      const auto& text = name.native();
      return !text.empty() && text != "." && text != ".." && text.size() <= limit
          && text.find('/') == std::string::npos && text.find('\0') == std::string::npos;
    }

    bool present(int dir, const std::string& name, bool& failed) {
      struct stat st{};
      if (::fstatat(dir, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0)
        return true;
      if (errno != ENOENT)
        failed = true;
      return false;
    }

    std::string suffixed(const std::filesystem::path& name, int number, std::size_t limit) {
      std::string suffix = std::format(" ({}){}", number, name.extension().native());
      if (suffix.size() >= limit)
        return {};
      const std::string stem = name.stem().native();
      std::size_t bytes = std::min(stem.size(), limit - suffix.size());
      if (g_utf8_validate(stem.c_str(), static_cast<gssize>(stem.size()), nullptr)) {
        while (bytes < stem.size() && (static_cast<unsigned char>(stem[bytes]) & 0xc0U) == 0x80U)
          --bytes;
      }
      return bytes == 0 ? std::string() : stem.substr(0, bytes) + suffix;
    }
  } // namespace

  static std::optional<std::vector<std::filesystem::path>>
  plan(const std::filesystem::path& folder, std::span<const std::filesystem::path> names, bool copyOnly) {
    if (!folder.is_absolute() || names.empty())
      return {};
    const Directory opened(folder);
    struct stat directory{};
    if (::fstat(opened.fd, &directory) != 0)
      return {};
    const long maxName = ::fpathconf(opened.fd, _PC_NAME_MAX);
    const std::size_t limit = maxName > 0 ? static_cast<std::size_t>(maxName) : 255;
    std::set<std::string> originals;
    for (const auto& name : names) {
      if (!valid(name, limit))
        return {};
      originals.insert(caseKey(name.native()));
    }

    bool failed = false;
    std::set<std::string> chosen;
    std::vector<std::filesystem::path> paths;
    paths.reserve(names.size());
    for (const auto& name : names) {
      int number = copyOnly ? 2 : 1;
      std::string candidate = copyOnly ? suffixed(name, number, limit) : name.native();
      if (candidate.empty())
        return {};
      for (;;) {
        const std::string key = caseKey(candidate);
        const bool reserved = chosen.contains(key) || (number > 1 && originals.contains(key));
        const bool occupied = present(opened.fd, candidate, failed);
        if (failed)
          return {};
        if (!reserved && !occupied) {
          chosen.insert(key);
          paths.push_back(folder / candidate);
          break;
        }
        constexpr int kMaxSuffix = 4096;
        if (++number > kMaxSuffix)
          return {};
        candidate = suffixed(name, number, limit);
        if (candidate.empty())
          return {};
      }
    }
    struct stat current{};
    if (::stat(folder.c_str(), &current) != 0 || directory.st_dev != current.st_dev || directory.st_ino != current.st_ino)
      return {};
    return paths;
  }
  std::optional<std::vector<std::filesystem::path>>
  forBatch(const std::filesystem::path& folder, std::span<const std::filesystem::path> names) {
    return plan(folder, names, false);
  }

  std::optional<std::filesystem::path>
  forCopy(const std::filesystem::path& folder, const std::filesystem::path& originalName) {
    auto options = plan(folder, std::array{originalName}, true);
    return options ? std::optional{std::move(options->front())} : std::nullopt;
  }

  bool hiddenPlace(const std::filesystem::path& path) {
    std::error_code ec;
    const auto real = [&ec](const std::filesystem::path& p) { return std::filesystem::weakly_canonical(p, ec); };
    const auto below = [](const std::filesystem::path& p, const std::filesystem::path& dir) {
      return !dir.empty() && std::ranges::mismatch(dir, p).in1 == dir.end();
    };
    const auto hidden = [&](const std::filesystem::path& target, const std::filesystem::path& home,
                            const std::filesystem::path& config, const std::filesystem::path& data) {
      return below(target, config) || below(target, data)
          || (below(target, home) && std::ranges::any_of(target.lexically_relative(home), [](const auto& part) {
                return part.native().size() > 1 && part.native().starts_with('.');
              }));
    };
    // As it is written and as it is reached: ~/.bashrc may be a link to a folder in plain sight, and the other way round.
    const std::filesystem::path home = xdg::home();
    const std::filesystem::path config = xdg::configHome();
    const std::filesystem::path data = xdg::dataHome();
    return hidden(path.lexically_normal(), home, config, data)
        || hidden(real(path), real(home), real(config), real(data));
  }
} // namespace pickerTargets
