#include "system/desktop_file_consent.h"

#include "app_catalog/desktop_entry.h"
#include "core/log.h"
#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <sodium.h>
#include <sstream>
#include <vector>

namespace desktop_file_consent {

  namespace {

    namespace fs = std::filesystem;

    constexpr Logger kLog("desktop-file");
    constexpr std::size_t kMaxFile = 1024 * 1024;
    constexpr std::size_t kMaxAllowed = 1000;

    fs::path recordFile() { return fs::path(xdg::stateHome()) / "andromeda" / "allowed-desktop-files"; }

    std::vector<std::string> readRecord() {
      std::string text;
      if (auto pending = andromeda::pendingFileText(recordFile())) {
        text = std::move(*pending);
      } else if (std::ifstream in(recordFile()); in) {
        text.assign(std::istreambuf_iterator<char>(in), {});
      }
      std::vector<std::string> keys;
      std::istringstream lines(text);
      for (std::string line; std::getline(lines, line);) {
        if (!line.empty()) {
          keys.push_back(std::move(line));
        }
      }
      return keys;
    }

    std::vector<fs::path> applicationDirs() {
      std::vector<fs::path> dirs;
      if (const std::string home = xdg::dataHome(); !home.empty()) {
        dirs.push_back((fs::path(home) / "applications").lexically_normal());
      }
      for (const std::string& dir : xdg::dataDirs()) {
        dirs.push_back((fs::path(dir) / "applications").lexically_normal());
      }
      return dirs;
    }

    bool linksToInstalled(const fs::path& file, const std::vector<fs::path>& dirs) {
      std::error_code ec;
      const fs::path target = fs::read_symlink(file, ec);
      if (ec) {
        return false;
      }
      const fs::path folder = (file.parent_path() / target).lexically_normal().parent_path();
      return std::ranges::contains(dirs, folder);
    }

    bool startsTheSame(const DesktopEntry& a, const DesktopEntry& b) {
      return a.exec == b.exec
          && a.workingDir == b.workingDir
          && a.terminal == b.terminal
          && a.dbusActivatable == b.dbusActivatable;
    }

  } // namespace

  std::optional<std::string> contentKey(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
      return std::nullopt;
    }
    std::string content(kMaxFile + 1, '\0');
    in.read(content.data(), static_cast<std::streamsize>(content.size()));
    content.resize(static_cast<std::size_t>(in.gcount()));
    if (content.empty() || content.size() > kMaxFile) {
      return std::nullopt;
    }
    std::array<unsigned char, crypto_generichash_BYTES> hash{};
    crypto_generichash(
        hash.data(), hash.size(), reinterpret_cast<const unsigned char*>(content.data()), content.size(), nullptr, 0
    );
    std::string hex(hash.size() * 2 + 1, '\0');
    sodium_bin2hex(hex.data(), hex.size(), hash.data(), hash.size());
    hex.pop_back();
    return hex;
  }

  bool allowed(const fs::path& file) {
    const std::vector<fs::path> dirs = applicationDirs();
    if (linksToInstalled(file, dirs)) {
      return true;
    }
    if (const auto entry = loadDesktopFile(file)) {
      for (const fs::path& dir : dirs) {
        const auto installed = loadDesktopFile(dir / file.filename());
        if (installed.has_value() && startsTheSame(*entry, *installed)) {
          return true;
        }
      }
    }
    const auto key = contentKey(file);
    return key.has_value() && std::ranges::contains(readRecord(), *key);
  }

  void allow(const std::string& key) {
    std::vector<std::string> keys = readRecord();
    if (std::ranges::contains(keys, key)) {
      return;
    }
    keys.push_back(key);
    if (keys.size() > kMaxAllowed) {
      keys.erase(keys.begin(), keys.end() - static_cast<std::ptrdiff_t>(kMaxAllowed));
    }
    std::string text;
    for (const std::string& line : keys) {
      text += line + '\n';
    }
    const auto writePrivate = [](const fs::path& path, const std::string& record) {
      return andromeda::writeFileReplacing(path, record, {.fileMode = 0600, .synced = true});
    };
    andromeda::writeFileAsync(recordFile(), std::move(text), writePrivate, [](bool ok) {
      if (!ok) {
        kLog.warn("cannot keep that a desktop file is allowed");
      }
    });
  }

} // namespace desktop_file_consent
