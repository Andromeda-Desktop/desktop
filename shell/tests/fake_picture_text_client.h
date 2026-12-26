#pragma once

#include "picture_text/picture_text_models.h"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

// The picture text service as tests see it: `listed` answers models(), none means the service is not there.
class FakePictureTextClient final : public picture_text::Client {
public:
  std::optional<std::vector<Model>> listed = std::vector<Model>{};
  picture_text::ModelChanged modelListener;
  std::vector<std::string> calls;

  [[nodiscard]] long count(const std::string& call) const { return std::ranges::count(calls, call); }

  // The shell's model list and notices read no picture.
  ReadId read(const picture_text::Picture&, const std::vector<std::string>&, picture_text::Reading) override {
    calls.emplace_back("read");
    return 1;
  }
  void focus(ReadId, const picture_text::Area&) override {}
  void stop(ReadId) override {}
  void finish(ReadId) override {}

  void models(picture_text::Models done) override {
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
  void setModelListener(picture_text::ModelChanged listener) override { modelListener = std::move(listener); }
};

inline picture_text::Model pictureTextModel(const char* name, const char* title, ModelState state) {
  return {
      .name = name, .scripts = {name}, .title = title, .licence = "Apache-2.0", .author = "PaddlePaddle",
      .size = 16'000'000, .state = state, .loaded = 0
  };
}
