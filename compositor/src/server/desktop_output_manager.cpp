#include "server/desktop_output_manager.h"

#include "config/change.h"
#include "config/config.h"
#include "config/resolve.h"
#include "core/log.h"
#include "core/render_device.h"
#include "desktop-unstable-v1-protocol.h"
#include "output/display_store.h"
#include "output/output.h"
#include "output/screens.h"
#include "policy/policy_context.h"
#include "policy/server_requests.h"
#include "qos/holds.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace andromeda {

  namespace {
    constexpr Logger kLog("output");

    constexpr uint32_t kVersion = 1;

    DesktopOutputManager* managerFrom(wl_resource* resource) {
      return static_cast<DesktopOutputManager*>(wl_resource_get_user_data(resource));
    }

    Output* outputNamed(const PolicyContext& context, std::string_view connector) {
      for (const auto& output : context.model.screens.all()) {
        if (connector == output->wlr()->name) {
          return output.get();
        }
      }
      return nullptr;
    }

    enum class PropertyKind : uint8_t { Bool, Int, Real, Choice, Workspaces, ColorProfile };

    constexpr std::array<std::string_view, 5> kVrr = {"disabled", "always", "fullscreen", "fullscreen_any", "games"};
    constexpr std::array<std::string_view, 4> kHdr = {"off", "on", "auto", "fullscreen"};
    constexpr std::array<std::string_view, 2> kAxis = {"vertical", "horizontal"};
    constexpr std::array<std::string_view, 2> kLidClose = {"disable", "keep"};
    constexpr std::array<std::string_view, 3> kAutoRotate = {"tablet", "always", "never"};
    // In wl_output_transform order.
    constexpr std::array<std::string_view, 8> kTransforms = {
        "normal", "90", "180", "270", "flipped", "flipped-90", "flipped-180", "flipped-270",
    };

    // Enumerators and choice arrays share their order.
    std::string property(const OutputRule& rule, std::string_view key) {
      if (key == "vrr") {
        return std::string(kVrr[static_cast<size_t>(rule.vrr)]);
      }
      if (key == "hdr") {
        return std::string(kHdr[static_cast<size_t>(rule.hdr)]);
      }
      if (key == "color_profile") {
        return rule.colorProfile;
      }
      if (key == "sdr_white") {
        return std::format("{:g}", rule.sdrWhite);
      }
      if (key == "tearing") {
        return rule.allowTearing ? "true" : "false";
      }
      if (key == "workspaces") {
        if (const auto* count = rule.workspaces ? std::get_if<size_t>(&*rule.workspaces) : nullptr) {
          return std::to_string(*count);
        }
        return rule.workspaces ? "named" : "dynamic";
      }
      if (key == "min_workspaces") {
        return std::to_string(rule.minWorkspaces);
      }
      if (key == "cyclic_workspaces") {
        return rule.cyclicWorkspaces ? "true" : "false";
      }
      if (key == "lid_close") {
        return std::string(kLidClose[static_cast<size_t>(rule.lidClose)]);
      }
      if (key == "auto_rotate") {
        return std::string(kAutoRotate[static_cast<size_t>(rule.autoRotate)]);
      }
      if (key == "rotation_lock") {
        return rule.rotationLock ? std::string(kTransforms.at(static_cast<size_t>(*rule.rotationLock))) : "";
      }
      return std::string(kAxis[static_cast<size_t>(rule.workspaceAxis)]);
    }

    struct PropertySpec {
      std::string_view key;
      PropertyKind kind;
      double min = 0.0;
      double max = 0.0;
      std::span<const std::string_view> choices{};
    };

    // The ranges repeat the [output] reader's own.
    constexpr std::array kProperties = {
        PropertySpec{"vrr", PropertyKind::Choice, 0, 0, kVrr},
        PropertySpec{"hdr", PropertyKind::Choice, 0, 0, kHdr},
        PropertySpec{"sdr_white", PropertyKind::Real, 80, 1000},
        PropertySpec{"tearing", PropertyKind::Bool},
        PropertySpec{"workspaces", PropertyKind::Workspaces, 1, 64},
        PropertySpec{"min_workspaces", PropertyKind::Int, 1, 64},
        PropertySpec{"cyclic_workspaces", PropertyKind::Bool},
        PropertySpec{"workspace_axis", PropertyKind::Choice, 0, 0, kAxis},
        PropertySpec{"lid_close", PropertyKind::Choice, 0, 0, kLidClose},
        PropertySpec{"color_profile", PropertyKind::ColorProfile},
        PropertySpec{"auto_rotate", PropertyKind::Choice, 0, 0, kAutoRotate},
        PropertySpec{"rotation_lock", PropertyKind::Choice, 0, 0, kTransforms},
    };

    std::optional<SavedProperty> parseProperty(const PropertySpec& spec, std::string_view text) {
      if (text.empty()) {
        return SavedProperty{std::monostate{}};
      }
      switch (spec.kind) {
      case PropertyKind::Bool:
        if (text == "true" || text == "false") {
          return SavedProperty{text == "true"};
        }
        return std::nullopt;
      case PropertyKind::Workspaces:
        if (text == "dynamic") {
          return SavedProperty{std::string(text)};
        }
        [[fallthrough]];
      case PropertyKind::Int: {
        int64_t value = 0;
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (error != std::errc{} || end != text.data() + text.size() || value < spec.min || value > spec.max) {
          return std::nullopt;
        }
        return SavedProperty{value};
      }
      case PropertyKind::Real: {
        double value = 0.0;
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (error != std::errc{} || end != text.data() + text.size() || value < spec.min || value > spec.max) {
          return std::nullopt;
        }
        return SavedProperty{value};
      }
      case PropertyKind::ColorProfile:
        if (text == kNativeColorProfile || text.starts_with('/')) {
          return SavedProperty{std::string(text)};
        }
        return std::nullopt;
      case PropertyKind::Choice:
        if (std::ranges::find(spec.choices, text) != spec.choices.end()) {
          return SavedProperty{std::string(text)};
        }
        return std::nullopt;
      }
      return std::nullopt;
    }

  } // namespace

  DesktopOutputManager::DesktopOutputManager(const PolicyContext& context) : m_context(context) {
    m_global = wl_global_create(context.model.device.display(), &dsk_output_manager_v1_interface, kVersion, this, bind);
  }

  DesktopOutputManager::~DesktopOutputManager() {
    for (wl_resource* resource : m_resources) {
      wl_resource_set_user_data(resource, nullptr);
    }
    if (m_global != nullptr) {
      wl_global_destroy(m_global);
    }
  }

  void DesktopOutputManager::bind(wl_client* client, void* data, uint32_t version, uint32_t id) {
    auto* self = static_cast<DesktopOutputManager*>(data);
    wl_resource* resource = wl_resource_create(client, &dsk_output_manager_v1_interface, static_cast<int>(version), id);
    if (resource == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(resource, &kImplementation, self, handleResourceDestroyed);
    self->m_resources.push_back(resource);
    for (const auto& output : self->m_context.model.screens.all()) {
      sendState(resource, *output);
      self->sendProperties(resource, *output);
    }
    dsk_output_manager_v1_send_done(resource);
  }

  void
  DesktopOutputManager::handleSetMirror(wl_client*, wl_resource* resource, const char* target, const char* source) {
    if (DesktopOutputManager* self = managerFrom(resource)) {
      self->apply(resource, target, source);
    }
  }

  void DesktopOutputManager::handleClearMirror(wl_client*, wl_resource* resource, const char* target) {
    if (DesktopOutputManager* self = managerFrom(resource)) {
      self->apply(resource, target, {});
    }
  }

  void DesktopOutputManager::handleSetProperty(
      wl_client*, wl_resource* resource, const char* target, const char* key, const char* value
  ) {
    if (DesktopOutputManager* self = managerFrom(resource)) {
      self->setProperty(resource, target, key, value);
    }
  }

  void DesktopOutputManager::handleDestroy(wl_client*, wl_resource* resource) { wl_resource_destroy(resource); }

  void DesktopOutputManager::handleResourceDestroyed(wl_resource* resource) {
    if (DesktopOutputManager* self = managerFrom(resource)) {
      std::erase(self->m_resources, resource);
    }
  }

  void DesktopOutputManager::apply(wl_resource* resource, std::string_view target, std::string_view source) {
    const std::string targetName(target);
    Output* targetOutput = outputNamed(m_context, target);
    Output* sourceOutput = source.empty() ? nullptr : outputNamed(m_context, source);
    const char* reason = nullptr;
    if (targetOutput == nullptr || (!source.empty() && sourceOutput == nullptr)) {
      reason = "unknown output";
    } else if (sourceOutput == targetOutput) {
      reason = "an output cannot mirror itself";
    } else if (sourceOutput != nullptr && (sourceOutput->mirrorSource() != nullptr || !sourceOutput->desktopEnabled())) {
      // desktopEnabled, not onDesktop: an output's first enable commit is still in flight right after it appears.
      reason = "the source is not on the desktop";
    } else if (sourceOutput != nullptr && std::ranges::any_of(m_context.model.screens.all(), [&](const auto& output) {
                 return output->mirrorSource() == targetOutput;
               })) {
      reason = "the target is being mirrored";
    }
    if (reason != nullptr) {
      dsk_output_manager_v1_send_failed(resource, targetName.c_str(), reason);
      return;
    }
    m_context.requests.setOutputMirror(*targetOutput, sourceOutput);
  }

  void DesktopOutputManager::setProperty(
      wl_resource* resource, std::string_view target, std::string_view key, std::string_view value
  ) {
    if (const std::optional<std::string> failure = saveProperty(target, key, value)) {
      dsk_output_manager_v1_send_failed(resource, std::string(target).c_str(), failure->c_str());
    }
  }

  std::optional<std::string>
  DesktopOutputManager::saveProperty(std::string_view target, std::string_view key, std::string_view value) {
    Output* output = outputNamed(m_context, target);
    if (output == nullptr) {
      return "unknown output";
    }
    if (key == "rotation_lock" && value == "current") {
      value = kTransforms.at(static_cast<size_t>(output->wlr()->transform));
    }
    const auto spec = std::ranges::find(kProperties, key, &PropertySpec::key);
    if (spec == kProperties.end()) {
      return std::format("'{}' is not a display property", key);
    }
    const std::optional<SavedProperty> parsed = parseProperty(*spec, value);
    if (!parsed) {
      return std::format("'{}' is not a valid {}", value, key);
    }
    // Settings learns here why a file it was given is no profile; a saved one that goes bad later shows as failed.
    if (spec->kind == PropertyKind::ColorProfile && !value.empty()) {
      if (const ColorProfile profile = loadColorProfile(value, output->wlr()->default_primaries); !profile.error.empty()) {
        return profile.error;
      }
    }
    const std::string name = savedOutputName(output->identity());
    const ConfigOwnedOutput owned = configOwnedOutput(config(), configRootOutputTables(), output->identity());
    if (owned.sets(key)) {
      return std::format("[output.{}] {} is set in {}", owned.tables.front(), key, configRootPath().filename().string());
    }
    // config.toml's min_workspaces needs dynamic workspaces; a saved count or name list would break the merged table.
    if (key == "workspaces" && std::holds_alternative<int64_t>(*parsed) && owned.sets("min_workspaces")) {
      return std::format(
          "[output.{}] min_workspaces is set in {}, which needs dynamic workspaces", owned.tables.front(),
          configRootPath().filename().string()
      );
    }
    const std::optional<std::filesystem::path> displays = includedDisplaysFile();
    if (!displays.has_value()) {
      return configRootPath().filename().string() + " does not include displays.toml";
    }
    const std::filesystem::path& file = *displays;
    // The reader refuses min_workspaces next to a fixed count, so a count drops it and the minimum needs dynamic.
    const OutputRule* rule = findOutputRule(config(), output->identity());
    const bool fixedCount = rule != nullptr && rule->workspaces.has_value();
    if (key == "min_workspaces" && fixedCount && !std::holds_alternative<std::monostate>(*parsed)) {
      return "min_workspaces applies to dynamic workspaces";
    }
    const auto logFailure = [file](bool ok) {
      if (!ok) {
        kLog.warn("cannot write {}", file.string());
      }
    };
    if (key == "workspaces" && std::holds_alternative<int64_t>(*parsed)) {
      saveOutputProperty(file, name, "min_workspaces", std::monostate{}, logFailure);
    }
    // The reload reads displays.toml from disk, so it waits for the write; a queued earlier write shares this result.
    saveOutputProperty(file, name, key, *parsed, [this, logFailure](bool ok) {
      logFailure(ok);
      if (ok) {
        m_context.requests.handleConfigReload(reloadConfig());
      }
    });
    return std::nullopt;
  }

  void DesktopOutputManager::propertiesChanged() {
    for (wl_resource* resource : m_resources) {
      for (const auto& output : m_context.model.screens.all()) {
        sendProperties(resource, *output);
      }
      dsk_output_manager_v1_send_done(resource);
    }
  }

  void DesktopOutputManager::sendProperties(wl_resource* resource, const Output& output) {
    const OutputRule* found = findOutputRule(config(), output.identity());
    const OutputRule rule = found != nullptr ? *found : OutputRule{};
    for (const PropertySpec& spec : kProperties) {
      const std::string key(spec.key);
      const std::string value = property(rule, spec.key);
      dsk_output_manager_v1_send_property(resource, output.wlr()->name, key.c_str(), value.c_str());
    }
    const ConfigOwnedOutput owned = configOwnedOutput(config(), configRootOutputTables(), output.identity());
    std::string keys;
    for (const std::string& key : owned.keys) {
      keys += keys.empty() ? key : " " + key;
    }
    dsk_output_manager_v1_send_property(resource, output.wlr()->name, "config_keys", keys.c_str());
    // Table names can hold spaces (an EDID descriptor), so they are one per line.
    std::string tables;
    for (const std::string& table : owned.tables) {
      tables += tables.empty() ? table : "\n" + table;
    }
    dsk_output_manager_v1_send_property(resource, output.wlr()->name, "config_tables", tables.c_str());
    const std::string cap = output.refreshCapLimits()
        ? std::format("{} {}", qos::registry().refreshCap, qos::Registry::kRefreshCapReason)
        : std::string();
    dsk_output_manager_v1_send_property(resource, output.wlr()->name, "refresh_cap", cap.c_str());
    dsk_output_manager_v1_send_property(
        resource, output.wlr()->name, "lid_hold", m_context.requests.lidHoldShown(output) ? "1" : ""
    );
    const ColorProfile& profile = output.colorProfile();
    dsk_output_manager_v1_send_property(resource, output.wlr()->name, "color_profile_name", profile.name.c_str());
    dsk_output_manager_v1_send_property(
        resource, output.wlr()->name, "color_profile_state",
        profile.setting.empty() ? "" : !profile.error.empty() ? "failed" : output.hdrActive() ? "hdr" : "on"
    );
    dsk_output_manager_v1_send_property(resource, output.wlr()->name, "native_colors", output.describesColors() ? "1" : "");
    dsk_output_manager_v1_send_property(
        resource, output.wlr()->name, "rotation", std::string(m_context.requests.rotationStatus(output)).c_str()
    );
    dsk_output_manager_v1_send_property(resource, output.wlr()->name, "fullscreen", output.fullscreenShown() ? "1" : "");
    dsk_output_manager_v1_send_property(
        resource, output.wlr()->name, "fullscreen_app", output.fullscreenApp().value_or("").c_str()
    );
  }

  void DesktopOutputManager::outputPropertiesChanged(const Output& output) {
    for (wl_resource* resource : m_resources) {
      sendProperties(resource, output);
      dsk_output_manager_v1_send_done(resource);
    }
  }

  void DesktopOutputManager::broadcast(const Output& output) {
    for (wl_resource* resource : m_resources) {
      sendState(resource, output);
    }
  }

  void DesktopOutputManager::sendState(wl_resource* resource, const Output& output) {
    const Output* source = output.mirrorSource();
    dsk_output_manager_v1_send_mirror(resource, output.wlr()->name, source != nullptr ? source->wlr()->name : "");
  }

  const struct dsk_output_manager_v1_interface DesktopOutputManager::kImplementation = {
      .destroy = DesktopOutputManager::handleDestroy,
      .set_mirror = DesktopOutputManager::handleSetMirror,
      .clear_mirror = DesktopOutputManager::handleClearMirror,
      .set_property = DesktopOutputManager::handleSetProperty,
  };

} // namespace andromeda
