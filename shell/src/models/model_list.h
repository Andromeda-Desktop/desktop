#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// A model that a service downloads: the speech voices and languages, and the scripts of the picture text reader.
enum class ModelState : std::uint8_t {
  Included, // part of the package
  Absent,
  Loading,
  Ready,
  Broken,
};
// Why the last download ended without the model.
enum class ModelFailure : std::uint8_t { Offline, NoSpace, Checksum, Failed };

// A state this build does not know offers the download, as an absent model does.
[[nodiscard]] constexpr ModelState modelStateFromWire(std::string_view state) noexcept {
  return state == "included" ? ModelState::Included
      : state == "loading"   ? ModelState::Loading
      : state == "ready"     ? ModelState::Ready
      : state == "broken"    ? ModelState::Broken
                             : ModelState::Absent;
}

[[nodiscard]] constexpr ModelFailure modelFailureFromWire(std::string_view reason) noexcept {
  return reason == "offline" ? ModelFailure::Offline
      : reason == "no-space" ? ModelFailure::NoSpace
      : reason == "checksum" ? ModelFailure::Checksum
                             : ModelFailure::Failed;
}

template <typename Model> [[nodiscard]] int modelPercent(const Model& model) noexcept {
  return model.size == 0 ? 0 : static_cast<int>(std::min<std::uint64_t>(100, model.loaded * 100 / model.size));
}

// The models a service knows. It asks only while something shows them, and follows the signals then or always.
//
// Client has a Model (name, state, size, loaded), an Error, and models(), download(), remove() and setModelListener()
// with the signals of the service; an empty name in the listener means the service went away.
template <typename Client> class ModelList {
public:
  using Model = typename Client::Model;
  enum class State : std::uint8_t { Unknown, Known, Unavailable };
  // Who shows the list: a Settings page, or a notice on the island. Each sets and clears its own wish.
  enum class Watcher : std::uint8_t { Page = 1, Notice = 2 };

  // `changed`: what is shown changed. A download's progress counts in whole percent.
  ModelList(Client& client, std::function<void()> changed) : m_client(client), m_changed(std::move(changed)) {}
  ~ModelList() {
    if (m_watchers != 0 || m_failed) {
      m_client.setModelListener({});
    }
  }
  ModelList(const ModelList&) = delete;
  ModelList& operator=(const ModelList&) = delete;

  // From now on the signals are followed also while nothing shows the list, and `failed` runs when a download ends
  // without its model, whoever started it. Asks the service nothing.
  void follow(std::function<void(const std::string& name, ModelFailure failure)> failed) {
    m_failed = std::move(failed);
    if (m_watchers == 0) {
      listen();
    }
  }

  [[nodiscard]] bool watchedBy(Watcher who) const noexcept {
    return (m_watchers & static_cast<std::uint8_t>(who)) != 0;
  }

  void setWatched(bool watched, Watcher who = Watcher::Page) {
    const auto bit = static_cast<std::uint8_t>(who);
    const std::uint8_t before = m_watchers;
    m_watchers = static_cast<std::uint8_t>(watched ? before | bit : before & ~bit);
    if (before == 0 && m_watchers != 0) {
      m_current = false;
      if (!m_failed) {
        listen();
      }
      refresh();
    } else if (before != 0 && m_watchers == 0 && !m_failed) {
      m_client.setModelListener({});
    }
  }

  [[nodiscard]] State state() const noexcept { return m_state; }
  // The list was answered since it was last watched: what it says holds now.
  [[nodiscard]] bool current() const noexcept { return m_current; }
  [[nodiscard]] const std::vector<Model>& models() const noexcept { return m_models; }
  [[nodiscard]] const std::map<std::string, ModelFailure>& failures() const noexcept { return m_failures; }
  [[nodiscard]] const Model* find(const std::string& name) const {
    const auto found = std::ranges::find(m_models, name, &Model::name);
    return found == m_models.end() ? nullptr : &*found;
  }

  void download(const std::string& name) {
    m_failures.erase(name);
    m_client.download(name, [this, name, alive = std::weak_ptr(m_alive)](std::optional<typename Client::Error> error) {
      if (alive.expired() || !error.has_value()) {
        return;
      }
      m_failures[name] = ModelFailure::Failed;
      m_changed();
    });
    m_changed();
  }

  void remove(const std::string& name) {
    m_failures.erase(name);
    m_client.remove(name, [this, alive = std::weak_ptr(m_alive)](std::optional<typename Client::Error> /*error*/) {
      // The list tells what is left, whether the removal worked or not.
      if (!alive.expired()) {
        refresh();
      }
    });
  }

  // Asks for the list again.
  void refresh() {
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
      m_current = true;
      m_changed();
    });
  }

private:
  void listen() {
    m_client.setModelListener(
        [this](const std::string& name, const std::string& state, std::uint64_t loaded, const std::string& reason) {
          modelChanged(name, state, loaded, reason);
        }
    );
  }

  void modelChanged(const std::string& name, const std::string& wire, std::uint64_t loaded, const std::string& reason) {
    if (name.empty()) {
      // The service left, maybe only for being idle: asking again would start it again. A download ended with it.
      bool ended = false;
      for (auto& model : m_models) {
        if (model.state == ModelState::Loading) {
          model.state = ModelState::Absent;
          model.loaded = 0;
          m_failures[model.name] = ModelFailure::Failed;
          ended = true;
        }
      }
      if (ended) {
        m_changed();
      }
      return;
    }
    const ModelState state = modelStateFromWire(wire);
    // Kept also for a list not asked for yet: a page opened after the failure says why.
    if (!reason.empty()) {
      m_failures[name] = modelFailureFromWire(reason);
    } else if (state == ModelState::Loading) {
      m_failures.erase(name);
    }
    if (const auto found = std::ranges::find(m_models, name, &Model::name); found != m_models.end()) {
      const bool moved = found->state != state;
      const int before = modelPercent(*found);
      found->state = state;
      found->loaded = loaded;
      if (moved || !reason.empty() || modelPercent(*found) != before) {
        m_changed();
      }
    }
    if (!reason.empty() && m_failed) {
      m_failed(name, modelFailureFromWire(reason));
    }
  }

  Client& m_client;
  std::function<void()> m_changed;
  // Set by follow(); then the listener stays.
  std::function<void(const std::string& name, ModelFailure failure)> m_failed;
  State m_state = State::Unknown;
  std::vector<Model> m_models;
  std::map<std::string, ModelFailure> m_failures;
  std::uint8_t m_watchers = 0;
  bool m_current = false;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
