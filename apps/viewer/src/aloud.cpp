#include "aloud.h"

#include <algorithm>
#include <array>
#include <utility>

namespace viewer {

  namespace {
    constexpr std::size_t kFirst = 1200;  // bytes that are enough to begin with
    constexpr std::size_t kThen = 12000;  // and for each piece after that
    constexpr std::size_t kKept = 24;     // pages whose words are kept
    constexpr std::size_t kUnread = 5;    // pages in a language without a voice: then it says so

    bool usable(const SpeechClient::Model& model) { return model.state == ModelState::Ready || model.state == ModelState::Included; }
  } // namespace

  Aloud::Aloud(Host host) : m_host(std::move(host)) {}

  Aloud::~Aloud() {
    m_alive.reset();
    if (m_id != 0) {
      m_host.speech->stop(m_id);
    }
    if (m_state == State::Loading) {
      m_host.speech->setModelListener({});
    }
  }

  void Aloud::enter(State state) {
    if (std::exchange(m_state, state) == State::Loading && state != State::Loading) {
      m_host.speech->setModelListener({});
    }
    m_host.changed();
  }

  void Aloud::halt(Why why) {
    quiet();
    m_why = why;
    enter(State::Silent);
    m_host.moved();
  }

  void Aloud::quiet() {
    ++m_run;
    if (const std::uint32_t id = std::exchange(m_id, 0); id != 0) {
      m_host.speech->stop(id);
    }
  }

  void Aloud::stop() {
    if (m_state == State::Off) {
      return;
    }
    quiet();
    m_piece.reset();
    m_after.reset();
    m_before.clear();
    m_texts.clear();
    m_pictures.clear();
    m_wanted.reset();
    m_told.clear();
    m_sentence = m_word = {};
    enter(State::Off);
    m_host.moved();
  }

  std::span<const spoken::Word> Aloud::sentence() const {
    return m_piece && m_sentence.second > 0 ? m_piece->said.between(m_sentence.first, m_sentence.second) : std::span<const spoken::Word>{};
  }

  std::span<const spoken::Word> Aloud::word() const {
    return m_piece && m_word.second > 0 ? m_piece->said.between(m_word.first, m_word.second) : std::span<const spoken::Word>{};
  }

  void Aloud::askVoices(std::function<void()> then) {
    m_host.speech->models([this, then = std::move(then), run = m_run, alive = std::weak_ptr<bool>(m_alive)](
                              std::expected<std::vector<SpeechClient::Model>, SpeechClient::Error> models) {
      if (alive.expired() || run != m_run) {
        return;
      }
      if (!models.has_value()) {
        halt(Why::NoSpeech);
        return;
      }
      m_voices = std::move(*models);
      std::erase_if(m_voices, [](const SpeechClient::Model& model) { return model.kind != "voice"; });
      then();
    });
  }

  const SpeechClient::Model* Aloud::voiceFor(const std::string& language, bool ready) const {
    const auto speaks = [&](std::string_view tag) -> const SpeechClient::Model* {
      const auto found = std::ranges::find_if(m_voices, [&](const SpeechClient::Model& model) {
        return usable(model) == ready && std::ranges::any_of(model.languages, [&](const std::string& of) {
                 return of == tag || (of.starts_with(tag) && of.size() > tag.size() && of[tag.size()] == '-');
               });
      });
      return found != m_voices.end() ? &*found : nullptr;
    };
    if (const SpeechClient::Model* model = speaks(language)) {
      return model;
    }
    // They read the same letters.
    return language == "ne" ? speaks("hi") : language == "hi" ? speaks("ne") : nullptr;
  }

  void Aloud::start(std::size_t page, Find find) {
    stop();
    if (m_host.speech == nullptr) {
      return;
    }
    enter(State::Starting);
    askVoices([this, page, find = std::move(find)] {
      m_host.read(page, [this, page, find, run = m_run, alive = std::weak_ptr<bool>(m_alive)](std::optional<spoken::Texts> texts, bool picture) {
        if (alive.expired() || run != m_run) {
          return;
        }
        Cursor from{.page = page};
        if (texts) {
          if (const auto place = find ? find(*texts) : std::nullopt) {
            from.text = place->text;
            from.at = spoken::sentenceStart((*texts)[place->text].text, place->at);
          } else if (find) {
            from.text = texts->size(); // all of it stands above
          }
          m_pictures[page] = picture;
          m_texts[page] = std::move(*texts);
        }
        begin(from, false);
      });
    });
  }

  void Aloud::begin(Cursor from, bool fromItsEnd) {
    m_after.reset();
    const auto piece = std::make_shared<Piece>();
    piece->from = from;
    m_waiting = from;
    make(piece, from, m_piece || fromItsEnd ? kThen : kFirst, m_run, [this, fromItsEnd](std::optional<Piece> made) {
      if (!made) {
        return; // it says why itself
      }
      m_piece = std::make_shared<Piece>(std::move(*made));
      speak(fromItsEnd ? spoken::sentenceStart(m_piece->said.text, m_piece->said.text.size()) : 0);
    });
  }

  void Aloud::make(std::shared_ptr<Piece> piece, Cursor at, std::size_t enough, std::uint64_t run, Made done) {
    const bool ahead = m_id != 0; // for later: what is in its way is told when it is reached
    while (at.page < m_host.pages()) {
      const auto known = m_texts.find(at.page);
      if (known == m_texts.end()) {
        m_host.read(at.page, [this, piece, at, enough, run, done, alive = std::weak_ptr<bool>(m_alive)](std::optional<spoken::Texts> texts, bool picture) {
          if (alive.expired() || run != m_run) {
            return;
          }
          if (m_texts.size() >= kKept) {
            m_texts.erase(m_texts.begin()->first < at.page ? m_texts.begin() : std::prev(m_texts.end()));
          }
          m_texts[at.page] = texts.value_or(spoken::Texts{});
          m_pictures[at.page] = picture;
          make(piece, at, enough, run, done);
        });
        return;
      }
      if (known->second.empty() && m_pictures[at.page]) {
        // Read off its picture when it is its turn, since it has to be in view for that.
        if (!piece->said.text.empty() || ahead) {
          break;
        }
        m_pictures[at.page] = false;
        m_host.scan(at.page, [this, piece, at, enough, run, done, alive = std::weak_ptr<bool>(m_alive)](std::optional<spoken::Texts> texts) {
          if (alive.expired() || run != m_run) {
            return;
          }
          if (texts) {
            m_texts[at.page] = std::move(*texts);
          }
          make(piece, at, enough, run, done);
        });
        return;
      }
      bool full = false;
      bool passed = false;
      for (; at.text < known->second.size(); ++at.text, at.at = 0) {
        const spoken::Text& text = known->second[at.text];
        const std::string language = spoken::language(text.text);
        const SpeechClient::Model* voice = language.empty() ? nullptr : voiceFor(language, true);
        if (!language.empty() && voice == nullptr) {
          piece->passed = language;
          if (!m_piece && piece->said.text.empty() && voiceFor(language, false) != nullptr) {
            offer(language, at);
            return;
          }
          passed = true;
          continue;
        }
        // One that speaks many is told which.
        const std::string name = voice == nullptr ? std::string{} : voice->languages.size() > 1 ? voice->name + ":" + language : voice->name;
        if (piece->voice.empty()) {
          piece->voice = name;
        }
        const bool begins = text.after == spoken::After::Break && at.at == 0;
        if ((voice != nullptr && piece->voice != name) || (begins && piece->said.text.size() >= enough)
            || (!piece->said.text.empty() && piece->said.text.size() + text.text.size() > 2 * spoken::kLongest)) {
          full = true;
          break;
        }
        if (piece->said.text.empty()) {
          piece->from = at;
        }
        spoken::Text part = text;
        if (at.at > 0) {
          part.text.erase(0, at.at);
          std::erase_if(part.words, [&](const spoken::Word& word) { return word.end <= at.at; });
          for (spoken::Word& word : part.words) {
            word.start = std::max(word.start, at.at) - at.at;
            word.end -= at.at;
          }
        }
        piece->said.add(part, at.text == 0 && spoken::goesOn(piece->said.text, part.text));
      }
      if (full) {
        break;
      }
      piece->unread = passed && piece->said.text.empty() ? piece->unread + 1 : 0;
      ++at.page;
      at.text = at.at = 0;
      if (piece->unread >= kUnread) {
        break;
      }
    }
    piece->next = at;
    piece->last = at.page >= m_host.pages();
    if (piece->voice.empty() && piece->said.text.find_first_of("0123456789") != std::string::npos) {
      // Only numbers: any voice can say them.
      const auto any = std::ranges::find_if(m_voices, usable);
      piece->voice = any != m_voices.end() ? any->name : "";
    }
    if (!piece->said.text.empty() && !piece->voice.empty()) {
      done(std::move(*piece));
      return;
    }
    if (ahead) {
      // Asked again when the voice gets there: then it tells what is in its way.
      done(std::nullopt);
      return;
    }
    if (piece->passed.empty() || (m_piece && m_told.contains(piece->passed) && piece->last)) {
      if (m_piece) {
        stop(); // the document is read
      } else {
        halt(Why::NoText);
      }
      return;
    }
    if (voiceFor(piece->passed, false) != nullptr) {
      offer(piece->passed, m_waiting);
      return;
    }
    m_language = piece->passed;
    halt(Why::NoVoice);
  }

  void Aloud::offer(const std::string& language, Cursor from) {
    quiet();
    m_language = language;
    m_wanted = *voiceFor(language, false);
    m_loaded = m_wanted->loaded;
    m_waiting = from;
    enter(State::Offer);
    m_host.moved();
  }

  void Aloud::speak(std::size_t from) {
    quiet();
    m_offset = std::min(from, m_piece->said.text.size());
    m_sentence = {m_offset, m_offset};
    m_word = {};
    enter(m_state == State::Paused ? State::Paused : State::Starting);
    if (!m_piece->passed.empty() && m_told.insert(m_piece->passed).second) {
      m_host.passed(m_piece->passed);
    }
    const std::weak_ptr<bool> alive = m_alive;
    const auto during = [this, alive, run = m_run](std::pair<std::size_t, std::size_t>& what, std::uint32_t start, std::uint32_t end) {
      if (alive.expired() || run != m_run || !m_piece) {
        return;
      }
      what = {m_offset + start, m_offset + end};
      if (&what == &m_sentence) {
        m_word = {};
      }
      m_host.moved();
    };
    SpeechClient::Session session{
        .sentence = [this, alive, during](std::uint32_t start, std::uint32_t end) {
          if (!alive.expired()) {
            during(m_sentence, start, end);
          }
        },
        .word = [this, alive, during](std::uint32_t start, std::uint32_t end) {
          if (!alive.expired()) {
            during(m_word, start, end);
          }
        },
        .heard = {},
        .level = {},
        .ended = [this, alive, run = m_run](SpeechClient::EndReason reason) {
          if (!alive.expired() && run == m_run) {
            m_id = 0;
            ended(reason);
          }
        },
    };
    m_host.speech->speak(m_piece->said.text.substr(m_offset), m_piece->voice, m_host.rate(), std::move(session),
                         [this, alive, run = m_run, speech = m_host.speech](std::expected<std::uint32_t, SpeechClient::Error> id) {
                           if (alive.expired() || run != m_run) {
                             if (id.has_value()) {
                               speech->stop(*id);
                             }
                             return;
                           }
                           if (!id.has_value()) {
                             halt(id.error() == SpeechClient::Error::Unavailable ? Why::NoSpeech : Why::Failed);
                             return;
                           }
                           m_id = *id;
                           if (m_state == State::Paused) { // pressed before the voice was there
                             speech->pause(m_id);
                           } else {
                             enter(State::Speaking);
                           }
                           prepare();
                         });
  }

  void Aloud::prepare() {
    if (m_after || m_piece->last) {
      return;
    }
    const auto piece = std::make_shared<Piece>();
    piece->from = m_piece->next;
    make(piece, m_piece->next, kThen, m_run, [this](std::optional<Piece> made) {
      if (made) {
        m_after = std::make_shared<Piece>(std::move(*made));
      }
    });
  }

  void Aloud::ended(SpeechClient::EndReason reason) {
    switch (reason) {
    case SpeechClient::EndReason::Done:
      if (m_piece->last) {
        stop();
        return;
      }
      m_before.push_back(m_piece->from);
      if (m_after) {
        m_piece = std::exchange(m_after, nullptr);
        speak(0);
      } else {
        ++m_run;
        begin(m_piece->next, false);
      }
      return;
    case SpeechClient::EndReason::Replaced:
    case SpeechClient::EndReason::Stopped:
      // Something else is read aloud now: this waits where it was.
      ++m_run;
      enter(State::Paused);
      return;
    case SpeechClient::EndReason::Unavailable: halt(Why::NoSpeech); return;
    case SpeechClient::EndReason::NoSource:
    case SpeechClient::EndReason::Failed: halt(Why::Failed); return;
    }
  }

  void Aloud::togglePause() {
    if (m_state == State::Paused) {
      if (m_id == 0) {
        if (m_piece) {
          enter(State::Starting);
          speak(m_sentence.first);
        }
        return;
      }
      m_host.speech->resume(m_id);
      enter(State::Speaking);
    } else if (m_state == State::Speaking || (m_state == State::Starting && m_piece)) {
      if (m_id != 0) {
        m_host.speech->pause(m_id);
      }
      enter(State::Paused);
    }
  }

  void Aloud::skip(int sentences) {
    if (!m_piece || !speaks()) {
      return;
    }
    const std::string& text = m_piece->said.text;
    if (m_id != 0 && (sentences > 0 || m_sentence.first > m_offset)) {
      m_host.speech->skip(m_id, sentences);
      if (m_state == State::Paused) {
        m_host.speech->resume(m_id);
        enter(State::Speaking);
      }
      return;
    }
    enter(State::Starting);
    if (sentences > 0) {
      speak(m_sentence.second);
    } else if (m_sentence.first > 0) {
      speak(spoken::sentenceStart(text, m_sentence.first - 1));
    } else if (!m_before.empty()) {
      const Cursor from = m_before.back();
      m_before.pop_back();
      quiet();
      begin(from, true);
    } else {
      speak(0);
    }
  }

  void Aloud::rateChanged() {
    if (m_id != 0) {
      m_host.speech->setRate(m_id, m_host.rate());
    }
  }

  std::string Aloud::credit() const {
    std::string all;
    for (const std::string& part : m_wanted ? std::vector{m_wanted->title, m_wanted->author, m_wanted->licence} : std::vector<std::string>{}) {
      all += part.empty() || all.empty() ? part : " · " + part;
    }
    return all;
  }

  void Aloud::download() {
    if (m_state != State::Offer || !m_wanted) {
      return;
    }
    const std::string name = m_wanted->name;
    m_loaded = 0;
    enter(State::Loading);
    const std::weak_ptr<bool> alive = m_alive;
    m_host.speech->setModelListener([this, alive, name, run = m_run](const std::string& of, ModelState state, std::uint64_t loaded, std::optional<ModelFailure> failure) {
      if (alive.expired() || run != m_run || m_state != State::Loading || (of != name && !of.empty())) {
        return;
      }
      if (of.empty() || failure || state == ModelState::Broken) {
        enter(State::Offer);
        m_host.failed();
      } else if (state == ModelState::Ready) {
        // It goes on by itself where it wanted to begin.
        enter(State::Starting);
        askVoices([this] { begin(m_waiting, false); });
      } else {
        m_loaded = loaded;
        m_host.changed();
      }
    });
    m_host.speech->download(name, [this, alive, run = m_run](std::optional<SpeechClient::Error> error) {
      if (!alive.expired() && run == m_run && error) {
        enter(State::Offer);
        m_host.failed();
      }
    });
  }

} // namespace viewer
