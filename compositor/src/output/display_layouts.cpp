#include "output/display_layouts.h"

#include "protocols/xdg_dirs.h"

#include <algorithm>
#include <cmath>
#include <nlohmann/json.hpp>
#include <set>
#include <utility>

namespace andromeda {

  namespace {
    constexpr size_t kMaxOutputsPerLayout = 32;
    constexpr size_t kMaxStoreBytes = 256 * 1024;
    constexpr std::string_view kLockName = ".display-layouts.lock";

    template <typename T>
    std::optional<T> field(const nlohmann::json& object, const char* key, bool& valid) {
      const auto it = object.find(key);
      if (it == object.end()) {
        return std::nullopt;
      }
      if constexpr (std::is_same_v<T, bool>) {
        valid = valid && it->is_boolean();
      } else if constexpr (std::is_floating_point_v<T>) {
        valid = valid && it->is_number();
      } else {
        valid = valid && it->is_number_integer();
      }
      return valid ? std::optional(it->get<T>()) : std::nullopt;
    }

    std::optional<SavedOutput> parseOutput(const nlohmann::json& entry) {
      if (!entry.is_object() || !entry.contains("name") || !entry["name"].is_string()) {
        return std::nullopt;
      }
      bool valid = true;
      SavedOutput output;
      output.name = entry["name"].get<std::string>();
      output.enabled = field<bool>(entry, "enabled", valid);
      output.scale = field<double>(entry, "scale", valid);
      output.transform = field<int>(entry, "transform", valid);
      output.adaptiveSync = field<bool>(entry, "adaptive_sync", valid);
      if (const auto mode = entry.find("mode"); mode != entry.end()) {
        valid = valid && mode->is_array() && mode->size() == 3
            && std::ranges::all_of(*mode, [](const nlohmann::json& v) { return v.is_number_integer(); });
        if (valid) {
          output.mode = SavedMode{(*mode)[0].get<int>(), (*mode)[1].get<int>(), (*mode)[2].get<int>()};
        }
      }
      if (const auto position = entry.find("position"); position != entry.end()) {
        valid = valid && position->is_array() && position->size() == 2
            && std::ranges::all_of(*position, [](const nlohmann::json& v) { return v.is_number_integer(); });
        if (valid) {
          output.position = std::array{(*position)[0].get<int>(), (*position)[1].get<int>()};
        }
      }
      // The values a client request must pass too: a positive finite scale, a wl_output_transform, a positive size.
      valid = valid && (!output.scale || (std::isfinite(*output.scale) && *output.scale > 0.0))
          && (!output.transform || (*output.transform >= 0 && *output.transform <= 7))
          && (!output.mode || (output.mode->width > 0 && output.mode->height > 0 && output.mode->refreshMHz >= 0));
      return valid && !output.name.empty() ? std::optional(std::move(output)) : std::nullopt;
    }

    nlohmann::json serializeOutput(const SavedOutput& output) {
      nlohmann::json entry{{"name", output.name}};
      if (output.enabled) {
        entry["enabled"] = *output.enabled;
      }
      if (output.mode) {
        entry["mode"] = {output.mode->width, output.mode->height, output.mode->refreshMHz};
      }
      if (output.position) {
        entry["position"] = {(*output.position)[0], (*output.position)[1]};
      }
      if (output.scale) {
        entry["scale"] = *output.scale;
      }
      if (output.transform) {
        entry["transform"] = *output.transform;
      }
      if (output.adaptiveSync) {
        entry["adaptive_sync"] = *output.adaptiveSync;
      }
      return entry;
    }

    std::vector<std::string> namesOf(const std::vector<SavedOutput>& outputs) {
      std::vector<std::string> names;
      names.reserve(outputs.size());
      for (const SavedOutput& output : outputs) {
        names.push_back(output.name);
      }
      return names;
    }

    std::optional<DisplayLayouts> parseFile(const private_state::ReadResult& file) {
      if (std::holds_alternative<private_state::Missing>(file)) {
        return DisplayLayouts{};
      }
      const auto* bytes = std::get_if<std::string>(&file);
      return bytes != nullptr ? DisplayLayouts::parse(*bytes) : std::nullopt;
    }
  } // namespace

  bool distinctOutputNames(std::span<const std::string> names) {
    return std::set<std::string_view>(names.begin(), names.end()).size() == names.size();
  }

  std::optional<DisplayLayouts> DisplayLayouts::parse(std::string_view json) {
    DisplayLayouts layouts;
    if (json.empty()) {
      return layouts;
    }
    const auto data = nlohmann::json::parse(json, nullptr, false);
    if (data.is_discarded() || !data.is_object() || data.value("version", 0) != 1 || !data.contains("layouts")
        || !data["layouts"].is_array() || data["layouts"].size() > kMaxLayouts) {
      return std::nullopt;
    }
    for (const nlohmann::json& layout : data["layouts"]) {
      if (!layout.is_object() || !layout.contains("outputs") || !layout["outputs"].is_array()
          || layout["outputs"].empty() || layout["outputs"].size() > kMaxOutputsPerLayout) {
        return std::nullopt;
      }
      std::vector<SavedOutput> outputs;
      for (const nlohmann::json& entry : layout["outputs"]) {
        auto output = parseOutput(entry);
        if (!output) {
          return std::nullopt;
        }
        outputs.push_back(std::move(*output));
      }
      std::ranges::sort(outputs, {}, &SavedOutput::name);
      const std::vector<std::string> names = namesOf(outputs);
      if (!distinctOutputNames(names) || layouts.find(names) != nullptr) {
        return std::nullopt;
      }
      layouts.m_layouts.push_back(std::move(outputs));
    }
    return layouts;
  }

  std::string DisplayLayouts::serialize() const {
    nlohmann::json data{{"version", 1}, {"layouts", nlohmann::json::array()}};
    for (const std::vector<SavedOutput>& layout : m_layouts) {
      nlohmann::json outputs = nlohmann::json::array();
      for (const SavedOutput& output : layout) {
        outputs.push_back(serializeOutput(output));
      }
      data["layouts"].push_back({{"outputs", std::move(outputs)}});
    }
    return data.dump(2) + "\n";
  }

  const std::vector<SavedOutput>* DisplayLayouts::find(std::vector<std::string> names) const {
    std::ranges::sort(names);
    for (const std::vector<SavedOutput>& layout : m_layouts) {
      if (std::ranges::equal(layout, names, {}, &SavedOutput::name)) {
        return &layout;
      }
    }
    return nullptr;
  }

  void DisplayLayouts::remember(std::vector<SavedOutput> outputs) {
    std::ranges::sort(outputs, {}, &SavedOutput::name);
    const std::vector<std::string> names = namesOf(outputs);
    std::erase_if(m_layouts, [&names](const std::vector<SavedOutput>& layout) {
      return std::ranges::equal(layout, names, {}, &SavedOutput::name);
    });
    m_layouts.insert(m_layouts.begin(), std::move(outputs));
    if (m_layouts.size() > kMaxLayouts) {
      m_layouts.resize(kMaxLayouts);
    }
  }

  DisplayLayoutStore::DisplayLayoutStore(wl_event_loop* loop, std::filesystem::path path)
      : m_saver(loop, std::move(path), std::string(kLockName), kMaxStoreBytes, "andro-layouts") {}

  std::filesystem::path DisplayLayoutStore::defaultPath() {
    if (const std::string state = xdg::stateHome(); !state.empty()) {
      return std::filesystem::path(state) / "andromeda/display-layouts.json";
    }
    return {};
  }

  void DisplayLayoutStore::load() {
    if (m_saver.file().empty()) {
      m_status = Status::Unreadable;
      return;
    }
    auto layouts = parseFile(private_state::read(m_saver.file(), kMaxStoreBytes));
    m_status = layouts ? Status::Loaded : Status::Unreadable;
    m_layouts = layouts ? std::move(*layouts) : DisplayLayouts{};
  }

  void DisplayLayoutStore::remember(std::vector<SavedOutput> outputs) {
    if (m_status != Status::Loaded) {
      return;
    }
    m_layouts.remember(outputs);
    m_saver.save<bool>(
        [outputs = std::move(outputs)](const private_state::ReadResult& file) {
          auto layouts = parseFile(file);
          if (!layouts) {
            return private_state::Merge<bool>{std::nullopt, false};
          }
          layouts->remember(outputs);
          return private_state::Merge<bool>{layouts->serialize(), true};
        },
        [this](std::optional<bool> written) {
          if (written.has_value() && !*written) {
            m_status = Status::Unreadable;
          }
        }
    );
  }

} // namespace andromeda
