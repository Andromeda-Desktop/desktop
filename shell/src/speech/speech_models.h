#pragma once

#include "dbus/andromeda/speech_client.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

// The voices and languages the speech service knows, for the Settings pages. It asks only while a page shows them.
class SpeechModels {
public:
  enum class State : std::uint8_t { Unknown, Known, Unavailable };

  // `changed`: what a page shows changed. A download's progress counts in whole percent.
  SpeechModels(SpeechClient& client, std::function<void()> changed);
  ~SpeechModels();
  SpeechModels(const SpeechModels&) = delete;
  SpeechModels& operator=(const SpeechModels&) = delete;

  void setWatched(bool watched);
  [[nodiscard]] State state() const noexcept { return m_state; }
  [[nodiscard]] const std::vector<SpeechClient::Model>& models() const noexcept { return m_models; }
  // Why the last download of each model ended without it: "offline", "no-space", "checksum" or "failed".
  [[nodiscard]] const std::map<std::string, std::string>& failures() const noexcept { return m_failures; }
  [[nodiscard]] static int percent(const SpeechClient::Model& model) noexcept;

  void download(const std::string& name);
  void remove(const std::string& name);
  // Asks for the list again.
  void refresh();

private:
  void modelChanged(const std::string& name, const std::string& state, std::uint64_t loaded, const std::string& reason);
  [[nodiscard]] SpeechClient::Model* find(const std::string& name);

  SpeechClient& m_client;
  std::function<void()> m_changed;
  State m_state = State::Unknown;
  std::vector<SpeechClient::Model> m_models;
  std::map<std::string, std::string> m_failures;
  bool m_watched = false;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
