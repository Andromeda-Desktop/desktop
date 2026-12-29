#include "shell/auth/logo_mark.h"

#include "core/files/resource_paths.h"
#include "render/core/render_styles.h"
#include "render/core/renderer.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "render/scene/texture_shader_node.h"
#include "shell/auth/logo_shader.h"
#include "ui/controls/image.h"

#include <algorithm>
#include <memory>
#include <numbers>
#include <utility>

namespace {

  // The A fills the logo's box: its top left corner and its height in the artwork.
  constexpr float kArtX = 56.0F;
  constexpr float kArtY = 70.0F;
  constexpr float kArtSize = 400.0F;
  // What the shader's rect covers of the artwork: all of it at rest, and the eye's whole way in while it plays.
  constexpr AuthRect kRestArea{.x = 0.0F, .y = 0.0F, .w = 512.0F, .h = 512.0F};
  constexpr AuthRect kPlayArea{.x = -600.0F, .y = -560.0F, .w = 1190.0F, .h = 1100.0F};
  // Around the peeking eye.
  constexpr float kPeekHalf = 170.0F;
  constexpr Color kSpeck = rgba(0.902F, 0.933F, 1.0F, 1.0F);

  TextureShaderNode* addShader(Node& parent, std::string_view fragment) {
    auto node = std::make_unique<TextureShaderNode>();
    node->setFragment(fragment);
    node->setVisible(false);
    return static_cast<TextureShaderNode*>(parent.addChild(std::move(node)));
  }

} // namespace

void setLogoEye(TextureShaderNode& node, const LogoFrame& f) {
  node.setUniform("u_eye_x", f.eyeX);
  node.setUniform("u_eye_y", f.eyeY);
  node.setUniform("u_eye_w", f.eyeW);
  node.setUniform("u_eye_h", f.eyeH);
  node.setUniform("u_eye_turn", f.eyeTurn * std::numbers::pi_v<float> / 180.0F);
  node.setUniform("u_eye_alpha", f.eyeAlpha);
  node.setUniform("u_shadow", f.shadow);
  node.setUniform("u_open", f.open);
  node.setUniform("u_flat", f.flat);
  node.setUniform("u_lid", f.lid);
  node.setUniform("u_look_x", f.lookX);
  node.setUniform("u_look_y", f.lookY);
  node.setUniform("u_sheen", f.sheen);
}

void LogoMark::build(Node& parent, AnimationManager& animations) {
  m_animations = &animations;
  m_anim = 0;
  m_phase = Phase::Rest;
  m_greet = nullptr;
  m_root = parent.addChild(std::make_unique<Node>());
  auto sheet = std::make_unique<Image>();
  sheet->setVisible(false);
  sheet->setAsyncReadyCallback([this] {
    if (m_phase == Phase::Loading) {
      start();
    } else {
      apply();
    }
  });
  m_sheet = static_cast<Image*>(m_root->addChild(std::move(sheet)));
  m_peek = addShader(*m_root, kLogoPeekShader);
  m_logo = addShader(*m_root, kLogoShader);
  for (RectNode*& speck : m_specks) {
    auto rect = std::make_unique<RectNode>();
    rect->setHitTestVisible(false);
    rect->setVisible(false);
    speck = static_cast<RectNode*>(m_root->addChild(std::move(rect)));
  }
  m_root->setVisible(false);
}

void LogoMark::layout(Renderer& renderer, const AuthRect& box, float outputH) {
  m_box = box;
  m_outputH = outputH;
  m_renderScale = std::max(0.1F, renderer.renderScale());
  if (box.empty()) {
    cancel();
    m_phase = Phase::Rest;
    cueGreeting();
    apply();
    return;
  }
  m_sheet->load(renderer, paths::assetPath("logo-motion.webp").string(), {.mipmap = true});
  if (m_phase == Phase::Loading) {
    start();
  } else {
    apply();
  }
}

void LogoMark::play(bool peeks, bool motion, std::function<void()> greet) {
  cancel();
  m_greet = std::move(greet);
  m_waiting = false;
  m_peeks = peeks;
  m_motion = motion;
  if (m_box.empty() || m_animations == nullptr) {
    rest();
    return;
  }
  m_phase = Phase::Loading;
  start();
}

void LogoMark::start() {
  switch (m_sheet->loadState()) {
  case ImageLoad::Pending:
    apply();
    return;
  case ImageLoad::Failed:
    rest();
    return;
  case ImageLoad::Ready:
    break;
  }
  cancel();
  m_elapsed = 0.0F;
  if (!m_motion) {
    cueGreeting();
  }
  m_phase = m_motion ? Phase::Playing : Phase::FadingIn;
  apply();
  const float total = m_motion ? logoDurationMs(m_peeks) : kLogoFadeInMs;
  m_anim = m_animations->animateTimer(
      0.0F, total, total, Easing::Linear,
      [this](float ms) {
        m_elapsed = ms;
        apply();
        if (m_phase == Phase::Playing && ms >= logoGreetingMs(m_peeks)) {
          cueGreeting();
        }
      },
      [this] {
        m_anim = 0;
        rest();
      },
      m_root
  );
}

void LogoMark::finish() {
  if (m_phase == Phase::Loading) {
    rest();
    return;
  }
  if (m_phase != Phase::Playing) {
    return;
  }
  cancel();
  m_hurryFrame = logoFrameAt(m_peeks, m_elapsed);
  m_hurryPeek = logoPeekAt(m_peeks, m_elapsed);
  m_elapsed = 0.0F;
  m_phase = Phase::Hurrying;
  cueGreeting();
  m_anim = m_animations->animateTimer(
      0.0F, kLogoHurryMs, kLogoHurryMs, Easing::Linear,
      [this](float ms) {
        m_elapsed = ms;
        apply();
      },
      [this] {
        m_anim = 0;
        rest();
      },
      m_root
  );
}

void LogoMark::setWaiting(bool waiting) { m_waiting = waiting; }

void LogoMark::rest() {
  m_phase = Phase::Rest;
  cueGreeting();
  apply();
}

void LogoMark::cueGreeting() {
  if (auto greet = std::exchange(m_greet, nullptr)) {
    greet();
  }
}

void LogoMark::cancel() {
  if (m_animations != nullptr && m_anim != 0) {
    m_animations->cancel(m_anim);
  }
  m_anim = 0;
}

void LogoMark::apply() {
  const bool visible =
      !m_box.empty() && m_sheet->hasImage() && m_phase != Phase::Loading && !(m_waiting && m_phase == Phase::Rest);
  m_root->setVisible(visible);
  if (!visible) {
    return;
  }
  m_root->setOpacity(m_phase == Phase::FadingIn ? std::clamp(m_elapsed / kLogoFadeInMs, 0.0F, 1.0F) : 1.0F);
  switch (m_phase) {
  case Phase::Playing:
    drawFrame(logoFrameAt(m_peeks, m_elapsed));
    drawPeek(logoPeekAt(m_peeks, m_elapsed));
    break;
  case Phase::Hurrying:
    drawFrame(logoHurried(m_hurryFrame, m_elapsed));
    drawPeek(m_hurryPeek ? std::optional(logoPeekHurried(*m_hurryPeek, m_elapsed)) : std::nullopt);
    break;
  case Phase::Rest:
  case Phase::Loading:
  case Phase::FadingIn:
    drawFrame(LogoFrame{});
    drawPeek(std::nullopt);
    break;
  }
}

void LogoMark::drawFrame(const LogoFrame& frame) {
  const float unit = m_box.w / kArtSize;
  const float originX = m_box.x - kArtX * unit;
  const float originY = m_box.y - kArtY * unit;
  const AuthRect& area = frame.final >= 1.0F ? kRestArea : kPlayArea;
  TextureShaderNode& n = *m_logo;
  // Nothing of it shows while the eye still peeks over the edges.
  n.setVisible(frame.base > 0.0F || frame.eyeAlpha > 0.0F || frame.final > 0.0F);
  n.setTexture(m_sheet->textureId());
  n.setPosition(originX + area.x * unit, originY + area.y * unit);
  n.setSize(area.w * unit, area.h * unit);
  n.setUniform("u_x", area.x);
  n.setUniform("u_y", area.y);
  n.setUniform("u_w", area.w);
  n.setUniform("u_h", area.h);
  n.setUniform("u_px", 1.0F / (unit * m_renderScale));

  LogoFrame eye = frame;
  if (frame.shadow <= 0.0F) {
    eye.eyeY += frame.baseY * 0.4F; // once it sits on the A it moves with it
  }
  setLogoEye(n, eye);
  n.setUniform("u_base", frame.base);
  n.setUniform("u_base_scale", frame.baseScale);
  n.setUniform("u_base_y", frame.baseY);
  n.setUniform("u_draw", frame.draw);
  n.setUniform("u_glow", frame.glow);
  n.setUniform("u_core", frame.core);
  n.setUniform("u_flash", frame.flash);
  n.setUniform("u_dip", frame.dip);
  n.setUniform("u_splay", frame.splay);
  n.setUniform("u_spin", frame.spin);
  n.setUniform("u_form", frame.form);
  n.setUniform("u_tilt", frame.tilt * std::numbers::pi_v<float> / 180.0F);
  n.setUniform("u_squish", frame.squish);
  n.setUniform("u_ring", frame.ring);
  n.setUniform("u_burst", frame.burst);
  n.setUniform("u_kick", frame.kick);
  n.setUniform("u_comet", frame.comet);
  n.setUniform("u_comet_alpha", frame.cometAlpha);
  n.setUniform("u_final", frame.final);
  n.setUniform("u_r0_x", frame.ripples[0].x);
  n.setUniform("u_r0_y", frame.ripples[0].y);
  n.setUniform("u_r0_w", frame.ripples[0].w);
  n.setUniform("u_r0_line", frame.ripples[0].line);
  n.setUniform("u_r0_alpha", frame.ripples[0].alpha);
  n.setUniform("u_r1_x", frame.ripples[1].x);
  n.setUniform("u_r1_y", frame.ripples[1].y);
  n.setUniform("u_r1_w", frame.ripples[1].w);
  n.setUniform("u_r1_line", frame.ripples[1].line);
  n.setUniform("u_r1_alpha", frame.ripples[1].alpha);

  for (std::size_t i = 0; i < m_specks.size(); ++i) {
    RectNode& node = *m_specks[i];
    const bool on = std::cmp_less(i, frame.speckCount);
    node.setVisible(on);
    if (!on) {
      continue;
    }
    const LogoSpeck& speck = frame.specks[i];
    const float r = speck.r * unit;
    const float across = r * 2.0F;
    node.setStyle(RoundedRectStyle{.fill = kSpeck, .radius = Radii(r)});
    node.setPosition(originX + speck.x * unit - r, originY + speck.y * unit - r);
    node.setSize(across, across);
    node.setOpacity(speck.alpha);
  }
}

void LogoMark::drawPeek(const std::optional<LogoPeek>& peek) {
  m_peek->setVisible(peek.has_value());
  if (!peek) {
    return;
  }
  const float unit = m_box.w / kArtSize;
  const float half = kPeekHalf * unit;
  const float across = half * 2.0F;
  const float cx = kLogoPeekX * unit;
  const float cy = peek->top ? peek->inset * unit : m_outputH - peek->inset * unit;
  TextureShaderNode& n = *m_peek;
  n.setTexture(m_sheet->textureId());
  n.setPosition(cx - half, cy - half);
  n.setSize(across, across);
  n.setUniform("u_x", -kPeekHalf);
  n.setUniform("u_y", -kPeekHalf);
  n.setUniform("u_w", 2.0F * kPeekHalf);
  n.setUniform("u_h", 2.0F * kPeekHalf);
  n.setUniform("u_px", 1.0F / (unit * m_renderScale));
  LogoFrame eye;
  eye.eyeX = 0.0F;
  eye.eyeY = 0.0F;
  eye.shadow = 1.0F;
  eye.open = 1.0F;
  eye.lid = peek->lid;
  eye.lookX = peek->lookX;
  eye.lookY = peek->lookY;
  setLogoEye(n, eye);
}
