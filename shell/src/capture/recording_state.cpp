#include "capture/recording_state.h"

#include <algorithm>
#include <utility>

namespace recording {
  namespace {

    template <class... F> struct Overload : F... {
      using F::operator()...;
    };

    std::optional<Id> idOf(const Phase& phase) {
      return std::visit(
          []<class P>(const P& p) -> std::optional<Id> {
            if constexpr (requires { p.id; }) {
              return p.id;
            } else {
              return std::nullopt;
            }
          },
          phase
      );
    }

    class Step {
    public:
      explicit Step(State state) : m_state(std::move(state)) {}

      Transition take() { return {.state = std::move(m_state), .effects = std::move(m_effects)}; }

      void on(const Start& e) {
        if (!std::holds_alternative<Idle>(m_state.phase)) {
          return;
        }
        const Id id = ++m_state.lastId;
        m_state.phase = Starting{.id = id, .options = e.options};
        effect(StartPipeline{.id = id, .source = e.source, .options = e.options});
      }

      void on(const Pause& e) {
        if (const auto* running = std::get_if<Running>(&m_state.phase)) {
          // A clock read just before the first picture cannot shorten the video.
          const Time at = std::max(e.at, running->since);
          effect(PausePipeline{.id = running->id, .at = at});
          m_state.phase =
              Paused{.id = running->id, .options = running->options, .recorded = recordedLength(m_state.phase, at)};
        }
      }

      void on(const Resume& e) {
        if (const auto* paused = std::get_if<Paused>(&m_state.phase)) {
          effect(ResumePipeline{.id = paused->id, .at = e.at});
          m_state.phase =
              Running{.id = paused->id, .options = paused->options, .recorded = paused->recorded, .since = e.at};
        }
      }

      void on(const SetSound& e) {
        std::visit(
            Overload{
                [](Idle&) {},
                // The pipeline hears of it when it runs.
                [&](Starting& p) { p.options.sound = e.sound; },
                [&](auto& p) {
                  if (p.options.sound != e.sound) {
                    p.options.sound = e.sound;
                    effect(ApplySound{.id = p.id, .sound = e.sound});
                  }
                },
            },
            m_state.phase
        );
      }

      void on(const Stop& e) { end(Ending::Stopped, e.at); }
      void on(const ScreenLocked& e) { end(Ending::Locked, e.at); }
      void on(const DiskLow& e) { end(Ending::DiskFull, e.at); }
      void on(const ShellQuits& e) {
        end(Ending::ShellQuit, e.at);
        for (const Exporting& running : m_state.exports) {
          effect(StopExport{running.id});
        }
        m_state.exports.clear();
      }

      void on(const Export& e) {
        if (e.range.from < Time::zero() || e.range.to <= e.range.from) {
          return;
        }
        const Id id = ++m_state.lastId;
        m_state.exports.push_back({id});
        effect(StartExport{.id = id, .file = e.file, .range = e.range, .format = e.format});
      }

      void on(const Started& e) {
        if (const auto* starting = std::get_if<Starting>(&m_state.phase); starting != nullptr && starting->id == e.id) {
          // Always sent: the sound may have been switched since the pipeline was built.
          effect(ApplySound{.id = e.id, .sound = starting->options.sound});
          m_state.phase = Running{.id = e.id, .options = starting->options, .recorded = Time::zero(), .since = e.at};
        }
      }

      void on(const StartFailed& e) {
        if (const auto* starting = std::get_if<Starting>(&m_state.phase); starting != nullptr && starting->id == e.id) {
          m_state.phase = Idle{};
          effect(DropPipeline{.id = e.id, .keepFile = false});
          tell(Failed{.id = e.id, .reason = e.reason});
        }
      }

      void on(const SourceGone& e) {
        if (idOf(m_state.phase) == e.id) {
          end(e.ending, e.at);
        }
      }

      void on(const FileEnded& e) {
        if (const auto done = takeFinishing(e.id)) {
          saved(*done, e.file);
        } else if (idOf(m_state.phase) == e.id) {
          // The source ended by itself, and nothing asked it to.
          broke({.id = e.id, .file = e.file, .reason = "the source ended", .plays = true, .at = e.at});
        }
      }

      void on(const PipelineBroke& e) {
        if (const auto done = takeFinishing(e.id)) {
          effect(DropPipeline{.id = e.id, .keepFile = e.plays});
          if (e.plays) {
            saved(*done, e.file);
          } else {
            tell(Failed{.id = e.id, .reason = e.reason.empty() ? "the recording could not be saved" : e.reason});
          }
        } else if (idOf(m_state.phase) == e.id) {
          broke(e);
        }
      }

      void on(const EndTooLate& e) {
        if (const auto done = takeFinishing(e.id)) {
          effect(DropPipeline{.id = e.id, .keepFile = true});
          saved(*done, e.file);
        }
      }

      void on(const SoundLost& e) {
        std::visit(
            [&]<class P>(P& p) {
              if constexpr (requires { p.options; }) {
                if (p.id != e.id) {
                  return;
                }
                const Sound before = p.options.sound;
                p.options.sound.microphone = before.microphone && !e.sound.microphone;
                p.options.sound.computer = before.computer && !e.sound.computer;
                // One that was switched off meanwhile is no news.
                if (p.options.sound != before) {
                  const Sound lost{
                      .microphone = before.microphone && e.sound.microphone,
                      .computer = before.computer && e.sound.computer,
                  };
                  effect(TellSoundLost{.id = e.id, .sound = lost, .reason = e.reason});
                }
              }
            },
            m_state.phase
        );
      }

      void on(const ExportCancelled& e) {
        if (takeExport(e.id)) {
          effect(StopExport{e.id});
        }
      }
      void on(const ExportDone& e) {
        if (takeExport(e.id)) {
          effect(TellExport{.id = e.id, .file = e.file, .reason = {}});
        }
      }
      void on(const ExportFailed& e) {
        if (takeExport(e.id)) {
          effect(TellExport{.id = e.id, .file = {}, .reason = e.reason});
        }
      }

    private:
      template <class E> void effect(E e) { m_effects.push_back(std::move(e)); }

      void tell(Outcome outcome) {
        m_state.last = outcome;
        effect(TellUser{std::move(outcome)});
      }

      // The running recording ends, and its file is saved whatever the reason.
      void end(Ending ending, Time at) {
        const std::optional<Id> id = idOf(m_state.phase);
        if (!id.has_value()) {
          return;
        }
        if (std::holds_alternative<Starting>(m_state.phase)) {
          m_state.phase = Idle{};
          effect(DropPipeline{.id = *id, .keepFile = false});
          // The user or the lock screen ended what had not begun. Anything else is news.
          switch (ending) {
          case Ending::Stopped:
          case Ending::Locked:
          case Ending::ShellQuit:
            break;
          case Ending::ScreenRemoved:
          case Ending::WindowClosed:
            tell(Failed{.id = *id, .reason = "the window or screen is gone", .ending = ending});
            break;
          case Ending::DiskFull:
            tell(Failed{.id = *id, .reason = "the disk is almost full", .ending = ending});
            break;
          case Ending::Broke:
            tell(Failed{.id = *id, .reason = "the recording ended before its first picture"});
            break;
          }
          return;
        }
        m_state.finishing.push_back({.id = *id, .ending = ending, .length = recordedLength(m_state.phase, at)});
        m_state.phase = Idle{};
        effect(EndFile{*id});
      }

      // The pipeline of the running recording is gone.
      void broke(const PipelineBroke& e) {
        const bool starting = std::holds_alternative<Starting>(m_state.phase);
        const Time length = recordedLength(m_state.phase, e.at);
        m_state.phase = Idle{};
        const bool keep = e.plays && !starting;
        effect(DropPipeline{.id = e.id, .keepFile = keep});
        if (keep) {
          tell(Saved{.id = e.id, .file = e.file, .length = length, .ending = Ending::Broke, .reason = e.reason});
        } else {
          tell(
              Failed{
                  .id = e.id,
                  .reason = e.reason.empty()
                      ? (starting ? "the recording ended before its first picture" : "the recording failed")
                      : e.reason,
              }
          );
        }
      }

      void saved(const Finishing& done, const std::string& file) {
        tell(Saved{.id = done.id, .file = file, .length = done.length, .ending = done.ending, .reason = {}});
        if (done.ending == Ending::Stopped) {
          effect(OfferTrim{.id = done.id, .file = file, .length = done.length});
        }
      }

      std::optional<Finishing> takeFinishing(Id id) {
        const auto it = std::ranges::find(m_state.finishing, id, &Finishing::id);
        if (it == m_state.finishing.end()) {
          return std::nullopt;
        }
        const Finishing done = *it;
        m_state.finishing.erase(it);
        return done;
      }

      bool takeExport(Id id) {
        return std::erase_if(m_state.exports, [id](const Exporting& running) { return running.id == id; }) > 0;
      }

      State m_state;
      std::vector<Effect> m_effects;
    };

  } // namespace

  Transition transition(State state, const Event& event) {
    Step step(std::move(state));
    std::visit([&](const auto& e) { step.on(e); }, event);
    return step.take();
  }

  Time recordedLength(const Phase& phase, Time now) {
    return std::visit(
        Overload{
            [&](const Running& p) { return p.recorded + std::max(now - p.since, Time::zero()); },
            [](const Paused& p) { return p.recorded; },
            [](const auto&) { return Time::zero(); },
        },
        phase
    );
  }

} // namespace recording
