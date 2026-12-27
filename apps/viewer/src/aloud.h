#pragma once

#include "spoken_text.h"

#include "dbus/speech/speech_client.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace viewer {

  // Reads a document aloud from a place on, page after page, in the voice of the language each part is in. The text goes
  // to org.andromeda.Speech1 in pieces, each a few pages long, and the next one is ready before a piece ends.
  class Aloud {
  public:
    enum class State : std::uint8_t {
      Off,
      Starting, // the text is looked for, or the voice begins
      Speaking,
      Paused,
      Offer,   // the voice for this language can be downloaded
      Loading, // and it is
      Silent,  // it cannot go on: see why()
    };
    enum class Why : std::uint8_t {
      NoText,   // from here on there is nothing to say
      NoVoice,  // none speaks language()
      NoSpeech, // no speech service here
      Failed,
    };
    struct Host {
      SpeechClient* speech = nullptr;
      std::function<std::size_t()> pages;
      // What a page says: none when it is gone. `picture`: it is a scan without text.
      std::function<void(std::size_t page, std::function<void(std::optional<spoken::Texts>, bool picture)>)> read;
      // The words of a scan, once they are read off its picture; none when that cannot be done here.
      std::function<void(std::size_t page, std::function<void(std::optional<spoken::Texts>)>)> scan;
      std::function<void()> changed;          // the state, for the bar
      std::function<void()> moved;            // another sentence or word is spoken
      std::function<void(const std::string& language)> passed; // parts in it are left out, for want of a voice
      std::function<void()> failed; // the voice was not downloaded: it is offered again
      std::function<double()> rate;
    };
    explicit Aloud(Host host);
    ~Aloud();
    Aloud(const Aloud&) = delete;
    Aloud& operator=(const Aloud&) = delete;

    // From the place that `find` picks on the page, or from where the page begins.
    using Find = std::function<std::optional<spoken::Place>(const spoken::Texts&)>;
    void start(std::size_t page, Find find);
    void stop();
    void togglePause();
    void skip(int sentences); // -1: the start of this one, or the one before
    void rateChanged();
    void download();
    // The pages have other words now, or another order.
    void forgetPages() { m_texts.clear(); }

    [[nodiscard]] State state() const { return m_state; }
    [[nodiscard]] Why why() const { return m_why; }
    [[nodiscard]] bool speaks() const { return m_state == State::Speaking || m_state == State::Paused || m_state == State::Starting; }
    [[nodiscard]] const std::string& language() const { return m_language; } // of an Offer, Loading or Silent
    [[nodiscard]] std::uint64_t voiceSize() const { return m_wanted ? m_wanted->size : 0; }
    [[nodiscard]] std::string credit() const; // whom the licence of that voice asks to name
    [[nodiscard]] std::uint64_t voiceLoaded() const { return m_loaded; }
    // The words of the sentence and the word being spoken.
    [[nodiscard]] std::span<const spoken::Word> sentence() const;
    [[nodiscard]] std::span<const spoken::Word> word() const;

  private:
    struct Cursor {
      std::size_t page = 0;
      std::size_t text = 0;
      std::size_t at = 0;
    };
    struct Piece {
      spoken::Piece said;
      std::string voice;
      Cursor from;
      Cursor next;       // where the one after it begins
      bool last = false; // nothing follows
      std::string passed; // a language in it that has no voice
      std::size_t unread = 0; // pages passed over since the last word that can be said
    };
    using Made = std::function<void(std::optional<Piece>)>;

    void enter(State state);
    void halt(Why why);
    void askVoices(std::function<void()> then);
    [[nodiscard]] const SpeechClient::Model* voiceFor(const std::string& language, bool ready) const;
    // Puts a piece together from `from` on, page by page as they are read.
    void make(std::shared_ptr<Piece> piece, Cursor at, std::size_t enough, std::uint64_t run, Made done);
    void offer(const std::string& language, Cursor from);
    void begin(Cursor from, bool fromItsEnd);
    void speak(std::size_t from);
    void prepare(); // the piece after this one
    void ended(SpeechClient::EndReason reason);
    void quiet(); // no voice is heard, and no answer that is under way counts

    Host m_host;
    State m_state = State::Off;
    Why m_why = Why::NoText;
    std::vector<SpeechClient::Model> m_voices;
    std::optional<SpeechClient::Model> m_wanted;
    std::uint64_t m_loaded = 0;
    std::string m_language;
    std::set<std::string> m_told; // the languages that passed() told of
    std::map<std::size_t, spoken::Texts> m_texts;
    std::map<std::size_t, bool> m_pictures;

    std::shared_ptr<Piece> m_piece;
    std::shared_ptr<Piece> m_after;
    std::vector<Cursor> m_before; // where the pieces before this one began
    Cursor m_waiting;             // where it goes on once the voice is there
    std::uint32_t m_id = 0;       // of the service, 0: it does not speak
    std::size_t m_offset = 0;     // of the text it was given, in the piece
    std::pair<std::size_t, std::size_t> m_sentence;
    std::pair<std::size_t, std::size_t> m_word;
    std::uint64_t m_run = 0; // goes up with every start: an answer to an older one is dropped
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
