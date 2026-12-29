#include "config/store.h"

#include "config/plain_start.h"
#include "core/log.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace andromeda {

  namespace {

    std::vector<RootOutputTable> readRootOutputTables(const std::filesystem::path& root) {
      std::string content;
      if (std::ifstream in(root); in) {
        content.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
      }
      toml::table document;
      try {
        document = toml::parse(content);
      } catch (const toml::parse_error&) {
        return {};
      }
      std::vector<RootOutputTable> tables;
      if (const toml::table* outputs = document["output"].as_table()) {
        for (const auto& [name, node] : *outputs) {
          if (const toml::table* table = node.as_table()) {
            RootOutputTable& entry = tables.emplace_back(RootOutputTable{.name = std::string(name.str()), .keys = {}});
            for (const auto& [key, value] : *table) {
              entry.keys.emplace_back(key.str());
            }
          }
        }
      }
      return tables;
    }

  } // namespace

  void ConfigStore::beginLoad(const std::vector<std::filesystem::path>& watchPaths) {
    m_diagnostics.clear();
    m_missingIncludes = false;
    m_watchPaths.clear();
    for (const std::filesystem::path& path : watchPaths) {
      addWatchPath(path);
    }
  }

  void ConfigStore::addDiagnostic(ConfigDiagnostic diagnostic) { m_diagnostics.push_back(std::move(diagnostic)); }

  void ConfigStore::addWatchPath(std::filesystem::path path) {
    if (std::ranges::find(m_watchPaths, path) == m_watchPaths.end()) {
      m_watchPaths.push_back(std::move(path));
    }
  }

  void ConfigStore::sortDiagnostics() {
    // Stable so two diagnostics on the same key keep the order they were found
    // in. File-less entries (whole-config errors) sort first.
    std::ranges::stable_sort(m_diagnostics, [](const ConfigDiagnostic& a, const ConfigDiagnostic& b) {
      return std::tie(a.file, a.line, a.column) < std::tie(b.file, b.line, b.column);
    });
  }

  void applyLiveAppearance(Config& config) {
    if (config.appearance.accent) {
      config.colors.accentPrimary = *config.appearance.accent;
    }
    if (config.appearance.reduceTransparency) {
      config.appearance.blur.enabled = false;
    }
    if (config.appearance.increaseContrast) {
      config.appearance.borderWidth = std::max(config.appearance.borderWidth, 2);
    }
    if (!config.appearance.reduceMotion) {
      return;
    }
    auto& animation = config.animation;
    animation.windowsIn.style = "fade";
    animation.windowsOut.style = "fade";
    animation.windowsMove.enabled = false;
    animation.windowsResize.enabled = false;
    animation.windowsDrag.physics = false;
    // Nothing tells what an event's effect shader moves.
    for (std::string* effect : {
             &animation.windowsIn.effect, &animation.windowsOut.effect, &animation.windowsMove.effect,
             &animation.overview.effect, &animation.border.effect, &animation.dimUnfocused.effect,
             &animation.layers.effect
         }) {
      effect->clear();
    }
    // A workspace switch crossfades in place instead of sliding (rulebook 7.8): both workspaces stay live while the
    // incoming one fades over the outgoing one.
    constexpr std::string_view kCrossfade = "andromeda-reduce-motion-crossfade";
    if (findEffectPreset(config.effects, kCrossfade) == nullptr) {
      config.effects.presets.push_back(EffectPreset{
          .name = std::string(kCrossfade),
          .kind = EffectKind::Animation,
          .shader = {.code = "vec4 animation(vec2 uv) {\n"
                             "  return mix(andromeda_sample(uv), andromeda_sample_incoming(uv), andromeda_clamped_progress);\n"
                             "}\n"},
      });
    }
    animation.workspaces.style = "reveal";
    animation.workspaces.effect = std::string(kCrossfade);
    animation.scratchpad.enabled = false;
  }

  ConfigReloadResult
  ConfigStore::commit(Config&& config, toml::table&& effective, std::filesystem::path rootPath, bool fileMissing) {
    m_resolved = config;
    if (m_plain) {
      applyPlainStart(config);
    }
    applyLiveAppearance(config);
    applyAnimationSpeed(config.animation);
    // Computed before the move, and only after the first load: everything is new
    // the first time through.
    ConfigReloadResult result{
        .success = true,
        .change = m_generation == 0 ? ConfigChange::everything() : ConfigChange::between(m_config, config),
        .effects = m_generation == 0 ? ConfigEffects::everything() : ConfigEffects::between(m_config, config),
    };
    m_config = std::move(config);
    m_effective = std::move(effective);
    m_rootPath = std::move(rootPath);
    m_rootOutputTables = readRootOutputTables(m_rootPath);
    m_fileMissing = fileMissing;
    ++m_generation;
    return result;
  }

  ConfigStore& configStore() {
    static ConfigStore store;
    return store;
  }

  const Config& config() { return configStore().config(); }

  const InputSettings& inputSettings() { return config().input; }

  const GesturesSettings& gesturesSettings() { return config().gestures; }

  const HotCornersSettings& hotCornersSettings() { return config().hotCorners; }

  const ScreenCornersSettings& screenCornersSettings() { return config().screenCorners; }

  const ColorSettings& colorSettings() { return config().colors; }

  const AppearanceSettings& appearanceSettings() { return config().appearance; }

  const AnimationSettings& animationSettings() { return config().animation; }

  const Effects& effectSettings() { return config().effects; }

  const OverviewSettings& overviewSettings() { return config().overview; }

  const LayoutSettings& layoutSettings() { return config().layout; }

  const GeneralSettings& generalSettings() { return config().general; }

  const EventSettings& eventSettings() { return config().events; }

  const std::vector<Keybind>& keybindSettings() { return config().keybinds; }

  const std::vector<ScratchpadConfig>& scratchpadSettings() { return config().scratchpads; }

  const std::vector<ConfigDiagnostic>& configDiagnostics() { return configStore().diagnostics(); }

  const std::filesystem::path& configRootPath() { return configStore().rootPath(); }

  const std::vector<RootOutputTable>& configRootOutputTables() { return configStore().rootOutputTables(); }

  bool configHasMissingIncludes() { return configStore().missingIncludes(); }

  const std::vector<std::filesystem::path>& configWatchPaths() { return configStore().watchPaths(); }

  std::optional<std::filesystem::path> includedDisplaysFile() {
    std::filesystem::path file = configRootPath().parent_path() / "displays.toml";
    if (!std::ranges::contains(configWatchPaths(), file)) {
      return std::nullopt;
    }
    return file;
  }

} // namespace andromeda
