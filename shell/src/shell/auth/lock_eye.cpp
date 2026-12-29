#include "shell/auth/lock_eye.h"

#include "core/files/resource_paths.h"
#include "render/animation/motion_service.h"
#include "render/core/renderer.h"
#include "render/scene/node.h"
#include "render/scene/texture_shader_node.h"
#include "shell/auth/logo_mark.h"
#include "shell/auth/logo_shader.h"
#include "ui/controls/image.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <utility>

namespace {

  // The eye's middle, in from the edge it peeks over: out of sight with its shadow, and up.
  constexpr float kAway = -78.0F;
  constexpr float kUp = 40.0F;
  // What the shader's rect covers around the eye.
  constexpr float kHalf = 170.0F;
  constexpr float kShakeTravel = 15.0F;
  constexpr float kShakeTurn = 5.0F;

  bool still() { return MotionService::instance().reduced() || !MotionService::instance().enabled(); }

} // namespace

double LockEye::nowMs() const {
  if (m_clock) {
    return m_clock();
  }
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void LockEye::build(Node& parent, AnimationManager& animations) {
  m_animations = &animations;
  m_upAnim = m_shutAnim = m_smileAnim = m_lidAnim = m_lookXAnim = m_lookYAnim = m_shakeAnim = 0;
  m_mind = {};
  m_shown = {};
  m_arrivals = 0;
  m_up = m_shut = m_smile = m_lookX = m_lookY = m_shake = 0.0F;
  m_lid = 1.0F;
  m_timer.stop();
  m_root = parent.addChild(std::make_unique<Node>());
  m_root->setHitTestVisible(false);
  auto sheet = std::make_unique<Image>();
  sheet->setVisible(false);
  sheet->setAsyncReadyCallback([this] { apply(); });
  m_sheet = static_cast<Image*>(m_root->addChild(std::move(sheet)));
  auto eye = std::make_unique<TextureShaderNode>();
  eye->setFragment(kLogoPeekShader);
  m_eye = static_cast<TextureShaderNode*>(m_root->addChild(std::move(eye)));
  m_root->setVisible(false);
}

void LockEye::layout(
    Renderer& renderer, const AuthPlacement& place, float outputW, float scale, const Input& input
) {
  m_enabled = input.enabled;
  if (!m_enabled) {
    m_arrivals = input.arrivals;
    hide();
    return;
  }
  m_place = place;
  m_outputW = outputW;
  m_scale = scale;
  m_unit = lockEyeUnit(place.outputH, scale);
  m_renderScale = std::max(0.1F, renderer.renderScale());
  m_ownerMessage = input.ownerMessage;
  m_sheet->load(renderer, paths::assetPath("logo-motion.webp").string(), {.mipmap = true});
  const double now = nowMs();
  m_mind.setLimits(still(), input.idle, now);
  if (std::exchange(m_arrivals, input.arrivals) != input.arrivals) {
    m_mind.arrive(now);
  }
  m_mind.typing(input.typing, now);
  follow();
  apply();
}

void LockEye::hide() {
  m_mind.hide();
  m_timer.stop();
  m_shown = m_mind.pose();
  if (m_animations != nullptr && m_root != nullptr) {
    m_animations->cancelForOwner(m_root);
    m_upAnim = m_shutAnim = m_smileAnim = m_lidAnim = m_lookXAnim = m_lookYAnim = m_shakeAnim = 0;
    m_up = m_shut = m_smile = m_shake = 0.0F;
    m_lid = 1.0F;
    m_root->setVisible(false);
  }
}

void LockEye::lookAt(float x, float y) {
  if (!m_enabled) {
    return;
  }
  m_pointerX = x;
  m_pointerY = y;
  std::optional<EyePlace> beside;
  for (const EyePlace place : {EyePlace::BottomLeft, EyePlace::TopLeft, EyePlace::BottomRight}) {
    const EyeSpot spot = lockEyeSpot(place, m_place, m_outputW, m_scale, m_ownerMessage);
    if (std::hypot(x - spot.x, y - (spot.top ? 0.0F : m_place.outputH)) < 200.0F * m_scale) {
      beside = place;
    }
  }
  m_mind.pointer(beside, nowMs());
  follow();
  if (m_shown.up && m_shown.look == EyeLook::Pointer) {
    aim();
  }
}

void LockEye::playRejected() {
  if (m_enabled) {
    m_mind.reject(nowMs());
    follow();
  }
}

void LockEye::playAccepted() {
  if (m_enabled) {
    m_mind.accept(nowMs());
    follow();
  }
}

void LockEye::wake() {
  m_mind.advance(nowMs());
  follow();
  if (m_onMove) {
    m_onMove();
  }
}

void LockEye::follow() {
  if (const auto at = m_mind.wakeAt(); at.has_value()) {
    // Rounded up: a timer that ends early would find nothing to do and run again.
    const double wait = std::max(0.0, std::ceil(*at - nowMs()));
    m_timer.start(std::chrono::milliseconds(static_cast<std::int64_t>(wait)), [this] { wake(); });
  } else {
    m_timer.stop();
  }
  const EyePose& pose = m_mind.pose();
  const EyePose was = std::exchange(m_shown, pose);
  if (pose.up) {
    m_nextSpot = lockEyeSpot(pose.place, m_place, m_outputW, m_scale, m_ownerMessage);
  }
  if (pose.up != was.up || (pose.up && m_nextSpot != m_spot)) {
    rise(pose.up);
  }
  if (pose.shut != was.shut) {
    moveTo(m_shutAnim, m_shut, pose.shut ? 1.0F : 0.0F);
  }
  if (pose.smile != was.smile) {
    moveTo(m_smileAnim, m_smile, pose.smile ? 1.0F : 0.0F);
  }
  if (pose.up && (pose.look != was.look || !was.up || pose.place != was.place)) {
    aim();
  }
  if (pose.blinks != was.blinks) {
    blink();
  }
  if (pose.shakes != was.shakes) {
    shake();
  }
}

void LockEye::rise(bool up) {
  const auto setter = [this](float v) {
    m_up = v;
    apply();
  };
  const bool fades = still();
  if (up && m_nextSpot != m_spot) {
    if (m_up > 0.02F) {
      // It goes down where it is first, and comes up at the other place.
      m_upAnim = m_animations->drive(
          m_upAnim, m_up, 0.0F, Style::spring(Tokens::springFadeOut), setter,
          [this] {
            m_upAnim = 0;
            m_up = 0.0F;
            if (m_shown.up) {
              rise(true);
            }
          },
          m_root
      );
      return;
    }
    m_spot = m_nextSpot;
    aim();
  }
  const auto& spring = fades ? (up ? Tokens::springFade : Tokens::springFadeOut)
      : up                   ? Tokens::springMorph
      : m_shown.smile        ? Tokens::springMove
                             : Tokens::springClose;
  m_upAnim = m_animations->drive(
      m_upAnim, m_up, up ? 1.0F : 0.0F, Style::spring(spring), setter,
      [this, up] {
        m_upAnim = 0;
        m_up = up ? 1.0F : 0.0F;
        apply();
      },
      m_root, 0.0F, fades ? Threshold(Unit::Opacity) : Threshold::px((kUp - kAway) * m_unit)
  );
}

void LockEye::moveTo(AnimationManager::Id& id, float& value, float target) {
  // Out of sight, or without motion: it is there when it comes up.
  if (still() || m_up <= 0.0F) {
    m_animations->cancel(id);
    id = 0;
    value = target;
    apply();
    return;
  }
  id = m_animations->drive(
      id, value, target, Style::spring(Tokens::springFade),
      [this, &value](float v) {
        value = v;
        apply();
      },
      [&id] { id = 0; }, m_root
  );
}

void LockEye::aim() {
  EyeGaze gaze;
  const float up = m_spot.top ? 1.0F : -1.0F;
  switch (m_shown.look) {
  case EyeLook::Ahead:
    gaze.y = 4.0F * up;
    break;
  case EyeLook::Left:
    gaze = {.x = -13.0F, .y = 2.0F * up};
    break;
  case EyeLook::Right:
    gaze = {.x = 13.0F, .y = 2.0F * up};
    break;
  case EyeLook::Pointer:
    gaze = lockEyeGaze(m_pointerX - m_spot.x, m_pointerY - middleY(), m_unit);
    break;
  case EyeLook::Field:
    gaze = lockEyeGaze(
        m_place.capsule.x + m_place.capsule.w * 0.5F - m_spot.x,
        m_place.capsule.y + m_place.capsule.h * 0.5F - middleY(), m_unit
    );
    break;
  }
  moveTo(m_lookXAnim, m_lookX, gaze.x);
  moveTo(m_lookYAnim, m_lookY, gaze.y);
}

void LockEye::blink() {
  if (still()) {
    return;
  }
  const auto setter = [this](float v) {
    m_lid = v;
    apply();
  };
  m_lidAnim = m_animations->drive(
      m_lidAnim, m_lid, 0.12F, Style::spring(Tokens::springFadeOut), setter,
      [this, setter] {
        m_lidAnim = m_animations->animateSpring(
            m_lid, 1.0F, Style::spring(Tokens::springFade), setter, [this] { m_lidAnim = 0; }, m_root
        );
      },
      m_root
  );
}

void LockEye::shake() {
  if (still()) {
    return;
  }
  m_animations->cancel(m_shakeAnim);
  // The field's own shake (AuthColumn::playRejected).
  m_shakeAnim = m_animations->animateSpring(
      1.0F, 0.0F, Style::spring(Tokens::springSnap),
      [this](float v) {
        m_shake = v * std::sin((1.0F - v) * 3.0F * 2.0F * std::numbers::pi_v<float>);
        apply();
      },
      [this] {
        m_shakeAnim = 0;
        m_shake = 0.0F;
        apply();
      },
      m_root
  );
}

float LockEye::middleY() const {
  const float inset = kUp * m_unit;
  return m_spot.top ? inset : m_place.outputH - inset;
}

void LockEye::apply() {
  const bool visible = m_enabled && m_up > 0.0F && m_sheet->hasImage();
  m_root->setVisible(visible);
  if (!visible) {
    return;
  }
  const bool fades = still();
  m_root->setOpacity(fades ? std::clamp(m_up, 0.0F, 1.0F) : 1.0F);
  // Shut, it ducks a little.
  const float inset = (fades ? kUp : std::lerp(kAway, kUp, m_up)) - 5.0F * m_shut;
  const float half = kHalf * m_unit;
  const float cx = m_spot.x + kShakeTravel * m_shake * m_unit;
  const float cy = m_spot.top ? inset * m_unit : m_place.outputH - inset * m_unit;
  TextureShaderNode& n = *m_eye;
  n.setTexture(m_sheet->textureId());
  n.setPosition(cx - half, cy - half);
  n.setSize(half * 2.0F, half * 2.0F);
  n.setUniform("u_x", -kHalf);
  n.setUniform("u_y", -kHalf);
  n.setUniform("u_w", 2.0F * kHalf);
  n.setUniform("u_h", 2.0F * kHalf);
  n.setUniform("u_px", 1.0F / (m_unit * m_renderScale));

  LogoFrame eye;
  eye.eyeX = 0.0F;
  eye.eyeY = 0.0F;
  eye.shadow = 1.0F;
  eye.eyeTurn = kShakeTurn * m_shake;
  // First the lids come down, then the line they leave spreads: into the smile, or flat where it shuts its eyes.
  const float closed = std::clamp(m_shut + m_smile, 0.0F, 1.0F);
  eye.lid = m_lid * (1.0F - std::min(1.0F, 2.0F * closed));
  eye.open = 1.0F - std::max(0.0F, 2.0F * closed - 1.0F);
  eye.flat = m_shut <= 0.0F ? 0.0F : m_shut / std::max(m_shut + m_smile, 0.001F);
  eye.lookX = m_lookX * (1.0F - closed);
  eye.lookY = m_lookY * (1.0F - closed);
  setLogoEye(n, eye);
}
