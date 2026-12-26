// What a config file holds: the top-level tables in reading order, and reading a merged document into a Config.

#include "config/generated_file.h"
#include "config/config.h"

#include "config/config_merge.h"
#include "config/config_registry.h"
#include "config/fields.h"
#include "config/keybind_parse.h"
#include "config/managed_settings.h"
#include "config/overrides.h"
#include "config/section.h"
#include "config/store.h"
#include "protocols/pure_black.h"
#include "protocols/setup_layer.h"

#include <algorithm>
#include <array>
#include <exception>
#include <format>
#include <fstream>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace andromeda {

  namespace {

    // Every top-level table, in reading order: a table may depend on one read before it, as hot corner actions
    // depend on the scratchpads they name.
    const registry::Fields<Config>& configFields() {
      using registry::KeyDescription;
      static const registry::Fields<Config> fields{
          colorsTable(),
          effectsTable(),
          animationTable(),
          appearanceTable(),
          overviewTable(),
          scratchpadTable(),
          hotCornersTable(),
          gesturesTable(),
          screenCornersTable(),
          layoutTable(),
          generalTable(),
          drmTable(),
          environmentTable(),
          eventsTable(),
          workspaceSettingsTable(),
          screencastTable(),
          inputTable(),
          outputTable(),
          keybindsTable(),
          globalShortcutsTable(),
          windowRuleTable(),
          layerRuleTable(),
          securityContextRuleTable(),
          workspaceRulesTable(),
          // Read before any table, by the include merge; declared here so the schema lists it.
          registry::handRead<Config>(
              "include", KeyDescription("table"),
              [] {
                registry::Descriptions keys{
                    KeyDescription("string_array").withFormat("path"),
                    KeyDescription("table"),
                    KeyDescription("string_array").withFormat("path"),
                };
                keys[0].path = ".files";
                keys[1].path = ".optional";
                keys[2].path = ".optional.files";
                return keys;
              }(),
              [](Section&, Config&, registry::ReadContext&) {}
          ),
      };
      return fields;
    }

    // The [keybinds] keys of `document` that are the same chord as `chord` in another spelling.
    std::vector<std::string> respellings(const toml::table& document, std::string_view chord) {
      std::vector<std::string> found;
      const auto* binds = document["keybinds"].as_table();
      Keybind wanted;
      if (binds == nullptr || !parseChord(chord, wanted)) {
        return found;
      }
      for (const auto& [key, value] : *binds) {
        Keybind bind;
        if (key.str() != chord && parseChord(key.str(), bind) && sameChord(bind, wanted)) {
          found.emplace_back(key.str());
        }
      }
      return found;
    }

    // A settings chord replaces the config.toml chord it parses equal to, whatever its spelling ("Mod+t" over "Mod+T").
    void dropKeybindsRespelledBy(toml::table& merged, const toml::table& settings) {
      const auto* overrides = settings["keybinds"].as_table();
      if (overrides == nullptr) {
        return;
      }
      for (const auto& [chord, value] : *overrides) {
        for (const std::string& key : respellings(merged, chord.str())) {
          merged["keybinds"].as_table()->erase(key);
        }
      }
    }

    // The settings file carries what a settings app changed, so it merges over config.toml and its includes. A missing
    // file is normal; a broken one fails the load like any other config error.
    bool overlayManagedSettings(toml::table& merged, const std::filesystem::path& file) {
      const std::string text = readGeneratedFile(file);
      if (text.empty()) {
        return true;
      }
      try {
        toml::table settings = toml::parse(text, file.string());
        dropKeybindsRespelledBy(merged, settings);
        configmerge::deepMerge(merged, std::move(settings));
        return true;
      } catch (const toml::parse_error& parseError) {
        emitDiag(
            ConfigDiagnostic::Severity::Error, nullptr,
            std::format("cannot parse {}: {}", file.string(), parseError.description())
        );
        return false;
      }
    }


    // The effect readers read only declared names. Names a runtime override introduces are declared after the file's,
    // and a name the file already declares as the other kind is dropped, as the include merge drops a pool shadowed by
    // a preset.
    void declareOverrideEffects(configmerge::MergeResult& result, const toml::table& overrides) {
      const auto* effects = overrides.get_as<toml::table>("effects");
      if (effects == nullptr) {
        return;
      }
      const auto declared = [](const std::vector<configmerge::EffectDeclaration>& declarations, std::string_view name) {
        return std::ranges::find(declarations, name, &configmerge::EffectDeclaration::name) != declarations.end();
      };
      const auto declare = [&](std::string_view kind, std::vector<configmerge::EffectDeclaration>& own,
                               const std::vector<configmerge::EffectDeclaration>& other, std::string_view otherKind) {
        const auto* names = effects->get_as<toml::table>(kind);
        if (names == nullptr) {
          return;
        }
        for (const auto& [name, value] : *names) {
          if (declared(other, name.str())) {
            emitDiag(
                ConfigDiagnostic::Severity::Warning, nullptr,
                std::format("ignoring effects.{}.{} ({} with this name is declared)", kind, name.str(), otherKind)
            );
            if (auto* merged = result.merged["effects"][kind].as_table()) {
              merged->erase(name.str());
            }
            continue;
          }
          if (!declared(own, name.str())) {
            own.push_back({.name = std::string(name.str()), .source = {}});
          }
        }
      };
      declare("preset", result.presets, result.pools, "pool");
      declare("pool", result.pools, result.presets, "preset");
    }

    // Display changes are saved in the included displays.toml, which the setup covers: for the displays the setup names,
    // what was saved after the import goes back on top.
    void overlaySavedDisplays(configmerge::MergeResult& result, const std::set<std::string>& named) try {
      const auto included = std::ranges::find_if(result.loadedFiles, [](const std::filesystem::path& path) {
        return path.filename() == "displays.toml";
      });
      if (named.empty() || included == result.loadedFiles.end()) {
        return;
      }
      const std::filesystem::path trial = setup_layer::trialFile("config/displays.toml");
      const std::string text = readGeneratedFile(trial.empty() ? *included : trial);
      toml::table saved = toml::parse(text);
      if (toml::table* outputs = saved["output"].as_table()) {
        toml::table kept;
        for (auto& [name, output] : *outputs) {
          if (named.contains(std::string(name.str()))) {
            kept.insert(name, std::move(output));
          }
        }
        configmerge::deepMerge(result.merged, toml::table{{"output", std::move(kept)}});
      }
    } catch (const toml::parse_error& parseError) {
      emitDiag(
          ConfigDiagnostic::Severity::Error, nullptr,
          std::format("cannot read the saved displays, displays.toml: {}", parseError.description())
      );
      result.hadError = true;
    }

    // Lays the setup in use over config.toml and its includes. Without its file the settings would silently be the
    // hand-written ones, so a broken file fails the load.
    void overlaySetup(configmerge::MergeResult& result, const std::filesystem::path& file) {
      try {
        toml::table layer = toml::parse_file(file.string());
        std::set<std::string> displays;
        for (const setup_layer::Path& path : setup_layer::droppedPaths(layer)) {
          if (path.size() == 2 && path[0] == "keybinds") {
            for (std::string& key : respellings(result.merged, path[1])) {
              setup_layer::drop(result.merged, {path[0], std::move(key)});
            }
          }
          setup_layer::drop(result.merged, path);
          if (path.size() > 1 && path[0] == "output") {
            displays.insert(path[1]);
          }
        }
        if (const toml::table* outputs = layer["settings"]["output"].as_table()) {
          for (const auto& [name, output] : *outputs) {
            displays.emplace(name.str());
          }
        }
        const auto undeclared = [&result](std::string_view kind) {
          return [&result, kind](const configmerge::EffectDeclaration& declaration) {
            return !result.merged["effects"][kind][declaration.name];
          };
        };
        std::erase_if(result.presets, undeclared("preset"));
        std::erase_if(result.pools, undeclared("pool"));
        if (toml::table* settings = layer["settings"].as_table()) {
          dropKeybindsRespelledBy(result.merged, *settings);
          declareOverrideEffects(result, *settings);
          configmerge::deepMerge(result.merged, std::move(*settings));
        }
        overlaySavedDisplays(result, displays);
      } catch (const toml::parse_error& parseError) {
        emitDiag(
            ConfigDiagnostic::Severity::Error, nullptr,
            std::format("cannot read the setup in use, {}: {}", file.string(), parseError.description())
        );
        result.hadError = true;
      }
    }

  } // namespace

  ConfigParseOutcome parseConfig(
      Config& out, toml::table& effective, const std::filesystem::path* rootPath, const std::filesystem::path& setupLayer
  ) {
    ConfigStore& store = configStore();
    try {
      // With only a settings file, the settings app's values load over the defaults.
      configmerge::MergeResult result;
      if (rootPath != nullptr) {
        std::error_code rootError;
        if (std::filesystem::exists(*rootPath, rootError)) {
          result = configmerge::mergeWithIncludes(*rootPath);
        }
        if (setup_layer::exists(setupLayer)) {
          overlaySetup(result, setupLayer);
        }
        if (!overlayManagedSettings(result.merged, managedSettingsFile(*rootPath))) {
          result.hadError = true;
        }
      }
      if (const std::string& layers = managedRuntimeOverlay(); !layers.empty()) {
        configmerge::deepMerge(result.merged, toml::parse(layers));
      }
      configoverrides::overlay(result.merged, store.overrides());
      convertOldGlass(result.merged);
      declareOverrideEffects(result, store.overrides());
      store.setMissingIncludes(result.missingIncludes);
      for (auto& diagnostic : result.diagnostics) {
        store.addDiagnostic(std::move(diagnostic));
      }
      for (const auto& path : result.loadedFiles) {
        store.addWatchPath(path);
      }
      if ((result.missingIncludes || result.missingOptionalIncludes) && result.merged.contains("drm")) {
        emitDiag(
            ConfigDiagnostic::Severity::Error, nullptr, "cannot safely load DRM policy while an include is missing"
        );
        return ConfigParseOutcome::Failed;
      }
      if (result.hadError) {
        return ConfigParseOutcome::Failed;
      }

      Config loaded;
      // The caller seeds the built-in keybinds; [keybinds] overrides them chord by chord and "none" removes one.
      loaded.keybinds = out.keybinds;
      std::vector<EffectReference> effectReferences;
      {
        Section root(result.merged, "", store.mutableDiagnostics());
        registry::ReadContext context{
            .loaded = loaded,
            .effectReferences = effectReferences,
            .presetDeclarations = result.presets,
            .poolDeclarations = result.pools
        };
        registry::readFields(root, configFields(), loaded, context);
        warnScrollButtonBinds(loaded);
        validateEffectReferences(loaded, effectReferences);
        auto& workspaces = loaded.animation.workspaces;
        if (workspaces.style == "reveal") {
          const auto* preset = findEffectPreset(loaded.effects, workspaces.effect);
          if (preset == nullptr || preset->inert()) {
            warnAt(
                result.merged.at_path("animation.workspaces.style").node()->source(),
                "ignoring animation.workspaces.style (reveal requires an animation preset with a shader)"
            );
            workspaces.style = "slide";
          }
        }
      }

      // Reject config if any error-level diagnostics were emitted.
      const bool hasErrors = std::ranges::any_of(store.diagnostics(), [](const ConfigDiagnostic& d) {
        return d.severity == ConfigDiagnostic::Severity::Error;
      });
      if (hasErrors) {
        return ConfigParseOutcome::Failed;
      }

      out = std::move(loaded);
      effective = std::move(result.merged);
      return ConfigParseOutcome::Loaded;
    } catch (const std::exception& exception) {
      emitDiag(ConfigDiagnostic::Severity::Error, nullptr, std::format("config load error: {}", exception.what()));
    } catch (...) {
      emitDiag(ConfigDiagnostic::Severity::Error, nullptr, "config load error: unknown error");
    }
    return ConfigParseOutcome::Failed;
  }

  registry::Descriptions registry::describeConfig(const Config& values) {
    Descriptions keys;
    describeFields(configFields(), values, "", keys);
    return keys;
  }

  const Config::Input::Device* Config::Input::findDevice(std::string_view name) const {
    const auto found = std::ranges::find_if(devices, [name](const Device& device) { return device.name == name; });
    return found == devices.end() ? nullptr : &*found;
  }

  std::uint32_t schemePlane(std::uint32_t token, bool light) {
    if (light || !config().appearance.pureBlack) {
      return token;
    }
    // Callers run per frame: each lowered token is kept until view (a themable slot) changes.
    struct Lowered {
      std::uint32_t token = 0;
      std::uint32_t value = 0;
    };
    static std::uint32_t s_view = 0;
    static std::array<Lowered, 16> s_lowered{};
    static std::size_t s_count = 0;
    const std::uint32_t view = Tokens::schemeDark.view;
    if (view != s_view || s_count == s_lowered.size()) {
      s_view = view;
      s_count = 0;
    }
    for (std::size_t i = 0; i < s_count; ++i) {
      if (s_lowered[i].token == token) {
        return s_lowered[i].value;
      }
    }
    const std::uint32_t value = pure_black::loweredToken(token, pure_black::tokenLightness(view));
    s_lowered[s_count++] = {.token = token, .value = value};
    return value;
  }

} // namespace andromeda
