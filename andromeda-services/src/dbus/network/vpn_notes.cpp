#include "dbus/network/vpn_notes.h"

#include "dbus/network/openvpn_import.h"
#include "protocols/async_file_writer.h"

#include <filesystem>
#include <fstream>
#include <iterator>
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

    // Empty text: there is nothing to note.
    bool writeNotes(const std::filesystem::path& file, const std::string& text) {
      if (text.empty()) {
        std::error_code error;
        std::filesystem::remove(file, error);
        return !error;
      }
      return andromeda::writeFileReplacing(file, text, {.fileMode = 0600, .dirMode = 0700, .synced = true});
    }

  } // namespace

  Notes read(std::string_view uuid) {
    Notes notes;
    const std::filesystem::path file = fileOf(uuid);
    if (file.empty()) {
      return notes;
    }
    std::optional<std::string> text = andromeda::pendingFileText(file);
    if (!text.has_value()) {
      std::ifstream in(file);
      if (!in) {
        return notes;
      }
      text.emplace(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    const nlohmann::json root = nlohmann::json::parse(*text, nullptr, false);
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

  bool write(std::string_view uuid, const Notes& notes, andromeda::WriteDone done) {
    const std::filesystem::path file = fileOf(uuid);
    if (file.empty()) {
      if (done) {
        done(false);
      }
      return false;
    }
    std::string text;
    if (notes != Notes{}) {
      nlohmann::json root = nlohmann::json::object();
      if (notes.code.has_value()) {
        root["code"] = notes.code->question;
        root["code-visible"] = notes.code->visible;
      }
      if (notes.turnOn != VpnTurnOn::Never) {
        root["turn-on"] = notes.turnOn == VpnTurnOn::Always ? kAlways : kOnOpenWifi;
      }
      text = root.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    }
    andromeda::writeFileAsync(file, std::move(text), writeNotes, std::move(done));
    return true;
  }

} // namespace vpn_notes
