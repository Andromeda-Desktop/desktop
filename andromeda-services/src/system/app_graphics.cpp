#include "system/app_graphics.h"

#include "protocols/xdg_dirs.h"

#include <glib.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <system_error>

namespace app_graphics {

  namespace {

    namespace fs = std::filesystem;

    constexpr std::uint32_t kIntel = 0x8086;
    constexpr std::uint32_t kAmd = 0x1002;
    constexpr std::uint32_t kNvidia = 0x10de;
    // PCI class codes, without the programming interface byte.
    constexpr std::uint32_t kDisplayClass = 0x03;
    constexpr std::uint32_t kEncryptionClass = 0x1080;

    constexpr const char* kGroup = "Graphics Card";
    constexpr const char* kFastKey = "Fast";
    constexpr const char* kStandardKey = "Standard";

    struct KeyFileFree {
      void operator()(GKeyFile* file) const noexcept { g_key_file_free(file); }
    };
    using KeyFile = std::unique_ptr<GKeyFile, KeyFileFree>;

    std::uint32_t number(const fs::path& file) {
      std::ifstream in(file);
      std::string text;
      in >> text;
      return static_cast<std::uint32_t>(std::strtoul(text.c_str(), nullptr, 0));
    }

    // A processor's own AMD graphics share their PCI device with its security processor; a card in a slot never does.
    bool besideSecurityProcessor(const fs::path& devices, const std::string& slot) {
      const auto dot = slot.rfind('.');
      if (dot == std::string::npos) {
        return false;
      }
      for (char function = '0'; function <= '7'; ++function) {
        const fs::path other = devices / (slot.substr(0, dot + 1) + function);
        if (number(other / "class") >> 8 == kEncryptionClass) {
          return true;
        }
      }
      return false;
    }

    bool isDiscrete(const fs::path& devices, const std::string& slot, std::uint32_t vendor) {
      switch (vendor) {
      case kNvidia:
        return true;
      case kIntel: {
        // Intel's own graphics are always on bus 0, beside the processor.
        const auto colon = slot.find(':');
        return colon != std::string::npos && slot.compare(colon + 1, 3, "00:") != 0;
      }
      case kAmd:
        return !besideSecurityProcessor(devices, slot);
      default:
        return false; // a virtual machine's card
      }
    }

    std::string idOf(std::string_view appId) {
      if (appId.ends_with(".desktop")) {
        appId.remove_suffix(std::string_view(".desktop").size());
      }
      return std::string(appId);
    }

    std::string choicesFile() {
      const char* own = std::getenv("ANDROMEDA_CONFIG_HOME");
      const std::string base = own != nullptr && own[0] != '\0' ? std::string(own) : xdg::configHome();
      return base.empty() ? base : base + "/andromeda/app-graphics.conf";
    }

    KeyFile readChoices(const std::string& path) {
      KeyFile file(g_key_file_new());
      if (!path.empty()) {
        g_key_file_load_from_file(file.get(), path.c_str(), G_KEY_FILE_KEEP_COMMENTS, nullptr);
      }
      return file;
    }

    std::vector<std::string> apps(GKeyFile* file, const char* key) {
      gsize count = 0;
      gchar** list = g_key_file_get_string_list(file, kGroup, key, &count, nullptr);
      std::vector<std::string> out(list, list + count);
      g_strfreev(list);
      return out;
    }

    void setApps(GKeyFile* file, const char* key, const std::vector<std::string>& ids) {
      if (ids.empty()) {
        g_key_file_remove_key(file, kGroup, key, nullptr);
        return;
      }
      std::vector<const gchar*> list;
      list.reserve(ids.size());
      for (const std::string& id : ids) {
        list.push_back(id.c_str());
      }
      g_key_file_set_string_list(file, kGroup, key, list.data(), list.size());
    }

  } // namespace

  std::vector<Card> cards(const fs::path& sysfs) {
    fs::path root = sysfs;
    if (root.empty()) {
      const char* test = std::getenv("ANDROMEDA_TEST_SYSFS");
      root = test != nullptr && test[0] != '\0' ? test : "/sys";
    }
    const fs::path devices = root / "bus/pci/devices";
    std::vector<Card> out;
    std::error_code ec;
    for (fs::directory_iterator it(devices, ec), end; !ec && it != end; it.increment(ec)) {
      const fs::path& device = it->path();
      if (number(device / "class") >> 16 != kDisplayClass) {
        continue;
      }
      // Only a card with a render node can draw for apps: not one set aside for a virtual machine.
      std::error_code drmError;
      bool renders = false;
      for (fs::directory_iterator node(device / "drm", drmError); !drmError && node != end; node.increment(drmError)) {
        renders = renders || node->path().filename().string().starts_with("renderD");
      }
      if (!renders) {
        continue;
      }
      std::error_code linkError;
      Card card{.slot = device.filename().string(), .vendor = number(device / "vendor"),
                .driver = fs::read_symlink(device / "driver", linkError).filename().string(),
                .standard = number(device / "boot_vga") == 1};
      card.discrete = isDiscrete(devices, card.slot, card.vendor);
      out.push_back(std::move(card));
    }
    std::ranges::sort(out, {}, &Card::slot);
    return out;
  }

  std::optional<Card> fastCard(const std::vector<Card>& cards) {
    const auto standard = std::ranges::find(cards, true, &Card::standard);
    if (standard == cards.end() || standard->discrete) {
      return std::nullopt;
    }
    const auto fast = std::ranges::find(cards, true, &Card::discrete);
    return fast == cards.end() ? std::nullopt : std::optional(*fast);
  }

  std::optional<Card> fastCard() { return fastCard(cards()); }

  std::vector<std::string> environment(const Card& card) {
    if (card.driver == "nvidia") {
      // NVIDIA's own driver: "PRIME Render Offload" in its README.
      return {"__NV_PRIME_RENDER_OFFLOAD=1", "__GLX_VENDOR_LIBRARY_NAME=nvidia", "__VK_LAYER_NV_optimus=NVIDIA_only"};
    }
    // Mesa: the card's PCI address with underscores.
    std::string tag = card.slot;
    std::ranges::replace_if(tag, [](char c) { return c == ':' || c == '.'; }, '_');
    return {"DRI_PRIME=pci-" + tag};
  }

  Choice savedChoice(std::string_view appId) {
    const std::string id = idOf(appId);
    if (id.empty()) {
      return Choice::Automatic;
    }
    const KeyFile file = readChoices(choicesFile());
    if (std::ranges::contains(apps(file.get(), kFastKey), id)) {
      return Choice::Fast;
    }
    return std::ranges::contains(apps(file.get(), kStandardKey), id) ? Choice::Standard : Choice::Automatic;
  }

  bool saveChoice(std::string_view appId, Choice choice) {
    const std::string id = idOf(appId);
    const std::string path = choicesFile();
    if (id.empty() || path.empty()) {
      return false;
    }
    // Read again just before writing: another Andromeda app may have saved since.
    const KeyFile file = readChoices(path);
    for (const auto& [key, wanted] : std::array{std::pair{kFastKey, Choice::Fast}, std::pair{kStandardKey, Choice::Standard}}) {
      std::vector<std::string> ids = apps(file.get(), key);
      std::erase(ids, id);
      if (choice == wanted) {
        ids.push_back(id);
      }
      setApps(file.get(), key, ids);
    }
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    return g_key_file_save_to_file(file.get(), path.c_str(), nullptr) == TRUE;
  }

  bool startsOnFast(std::string_view appId, bool entryPrefersFast) {
    const Choice choice = savedChoice(appId);
    return choice == Choice::Automatic ? entryPrefersFast : choice == Choice::Fast;
  }

  bool setStartsOnFast(std::string_view appId, bool entryPrefersFast, bool fast) {
    return saveChoice(appId, fast == entryPrefersFast ? Choice::Automatic : fast ? Choice::Fast : Choice::Standard);
  }

} // namespace app_graphics
