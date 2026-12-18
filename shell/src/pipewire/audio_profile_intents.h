#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

struct AudioPortId {
  std::uint32_t card = 0;
  std::int32_t device = -1;
  std::int32_t profile = -1;
  std::int32_t index = -1;

  bool operator==(const AudioPortId&) const = default;
};

// One default per direction, but a card profile changes both directions on the
// same card. Keep local manual ownership separate from PipeWire metadata, which
// can change as a consequence of the request itself.
class AudioProfileIntents {
public:
  using Clock = std::chrono::steady_clock;
  enum class Direction { Output, Input };

  struct Ticket {
    Direction direction;
    std::uint64_t generation;
  };
  struct Target {
    std::uint32_t id;
    std::uint64_t serial;
    std::string name;

    bool operator==(const Target&) const = default;
  };
  struct Pending {
    AudioPortId port;
    Clock::time_point deadline;
    bool routeSent = false;
  };

  void begin(Direction direction, AudioPortId port, Clock::time_point deadline) {
    const auto other = direction == Direction::Output ? Direction::Input : Direction::Output;
    if (slot(other).card == port.card) cancel(other);
    cancel(direction);
    auto& current = slot(direction);
    current.card = port.card;
    current.pending = Pending{.port = port, .deadline = deadline};
  }

  void cancel(Direction direction) {
    auto& current = slot(direction);
    ++current.generation;
    current.card.reset();
    current.pending.reset();
    current.target.reset();
  }

  void removeCard(std::uint32_t card) {
    for (const auto direction : {Direction::Output, Direction::Input}) {
      if (slot(direction).card == card) cancel(direction);
    }
  }

  void reset() {
    cancel(Direction::Output);
    cancel(Direction::Input);
  }

  [[nodiscard]] Pending* pending(Direction direction, Clock::time_point now) {
    auto& current = slot(direction).pending;
    if (current && now >= current->deadline) {
      cancel(direction);
      return nullptr;
    }
    return current ? &*current : nullptr;
  }

  [[nodiscard]] bool blocksAutomaticOutput(Clock::time_point now) const {
    const auto& current = slot(Direction::Output).pending;
    return current && now < current->deadline;
  }

  [[nodiscard]] Ticket ticket(Direction direction) const { return {direction, slot(direction).generation}; }
  [[nodiscard]] bool isCurrent(Ticket ticket) const {
    return slot(ticket.direction).generation == ticket.generation && slot(ticket.direction).card.has_value();
  }

  void selectTarget(Direction direction, Target target) { slot(direction).target = std::move(target); }
  void clearTarget(Direction direction) { slot(direction).target.reset(); }
  [[nodiscard]] bool ownsTarget(Ticket ticket, const Target& target) const {
    return isCurrent(ticket) && slot(ticket.direction).target == target;
  }

  // The effective-default observation lifts the temporary automatic exclusion.
  // Retain ownership of the configured request: a pending mixer write can still
  // persist an already-effective choice, but a later local choice/card removal
  // must invalidate it.
  void confirm(Direction direction) { slot(direction).pending.reset(); }

private:
  struct Slot {
    std::uint64_t generation = 0;
    std::optional<std::uint32_t> card;
    std::optional<Pending> pending;
    std::optional<Target> target;
  };
  [[nodiscard]] Slot& slot(Direction direction) { return m_slots[static_cast<std::size_t>(direction)]; }
  [[nodiscard]] const Slot& slot(Direction direction) const { return m_slots[static_cast<std::size_t>(direction)]; }
  std::array<Slot, 2> m_slots;
};
