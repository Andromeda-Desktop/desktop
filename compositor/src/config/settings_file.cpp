#include "config/settings_file.h"

#include "andromeda_data_dir.h"
#include "config/store.h"
#include "protocols/setup_layer.h"
#include "protocols/xdg_dirs.h"

#include <algorithm>
#include <filesystem>
#include <string>

namespace andromeda {

  bool shippedConfigFile(const std::filesystem::path& file) {
    const std::filesystem::path dir = file.parent_path();
    return dir == std::filesystem::path(kDataDir) / "andromeda"
        || std::ranges::any_of(xdg::configDirs(), [&dir](const std::string& configDir) {
             return dir == std::filesystem::path(configDir) / "andromeda";
           });
  }

  std::filesystem::path managedSettingsFile(const std::filesystem::path& configRoot) {
    if (std::filesystem::path trial = setup_layer::trialFile("config/settings.toml"); !trial.empty()) {
      return trial;
    }
    // A root from a system config dir means the user has no config.toml yet: the user's choices still belong in
    // the user's config dir, never next to a read-only system file.
    if (!shippedConfigFile(configRoot)) {
      return configRoot.parent_path() / "settings.toml";
    }
    // The user dir is fixed at the first load, like the config candidates; a later XDG_CONFIG_HOME does not move it.
    if (const std::filesystem::path user = configStore().implicitUserConfig(); !user.empty()) {
      return user.parent_path() / "settings.toml";
    }
    return std::filesystem::path(xdg::configHome()) / "andromeda/settings.toml";
  }

} // namespace andromeda
