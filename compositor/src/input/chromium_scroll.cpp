#include "input/chromium_scroll.h"

#include "shell_link/client_trust.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <elf.h>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace andromeda {

  namespace {

    // As in andromeda-ui/src/render/scene/input_area.cpp.
    constexpr double kOwnPixelsPerUnit = 2.5;
    // ui/ozone/platform/wayland/host/wayland_pointer.cc: value / 10 * 120. On X11, Xwayland divides by 10 and
    // ui/events/x/events_x_utils.cc multiplies by 120.
    constexpr double kChromiumPixelsPerUnit = 12.0;
    // Chromium 143 came out with 1 pixel per unit and went back to 12 in an update. The feature came in 154.
    constexpr int kMixedMajor = 143;
    constexpr int kFeatureMajor = 154;

    template <typename T> std::optional<T> valueAt(std::string_view bytes, std::size_t offset) {
      if (offset > bytes.size() || bytes.size() - offset < sizeof(T)) {
        return std::nullopt;
      }
      T value;
      std::memcpy(&value, bytes.data() + offset, sizeof(T));
      return value;
    }

    // Calls `use(offset, bytes)` with pieces of [begin, end) that overlap by `overlap` bytes, until it returns true.
    bool scan(
        const ReadAt& read, std::uint64_t begin, std::uint64_t end, std::size_t overlap,
        const std::function<bool(std::uint64_t, std::string_view)>& use
    ) {
      constexpr std::size_t kPiece = std::size_t{1} << 20;
      std::vector<char> buffer(kPiece + overlap);
      std::size_t kept = 0;
      for (std::uint64_t at = begin; at < end;) {
        const auto wanted = static_cast<std::size_t>(std::min<std::uint64_t>(kPiece, end - at));
        const std::size_t got = read(at, std::span(buffer).subspan(kept, wanted));
        if (got == 0) {
          return false;
        }
        const std::string_view bytes(buffer.data(), kept + got);
        if (use(at - kept, bytes)) {
          return true;
        }
        const std::size_t keep = std::min(overlap, bytes.size());
        std::memmove(buffer.data(), bytes.data() + bytes.size() - keep, keep);
        kept = keep;
        at += got;
      }
      return false;
    }

    struct Image {
      std::vector<Elf64_Phdr> loads;
      std::uint64_t dynamicOffset = 0;
      std::uint64_t dynamicSize = 0;

      [[nodiscard]] std::optional<std::uint64_t> address(std::uint64_t offset) const {
        for (const Elf64_Phdr& load : loads) {
          if (offset >= load.p_offset && offset - load.p_offset < load.p_filesz) {
            return offset - load.p_offset + load.p_vaddr;
          }
        }
        return std::nullopt;
      }
      [[nodiscard]] std::optional<std::uint64_t> offset(std::uint64_t address) const {
        for (const Elf64_Phdr& load : loads) {
          if (address >= load.p_vaddr && address - load.p_vaddr < load.p_filesz) {
            return address - load.p_vaddr + load.p_offset;
          }
        }
        return std::nullopt;
      }
    };

    std::optional<Image> readImage(const ReadAt& read) {
      Elf64_Ehdr header{};
      if (read(0, {reinterpret_cast<char*>(&header), sizeof(header)}) != sizeof(header)
          || std::memcmp(header.e_ident, ELFMAG, SELFMAG) != 0
          || header.e_ident[EI_CLASS] != ELFCLASS64
          || header.e_ident[EI_DATA] != ELFDATA2LSB
          || header.e_phentsize != sizeof(Elf64_Phdr)) {
        return std::nullopt;
      }
      std::vector<Elf64_Phdr> headers(header.e_phnum);
      const std::size_t size = headers.size() * sizeof(Elf64_Phdr);
      if (read(header.e_phoff, {reinterpret_cast<char*>(headers.data()), size}) != size) {
        return std::nullopt;
      }
      Image image;
      for (const Elf64_Phdr& entry : headers) {
        if (entry.p_type == PT_LOAD) {
          image.loads.push_back(entry);
        } else if (entry.p_type == PT_DYNAMIC) {
          image.dynamicOffset = entry.p_offset;
          image.dynamicSize = std::min<std::uint64_t>(entry.p_filesz, std::uint64_t{1} << 20);
        }
      }
      return image;
    }

    // The table of relocations with an addend.
    std::optional<std::pair<std::uint64_t, std::uint64_t>> relocations(const ReadAt& read, const Image& image) {
      std::vector<Elf64_Dyn> entries(image.dynamicSize / sizeof(Elf64_Dyn));
      const std::size_t size = entries.size() * sizeof(Elf64_Dyn);
      if (size == 0 || read(image.dynamicOffset, {reinterpret_cast<char*>(entries.data()), size}) != size) {
        return std::nullopt;
      }
      std::optional<std::uint64_t> table;
      std::uint64_t bytes = 0;
      for (const Elf64_Dyn& entry : entries) {
        if (entry.d_tag == DT_RELA) {
          table = image.offset(entry.d_un.d_ptr);
        } else if (entry.d_tag == DT_RELASZ) {
          bytes = entry.d_un.d_val;
        } else if (entry.d_tag == DT_NULL) {
          break;
        }
      }
      if (!table || bytes == 0) {
        return std::nullopt;
      }
      return std::pair{*table, *table + bytes};
    }

    // Goes through the relocations until `use` returns true.
    void eachRelocation(
        const ReadAt& read, const std::optional<std::pair<std::uint64_t, std::uint64_t>>& table,
        const std::function<bool(const Elf64_Rela&)>& use
    ) {
      if (!table) {
        return;
      }
      std::vector<Elf64_Rela> entries(std::size_t{1} << 15);
      for (std::uint64_t at = table->first; at < table->second;) {
        const auto wanted = std::min<std::uint64_t>(entries.size() * sizeof(Elf64_Rela), table->second - at);
        const std::size_t got =
            read(at, {reinterpret_cast<char*>(entries.data()), static_cast<std::size_t>(wanted)}) / sizeof(Elf64_Rela);
        if (got == 0 || std::ranges::any_of(std::span(entries).first(got), use)) {
          return;
        }
        at += got * sizeof(Elf64_Rela);
      }
    }

    // The default of the feature whose name is at `name`. base::Feature starts with the pointer to its name. After it
    // comes the default as a number, 0 or 1, or since Chromium 160 a pointer that carries it in its lowest bit.
    ChromiumBuild::Feature featureDefault(const ReadAt& read, const Image& image, std::uint64_t name) {
      const auto table = relocations(read, image);
      std::optional<std::uint64_t> feature;
      eachRelocation(read, table, [&](const Elf64_Rela& entry) {
        if (static_cast<std::uint64_t>(entry.r_addend) != name) {
          return false;
        }
        feature = entry.r_offset;
        return true;
      });
      // Packed relocations (DT_RELR) and a program at a fixed address keep the pointer in place.
      for (const Elf64_Phdr& load : image.loads) {
        if (feature || (load.p_flags & PF_X) != 0) {
          continue;
        }
        scan(read, load.p_offset, load.p_offset + load.p_filesz, 7, [&](std::uint64_t at, std::string_view bytes) {
          const std::string_view pattern(reinterpret_cast<const char*>(&name), sizeof(name));
          for (std::size_t found = bytes.find(pattern); found != std::string_view::npos;
               found = bytes.find(pattern, found + 1)) {
            const std::uint64_t address = at + found - load.p_offset + load.p_vaddr;
            if (address % alignof(std::uint64_t) == 0) {
              feature = address;
              return true;
            }
          }
          return false;
        });
      }
      if (!feature) {
        return ChromiumBuild::Feature::Unknown;
      }
      const std::uint64_t slot = *feature + sizeof(std::uint64_t);
      std::optional<std::uint64_t> state;
      eachRelocation(read, table, [&](const Elf64_Rela& entry) {
        if (entry.r_offset != slot) {
          return false;
        }
        state = static_cast<std::uint64_t>(entry.r_addend);
        return true;
      });
      if (!state) {
        std::uint64_t inPlace = 0;
        const std::optional<std::uint64_t> at = image.offset(slot);
        if (!at || read(*at, {reinterpret_cast<char*>(&inPlace), sizeof(inPlace)}) != sizeof(inPlace)) {
          return ChromiumBuild::Feature::Unknown;
        }
        state = inPlace;
      }
      const bool pointer = std::ranges::any_of(image.loads, [&](const Elf64_Phdr& load) {
        return *state >= load.p_vaddr && *state - load.p_vaddr < load.p_memsz;
      });
      if (*state > 1 && !pointer) {
        return ChromiumBuild::Feature::Unknown;
      }
      return (*state & 1) != 0 ? ChromiumBuild::Feature::On : ChromiumBuild::Feature::Off;
    }

    // "Chrome/142.0.7444.59", as every Chromium names itself to web pages.
    int chromiumMajor(std::string_view bytes) {
      constexpr std::string_view kProduct = "Chrome/";
      for (std::size_t at = bytes.find(kProduct); at != std::string_view::npos; at = bytes.find(kProduct, at + 1)) {
        const std::string_view version = bytes.substr(at + kProduct.size(), 8);
        int major = 0;
        const auto [end, error] = std::from_chars(version.data(), version.data() + version.size(), major);
        if (error == std::errc{} && major >= 10 && end != version.data() + version.size() && *end == '.') {
          return major;
        }
      }
      return 0;
    }

    std::string readWhole(const std::string& path) {
      std::ifstream stream(path, std::ios::binary);
      return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    }

    // A base::Pickle string at `offset`: its length, then its bytes, filled up to 4. Moves `offset` behind it.
    std::optional<std::string_view> pickledString(std::string_view memory, std::size_t& offset) {
      const std::optional<std::uint32_t> length = valueAt<std::uint32_t>(memory, offset);
      if (!length || *length > memory.size() || memory.size() - offset - sizeof(*length) < *length) {
        return std::nullopt;
      }
      const std::string_view text = memory.substr(offset + sizeof(*length), *length);
      offset += sizeof(*length) + ((*length + std::size_t{3}) & ~std::size_t{3});
      return text;
    }

    std::optional<double> positiveNumber(std::string_view text) {
      double value = 0;
      const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
      if (error != std::errc{} || end != text.data() + text.size() || !(value > 0.0)) {
        return std::nullopt;
      }
      return value;
    }

    constexpr std::string_view kNumberName = "scroll_scaling_factor";

  } // namespace

  std::optional<ChromiumBuild> readChromiumBuild(const ReadAt& read, std::string_view feature) {
    const std::optional<Image> image = readImage(read);
    if (!image) {
      return std::nullopt;
    }
    // The end of the string is part of the search: another feature's name may start with this one.
    const std::string name = std::string(feature) + '\0';
    std::optional<std::uint64_t> nameOffset;
    ChromiumBuild build;
    // Constant data has segments of its own where the linker keeps it out of the code.
    const auto look = [&](bool code) {
      for (const Elf64_Phdr& load : image->loads) {
        if ((load.p_flags & PF_W) != 0 || ((load.p_flags & PF_X) != 0) != code) {
          continue;
        }
        const std::size_t overlap = std::max<std::size_t>(name.size(), 16);
        scan(
            read, load.p_offset, load.p_offset + load.p_filesz, overlap, [&](std::uint64_t at, std::string_view bytes) {
              if (!nameOffset) {
                if (const std::size_t found = bytes.find(name); found != std::string_view::npos) {
                  nameOffset = at + found;
                }
              }
              if (build.major == 0) {
                build.major = chromiumMajor(bytes);
              }
              return nameOffset.has_value() && build.major != 0;
            }
        );
      }
    };
    look(false);
    if (!nameOffset && build.major == 0) {
      look(true);
    }
    if (nameOffset) {
      const std::optional<std::uint64_t> address = image->address(*nameOffset);
      build.feature = address ? featureDefault(read, *image, *address) : ChromiumBuild::Feature::Unknown;
    } else if (build.major == 0) {
      return std::nullopt;
    }
    return build;
  }

  std::optional<ChromiumFeatureChoice>
  chromiumFeatureInCommandLine(std::string_view commandLine, std::string_view feature) {
    std::optional<ChromiumFeatureChoice> choice;
    while (!commandLine.empty()) {
      const std::size_t end = commandLine.find('\0');
      std::string_view argument = commandLine.substr(0, end);
      commandLine.remove_prefix(end == std::string_view::npos ? commandLine.size() : end + 1);
      constexpr std::string_view kEnable = "--enable-features=";
      constexpr std::string_view kDisable = "--disable-features=";
      const bool on = argument.starts_with(kEnable);
      if (!on && !argument.starts_with(kDisable)) {
        continue;
      }
      argument.remove_prefix(on ? kEnable.size() : kDisable.size());
      while (!argument.empty()) {
        const std::size_t comma = argument.find(',');
        std::string_view entry = argument.substr(0, comma);
        argument.remove_prefix(comma == std::string_view::npos ? argument.size() : comma + 1);
        // Name, Name<Trial, Name<Trial.Group, Name:parameter/value/parameter/value
        const std::string_view name = entry.substr(0, entry.find_first_of("<:"));
        if (name != feature) {
          continue;
        }
        ChromiumFeatureChoice found{.on = on};
        if (const std::size_t at = entry.find(kNumberName); at != std::string_view::npos) {
          entry.remove_prefix(std::min(entry.size(), at + kNumberName.size() + 1));
          found.pixelsPerUnit = positiveNumber(entry.substr(0, entry.find('/')));
        }
        // As in Chromium, where a feature named in both lists is off.
        if (!choice || choice->on) {
          choice = found;
        }
      }
    }
    return choice;
  }

  std::optional<ChromiumFeatureChoice> chromiumFeatureInFieldTrials(std::string_view memory, std::string_view feature) {
    // base::PersistentMemoryAllocator: its cookie, its size.
    constexpr std::uint32_t kCookie = 0x408305DC;
    if (valueAt<std::uint32_t>(memory, 0) != kCookie || memory.find("FieldTrialAllocator") == std::string_view::npos) {
      return std::nullopt;
    }
    // base::FeatureEntry: the override (1 off, 2 on), padding, the size of the pickle, then the pickle: its size, the
    // feature's name, the name of the trial that decided.
    constexpr std::size_t kBeforeName = 4 + 4 + 8 + 4 + 4;
    for (std::size_t at = memory.find(feature); at != std::string_view::npos; at = memory.find(feature, at + 1)) {
      if (at < kBeforeName || valueAt<std::uint32_t>(memory, at - 4) != feature.size()) {
        continue;
      }
      const std::uint32_t override = valueAt<std::uint32_t>(memory, at - kBeforeName).value_or(0);
      const std::uint64_t pickle = valueAt<std::uint64_t>(memory, at - 16).value_or(0);
      if ((override != 1 && override != 2) || pickle < feature.size() || pickle > memory.size()) {
        continue;
      }
      ChromiumFeatureChoice choice{.on = override == 2};
      // Only this feature has a parameter of that name; the value follows it.
      if (const std::size_t number = memory.find(kNumberName);
          choice.on && number != std::string_view::npos && number >= 4) {
        std::size_t offset = number - 4;
        if (pickledString(memory, offset) == kNumberName) {
          if (const auto value = pickledString(memory, offset)) {
            choice.pixelsPerUnit = positiveNumber(*value);
          }
        }
      }
      return choice;
    }
    return std::nullopt;
  }

  FingerScrollScale
  chromiumFingerScrollScale(const ChromiumBuild& build, const std::optional<ChromiumFeatureChoice>& choice) {
    constexpr double kFrom12 = kOwnPixelsPerUnit / kChromiumPixelsPerUnit;
    FingerScrollScale scale{.x11 = kFrom12};
    using Feature = ChromiumBuild::Feature;
    if (build.feature == Feature::Absent) {
      const bool twelve = build.major != 0 && build.major != kMixedMajor && build.major <= kFeatureMajor;
      scale.wayland = twelve ? kFrom12 : 1.0;
      return scale;
    }
    const bool on = choice ? choice->on : build.feature == Feature::On;
    if (on) {
      scale.wayland =
          std::clamp(choice && choice->pixelsPerUnit ? kOwnPixelsPerUnit / *choice->pixelsPerUnit : 1.0, 0.1, 10.0);
    } else {
      // An unknown default may be on.
      scale.wayland = choice || build.feature == Feature::Off ? kFrom12 : 1.0;
    }
    return scale;
  }

  ChromiumProgram chromiumProgram(pid_t pid) {
    std::error_code error;
    const std::string process = std::format("/proc/{}", pid);
    const std::filesystem::path link = std::filesystem::read_symlink(process + "/exe", error);
    if (error) {
      return {};
    }
    const std::filesystem::path program(stripDeleted(link.native()));
    const std::filesystem::path folder = process + "/root" + program.parent_path().native();
    // Every Chromium has its interface pictures beside it: chrome_100_percent.pak, or opera_, vivaldi_ and so on.
    bool pictures = false;
    bool cef = false;
    for (std::filesystem::directory_iterator entry(folder, error), end; !error && entry != end;
         entry.increment(error)) {
      const std::string name = entry->path().filename();
      pictures = pictures || name.ends_with("_100_percent.pak");
      cef = cef || name == "libcef.so";
    }
    if (!pictures) {
      return {};
    }
    // /proc/<pid>/exe opens the running file even after an update replaced it.
    return {.path = cef ? (folder / "libcef.so").native() : process + "/exe", .cef = cef};
  }

  std::optional<ChromiumFeatureChoice> chromiumFeatureChoice(pid_t pid) {
    // A number on the command line is the user's own wish, so only that the feature is on counts.
    if (const auto choice = chromiumFeatureInCommandLine(readWhole(std::format("/proc/{}/cmdline", pid)))) {
      return ChromiumFeatureChoice{.on = choice->on};
    }
    std::error_code error;
    const std::string folder = std::format("/proc/{}/fd", pid);
    for (std::filesystem::directory_iterator entry(folder, error), end; !error && entry != end;
         entry.increment(error)) {
      std::error_code gone;
      const std::string target = std::filesystem::read_symlink(entry->path(), gone);
      if (gone || !(target.starts_with("/dev/shm/") || target.starts_with("/memfd:"))) {
        continue;
      }
      const int fd = open(entry->path().c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
      if (fd < 0) {
        continue;
      }
      struct stat info{};
      std::string memory;
      constexpr off_t kMost = off_t{4} << 20;
      if (fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_size >= 4096 && info.st_size <= kMost) {
        std::array<char, 4> start{};
        if (pread(fd, start.data(), start.size(), 0) == 4 && std::string_view(start.data(), 4) == "\xDC\x05\x83\x40") {
          memory.resize(static_cast<std::size_t>(info.st_size));
          const ssize_t got = pread(fd, memory.data(), memory.size(), 0);
          memory.resize(static_cast<std::size_t>(std::max<ssize_t>(got, 0)));
        }
      }
      close(fd);
      if (const auto choice = chromiumFeatureInFieldTrials(memory)) {
        return choice;
      }
    }
    return std::nullopt;
  }

  double FingerScrollRemainder::take(double delta, bool wholeChromiumPixels) {
    constexpr double kFixedSteps = 256.0;
    const double steps = wholeChromiumPixels ? kChromiumPixelsPerUnit : kFixedSteps;
    // A turn starts anew: the rest of the other direction would delay it.
    if ((delta < 0) != (m_rest < 0)) {
      m_rest = 0.0;
    }
    const double wanted = m_rest + delta;
    const double whole = std::trunc(wanted * steps);
    m_rest = wanted - whole / steps;
    // Rounded away from zero to what wl_fixed_t can hold, or Chromium would cut the last pixel off.
    return std::copysign(std::ceil(std::abs(whole / steps * kFixedSteps) - 1e-6), whole) / kFixedSteps;
  }

} // namespace andromeda
