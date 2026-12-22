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

// Sends the island glass, or the thick content glass when `content`, to `target`; none with reduce transparency.
template <typename Target>
void sendSheetGlass(Target& target, const DskSurfaceClient& surface, bool content) {
  const glass::Material material = content ? Style::contentGlass() : Style::islandGlass();
  setGlassMaterial(target, surface, Style::reduceTransparency() ? nullptr : &material);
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

// The ink of one piece of role glass, as the compositor named it (dsk_surface_v1.ink), for the content on it. Until then
// it is the one the role has with nothing measured.
class GlassInk {
public:
  void take(glass::Ink ink) { m_ink = ink; }

  // Shows the ink on `root`, content of glass of `role`. `animate`: it turns with the glass; else at once, but a running
  // turn to the same ink goes on.
  void show(Node& root, glass::Role role, bool animate = false) const {
    root.setInkLift(1.0F);
    const PaletteTone want = tone(m_ink.value_or(
        glass::followsScheme(role) && isLightPalette() ? glass::Ink::Black : glass::Ink::White
    ));
    if (animate) {
      root.fadePaletteTone(want, Style::spring(Tokens::springAdapt));
    } else if (root.paletteTone() != want) {
      root.setPaletteTone(want);
    }
  }

private:
  [[nodiscard]] static PaletteTone tone(glass::Ink ink) {
    return ink == glass::Ink::Black ? PaletteTone::Light : PaletteTone::Dark;
  }

  std::optional<glass::Ink> m_ink;
};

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
    if (m_tone != oldTone) {
      m_fade = oldTone != glass::Tone::Scheme;
    }
    const auto oldBackdrop = m_backdrop;
    // Round toward worse contrast, so small changes do not keep rewriting the tint.
    m_backdrop = std::array{std::floor(sample.darkest * 32.0F) / 32.0F, std::ceil(sample.brightest * 32.0F) / 32.0F};
    return m_tone != oldTone || m_backdrop != oldBackdrop;
  }

  void reset() { *this = {}; }

  // A backdrop sample has set this appearance since the last reset.
  [[nodiscard]] bool measured() const noexcept { return m_backdrop.has_value(); }

  [[nodiscard]] PaletteTone paletteTone() const {
    switch (m_tone) {
    case glass::Tone::Scheme: return glassTone(glass::Kind::Shape);
    case glass::Tone::Dark: return PaletteTone::Dark;
    case glass::Tone::Light: return PaletteTone::Light;
    }
    std::unreachable();
  }

  [[nodiscard]] glass::Material material(std::optional<float> tint = std::nullopt) const {
    const PaletteTone tone = paletteTone();
    auto material = Style::glassMaterial(glass::Kind::Shape, tone);
    material.tint = tint.value_or(material.tint);
    if (m_backdrop) {
      const bool light = tone == PaletteTone::Light || (tone == PaletteTone::Scheme && isLightPalette());
      const float threat = (*m_backdrop)[light ? 0 : 1];
      const std::array backdrop{rgba(threat, threat, threat, 1.0F)};
      material.tint = tintForContrast(
          colorForRole(ColorRole::Label1, tone), colorForRole(materialRole(), tone), backdrop, material.tint, 5.0
      );
      material.dense = 0.0F;
    }
    return material;
  }

  // A flip between two measured tones fades the ink (spring.adapt, as the tint); the first measurement sets it.
  void apply(Node& node, bool overrideTone = true) const {
    if (overrideTone && m_fade) {
      node.fadePaletteTone(paletteTone(), Style::spring(Tokens::springAdapt));
    } else {
      node.setPaletteTone(overrideTone ? std::optional{paletteTone()} : std::nullopt);
    }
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
      target.setAdaptiveTint(m_tone, value);
    } else {
      target.set(DskSurfaceClient::Property::Tint, value);
    }
  }

private:
  glass::Tone m_tone = glass::Tone::Scheme;
  bool m_fade = false; // the last tone change left a measured tone
  std::optional<std::array<float, 2>> m_backdrop;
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
