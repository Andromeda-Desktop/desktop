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


// A shell sheet's glass: menu glass under a content panel, else the thick sheet glass.
[[nodiscard]] inline glass::Material sheetGlass(bool content) noexcept {
  return content ? Style::popoverMaterial() : Style::contentGlass();
}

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

// Sends the soft backdrop under island glass pieces to `target`: their own blur (same strength, so the compositor blurs
// once for all) with no lens, rim or tint; none with reduce transparency.
template <typename Target>
void sendIslandBackdrop(Target& target, const DskSurfaceClient& surface) {
  glass::Material blurOnly = glass::kBlurOnly;
  const glass::Material pieceGlass = Style::islandGlass();
  blurOnly.clarity = pieceGlass.clarity;
  blurOnly.blurStrength = pieceGlass.blurStrength;
  setGlassMaterial(target, surface, Style::reduceTransparency() ? nullptr : &blurOnly);
}

// Sends a shell sheet's glass to `target`: menu glass under a content panel, else the thick sheet glass; none with
// reduce transparency.
template <typename Target>
void sendSheetGlass(Target& target, const DskSurfaceClient& surface, bool content) {
  const glass::Material material = sheetGlass(content);
  setGlassMaterial(target, surface, Style::reduceTransparency() ? nullptr : &material);
}

// The island glass tint value: the material tint where the compositor draws it (`compositorTint`), else 0.
[[nodiscard]] inline DskSurfaceClient::Value islandGlassTint(bool compositorTint, const Node* node) noexcept {
  return glassTintValue(materialRole(), compositorTint ? Style::islandGlass().tint : 0.0F, node);
}

// Sets the island tone on `node`, the root of a surface that carries the island glass.
template <typename N> void applyIslandTone(N& node) { node.setPaletteTone(glassTone(glass::Kind::Shape)); }

[[nodiscard]] inline bool adaptiveLiquid(bool compositorTint) {
  return compositorTint && Style::compositorDrawsTint();
}

class LiquidAppearance {
public:
  bool sample(glass::BackdropSample sample) {
    if (!(sample.mean >= 0.0F && sample.mean <= 1.0F && sample.darkest >= 0.0F && sample.brightest <= 1.0F
          && sample.darkest <= sample.brightest)) {
      return false;
    }
    bool changed = false;
    const float next = glass::shadowStrength(sample.darkest, sample.brightest);
    if (!m_shadow || std::abs(next - *m_shadow) >= glass::kAdaptDeadband) {
      m_shadow = next;
      changed = true;
    }
    const glass::Ink ink = m_flips ? glass::inkOver(m_ink, sample.mean) : glass::Ink::White;
    if (ink != m_ink && !(m_keepWhite && m_ink == glass::Ink::White)) {
      m_fade = m_ink.has_value();
      m_ink = ink;
      changed = true;
    }
    // Rounded toward worse contrast, so small moves do not keep rewriting the tint.
    const float darkest = std::floor(sample.darkest * 32.0F) / 32.0F;
    if (darkest != m_darkest) {
      m_darkest = darkest;
      changed = changed || ink == glass::Ink::Dark;
    }
    return changed;
  }

  void reset() {
    m_shadow.reset();
    m_ink.reset();
    m_darkest.reset();
    m_fade = false;
  }

  // Small glass that is always on screen (bar islands, the centre island) flips to dark ink over a bright backdrop;
  // other glass keeps white ink.
  void setFlips(bool flips) { m_flips = flips; }

  // While set, a measured white ink never turns dark: an open card that grew over new backdrop only flips toward the
  // ink that reads everywhere.
  void keepWhite(bool keep) { m_keepWhite = keep; }

  [[nodiscard]] bool measured() const noexcept { return m_shadow.has_value(); }

  [[nodiscard]] glass::Ink ink() const noexcept { return m_ink.value_or(glass::Ink::White); }

  [[nodiscard]] PaletteTone paletteTone() const {
    return ink() == glass::Ink::Dark && !Style::reduceTransparency() ? PaletteTone::Light : glassTone(glass::Kind::Shape);
  }

  // Under dark ink the glass takes a light tint, the least that holds label_1 at 5:1 over the backdrop's darkest part
  // as the glass passes it.
  [[nodiscard]] glass::Material material() const {
    glass::Material material = Style::islandGlass();
    if (ink() == glass::Ink::Dark && m_darkest && !Style::reduceTransparency()) {
      const float threat = Style::glassTransmitted(*m_darkest);
      const std::array backdrop{rgba(threat, threat, threat, 1.0F)};
      material.tint = tintForContrast(
          colorForRole(ColorRole::Label1, PaletteTone::Light), colorForRole(materialRole(), PaletteTone::Light),
          backdrop, material.tint, 5.0
      );
    }
    return material;
  }

  // A flip between two measured inks fades the ink (spring.adapt); the first measurement sets it at once.
  void apply(Node& node, bool overrideTone = true) const {
    if (overrideTone && m_fade) {
      node.fadePaletteTone(paletteTone(), Style::spring(Tokens::springAdapt));
    } else {
      node.setPaletteTone(overrideTone ? std::optional{paletteTone()} : std::nullopt);
    }
    if (overrideTone && m_shadow.has_value() && ink() == glass::Ink::White) {
      node.glideHaloStrength(*m_shadow, Style::spring(Tokens::springFade));
    } else {
      node.setHaloStrength(std::nullopt);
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
    target.set(DskSurfaceClient::Property::Tint, glassTintValue(materialRole(), alpha, node));
  }

private:
  std::optional<float> m_shadow;
  std::optional<glass::Ink> m_ink;
  std::optional<float> m_darkest;
  bool m_fade = false; // the last ink change left a measured ink
  bool m_flips = false;
  bool m_keepWhite = false;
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
