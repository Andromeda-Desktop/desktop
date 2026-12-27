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

    void startStill(State& state, const Print& event, Effects& effects) {
      const SessionId session = ++state.lastSession;
      state.phase = Stilling{.session = session, .kind = event.kind, .outputs = event.outputs};
      // First: nothing that the overlay asks of the compositor holds the still back.
      effects.emplace_back(AskStill{session});
      if (const auto* mode = std::get_if<PickMode>(&event.kind)) {
        effects.emplace_back(PrepareOverlay{.session = session, .mode = *mode});
      }
    }

    // The clipboard leg of a delivery that starts now; the offer comes before the encode.
    CopyLeg offer(State& state, SessionId session, const Outputs& outputs, Effects& effects) {
      if (!outputs.clipboard || session < state.clipboardSession) {
        return CopyNotWanted{};
      }
      state.clipboardSession = session;
      effects.emplace_back(OfferClipboard{session});
      return Offering{};
    }

    Delivery startDelivery(State& state, SessionId session, const Outputs& outputs, Effects& effects) {
      CopyLeg copy = offer(state, session, outputs, effects);
      effects.emplace_back(StartEncode{session});
      return {.session = session, .copy = std::move(copy), .file = Encoding{.toFile = outputs.file}};
    }

    // The picture of `session` is taken: it goes to the editor, or to the clipboard and the file.
    void deliverTaken(State& state, SessionId session, const Outputs& outputs, Effects& effects) {
      if (outputs.editor) {
        effects.emplace_back(OpenEditor{session});
        state.phase = Idle{};
        return;
      }
      state.phase = Delivering{.delivery = startDelivery(state, session, outputs, effects)};
    }

    // Ends a session that waits for its timer, as a cancel or a lock does.
    void endCountdown(State& state, std::optional<SessionId> only, Effects& effects) {
      const auto* counting = std::get_if<Counting>(&state.phase);
      if (counting != nullptr && (!only || *only == counting->session)) {
        effects.emplace_back(StopCountdown{counting->session});
        state.phase = Idle{};
      }
    }

    // Ends a session that grows its page, only the one named when `only` is set.
    std::optional<SessionId> endPage(State& state, std::optional<SessionId> only, Effects& effects) {
      const auto* growing = std::get_if<Growing>(&state.phase);
      if (growing == nullptr || (only && *only != growing->session)) {
        return std::nullopt;
      }
      const SessionId session = growing->session;
      effects.emplace_back(StopPage{session});
      state.phase = Idle{};
      return session;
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
                if (std::holds_alternative<PickMode>(stilling.kind)) {
                  effects.emplace_back(CloseOverlay{stilling.session});
                }
                effects.emplace_back(ReleaseStill{stilling.session});
                state.phase = Idle{};
                return stilling.session;
              },
              [&](const Selecting& selecting) -> std::optional<SessionId> {
                if (!named(selecting.session)) {
                  return std::nullopt;
                }
                effects.emplace_back(CloseOverlay{selecting.session});
                effects.emplace_back(ReleaseStill{selecting.session});
                state.phase = Idle{};
                return selecting.session;
              },
              [](const AnyOf<Idle, Counting, Reading, Growing, Delivering> auto&) -> std::optional<SessionId> {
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
      auto* delivering = std::get_if<Delivering>(&state.phase);
      if (delivering != nullptr && delivering->delivery.session == session && apply(delivering->delivery)) {
        state.phase = Idle{};
      }
    }

    void on(State& state, const Print& event, Effects& effects) {
      const Phase phase = state.phase;
      std::visit(
          Overload{
              [&](const Idle&) { startStill(state, event, effects); },
              [&](const Delivering& delivering) {
                state.earlier.push_back(delivering.delivery);
                startStill(state, event, effects);
              },
              [&](const Selecting& selecting) { effects.emplace_back(FocusOverlay{selecting.session}); },
              // Print again is Done: the page that grows is the picture, and no new still is taken.
              [&](const Growing& growing) { effects.emplace_back(FinishPage{growing.session}); },
              // One picture at a time: the running session has its still on the way or in use, or its timer runs.
              [](const AnyOf<Stilling, Counting, Reading> auto&) {},
          },
          phase
      );
    }

    // While a page grows no still is held, so the screen that went is the page's.
    void on(State& state, const ScreenRemoved&, Effects& effects) {
      auto session = endUnpicked(state, std::nullopt, effects);
      if (!session) {
        session = endPage(state, std::nullopt, effects);
      }
      if (session) {
        effects.emplace_back(TellUser{.session = *session, .failure = Failure::ScreenRemoved, .reason = {}});
      }
    }

    // Silent, as a cancel: the user locked the screen and waits for no picture.
    void on(State& state, const ScreenLocked&, Effects& effects) {
      endCountdown(state, std::nullopt, effects);
      endUnpicked(state, std::nullopt, effects);
      endPage(state, std::nullopt, effects);
    }

    void on(State& state, const Deliver& event, Effects& effects) {
      const SessionId session = ++state.lastSession;
      const Delivery delivery = startDelivery(state, session, event.outputs, effects);
      const Phase phase = state.phase;
      std::visit(
          Overload{
              [&](const Idle&) { state.phase = Delivering{.delivery = delivery}; },
              [&](const Delivering& delivering) {
                state.earlier.push_back(delivering.delivery);
                state.phase = Delivering{.delivery = delivery};
              },
              // A picture session keeps the phase.
              [&](const AnyOf<Stilling, Selecting, Counting, Reading, Growing> auto&) {
                state.earlier.push_back(delivery);
              },
          },
          phase
      );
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
                        [&](PickMode) {
                          state.phase = Selecting{.session = stilling.session, .outputs = stilling.outputs};
                          effects.emplace_back(ShowOverlay{stilling.session});
                        },
                        [&](const Target& target) {
                          state.phase = Reading{.session = stilling.session, .outputs = stilling.outputs};
                          effects.emplace_back(
                              ReadBack{.session = stilling.session, .target = target, .outputs = stilling.outputs}
                          );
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
              [&](const AnyOf<Idle, Counting, Growing, Delivering> auto&) { release(); },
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
                const Outputs outputs = event.outputs.value_or(selecting.outputs);
                effects.emplace_back(CloseOverlay{selecting.session});
                // A page is taken from the live screen, with no timer before it.
                if (const auto* page = std::get_if<PageTarget>(&event.target)) {
                  state.phase = Growing{.session = selecting.session, .outputs = outputs};
                  effects.emplace_back(ReleaseStill{selecting.session});
                  effects.emplace_back(StartPage{.session = selecting.session, .target = *page, .outputs = outputs});
                  return;
                }
                if (event.delay != 0) {
                  state.phase = Counting{.session = selecting.session, .target = event.target, .outputs = outputs};
                  effects.emplace_back(ReleaseStill{selecting.session});
                  effects.emplace_back(StartCountdown{.session = selecting.session, .seconds = event.delay});
                  return;
                }
                state.phase = Reading{.session = selecting.session, .outputs = outputs};
                effects.emplace_back(
                    ReadBack{.session = selecting.session, .target = event.target, .outputs = outputs}
                );
              },
              [](const AnyOf<Idle, Stilling, Counting, Reading, Growing, Delivering> auto&) {},
          },
          phase
      );
    }

    void on(State& state, const Cancelled& event, Effects& effects) {
      endCountdown(state, event.session, effects);
      endUnpicked(state, event.session, effects);
      endPage(state, event.session, effects);
    }

    void on(State& state, const CountdownDone& event, Effects& effects) {
      const Phase phase = state.phase;
      std::visit(
          Overload{
              [&](const Counting& counting) {
                if (counting.session != event.session) {
                  return;
                }
                // A session of its own: a late answer about the first still must not pass for this one.
                const SessionId session = ++state.lastSession;
                state.phase = Stilling{.session = session, .kind = counting.target, .outputs = counting.outputs};
                effects.emplace_back(AskStill{session});
              },
              [](const AnyOf<Idle, Stilling, Selecting, Reading, Growing, Delivering> auto&) {},
          },
          phase
      );
    }

    void on(State& state, const ReadBackDone& event, Effects& effects) {
      const Phase phase = state.phase;
      std::visit(
          Overload{
              [&](const Reading& reading) {
                if (reading.session != event.session) {
                  return;
                }
                effects.emplace_back(ReleaseStill{reading.session});
                deliverTaken(state, reading.session, reading.outputs, effects);
              },
              [](const AnyOf<Idle, Stilling, Selecting, Counting, Growing, Delivering> auto&) {},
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
                state.phase = Idle{};
              },
              [](const AnyOf<Idle, Stilling, Selecting, Counting, Growing, Delivering> auto&) {},
          },
          phase
      );
    }

    void on(State& state, const PageDone& event, Effects& effects) {
      const Phase phase = state.phase;
      std::visit(
          Overload{
              [&](const Growing& growing) {
                if (growing.session != event.session) {
                  return;
                }
                effects.emplace_back(StopPage{growing.session});
                deliverTaken(state, growing.session, growing.outputs, effects);
              },
              [](const AnyOf<Idle, Stilling, Selecting, Counting, Reading, Delivering> auto&) {},
          },
          phase
      );
    }

    void on(State& state, const PageFailed& event, Effects& effects) {
      if (const auto session = endPage(state, event.session, effects)) {
        effects.emplace_back(TellUser{.session = *session, .failure = Failure::Capture, .reason = event.reason});
      }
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
        effects.emplace_back(Publish{delivery.session});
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
        effects.emplace_back(Saved{delivery.session});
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

  } // namespace

  Transition transition(State state, const Event& event) {
    Effects effects;
    std::visit([&](const auto& e) { on(state, e, effects); }, event);
    return {.state = std::move(state), .effects = std::move(effects)};
  }

} // namespace capture_session
