#pragma once

#include "render/scene/node.h"
#include "ui/contrast.h"
#include "ui/palette.h"
#include "ui/signal.h"
#include "ui/style.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/surface.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>


// The dsk_surface_v1 liquid value of a material: {level, rim, lens, dense}.
[[nodiscard]] inline DskSurfaceClient::Value glassLiquid(const glass::Material& material) noexcept {
  return {material.level, material.rim, material.lens, material.dense};
}

// The dsk_surface_v1 blur value (v15) of a material: {clarity}.
[[nodiscard]] inline DskSurfaceClient::Value glassBlur(const glass::Material& material) noexcept {
  return {material.clarity, 0.0, 0.0, 0.0};
}

// Sets a material's liquid and blur on `target` (`surface` or one of its shapes); nullptr turns the glass off. Before
// v15 the compositor takes the blur from the liquid value.
template <typename Target>
void setGlassMaterial(Target& target, const DskSurfaceClient& surface, const glass::Material* material) {
  target.set(DskSurfaceClient::Property::Liquid, material != nullptr ? glassLiquid(*material) : DskSurfaceClient::Value{});
  if (surface.hasBlurProperty()) {
    target.set(DskSurfaceClient::Property::Blur, material != nullptr ? glassBlur(*material) : DskSurfaceClient::Value{});
  }
}

// setGlassMaterial on a compositor curve.
template <typename Target>
void animateGlassMaterial(
    Target& target, const DskSurfaceClient& surface, DskSurfaceClient::Curve curve, const glass::Material& material
) {
  target.animate(DskSurfaceClient::Property::Liquid, curve, glassLiquid(material));
  if (surface.hasBlurProperty()) {
    target.animate(DskSurfaceClient::Property::Blur, curve, glassBlur(material));
  }
}

// The dsk_surface_v1 tint value (v9): the tint the compositor draws over the blur, `role` at `alpha`; 0 with reduce
// transparency. A surface that sends alpha > 0 paints no material fill of its own. `node` picks the palette tone.
[[nodiscard]] inline DskSurfaceClient::Value
glassTintValue(ColorRole role, float alpha, const Node* node = nullptr) noexcept {
  const Color& c = colorForRole(role, node);
  return {c.r, c.g, c.b, Style::reduceTransparency() ? 0.0 : alpha};
}

// Sends the island glass to `target` (`surface` or one of its shapes); none while `on` is false or with reduce
// transparency.
template <typename Target>
void sendIslandGlass(Target& target, const DskSurfaceClient& surface, bool on) {
  const glass::Material material = Style::islandGlass();
  setGlassMaterial(target, surface, on && !Style::reduceTransparency() ? &material : nullptr);
}

// Refracting glass uses the same directional reflection on every surface and shape.
template <typename Target> void setSoftRim(Target& target, const DskSurfaceClient& surface, bool soft) {
  if (surface.hasSoftRimProperty()) {
    const auto style = Style::glassStyle();
    const bool wide = soft && (style == glass::Style::Frosted || style == glass::Style::Tinted);
    target.set(DskSurfaceClient::Property::SoftRim, {wide ? 1.0 : 0.0, 0.0, 0.0, 0.0});
  }
}

// The island glass tint value: the material tint where the compositor draws it (`compositorTint`), else 0.
[[nodiscard]] inline DskSurfaceClient::Value islandGlassTint(bool compositorTint, const Node* node) noexcept {
  return glassTintValue(materialRole(), compositorTint ? Style::islandGlass().tint : 0.0F, node);
}

// Sets the island tone on `node`, the root of a surface that carries the island glass.
template <typename N> void applyIslandTone(N& node) { node.setPaletteTone(glassTone(glass::Kind::Shape)); }

[[nodiscard]] inline bool adaptiveLiquid(bool compositorTint) {
  return compositorTint && Style::glassStyle() == glass::Style::Liquid && Style::compositorDrawsTint();
}

class LiquidAppearance {
public:
  bool sample(glass::BackdropSample sample) {
    if (!(sample.mean >= 0.0F && sample.mean <= 1.0F && sample.darkest >= 0.0F && sample.brightest <= 1.0F
          && sample.darkest <= sample.brightest)) {
      return false;
    }
    const auto oldTone = m_tone;
    m_tone = glass::compactTone(m_tone, sample.mean);
    const auto oldBackdrop = m_backdrop;
    // Round toward worse contrast, so small changes do not keep rewriting the tint.
    m_backdrop = std::array{std::floor(sample.darkest * 32.0F) / 32.0F, std::ceil(sample.brightest * 32.0F) / 32.0F};
    m_mean = std::round(sample.mean * 32.0F) / 32.0F;
    return m_tone != oldTone || m_backdrop != oldBackdrop;
  }

  void reset() { *this = {}; }

  // Glass shown side by side as one row (bar islands and the center island) shares one tone and the densest tint any
  // member needs in it, so the row reads as one material.
  struct Row {
    glass::Tone tone = glass::Tone::Scheme;
    float tint = 0.0F;
    bool operator==(const Row&) const = default;
  };

  // The last sample, rounded as kept; nullopt before one.
  [[nodiscard]] std::optional<glass::BackdropSample> backdrop() const {
    if (!m_backdrop) {
      return std::nullopt;
    }
    return glass::BackdropSample{.mean = m_mean, .darkest = (*m_backdrop)[0], .brightest = (*m_backdrop)[1]};
  }

  // Joins a row (its tone and tint replace this appearance's own) or leaves it (nullopt). True when that changed.
  bool setRow(std::optional<Row> row) {
    const auto old = m_row;
    m_row = row;
    return m_row != old;
  }

  // `current` is the row's last tone, so a mean inside the hysteresis band keeps it.
  [[nodiscard]] static std::optional<Row> balance(glass::Tone current, std::span<const glass::BackdropSample> members) {
    if (members.empty()) {
      return std::nullopt;
    }
    float mean = 0.0F;
    for (const auto& member : members) {
      mean += member.mean;
    }
    Row row{.tone = glass::compactTone(current, mean / static_cast<float>(members.size()))};
    for (const auto& member : members) {
      row.tint = std::max(row.tint, neededTint(row.tone, {member.darkest, member.brightest}, std::nullopt));
    }
    return row;
  }

  [[nodiscard]] PaletteTone paletteTone() const { return paletteToneOf(m_row ? m_row->tone : m_tone); }

  [[nodiscard]] glass::Material material(std::optional<float> tint = std::nullopt) const {
    const glass::Tone tone = m_row ? m_row->tone : m_tone;
    auto material = Style::glassMaterial(glass::Kind::Shape, paletteToneOf(tone));
    material.tint = tint.value_or(material.tint);
    if (m_backdrop) {
      material.tint = std::max(neededTint(tone, *m_backdrop, tint), m_row ? m_row->tint : 0.0F);
      material.dense = 0.0F;
    }
    return material;
  }

  void apply(Node& node, bool overrideTone = true) const {
    node.setPaletteTone(overrideTone ? std::optional{paletteTone()} : std::nullopt);
  }

  template <typename Target>
  void send(Target& target, const DskSurfaceClient& surface, bool liquid, bool compositorTint, const Node* node) const {
    send(target, surface, material(), liquid, compositorTint, node);
  }

  // send with `selected` in place of this appearance's own material (a fixed panel glass); the tint keeps its tone.
  template <typename Target>
  void send(
      Target& target, const DskSurfaceClient& surface, const glass::Material& selected, bool liquid, bool compositorTint,
      const Node* node
  ) const {
    setGlassMaterial(target, surface, liquid ? &selected : nullptr);
    if (surface.hasTintProperty()) {
      sendTint(target, compositorTint ? selected.tint : 0.0F, node);
    }
  }

  template <typename Target> void sendTint(Target& target, float alpha, const Node* node) const {
    const auto value = glassTintValue(materialRole(), alpha, node);
    if (m_backdrop) {
      target.setAdaptiveTint(m_row ? m_row->tone : m_tone, value);
    } else {
      target.set(DskSurfaceClient::Property::Tint, value);
    }
  }

private:
  [[nodiscard]] static PaletteTone paletteToneOf(glass::Tone tone) {
    switch (tone) {
    case glass::Tone::Scheme: return glassTone(glass::Kind::Shape);
    case glass::Tone::Dark: return PaletteTone::Dark;
    case glass::Tone::Light: return PaletteTone::Light;
    }
    std::unreachable();
  }

  // The tint the label contrast needs over `backdrop` {darkest, brightest}: a light glass guards against its darkest
  // pixel, a dark glass against its brightest.
  [[nodiscard]] static float neededTint(glass::Tone shapeTone, std::array<float, 2> backdrop, std::optional<float> tint) {
    const PaletteTone tone = paletteToneOf(shapeTone);
    const bool light = tone == PaletteTone::Light || (tone == PaletteTone::Scheme && isLightPalette());
    const float threat = backdrop[light ? 0 : 1];
    const std::array colors{rgba(threat, threat, threat, 1.0F)};
    const float base = tint.value_or(Style::glassMaterial(glass::Kind::Shape, tone).tint);
    return tintForContrast(colorForRole(ColorRole::Label1, tone), colorForRole(materialRole(), tone), colors, base, 5.0);
  }

  glass::Tone m_tone = glass::Tone::Scheme;
  std::optional<std::array<float, 2>> m_backdrop;
  float m_mean = 0.0F;
  std::optional<Row> m_row;
};

// Sets the tone of a surface root drawn with no glass body (a bare bar): its ink follows the backdrop under it.
template <typename N> void applyBackdropTone(N& node, PaletteTone tone) { node.setPaletteTone(tone); }

// Sets the island tone on the node in `root` now and after each glass change, then runs `then` after each change. A
// node put in the slot later takes the tone at the next change; the slot must outlive the connection.
template <typename Ptr>
[[nodiscard]] Signal<>::ScopedConnection bindIslandTone(const Ptr& root, std::function<void()> then = {}) {
  if (root != nullptr) {
    applyIslandTone(*root);
  }
  return Style::glassChanged().connect([&root, then = std::move(then)] {
    if (root != nullptr) {
      applyIslandTone(*root);
    }
    if (then) {
      then();
    }
  });
}

// Sends a surface's glass::Material on the surface's own dsk object and sends it again when the slider or the theme
// changes.
class GlassSurface {
public:
  using Kind = glass::Kind;

  // Binds to `surface` once; later calls with the same surface only resend. Requests apply on the next commit.
  void apply(WaylandSurface& surface, Kind kind) {
    if (m_surface != &surface) {
      m_dsk = surface.dsk();
      if (m_dsk == nullptr) {
        return;
      }
      m_surface = &surface;
      m_paletteConn = paletteChanged().connect([this] { send(); });
      m_sent.reset();
    }
    m_kind = kind;
    send();
  }

  // Whole-surface opacity, blur included. False before apply() bound a surface.
  bool setOpacity(double opacity) {
    if (m_dsk == nullptr) {
      return false;
    }
    m_dsk->set(DskSurfaceClient::Property::Opacity, {opacity, 0.0, 0.0, 0.0});
    return true;
  }
  // The compositor runs the whole-surface opacity to `opacity` on `curve`; a set or animate replaces it.
  bool animateOpacity(double opacity, DskSurfaceClient::Curve curve) {
    if (m_dsk == nullptr) {
      return false;
    }
    m_dsk->animate(DskSurfaceClient::Property::Opacity, curve, {opacity, 0.0, 0.0, 0.0});
    return true;
  }

  // Any other whole-surface property (scale, translate); false before apply() bound a surface.
  bool set(DskSurfaceClient::Property property, const DskSurfaceClient::Value& value) {
    if (m_dsk == nullptr) {
      return false;
    }
    m_dsk->set(property, value);
    return true;
  }
  bool animate(
      DskSurfaceClient::Property property, DskSurfaceClient::Curve curve, const DskSurfaceClient::Value& to,
      DskSurfaceClient::DoneCallback onDone = {}
  ) {
    if (m_dsk == nullptr) {
      return false;
    }
    m_dsk->animate(property, curve, to, std::move(onDone));
    return true;
  }

  void reset() {
    m_paletteConn = {};
    m_dsk = nullptr;
    m_surface = nullptr;
  }

private:
  void send() {
    if (m_dsk == nullptr || !m_dsk->hasLiquidProperty()) {
      return;
    }
    // A light/dark fade emits paletteChanged every frame; the values only change with the glass settings.
    const glass::Material material = Style::glassMaterial(m_kind);
    const std::array<DskSurfaceClient::Value, 2> next{glassLiquid(material), glassBlur(material)};
    if (next == m_sent) {
      return;
    }
    m_sent = next;
    setGlassMaterial(*m_dsk, *m_dsk, &material);
  }

  DskSurfaceClient* m_dsk = nullptr; // m_surface's own
  WaylandSurface* m_surface = nullptr;
  Kind m_kind = Kind::Sheet;
  std::optional<std::array<DskSurfaceClient::Value, 2>> m_sent;
  Signal<>::ScopedConnection m_paletteConn;
};
