#pragma once

#include "picture_text/picture_text_client.h"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

// The picture text service as tests see it: `listed` answers models(), none means the service is not there.
class FakePictureTextClient final : public PictureTextClient {
public:
  std::optional<std::vector<Model>> listed = std::vector<Model>{};
  ModelChanged modelListener;
  std::vector<std::string> calls;

  [[nodiscard]] long count(const std::string& call) const { return std::ranges::count(calls, call); }

  void models(Models done) override {
    calls.emplace_back("models");
    if (listed.has_value()) {
      done(*listed);
    } else {
      done(std::unexpected(Error::Unavailable));
    }
  }
  void download(const std::string& name, std::function<void(std::optional<Error>)> done) override {
    calls.push_back("download " + name);
    done(std::nullopt);
  }
  void remove(const std::string& name, std::function<void(std::optional<Error>)> done) override {
    calls.push_back("remove " + name);
    done(std::nullopt);
  }
  void setModelListener(ModelChanged listener) override { modelListener = std::move(listener); }
};

inline PictureTextClient::Model pictureTextModel(const char* name, const char* title, ModelState state) {
  return {
      .name = name, .scripts = name, .title = title, .licence = "Apache-2.0", .author = "PaddlePaddle",
      .size = 16'000'000, .state = state, .loaded = 0
  };
}
