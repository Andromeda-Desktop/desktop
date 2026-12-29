// `andromeda config schema` prints what the registry declares. Values a declaration states by hand, rather than taking
// from the field it reads, must agree with the reader.

#include "check.h"
#include "config/config.h"
#include "config/config_registry.h"
#include "config/schema.h"
#include "core/log.h"
#include "settings/keybind_parse.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <unistd.h>
#include <vector>

using andromeda::registry::Descriptions;
using andromeda::registry::KeyDescription;

namespace {

  const std::filesystem::path& configPath() {
    static const std::filesystem::path path =
        std::filesystem::temp_directory_path() / ("andromeda-config-schema-" + std::to_string(getpid()) + ".toml");
    return path;
  }

  struct Loaded {
    andromeda::Config config;
    std::vector<std::string> messages;
  };

  Loaded load(const toml::table& document) {
    {
      std::ofstream out(configPath());
      out << document;
    }
    andromeda::loadConfig(configPath().c_str());
    Loaded loaded{.config = andromeda::config(), .messages = {}};
    for (const auto& diagnostic : andromeda::configDiagnostics()) {
      loaded.messages.push_back(diagnostic.message);
    }
    std::filesystem::remove(configPath());
    return loaded;
  }

  // Store a JSON scalar or array of scalars in `parent` under `key`.
  template <typename Parent, typename Key> void put(Parent& parent, Key&& key, const nlohmann::ordered_json& value) {
    const auto store = [&](auto&& node) {
      if constexpr (std::is_same_v<Parent, toml::array>) {
        parent.push_back(std::forward<decltype(node)>(node));
      } else {
        parent.insert_or_assign(std::forward<Key>(key), std::forward<decltype(node)>(node));
      }
    };
    if (value.is_boolean()) {
      store(value.get<bool>());
    } else if (value.is_number_integer()) {
      store(value.get<int64_t>());
    } else if (value.is_number()) {
      store(value.get<double>());
    } else if (value.is_string()) {
      store(value.get<std::string>());
    } else {
      toml::array array;
      for (const auto& item : value) {
        put(array, 0, item);
      }
      store(std::move(array));
    }
  }

  // The key a schema path names, in a document of its own. `name[]` becomes a one-entry array and `<name>` a sample
  // name; `concrete` receives the path as diagnostics spell it.
  toml::table documentSetting(std::string_view path, const nlohmann::ordered_json& value, std::string& concrete) {
    toml::table document;
    toml::table* current = &document;
    std::string_view rest = path;
    std::string previous;
    concrete.clear();
    while (true) {
      const size_t dot = rest.find('.');
      std::string segment(rest.substr(0, dot));
      const bool last = dot == std::string_view::npos;
      const bool entry = segment.ends_with("[]");
      if (entry) {
        segment.resize(segment.size() - 2);
      }
      if (segment == "<name>") {
        segment = previous == "keybinds" ? "Super+Return" : "sample";
      }
      concrete += (concrete.empty() ? "" : ".") + segment + (entry ? "[0]" : "");
      if (last) {
        put(*current, segment, value);
        return document;
      }
      if (entry) {
        current->insert_or_assign(segment, toml::array{toml::table{}});
        current = current->get(segment)->as_array()->get(0)->as_table();
      } else {
        current = current->insert(segment, toml::table{}).first->second.as_table();
      }
      previous = segment;
      rest = rest.substr(dot + 1);
    }
  }

  bool familyPath(std::string_view path) { return path.contains("[]") || path.contains("<name>"); }

  std::string joined(const std::vector<std::string>& lines) {
    std::string out;
    for (const auto& line : lines) {
      out += "\n    " + line;
    }
    return out;
  }

} // namespace

// Every stated default, written into a config, draws no diagnostic and loads as the built-in value.
ANDROMEDA_TEST(statedDefaultsLoadAsTheBuiltInValues) {
  const Descriptions builtIn = andromeda::registry::describeConfig(andromeda::Config{});
  toml::table document;
  int written = 0;
  for (const KeyDescription& key : builtIn) {
    if (key.defaultValue.is_null() || familyPath(key.path)) {
      continue;
    }
    std::string concrete;
    const toml::table single = documentSetting(key.path, key.defaultValue, concrete);
    // Merge the single setting into one document.
    toml::table* target = &document;
    const toml::table* source = &single;
    while (true) {
      const auto [name, node] = *source->begin();
      if (const toml::table* nested = node.as_table()) {
        target = target->insert(name, toml::table{}).first->second.as_table();
        source = nested;
        continue;
      }
      target->insert_or_assign(name, node);
      break;
    }
    ++written;
  }
  CHECK(written > 100);

  const Loaded loaded = load(document);
  if (!loaded.messages.empty()) {
    andromeda::test::reportFailure(__FILE__, __LINE__, "stated defaults draw diagnostics:" + joined(loaded.messages));
  }
  const Descriptions reloaded = andromeda::registry::describeConfig(loaded.config);
  CHECK_EQ(reloaded.size(), builtIn.size());
  for (size_t index = 0; index < builtIn.size() && index < reloaded.size(); ++index) {
    if (reloaded[index].defaultValue != builtIn[index].defaultValue) {
      andromeda::test::reportFailure(
          __FILE__, __LINE__,
          std::format(
              "{} states {} but loads as {}", builtIn[index].path, builtIn[index].defaultValue.dump(),
              reloaded[index].defaultValue.dump()
          )
      );
    }
  }
  // A default a declaration states by hand is checked by the config it loads into, not by describing that config
  // back through the same declaration. Colors are compared above: a built-in color is not an exact n/255.
  andromeda::Config withDefaults = loaded.config;
  const andromeda::Config empty = load(toml::table{}).config;
  withDefaults.colors = empty.colors;
  CHECK(withDefaults == empty);
}

// The JSON a tool caches by revision: fixed root keys, one entry per path in sorted order, integer bounds for integer
// keys, and no default where a key has none.
ANDROMEDA_TEST(jsonIsSortedAndTyped) {
  const auto json = nlohmann::ordered_json::parse(
      andromeda::configSchemaJson(andromeda::registry::describeConfig(andromeda::Config{}), "0.1.0", std::nullopt)
  );
  std::vector<std::string> roots;
  for (const auto& [key, value] : json.items()) {
    roots.push_back(key);
  }
  CHECK(roots == std::vector<std::string>({"version", "revision", "options"}));
  CHECK(json["revision"].is_null());
  std::string previous;
  bool sawUnsetKey = false;
  for (const auto& option : json["options"]) {
    const std::string path = option["path"];
    if (!(previous < path)) {
      andromeda::test::reportFailure(__FILE__, __LINE__, std::format("{} is out of order or repeated", path));
    }
    previous = path;
    for (const char* bound : {"min", "max"}) {
      if (option["type"] == "int" && option.contains(bound) && !option[bound].is_number_integer()) {
        andromeda::test::reportFailure(__FILE__, __LINE__, std::format("{} has a non-integer {}", path, bound));
      }
    }
    if (path == "input.touchpad.natural_scroll") {
      sawUnsetKey = true;
      CHECK(!option.contains("default"));
    }
  }
  CHECK(sawUnsetKey);
}

// Every value a key lists is one its reader accepts without complaint.
ANDROMEDA_TEST(listedValuesAreAccepted) {
  const auto shaderPath = configPath().string() + ".glsl";
  {
    std::ofstream shader(shaderPath);
    shader << "vec4 animation(vec2 uv) { return andromeda_sample(uv); }";
  }
  int tried = 0;
  for (const KeyDescription& key : andromeda::registry::describeConfig(andromeda::Config{})) {
    for (const std::string_view value : key.values) {
      std::string concrete;
      // A string array lists the values its entries may take.
      const nlohmann::ordered_json setting =
          key.type == "string_array" ? nlohmann::ordered_json::array({value}) : nlohmann::ordered_json(value);
      toml::table document = documentSetting(key.path, setting, concrete);
      if (key.path == "animation.workspaces.style" && value == "reveal") {
        document.at_path("animation.workspaces").as_table()->insert("effect", "wipe");
        document.insert(
            "effects",
            toml::table{{"preset", toml::table{{"wipe", toml::table{{"kind", "animation"}, {"shader", shaderPath}}}}}}
        );
      }
      const Loaded loaded = load(document);
      ++tried;
      for (const std::string& message : loaded.messages) {
        if (message.contains(concrete)) {
          andromeda::test::reportFailure(
              __FILE__, __LINE__, std::format(R"({} = "{}" is listed but rejected: {})", key.path, value, message)
          );
        }
      }
    }
  }
  std::filesystem::remove(shaderPath);
  CHECK(tried > 50);
}

ANDROMEDA_TEST(outputSdrTransferSchemaListsCanonicalValuesAndDefault) {
  const auto descriptions = andromeda::registry::describeConfig(andromeda::Config{});
  bool found = false;
  for (const auto& key : descriptions) {
    if (key.path == "output.<name>.sdr_transfer") {
      found = true;
      CHECK_EQ(key.type, std::string_view{"enum"});
      CHECK(key.values == std::vector<std::string_view>({"gamma22", "srgb"}));
      CHECK(key.defaultValue == "gamma22");
    }
  }
  CHECK(found);
}

ANDROMEDA_TEST(effectPoolSchemaReportsMembersPoliciesAndRequiredKind) {
  const auto descriptions = andromeda::registry::describeConfig(andromeda::Config{});
  bool kind = false;
  bool choose = false;
  bool selection = false;
  for (const auto& key : descriptions) {
    if (key.path == "effects.pool.<name>.kind") {
      kind = true;
      CHECK(key.values == std::vector<std::string_view>({"border", "window", "screen", "cursor"}));
      CHECK(key.defaultValue.is_null());
    } else if (key.path == "effects.pool.<name>.choose") {
      choose = true;
      CHECK_EQ(key.type, std::string_view("string_array"));
      CHECK(key.defaultValue.is_null());
    } else if (key.path == "effects.pool.<name>.selection") {
      selection = true;
      CHECK(key.values == std::vector<std::string_view>({"unused_first", "round_robin", "random"}));
      CHECK(key.defaultValue == "unused_first");
    }
  }
  CHECK(kind && choose && selection);
}

// Every setting has a part in an exported setup, named by its exact path: a new setting cannot leave the computer, or
// be left out of an import, without a decision.
ANDROMEDA_TEST(everySettingHasAnExportPart) {
  const std::set<std::string> parts{"look",   "desktop", "desktop/action", "input", "input/action",
                                    "system", "machine", "command",        "never",  "derived"};
  const toml::table file = toml::parse_file(ANDROMEDA_SETTINGS_SCOPES);
  std::set<std::string> programs;
  for (const toml::node& action : *file["action"]["program"].as_array()) {
    programs.insert(action.value<std::string>().value());
  }
  for (const andromeda::ActionSpec& action : andromeda::actionSpecs()) {
    // A submap's argument is its name.
    if (action.argKind == andromeda::ActionArgKind::Command
        && action.action != andromeda::KeybindAction::Submap
        && !programs.contains(std::string(action.name))) {
      andromeda::test::reportFailure(
          __FILE__, __LINE__,
          std::format("{} takes a command: add it to [action] program in protocol/settings-scopes.toml", action.name)
      );
    }
  }
  const toml::table* scopes = file["compositor"].as_table();
  CHECK(scopes != nullptr);
  std::map<std::string, std::string> partOf;
  for (const auto& [part, paths] : *scopes) {
    const std::string name(part.str());
    if (!parts.contains(name)) {
      andromeda::test::reportFailure(__FILE__, __LINE__, std::format("unknown part {}", name));
    }
    for (const toml::node& path : *paths.as_array()) {
      if (!partOf.emplace(path.value<std::string>().value(), name).second) {
        andromeda::test::reportFailure(
            __FILE__, __LINE__, std::format("{} is listed twice", *path.value<std::string>())
        );
      }
    }
  }

  const Descriptions keys = andromeda::registry::describeConfig(andromeda::Config{});
  const auto groupsOthers = [&](const std::string& path) {
    return std::ranges::any_of(keys, [&](const KeyDescription& key) {
      return key.path.starts_with(path + ".") || key.path.starts_with(path + "[]");
    });
  };
  for (const KeyDescription& key : keys) {
    const bool group = key.type == "table" || key.type == "map" || key.type == "array_of_tables";
    if (group && groupsOthers(key.path)) {
      continue;
    }
    if (partOf.erase(key.path) == 0) {
      andromeda::test::reportFailure(
          __FILE__, __LINE__, std::format("{} has no part: add it to protocol/settings-scopes.toml", key.path)
      );
    }
  }
  for (const auto& [path, part] : partOf) {
    andromeda::test::reportFailure(__FILE__, __LINE__, std::format("{} is listed but is no setting", path));
  }
}

int main() {
  // The documents are partial configs; their unrelated complaints are filtered, not worth printing.
  setConsoleLogging(false);
  return RUN_TESTS();
}

ANDROMEDA_TEST(pointerConfinementBooleanParsesAndReloads) {
  const auto enabled = load(toml::parse("[[window_rule]]\nconfine_pointer = true\n"));
  CHECK(enabled.messages.empty());
  CHECK(enabled.config.windowRules.at(0).confinePointer.value_or(false));
  const auto disabled = load(toml::parse("[[window_rule]]\nconfine_pointer = false\n"));
  CHECK(disabled.messages.empty());
  CHECK(disabled.config.windowRules != enabled.config.windowRules);
  CHECK(disabled.config.windowRules.at(0).confinePointer.has_value());
  CHECK(!*disabled.config.windowRules.at(0).confinePointer);
  const auto invalid = load(toml::parse("[[window_rule]]\nconfine_pointer = \"yes\"\n"));
  CHECK(std::ranges::any_of(invalid.messages, [](const auto& message) { return message.contains("confine_pointer"); }));
}

ANDROMEDA_TEST(shortcutsInhibitionRuleParsesAndParticipatesInReloads) {
  const auto enabled = load(toml::parse("[[window_rule]]\nallow_shortcuts_inhibit = true\n"));
  CHECK(enabled.messages.empty());
  CHECK(enabled.config.windowRules.at(0).allowShortcutsInhibit.value_or(false));
  const auto disabled = load(toml::parse("[[window_rule]]\nallow_shortcuts_inhibit = false\n"));
  CHECK(disabled.messages.empty());
  CHECK(disabled.config.windowRules != enabled.config.windowRules);
  CHECK(disabled.config.windowRules.at(0).allowShortcutsInhibit.has_value());
  CHECK(!disabled.config.windowRules.at(0).allowShortcutsInhibit.value_or(true));
  const auto omitted = load(toml::parse("[[window_rule]]\n"));
  CHECK(omitted.messages.empty());
  CHECK(!omitted.config.windowRules.at(0).allowShortcutsInhibit.has_value());
  const auto invalid = load(toml::parse("[[window_rule]]\nallow_shortcuts_inhibit = \"false\"\n"));
  CHECK(std::ranges::any_of(invalid.messages, [](const auto& message) {
    return message.contains("allow_shortcuts_inhibit") && message.contains("expected boolean");
  }));
  CHECK(std::ranges::none_of(invalid.messages, [](const auto& message) { return message.contains("unknown key"); }));
}
