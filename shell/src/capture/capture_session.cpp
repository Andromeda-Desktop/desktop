#include "capture/capture_session.h"

#include <algorithm>
#include <concepts>
#include <optional>
#include <utility>

namespace capture_session {

  namespace {

    template <class... F> struct Overload : F... {
      using F::operator()...;
    };

    // Each visit names the states that it takes, so a new state does not compile until every event decides about it.
    template <class T, class... Ts>
    concept AnyOf = (std::same_as<T, Ts> || ...);

    using Effects = std::vector<Effect>;

    Phase phaseOf(const Rest& rest) {
      return std::visit([](const auto& state) -> Phase { return state; }, rest);
    }

    Recording* recordingIn(Phase& phase) {
      return std::visit(
          Overload{
              [](Idle&) -> Recording* { return nullptr; },
              [](Recording& recording) -> Recording* { return &recording; },
              [](AnyOf<Stilling, Selecting, Reading, Delivering> auto& state) -> Recording* {
                return std::get_if<Recording>(&state.rest);
              },
          },
          phase
      );
    }

    void removeRecording(Phase& phase) {
      std::visit(
          Overload{
              [](Idle&) {},
              [&](Recording&) { phase = Idle{}; },
              [](AnyOf<Stilling, Selecting, Reading, Delivering> auto& state) { state.rest = Idle{}; },
          },
          phase
      );
    }

    void startStill(State& state, const Print& event, const Rest& rest, Effects& effects) {
      const SessionId session = ++state.lastSession;
      state.phase = Stilling{.session = session, .kind = event.kind, .outputs = event.outputs, .rest = rest};
      effects.emplace_back(AskStill{session});
    }

    void startRecording(State& state, SessionId session, const RecordStart& event, Effects& effects) {
      state.phase = Recording{.session = session, .stage = RecorderStage::Running};
      effects.emplace_back(StartRecording{.session = session, .target = event.target});
    }

    // Ends the session that waits for its still or for its selection, only the one named when `only` is set.
    std::optional<SessionId> endUnpicked(State& state, std::optional<SessionId> only, Effects& effects) {
      const Phase phase = state.phase;
      const auto named = [&](SessionId session) { return !only || *only == session; };
      return std::visit(
          Overload{
              [&](const Stilling& stilling) -> std::optional<SessionId> {
                if (!named(stilling.session)) {
                  return std::nullopt;
                }
                effects.emplace_back(ReleaseStill{stilling.session});
                state.phase = phaseOf(stilling.rest);
                return stilling.session;
              },
              [&](const Selecting& selecting) -> std::optional<SessionId> {
                if (!named(selecting.session)) {
                  return std::nullopt;
                }
                effects.emplace_back(CloseOverlay{selecting.session});
                effects.emplace_back(ReleaseStill{selecting.session});
                state.phase = phaseOf(selecting.rest);
                return selecting.session;
              },
              [](const AnyOf<Idle, Reading, Delivering, Recording> auto&) -> std::optional<SessionId> {
                return std::nullopt;
              },
          },
          phase
      );
    }

    bool pending(const CopyLeg& copy) {
      return std::visit(
          Overload{
              [](const Offering&) { return true; },
              [](const AnyOf<CopyNotWanted, Offered, CopyFailed> auto&) { return false; },
          },
          copy
      );
    }

    bool pending(const FileLeg& file) {
      return std::visit(
          Overload{
              [](const AnyOf<Encoding, Writing> auto&) { return true; },
              [](const AnyOf<FileDone, WriteFailed> auto&) { return false; },
          },
          file
      );
    }

    // True when both legs are over; what failed is told then, in one message.
    bool settle(const Delivery& delivery, Effects& effects) {
      if (pending(delivery.copy) || pending(delivery.file)) {
        return false;
      }
      const auto* copyFailed = std::get_if<CopyFailed>(&delivery.copy);
      const auto* writeFailed = std::get_if<WriteFailed>(&delivery.file);
      if (copyFailed == nullptr && writeFailed == nullptr) {
        return true;
      }
      Failure failure = Failure::NotCopied;
      if (writeFailed != nullptr) {
        failure = std::holds_alternative<Offered>(delivery.copy) ? Failure::NotSaved : Failure::NotDelivered;
      }
      effects.emplace_back(TellUser{
          .session = delivery.session,
          .failure = failure,
          .reason = copyFailed != nullptr ? copyFailed->reason : writeFailed->reason,
      });
      return true;
    }

    // Runs `apply` on the delivery of `session`, current or earlier, and drops it when `apply` says that it is over.
    template <class Apply> void onDelivery(State& state, SessionId session, const Apply& apply) {
      const auto earlier = std::ranges::find(state.earlier, session, &Delivery::session);
      if (earlier != state.earlier.end()) {
        if (apply(*earlier)) {
          state.earlier.erase(earlier);
        }
        return;
      }
      std::optional<Phase> next;
      std::visit(
          Overload{
              [&](Delivering& delivering) {
                if (delivering.delivery.session == session && apply(delivering.delivery)) {
                  next = phaseOf(delivering.rest);
                }
              },
              [](AnyOf<Idle, Stilling, Selecting, Reading, Recording> auto&) {},
          },
          state.phase
      );
      if (next) {
        state.phase = std::move(*next);
      }
    }

    void on(State& state, const Print& event, Effects& effects) {
      const Phase phase = state.phase;
      std::visit(
          Overload{
              [&](const Idle&) { startStill(state, event, Idle{}, effects); },
              [&](const Recording& recording) { startStill(state, event, recording, effects); },
              [&](const Delivering& delivering) {
                state.earlier.push_back(delivering.delivery);
                startStill(state, event, delivering.rest, effects);
              },
              [&](const Selecting& selecting) { effects.emplace_back(FocusOverlay{selecting.session}); },
              // One still at a time: the running session has its own on the way or in use.
              [](const AnyOf<Stilling, Reading> auto&) {},
          },
          phase
      );
    }

    void on(State& state, const RecordStart& event, Effects& effects) {
      const Phase phase = state.phase;
      std::visit(
          Overload{
              [&](const Idle&) { startRecording(state, ++state.lastSession, event, effects); },
              [&](const Delivering& delivering) {
                if (std::holds_alternative<Idle>(delivering.rest)) {
                  state.earlier.push_back(delivering.delivery);
                  startRecording(state, ++state.lastSession, event, effects);
                }
              },
              // The overlay's choice of video: the picture session goes on as the recording.
              [&](const Selecting& selecting) {
                if (std::holds_alternative<Idle>(selecting.rest)) {
                  effects.emplace_back(CloseOverlay{selecting.session});
                  effects.emplace_back(ReleaseStill{selecting.session});
                  startRecording(state, selecting.session, event, effects);
                }
              },
              [](const AnyOf<Stilling, Reading, Recording> auto&) {},
          },
          phase
      );
    }

    void on(State& state, const RecordStop&, Effects& effects) {
      Recording* recording = recordingIn(state.phase);
      if (recording != nullptr && recording->stage == RecorderStage::Running) {
        recording->stage = RecorderStage::Stopping;
        effects.emplace_back(StopRecording{recording->session});
      }
    }

    void on(State& state, const ScreenRemoved&, Effects& effects) {
      if (const auto session = endUnpicked(state, std::nullopt, effects)) {
        effects.emplace_back(TellUser{.session = *session, .failure = Failure::ScreenRemoved, .reason = {}});
      }
    }

    void on(State& state, const ScreenLocked&, Effects& effects) {
      if (const auto session = endUnpicked(state, std::nullopt, effects)) {
        effects.emplace_back(TellUser{.session = *session, .failure = Failure::ScreenLocked, .reason = {}});
      }
    }

    void on(State& state, const StillReady& event, Effects& effects) {
      const Phase phase = state.phase;
      const auto release = [&] { effects.emplace_back(ReleaseStill{event.session}); };
      std::visit(
          Overload{
              [&](const Stilling& stilling) {
                if (stilling.session != event.session) {
                  release();
                  return;
                }
                std::visit(
                    Overload{
                        [&](PickMode mode) {
                          state.phase = Selecting{
                              .session = stilling.session, .outputs = stilling.outputs, .rest = stilling.rest
                          };
                          effects.emplace_back(ShowOverlay{.session = stilling.session, .mode = mode});
                        },
                        [&](const Target& target) {
                          state.phase =
                              Reading{.session = stilling.session, .outputs = stilling.outputs, .rest = stilling.rest};
                          effects.emplace_back(ReadBack{.session = stilling.session, .target = target});
                        },
                    },
                    stilling.kind
                );
              },
              // A repeat for the still in use changes nothing; any other still has no owner.
              [&](const AnyOf<Selecting, Reading> auto& holder) {
                if (holder.session != event.session) {
                  release();
                }
              },
              [&](const AnyOf<Idle, Delivering, Recording> auto&) { release(); },
          },
          phase
      );
    }

    void on(State& state, const StillFailed& event, Effects& effects) {
      if (const auto session = endUnpicked(state, event.session, effects)) {
        effects.emplace_back(TellUser{.session = *session, .failure = Failure::Capture, .reason = event.reason});
      }
    }

    void on(State& state, const SelectionMade& event, Effects& effects) {
      const Phase phase = state.phase;
      std::visit(
          Overload{
              [&](const Selecting& selecting) {
                if (selecting.session != event.session) {
                  return;
                }
                state.phase =
                    Reading{.session = selecting.session, .outputs = selecting.outputs, .rest = selecting.rest};
                effects.emplace_back(CloseOverlay{selecting.session});
                effects.emplace_back(ReadBack{.session = selecting.session, .target = event.target});
              },
              [](const AnyOf<Idle, Stilling, Reading, Delivering, Recording> auto&) {},
          },
          phase
      );
    }

    void on(State& state, const Cancelled& event, Effects& effects) { endUnpicked(state, event.session, effects); }

    void on(State& state, const ReadBackDone& event, Effects& effects) {
      const Phase phase = state.phase;
      std::visit(
          Overload{
              [&](const Reading& reading) {
                if (reading.session != event.session) {
                  return;
                }
                effects.emplace_back(ReleaseStill{reading.session});
                CopyLeg copy = CopyNotWanted{};
                if (reading.outputs.clipboard) {
                  copy = Offering{};
                  effects.emplace_back(OfferClipboard{reading.session});
                }
                effects.emplace_back(StartEncode{reading.session});
                state.phase = Delivering{
                    .delivery =
                        {.session = reading.session,
                         .copy = std::move(copy),
                         .file = Encoding{.toFile = reading.outputs.file}},
                    .rest = reading.rest,
                };
              },
              [](const AnyOf<Idle, Stilling, Selecting, Delivering, Recording> auto&) {},
          },
          phase
      );
    }

    void on(State& state, const ReadBackFailed& event, Effects& effects) {
      const Phase phase = state.phase;
      std::visit(
          Overload{
              [&](const Reading& reading) {
                if (reading.session != event.session) {
                  return;
                }
                effects.emplace_back(ReleaseStill{reading.session});
                effects.emplace_back(
                    TellUser{.session = reading.session, .failure = Failure::Capture, .reason = event.reason}
                );
                state.phase = phaseOf(reading.rest);
              },
              [](const AnyOf<Idle, Stilling, Selecting, Delivering, Recording> auto&) {},
          },
          phase
      );
    }

    void on(State& state, const ClipboardOffered& event, Effects& effects) {
      onDelivery(state, event.session, [&](Delivery& delivery) {
        if (!pending(delivery.copy)) {
          return false;
        }
        delivery.copy = Offered{};
        return settle(delivery, effects);
      });
    }

    void on(State& state, const ClipboardFailed& event, Effects& effects) {
      onDelivery(state, event.session, [&](Delivery& delivery) {
        if (!pending(delivery.copy)) {
          return false;
        }
        delivery.copy = CopyFailed{event.reason};
        return settle(delivery, effects);
      });
    }

    void on(State& state, const EncodeDone& event, Effects& effects) {
      onDelivery(state, event.session, [&](Delivery& delivery) {
        const auto* encoding = std::get_if<Encoding>(&delivery.file);
        if (encoding == nullptr) {
          return false;
        }
        if (encoding->toFile) {
          delivery.file = Writing{};
          effects.emplace_back(WriteFile{delivery.session});
        } else {
          delivery.file = FileDone{};
        }
        return settle(delivery, effects);
      });
    }

    void on(State& state, const EncodeFailed& event, Effects& effects) {
      onDelivery(state, event.session, [&](Delivery& delivery) {
        if (!std::holds_alternative<Encoding>(delivery.file)) {
          return false;
        }
        if (std::holds_alternative<Offering>(delivery.copy) || std::holds_alternative<Offered>(delivery.copy)) {
          effects.emplace_back(EndOffer{delivery.session});
        }
        effects.emplace_back(
            TellUser{.session = delivery.session, .failure = Failure::Encode, .reason = event.reason}
        );
        return true;
      });
    }

    void on(State& state, const FileWritten& event, Effects& effects) {
      onDelivery(state, event.session, [&](Delivery& delivery) {
        if (!std::holds_alternative<Writing>(delivery.file)) {
          return false;
        }
        delivery.file = FileDone{};
        return settle(delivery, effects);
      });
    }

    void on(State& state, const FileFailed& event, Effects& effects) {
      onDelivery(state, event.session, [&](Delivery& delivery) {
        if (!std::holds_alternative<Writing>(delivery.file)) {
          return false;
        }
        delivery.file = WriteFailed{event.reason};
        return settle(delivery, effects);
      });
    }

    void on(State& state, const RecordFinished& event, Effects&) {
      const Recording* recording = recordingIn(state.phase);
      if (recording != nullptr && recording->session == event.session) {
        removeRecording(state.phase);
      }
    }

    void on(State& state, const RecordFailed& event, Effects& effects) {
      const Recording* recording = recordingIn(state.phase);
      if (recording != nullptr && recording->session == event.session) {
        removeRecording(state.phase);
        effects.emplace_back(TellUser{.session = event.session, .failure = Failure::Recording, .reason = event.reason});
      }
    }

  } // namespace

  Transition transition(State state, const Event& event) {
    Effects effects;
    std::visit([&](const auto& e) { on(state, e, effects); }, event);
    return {.state = std::move(state), .effects = std::move(effects)};
  }

} // namespace capture_session
