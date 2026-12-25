#include "shell/settings/settings_color_profiles.h"

#include "protocols/xdg_dirs.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <fstream>
#include <iterator>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>

namespace settings {

  namespace fs = std::filesystem;

  namespace {
    // The offsets of ICC.1:2010, section 7.
    constexpr std::size_t kHeader = 128;
    constexpr std::size_t kClassAt = 12;
    constexpr std::size_t kColorSpaceAt = 16;
    constexpr std::size_t kSignatureAt = 36;
    constexpr std::size_t kTagSize = 12;
    constexpr std::uint32_t kMostTags = 100;
    constexpr std::uint32_t kLongestText = 64U * 1024U;
    constexpr std::size_t kLongestName = 200;
    constexpr std::uintmax_t kLargestFile = 16U * 1024U * 1024U;
    constexpr std::size_t kMostProfiles = 200;

    struct Description {
      bool screen = false; // else a working space
      std::string name;
    };

    std::uint32_t number(std::string_view data, std::size_t at) {
      std::uint32_t value = 0;
      for (std::size_t i = 0; i < 4; ++i) {
        value = value << 8U | static_cast<unsigned char>(data[at + i]);
      }
      return value;
    }

    std::string readPart(std::ifstream& file, std::uint32_t at, std::uint32_t size) {
      std::string data(size, '\0');
      file.clear();
      file.seekg(at);
      file.read(data.data(), static_cast<std::streamsize>(size));
      data.resize(static_cast<std::size_t>(std::max<std::streamsize>(file.gcount(), 0)));
      return data;
    }

    void appendUtf8(std::string& out, std::uint32_t code) {
      const auto put = [&out](std::uint32_t byte) { out += static_cast<char>(byte); };
      if (code < 0x80U) {
        put(code);
      } else if (code < 0x800U) {
        put(0xC0U | code >> 6U);
        put(0x80U | (code & 0x3FU));
      } else if (code < 0x10000U) {
        put(0xE0U | code >> 12U);
        put(0x80U | (code >> 6U & 0x3FU));
        put(0x80U | (code & 0x3FU));
      } else {
        put(0xF0U | code >> 18U);
        put(0x80U | (code >> 12U & 0x3FU));
        put(0x80U | (code >> 6U & 0x3FU));
        put(0x80U | (code & 0x3FU));
      }
    }

    std::string fromUtf16(std::string_view data) {
      std::string out;
      const auto unit = [data](std::size_t at) -> std::uint32_t {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(data[at])) << 8U
            | static_cast<unsigned char>(data[at + 1]);
      };
      for (std::size_t at = 0; at + 1 < data.size(); at += 2) {
        std::uint32_t code = unit(at);
        if (code >= 0xD800U && code < 0xDC00U && at + 3 < data.size()) {
          const std::uint32_t low = unit(at + 2);
          if (low >= 0xDC00U && low < 0xE000U) {
            code = 0x10000U + ((code - 0xD800U) << 10U) + (low - 0xDC00U);
            at += 2;
          }
        }
        if (code >= 0xD800U && code < 0xE000U) {
          code = 0xFFFDU;
        }
        appendUtf8(out, code);
      }
      return out;
    }

    // One readable line of at most kLongestName bytes.
    std::string tidy(std::string text) {
      text.resize(std::min(text.find('\0'), text.size()));
      std::ranges::replace_if(text, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7F; }, ' ');
      const std::size_t first = text.find_first_not_of(' ');
      if (first == std::string::npos) {
        return {};
      }
      text = text.substr(first, text.find_last_not_of(' ') - first + 1);
      if (text.size() > kLongestName) {
        std::size_t end = kLongestName;
        while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U) {
          --end;
        }
        text.resize(end);
      }
      return text;
    }

    // The text of a 'desc' tag: plain in version 2 profiles, one or more languages in version 4.
    std::string tagText(std::string_view tag) {
      if (tag.size() >= 12 && tag.starts_with("desc")) {
        std::string text(tag.substr(12, number(tag, 8)));
        // Version 2 says 7-bit; some makers write Latin-1.
        const bool plain = std::ranges::all_of(text, [](char c) { return static_cast<unsigned char>(c) < 0x80; });
        if (plain) {
          return text;
        }
        std::string out;
        for (const char c : text) {
          appendUtf8(out, static_cast<unsigned char>(c));
        }
        return out;
      }
      if (tag.size() < 28 || !tag.starts_with("mluc") || number(tag, 8) == 0 || number(tag, 12) != 12) {
        return {};
      }
      const std::size_t records = std::min<std::size_t>(number(tag, 8), (tag.size() - 16) / 12);
      std::size_t chosen = 0;
      for (std::size_t i = 0; i < records; ++i) {
        if (tag.substr(16 + i * 12, 2) == "en") {
          chosen = i;
          break;
        }
      }
      const std::uint32_t size = number(tag, 16 + chosen * 12 + 4);
      const std::uint32_t at = number(tag, 16 + chosen * 12 + 8);
      return at < tag.size() ? fromUtf16(tag.substr(at, size)) : std::string{};
    }

    std::optional<Description> describe(const fs::path& path) {
      std::error_code code;
      if (!fs::is_regular_file(path, code) || fs::file_size(path, code) > kLargestFile || code) {
        return std::nullopt;
      }
      std::ifstream file(path, std::ios::binary);
      const std::string head = readPart(file, 0, kHeader + 4 + kMostTags * kTagSize);
      if (head.size() < kHeader + 4) {
        return std::nullopt;
      }
      const std::string_view data = head;
      const std::string_view kind = data.substr(kClassAt, 4);
      if (data.substr(kSignatureAt, 4) != "acsp"
          || data.substr(kColorSpaceAt, 4) != "RGB "
          || (kind != "mntr" && kind != "spac")) {
        return std::nullopt;
      }
      Description found{.screen = kind == "mntr", .name = {}};
      const std::uint32_t tags = std::min(number(data, kHeader), kMostTags);
      for (std::uint32_t i = 0; i < tags; ++i) {
        const std::size_t at = kHeader + 4 + static_cast<std::size_t>(i) * kTagSize;
        if (at + kTagSize > data.size()) {
          break;
        }
        if (data.substr(at, 4) == "desc") {
          const std::uint32_t size = std::min(number(data, at + 8), kLongestText);
          found.name = tidy(tagText(readPart(file, number(data, at + 4), size)));
          break;
        }
      }
      if (found.name.empty()) {
        found.name = path.stem().string();
      }
      return found;
    }

    std::string whole(const fs::path& path) {
      std::ifstream file(path, std::ios::binary);
      return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    }
  } // namespace

  fs::path ownColorProfiles() {
    const std::string home = xdg::dataHome();
    return home.empty() ? fs::path{} : fs::path(home) / "icc";
  }

  std::optional<std::string> colorProfileName(const fs::path& path) {
    auto found = describe(path);
    return found ? std::optional(std::move(found->name)) : std::nullopt;
  }

  std::vector<ColorProfileFile> findColorProfiles(std::span<const fs::path> folders) {
    std::vector<ColorProfileFile> all;
    for (const fs::path& folder : folders) {
      std::vector<ColorProfileFile> here;
      std::error_code code;
      for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, code), end;
           !code && it != end && all.size() + here.size() < kMostProfiles; it.increment(code)) {
        std::string extension = it->path().extension().string();
        std::ranges::transform(extension, extension.begin(), [](char c) {
          return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        });
        if (extension != ".icc" && extension != ".icm") {
          continue;
        }
        if (auto found = describe(it->path()); found && found->screen) {
          here.push_back({.path = it->path().string(), .name = std::move(found->name)});
        }
      }
      std::ranges::sort(here, {}, [](const ColorProfileFile& file) { return std::tie(file.name, file.path); });
      all.insert(all.end(), std::make_move_iterator(here.begin()), std::make_move_iterator(here.end()));
    }
    // Two files with one description: say which is which.
    std::vector<std::size_t> twins;
    for (std::size_t i = 0; i < all.size(); ++i) {
      if (std::ranges::count(all, all[i].name, &ColorProfileFile::name) > 1) {
        twins.push_back(i);
      }
    }
    for (const std::size_t i : twins) {
      all[i].name += std::format(" ({})", fs::path(all[i].path).filename().string());
    }
    return all;
  }

  std::vector<ColorProfileFile> installedColorProfiles() {
    std::vector<fs::path> folders;
    if (const fs::path own = ownColorProfiles(); !own.empty()) {
      folders.push_back(own);
    }
    for (const std::string& data : xdg::dataDirs()) {
      if (fs::path folder = (fs::path(data) / "color" / "icc").lexically_normal();
          !std::ranges::contains(folders, folder)) {
        folders.push_back(std::move(folder));
      }
    }
    return findColorProfiles(folders);
  }

  std::expected<fs::path, ColorProfileProblem> addColorProfile(const fs::path& file, const fs::path& folder) {
    if (!describe(file)) {
      return std::unexpected(ColorProfileProblem::NotAProfile);
    }
    std::error_code code;
    fs::create_directories(folder, code);
    if (folder.empty() || code) {
      return std::unexpected(ColorProfileProblem::NotSaved);
    }
    if (fs::equivalent(file.parent_path(), folder, code)) {
      return file;
    }
    fs::path target = folder / file.filename();
    for (int copy = 2; fs::exists(target, code); ++copy) {
      // The size first: what stands there may be anything, and only a file as small as the profile is read.
      std::error_code unread;
      if (fs::is_regular_file(target, unread)
          && fs::file_size(target, unread) == fs::file_size(file, unread)
          && !unread
          && whole(target) == whole(file)) {
        return target;
      }
      target = folder / std::format("{} {}{}", file.stem().string(), copy, file.extension().string());
    }
    if (!fs::copy_file(file, target, code) || code) {
      return std::unexpected(ColorProfileProblem::NotSaved);
    }
    return target;
  }

} // namespace settings
