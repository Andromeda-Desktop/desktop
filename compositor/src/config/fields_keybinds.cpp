// [keybinds], and the warning for binds the mouse scroll button takes over.

#include "config/fields.h"
#include "config/keybind_parse.h"
#include "config/store.h"
#include "core/log.h"

// clang-format off
#include <xkbcommon/xkbcommon.h>
// clang-format on

#include <algorithm>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace andromeda {

  namespace {
    constexpr Logger kLog("config");

    // The keys a keybind written as a table takes besides its chord.
    struct KeybindOptions {
      std::optional<std::string> action;
      bool repeat = true;
      bool allowWhenLocked = false;
      bool allowWhenInhibited = false;
      int cooldownMs = 0;
      std::string submap;
      std::string release;
      std::string releaseAction;
    };

    const registry::Fields<KeybindOptions>& keybindFields() {
      using K = KeybindOptions;
      static const registry::Fields<K> fields{
          // A missing or non-string action is reported against the whole bind.
          registry::custom<K>(
              "action", registry::KeyDescription("string").withFormat("action"),
              [](const toml::node& node, const std::string&, K& target, registry::ReadContext&) {
                target.action = node.value<std::string>();
              }
          ),
          registry::boolean("repeat", &K::repeat),
          registry::boolean("allow_when_locked", &K::allowWhenLocked),
          registry::boolean("allow_when_inhibited", &K::allowWhenInhibited),
          registry::integer("cooldown_ms", 0, 3600000, &K::cooldownMs),
          registry::text("submap", &K::submap),
          registry::text("release", &K::release),
          registry::text("release_action", &K::releaseAction),
      };
      return fields;
    }

    // Lines an earlier starter config shipped that a later one changed. A copied starter config still holds them; in the
    // user's own file they give way to the current shipped binding.
    bool retiredDefault(const Keybind& binding, std::string_view action) {
      static const std::vector<std::pair<Keybind, std::string_view>> retired = [] {
        static constexpr std::pair<std::string_view, std::string_view> kLines[] = {
          {"Ctrl+Alt+T", "spawn:andromeda-shell msg default-app-open terminal"},
          {"Ctrl+Alt+T", "spawn:sh -c 'for t in foot kitty ghostty alacritty konsole gnome-terminal xterm; do command -v $t >/dev/null && exec $t; done'"},
          {"Mod+Ctrl+F", "window-toggle-maximize"},
          {"Mod+Ctrl+Space", "window-restore-from-scratchpad"},
          {"Mod+E", "spawn:andromeda-files"},
          {"Mod+E", "spawn:andromeda-shell msg default-app-open files"},
          {"Mod+Escape", "session-quit"},
          {"Mod+F", "window-toggle-fullscreen"},
          {"Mod+H", "window-focus-left"},
          {"Mod+J", "window-focus-down"},
          {"Mod+K", "window-focus-up"},
          {"Mod+L", "window-focus-right"},
          {"Mod+M", "window-toggle-maximize-to-edges"},
          {"Mod+O", "overview-toggle"},
          {"Mod+Period", "window-consume-right"},
          {"Mod+P", "window-toggle-pinned"},
          {"Mod+Q", "window-close"},
          {"Mod+Return", "spawn:andromeda-shell msg default-app-open terminal"},
          {"Mod+Return", "spawn:kitty"},
          {"Mod+Return", "spawn:sh -c 'for t in foot kitty ghostty alacritty konsole gnome-terminal xterm; do command -v $t >/dev/null && exec $t; done'"},
          {"Mod+Return", "terminal-spawn"},
          {"Mod+R", "spawn:andromeda-shell msg panel-toggle launcher"},
          {"Mod+R", "window-cycle-width"},
          {"Mod+Shift+L", "shell:panel-toggle session"},
          {"Mod+Shift+Q", "close"},
          {"Mod+Shift+Q", "window-close"},
          {"Mod+Shift+R", "window-cycle-primary-extent-back"},
          {"Mod+Shift+R", "window-cycle-width-back"},
          {"Mod+Shift+Space", "window-move-to-scratchpad"},
          {"Mod+Shift+T", "window-focus-switch-floating"},
          {"Mod+Space", "scratchpad-toggle"},
          {"Mod+Space", "shell:panel-toggle launcher"},
          {"Mod", "spawn:andromeda-shell msg panel-toggle launcher"},
          {"Mod+Tab", "scratchpad-focus-next"},
          {"Mod+T", "spawn-terminal"},
          {"Mod+T", "terminal-spawn"},
          {"Mod+T", "window-toggle-floating"},
          {"Mod+WheelDown", "window-focus-right"},
          {"Mod+WheelUp", "window-focus-left"},
          {"XF86Explorer", "spawn:andromeda-shell msg default-app-open files"},
          {"XF86MyComputer", "spawn:andromeda-shell msg default-app-open files"},
        };
        std::vector<std::pair<Keybind, std::string_view>> parsed;
        for (const auto& [chord, retiredAction] : kLines) {
          if (Keybind bind; parseChord(chord, bind)) {
            parsed.emplace_back(std::move(bind), retiredAction);
          }
        }
        return parsed;
      }();
      return std::ranges::any_of(retired, [&](const auto& entry) {
        return entry.second == action && sameSpelling(entry.first, binding);
      });
    }

    // A layered session may still have the old starter line copied into its root file. Migrate
    // only its full binding, and only if the new non-repeating Settings action is already layered.
    // A copied line and an intentional byte-for-byte copy cannot be distinguished.
    bool copiedSettingsDefault(
        const toml::node& entry, const Keybind& binding, const KeybindOptions& options, const Config& loaded
    ) {
      const auto* table = entry.as_table();
      const auto* repeat = table != nullptr ? table->get_as<bool>("repeat") : nullptr;
      if (table == nullptr || table->size() != 2 || !table->contains("action") || repeat == nullptr || repeat->get()
          || options.action != "shell:settings-toggle") {
        return false;
      }
      Keybind shipped;
      if (!parseChord("Mod+I", shipped) || !sameSpelling(shipped, binding)
          || !parseAction("shell:settings-open", shipped)) {
        return false;
      }
      shipped.repeat = false;
      return std::ranges::contains(loaded.keybinds, shipped);
    }

    void readKeybinds(Section& section, Config& loaded, registry::ReadContext& context) {
      std::vector<Keybind> configured;
      // Shipped defaults copied into the user's file before they were retired; one log line names them all.
      std::string retired;
      const std::uint32_t mod = modMask(loaded.general.modKey);
      for (const auto& [key, entry] : section.table()) {
        const std::string chord(key.str());
        KeybindOptions options;
        bool hasSubmapAfter = false;

        if (const auto* tbl = entry.as_table()) {
          Section bind(*tbl, "keybinds." + chord, configStore().mutableDiagnostics());
          registry::readFields(bind, keybindFields(), options, context);
          const toml::node* submapNode = bind.node("submap");
          hasSubmapAfter = submapNode != nullptr && submapNode->is_string();
          if (!options.release.empty() && !options.releaseAction.empty()) {
            warnAt(entry.source(), "ignoring keybind '{}' (set 'release' or 'release_action', not both)", chord);
            continue;
          }
          if (options.release.empty()) {
            options.release = std::move(options.releaseAction);
          }
          if (!options.action && options.release.empty()) {
            warnAt(entry.source(), "ignoring keybind '{}' (table needs an 'action' or 'release' string)", chord);
            continue;
          }
        } else {
          options.action = entry.value<std::string>();
          if (!options.action) {
            warnAt(entry.source(), "ignoring keybind '{}' (expected string or table)", chord);
            continue;
          }
        }

        if (hasSubmapAfter && !validSubmapName(options.submap)) {
          warnAt(
              entry.source(),
              "ignoring keybind '{}' (submap must be a non-empty name without ']' and may not be 'disable')", chord
          );
          continue;
        }

        Keybind binding;
        if (!parseChord(chord, binding)) {
          if (binding.keysym != XKB_KEY_NoSymbol && binding.modifiers == 0 && !binding.useMod) {
            warnAt(key.source(), "ignoring keybind '{}' (needs at least one modifier)", chord);
          } else {
            warnAt(key.source(), "ignoring keybind '{}' (bad chord)", chord);
          }
          continue;
        }
        if (hasSubmapAfter) {
          binding.submapAfter = SubmapArg{.name = std::move(options.submap)};
        }
        binding.repeat = options.repeat && !binding.modifierOnly && !binding.submapAfter.has_value();
        binding.allowWhenLocked = options.allowWhenLocked;
        binding.allowWhenInhibited = options.allowWhenInhibited;
        binding.cooldownMs = options.cooldownMs;
        if (!options.release.empty() && (binding.wheel != WheelDirection::None || binding.modifierOnly)) {
          warnAt(key.source(), "ignoring keybind '{}' (release requires a keyboard key or mouse button)", chord);
          continue;
        }
        // "none" removes whatever an earlier file or the built-in set binds to this chord.
        if (options.action && *options.action == kUnboundAction) {
          std::erase_if(configured, [&](const Keybind& existing) { return sameSpelling(existing, binding); });
          std::erase_if(loaded.keybinds, [&](const Keybind& existing) { return sameChord(existing, binding, mod); });
          continue;
        }
        if (configStore().layeredKeybinds() && key.source().path != nullptr
            && *key.source().path == configStore().rootPath().string() && options.action
            && (retiredDefault(binding, *options.action) || copiedSettingsDefault(entry, binding, options, loaded))) {
          retired += std::format("{}{} = '{}'", retired.empty() ? "" : ", ", chord, *options.action);
          continue;
        }
        if (options.action && !parseAction(*options.action, binding)) {
          warnAt(key.source(), "ignoring keybind '{}' (unknown action '{}')", chord, *options.action);
          continue;
        }
        if (!options.release.empty()) {
          Keybind probe;
          if (!parseAction(options.release, probe)) {
            warnAt(key.source(), "ignoring keybind '{}' (unknown release action '{}')", chord, options.release);
            continue;
          }
          if (probe.action == KeybindAction::LayoutScrollDrag) {
            warnAt(key.source(), "ignoring keybind '{}' (layout-scroll-drag requires a press binding)", chord);
            continue;
          }
          if (const auto invalid =
                  scratchpadSelectorError(loaded, probe).or_else([&] { return effectActionError(loaded, probe); })) {
            warnAt(key.source(), "ignoring keybind '{}' ({})", chord, *invalid);
            continue;
          }
          binding.releaseAction = std::move(options.release);
        }

        if (const auto invalid =
                scratchpadSelectorError(loaded, binding).or_else([&] { return effectActionError(loaded, binding); })) {
          warnAt(key.source(), "ignoring keybind '{}' ({})", chord, *invalid);
          continue;
        }

        if (std::ranges::any_of(configured, [&](const Keybind& existing) { return sameSpelling(existing, binding); })) {
          warnAt(key.source(), "duplicate keybind {}", chord);
        }
        std::erase_if(configured, [&](const Keybind& existing) { return sameSpelling(existing, binding); });
        configured.push_back(std::move(binding));
      }
      // `loaded` holds only the layers under this table, and any spelling of the same keys replaces theirs.
      std::erase_if(loaded.keybinds, [&](const Keybind& existing) {
        return std::ranges::any_of(configured, [&](const Keybind& own) { return sameChord(existing, own, mod); });
      });
      std::ranges::move(configured, std::back_inserter(loaded.keybinds));
      if (!retired.empty()) {
        kLog.info(
            "ignoring retired default keybinds in {} (shipped bindings apply; these lines can be deleted): {}",
            configStore().rootPath().string(), retired
        );
      }
    }

  } // namespace

  void readShippedKeybinds(const toml::table& root, Config& loaded) {
    const toml::table* keybinds = root["keybinds"].as_table();
    if (keybinds == nullptr) {
      return;
    }
    std::vector<EffectReference> effectReferences;
    const std::vector<configmerge::EffectDeclaration> none;
    registry::ReadContext context{
        .loaded = loaded, .effectReferences = effectReferences, .presetDeclarations = none, .poolDeclarations = none
    };
    Section section(*keybinds, "keybinds", configStore().mutableDiagnostics());
    readKeybinds(section, loaded, context);
  }

  registry::Field<Config> keybindsTable() {
    return registry::map<Config>(
        "keybinds", registry::KeyDescription("string_or_table").withFormat("action"), readKeybinds, [] {
          registry::Descriptions keys;
          registry::describeFields(keybindFields(), KeybindOptions{}, "", keys);
          return keys;
        }()
    );
  }

  // libinput swallows the scroll button while it turns motion into scrolling, but a press released without any
  // motion still reaches the compositor as a click, so a bind on that button fires only in that case.
  void warnScrollButtonBinds(const Config& loaded) {
    const auto report = [&loaded](std::optional<uint32_t> button, std::string_view context) {
      if (!button) {
        return;
      }
      if (std::ranges::none_of(loaded.keybinds, [&](const Keybind& bind) { return bind.mouseButton == *button; })) {
        return;
      }
      const char* name = mouseButtonName(*button);
      warnNoSrc(
          "{} claims {} for scrolling, so binds on it fire only when it is released without motion", context,
          name != nullptr ? name : "it"
      );
    };
    report(loaded.input.mouse.scrollButton, "input.mouse.scroll_button");
    for (const Config::Input::Device& device : loaded.input.devices) {
      report(device.scrollButton, "input.device.scroll_button");
    }
  }

  registry::Field<Config> globalShortcutsTable() {
    return registry::map<Config>(
        "global_shortcuts", registry::KeyDescription("table").withFormat("app_id"),
        [](Section& section, Config& loaded, registry::ReadContext&) {
          for (const auto& [appKey, appNode] : section.table()) {
            const std::string app(appKey.str());
            const auto* shortcuts = appNode.as_table();
            if (shortcuts == nullptr) {
              warnAt(appKey.source(), "ignoring global_shortcuts.'{}' (not a table)", app);
              continue;
            }
            auto& target = loaded.globalShortcuts[app];
            for (const auto& [idKey, chordNode] : *shortcuts) {
              const std::string id(idKey.str());
              const auto text = chordNode.value<std::string>();
              if (!text) {
                warnAt(idKey.source(), "ignoring global_shortcuts.'{}'.'{}' (not a string)", app, id);
                continue;
              }
              if (text->empty()) {
                target[id] = std::nullopt;
                continue;
              }
              Keybind bind;
              if (!parseChord(*text, bind) || !bind.submap.empty() || bind.modifierOnly
                  || bind.wheel != WheelDirection::None || bind.mouseButton != 0) {
                warnAt(idKey.source(), "ignoring global_shortcuts.'{}'.'{}' (bad chord '{}')", app, id, *text);
                continue;
              }
              target[id] = Config::GlobalShortcutChord{
                  .modifiers = bind.modifiers, .useMod = bind.useMod, .keysym = bind.keysym
              };
            }
            if (target.empty()) {
              loaded.globalShortcuts.erase(app);
            }
          }
        }
    );
  }

} // namespace andromeda
