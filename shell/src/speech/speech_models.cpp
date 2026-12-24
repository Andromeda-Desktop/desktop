#include "speech/speech_models.h"

#include <algorithm>
#include <utility>

SpeechModels::SpeechModels(SpeechClient& client, std::function<void()> changed)
    : m_client(client), m_changed(std::move(changed)) {}

SpeechModels::~SpeechModels() { setWatched(false); }

int SpeechModels::percent(const SpeechClient::Model& model) noexcept {
  return model.size == 0 ? 0 : static_cast<int>(std::min<std::uint64_t>(100, model.loaded * 100 / model.size));
}

void SpeechModels::setWatched(bool watched) {
  if (std::exchange(m_watched, watched) == watched) {
    return;
  }
  if (!watched) {
    m_client.setModelListener({});
    return;
  }
  m_client.setModelListener(
      [this](const std::string& name, const std::string& state, std::uint64_t loaded, const std::string& reason) {
        modelChanged(name, state, loaded, reason);
      }
  );
  refresh();
}

void SpeechModels::refresh() {
  m_client.models([this, alive = std::weak_ptr(m_alive)](auto answer) {
    if (alive.expired()) {
      return;
    }
    if (answer.has_value()) {
      m_state = State::Known;
      m_models = std::move(*answer);
    } else {
      m_state = State::Unavailable;
      m_models.clear();
    }
    m_changed();
  });
}

SpeechClient::Model* SpeechModels::find(const std::string& name) {
  const auto found = std::ranges::find(m_models, name, &SpeechClient::Model::name);
  return found == m_models.end() ? nullptr : &*found;
}

void SpeechModels::modelChanged(
    const std::string& name, const std::string& state, std::uint64_t loaded, const std::string& reason
) {
  if (name.empty()) {
    // The service left, maybe only for being idle: asking again would start it again. A download ended with it.
    bool ended = false;
    for (auto& model : m_models) {
      if (model.state == "loading") {
        model.state = "absent";
        model.loaded = 0;
        m_failures[model.name] = "failed";
        ended = true;
      }
    }
    if (ended) {
      m_changed();
    }
    return;
  }
  SpeechClient::Model* model = find(name);
  if (model == nullptr) {
    return;
  }
  const bool moved = model->state != state;
  const int before = percent(*model);
  model->state = state;
  model->loaded = loaded;
  if (!reason.empty()) {
    m_failures[name] = reason;
  }
  if (moved || !reason.empty() || percent(*model) != before) {
    m_changed();
  }
}

void SpeechModels::download(const std::string& name) {
  m_failures.erase(name);
  m_client.download(name, [this, name, alive = std::weak_ptr(m_alive)](std::optional<SpeechClient::Error> error) {
    if (alive.expired() || !error.has_value()) {
      return;
    }
    m_failures[name] = "failed";
    m_changed();
  });
  m_changed();
}

void SpeechModels::remove(const std::string& name) {
  m_failures.erase(name);
  m_client.remove(name, [this, alive = std::weak_ptr(m_alive)](std::optional<SpeechClient::Error> /*error*/) {
    // The list tells what is left, whether the removal worked or not.
    if (!alive.expired()) {
      refresh();
    }
  });
}
