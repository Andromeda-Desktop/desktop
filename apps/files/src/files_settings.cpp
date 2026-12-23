#include "files_settings.h"

#include "app/settings_toml.h"

#include <fstream>

namespace {

  constexpr const char* kOldDetails = "/files/show_details";
  constexpr const char* kOldPickerDetails = "/files/picker_show_details";

  nlohmann::json readState(const std::filesystem::path& path) {
    std::ifstream in(path);
    return in ? nlohmann::json::parse(in, nullptr, false) : nlohmann::json{};
  }

  std::optional<bool> oldChoice(const nlohmann::json& state, const char* key) {
    const nlohmann::json::json_pointer pointer(key);
    if (state.is_object() && state.contains(pointer) && state.at(pointer).is_boolean()) {
      return state.at(pointer).get<bool>();
    }
    return std::nullopt;
  }

} // namespace

std::variant<FilesSettings, SettingsFileError> parseFilesSettings(std::string_view text) {
  auto parsed = settings_toml::parse(text);
  if (auto* error = std::get_if<SettingsFileError>(&parsed)) {
    return std::move(*error);
  }
  FilesSettings s;
  const settings_toml::Reader r(std::get<toml::table>(parsed));
  r.boolean("view", "details", s.details);
  r.boolean("view", "picker_details", s.pickerDetails);
  return s;
}

std::string writeFilesSettings(const FilesSettings& s, std::string_view previous) {
  toml::table root = settings_toml::tablesOf(previous);
  auto& view = settings_toml::tableIn(root, "view");
  view.insert_or_assign("details", s.details);
  view.insert_or_assign("picker_details", s.pickerDetails);
  return settings_toml::document("Andromeda Files preferences. Files edits this file; hand edits apply at once.", root);
}

void adoptFilesState(FilesSettingsFile& file, StateStore& state, const std::filesystem::path& otherState, bool picker) {
  const nlohmann::json other = readState(otherState);
  const nlohmann::json& browserState = picker ? other : state.data();
  const nlohmann::json& pickerState = picker ? state.data() : other;
  const auto details = oldChoice(browserState, kOldDetails);
  // Files' own pick dialogs keep a picker choice too; the picker service's is the one users see.
  auto pickerDetails = oldChoice(pickerState, kOldPickerDetails);
  if (!pickerDetails) {
    pickerDetails = oldChoice(browserState, kOldPickerDetails);
  }
  std::optional<FilesSettings> old;
  if (details || pickerDetails) {
    old = FilesSettings{.details = details.value_or(true), .pickerDetails = pickerDetails.value_or(true)};
  }
  file.adopt(state, {kOldDetails, kOldPickerDetails}, old);
}
