#include "server/ipc_commands.h"

#include "agent/sessions.h"

#include "config/change.h"
#include "config/config.h"
#include "config/loader.h"
#include "config/overrides.h"
#include "config/store.h"
#include "core/auto_rotate.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/input_capture.h"
#include "layer/layer_shell_permissions.h"
#include "layer/layer_surface.h"
#include "lock/session_lock.h"
#include "output/mode_selection.h"
#include "output/output.h"
#include "output/output_configurator.h"
#include "overview/overview.h"
#include "overview/snap_assist.h"
#include "qos/holds.h"
#include "scene/effect_registry.h"
#include "scene/effect_selection.h"
#include "seat/focus.h"
#include "seat/global_shortcut_service.h"
#include "seat/keybinds.h"
#include "seat/keyboards.h"
#include "server/app_menu.h"
#include "server/server.h"
#include "settings/identity.h"
#include "settings/snap.h"
#include "shell_link/color_manager.h"
#include "shell_link/desktop_shell.h"
#include "util/surface_client.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <drm_fourcc.h>
#include <map>
#include <nlohmann/json.hpp>
#include <print>
#include <ranges>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <utility>

extern "C" {
#include <andromedafx/render/effect.h>
}

namespace andromeda {

  nlohmann::json IpcCommands::inputCapturePermissions(Server& server, std::string_view) {
    auto result = nlohmann::json::array();
    if (auto* capture = server.inputCapture()) {
      for (const auto& permission : capture->permissions()) {
        result.push_back(
            {{"id", permission.id},
             {"application", permission.application},
             {"capabilities", permission.capabilities},
             {"persist_mode", permission.persistMode}}
        );
      }
    }
    return nlohmann::json{{"ok", std::move(result)}};
  }

  nlohmann::json IpcCommands::layerShellPermissions(Server& server, std::string_view) {
    return nlohmann::json{{"ok", server.layerShellPermissions().apps()}};
  }

  void IpcCommands::layerShellRevoke(Server& server, std::string_view arg, IpcReply reply) {
    if (arg.empty() || arg.find_first_of(" \t\r\n") != std::string_view::npos) {
      reply(nlohmann::json{{"err", "usage: layer-shell-revoke <sandbox_engine/app_id|all>"}});
      return;
    }
    server.revokeLayerShellAccess(arg, [reply = std::move(reply)](bool revoked) {
      reply(
          revoked ? nlohmann::json{{"ok", true}}
                  : nlohmann::json{{"err", "unable to revoke layer-shell access (unknown app or state write failed)"}}
      );
    });
  }

  void IpcCommands::inputCaptureRevoke(Server& server, std::string_view arg, IpcReply reply) {
    auto* capture = server.inputCapture();
    if (arg.empty() || arg.find_first_of(" \t\r\n") != std::string_view::npos) {
      reply(nlohmann::json{{"err", "usage: input-capture-revoke <id|all>"}});
      return;
    }
    if (capture == nullptr) {
      reply(nlohmann::json{{"err", "unable to revoke input capture permission (no input capture)"}});
      return;
    }
    capture->revokePermission(arg, [reply = std::move(reply)](bool revoked) {
      reply(
          revoked
              ? nlohmann::json{{"ok", true}}
              : nlohmann::json{{"err", "unable to revoke input capture permission (invalid id or state write failed)"}}
      );
    });
  }

  namespace {
    nlohmann::json agentSessionJson(const agent::SessionInfo& session) {
      return {
          {"id", session.id},
          {"state", agent::stateName(session.state)},
          {"pid", session.pid},
          {"display", session.display},
      };
    }
  } // namespace

  nlohmann::json IpcCommands::agentSessions(Server& server, std::string_view) {
    auto sessions = nlohmann::json::array();
    if (const agent::Sessions* owner = server.agentSessions()) {
      for (const agent::SessionInfo& session : owner->list()) {
        sessions.push_back(agentSessionJson(session));
      }
    }
    return nlohmann::json{{"ok", std::move(sessions)}};
  }

  void IpcCommands::agentSessionStart(Server& server, std::string_view arg, IpcReply reply) {
    agent::Sessions* sessions = server.agentSessions();
    if (sessions == nullptr) {
      reply(nlohmann::json{{"err", "agent sessions start only from the user's own session"}});
      return;
    }
    OutputMode mode;
    if (!parseOutputMode(arg, mode)) {
      reply(nlohmann::json{{"err", "usage: agent-session-start <WIDTHxHEIGHT>"}});
      return;
    }
    sessions->start(
        mode.width, mode.height, [reply = std::move(reply)](std::expected<agent::SessionInfo, std::string> started) {
          reply(started ? nlohmann::json{{"ok", agentSessionJson(*started)}} : nlohmann::json{{"err", started.error()}});
        }
    );
  }

  namespace {
    std::optional<std::uint32_t> agentSessionId(std::string_view arg) {
      std::uint32_t id = 0;
      const auto [end, error] = std::from_chars(arg.data(), arg.data() + arg.size(), id);
      return error == std::errc{} && end == arg.data() + arg.size() ? std::optional(id) : std::nullopt;
    }
  } // namespace

  nlohmann::json IpcCommands::agentSessionEnd(Server& server, std::string_view arg) {
    const std::optional<std::uint32_t> id = agentSessionId(arg);
    if (!id.has_value()) {
      return nlohmann::json{{"err", "usage: agent-session-end <id>"}};
    }
    agent::Sessions* sessions = server.agentSessions();
    if (sessions == nullptr || !sessions->end(*id)) {
      return nlohmann::json{{"err", "no such agent session, or it is ending"}};
    }
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::agentSessionResume(Server& server, std::string_view arg) {
    const std::optional<std::uint32_t> id = agentSessionId(arg);
    if (!id.has_value()) {
      return nlohmann::json{{"err", "usage: agent-session-resume <id>"}};
    }
    agent::Sessions* sessions = server.agentSessions();
    if (sessions == nullptr || !sessions->resume(*id)) {
      return nlohmann::json{{"err", "no such stopped agent session"}};
    }
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::trustedBinaries(Server& server, std::string_view) {
    auto* capture = server.inputCapture();
    return nlohmann::json{
        {"ok", capture != nullptr ? capture->permissionStore().binaries() : std::vector<std::string>{}}
    };
  }

  void IpcCommands::trustedBinaryAdd(Server& server, std::string_view arg, IpcReply reply) {
    if (arg.empty() || arg.find_first_of("\r\n") != std::string_view::npos) {
      reply(nlohmann::json{{"err", "usage: trusted-binary-add <path>"}});
      return;
    }
    auto* capture = server.inputCapture();
    if (capture == nullptr) {
      reply(nlohmann::json{{"err", "no input capture"}});
      return;
    }
    capture->permissionStore().addBinary(
        arg, [reply = std::move(reply)](std::expected<std::string, std::string> added) {
          reply(added ? nlohmann::json{{"ok", *added}} : nlohmann::json{{"err", added.error()}});
        }
    );
  }

  void IpcCommands::trustedBinaryRemove(Server& server, std::string_view arg, IpcReply reply) {
    auto* capture = server.inputCapture();
    if (capture == nullptr) {
      reply(nlohmann::json{{"err", "unable to remove (not in the list or state write failed)"}});
      return;
    }
    capture->permissionStore().removeBinary(arg, [reply = std::move(reply)](bool removed) {
      reply(
          removed ? nlohmann::json{{"ok", true}}
                  : nlohmann::json{{"err", "unable to remove (not in the list or state write failed)"}}
      );
    });
  }

  nlohmann::json IpcCommands::globalShortcuts(Server& server, std::string_view) {
    auto grants = nlohmann::json::object();
    auto sessions = nlohmann::json::array();
    if (const auto* service = server.globalShortcuts()) {
      const ShortcutRegistry& registry = service->registry();
      for (const auto& [app, chords] : registry.grants()) {
        auto& entry = grants[app] = nlohmann::json::object();
        for (const auto& [id, chord] : chords) {
          entry[id] = describeChord(chord);
        }
      }
      constexpr std::array kPhases{"unbound", "approving", "bound", "closed"};
      constexpr std::array kSources{"none", "config", "stored"};
      constexpr std::array kConflicts{"none", "unassigned", "disabled", "reserved", "in_use"};
      for (const ShortcutSessionId id : registry.sessions()) {
        auto shortcuts = nlohmann::json::array();
        for (const ShortcutState& state : registry.shortcuts(id)) {
          shortcuts.push_back(
              {{"id", state.id},
               {"description", state.description},
               {"trigger", state.chord ? nlohmann::json(describeChord(*state.chord)) : nlohmann::json(nullptr)},
               {"source", kSources.at(static_cast<size_t>(state.source))},
               {"conflict", kConflicts.at(static_cast<size_t>(state.conflict))}}
          );
        }
        const std::string* app = registry.app(id);
        sessions.push_back(
            {{"app", app != nullptr ? *app : std::string{}},
             {"phase", kPhases.at(static_cast<size_t>(registry.phase(id)))},
             {"shortcuts", std::move(shortcuts)}}
        );
      }
    }
    return nlohmann::json{{"ok", {{"grants", std::move(grants)}, {"sessions", std::move(sessions)}}}};
  }

  // "<app> <id> <chord|off>": the id may hold spaces, the app and the chord cannot. A refused chord is an ok reply with
  // assigned false and the reason, so a settings client can show it.
  void IpcCommands::globalShortcutsAssign(Server& server, std::string_view arg, IpcReply reply) {
    const auto first = arg.find(' ');
    const auto last = arg.rfind(' ');
    if (first == std::string_view::npos || first == last || first == 0 || last + 1 == arg.size()) {
      reply(nlohmann::json{{"err", "usage: global-shortcuts-assign <app-id> <shortcut-id> <chord|off>"}});
      return;
    }
    const std::string chord(arg.substr(last + 1));
    auto* service = server.globalShortcuts();
    if (service == nullptr) {
      reply(nlohmann::json{{"err", "global shortcuts are not available"}});
      return;
    }
    service->assign(
        arg.substr(0, first), arg.substr(first + 1, last - first - 1), chord == "off" ? "" : chord,
        [reply = std::move(reply), chord](const GlobalShortcutService::Assigned& assigned) {
          using enum GlobalShortcutService::Assigned::Result;
          switch (assigned.result) {
          case Ok:
            reply(nlohmann::json{{"ok", {{"assigned", true}}}});
            return;
          case BadChord:
            reply(nlohmann::json{{"err", std::format("not a key chord: {}", chord)}});
            return;
          case Reserved:
            reply(nlohmann::json{{"ok", {{"assigned", false}, {"reason", "reserved"}}}});
            return;
          case InUse:
            reply(nlohmann::json{{"ok", {{"assigned", false}, {"reason", "in_use"}, {"holder", assigned.holder}}}});
            return;
          case WriteFailed:
            reply(nlohmann::json{{"err", "unable to assign the global shortcut (the settings file could not be written)"}});
            return;
          }
          std::unreachable();
        }
    );
  }

  void IpcCommands::globalShortcutsRevoke(Server& server, std::string_view arg, IpcReply reply) {
    if (arg.empty() || arg.find_first_of(" \t\r\n") != std::string_view::npos) {
      reply(nlohmann::json{{"err", "usage: global-shortcuts-revoke <app-id|all>"}});
      return;
    }
    auto* service = server.globalShortcuts();
    if (service == nullptr) {
      reply(nlohmann::json{{"err", "unable to revoke global shortcuts (the grant file could not be written)"}});
      return;
    }
    service->revoke(arg == "all" ? std::string_view{} : arg, [reply = std::move(reply)](bool revoked) {
      reply(
          revoked ? nlohmann::json{{"ok", true}}
                  : nlohmann::json{{"err", "unable to revoke global shortcuts (the grant file could not be written)"}}
      );
    });
  }

  std::optional<EffectAudio> IpcCommands::parseAudioSpectrum(const nlohmann::json& request) {
    if (!request.is_object()
        || request.size() != 3
        || !request.contains("cmd")
        || request["cmd"] != "effect-audio"
        || !request.contains("version")
        || !request["version"].is_number_integer()
        || request["version"] != 2
        || !request.contains("bands")
        || !request["bands"].is_array()
        || request["bands"].size() != FX_AUDIO_BANDS) {
      return std::nullopt;
    }
    EffectAudio audio{};
    for (size_t i = 0; i < FX_AUDIO_BANDS; ++i) {
      const auto& band = request["bands"][i];
      if (!band.is_number()) {
        return std::nullopt;
      }
      const double value = band.get<double>();
      if (!(value >= 0.0 && value <= 1.0)) {
        return std::nullopt;
      }
      audio[i] = static_cast<float>(value);
    }
    audio[FX_AUDIO_BANDS] = 1.0F;
    return audio;
  }

  namespace {
    const char* layerName(uint32_t layer) {
      switch (layer) {
      case ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND:
        return "background";
      case ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM:
        return "bottom";
      case ZWLR_LAYER_SHELL_V1_LAYER_TOP:
        return "top";
      case ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY:
        return "overlay";
      default:
        return "unknown";
      }
    }

    const char* keyboardInteractivityName(uint32_t interactivity) {
      switch (interactivity) {
      case ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE:
        return "none";
      case ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE:
        return "exclusive";
      case ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND:
        return "on_demand";
      default:
        return "unknown";
      }
    }

    constexpr std::pair<uint32_t, const char*> kLayerAnchors[] = {
        {ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP, "top"},
        {ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM, "bottom"},
        {ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT, "left"},
        {ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT, "right"},
    };

    const char* layoutModeName(LayoutMode mode) {
      switch (mode) {
      case LayoutMode::Scrolling:
        return "scrolling";
      case LayoutMode::Dwindle:
        return "dwindle";
      case LayoutMode::Master:
        return "master";
      case LayoutMode::Floating:
        return "floating";
      }
      return "unknown";
    }

    void printFrameRates(const nlohmann::json& ok) {
      for (const auto& game : ok) {
        const double limit = game.value("frame_limit", 0.0);
        std::println(
            "{}: {} fps, 1% low {}{}", game.value("title", ""), game.value("frame_rate", 0.0),
            game.at("frame_rate_low").is_null() ? "-" : std::format("{}", game.at("frame_rate_low").get<double>()),
            limit > 0.0 ? std::format(", limit {}", limit) : ""
        );
      }
    }

    // One human row per window entry; `focused-window` prints the same row for its reply.
    void printWindowRow(const nlohmann::json& entry) {
      const std::string appId = entry.value("app_id", "");
      const std::string title = entry.value("title", "");
      const std::string xdgTag = entry.value("xdg_tag", "");
      const std::string xdgTagSuffix = xdgTag.empty() ? "" : " [xdg_tag=" + xdgTag + "]";
      const std::string contentType = entry.value("content_type", "none");
      const std::string contentTypeSuffix = contentType == "none" ? "" : " [content_type=" + contentType + "]";
      const std::string scratchpad = entry.value("scratchpad", "");
      const std::string scratchpadSuffix = scratchpad.empty() ? "" : " [scratchpad=" + scratchpad + "]";
      const std::string_view minimizedSuffix = entry.value("minimized", false) ? " [minimized]" : "";
      std::println(
          "{}{}{}\t{}\t[{} {}x{}{:+}{:+}]{}{}{}{}",
          entry.value("focused", false) ? "*" : (entry.value("urgent", false) ? "!" : " "),
          entry.value("xwayland", false) ? "[Xwayland] " : "", appId.empty() ? "-" : appId, title.empty() ? "-" : title,
          entry.value("floating", false)     ? "float"
              : entry.value("tabbed", false) ? "tab"
                                             : "tile",
          entry.value("w", 0), entry.value("h", 0), entry.value("x", 0), entry.value("y", 0), xdgTagSuffix,
          contentTypeSuffix, scratchpadSuffix, minimizedSuffix
      );
    }

    void printWindows(const nlohmann::json& ok) {
      for (const auto& entry : ok) {
        printWindowRow(entry);
      }
    }

    nlohmann::json effectSlotJson(const EffectSlot& slot, bool border = false) {
      nlohmann::json result{
          {"name", slot.name},
          {"pool", slot.pool},
          {"source", effectSelectorSourceName(slot.source())},
          {"suppressed", slot.suppressed},
      };
      if (border) {
        const EffectPreset* preset = findEffectPreset(config().effects, slot.name);
        result["overlay"] = preset != nullptr ? preset->overlay : "";
      }
      return result;
    }

    void printEffects(const nlohmann::json& ok) {
      std::println("Presets\nNAME\tKIND\tSTATE\tOVERLAY");
      for (const auto& preset : ok.at("presets")) {
        std::println(
            "{}\t{}\t{}\t{}", preset.value("name", ""), preset.value("kind", ""), preset.value("state", ""),
            preset.value("overlay", "")
        );
      }
      std::println("\nPools\nNAME\tKIND\tPOLICY\tMEMBERS (held)");
      for (const auto& pool : ok.at("pools")) {
        std::string members;
        for (const auto& member : pool.at("members")) {
          if (!members.empty()) {
            members += ", ";
          }
          members += std::format("{} ({})", member.value("name", ""), member.value("held", size_t{0}));
        }
        std::println(
            "{}\t{}\t{}\t{}", pool.value("name", ""), pool.value("kind", ""), pool.value("policy", ""), members
        );
      }
      const auto printSlot = [](std::string_view owner, std::string_view kind, const nlohmann::json& slot) {
        std::println(
            "{}\t{}\t{}\t{}\t{}\t{}\t{}", owner, kind, slot.value("name", ""), slot.value("pool", ""),
            slot.value("source", ""), slot.value("suppressed", false) ? "yes" : "no", slot.value("overlay", "")
        );
      };
      std::println("\nCursor\nOWNER\tSLOT\tNAME\tPOOL\tSOURCE\tSUPPRESSED\tOVERLAY");
      printSlot("cursor", "cursor", ok.at("cursor"));
      std::println("\nOwners\nOWNER\tSLOT\tNAME\tPOOL\tSOURCE\tSUPPRESSED\tOVERLAY");
      for (const auto& owner : ok.at("owners")) {
        const std::string label = owner.value("type", "") == "window"
            ? "window " + owner.value("id", "") + " (" + owner.value("app_id", "") + ")"
            : "output " + owner.value("name", "");
        for (const auto& [kind, slot] : owner.at("slots").items()) {
          printSlot(label, kind, slot);
        }
      }
    }

    void printWorkspaces(const nlohmann::json& ok) {
      for (const auto& entry : ok) {
        const std::string output = entry.value("output", "");
        const std::string name = entry.value("name", "");
        const std::string layout = entry.value("layout", "unknown");
        std::println(
            "{} {}: {} [{}]{}", entry.value("active", false) ? "*" : " ", output.empty() ? "-" : output,
            name.empty() ? "-" : name, layout, entry.value("focused", false) ? " (focused)" : ""
        );
      }
    }

    void printSubmap(const nlohmann::json& ok) {
      if (!ok.is_string()) {
        return;
      }
      const std::string name = ok.get<std::string>();
      std::println("{}", name.empty() ? "unnamed" : name);
    }

    void printKeyboardLayouts(const nlohmann::json& ok) {
      const size_t currentIndex = ok.value("current_index", size_t{0});
      const auto& names = ok.at("names");
      for (size_t index = 0; index < names.size(); ++index) {
        const std::string name = names.at(index).get<std::string>();
        std::println("{} {}", index == currentIndex ? "*" : " ", name.empty() ? "-" : name);
      }
    }

    // One line per session shortcut (app, phase, id, trigger, source, conflict), then stored grants of apps without a
    // session.
    void printGlobalShortcutAssign(const nlohmann::json& ok) {
      if (ok.value("assigned", false)) {
        return;
      }
      if (ok.value("reason", "") == "reserved") {
        std::println("not assigned: the chord is a desktop keybind");
      } else {
        std::println("not assigned: {} uses the chord", ok.value("holder", "another app"));
      }
    }

    void printGlobalShortcuts(const nlohmann::json& ok) {
      std::set<std::string> shown;
      for (const auto& session : ok.at("sessions")) {
        const std::string app = session.value("app", "");
        shown.insert(app);
        for (const auto& shortcut : session.at("shortcuts")) {
          const auto& trigger = shortcut.at("trigger");
          std::println(
              "{}\t{}\t{}\t{}\t{}\t{}", app, session.value("phase", ""), shortcut.value("id", ""),
              trigger.is_string() ? trigger.get<std::string>() : "-", shortcut.value("source", ""),
              shortcut.value("conflict", "")
          );
        }
      }
      for (const auto& [app, ids] : ok.at("grants").items()) {
        if (shown.contains(app)) {
          continue;
        }
        for (const auto& [id, trigger] : ids.items()) {
          std::println("{}\tstored\t{}\t{}", app, id, trigger.get<std::string>());
        }
      }
    }

    void printLayers(const nlohmann::json& ok) {
      for (const auto& entry : ok) {
        const std::string layer = entry.value("layer", "");
        const std::string ns = entry.value("namespace", "");
        const std::string output = entry.value("output", "");
        bool mapped = entry.value("mapped", false);
        std::println(
            "{}\t{}\t{}\t{}", layer, ns.empty() ? "-" : ns, output.empty() ? "-" : output, mapped ? "yes" : "no"
        );
      }
    }

    void printOutputName(const nlohmann::json& ok) { std::println("{}", ok.get<std::string>()); }

    // A string prints bare, so `config get` output feeds shell scripts; anything else prints as JSON.
    void printConfigValue(const nlohmann::json& ok) {
      const nlohmann::json& value = ok["value"];
      if (value.is_string()) {
        std::println("{}", value.get<std::string>());
      } else {
        std::println("{}", value.dump());
      }
    }

    void printLogLevel(const nlohmann::json& ok) { std::println("{}", ok.value("level", "")); }

    const char* transformName(wl_output_transform transform) {
      switch (transform) {
      case WL_OUTPUT_TRANSFORM_NORMAL:
        return "normal";
      case WL_OUTPUT_TRANSFORM_90:
        return "90";
      case WL_OUTPUT_TRANSFORM_180:
        return "180";
      case WL_OUTPUT_TRANSFORM_270:
        return "270";
      case WL_OUTPUT_TRANSFORM_FLIPPED:
        return "flipped";
      case WL_OUTPUT_TRANSFORM_FLIPPED_90:
        return "flipped-90";
      case WL_OUTPUT_TRANSFORM_FLIPPED_180:
        return "flipped-180";
      case WL_OUTPUT_TRANSFORM_FLIPPED_270:
        return "flipped-270";
      }
      return "unknown";
    }

    void printOutputs(const nlohmann::json& ok) {
      bool first = true;
      for (const auto& output : ok) {
        if (!first) {
          std::println("");
        }
        first = false;
        std::println("{} \"{}\"", output.value("name", ""), output.value("description", ""));
        std::println("  Enabled: {}", output.value("enabled", false) ? "yes" : "no");
        std::println("  Power: {}", output.value("powered", false) ? "on" : "off");
        std::println("  Focused: {}", output.value("focused", false) ? "yes" : "no");
        const std::string workspace = output.value("active_workspace_name", "");
        std::println("  Active workspace: {}", workspace.empty() ? "-" : workspace);
        if (output.at("config_name").is_string()) {
          std::println("  Config name: \"{}\"", output.at("config_name").get<std::string>());
          std::string identity;
          for (const auto& [label, key] : {std::pair{"Make", "make"}, {"Model", "model"}, {"Serial", "serial"}}) {
            const std::string value = output.value(key, "");
            if (value.empty()) {
              continue;
            }
            if (!identity.empty()) {
              identity += "  ";
            }
            identity += std::format("{}: {}", label, value);
          }
          std::println("  {}", identity);
        }
        const auto& physical = output.at("physical_size");
        const int widthMm = physical.value("width_mm", 0);
        const int heightMm = physical.value("height_mm", 0);
        if (widthMm > 0 || heightMm > 0) {
          std::println("  Physical size: {}x{} mm", widthMm, heightMm);
        }
        const auto& position = output.at("position");
        std::println("  Position: {},{}", position.value("x", 0), position.value("y", 0));
        std::println("  Transform: {}", output.value("transform", "normal"));
        std::println("  Scale: {:f}", output.value("scale", 1.0));
        const auto& usable = output.at("usable_area");
        std::println(
            "  Usable area: {}x{}{:+}{:+}", usable.value("width", 0), usable.value("height", 0), usable.value("x", 0),
            usable.value("y", 0)
        );
        if (output.at("adaptive_sync").is_boolean()) {
          std::println("  Adaptive sync: {}", output.at("adaptive_sync").get<bool>() ? "enabled" : "disabled");
        }
        std::println("  HDR: {}", output.value("hdr_active", false) ? "on" : "off");
        if (const auto scanout = output.find("direct_scanout"); scanout != output.end() && scanout->is_object()) {
          if (scanout->value("active", false)) {
            const std::string_view plane = scanout->at("reason") == "overlay" ? ", overlay plane" : "";
            const auto& window = scanout->at("window");
            if (window.is_object()) {
              std::println(
                  "  Direct scanout: active ({} \"{}\"{})", window.value("app_id", ""), window.value("title", ""), plane
              );
            } else {
              std::println("  Direct scanout: active{}", plane);
            }
          } else {
            std::string reason = scanout->value("reason", "");
            std::ranges::replace(reason, '_', ' ');
            const auto refusal = scanout->find("overlay_refusal");
            if (refusal != scanout->end() && refusal->is_string()) {
              std::println("  Direct scanout: inactive ({}; overlay plane: {})", reason, refusal->get<std::string>());
            } else {
              std::println("  Direct scanout: inactive ({})", reason);
            }
          }
        }
        const auto& modes = output.at("modes");
        if (modes.empty()) {
          continue;
        }
        std::println("  Modes:");
        for (const auto& mode : modes) {
          const bool preferred = mode.value("preferred", false);
          const bool current = mode.value("current", false);
          std::print(
              "    {}x{} @ {:.3f} Hz", mode.value("width", 0), mode.value("height", 0),
              mode.value("refresh_mhz", 0) / 1000.0
          );
          if (preferred && current) {
            std::print(" (preferred, current)");
          } else if (preferred) {
            std::print(" (preferred)");
          } else if (current) {
            std::print(" (current)");
          }
          std::println("");
        }
      }
    }

    std::string fourccName(uint32_t format) {
      if (format == DRM_FORMAT_INVALID) {
        return "invalid";
      }
      std::string name(4, '?');
      for (size_t i = 0; i < name.size(); ++i) {
        const auto value = static_cast<unsigned char>((format >> (i * 8)) & 0xFFU);
        name[i] = std::isprint(value) != 0 ? static_cast<char>(value) : '?';
      }
      return name;
    }

    const char* transferFunctionName(wlr_color_transfer_function value) {
      switch (value) {
      case WLR_COLOR_TRANSFER_FUNCTION_SRGB:
        return "sRGB";
      case WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ:
        return "PQ";
      case WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR:
        return "extended linear";
      case WLR_COLOR_TRANSFER_FUNCTION_GAMMA22:
        return "gamma 2.2";
      case WLR_COLOR_TRANSFER_FUNCTION_BT1886:
        return "BT.1886";
      }
      return "unknown";
    }

    const char* primariesName(wlr_color_named_primaries value) {
      switch (value) {
      case WLR_COLOR_NAMED_PRIMARIES_SRGB:
        return "sRGB";
      case WLR_COLOR_NAMED_PRIMARIES_BT2020:
        return "BT.2020";
      }
      return "unknown";
    }

    const char* protocolTransferFunctionName(uint32_t value) {
      switch (value) {
      case 0:
        return "none";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_BT1886:
        return "BT.1886";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA22:
        return "gamma 2.2";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA28:
        return "gamma 2.8";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST240:
        return "ST 240";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR:
        return "extended linear";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_LOG_100:
        return "log 100";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_LOG_316:
        return "log 316";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_XVYCC:
        return "xvYCC";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB:
        return "sRGB";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_SRGB:
        return "extended sRGB";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ:
        return "PQ";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST428:
        return "ST 428";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_HLG:
        return "HLG";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_COMPOUND_POWER_2_4:
        return "compound power 2.4";
      default:
        return "unknown";
      }
    }

    const char* protocolPrimariesName(uint32_t value) {
      switch (value) {
      case 0:
        return "none";
      case WP_COLOR_MANAGER_V1_PRIMARIES_SRGB:
        return "sRGB";
      case WP_COLOR_MANAGER_V1_PRIMARIES_PAL_M:
        return "PAL-M";
      case WP_COLOR_MANAGER_V1_PRIMARIES_PAL:
        return "PAL";
      case WP_COLOR_MANAGER_V1_PRIMARIES_NTSC:
        return "NTSC";
      case WP_COLOR_MANAGER_V1_PRIMARIES_GENERIC_FILM:
        return "generic film";
      case WP_COLOR_MANAGER_V1_PRIMARIES_BT2020:
        return "BT.2020";
      case WP_COLOR_MANAGER_V1_PRIMARIES_CIE1931_XYZ:
        return "CIE 1931 XYZ";
      case WP_COLOR_MANAGER_V1_PRIMARIES_DCI_P3:
        return "DCI-P3";
      case WP_COLOR_MANAGER_V1_PRIMARIES_DISPLAY_P3:
        return "Display P3";
      case WP_COLOR_MANAGER_V1_PRIMARIES_ADOBE_RGB:
        return "Adobe RGB";
      default:
        return "unknown";
      }
    }

    nlohmann::json supportedTransferFunctions(uint32_t supported) {
      nlohmann::json names = nlohmann::json::array();
      constexpr wlr_color_transfer_function values[] = {
          WLR_COLOR_TRANSFER_FUNCTION_SRGB,       WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
          WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR, WLR_COLOR_TRANSFER_FUNCTION_GAMMA22,
          WLR_COLOR_TRANSFER_FUNCTION_BT1886,
      };
      for (const auto value : values) {
        if ((supported & value) != 0) {
          names.push_back(transferFunctionName(value));
        }
      }
      return names;
    }

    nlohmann::json supportedPrimaries(uint32_t supported) {
      nlohmann::json names = nlohmann::json::array();
      constexpr wlr_color_named_primaries values[] = {
          WLR_COLOR_NAMED_PRIMARIES_SRGB,
          WLR_COLOR_NAMED_PRIMARIES_BT2020,
      };
      for (const auto value : values) {
        if ((supported & value) != 0) {
          names.push_back(primariesName(value));
        }
      }
      return names;
    }

    nlohmann::json xy(const wlr_color_cie1931_xy& value) { return {{"x", value.x}, {"y", value.y}}; }

    std::string joinNames(const nlohmann::json& names) {
      std::string joined;
      for (const auto& name : names) {
        if (!joined.empty()) {
          joined += ", ";
        }
        joined += name.get<std::string>();
      }
      return joined.empty() ? "none" : joined;
    }

    void printColor(const nlohmann::json& ok) {
      const auto& renderer = ok.at("renderer");
      std::println(
          "color manager: {}, renderer input transform: {}, output transform: {}, timeline: {}",
          ok.value("color_manager", false) ? "yes" : "no",
          renderer.value("input_color_transform", false) ? "yes" : "no",
          renderer.value("output_color_transform", false) ? "yes" : "no",
          renderer.value("timeline", false) ? "yes" : "no"
      );
      for (const auto& output : ok.at("outputs")) {
        const std::string fallback = output.value("fallback_reason", "");
        std::println(
            "output {}: HDR mode {}, requested {}, active {}, format {}, {}, {}, SDR white {} cd/m2, SDR transfer {}",
            output.value("name", ""), output.value("hdr_mode", "off"),
            output.value("hdr_requested", false) ? "yes" : "no", output.value("hdr_active", false) ? "yes" : "no",
            output.value("render_format", "invalid"), output.value("transfer_function", "none"),
            output.value("primaries", "none"), output.value("sdr_white", 0.0), output.value("sdr_transfer", "gamma22")
        );

        if (!fallback.empty()) {
          std::println("  fallback: {}", fallback);
        }

        if (const std::string profile = output.value("color_profile", ""); !profile.empty()) {
          const std::string error = output.value("color_profile_error", "");
          const std::string name = output.value("color_profile_name", "");
          std::println(
              "  color profile: {}{}", name.empty() ? profile : name,
              !error.empty()                                ? " (not used: " + error + ")"
                  : output.value("color_profile_active", false) ? ""
                                                                : " (waits while HDR is on)"
          );
        }

        const int configuredDepth = output.value("bit_depth", 8);
        const std::string format = output.value("render_format", "invalid");
        const std::string_view activeDepth = !output.value("enabled", false) ? "none"
            : format == "XR30" || format == "XB30"                           ? "10"
            : format == "XR24" || format == "XB24"                           ? "8"
                                                                             : "unknown";
        std::println("  bit depth: {} (configured {})", activeDepth, configuredDepth);

        if (output.value("enabled", false) && configuredDepth != 8) {
          const std::string bitFallback = output.value("bit_depth_fallback_reason", "");
          if (!bitFallback.empty()) {
            std::println("  10-bit SDR unavailable: {}", bitFallback);
          } else if (output.value("bit_depth_active", false)) {
            std::println("  10-bit SDR: active");
          }
        }

        std::println(
            "  supported transfer functions: {}; primaries: {}", joinNames(output.at("supported_transfer_functions")),
            joinNames(output.at("supported_primaries"))
        );
        if (output.at("mastering_luminance").is_object()) {
          const auto& luminance = output.at("mastering_luminance");
          std::println(
              "  output metadata: {} to {} cd/m2; MaxCLL: {}; MaxFALL: {}", luminance.value("min", 0.0),
              luminance.value("max", 0.0), output.value("max_cll", 0.0), output.value("max_fall", 0.0)
          );
        } else if (output.value("hdr_active", false)) {
          std::println(
              "  output metadata: luminance unavailable; MaxCLL: {}; MaxFALL: {}", output.value("max_cll", 0.0),
              output.value("max_fall", 0.0)
          );
        }
      }
      for (const auto& surface : ok.at("surfaces")) {
        std::println(
            "surface {}: {} ({}) {}, {}", surface.value("id", ""), surface.value("title", ""),
            surface.value("app_id", ""), surface.value("transfer_function", "none"), surface.value("primaries", "none")
        );
        if (surface.at("mastering_luminance").is_object()) {
          const auto& luminance = surface.at("mastering_luminance");
          std::println(
              "  mastering luminance: {} to {} cd/m2; MaxCLL: {}; MaxFALL: {}", luminance.value("min", 0.0),
              luminance.value("max", 0.0), surface.value("max_cll", 0), surface.value("max_fall", 0)
          );
        } else {
          std::println(
              "  mastering luminance: unset; MaxCLL: {}; MaxFALL: {}", surface.value("max_cll", 0),
              surface.value("max_fall", 0)
          );
        }
        std::println(
            "  mastering display primaries: {}", surface.at("mastering_display_primaries").is_object() ? "set" : "unset"
        );
      }
    }

    void printTearing(const nlohmann::json& ok) {
      std::println("tearing control: {}", ok.value("protocol", false) ? "yes" : "no");
      for (const auto& output : ok.at("outputs")) {
        const auto& presentationVsync = output.at("last_presentation_vsync");
        const auto& presentationPresented = output.at("last_presentation_presented");
        const std::string presentation = presentationPresented.is_boolean() && !presentationPresented.get<bool>()
            ? "not presented"
            : presentationVsync.is_boolean() ? (presentationVsync.get<bool>() ? "vsync" : "async")
                                             : "unknown";
        std::println(
            "output {}: allowed {}, requested {}, last commit {}, last presentation {}", output.value("name", ""),
            output.value("allowed", false) ? "yes" : "no", output.value("requested", false) ? "yes" : "no",
            output.value("last_commit_tearing", false) ? "async" : "regular", presentation
        );
        if (const std::string fallback = output.value("fallback_reason", ""); !fallback.empty()) {
          std::println("  fallback: {}", fallback);
        }
      }
      for (const auto& surface : ok.at("surfaces")) {
        std::string rule = "inherit";
        if (surface.at("rule_override").is_boolean()) {
          rule = surface.at("rule_override").get<bool>() ? "force" : "deny";
        }
        std::println(
            "surface {}: {} ({}) output {}, hint {}, rule {}, fullscreen {}, eligible {}", surface.value("id", ""),
            surface.value("title", ""), surface.value("app_id", ""), surface.value("output", ""),
            surface.value("hint", "vsync"), rule, surface.value("fullscreen", false) ? "yes" : "no",
            surface.value("eligible", false) ? "yes" : "no"
        );
      }
    }

    using PendingLayouts = std::map<const Workspace*, std::unique_ptr<Layout>>;

    // One `windows` listing entry for `view`. `focused-window` shares this builder so its reply is
    // byte-identical to the entry the listing prints for the same window.
    nlohmann::json windowEntry(Server& server, View& view, PendingLayouts& pendingLayouts) {
      nlohmann::json entry;
      entry["id"] = view.extForeignIdentifier() != nullptr ? view.extForeignIdentifier() : "";
      entry["workspace"] = view.workspace() != nullptr ? view.workspace()->id() : "";
      const ScratchpadManager* scratchpads = server.scratchpadManager();
      entry["scratchpad"] = scratchpads != nullptr ? std::string(scratchpads->nameFor(&view)) : std::string{};
      entry["active"] = view.activated();
      entry["app_id"] = view.appId() != nullptr ? view.appId() : "";
      entry["title"] = view.title() != nullptr ? view.title() : "";
      entry["xdg_tag"] = view.xdgTag().value_or("");
      entry["content_type"] = contentTypeName(view.contentType());
      entry["game"] = view.game();
      entry["frame_limit"] = view.frameLimit();
      entry["frame_limit_ruled"] = view.frameLimitRuled();
      entry["icon_name"] = view.iconName();
      const wlr_xdg_dialog_v1* dialog =
          view.toplevel() != nullptr ? wlr_xdg_dialog_v1_try_from_wlr_xdg_toplevel(view.toplevel()) : nullptr;
      entry["modal"] = dialog != nullptr && dialog->modal;
      entry["floating"] = view.floating();
      entry["title_bar"] = view.titleBarHeight() > 0;
      entry["fullscreen"] = view.scheduledFullscreen();
      entry["capture_blocked"] = view.captureBlocked();
      entry["maximized"] = view.scheduledMaximized();
      entry["maximized_to_edges"] = view.maximizedToEdges();
      entry["pinned"] = view.pinned();
      // Pinned windows show on every workspace of their output.
      entry["visible"] = view.pinned() || (view.onActiveWorkspace() && !view.tabHidden() && !view.minimized());
      const Output* output = view.currentOutput();
      entry["output"] = output != nullptr ? output->wlr()->name : "";
      const View* parent = view.shellParent();
      entry["parent"] =
          parent != nullptr && parent->extForeignIdentifier() != nullptr ? parent->extForeignIdentifier() : "";
      // Membership of a tab group, the tab's place among its tabs, and whether the group shows another tab.
      int tabIndex = -1;
      int column = -1;
      int row = -1;
      if (const Workspace* home = view.workspace()) {
        const Layout& layout = home->layout();
        const int layoutColumn = layout.columnOf(&view);
        const TabGroup* group =
            layoutColumn >= 0 ? tabGroupOf(layout.columns()[static_cast<size_t>(layoutColumn)], &view) : nullptr;
        if (group != nullptr) {
          tabIndex = layout.rowOf(&view) - static_cast<int>(group->first);
        }
        // Only the scrolling strip has an order of columns and rows that holds still for clients.
        if (layoutColumn >= 0 && home->scrollingLayout() != nullptr) {
          column = layoutColumn;
          row = layout.rowOf(&view);
        }
      }
      entry["column"] = column;
      entry["row"] = row;
      entry["tabbed"] = tabIndex >= 0;
      entry["tab_index"] = tabIndex;
      entry["tab_hidden"] = view.tabHidden();
      entry["minimizable"] = view.minimizable();
      entry["minimized"] = view.minimized();
      entry["not_responding"] = view.notResponding();
      entry["snap"] = view.snapSpot() ? nlohmann::json(snapSpotName(*view.snapSpot())) : nlohmann::json(nullptr);
      // Snap group (snap assist) and the member's zone as fractions of the work area, for the dock and taskbar
      // group card (board desktop-menus.html B).
      const std::optional<uint32_t> group = server.snapAssist() != nullptr ? server.snapAssist()->groupOf(&view)
                                                                              : std::nullopt;
      entry["snap_group"] = group ? nlohmann::json(*group) : nlohmann::json(nullptr);
      const std::optional<SnapSpot> spot = view.snapSpot();
      const auto* zone = spot ? std::get_if<SnapZone>(&*spot) : nullptr;
      if (group && zone != nullptr) {
        constexpr int kUnit = 1000;
        const wlr_box box = snapZoneBox({0, 0, kUnit, kUnit}, *zone, 0);
        entry["snap_zone_rect"] = {box.x / double(kUnit), box.y / double(kUnit), box.width / double(kUnit),
                                   box.height / double(kUnit)};
      } else {
        entry["snap_zone_rect"] = nullptr;
      }
      // The menu of the macOS-layout top bar (board desktop-menus.html A5); null when the app exports none.
      const AppMenu* menu = server.appMenus() != nullptr && view.rootSurface() != nullptr
          ? server.appMenus()->menuFor(view.rootSurface())
          : nullptr;
      entry["app_menu"] = nullptr;
      if (const auto* address = menu != nullptr ? std::get_if<AppMenuAddress>(menu) : nullptr) {
        entry["app_menu"] = {
            {"kind", address->kind == AppMenuAddress::Kind::Gtk ? "gtk" : "dbusmenu"},
            {"service", address->service},
            {"path", address->path},
            {"application_path", address->applicationPath},
            {"window_path", address->windowPath},
        };
      } else if (const auto* dsk = menu != nullptr ? std::get_if<DskMenu>(menu) : nullptr) {
        // The tree itself comes from `app-menu <id>`: windows events stay small.
        entry["app_menu"] = {{"kind", "dsk"}, {"serial", dsk->serial}};
      }
      entry["border_effect"] = effectSlotJson(view.effectSlot(EffectKind::Border), true);
      entry["window_effect"] = effectSlotJson(view.effectSlot(EffectKind::Window));
      // Workspace-local remembered focus. Seat-global activation is reported
      // separately by `active`; scratchpad windows have no workspace focus.
      entry["focused"] = view.workspace() != nullptr && view.workspace()->focusedView() == &view;
      entry["urgent"] = view.urgent();
      entry["xwayland"] = view.xwayland();
      // X11 apps register their menu bar under this id with com.canonical.AppMenu.Registrar.
      entry["x11_window_id"] = view.xwayland() ? nlohmann::json(view.xwaylandSurface()->window_id) : nlohmann::json(nullptr);
      // -1 whenever the owning process is unknown: an X11 client that publishes no _NET_WM_PID.
      entry["pid"] = view.pid();
      // Tiled windows report their layout slot, which the layout computes even for hidden workspaces; floats report
      // their own position. Ordering a listing by these positions then matches the strip (scrolling) or tile tree
      // (dwindle) regardless of visibility or in-flight animations.
      wlr_box content = view.committedContentBox();
      if (Workspace* workspace = view.workspace(); workspace != nullptr && workspace->layout().columnOf(&view) >= 0) {
        // Preview stale targets without applying client configures, rules, or bindings.
        const Layout* layout = &workspace->layout();
        if (workspace->arrangePending()) {
          auto [entry, inserted] = pendingLayouts.try_emplace(workspace);
          if (inserted) {
            entry->second = workspace->previewArrangedLayout();
          }
          if (entry->second != nullptr) {
            layout = entry->second.get();
          }
        }
        // A fullscreen tile reports the output box it covers.
        const wlr_box box = view.layoutFullscreen() ? workspace->fullscreenTargetBox(&view, layout)
                                                    : workspace->presentedTiledBox(&view, layout);
        entry["x"] = box.x;
        entry["y"] = box.y;
        // The tile clips a client that has not shrunk to it yet.
        content.width = std::min(content.width, box.width);
        content.height = std::min(content.height, box.height);
      } else if (
          (view.floating() && server.cursor()->isDraggingView(&view)) || server.cursor()->toplevelDragView() == &view
      ) {
        // Floating and data-device toplevel drags move the scene node before
        // committing the saved target.
        entry["x"] = view.layoutX();
        entry["y"] = view.layoutY();
      } else {
        entry["x"] = view.layoutTargetX();
        entry["y"] = view.layoutTargetY();
      }
      // The size the window covers, which is its committed window geometry unless the client left that box behind a
      // configure it already redrew for. Reporting the stale box would disagree with what is on screen.
      entry["w"] = content.width;
      entry["h"] = content.height;
      return entry;
    }

  } // namespace

  nlohmann::json IpcCommands::windows(Server& server, std::string_view /*arg*/) {
    nlohmann::json windows = nlohmann::json::array();
    PendingLayouts pendingLayouts;
    for (const auto& v : server.views()) {
      if (!v->mapped()) {
        continue;
      }
      windows.push_back(windowEntry(server, *v, pendingLayouts));
    }
    return nlohmann::json{{"ok", windows}};
  }

  // The view the window actions target. The qualified call keeps the shared
  // focus policy distinct from this command's own name.
  // Apart from `windows`, whose snapshot goes to every subscriber when something in it changes.
  nlohmann::json IpcCommands::frameRates(Server& server, std::string_view /*arg*/) {
    const auto rounded = [](double rate) { return std::round(rate * 10.0) / 10.0; };
    const auto now = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()
    );
    nlohmann::json games = nlohmann::json::array();
    for (const auto& view : server.views()) {
      const FrameTimes* times = view->mapped() ? view->frameTimes() : nullptr;
      if (times == nullptr) {
        continue;
      }
      const FrameTimes::Rates rates = times->rates(now);
      nlohmann::json slowest = nlohmann::json::array();
      for (const float milliseconds : times->slowest(now)) {
        slowest.push_back(rounded(milliseconds));
      }
      const Output* shownOn = view->currentOutput();
      games.push_back({
          {"id", view->extForeignIdentifier() != nullptr ? view->extForeignIdentifier() : ""},
          {"app_id", view->appId() != nullptr ? view->appId() : ""},
          {"title", view->title() != nullptr ? view->title() : ""},
          {"frame_rate", rounded(rates.now)},
          {"frame_rate_low", rates.onePercent ? nlohmann::json(rounded(*rates.onePercent)) : nlohmann::json()},
          {"frame_limit", view->frameLimit()},
          {"refresh_rate", shownOn != nullptr ? rounded(shownOn->wlr()->refresh / 1000.0) : 0.0},
          {"frame_times", std::move(slowest)},
      });
    }
    return nlohmann::json{{"ok", std::move(games)}};
  }

  nlohmann::json IpcCommands::focusedWindow(Server& server, std::string_view /*arg*/) {
    View* view = andromeda::focusedWindow(server.policy());
    if (view == nullptr) {
      return nlohmann::json{{"err", "no focused window"}};
    }
    PendingLayouts pendingLayouts;
    return nlohmann::json{{"ok", windowEntry(server, *view, pendingLayouts)}};
  }

  namespace {
    View* mappedViewById(Server& server, std::string_view id) {
      for (const auto& view : server.views()) {
        if (view->mapped() && view->extForeignIdentifier() != nullptr && id == view->extForeignIdentifier()) {
          return view.get();
        }
      }
      return nullptr;
    }
  } // namespace

  nlohmann::json IpcCommands::appMenu(Server& server, std::string_view arg) {
    View* view = mappedViewById(server, arg);
    const AppMenu* menu = view != nullptr && server.appMenus() != nullptr && view->rootSurface() != nullptr
        ? server.appMenus()->menuFor(view->rootSurface())
        : nullptr;
    const auto* dsk = menu != nullptr ? std::get_if<DskMenu>(menu) : nullptr;
    if (dsk == nullptr) {
      return nlohmann::json{{"err", "no dsk menu for window " + std::string(arg)}};
    }
    nlohmann::json items = nlohmann::json::array();
    for (const DskMenuItem& item : dsk->items) {
      items.push_back({{"id", item.id}, {"parent", item.parent}, {"flags", item.flags}, {"label", item.label},
                       {"shortcut", item.shortcut}});
    }
    return nlohmann::json{{"ok", {{"serial", dsk->serial}, {"items", std::move(items)}}}};
  }

  nlohmann::json IpcCommands::appMenuActivate(Server& server, std::string_view arg) {
    std::istringstream words{std::string(arg)};
    std::string id;
    uint64_t serial = 0;
    uint32_t item = 0;
    if (!(words >> id >> serial >> item)) {
      return nlohmann::json{{"err", "usage: app-menu-activate <window-id> <serial> <item>"}};
    }
    View* view = mappedViewById(server, id);
    if (view == nullptr || server.appMenus() == nullptr || view->rootSurface() == nullptr
        || !server.appMenus()->activate(view->rootSurface(), serial, item)) {
      return nlohmann::json{{"err", "stale or unknown menu item"}};
    }
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::effects(Server& server, std::string_view /*arg*/) {
    nlohmann::json presets = nlohmann::json::array();
    for (const auto& preset : config().effects.presets) {
      nlohmann::json entry{
          {"name", preset.name},
          {"kind", effectKindName(preset.kind)},
          {"state", server.effects().programState(preset.name)},
      };
      if (preset.kind == EffectKind::Border) {
        entry["overlay"] = preset.overlay;
      }
      presets.push_back(std::move(entry));
    }
    nlohmann::json pools = nlohmann::json::array();
    for (const auto& pool : config().effects.pools) {
      const auto counts = server.effectSlots().holdCounts(pool);
      nlohmann::json members = nlohmann::json::array();
      for (size_t index = 0; index < pool.members.size(); ++index) {
        members.push_back({{"name", pool.members[index]}, {"held", counts[index]}});
      }
      pools.push_back(
          {{"name", pool.name},
           {"kind", effectKindName(pool.kind)},
           {"policy", effectSelectionPolicyName(pool.selection)},
           {"members", std::move(members)}}
      );
    }
    nlohmann::json owners = nlohmann::json::array();
    for (const View* view : server.model().windows.sorted()) {
      const char* id = view->extForeignIdentifier();
      owners.push_back({
          {"type", "window"},
          {"id", id != nullptr ? id : ""},
          {"app_id", view->appId() != nullptr ? view->appId() : ""},
          {"slots",
           {{"border", effectSlotJson(view->effectSlot(EffectKind::Border), true)},
            {"window", effectSlotJson(view->effectSlot(EffectKind::Window))}}},
      });
    }
    std::vector<const Output*> outputs;
    for (const auto& output : server.outputs()) {
      outputs.push_back(output.get());
    }
    std::ranges::sort(outputs, {}, [](const Output* output) { return std::string_view(output->wlr()->name); });
    for (const Output* output : outputs) {
      owners.push_back(
          {{"type", "output"},
           {"name", output->wlr()->name},
           {"slots", {{"screen", effectSlotJson(output->screenEffectSlot())}}}}
      );
    }
    return nlohmann::json{
        {"ok",
         {{"presets", std::move(presets)},
          {"pools", std::move(pools)},
          {"cursor", effectSlotJson(server.effectSlots().cursorSlot())},
          {"owners", std::move(owners)}}}
    };
  }

  nlohmann::json IpcCommands::workspaces(Server& server, std::string_view /*arg*/) {
    nlohmann::json workspaces = nlohmann::json::array();
    const Output* preferred = server.outputFromWlr(server.preferredOutput());
    for (const auto& output : server.outputs()) {
      WorkspaceGroup* group = output->workspaceGroup();
      if (group == nullptr) {
        continue;
      }
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        Workspace* workspace = group->workspaceAt(index);
        if (workspace == nullptr) {
          continue;
        }
        const auto& views = workspace->allViews();
        const View* focusedView = workspace->focusedView();
        const char* focusedId =
            focusedView != nullptr && focusedView->mapped() ? focusedView->extForeignIdentifier() : nullptr;
        workspaces.push_back({
            {"id", workspace->id()},
            {"name", workspace->name()},
            {"named", workspace->named()},
            {"index", workspace->index() + 1},
            {"output", output->wlr()->name},
            {"active", workspace->active()},
            {"previous", workspace == group->previous()},
            {"focused", output.get() == preferred && workspace->active()},
            {"occupied", workspace->hasViews()},
            {"window_count", std::ranges::count_if(views, [](const View* view) { return view->mapped(); })},
            {"focused_window", focusedId != nullptr ? focusedId : ""},
            {"urgent", std::ranges::any_of(views, [](const View* view) { return view->wantsAttention(); })},
            {"layout", layoutModeName(workspace->layoutMode())},
            {"layout_override", workspace->layoutModeOverride().has_value()},
            {"label", workspace->displayName()},
        });
      }
    }
    return nlohmann::json{{"ok", workspaces}};
  }

  nlohmann::json IpcCommands::submap(Server& server, std::string_view /*arg*/) {
    nlohmann::json active = nullptr;
    if (server.keybinds().inSubmap()) {
      active = server.keybinds().activeSubmap();
    }
    return nlohmann::json{{"ok", std::move(active)}};
  }

  nlohmann::json IpcCommands::layers(Server& server, std::string_view /*arg*/) {
    nlohmann::json layers = nlohmann::json::array();
    for (const auto& l : server.layerSurfaces()) {
      auto* s = l->layerSurface();
      if (s == nullptr) {
        continue;
      }
      nlohmann::json entry;
      const wlr_layer_surface_v1_state& state = s->current;
      entry["layer"] = layerName(state.layer);
      entry["namespace"] = s->namespace_ != nullptr ? s->namespace_ : "";
      entry["output"] = s->output != nullptr ? s->output->name : "";
      entry["mapped"] = l->mapped();
      entry["pid"] = surfaceClientPid(s->surface);
      entry["keyboard_interactivity"] = keyboardInteractivityName(state.keyboard_interactive);
      entry["focused"] = l->hasKeyboardFocus();
      entry["exclusive_zone"] = state.exclusive_zone;
      entry["blur"] = l->blurActive();
      nlohmann::json anchor = nlohmann::json::array();
      for (const auto& [edge, name] : kLayerAnchors) {
        if ((state.anchor & edge) != 0) {
          anchor.push_back(name);
        }
      }
      entry["anchor"] = std::move(anchor);
      entry["margin"] = {
          {"top", state.margin.top},
          {"right", state.margin.right},
          {"bottom", state.margin.bottom},
          {"left", state.margin.left},
      };
      // Layout coordinates of the arranged surface; zero until its first arrange.
      int x = 0;
      int y = 0;
      if (l->scene() != nullptr) {
        wlr_scene_node_coords(&l->scene()->tree->node, &x, &y);
      }
      entry["x"] = x;
      entry["y"] = y;
      entry["w"] = state.actual_width;
      entry["h"] = state.actual_height;
      layers.push_back(std::move(entry));
    }
    return nlohmann::json{{"ok", layers}};
  }

  nlohmann::json IpcCommands::zoom(Server& server, std::string_view /*arg*/) {
    nlohmann::json outputs = nlohmann::json::array();
    const auto box = [](const ZoomRect& rect) {
      return nlohmann::json{{"x", rect.x}, {"y", rect.y}, {"width", rect.width}, {"height", rect.height}};
    };
    for (const auto& output : server.outputs()) {
      const OutputZoom& magnifier = output->zoom();
      const ZoomPlacement placement = magnifier.placement();
      nlohmann::json entry{
          {"name", output->wlr()->name}, {"factor", magnifier.shown()}, {"view", box(placement.source)}
      };
      if (magnifier.lens() && magnifier.magnifies()) {
        entry["lens"] = box(placement.dest);
      }
      outputs.push_back(std::move(entry));
    }
    return nlohmann::json{{"ok", std::move(outputs)}};
  }

  nlohmann::json IpcCommands::outputs(Server& server, std::string_view /*arg*/) {
    nlohmann::json outputs = nlohmann::json::array();
    const Output* preferred = server.outputFromWlr(server.preferredOutput());
    for (const auto& output : server.outputs()) {
      wlr_output* wlrOutput = output->wlr();
      nlohmann::json modes = nlohmann::json::array();
      wlr_output_mode* mode = nullptr;
      wl_list_for_each(mode, &wlrOutput->modes, link) {
        modes.push_back({
            {"width", mode->width},
            {"height", mode->height},
            {"refresh_mhz", mode->refresh},
            {"preferred", mode->preferred},
            {"current", mode == wlrOutput->current_mode},
        });
      }
      // A custom mode (virtual outputs, `output-create` sizes) is listed as the current one.
      if (wlrOutput->current_mode == nullptr && wlrOutput->width > 0 && wlrOutput->height > 0) {
        modes.push_back({
            {"width", wlrOutput->width},
            {"height", wlrOutput->height},
            {"refresh_mhz", wlrOutput->refresh},
            {"preferred", false},
            {"current", true},
        });
      }
      // Unknown when the output can neither change nor report variable refresh.
      nlohmann::json adaptiveSync = nullptr;
      const bool adaptiveSyncEnabled = wlrOutput->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
      if (wlrOutput->adaptive_sync_supported || adaptiveSyncEnabled) {
        adaptiveSync = adaptiveSyncEnabled;
      }
      const OutputIdentity identity = output->identity();
      const bool hasIdentity = !identity.make.empty() || !identity.model.empty() || !identity.serial.empty();
      const bool desktopEnabled = output->desktopEnabled();
      const wlr_box layoutBox = output->layoutBox();
      const wlr_box usable = desktopEnabled ? output->usableArea() : wlr_box{};
      const WorkspaceGroup* group = output->workspaceGroup();
      const Workspace* activeWorkspace = group != nullptr ? group->active() : nullptr;
      nlohmann::json workspaceAxis = nullptr;
      if (group != nullptr) {
        workspaceAxis = group->workspaceAxis() == WorkspaceAxis::Horizontal ? "horizontal" : "vertical";
      }
      // Unknown while the output is off: nothing is drawn to scan out.
      nlohmann::json directScanout = nullptr;
      if (desktopEnabled && !output->dpmsOff()) {
        const DirectScanoutState& scanout = output->directScanout();
        const DirectScanoutTracker& tracker = output->directScanoutTracker();
        nlohmann::json window = nullptr;
        if (scanout.active && !scanout.windowId.empty()) {
          window = {{"id", scanout.windowId}, {"app_id", scanout.appId}, {"title", scanout.title}};
        }
        directScanout = {
            {"active", scanout.active},
            {"reason", scanout.reason.empty() ? nlohmann::json(nullptr) : nlohmann::json(scanout.reason)},
            {"window", std::move(window)},
            {"overlay_refusal", output->overlayRefusal() != nullptr ? nlohmann::json(output->overlayRefusal()) : nullptr},
            {"commits", tracker.commits()},
            {"scanout_commits", tracker.scanoutCommits()},
            {"grouped_events", tracker.groupedEvents()},
            {"commit_seq", tracker.commitSeq()},
            {"late_latch",
             {{"active", output->lateLatch().engaged()},
              {"margin_us", output->lateLatch().margin() / 1000},
              {"frames", output->lateLatchFrames()},
              {"early", output->earlyFrames()},
              {"missed", output->lateLatch().missed()}}},
        };
      }
      // Null without a cap; `limits` is whether it holds this output below its fastest mode right now.
      nlohmann::json refreshCap = nullptr;
      if (const unsigned cap = qos::registry().refreshCap; cap > 0) {
        refreshCap = {
            {"hz", cap},
            {"reason", qos::Registry::kRefreshCapReason},
            {"limits", output->refreshCapLimits()},
        };
      }
      outputs.push_back({
          {"name", wlrOutput->name},
          {"description", wlrOutput->description != nullptr ? wlrOutput->description : ""},
          {"make", identity.make},
          {"model", identity.model},
          {"serial", identity.serial},
          {"config_name", hasIdentity ? nlohmann::json(outputDescriptor(identity)) : nlohmann::json(nullptr)},
          {"physical_size", {{"width_mm", wlrOutput->phys_width}, {"height_mm", wlrOutput->phys_height}}},
          {"physical", wlr_output_is_drm(wlrOutput)},
          {"enabled", desktopEnabled},
          {"powered", desktopEnabled && !output->dpmsOff()},
          {"focused", output.get() == preferred},
          {"active_workspace", activeWorkspace != nullptr ? activeWorkspace->id() : ""},
          {"active_workspace_name", activeWorkspace != nullptr ? activeWorkspace->name() : ""},
          {"workspace_axis", std::move(workspaceAxis)},
          {"position", {{"x", layoutBox.x}, {"y", layoutBox.y}}},
          {"logical_size",
           {{"width", desktopEnabled ? layoutBox.width : 0}, {"height", desktopEnabled ? layoutBox.height : 0}}},
          {"usable_area", {{"x", usable.x}, {"y", usable.y}, {"width", usable.width}, {"height", usable.height}}},
          {"transform", transformName(wlrOutput->transform)},
          {"turned", output->turned()},
          {"scale", wlrOutput->scale},
          {"adaptive_sync", std::move(adaptiveSync)},
          {"hdr_active", output->hdrActive()},
          {"direct_scanout", std::move(directScanout)},
          {"refresh_cap", std::move(refreshCap)},
          {"modes", std::move(modes)},
      });
    }
    return nlohmann::json{{"ok", outputs}};
  }

  nlohmann::json IpcCommands::color(Server& server, std::string_view /*arg*/) {
    nlohmann::json outputs = nlohmann::json::array();
    for (const auto& output : server.outputs()) {
      const wlr_output* wlrOutput = output->wlr();
      const wlr_output_image_description* description = wlrOutput->image_description;
      const bool hdrRequested = output->hdrRequested();
      nlohmann::json entry = {
          {"name", wlrOutput->name},
          {"enabled", wlrOutput->enabled},
          {"hdr_mode", hdrModeName(output->hdrMode())},
          {"hdr_requested", hdrRequested},
          {"hdr_active", output->hdrActive()},
          {"fallback_reason", hdrRequested ? output->hdrFallbackReason() : ""},
          {"render_format", fourccName(wlrOutput->render_format)},
          {"transfer_function", description != nullptr ? transferFunctionName(description->transfer_function) : "none"},
          {"primaries", description != nullptr ? primariesName(description->primaries) : "none"},
          {"sdr_white", output->sdrWhite()},
          {"sdr_transfer", output->configuredSdrTransfer() == SdrTransfer::Srgb ? "srgb" : "gamma22"},
          {"color_profile", output->colorProfile().setting},
          {"color_profile_name", output->colorProfile().name},
          {"color_profile_active", output->colorProfile().transform != nullptr && !output->hdrActive()},
          {"color_profile_error", output->colorProfile().error},
          {"bit_depth", output->configuredBitDepth()},
          {"bit_depth_active", output->bitDepthActive()},
          {"bit_depth_fallback_reason", output->bitDepthFallbackReason()},
          {"supported_transfer_functions", supportedTransferFunctions(wlrOutput->supported_transfer_functions)},
          {"supported_primaries", supportedPrimaries(wlrOutput->supported_primaries)},
          {"max_cll", description != nullptr ? description->max_cll : 0.0},
          {"max_fall", description != nullptr ? description->max_fall : 0.0},
      };
      entry["mastering_display_primaries"] = nullptr;
      entry["mastering_luminance"] = nullptr;
      if (description != nullptr) {
        const auto& primaries = description->mastering_display_primaries;
        if (primaries.white.x != 0.0 || primaries.white.y != 0.0) {
          entry["mastering_display_primaries"] = {
              {"red", xy(primaries.red)},
              {"green", xy(primaries.green)},
              {"blue", xy(primaries.blue)},
              {"white", xy(primaries.white)},
          };
        }
        if (description->mastering_luminance.max > description->mastering_luminance.min) {
          entry["mastering_luminance"] = {
              {"min", description->mastering_luminance.min},
              {"max", description->mastering_luminance.max},
          };
        }
      }
      outputs.push_back(std::move(entry));
    }

    nlohmann::json surfaces = nlohmann::json::array();
    for (const auto& view : server.views()) {
      if (!view->mapped()) {
        continue;
      }
      wlr_surface* surface = view->rootSurface();
      const wlr_image_description_v1_data* description = server.colorPort().surfaceTreeHdrDescription(surface);
      if (const ColorManager* colorManager = server.colorManager(); description == nullptr && colorManager != nullptr) {
        description = colorManager->surfaceDescription(surface);
      }
      nlohmann::json entry = {
          {"id", view->extForeignIdentifier() != nullptr ? view->extForeignIdentifier() : ""},
          {"app_id", view->appId() != nullptr ? view->appId() : ""},
          {"title", view->title() != nullptr ? view->title() : ""},
          {"transfer_function", protocolTransferFunctionName(description != nullptr ? description->tf_named : 0)},
          {"primaries",
           description != nullptr && description->primaries_named == 0
               ? "custom"
               : protocolPrimariesName(description != nullptr ? description->primaries_named : 0)},
          {"max_cll", description != nullptr ? description->max_cll : 0},
          {"max_fall", description != nullptr ? description->max_fall : 0},
      };
      entry["mastering_display_primaries"] = nullptr;
      entry["mastering_luminance"] = nullptr;
      if (description != nullptr && description->has_mastering_display_primaries) {
        const auto& primaries = description->mastering_display_primaries;
        entry["mastering_display_primaries"] = {
            {"red", xy(primaries.red)},
            {"green", xy(primaries.green)},
            {"blue", xy(primaries.blue)},
            {"white", xy(primaries.white)},
        };
      }
      if (description != nullptr && description->has_mastering_luminance) {
        entry["mastering_luminance"] = {
            {"min", description->mastering_luminance.min},
            {"max", description->mastering_luminance.max},
        };
      }
      surfaces.push_back(std::move(entry));
    }

    return nlohmann::json{
        {"ok",
         {
             {"color_manager", server.colorManager() != nullptr},
             {"renderer",
              {
                  {"input_color_transform", server.renderer()->features.input_color_transform},
                  {"output_color_transform", server.renderer()->features.output_color_transform},
                  {"timeline", server.renderer()->features.timeline},
              }},
             {"outputs", std::move(outputs)},
             {"surfaces", std::move(surfaces)},
         }},
    };
  }

  nlohmann::json IpcCommands::tearing(Server& server, std::string_view /*arg*/) {
    nlohmann::json outputs = nlohmann::json::array();
    for (const auto& output : server.outputs()) {
      const bool requested = output->tearingRequested();
      nlohmann::json entry = {
          {"name", output->wlr()->name},
          {"allowed", output->configuredTearingAllowed()},
          {"requested", requested},
          {"last_commit_tearing", output->lastCommitTearing()},
          {"fallback_reason", requested ? output->tearingFallbackReason() : ""},
      };
      entry["last_presentation_flags"] = nullptr;
      entry["last_presentation_presented"] = nullptr;
      entry["last_presentation_vsync"] = nullptr;
      if (output->lastPresentationPresented()) {
        entry["last_presentation_presented"] = *output->lastPresentationPresented();
      }
      if (output->lastPresentationFlags()) {
        entry["last_presentation_flags"] = *output->lastPresentationFlags();
      }
      if (const std::optional<bool> vsync = output->lastPresentationVsync()) {
        entry["last_presentation_vsync"] = *vsync;
      }
      outputs.push_back(std::move(entry));
    }

    nlohmann::json surfaces = nlohmann::json::array();
    for (const auto& view : server.views()) {
      if (!view->mapped()) {
        continue;
      }
      Output* output = view->currentOutput();
      const bool asyncHint = server.tearingControlManager() != nullptr
          && wlr_tearing_control_manager_v1_surface_hint_from_surface(
                 server.tearingControlManager(), view->rootSurface()
             ) == WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC;
      nlohmann::json entry = {
          {"id", view->extForeignIdentifier() != nullptr ? view->extForeignIdentifier() : ""},
          {"app_id", view->appId() != nullptr ? view->appId() : ""},
          {"title", view->title() != nullptr ? view->title() : ""},
          {"output", output != nullptr ? output->wlr()->name : ""},
          {"hint", asyncHint ? "async" : "vsync"},
          {"fullscreen", view->currentFullscreen()},
          {"eligible", output != nullptr && output->tearingEligible(view.get())},
      };
      entry["rule_override"] = nullptr;
      if (const std::optional<bool> rule = view->tearingRuleOverride()) {
        entry["rule_override"] = *rule;
      }
      surfaces.push_back(std::move(entry));
    }

    return nlohmann::json{
        {"ok",
         {
             {"protocol", server.tearingControlManager() != nullptr},
             {"outputs", std::move(outputs)},
             {"surfaces", std::move(surfaces)},
         }},
    };
  }

  nlohmann::json IpcCommands::keyboardLayouts(Server& server, std::string_view /*arg*/) {
    const auto state = server.keyboards().layoutState();
    if (!state.has_value()) {
      return nlohmann::json{{"err", "no keyboard"}};
    }
    return nlohmann::json{{"ok", {{"names", state->names}, {"current_index", state->currentIndex}}}};
  }

  nlohmann::json IpcCommands::msg(Server& server, std::string_view arg) {
    Keybind bind{};
    if (!parseAction(std::string(arg), bind)) {
      return nlohmann::json{{"err", "unknown action: " + std::string(arg)}};
    }
    std::string error;
    server.keybinds().executeKeybindAction(bind, KeybindSource::Program, &error);
    if (!error.empty()) {
      return nlohmann::json{{"err", error}};
    }
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::outputCreate(Server& server, std::string_view arg) {
    std::string name;
    std::optional<OutputMode> mode;
    std::string error;
    if (!parseOutputCreateArg(arg, name, mode, error)) {
      return nlohmann::json{{"err", error}};
    }
    const std::string created = server.createHeadlessOutput(name, mode, &error);
    if (!error.empty()) {
      return nlohmann::json{{"err", error}};
    }
    return nlohmann::json{{"ok", created}};
  }

  nlohmann::json IpcCommands::outputDestroy(Server& server, std::string_view arg) {
    std::string error;
    if (!server.destroyOutput(std::string(arg), &error)) {
      return nlohmann::json{{"err", error}};
    }
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::configSet(Server& server, std::string_view arg) {
    const size_t split = arg.find(' ');
    const std::string_view value = split == std::string_view::npos ? std::string_view{} : arg.substr(split + 1);
    if (split == std::string_view::npos || value.find_first_not_of(' ') == std::string_view::npos) {
      return nlohmann::json{{"err", "usage: config set <key> <value>"}};
    }
    std::string error;
    const auto key = configoverrides::parseKey(arg.substr(0, split), error);
    if (!key) {
      return nlohmann::json{{"err", error}};
    }
    if (key->front() == "include") {
      return nlohmann::json{{"err", "include cannot be set at runtime"}};
    }
    const auto delta = configoverrides::assignment(*key, value, error);
    if (!delta) {
      return nlohmann::json{{"err", error}};
    }
    toml::table overrides = configStore().overrides();
    configoverrides::overlay(overrides, *delta);
    const ConfigReloadResult result = configLoader().applyOverrides(std::move(overrides), true, error);
    if (!result.success) {
      return nlohmann::json{{"err", error}};
    }
    server.handleConfigReload(result);
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::configGet(Server& /*server*/, std::string_view arg) {
    if (arg.empty() || arg.find(' ') != std::string_view::npos) {
      return nlohmann::json{{"err", "usage: config get <key>"}};
    }
    std::string error;
    const auto key = configoverrides::parseKey(arg, error);
    if (!key) {
      return nlohmann::json{{"err", error}};
    }
    const ConfigStore& store = configStore();
    const nlohmann::json document = configoverrides::activeDocument(store.effective(), store.config());
    const nlohmann::json* value = configoverrides::find(document, *key);
    if (value == nullptr) {
      return nlohmann::json{{"err", std::format("unknown config key: {}", arg)}};
    }
    return nlohmann::json{
        {"ok", {{"value", *value}, {"override", configoverrides::contains(store.overrides(), *key)}}}
    };
  }

  nlohmann::json IpcCommands::configUnset(Server& server, std::string_view arg) {
    if (arg.empty() || arg.find(' ') != std::string_view::npos) {
      return nlohmann::json{{"err", "usage: config unset <key|--all>"}};
    }
    std::string error;
    toml::table overrides;
    if (arg == "--all") {
      if (configStore().overrides().empty()) {
        return nlohmann::json{{"ok", nullptr}};
      }
    } else {
      const auto key = configoverrides::parseKey(arg, error);
      if (!key) {
        return nlohmann::json{{"err", error}};
      }
      overrides = configStore().overrides();
      if (!configoverrides::remove(overrides, *key)) {
        return nlohmann::json{{"err", std::format("no runtime override at {}", arg)}};
      }
    }
    // Dropping an override can uncover a file value whose warning it hid; that is no reason to keep the override.
    const ConfigReloadResult result = configLoader().applyOverrides(std::move(overrides), false, error);
    if (!result.success) {
      return nlohmann::json{{"err", error}};
    }
    server.handleConfigReload(result);
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::configReplace(Server& server, std::string_view arg) {
    const std::filesystem::path path(arg);

    if (path.empty()) {
      return nlohmann::json{{"err", "usage: config-replace <path>"}};
    }

    if (!path.is_absolute()) {
      return nlohmann::json{{"err", "path must be an absolute path"}};
    }

    std::string errors;
    const ConfigReloadResult result = replaceConfig(path, errors);

    if (!result.success) {
      return nlohmann::json{{"err", errors.empty() ? "config replace failed" : errors}};
    }

    server.handleConfigReload(result);
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::settle(Server& /*server*/, std::string_view /*arg*/) {
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::clockFreeze([[maybe_unused]] Server& server, std::string_view /*arg*/) {
#ifdef ANDROMEDA_TEST_IPC
    server.freezeAnimationClock();
#endif
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::stallFrame([[maybe_unused]] Server& server, [[maybe_unused]] std::string_view arg) {
#ifdef ANDROMEDA_TEST_IPC
    int ms = 0;
    const char* end = std::from_chars(arg.data(), arg.data() + arg.size(), ms).ptr;
    const std::string_view how(end, static_cast<std::size_t>(arg.data() + arg.size() - end));
    if (ms <= 0 || (!how.empty() && how != " kernel")) {
      return nlohmann::json{{"error", "stall-frame needs a duration in ms, then nothing or \"kernel\""}};
    }
    StallProbe::stallNextFrame(ms, !how.empty());
    for (const auto& output : server.outputs()) {
      output->requestFrame();
    }
#endif
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::stallSubmit([[maybe_unused]] Server& server, [[maybe_unused]] std::string_view arg) {
#ifdef ANDROMEDA_TEST_IPC
    int ms = 0;
    std::from_chars(arg.data(), arg.data() + arg.size(), ms);
    if (ms <= 0) {
      return nlohmann::json{{"error", "stall-submit needs a duration in ms"}};
    }
    if (!fx_renderer_inject_submit_stall(server.renderer(), ms)) {
      return nlohmann::json{{"error", "no render thread (ANDROMEDA_RENDER_THREAD=0 or it failed to start)"}};
    }
    for (const auto& output : server.outputs()) {
      output->scheduleFullFrame();
    }
#endif
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::loseFlip([[maybe_unused]] Server& server, std::string_view /*arg*/) {
#ifdef ANDROMEDA_TEST_IPC
    for (const auto& output : server.outputs()) {
      if (output->wlr()->enabled && !output->frameIdleForTest()) {
        return nlohmann::json{{"err", "lose-flip needs every output at rest: a frame is on its way"}};
      }
    }
    for (const auto& output : server.outputs()) {
      output->wlr()->frame_pending = true;
    }
#endif
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::stallLoop(Server& /*server*/, [[maybe_unused]] std::string_view arg) {
#ifdef ANDROMEDA_TEST_IPC
    int ms = 0;
    std::from_chars(arg.data(), arg.data() + arg.size(), ms);
    if (ms <= 0) {
      return nlohmann::json{{"error", "stall-loop needs a duration in ms"}};
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
#endif
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::headlessRefresh([[maybe_unused]] Server& server, [[maybe_unused]] std::string_view arg) {
#ifdef ANDROMEDA_TEST_IPC
    if (arg != "on" && arg != "off") {
      return nlohmann::json{{"error", "headless-refresh needs on or off"}};
    }
    Output::setHeadlessRefreshForTest(arg == "on");
#endif
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json
  IpcCommands::outputFailNextCommit([[maybe_unused]] Server& server, [[maybe_unused]] std::string_view arg) {
#ifdef ANDROMEDA_TEST_IPC
    if (arg == "configured") {
      server.failNextConfiguredCommit();
      return nlohmann::json{{"ok", nullptr}};
    }
    if (arg == "frame") {
      Output::failNextFrameCommitForTest();
      return nlohmann::json{{"ok", nullptr}};
    }
    int ms = 0;
    std::from_chars(arg.data(), arg.data() + arg.size(), ms);
    if (ms <= 0) {
      return nlohmann::json{{"error", "output-fail-next-commit needs a stall in ms, configured or frame"}};
    }
    server.outputConfigurator().failNextCommit(ms);
#endif
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::sleepSignal([[maybe_unused]] Server& server, std::string_view arg) {
    if (arg != "sleep" && arg != "resume") {
      return nlohmann::json{{"error", "sleep-signal needs sleep or resume"}};
    }
#ifdef ANDROMEDA_TEST_IPC
    server.prepareForSleepForTest(arg == "sleep");
#endif
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::clockAdvance(Server& /*server*/, std::string_view /*arg*/) {
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::clockResume([[maybe_unused]] Server& server, std::string_view /*arg*/) {
#ifdef ANDROMEDA_TEST_IPC
    server.resumeAnimationClock();
#endif
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::logLevel(Server& /*server*/, std::string_view arg) {
    if (!arg.empty()) {
      const auto level = parseLogLevel(arg);
      if (!level.has_value()) {
        return nlohmann::json{{"err", "usage: log-level [debug|info|warn|error]"}};
      }
      setLogLevel(*level);
    }
    return nlohmann::json{{"ok", {{"level", logLevelName(currentLogLevel())}}}};
  }

#ifdef ANDROMEDA_TEST_IPC
  nlohmann::json IpcCommands::pinchForTest(Server& server, std::string_view arg) {
    std::istringstream input{std::string(arg)};
    std::string phase;
    uint32_t time = 0;
    double value = 0;
    input >> phase >> time >> value;
    std::string extra;
    if (input.fail() || (input >> extra) || !std::isfinite(value)
        || (phase != "begin" && phase != "update" && phase != "end")) {
      return nlohmann::json{{"err", "expected begin <ms> <fingers>, update <ms> <scale>, or end <ms> <cancelled:0|1>"}};
    }
    wlr_cursor* cursor = server.cursor()->wlr();
    if (phase == "begin") {
      wlr_pointer_pinch_begin_event event{
          .pointer = nullptr, .time_msec = time, .fingers = static_cast<uint32_t>(value)
      };
      wl_signal_emit_mutable(&cursor->events.pinch_begin, &event);
    } else if (phase == "update") {
      wlr_pointer_pinch_update_event event{
          .pointer = nullptr, .time_msec = time, .fingers = 4, .dx = 0, .dy = 0, .scale = value, .rotation = 0
      };
      wl_signal_emit_mutable(&cursor->events.pinch_update, &event);
    } else {
      wlr_pointer_pinch_end_event event{.pointer = nullptr, .time_msec = time, .cancelled = value != 0};
      wl_signal_emit_mutable(&cursor->events.pinch_end, &event);
    }
    const Overview* overview = server.overview();
    return nlohmann::json{
        {"ok",
         {{"active", overview != nullptr && overview->active()},
          {"progress", overview != nullptr ? overview->progress() : 0.0}}}
    };
  }

  nlohmann::json IpcCommands::swipeForTest(Server& server, std::string_view arg) {
    std::istringstream input{std::string(arg)};
    std::string phase;
    uint32_t time = 0;
    double dx = 0, dy = 0;
    int cancelled = 0;
    uint32_t fingers = 3;
    input >> phase >> time;
    if (phase == "begin") {
      std::string count;
      if (input >> count) {
        fingers = static_cast<uint32_t>(std::strtoul(count.c_str(), nullptr, 10));
      } else {
        input.clear();
      }
    } else if (phase == "update") {
      input >> dx >> dy;
    } else if (phase == "end") {
      input >> cancelled;
    }
    std::string extra;
    if (input.fail()
        || (input >> extra)
        || !std::isfinite(dx)
        || !std::isfinite(dy)
        || (phase != "begin" && phase != "update" && phase != "end")
        || (cancelled != 0 && cancelled != 1)
        || fingers < 3 || fingers > 5) {
      return nlohmann::json{{"err", "expected begin <ms> [fingers 3-5], update <ms> <dx> <dy>, or end <ms> <cancelled:0|1>"}};
    }
    wlr_cursor* cursor = server.cursor()->wlr();
    if (phase == "begin") {
      wlr_pointer_swipe_begin_event event{.pointer = nullptr, .time_msec = time, .fingers = fingers};
      wl_signal_emit_mutable(&cursor->events.swipe_begin, &event);
    } else if (phase == "update") {
      wlr_pointer_swipe_update_event event{.pointer = nullptr, .time_msec = time, .fingers = fingers, .dx = dx, .dy = dy};
      wl_signal_emit_mutable(&cursor->events.swipe_update, &event);
    } else {
      wlr_pointer_swipe_end_event event{.pointer = nullptr, .time_msec = time, .cancelled = cancelled != 0};
      wl_signal_emit_mutable(&cursor->events.swipe_end, &event);
    }
    Output* output = server.outputFromWlr(server.preferredOutput());
    WorkspaceGroup* group = output != nullptr ? output->workspaceGroup() : nullptr;
    return nlohmann::json{
        {"ok",
         {{"progress", group != nullptr ? group->slideProgress() : 0.0},
          {"reveal", group != nullptr && group->revealActive()},
          {"revealBoundOutside", group != nullptr ? group->revealBoundOutsideSlide() : 0},
          {"overview", server.overview() != nullptr && server.overview()->active()}}}
    };
  }

  nlohmann::json IpcCommands::animationCaptureFail(Server& server, std::string_view arg) {
    if (arg != "on" && arg != "off") {
      return nlohmann::json{{"err", "expected on or off"}};
    }
    fx_renderer_fail_animation_capture_for_test(server.renderer(), arg == "on");
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::lockHideForTest(Server& server, std::string_view arg) {
    if (arg != "on" && arg != "off") {
      return nlohmann::json{{"err", "expected on or off"}};
    }
    const SessionLock* lock = server.sessionLock();
    if (lock == nullptr) {
      return nlohmann::json{{"err", "no session lock"}};
    }
    for (const auto& surface : lock->surfaces()) {
      surface->setHiddenForTest(arg == "on");
    }
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::loginPictureForTest(Server& server, std::string_view arg) {
    std::istringstream input{std::string(arg)};
    std::string action;
    std::string pointerOutput;
    wlr_box plane{};
    input >> action;
    const bool pointed = static_cast<bool>(input >> pointerOutput);
    const bool onPlanes = action == "hold-planes";
    const bool hold = action == "hold" || onPlanes;
    if ((!hold && action != "show")
        || (pointed && !(input >> plane.x >> plane.y >> plane.width >> plane.height))) {
      return nlohmann::json{{"err", "expected show, or hold or hold-planes [<output> <x> <y> <w> <h>]"}};
    }
    for (const auto& output : server.outputs()) {
      if (action == "show") {
        output->releaseLoginPictureForTest();
        continue;
      }
      std::optional<LoginPointer> pointer;
      if (output->wlr()->name == pointerOutput) {
        pointer = {.plane = plane, .modeWidth = output->wlr()->width, .modeHeight = output->wlr()->height};
      }
      if (!output->holdLoginPictureForTest(pointer, onPlanes)) {
        return nlohmann::json{{"err", "no picture to hold"}};
      }
    }
    if (hold) {
      server.keyboards().clearFocus();
      server.cursor()->followLoginPlaceForTest();
    }
    const wlr_cursor* cursor = server.cursor()->wlr();
    return nlohmann::json{{"ok", {{"x", cursor->x}, {"y", cursor->y}, {"image", server.cursor()->xcursorNameForTest()}}}};
  }

  nlohmann::json IpcCommands::lockKeysForTest(Server& server, std::string_view arg) {
    if (arg != "caps" && arg != "none") {
      return nlohmann::json{{"err", "expected caps or none"}};
    }
    DesktopShell* shell = server.desktopShell();
    if (shell == nullptr) {
      return nlohmann::json{{"err", "no desktop shell"}};
    }
    shell->setLockKeys(arg == "caps", false, false);
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::seatKeyForTest(Server& server, std::string_view arg) {
    std::istringstream input{std::string(arg)};
    std::string action;
    uint32_t code = 0;
    input >> action >> code;
    std::string extra;
    if (input.fail() || (input >> extra) || (action != "press" && action != "release" && action != "tap")) {
      return nlohmann::json{{"err", "expected press|release|tap <evdev key code>"}};
    }
    if (action != "release") {
      server.injectSeatKeyForTest(code, true);
    }
    if (action != "press") {
      server.injectSeatKeyForTest(code, false);
    }
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::touchForTest(Server& server, std::string_view arg) {
    std::istringstream input{std::string(arg)};
    std::string what;
    input >> what;
    if (what == "tap") {
      double x = 0;
      double y = 0;
      input >> x >> y;
      if (!input.fail()) {
        return server.tapForTest(x, y) ? nlohmann::json{{"ok", nullptr}}
                                       : nlohmann::json{{"err", "no pretend touchscreen is connected"}};
      }
    } else if (what == "down" || what == "up") {
      double x = 0;
      double y = 0;
      input >> x >> y;
      std::string extra;
      if (!input.fail() && !(input >> extra) && x >= 0 && x <= 1 && y >= 0 && y <= 1) {
        server.injectTouchForTest(what == "down", x, y);
        return nlohmann::json{{"ok", nullptr}};
      }
    } else if (what == "screen" || what == "mouse" || what == "touchpad") {
      std::string state;
      input >> state;
      if (state == "on" || state == "off") {
        const bool connected = state == "on";
        what == "screen"      ? server.connectTouchForTest(connected)
            : what == "mouse" ? server.connectMouseForTest(connected)
                              : server.connectTouchpadForTest(connected);
        return nlohmann::json{{"ok", nullptr}};
      }
    }
    return nlohmann::json{{"err", "expected screen on|off, mouse on|off, touchpad on|off, down|up <x> <y> or tap <x> <y>"}};
  }

  nlohmann::json IpcCommands::lidForTest(Server& server, std::string_view arg) {
    if (arg == "gone") {
      server.removeLidForTest();
      return nlohmann::json{{"ok", nullptr}};
    }
    if (arg == "suspend") {
      server.suspendLidForTest();
      return nlohmann::json{{"ok", nullptr}};
    }
    if (arg == "resume") {
      server.resumeSessionForLidTest();
      return nlohmann::json{{"ok", nullptr}};
    }
    if (arg != "open" && arg != "closed") {
      return nlohmann::json{{"err", "expected open, closed, gone, suspend or resume"}};
    }
    server.setLidForTest(arg == "closed" ? LidState::Closed : LidState::Open);
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::turnForTest(Server& server, std::string_view arg) {
    if (arg == "tablet" || arg == "laptop") {
      server.setTabletForTest(arg == "tablet");
      return nlohmann::json{{"ok", nullptr}};
    }
    constexpr std::array<std::string_view, 5> kEdges = {"unknown", "top", "left", "bottom", "right"};
    const auto edge = std::ranges::find(kEdges, arg);
    if (edge == kEdges.end()) {
      return nlohmann::json{
          {"err", "expected tablet, laptop, or the edge that points up: unknown, top, left, bottom, right"}
      };
    }
    server.setPanelEdgeForTest(static_cast<PanelEdgeUp>(edge - kEdges.begin()));
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::blurCompositeSplit(Server& server, std::string_view arg) {
    if (arg != "on" && arg != "off") {
      return nlohmann::json{{"err", "expected on or off"}};
    }
    fx_renderer_split_blur_composite_for_test(server.renderer(), arg == "on");
    for (const auto& output : server.outputs()) {
      output->scheduleFullFrame();
    }
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::rendererRecover(Server& server, std::string_view /*arg*/) {
    server.emitRendererLostForTest();
    server.emitRendererLostForTest();
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::outputCommits(Server& server, std::string_view /*arg*/) {
    nlohmann::json commits = nlohmann::json::object();
    for (const auto& output : server.outputs()) {
      commits[output->wlr()->name] = output->wlr()->commit_seq;
    }
    return nlohmann::json{{"ok", std::move(commits)}};
  }

  nlohmann::json IpcCommands::outputFrames(Server& server, std::string_view /*arg*/) {
    nlohmann::json frames = nlohmann::json::object();
    for (const auto& output : server.outputs()) {
      frames[output->wlr()->name] = output->takeFrameTimes([&server, wlr = output->wlr()] { return server.recorderReady(wlr); });
    }
    return nlohmann::json{{"ok", std::move(frames)}};
  }

  nlohmann::json IpcCommands::windowCommits(Server& server, std::string_view /*arg*/) {
    nlohmann::json windows = nlohmann::json::object();
    for (const auto& view : server.views()) {
      windows[view->title() != nullptr ? view->title() : ""] = {
          {"frames", view->rootSurface() != nullptr ? view->clientFrames(view->rootSurface()) : 0},
          {"presentations", view->commitPresentations()},
      };
    }
    return nlohmann::json{{"ok", std::move(windows)}};
  }

  // Headless outputs advertise no modes and commit only custom ones. This gives one a mode list at its current size and
  // marks the mode the refresh cap picks as live without a commit, so the cap's reporting can be tested. A later commit
  // of a listed mode aborts the headless backend.
  nlohmann::json IpcCommands::outputTestModes(Server& server, std::string_view arg) {
    std::vector<std::string_view> words;
    for (const auto word : std::views::split(arg, ' ')) {
      if (!word.empty()) {
        words.emplace_back(word.begin(), word.end());
      }
    }
    Output* target = nullptr;
    for (const auto& output : server.outputs()) {
      if (!words.empty() && words.front() == output->wlr()->name) {
        target = output.get();
      }
    }
    if (target == nullptr || words.size() < 2 || !wl_list_empty(&target->wlr()->modes)) {
      return nlohmann::json{{"err", "usage: output-test-modes <headless output without modes> <mode>... (the first is preferred)"}};
    }
    std::vector<OutputMode> modes;
    for (const std::string_view word : std::span(words).subspan(1)) {
      if (OutputMode mode; parseOutputMode(word, mode)) {
        modes.push_back(mode);
      } else {
        return nlohmann::json{{"err", std::format("'{}' is not a mode", word)}};
      }
    }
    wlr_output* wlrOutput = target->wlr();
    for (const OutputMode& mode : modes) {
      // wlr_output_finish frees every mode in the list.
      auto* added = static_cast<wlr_output_mode*>(calloc(1, sizeof(wlr_output_mode)));
      added->width = mode.width;
      added->height = mode.height;
      added->refresh = mode.refreshMHz;
      added->preferred = &mode == &modes.front();
      wl_list_insert(wlrOutput->modes.prev, &added->link);
    }
    if (wlr_output_mode* live = fastestPreferredMode(wlrOutput, static_cast<int>(qos::registry().refreshCap * 1000))) {
      wlrOutput->current_mode = live;
      wlrOutput->refresh = live->refresh;
    }
    target->applyRefreshCap();
    server.updateOutputManagerConfig();
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::planeCursor(Server& server, std::string_view arg) {
    std::string error;
    if (!server.injectPlaneCursor(arg, &error)) {
      return nlohmann::json{{"err", error}};
    }
    return nlohmann::json{{"ok", nullptr}};
  }

  nlohmann::json IpcCommands::effectFrames(Server& server, std::string_view /*arg*/) {
    nlohmann::json outputs = nlohmann::json::array();
    for (const auto& output : server.outputs()) {
      outputs.push_back({
          {"name", output->wlr()->name},
          {"effect_frames", output->effectFrames()},
          {"eligible", output->effectEligible()},
      });
    }
    return nlohmann::json{{"ok", {{"outputs", std::move(outputs)}}}};
  }

  nlohmann::json IpcCommands::blurCachePixels(Server& server, std::string_view /*arg*/) {
    nlohmann::json pixels = nlohmann::json::object();
    for (const auto& output : server.outputs()) {
      pixels[output->wlr()->name] = fx_output_optimized_blur_pixels_for_test(output->wlr());
    }
    return nlohmann::json{{"ok", {{"pixels", std::move(pixels)}}}};
  }

  nlohmann::json IpcCommands::displayPixel(Server& server, std::string_view arg) {
    std::istringstream input{std::string(arg)};
    std::string name;
    int x = 0;
    int y = 0;
    if (!(input >> name >> x >> y)) {
      return nlohmann::json{{"err", "expected <output> <x> <y>"}};
    }
    for (const auto& output : server.outputs()) {
      if (name == output->wlr()->name) {
        const std::optional<std::array<uint8_t, 3>> rgb = output->displayPixelForTest(x, y);
        return rgb ? nlohmann::json{{"ok", {{"rgb", *rgb}}}} : nlohmann::json{{"err", "no frame to read"}};
      }
    }
    return nlohmann::json{{"err", "unknown output"}};
  }

  nlohmann::json IpcCommands::cursorState(Server& server, std::string_view /*arg*/) {
    const Cursor* cursor = server.cursor();
    nlohmann::json image = nullptr;
    if (const std::optional<Cursor::RenderedCursorStateForTest> rendered = cursor->renderedCursorStateForTest()) {
      image = {
          {"texture_width", rendered->textureWidth},
          {"texture_height", rendered->textureHeight},
          {"render_width", rendered->renderWidth},
          {"render_height", rendered->renderHeight},
      };
    }
    return nlohmann::json{{
        "ok",
        {
            {"source", cursor->clientCursorSourceForTest()},
            {"name", cursor->clientCursorNameForTest()},
            {"xwayland", cursor->clientCursorFromXwaylandForTest()},
            {"xcursor", cursor->xcursorNameForTest()},
            {"image", std::move(image)},
            {"magnification", cursor->magnificationForTest()},
        },
    }};
  }
#endif

  bool
  parseOutputCreateArg(std::string_view arg, std::string& name, std::optional<OutputMode>& mode, std::string& error) {
    const size_t nameStart = arg.find_first_not_of(" \t");
    if (nameStart == std::string_view::npos) {
      error = "usage: output-create <name> [mode]";
      return false;
    }
    const size_t nameEnd = arg.find_first_of(" \t", nameStart);
    name = arg.substr(nameStart, nameEnd == std::string_view::npos ? arg.size() : nameEnd - nameStart);
    if (nameEnd == std::string_view::npos) {
      return true;
    }
    const size_t modeStart = arg.find_first_not_of(" \t", nameEnd);
    if (modeStart == std::string_view::npos) {
      return true;
    }
    const size_t modeEnd = arg.find_first_of(" \t", modeStart);
    if (modeEnd != std::string_view::npos && arg.find_first_not_of(" \t", modeEnd) != std::string_view::npos) {
      error = "usage: output-create <name> [mode]";
      return false;
    }
    const std::string_view modeText =
        arg.substr(modeStart, modeEnd == std::string_view::npos ? arg.size() : modeEnd - modeStart);
    OutputMode parsed;
    if (!parseOutputMode(modeText, parsed)) {
      error = "invalid mode: " + std::string(modeText) + " (use WIDTHxHEIGHT[@HZ])";
      return false;
    }
    mode = parsed;
    return true;
  }

  static constexpr IpcCommandSpec kIpcCommands[] = {
      {"input-capture-permissions", "", "list remembered input capture grants", IpcCommandGroup::Inspect, false,
       &IpcCommands::inputCapturePermissions, nullptr},
      {"input-capture-revoke", "<id|all>", "forget capture permission and stop sessions using it",
       IpcCommandGroup::Control, true, IpcDeferredHandler{&IpcCommands::inputCaptureRevoke}, nullptr,
       kSaveReplyTimeoutSec},
      {"agent-sessions", "", "list the AI agent sessions", IpcCommandGroup::Inspect, false, &IpcCommands::agentSessions,
       nullptr},
      {"agent-session-start", "<WIDTHxHEIGHT>", "start a separate, invisible desktop for an AI agent",
       IpcCommandGroup::Control, true, IpcDeferredHandler{&IpcCommands::agentSessionStart}, nullptr, 15},
      {"agent-session-end", "<id>", "end an AI agent session and its apps", IpcCommandGroup::Control, true,
       &IpcCommands::agentSessionEnd, nullptr},
      {"agent-session-resume", "<id>", "let an AI agent session that the stop key stopped go on",
       IpcCommandGroup::Control, true, &IpcCommands::agentSessionResume, nullptr},
      {"trusted-binaries", "", "list apps the user gave screen and input access", IpcCommandGroup::Inspect, false,
       &IpcCommands::trustedBinaries, nullptr},
      {"trusted-binary-add", "<path>", "give an app screen and input access from its next start",
       IpcCommandGroup::Control, true, IpcDeferredHandler{&IpcCommands::trustedBinaryAdd}, nullptr,
       kSaveReplyTimeoutSec},
      {"trusted-binary-remove", "<path>", "take an app's screen and input access away from its next start",
       IpcCommandGroup::Control, true, IpcDeferredHandler{&IpcCommands::trustedBinaryRemove}, nullptr,
       kSaveReplyTimeoutSec},
      {"layer-shell-permissions", "", "list sandboxed apps remembered for layer-shell", IpcCommandGroup::Inspect, false,
       &IpcCommands::layerShellPermissions, nullptr},
      {"layer-shell-revoke", "<sandbox_engine/app_id|all>", "forget layer-shell approval and close the app's layers",
       IpcCommandGroup::Control, true, IpcDeferredHandler{&IpcCommands::layerShellRevoke}, nullptr,
       kSaveReplyTimeoutSec},
      {"global-shortcuts", "", "list global shortcut grants and app sessions", IpcCommandGroup::Inspect, false,
       &IpcCommands::globalShortcuts, &printGlobalShortcuts},
      {"global-shortcuts-revoke", "<app-id|all>", "forget an app's global shortcut approvals and unbind it",
       IpcCommandGroup::Control, true, IpcDeferredHandler{&IpcCommands::globalShortcutsRevoke}, nullptr,
       kSaveReplyTimeoutSec},
      {"global-shortcuts-assign", "<app-id> <shortcut-id> <chord|off>",
       "set one global shortcut's keys in settings.toml; refuses a desktop keybind or another app's keys",
       IpcCommandGroup::Control, true, IpcDeferredHandler{&IpcCommands::globalShortcutsAssign},
       &printGlobalShortcutAssign, kSaveReplyTimeoutSec},
      {"msg", "<action> [args...]", "send an action to the compositor", IpcCommandGroup::Control, true,
       &IpcCommands::msg, nullptr, kConfiguredReplyTimeoutSec},
      {"output-create", "<name> [mode]", "create a virtual output (optional mode, as 1920x1080@60)",
       IpcCommandGroup::Control, true, &IpcCommands::outputCreate, &printOutputName, kConfiguredReplyTimeoutSec},
      {"output-destroy", "<name>", "destroy a virtual output", IpcCommandGroup::Control, true,
       &IpcCommands::outputDestroy, nullptr, kConfiguredReplyTimeoutSec},
      {"config-replace", "<path>", "load and watch a different config file", IpcCommandGroup::Control, true,
       &IpcCommands::configReplace, nullptr, kConfiguredReplyTimeoutSec},
      {"config-set", "<key> <value>", "override a config value until the compositor exits", IpcCommandGroup::Config,
       true, &IpcCommands::configSet, nullptr, kConfiguredReplyTimeoutSec},
      {"config-get", "<key>", "print the active value of a config key", IpcCommandGroup::Config, true,
       &IpcCommands::configGet, &printConfigValue},
      {"config-unset", "<key|--all>", "drop runtime overrides so the file or default applies again",
       IpcCommandGroup::Config, true, &IpcCommands::configUnset, nullptr, kConfiguredReplyTimeoutSec},
      {"log-level", "[debug|info|warn|error]", "show or set the journal log level", IpcCommandGroup::Control, true,
       &IpcCommands::logLevel, &printLogLevel},
      {"effects", "", "inspect effect presets, pools, and owner selections", IpcCommandGroup::Inspect, false,
       &IpcCommands::effects, &printEffects},
      {"app-menu", "<window-id>", "print a window's dsk_app_menu_v1 tree", IpcCommandGroup::Inspect, true,
       &IpcCommands::appMenu, nullptr},
      {"app-menu-activate", "<window-id> <serial> <item>", "pick an item of a window's dsk_app_menu_v1 tree",
       IpcCommandGroup::Control, true, &IpcCommands::appMenuActivate, nullptr},
      {"windows", "", "list windows (app id and title)", IpcCommandGroup::Inspect, false, &IpcCommands::windows,
       &printWindows},
      {"focused-window", "", "print the focused window (app id and title)", IpcCommandGroup::Inspect, false,
       &IpcCommands::focusedWindow, &printWindowRow},
      {"frame-rates", "", "show how fast games draw, and their frame limits", IpcCommandGroup::Inspect, false,
       &IpcCommands::frameRates, &printFrameRates},
      {"workspaces", "", "list workspaces and their layouts", IpcCommandGroup::Inspect, false, &IpcCommands::workspaces,
       &printWorkspaces},
      {"submap", "", "show the active keybind submap", IpcCommandGroup::Inspect, false, &IpcCommands::submap,
       &printSubmap},
      {"layers", "", "list layer-shell surfaces", IpcCommandGroup::Inspect, false, &IpcCommands::layers, &printLayers},
      {"outputs", "", "list outputs and modes", IpcCommandGroup::Inspect, false, &IpcCommands::outputs, &printOutputs},
      {"color", "", "show color-management state", IpcCommandGroup::Inspect, false, &IpcCommands::color, &printColor},
      {"tearing", "", "show tearing-control state", IpcCommandGroup::Inspect, false, &IpcCommands::tearing,
       &printTearing},
      {"zoom", "", "show the screen magnifier's factor and view per output", IpcCommandGroup::Inspect, false,
       &IpcCommands::zoom, nullptr},
      {"keyboard-layouts", "", "list keyboard layouts", IpcCommandGroup::Inspect, false, &IpcCommands::keyboardLayouts,
       &printKeyboardLayouts},
#ifdef ANDROMEDA_TEST_IPC
      {"settle", "", "wait until no layout or animation is pending and every output has drawn a frame",
       IpcCommandGroup::Harness, false, &IpcCommands::settle, nullptr, 35},
      {"stall-frame", "<ms> [kernel]", "block the main thread for <ms> in the next frame, asleep or in the kernel",
       IpcCommandGroup::Harness, true, &IpcCommands::stallFrame, nullptr},
      {"headless-refresh", "<on|off>",
       "report a fixed refresh from headless outputs, which have none, as a display does (frame timing checks)",
       IpcCommandGroup::Harness, true, &IpcCommands::headlessRefresh, nullptr},
      {"output-fail-next-commit", "<ms|configured|frame>",
       "fail the next output-management commit and stall the GPU submit after it <ms>, or fail an output's next "
       "configured state, as a power-on, or its next frame (rollback check)",
       IpcCommandGroup::Harness, true, &IpcCommands::outputFailNextCommit, nullptr},
      {"stall-submit", "<ms>", "make the next render-thread GPU submit sleep <ms> (render thread check)",
       IpcCommandGroup::Harness, true, &IpcCommands::stallSubmit, nullptr},
      {"lose-flip", "", "leave every output, once at rest, waiting for a page flip that never comes (resume check)",
       IpcCommandGroup::Harness, false, &IpcCommands::loseFlip, nullptr},
      {"stall-loop", "<ms>", "block the main thread for <ms> between two frames (late change check)",
       IpcCommandGroup::Harness, true, &IpcCommands::stallLoop, nullptr},
      {"sleep-signal", "<sleep|resume>", "act as if logind sent PrepareForSleep (resume check)",
       IpcCommandGroup::Harness, true, &IpcCommands::sleepSignal, nullptr},
      {"clock-freeze", "", "stop animation time", IpcCommandGroup::Harness, false, &IpcCommands::clockFreeze, nullptr},
      {"clock-advance", "<ms>", "move frozen animation time forward and wait until every output has drawn it",
       IpcCommandGroup::Harness, true, &IpcCommands::clockAdvance, nullptr, 35},
      {"clock-resume", "", "let animation time follow the monotonic clock again, from where it stopped",
       IpcCommandGroup::Harness, false, &IpcCommands::clockResume, nullptr},
      {"swipe-test", "<begin|update|end> <ms> [fingers|dx dy|cancelled]",
       "inject swipe events, 3 fingers unless begin names 4 or 5 (harness only)", IpcCommandGroup::Harness, true,
       &IpcCommands::swipeForTest, nullptr},
      {"pinch-test", "<begin|update|end> <ms> <fingers|scale|cancelled>", "inject pinch events (harness only)",
       IpcCommandGroup::Harness, true, &IpcCommands::pinchForTest, nullptr},
      {"animation-capture-fail", "<on|off>", "inject animation capture failure (harness only)",
       IpcCommandGroup::Harness, true, &IpcCommands::animationCaptureFail, nullptr},
      {"lock-hide-test", "<on|off>", "hide the lock surfaces from the scene, so their frame callbacks go unanswered",
       IpcCommandGroup::Harness, true, &IpcCommands::lockHideForTest, nullptr},
      {"login-picture-test", "<hold|hold-planes [<output> <x> <y> <w> <h>]|show>",
       "cover the desktop as the login screen's last picture does, with its pointer's plane on one output, or cross into "
       "the desktop; prints where the pointer is (harness only)",
       IpcCommandGroup::Harness, true, &IpcCommands::loginPictureForTest, nullptr},
      {"lock-keys-test", "<caps|none>",
       "set the lock-key state sent to the shell, as a physical keyboard would (harness only)",
       IpcCommandGroup::Harness, true, &IpcCommands::lockKeysForTest, nullptr},
      {"seat-key-test", "<press|release|tap> <evdev key code>",
       "press or release a key on a seat keyboard, as a physical keyboard would and unlike a virtual one (harness "
       "only)",
       IpcCommandGroup::Harness, true, &IpcCommands::seatKeyForTest, nullptr},
      {"touch-test", "<screen on|off, mouse on|off, touchpad on|off, down|up x y, tap x y>",
       "connect or remove a pretend touchscreen, mouse or touchpad, or put a finger on the screen, lift it or tap at x y, 0 to 1 (harness only)",
       IpcCommandGroup::Harness, true, &IpcCommands::touchForTest, nullptr},
      {"lid-test", "<open|closed|gone|suspend|resume>",
       "set the lid as a lid switch would, remove it, or remove it in a session suspend and resume (harness only)",
       IpcCommandGroup::Harness, true, &IpcCommands::lidForTest, nullptr},
      {"turn-test", "<tablet|laptop|unknown|top|left|bottom|right>",
       "fold the computer or turn it, as its tablet switch and orientation sensor would (harness only)",
       IpcCommandGroup::Harness, true, &IpcCommands::turnForTest, nullptr},
      {"blur-composite-split", "<on|off>",
       "composite backdrop blur through an effect buffer and wait until every output has drawn it (harness only)",
       IpcCommandGroup::Harness, true, &IpcCommands::blurCompositeSplit, nullptr, 35},
      {"renderer-recover", "", "emit renderer loss and exercise recovery", IpcCommandGroup::Harness, false,
       &IpcCommands::rendererRecover, nullptr},
      {"plane-cursor", "<output> <x> <y> <visible> <image> [width height hotspot_x hotspot_y]",
       "synthesize a hardware cursor plane sample (harness only)", IpcCommandGroup::Harness, true,
       &IpcCommands::planeCursor, nullptr},
      {"effect-frames", "", "count frames drawn for persistent effects per output", IpcCommandGroup::Harness, false,
       &IpcCommands::effectFrames, nullptr},
      {"blur-cache-pixels", "",
       "pixels the optimized blur cache re-rendered and background nodes tracked, per output (harness only)",
       IpcCommandGroup::Harness, false, &IpcCommands::blurCachePixels, nullptr},
      {"display-pixel", "<output> <x> <y>",
       "one pixel of an output's last frame as the display gets it, color profile included (harness only)",
       IpcCommandGroup::Harness, true, &IpcCommands::displayPixel, nullptr},
      {"output-commits", "", "committed frame count per output", IpcCommandGroup::Harness, false,
       &IpcCommands::outputCommits, nullptr},
      {"output-frames", "",
       "per output: when each frame that changed something was committed, in ns, since the last call, as a capture's "
       "presentation time names it; the first call begins, and a frame then waits up to 50 ms for a capture that did not "
       "ask for it yet (harness only)",
       IpcCommandGroup::Harness, false, &IpcCommands::outputFrames, nullptr},
      {"window-commits", "", "per window: frames drawn, and commits that laid its frame out again (harness only)",
       IpcCommandGroup::Harness, false, &IpcCommands::windowCommits, nullptr},
      {"output-test-modes", "<output> <mode>...",
       "give a headless output advertised modes, the first preferred (harness only)", IpcCommandGroup::Harness, true,
       &IpcCommands::outputTestModes, nullptr, kConfiguredReplyTimeoutSec},
      {"cursor-state", "", "inspect the current client cursor source (harness only)", IpcCommandGroup::Harness, false,
       &IpcCommands::cursorState, nullptr},
#endif
  };

  std::span<const IpcCommandSpec> ipcCommands() { return kIpcCommands; }

  const IpcCommandSpec* findIpcCommand(std::string_view name) {
    for (const auto& spec : kIpcCommands) {
      if (name == spec.name) {
        return &spec;
      }
    }
    return nullptr;
  }

  std::string cliName(const IpcCommandSpec& spec) {
    constexpr std::string_view kConfigPrefix = "config-";
    if (spec.group == IpcCommandGroup::Config && spec.name.starts_with(kConfigPrefix)) {
      return std::format("config {}", spec.name.substr(kConfigPrefix.size()));
    }
    return std::string(spec.name);
  }

} // namespace andromeda
