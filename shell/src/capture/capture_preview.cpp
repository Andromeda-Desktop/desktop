#include "capture/capture_preview.h"

#include <algorithm>
#include <cmath>
#include <concepts>
#include <utility>

namespace capture_preview {

  namespace {

    template <class... F> struct Overload : F... {
      using F::operator()...;
    };

    template <class T, class... Ts>
    concept AnyOf = (std::same_as<T, Ts> || ...);

    using Effects = std::vector<Effect>;

    bool hasCard(const State& state, CardId id) {
      return std::ranges::find(state.cards, id, &Card::id) != state.cards.end();
    }

    Card* findCard(State& state, CardId id) {
      const auto it = std::ranges::find(state.cards, id, &Card::id);
      return it != state.cards.end() ? &*it : nullptr;
    }

    Pin* findPin(State& state, PinId id) {
      const auto it = std::ranges::find(state.pins, id, &Pin::id);
      return it != state.pins.end() ? &*it : nullptr;
    }

    std::optional<TimeMs> deadlineOf(const Mode& mode) {
      if (const auto* resting = std::get_if<Resting>(&mode)) {
        return resting->deadline;
      }
      return std::nullopt;
    }

    std::optional<TimeMs> restDeadline(const State& state, TimeMs now) {
      if (state.cards.empty() || staysUntilClosed(state.cards.front())) {
        return std::nullopt;
      }
      return now + kRestMs;
    }

    void syncTimer(const std::optional<TimeMs>& before, const std::optional<TimeMs>& after, Effects& effects) {
      if (before == after) {
        return;
      }
      if (after) {
        effects.emplace_back(SetTimer{*after});
      } else {
        effects.emplace_back(CancelTimer{});
      }
    }

    void setRest(State& state, TimeMs now) { state.mode = Resting{.deadline = restDeadline(state, now)}; }

    void releaseAllCards(State& state, Effects& effects) {
      for (const Card& card : state.cards) {
        effects.emplace_back(ReleaseCard{card.id});
      }
      state.cards.clear();
      state.mode = Resting{};
    }

    // The user closes the front card. The next one takes its place at once: only the last card fades.
    void closeFront(State& state, bool pointer, bool focus, TimeMs now, Effects& effects) {
      const CardId id = state.cards.front().id;
      if (state.cards.size() == 1) {
        state.mode = Closing{.id = id, .automatic = false, .pointer = pointer, .focus = focus};
        effects.emplace_back(BeginClose{id});
        return;
      }
      state.cards.erase(state.cards.begin());
      effects.emplace_back(ReleaseCard{id});
      if (pointer || focus) {
        state.mode = Held{.pointer = pointer, .focus = focus, .menu = false};
      } else {
        setRest(state, now);
      }
    }

    // The stack's time is up and a card failed: that one comes forward and stays; the rest is done.
    void keepFailures(State& state, bool pointer, bool focus, Effects& effects) {
      std::erase_if(state.cards, [&](const Card& card) {
        if (staysUntilClosed(card)) {
          return false;
        }
        effects.emplace_back(ReleaseCard{card.id});
        return true;
      });
      if (pointer || focus) {
        state.mode = Held{.pointer = pointer, .focus = focus, .menu = false};
      } else {
        state.mode = Resting{};
      }
    }

    void clampToScreen(Pin& pin, Size screenSize) {
      if (screenSize.width <= 0 || screenSize.height <= 0) {
        return;
      }
      pin.size = fitPinSize(pin.size, pin.aspect, screenSize);
      pin.place = clampPinPlace(pin.place, pin.size, screenSize);
    }

    void on(State& state, const Added& event, Effects& effects) {
      if (event.id == 0 || hasCard(state, event.id)) {
        return;
      }
      // A new stack comes up where the user is; one that is up stays on its screen.
      if (state.cards.empty() && !event.screen.empty()) {
        state.screen = event.screen;
      }
      if (const auto* closing = std::get_if<Closing>(&state.mode)) {
        const bool pointer = closing->pointer;
        const bool focus = closing->focus;
        releaseAllCards(state, effects);
        state.mode = (pointer || focus) ? Mode{Held{.pointer = pointer, .focus = focus, .menu = false}} : Mode{Resting{}};
      }
      while (state.cards.size() >= kMaxCards) {
        const CardId evicted = state.cards.back().id;
        state.cards.pop_back();
        effects.emplace_back(ReleaseCard{evicted});
        if (const auto* dragging = std::get_if<Dragging>(&state.mode); dragging != nullptr && dragging->id == evicted) {
          state.mode = dragging->focus ? Mode{Held{.pointer = false, .focus = true, .menu = false}} : Mode{Resting{}};
        }
      }
      state.cards.insert(
          state.cards.begin(),
          Card{
              .id = event.id,
              .size = event.size,
              .copy = {.state = event.copyWanted ? CopyState::Pending : CopyState::Off, .reason = {}},
              .file = event.fileWanted ? FileStatus{FilePending{}} : FileStatus{FileOff{}},
          }
      );
      const Mode current = state.mode;
      std::visit(
          Overload{
              [&](const Resting&) { setRest(state, event.now); },
              [&](const AnyOf<Held, Dragging, Closing> auto&) {},
          },
          current
      );
    }

    void on(State& state, const Copied& event, Effects&) {
      Card* card = findCard(state, event.id);
      if (card == nullptr || card->copy.state != CopyState::Pending) {
        return;
      }
      card->copy.state = CopyState::Done;
    }

    void on(State& state, const Saved& event, Effects& effects) {
      Card* card = findCard(state, event.id);
      if (card == nullptr || !std::holds_alternative<FilePending>(card->file)) {
        return;
      }
      card->file = FileSaved{.path = event.path};
      effects.emplace_back(DropFullPicture{event.id});
    }

    void on(State& state, const Failed& event, Effects& effects) {
      Card* card = findCard(state, event.id);
      if (card == nullptr) {
        return;
      }
      switch (event.leg) {
      case FailLeg::Copy:
        if (card->copy.state != CopyState::Pending) {
          return;
        }
        card->copy = {.state = CopyState::Failed, .reason = event.reason};
        break;
      case FailLeg::File:
        if (!std::holds_alternative<FilePending>(card->file)) {
          return;
        }
        card->file = FileFailed{.reason = event.reason};
        break;
      }
      if (const auto* closing = std::get_if<Closing>(&state.mode);
          closing != nullptr && closing->automatic && staysUntilClosed(*card)) {
        effects.emplace_back(EndClose{});
        keepFailures(state, closing->pointer, closing->focus, effects);
        return;
      }
      if (std::holds_alternative<Resting>(state.mode) && !state.cards.empty() && state.cards.front().id == event.id
          && staysUntilClosed(state.cards.front())) {
        state.mode = Resting{.deadline = std::nullopt};
      }
    }

    void on(State& state, const PointerIn&, Effects&) {
      if (state.cards.empty()) {
        return;
      }
      std::visit(
          Overload{
              [&](const Resting&) { state.mode = Held{.pointer = true, .focus = false, .menu = false}; },
              [&](Held& held) { held.pointer = true; },
              [&](Closing& closing) { closing.pointer = true; },
              [&](const Dragging&) {},
          },
          state.mode
      );
    }

    void on(State& state, const PointerOut& event, Effects&) {
      const Mode current = state.mode;
      std::visit(
          Overload{
              [&](const Resting&) {},
              [&](Held held) {
                held.pointer = false;
                if (held.focus || held.menu) {
                  state.mode = held;
                } else {
                  setRest(state, event.now);
                }
              },
              [&](Closing closing) {
                closing.pointer = false;
                state.mode = closing;
              },
              [&](const Dragging&) {},
          },
          current
      );
    }

    void on(State& state, const FocusIn&, Effects&) {
      if (state.cards.empty()) {
        return;
      }
      std::visit(
          Overload{
              [&](const Resting&) { state.mode = Held{.pointer = false, .focus = true, .menu = false}; },
              [&](Held& held) { held.focus = true; },
              [&](Dragging& dragging) { dragging.focus = true; },
              [&](Closing& closing) { closing.focus = true; },
          },
          state.mode
      );
    }

    void on(State& state, const FocusOut& event, Effects&) {
      const Mode current = state.mode;
      std::visit(
          Overload{
              [&](const Resting&) {},
              [&](Held held) {
                held.focus = false;
                if (held.pointer || held.menu) {
                  state.mode = held;
                } else {
                  setRest(state, event.now);
                }
              },
              [&](Dragging dragging) {
                dragging.focus = false;
                state.mode = dragging;
              },
              [&](Closing closing) {
                closing.focus = false;
                state.mode = closing;
              },
          },
          current
      );
    }

    void on(State& state, const MenuOpen&, Effects&) {
      if (state.cards.empty()) {
        return;
      }
      std::visit(
          Overload{
              [&](const Resting&) { state.mode = Held{.pointer = false, .focus = false, .menu = true}; },
              [&](Held& held) { held.menu = true; },
              [&](const AnyOf<Dragging, Closing> auto&) {},
          },
          state.mode
      );
    }

    void on(State& state, const MenuClose& event, Effects&) {
      const Mode current = state.mode;
      std::visit(
          Overload{
              [&](Held held) {
                held.menu = false;
                if (held.pointer || held.focus) {
                  state.mode = held;
                } else {
                  setRest(state, event.now);
                }
              },
              [&](const AnyOf<Resting, Dragging, Closing> auto&) {},
          },
          current
      );
    }

    void on(State& state, const DragStarted& event, Effects&) {
      if (state.cards.empty() || state.cards.front().id != event.id) {
        return;
      }
      const Mode current = state.mode;
      std::visit(
          Overload{
              [&](const Resting&) { state.mode = Dragging{.id = event.id, .focus = false}; },
              [&](const Held& held) { state.mode = Dragging{.id = event.id, .focus = held.focus}; },
              [&](const AnyOf<Dragging, Closing> auto&) {},
          },
          current
      );
    }

    void on(State& state, const DragEnded& event, Effects& effects) {
      const auto* dragging = std::get_if<Dragging>(&state.mode);
      if (dragging == nullptr || dragging->id != event.id) {
        return;
      }
      const bool focus = dragging->focus;
      const auto it = std::ranges::find(state.cards, event.id, &Card::id);
      if (it == state.cards.end()) {
        state.mode = Resting{};
        return;
      }
      if (event.dropped) {
        state.cards.erase(it);
        effects.emplace_back(ReleaseCard{event.id});
      }
      if (!state.cards.empty() && focus) {
        state.mode = Held{.pointer = false, .focus = true, .menu = false};
      } else {
        setRest(state, event.now);
      }
    }

    void on(State& state, const Close& event, Effects& effects) {
      const auto it = std::ranges::find(state.cards, event.id, &Card::id);
      if (it == state.cards.end()) {
        return;
      }
      if (it != state.cards.begin()) {
        state.cards.erase(it);
        effects.emplace_back(ReleaseCard{event.id});
        if (const auto* dragging = std::get_if<Dragging>(&state.mode); dragging != nullptr && dragging->id == event.id) {
          if (dragging->focus) {
            state.mode = Held{.pointer = false, .focus = true, .menu = false};
          } else {
            setRest(state, event.now);
          }
        }
        return;
      }
      const Mode current = state.mode;
      std::visit(
          Overload{
              [&](const Resting&) { closeFront(state, false, false, event.now, effects); },
              [&](const Held& held) { closeFront(state, held.pointer, held.focus, event.now, effects); },
              [&](const Dragging& dragging) { closeFront(state, false, dragging.focus, event.now, effects); },
              [&](const Closing&) {},
          },
          current
      );
    }

    void on(State& state, const CloseFinished& event, Effects& effects) {
      const auto* closing = std::get_if<Closing>(&state.mode);
      if (closing == nullptr || closing->id != event.id) {
        return;
      }
      releaseAllCards(state, effects);
    }

    void on(State& state, const CloseAll&, Effects& effects) { releaseAllCards(state, effects); }

    void on(State& state, const Deadline& event, Effects& effects) {
      const auto* resting = std::get_if<Resting>(&state.mode);
      if (resting == nullptr || !resting->deadline || event.now < *resting->deadline || state.cards.empty()) {
        return;
      }
      if (std::ranges::none_of(state.cards, staysUntilClosed)) {
        const CardId id = state.cards.front().id;
        state.mode = Closing{.id = id, .automatic = true};
        effects.emplace_back(BeginClose{id});
        return;
      }
      keepFailures(state, false, false, effects);
    }

    void on(State& state, const Locked&, Effects& effects) { releaseAllCards(state, effects); }

    void on(State& state, const ScreenGone& event, Effects& effects) {
      if (event.focusedScreen.empty() || event.focusedScreen == event.output) {
        return;
      }
      if (state.screen == event.output) {
        state.screen = event.focusedScreen;
        if (!state.cards.empty()) {
          effects.emplace_back(MoveStack{event.focusedScreen});
        }
      }
      for (Pin& pin : state.pins) {
        if (pin.screen == event.output) {
          pin.screen = event.focusedScreen;
          clampToScreen(pin, event.focusedSize);
          effects.emplace_back(UpdatePin{pin.id});
        }
      }
    }

    void on(State& state, const ScreenResized& event, Effects& effects) {
      for (Pin& pin : state.pins) {
        if (pin.screen != event.output) {
          continue;
        }
        const Pin before = pin;
        clampToScreen(pin, event.size);
        if (pin != before) {
          effects.emplace_back(UpdatePin{pin.id});
        }
      }
    }

    void on(State& state, const FileGoneEvent& event, Effects&) {
      Card* card = findCard(state, event.id);
      if (card == nullptr || !std::holds_alternative<FileSaved>(card->file)) {
        return;
      }
      card->file = FileGone{};
    }

    void on(State& state, const PinAdded& event, Effects& effects) {
      if (event.id == 0 || findPin(state, event.id) != nullptr || event.screen.empty() || event.aspect.width <= 0
          || event.aspect.height <= 0 || event.size.width <= 0 || event.size.height <= 0) {
        return;
      }
      Pin pin{
          .id = event.id,
          .screen = event.screen,
          .place = event.place,
          .size = event.size,
          .aspect = event.aspect,
      };
      clampToScreen(pin, event.screenSize);
      state.pins.push_back(std::move(pin));
      effects.emplace_back(ShowPin{event.id});
    }

    void on(State& state, const PinMoved& event, Effects& effects) {
      Pin* pin = findPin(state, event.id);
      if (pin == nullptr || pin->locked || event.screen.empty()) {
        return;
      }
      pin->screen = event.screen;
      pin->place = event.place;
      clampToScreen(*pin, event.screenSize);
      effects.emplace_back(UpdatePin{pin->id});
    }

    void on(State& state, const PinResized& event, Effects& effects) {
      Pin* pin = findPin(state, event.id);
      if (pin == nullptr || pin->locked) {
        return;
      }
      const Size before = pin->size;
      const Point origin = pin->place;
      const Size next = fitPinSize(event.requested, pin->aspect, event.screenSize);
      Point place = origin;
      switch (event.corner) {
      case PinCorner::TopLeft:
        place = {.x = origin.x + before.width - next.width, .y = origin.y + before.height - next.height};
        break;
      case PinCorner::TopRight:
        place = {.x = origin.x, .y = origin.y + before.height - next.height};
        break;
      case PinCorner::BottomRight:
        place = origin;
        break;
      case PinCorner::BottomLeft:
        place = {.x = origin.x + before.width - next.width, .y = origin.y};
        break;
      }
      pin->size = next;
      pin->place = clampPinPlace(place, next, event.screenSize);
      effects.emplace_back(UpdatePin{pin->id});
    }

    void on(State& state, const PinLockToggled& event, Effects& effects) {
      Pin* pin = findPin(state, event.id);
      if (pin == nullptr) {
        return;
      }
      pin->locked = !pin->locked;
      effects.emplace_back(UpdatePin{pin->id});
    }

    void on(State& state, const PinHover& event, Effects& effects) {
      Pin* pin = findPin(state, event.id);
      if (pin == nullptr || pin->hovered == event.inside) {
        return;
      }
      pin->hovered = event.inside;
      effects.emplace_back(UpdatePin{pin->id});
    }

    void on(State& state, const PinFocus& event, Effects& effects) {
      Pin* pin = findPin(state, event.id);
      if (pin == nullptr || pin->focused == event.focused) {
        return;
      }
      pin->focused = event.focused;
      effects.emplace_back(UpdatePin{pin->id});
    }

    void on(State& state, const PinClosed& event, Effects& effects) {
      const auto it = std::ranges::find(state.pins, event.id, &Pin::id);
      if (it == state.pins.end()) {
        return;
      }
      state.pins.erase(it);
      effects.emplace_back(ReleasePin{event.id});
    }

  } // namespace

  bool staysUntilClosed(const Card& card) noexcept {
    return std::holds_alternative<FileFailed>(card.file)
        || (card.copy.state == CopyState::Failed && std::holds_alternative<FileOff>(card.file));
  }

  bool pinBarShown(const Pin& pin) noexcept { return pin.locked || pin.hovered || pin.focused; }

  bool pinAcceptsPointer(const Pin& pin) noexcept { return !pin.locked; }

  Size newPinSize(int width, Size own, Size screenSize) noexcept {
    if (own.width <= 0 || own.height <= 0 || screenSize.width <= 0 || screenSize.height <= 0) {
      return own;
    }
    double scale = std::min(1.0, static_cast<double>(width) / own.width);
    if (std::min(own.width, own.height) * scale < kPinMinVisible) {
      scale = 1.0;
    }
    scale = std::min(
        {scale, static_cast<double>(screenSize.width) / own.width,
         static_cast<double>(screenSize.height) / own.height}
    );
    return {
        .width = std::max(1, static_cast<int>(std::lround(own.width * scale))),
        .height = std::max(1, static_cast<int>(std::lround(own.height * scale))),
    };
  }

  Size fitPinSize(Size requested, Size aspect, Size screenSize) noexcept {
    if (aspect.width <= 0 || aspect.height <= 0 || screenSize.width <= 0 || screenSize.height <= 0) {
      return requested;
    }
    const double ratio = static_cast<double>(aspect.width) / static_cast<double>(aspect.height);
    const double maxWidth = static_cast<double>(screenSize.width);
    const double maxHeight = static_cast<double>(screenSize.height);
    // The short side goes down to kPinMinVisible, or to the picture's own where that is shorter.
    const double maxScale = std::min(maxWidth / aspect.width, maxHeight / aspect.height);
    const double minScale = std::min(
        {maxScale, 1.0, static_cast<double>(kPinMinVisible) / std::min(aspect.width, aspect.height)}
    );
    const double reqScale = std::max(
        static_cast<double>(requested.width) / aspect.width, static_cast<double>(requested.height) / aspect.height
    );
    // A size that fits already is kept: fitting it again would grow it by a pixel of rounding.
    if (requested.width > 0 && requested.height > 0 && requested.width <= screenSize.width
        && requested.height <= screenSize.height && reqScale >= minScale
        && std::abs(requested.width - requested.height * ratio) <= std::max(1.0, ratio)) {
      return requested;
    }
    const double scale = std::clamp(reqScale, minScale, maxScale);
    int width = std::clamp(static_cast<int>(std::lround(aspect.width * scale)), 1, screenSize.width);
    int height = std::clamp(static_cast<int>(std::lround(aspect.height * scale)), 1, screenSize.height);
    // Round the other axis from the clamped one if rounding drifted past the ratio tolerance.
    const double clampedRatio = static_cast<double>(width) / static_cast<double>(height);
    if (std::abs(clampedRatio - ratio) > ratio * 0.05) {
      if (width == screenSize.width) {
        height = std::clamp(static_cast<int>(std::lround(width / ratio)), 1, screenSize.height);
      } else {
        width = std::clamp(static_cast<int>(std::lround(height * ratio)), 1, screenSize.width);
      }
    }
    return {.width = width, .height = height};
  }

  Point clampPinPlace(Point place, Size size, Size screenSize) noexcept {
    if (screenSize.width <= 0 || screenSize.height <= 0) {
      return place;
    }
    const int minVisibleX = std::min(kPinMinVisible, size.width);
    const int minVisibleY = std::min(kPinMinVisible, size.height);
    const int minX = size.width <= kPinMinVisible ? 0 : minVisibleX - size.width;
    const int maxX = screenSize.width - minVisibleX;
    const int minY = size.height <= kPinMinVisible ? 0 : minVisibleY - size.height;
    const int maxY = screenSize.height - minVisibleY;
    return {
        .x = std::clamp(place.x, std::min(minX, maxX), std::max(minX, maxX)),
        .y = std::clamp(place.y, std::min(minY, maxY), std::max(minY, maxY)),
    };
  }

  Transition transition(State state, const Event& event) {
    Effects effects;
    const std::optional<TimeMs> before = deadlineOf(state.mode);
    std::visit([&](const auto& e) { on(state, e, effects); }, event);
    syncTimer(before, deadlineOf(state.mode), effects);
    return {.state = std::move(state), .effects = std::move(effects)};
  }

} // namespace capture_preview
