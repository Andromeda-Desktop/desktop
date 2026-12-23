#include "scene/launch_feedback.h"

#include "config/config.h"
#include "output/output.h"
#include "overview/app_icons.h"
#include "scene/text_buffer.h"
#include "server/server.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace andromeda {

  namespace {
    constexpr double kTravelScale = 1.5;   // the icon at the target, relative to its size in the dock or launcher
    constexpr double kBreathAmount = 0.05; // scale swing while the app starts
    constexpr double kBreathPeriodMs = 1100.0;
    constexpr double kExitGrowth = 1.2; // extra scale when the window replaces the icon
  } // namespace

  LaunchFeedback::LaunchFeedback(
      Server& server, Output* output, wlr_scene_tree* parent, ov::AppIcons& icons, std::string appId,
      const wlr_box& from, const wlr_box& area
  )
      : m_server(&server), m_output(output), m_icons(&icons), m_appId(std::move(appId)), m_from(from),
        m_targetX(area.x + area.width / 2.0), m_targetY(area.y + area.height / 2.0),
        m_moves(config().animation.enabled && !config().appearance.reduceMotion) {
    m_iconPx = rasterPixels(
        m_from.width * kTravelScale * (1.0 + kBreathAmount), rasterScale(m_output != nullptr ? m_output->wlr() : nullptr)
    );
    m_tree = wlr_scene_tree_create(parent);
    m_node = wlr_scene_buffer_create(m_tree, nullptr);
    if (m_moves) {
      m_alpha.snap(1.0);
      m_travel.steerSpring(1.0, motionSpring(Tokens::springOpen));
    } else {
      m_travel.snap(1.0);
      if (config().animation.enabled) {
        m_alpha.steerSpring(1.0, motionSpring(Tokens::springFade));
      } else {
        m_alpha.snap(1.0);
      }
    }
    m_iconListener = m_icons->subscribe([this] {
      loadIcon();
      if (m_output != nullptr) {
        m_output->requestFrame();
      }
    });
    loadIcon();
    apply(0.0);
    m_server->registerAnimatable(this);
    if (m_output != nullptr) {
      m_output->scheduleFullFrame();
    }
  }

  LaunchFeedback::~LaunchFeedback() {
    m_icons->unsubscribe(m_iconListener);
    m_server->unregisterAnimatable(this);
    wlr_scene_node_destroy(&m_tree->node);
  }

  void LaunchFeedback::loadIcon() {
    if (m_node->buffer != nullptr) {
      return;
    }
    if (wlr_buffer* icon = m_icons->get(m_appId, m_iconPx); icon != nullptr) {
      wlr_scene_buffer_set_buffer(m_node, icon);
    }
  }

  void LaunchFeedback::finish() {
    if (m_finishing) {
      return;
    }
    m_finishing = true;
    if (config().animation.enabled) {
      m_exit.steerSpring(1.0, motionSpring(Tokens::springOpen));
      m_alpha.steerSpring(0.0, motionSpring(Tokens::springFadeOut));
    } else {
      m_alpha.snap(0.0);
    }
    if (m_output != nullptr) {
      m_output->scheduleFullFrame();
    }
  }

  bool LaunchFeedback::finished() const { return m_finishing && !m_alpha.animating(); }

  bool LaunchFeedback::breathing() const { return m_moves && !m_travel.animating() && !m_finishing; }

  bool LaunchFeedback::hasActiveAnimations() const {
    return !finished() && (m_travel.animating() || m_alpha.animating() || breathing());
  }

  wlr_box LaunchFeedback::box() const {
    const wlr_fbox exact = exactBox();
    return {
        static_cast<int>(std::lround(exact.x)), static_cast<int>(std::lround(exact.y)),
        std::max(1, static_cast<int>(std::lround(exact.width))), std::max(1, static_cast<int>(std::lround(exact.height)))
    };
  }

  wlr_fbox LaunchFeedback::exactBox() const {
    const double travel = m_travel.current();
    const wlr_box screen = m_output != nullptr ? m_output->layoutBox() : wlr_box{};
    const double pixels = m_output != nullptr ? m_output->wlr()->scale : 1.0;
    const auto axis = [&](int from, int size, double target, int origin) {
      const double start = from + size / 2.0;
      const double centre = std::round((start + (target - start) * travel - origin) * pixels);
      const double half = std::max(1.0, std::round(size * m_scale * pixels / 2.0));
      return std::pair{origin + (centre - half) / pixels, 2.0 * half / pixels};
    };
    const auto [x, width] = axis(m_from.x, m_from.width, m_targetX, screen.x);
    const auto [y, height] = axis(m_from.y, m_from.height, m_targetY, screen.y);
    return {x, y, width, height};
  }

  bool LaunchFeedback::tickAnimations(double nowMsec) {
    if (m_travel.tick(nowMsec)) {
      static_cast<void>(m_travel.finishSpringTail(std::hypot(m_targetX - m_from.x, m_targetY - m_from.y)));
    }
    if (m_alpha.tick(nowMsec)) {
      static_cast<void>(m_alpha.finishSpringTail(255.0));
    }
    m_exit.tick(nowMsec);
    apply(nowMsec);
    return hasActiveAnimations();
  }

  void LaunchFeedback::apply(double nowMsec) {
    double scale = 1.0 + (kTravelScale - 1.0) * m_travel.current();
    if (breathing() && m_breathStartMsec < 0.0 && nowMsec > 0.0) {
      m_breathStartMsec = nowMsec;
    }
    if (m_breathStartMsec >= 0.0) {
      const double phase = (nowMsec - m_breathStartMsec) / kBreathPeriodMs * 2.0 * std::numbers::pi;
      scale *= 1.0 + kBreathAmount * std::sin(phase);
    }
    if (m_moves) {
      scale *= 1.0 + kExitGrowth * m_exit.current();
    }
    m_scale = scale;

    const wlr_fbox exact = exactBox();
    const int left = static_cast<int>(std::floor(exact.x));
    const int top = static_cast<int>(std::floor(exact.y));
    int parentX = 0;
    int parentY = 0;
    wlr_scene_node_coords(&m_tree->node.parent->node, &parentX, &parentY);
    wlr_scene_node_set_position(&m_tree->node, left - parentX, top - parentY);
    wlr_scene_buffer_set_dest_size(
        m_node, static_cast<int>(std::ceil(exact.x + exact.width)) - left,
        static_cast<int>(std::ceil(exact.y + exact.height)) - top
    );
    const wlr_fbox local{exact.x - left, exact.y - top, exact.width, exact.height};
    wlr_scene_buffer_set_exact_box(m_node, &local);
    wlr_scene_buffer_set_opacity(m_node, static_cast<float>(std::clamp(m_alpha.current(), 0.0, 1.0)));
  }

} // namespace andromeda
