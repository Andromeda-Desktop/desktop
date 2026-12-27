#pragma once

#include "dbus/model_state.h"

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// What the desktop asks of org.andromeda.Speech1 (system/data/org.andromeda.Speech1.xml).
class SpeechClient {
public:
  // Unavailable: the service is not installed, cannot start, or died.
  enum class Error : std::uint8_t { Unavailable, NoModel, TooLong, NoSource, Failed };
  enum class EndReason : std::uint8_t { Done, Stopped, Replaced, NoSource, Failed, Unavailable };

  // The signals of one Speak or Listen. `ended` is the last one; offsets are bytes of the text that was sent.
  struct Session {
    std::function<void(std::uint32_t start, std::uint32_t end)> sentence;
    std::function<void(std::uint32_t start, std::uint32_t end)> word;
    std::function<void(const std::string& text, bool final)> heard;
    std::function<void(double level)> level;
    std::function<void(EndReason)> ended;
  };
  using Started = std::function<void(std::expected<std::uint32_t, Error>)>;

  struct Model {
    std::string name;
    std::string kind; // "voice" or "listen"
    std::vector<std::string> languages; // tags like "en"
    std::string title;
    std::string licence;
    std::string author; // whom the licence asks to credit
    std::uint64_t size = 0;
    ModelState state = ModelState::Absent;
    std::uint64_t loaded = 0;
    bool operator==(const Model&) const = default;
  };
  using Models = std::function<void(std::expected<std::vector<Model>, Error>)>;
  // `failure`: why a download ended without the model. An empty name: the service went away.
  using ModelChanged = std::function<
      void(const std::string& name, ModelState state, std::uint64_t loaded, std::optional<ModelFailure> failure)>;

  virtual ~SpeechClient() = default;

  virtual void speak(std::string text, const std::string& voice, double rate, Session session, Started started) = 0;
  virtual void listen(const std::string& source, const std::string& language, Session session, Started started) = 0;
  virtual void pause(std::uint32_t id) = 0;
  virtual void resume(std::uint32_t id) = 0;
  virtual void skip(std::uint32_t id, std::int32_t sentences) = 0;
  virtual void setRate(std::uint32_t id, double rate) = 0;
  // Ends the session: none of its callbacks run afterwards.
  virtual void stop(std::uint32_t id) = 0;

  virtual void models(Models done) = 0;
  virtual void download(const std::string& name, std::function<void(std::optional<Error>)> done) = 0;
  virtual void remove(const std::string& name, std::function<void(std::optional<Error>)> done) = 0;
  // Empty: the model signals are not followed.
  virtual void setModelListener(ModelChanged listener) = 0;
};
