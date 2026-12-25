#pragma once

#include "models/model_list.h"

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// What the shell's Settings page and notices ask of org.andromeda.PictureText1
// (system/data/org.andromeda.PictureText1.xml): the script models. Reading pictures is the caller's.
class PictureTextClient {
public:
  // Unavailable: the service is not installed, cannot start, or died.
  enum class Error : std::uint8_t { Unavailable, Failed };

  struct Model {
    std::string name; // "latin", "chinese-japanese", "devanagari" or "cyrillic"
    std::string scripts;
    std::string title;
    std::string licence;
    std::string author;
    std::uint64_t size = 0;
    ModelState state = ModelState::Absent;
    std::uint64_t loaded = 0;
    bool operator==(const Model&) const = default;
  };
  using Models = std::function<void(std::expected<std::vector<Model>, Error>)>;
  // `reason`: empty, or why a download ended without the model. An empty name: the service went away.
  using ModelChanged = std::function<
      void(const std::string& name, const std::string& state, std::uint64_t loaded, const std::string& reason)>;

  virtual ~PictureTextClient() = default;

  virtual void models(Models done) = 0;
  virtual void download(const std::string& name, std::function<void(std::optional<Error>)> done) = 0;
  virtual void remove(const std::string& name, std::function<void(std::optional<Error>)> done) = 0;
  // Empty: the model signals are not followed.
  virtual void setModelListener(ModelChanged listener) = 0;
};

using PictureTextModels = ModelList<PictureTextClient>;
