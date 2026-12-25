#pragma once

#include "dbus/andromeda/speech_client.h"

#include <string>
#include <utility>
#include <vector>

// A speech service the test answers by hand: it keeps each Speak and Listen until the test replies.
struct FakeSpeechClient : SpeechClient {
  struct Call {
    std::string text;
    std::string voice;
    double rate = 0.0;
    std::string source;
    std::string language;
    Session session;
    Started started;
  };

  std::vector<Call> speaks;
  std::vector<Call> listens;
  std::vector<std::string> sent;
  std::uint32_t nextId = 1;

  std::uint32_t accept(Call& call) {
    const std::uint32_t id = nextId++;
    call.started(id);
    return id;
  }
  static void refuse(Call& call, Error error) { call.started(std::unexpected(error)); }

  [[nodiscard]] std::size_t count(const std::string& request) const {
    std::size_t n = 0;
    for (const std::string& s : sent) {
      n += s == request ? 1U : 0U;
    }
    return n;
  }

  void speak(std::string text, const std::string& voice, double rate, Session session, Started started) override {
    speaks.push_back(
        {.text = std::move(text), .voice = voice, .rate = rate, .source = {}, .language = {},
         .session = std::move(session), .started = std::move(started)}
    );
  }
  void listen(const std::string& source, const std::string& language, Session session, Started started) override {
    listens.push_back(
        {.text = {}, .voice = {}, .source = source, .language = language, .session = std::move(session),
         .started = std::move(started)}
    );
  }
  void pause(std::uint32_t id) override { sent.push_back("pause " + std::to_string(id)); }
  void resume(std::uint32_t id) override { sent.push_back("resume " + std::to_string(id)); }
  void skip(std::uint32_t id, std::int32_t sentences) override {
    sent.push_back("skip " + std::to_string(id) + " " + std::to_string(sentences));
  }
  void setRate(std::uint32_t id, double /*rate*/) override { sent.push_back("rate " + std::to_string(id)); }
  void stop(std::uint32_t id) override { sent.push_back("stop " + std::to_string(id)); }
  // Empty: the service is not there.
  std::optional<std::vector<Model>> listed;
  std::size_t asked = 0;
  std::optional<Error> downloadError;
  ModelChanged modelListener;

  void models(Models done) override {
    ++asked;
    if (listed.has_value()) {
      done(*listed);
    } else {
      done(std::unexpected(Error::Unavailable));
    }
  }
  void download(const std::string& name, std::function<void(std::optional<Error>)> done) override {
    sent.push_back("download " + name);
    done(downloadError);
  }
  void remove(const std::string& name, std::function<void(std::optional<Error>)> done) override {
    sent.push_back("remove " + name);
    done(std::nullopt);
  }
  void setModelListener(ModelChanged listener) override { modelListener = std::move(listener); }
};
