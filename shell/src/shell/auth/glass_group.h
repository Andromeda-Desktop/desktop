#pragma once

#include "shell/auth/auth_layout.h"
#include "shell/auth/clock_depth.h"
#include "shell/auth/glass_clock.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// A clock and the texts beside it as one piece of glass: a surface has one glass mask (ClockGlassSync). Each keeps what
// stands in front of it and whether it stays readable for itself. The first is the clock: the fading and frost are its,
// as long as it is glass. With the clock alone it is that clock.
class GlassGroup final : public GlassClock, public ClockFront {
public:
  struct Part {
    GlassClock* clock = nullptr;
    ClockFront* front = nullptr;
    // Whether anything may stand in front of it.
    bool behind = true;
    bool operator==(const Part&) const = default;
  };

  // A card on the surface that lies over the first `parts` of the group: no glass is drawn there. Logical px.
  struct Card {
    AuthRect box;
    float radius = 0.0F;
    std::size_t parts = 0;
    bool operator==(const Card&) const = default;
  };

  // Before each sync(); `clock` always, `texts` as they lie. They outlive the group's next sync().
  void set(Part clock, std::vector<Part> texts);
  // True: others than before lie over the glass of the last sync().
  bool setCards(std::vector<Card> cards);
  [[nodiscard]] bool cover(
      const GlassCoverage& mask, int across, int down, const std::vector<std::uint8_t>& front,
      std::vector<std::uint8_t>& out
  ) const override;

  [[nodiscard]] float clockGlassOpacity() const noexcept override;
  [[nodiscard]] float clockGlassFrost() const noexcept override;
  [[nodiscard]] GlassCoverage clockGlassMask(Renderer& renderer) const override;
  [[nodiscard]] GlassShape clockGlassShape(const GlassCoverage& mask) const override;
  // Each part is judged alone (front()).
  void setClockGlassDrawn(bool drawn) override;
  void setClockGlassInk(glass::Ink ink, bool animate) override;

  // Clears `front`, over `across` x `down` points of the last clockGlassMask()'s rectangle, where a part stands that
  // nothing is in front of: one that shows whole beside one that does not.
  void keepWhole(int across, int down, std::vector<std::uint8_t>& front) const;

  [[nodiscard]] std::optional<std::vector<std::uint8_t>>
  front(const ClockBackdrop& backdrop, const GlassCoverage& coverage) override;

private:
  // A part as the last clockGlassMask() found it, with its shape while its mask stays.
  struct Piece {
    Part part;
    GlassCoverage mask;
    std::optional<GlassShape> shape;
    // Something stands in front of it.
    bool fronted = false;
  };

  mutable std::vector<Piece> m_pieces;
  mutable GlassCoverage m_box;
  std::vector<Card> m_cards;
};

// `parts` over one rectangle that holds them all, at the first one's pixels per surface px; empty parts are left out.
[[nodiscard]] GlassCoverage joinedCoverage(const std::vector<const GlassCoverage*>& parts);
// `part`'s bytes (`from`, its size) where they lie in `whole`'s rectangle, into `to`, `whole`'s size; the larger wins.
void layOver(
    const GlassCoverage& whole, std::vector<std::uint8_t>& to, const GlassCoverage& part,
    const std::vector<std::uint8_t>& from
);
