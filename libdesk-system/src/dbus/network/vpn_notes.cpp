#include "dbus/network/vpn_notes.h"

#include "dbus/network/openvpn_import.h"
#include "protocols/async_file_writer.h"

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <system_error>

namespace vpn_notes {

  namespace {

    constexpr auto kOnOpenWifi = "open-wifi";
    constexpr auto kAlways = "always";

    std::filesystem::path fileOf(std::string_view uuid) {
      const std::filesystem::path directory = openvpn_import::storedDirectory(uuid);
      return directory.empty() ? directory : directory / "notes.json";
    }

  } // namespace

  Notes read(std::string_view uuid) {
    Notes notes;
    const std::filesystem::path file = fileOf(uuid);
    std::ifstream in(file);
    if (file.empty() || !in) {
      return notes;
    }
    const nlohmann::json root = nlohmann::json::parse(in, nullptr, false);
    if (!root.is_object()) {
      return notes;
    }
    if (const auto code = root.find("code"); code != root.end() && code->is_string()) {
      const auto visible = root.find("code-visible");
      notes.code = Code{
          .question = code->get<std::string>(),
          .visible = visible != root.end() && visible->is_boolean() && visible->get<bool>(),
      };
    }
    if (const auto rule = root.find("turn-on"); rule != root.end() && rule->is_string()) {
      notes.turnOn = *rule == kAlways ? VpnTurnOn::Always
          : *rule == kOnOpenWifi      ? VpnTurnOn::OpenWifi
                                      : VpnTurnOn::Never;
    }
    return notes;
  }

  bool write(std::string_view uuid, const Notes& notes) {
    const std::filesystem::path file = fileOf(uuid);
    if (file.empty()) {
      return false;
    }
    std::error_code error;
    if (notes == Notes{}) {
      std::filesystem::remove(file, error);
      return !error;
    }
    nlohmann::json root = nlohmann::json::object();
    if (notes.code.has_value()) {
      root["code"] = notes.code->question;
      root["code-visible"] = notes.code->visible;
    }
    if (notes.turnOn != VpnTurnOn::Never) {
      root["turn-on"] = notes.turnOn == VpnTurnOn::Always ? kAlways : kOnOpenWifi;
    }
    return andromeda::writeFileReplacing(
        file, root.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace), 0600, 0700
    );
  }

} // namespace vpn_notes
