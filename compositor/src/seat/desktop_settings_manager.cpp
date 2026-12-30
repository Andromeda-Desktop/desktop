#include "seat/desktop_settings_manager.h"

#include "config/config.h"
#include "config/generated_file.h"
#include "config/managed_settings.h"
#include "config/plain_start.h"
#include "config/store.h"
#include "core/greeter_mode.h"
#include "core/render_device.h"
#include "desktop-unstable-v1-protocol.h"
#include "output/output.h"
#include "output/screens.h"
#include "policy/policy_context.h"
#include "policy/server_requests.h"
#include "seat/keybinds.h"
#include "settings/keybind_parse.h"
#include "surface/client_protocols.h"
#include "surface/dsk_surface.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>
#include <utility>
#include <xkbcommon/xkbcommon.h>

namespace andromeda {

  namespace {

    constexpr uint32_t kVersion = 3;
    constexpr int kCommitVersion = 3;

    DesktopSettingsManager* managerFrom(wl_resource* resource) {
      return static_cast<DesktopSettingsManager*>(wl_resource_get_user_data(resource));
    }

  } // namespace

  DesktopSettingsManager::DesktopSettingsManager(const PolicyContext& context) : m_context(context) {
    m_global =
        wl_global_create(context.model.device.display(), &dsk_settings_manager_v1_interface, kVersion, this, bind);
    m_devices = context.requests.inputDevices();
  }

  DesktopSettingsManager::~DesktopSettingsManager() {
    if (m_applyIdle != nullptr) {
      wl_event_source_remove(m_applyIdle);
    }
    for (wl_resource* resource : m_resources) {
      wl_resource_set_user_data(resource, nullptr);
    }
    if (m_global != nullptr) {
      wl_global_destroy(m_global);
    }
  }

  void DesktopSettingsManager::bind(wl_client* client, void* data, uint32_t version, uint32_t id) {
    auto* self = static_cast<DesktopSettingsManager*>(data);
    wl_resource* resource =
        wl_resource_create(client, &dsk_settings_manager_v1_interface, static_cast<int>(version), id);
    if (resource == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(resource, &kImplementation, self, handleResourceDestroyed);
    self->m_resources.push_back(resource);
    for (const InputDeviceInfo& device : self->m_devices) {
      dsk_settings_manager_v1_send_device_added(resource, device.name.c_str(), device.kind);
    }
    for (const ActionSpec& spec : actionSpecs()) {
      const std::string name(spec.name);
      const std::string param(spec.param);
      const std::string summary(spec.summary);
      dsk_settings_manager_v1_send_action_spec(resource, name.c_str(), param.c_str(), summary.c_str());
    }
    self->sendSettings(resource);
    self->sendKeybinds(resource);
    dsk_settings_manager_v1_send_done(resource);
  }

  void DesktopSettingsManager::handleSet(wl_client*, wl_resource* resource, const char* key, const char* value) {
    // The login screen reads settings (appearance) but changes none.
    if (greeterMode()) {
      dsk_settings_manager_v1_send_failed(resource, key, "read-only on the login screen");
      return;
    }
    if (DesktopSettingsManager* self = managerFrom(resource)) {
      self->set(resource, key, value);
    }
  }

  void DesktopSettingsManager::handleSetInLayer(
      wl_client*, wl_resource* resource, const char* layer, const char* key, const char* value
  ) {
    if (greeterMode()) {
      dsk_settings_manager_v1_send_failed(resource, key, "read-only on the login screen");
      return;
    }
    if (DesktopSettingsManager* self = managerFrom(resource)) {
      self->setInLayer(resource, layer, key, value);
    }
  }

  void DesktopSettingsManager::handleClearLayer(wl_client*, wl_resource* resource, const char* layer) {
    if (DesktopSettingsManager* self = managerFrom(resource)) {
      self->accept(resource, SettingsCommits::ClearLayerRequest{.layer = layer});
    }
  }

  void DesktopSettingsManager::handleCommit(wl_client*, wl_resource* resource, uint32_t generation) {
    if (DesktopSettingsManager* self = managerFrom(resource)) {
      self->m_commits.commit(resource, generation);
      self->scheduleApply();
    }
  }

  void DesktopSettingsManager::handleBind(wl_client*, wl_resource* resource, const char* chord, const char* action) {
    if (greeterMode()) {
      dsk_settings_manager_v1_send_failed(resource, chord, "read-only on the login screen");
      return;
    }
    if (DesktopSettingsManager* self = managerFrom(resource)) {
      self->bindChord(resource, chord, action);
    }
  }

  void DesktopSettingsManager::handleCaptureChord(wl_client*, wl_resource* resource) {
    if (greeterMode()) {
      dsk_settings_manager_v1_send_chord_captured(resource, "");
      return;
    }
    if (DesktopSettingsManager* self = managerFrom(resource)) {
      if (self->m_captureResource != nullptr && self->m_captureResource != resource) {
        dsk_settings_manager_v1_send_chord_captured(self->m_captureResource, "");
      }
      self->m_captureResource = resource;
    }
  }

  void DesktopSettingsManager::handleCancelCapture(wl_client*, wl_resource* resource) {
    if (DesktopSettingsManager* self = managerFrom(resource); self != nullptr && self->m_captureResource == resource) {
      self->finishCapture({});
    }
  }

  void DesktopSettingsManager::handleDestroy(wl_client*, wl_resource* resource) { wl_resource_destroy(resource); }

  void DesktopSettingsManager::handleResourceDestroyed(wl_resource* resource) {
    if (DesktopSettingsManager* self = managerFrom(resource)) {
      std::erase(self->m_resources, resource);
      if (self->m_commits.drop(resource)) {
        self->scheduleApply();
      }
      for (std::vector<SaveWaiter>& waiters : self->m_saving) {
        for (SaveWaiter& waiter : waiters) {
          if (waiter.owner == resource) {
            waiter.owner = nullptr;
          }
        }
      }
      if (self->m_captureResource == resource) {
        self->m_captureResource = nullptr;
      }
    }
  }

  void DesktopSettingsManager::set(wl_resource* resource, std::string_view key, std::string_view value) {
    const std::string keyText(key);
    const auto reject = [&](const std::string& reason) {
      dsk_settings_manager_v1_send_failed(resource, keyText.c_str(), reason.c_str());
    };
    const ManagedSettingParse parsed = parseManagedSetting(key, value);
    if (!parsed.value) {
      reject(parsed.error);
      return;
    }
    if (isShellMirrorSetting(key)) {
      reject(std::format("{} mirrors the shell setting; change the shell's scale instead", key));
      return;
    }
    if (isVolatileSetting(key) && wl_resource_get_version(resource) < 2) {
      reject(std::format("{} needs version 2 of the protocol", key));
      return;
    }
    accept(resource, SettingsCommits::SetRequest{.key = keyText, .value = *parsed.value});
  }

  void DesktopSettingsManager::setInLayer(
      wl_resource* resource, std::string_view layer, std::string_view key, std::string_view value
  ) {
    const std::string keyText(key);
    const auto reject = [&](const std::string& reason) {
      dsk_settings_manager_v1_send_failed(resource, keyText.c_str(), reason.c_str());
    };
    if (layer.empty()) {
      reject("a layer needs a name");
      return;
    }
    if (isVolatileSetting(key)) {
      reject(std::format("{} is volatile; use set", key));
      return;
    }
    const ManagedSettingParse parsed = parseManagedSetting(key, value);
    if (!parsed.value) {
      reject(parsed.error);
      return;
    }
    accept(resource, SettingsCommits::LayerRequest{.layer = std::string(layer), .key = keyText, .value = *parsed.value});
  }

  void DesktopSettingsManager::write(std::string_view key, std::string_view value) {
    const ManagedSettingParse parsed = parseManagedSetting(key, value);
    if (!parsed.value) {
      wlr_log(WLR_ERROR, "settings: %s", parsed.error.c_str());
      return;
    }
    // No owner: nobody waits for a `failed`, and no disconnect drops it.
    m_commits.apply(nullptr, SettingsCommits::SetRequest{.key = std::string(key), .value = *parsed.value});
    scheduleApply();
  }

  void DesktopSettingsManager::accept(wl_resource* resource, SettingsCommits::Request request) {
    if (wl_resource_get_version(resource) >= kCommitVersion) {
      m_commits.queue(resource, std::move(request));
      return;
    }
    m_commits.apply(resource, std::move(request));
    scheduleApply();
  }

  void DesktopSettingsManager::scheduleApply() {
    if (m_applyIdle != nullptr) {
      return;
    }
    m_applyIdle = wl_event_loop_add_idle(
        wl_display_get_event_loop(m_context.model.device.display()),
        [](void* data) { static_cast<DesktopSettingsManager*>(data)->applyCommitted(); }, this
    );
  }

  // One file write and one reload for everything committed this turn; none when nothing moved.
  void DesktopSettingsManager::applyCommitted() {
    m_applyIdle = nullptr;
    SettingsCommits::Turn turn = m_commits.take();
    bool volatileChanged = false;
    std::vector<std::pair<std::string, ManagedSettingValue>> values;
    std::vector<SaveWaiter> waiters;
    for (SettingsCommits::Set& set : turn.sets) {
      if (isVolatileSetting(set.key)) {
        setVolatileSetting(set.key, set.value);
        volatileChanged = true;
        continue;
      }
      if (const std::optional<int64_t> index = workspaceLayoutIndex(set.key)) {
        // A session override from the overview chip or workspace-set-layout would mask the saved choice.
        for (const auto& output : m_context.model.screens.all()) {
          WorkspaceGroup* group = output->workspaceGroup();
          if (Workspace* workspace = group != nullptr ? group->workspaceAt(static_cast<size_t>(*index - 1)) : nullptr) {
            workspace->clearLayoutModeOverride();
          }
        }
      }
      values.emplace_back(set.key, std::move(set.value));
      waiters.push_back({static_cast<wl_resource*>(set.owner), std::move(set.key)});
    }
    bool reload = false;
    if (!values.empty()) {
      // The reload below reads the pending text, not the file the write has not reached yet.
      const std::filesystem::path file = managedSettingsFile(configRootPath());
      saveManagedSettings(file, values, configStore().resolved(), saveDone(std::move(waiters), file));
      reload = true;
    }
    std::vector<std::pair<std::string, ManagedSettingValue>> flat = m_commits.overlay();
    if (flat != m_appliedOverlay) {
      setManagedRuntimeOverlay(flat);
      for (const auto& [key, value] : flat) {
        if (const auto* scale = std::get_if<double>(&value); scale != nullptr && key == "appearance.ui_scale") {
          m_context.model.protocols.dskSurfaces->setInterfaceScale(*scale);
        }
      }
      m_appliedOverlay = std::move(flat);
      reload = true;
    }
    const uint64_t broadcasts = m_broadcasts;
    bool inEffect = true;
    if (reload) {
      const ConfigReloadResult result = reloadConfig();
      m_context.requests.handleConfigReload(result);
      inEffect = result.success;
    }
    if (volatileChanged && m_broadcasts == broadcasts) {
      settingsChanged();
    }
    for (const auto& [owner, generation] : turn.applied) {
      auto* resource = static_cast<wl_resource*>(owner);
      if (inEffect) {
        dsk_settings_manager_v1_send_applied(resource, generation);
      } else {
        dsk_settings_manager_v1_send_failed(resource, "", "the config files do not load; the change applies with the next reload that does");
      }
    }
  }

  void DesktopSettingsManager::bindChord(wl_resource* resource, std::string_view chord, std::string_view action) {
    const std::string chordText(chord);
    const auto reject = [&](const std::string& reason) {
      dsk_settings_manager_v1_send_failed(resource, chordText.c_str(), reason.c_str());
    };
    Keybind parsed;
    if (!parseChord(chord, parsed)) {
      reject(std::format("'{}' is not a chord", chord));
      return;
    }
    if (!action.empty() && action != kUnboundAction && !parseAction(action, parsed)) {
      reject(std::format("'{}' is not an action", action));
      return;
    }
    // One entry per trigger: drop any spelling of the same chord already saved ("super+q" and "Super+Q").
    const std::filesystem::path file = managedSettingsFile(configRootPath());
    for (const auto& [savedChord, savedAction] : documentKeybinds(readGeneratedFile(file))) {
      Keybind saved;
      if (savedChord != chord
          && parseChord(savedChord, saved)
          && sameChord(saved, parsed, m_context.keybinds.modKey())) {
        saveManagedKeybind(file, savedChord, {});
      }
    }
    saveManagedKeybind(file, chord, action, saveDone({{resource, chordText}}, file));
    m_context.requests.handleConfigReload(reloadConfig());
  }

  WriteDone DesktopSettingsManager::saveDone(std::vector<SaveWaiter> waiters, std::filesystem::path file) {
    const auto waiting = m_saving.insert(m_saving.end(), std::move(waiters));
    return [this, waiting, file = std::move(file)](bool ok) {
      const std::vector<SaveWaiter> done = std::move(*waiting);
      m_saving.erase(waiting);
      if (ok) {
        return;
      }
      m_context.requests.handleConfigReload(reloadConfig());
      const std::string reason = std::format("cannot write {}", file.string());
      for (const SaveWaiter& waiter : done) {
        if (waiter.owner != nullptr) {
          dsk_settings_manager_v1_send_failed(waiter.owner, waiter.key.c_str(), reason.c_str());
        }
      }
    };
  }

  void DesktopSettingsManager::sendKeybinds(wl_resource* resource) const {
    std::vector<Keybind> saved;
    std::vector<Keybind> unbound;
    for (const auto& [chord, action] : documentKeybinds(readGeneratedFile(managedSettingsFile(configRootPath())))) {
      Keybind bind;
      if (parseChord(chord, bind)) {
        (action == kUnboundAction ? unbound : saved).push_back(std::move(bind));
      }
    }
    const auto in = [mod = m_context.keybinds.modKey()](const std::vector<Keybind>& binds, const Keybind& bind) {
      return std::ranges::any_of(binds, [&](const Keybind& other) { return sameChord(other, bind, mod); });
    };
    for (const Keybind& bind : config().keybinds) {
      const std::string chord = formatChord(bind);
      const std::string action = formatAction(bind);
      if (chord.empty() || action.empty()) {
        continue;
      }
      dsk_settings_manager_v1_send_keybind(resource, chord.c_str(), action.c_str(), in(saved, bind) ? 1U : 0U);
    }
    for (const Keybind& bind : unbound) {
      const std::string chord = formatChord(bind);
      const std::string action(kUnboundAction);
      dsk_settings_manager_v1_send_keybind(resource, chord.c_str(), action.c_str(), 1U);
    }
  }

  void DesktopSettingsManager::captureChord(uint32_t keysym, uint32_t modifiers) {
    const uint32_t held = modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
    if (held == 0 && keysym == XKB_KEY_Escape) {
      finishCapture({});
      return;
    }
    Keybind bind;
    bind.keysym = xkb_keysym_to_lower(keysym);
    bind.modifiers = held;
    const uint32_t mod = m_context.keybinds.modKey();
    if (mod != 0 && (held & mod) == mod) {
      bind.useMod = true;
      bind.modifiers &= ~mod;
    }
    finishCapture(formatChord(bind));
  }

  void DesktopSettingsManager::finishCapture(std::string_view chord) {
    wl_resource* resource = std::exchange(m_captureResource, nullptr);
    if (resource != nullptr) {
      const std::string text(chord);
      dsk_settings_manager_v1_send_chord_captured(resource, text.c_str());
    }
  }

  void DesktopSettingsManager::sendSettings(wl_resource* resource) const {
    // What is in force: a plain start turns glass and animations off without writing it anywhere.
    Config shown = configStore().resolved();
    if (configStore().plain()) {
      applyPlainStart(shown);
    }
    const std::span<const std::string_view> keys = managedSettingKeys();
    const std::string document = readGeneratedFile(managedSettingsFile(configRootPath()));
    const std::vector<bool> customizedKeys = documentSetsKeys(document, keys);
    for (std::size_t i = 0; i < keys.size(); ++i) {
      const std::string_view key = keys[i];
      const std::string keyText(key);
      const std::string value = managedSettingValue(shown, key);
      const uint32_t customized = customizedKeys[i] ? 1U : 0U;
      dsk_settings_manager_v1_send_setting(resource, keyText.c_str(), value.c_str(), customized);
    }
    // Every workspace slot in use gets a value, so a removed rule reaches Settings as unset ("").
    const std::vector<std::pair<int64_t, std::string>> rules = documentWorkspaceLayouts(document);
    int64_t slots = 0;
    for (const auto& [index, mode] : rules) {
      slots = std::max(slots, index);
    }
    for (const auto& output : m_context.model.screens.all()) {
      if (const WorkspaceGroup* group = output->workspaceGroup()) {
        slots = std::max(slots, static_cast<int64_t>(group->workspaceCount()));
      }
    }
    for (int64_t index = 1; index <= slots; ++index) {
      const auto rule = std::ranges::find(rules, index, &std::pair<int64_t, std::string>::first);
      const std::string key = workspaceLayoutKey(index);
      const std::string value = rule != rules.end() ? rule->second : std::string();
      dsk_settings_manager_v1_send_setting(resource, key.c_str(), value.c_str(), rule != rules.end() ? 1U : 0U);
    }
    if (wl_resource_get_version(resource) >= 2) {
      for (const std::string_view key : volatileSettingKeys()) {
        const std::string keyText(key);
        const std::string value = managedSettingValue(shown, key);
        dsk_settings_manager_v1_send_setting(resource, keyText.c_str(), value.c_str(), 0U);
      }
    }
  }

  void DesktopSettingsManager::settingsFileMaybeChanged() {
    if (readGeneratedFile(managedSettingsFile(configRootPath())) != m_sentDocument) {
      settingsChanged();
    }
  }

  void DesktopSettingsManager::settingsChanged() {
    ++m_broadcasts;
    m_sentDocument = readGeneratedFile(managedSettingsFile(configRootPath()));
    for (wl_resource* resource : m_resources) {
      sendSettings(resource);
      sendKeybinds(resource);
      dsk_settings_manager_v1_send_done(resource);
    }
  }

  void DesktopSettingsManager::devicesChanged() {
    std::vector<InputDeviceInfo> devices = m_context.requests.inputDevices();
    if (devices == m_devices) {
      return;
    }
    for (wl_resource* resource : m_resources) {
      for (const InputDeviceInfo& old : m_devices) {
        if (std::ranges::find(devices, old) == devices.end()) {
          dsk_settings_manager_v1_send_device_removed(resource, old.name.c_str());
        }
      }
      for (const InputDeviceInfo& device : devices) {
        if (std::ranges::find(m_devices, device) == m_devices.end()) {
          dsk_settings_manager_v1_send_device_added(resource, device.name.c_str(), device.kind);
        }
      }
      dsk_settings_manager_v1_send_done(resource);
    }
    m_devices = std::move(devices);
  }

  const struct dsk_settings_manager_v1_interface DesktopSettingsManager::kImplementation = {
      .destroy = DesktopSettingsManager::handleDestroy,
      .set = DesktopSettingsManager::handleSet,
      .bind = DesktopSettingsManager::handleBind,
      .capture_chord = DesktopSettingsManager::handleCaptureChord,
      .cancel_capture = DesktopSettingsManager::handleCancelCapture,
      .set_in_layer = DesktopSettingsManager::handleSetInLayer,
      .clear_layer = DesktopSettingsManager::handleClearLayer,
      .commit = DesktopSettingsManager::handleCommit,
  };

} // namespace andromeda
