#include "shell/bar/widgets/live_pill_widget.h"

#include "config/config_service.h"
#include "render/scene/node.h"
#include "shell/live_activity/live_running_face.h"
#include "shell/live_activity.h"
#include "ui/style.h"
#include "tokens/island_center.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

  // The clock, both pills and their gaps take 496; the longest app pill ends at 356 on the start side, a full status row
  // needs less on the end side.
  constexpr float kNarrowestBar = 2.0F * (356.0F + 8.0F) + 496.0F;
  // The same with a symbol of 32 in place of each pill of 160.
  constexpr float kNarrowestDot = kNarrowestBar - 2.0F * (160.0F - 32.0F);

} // namespace

LivePillWidget::LivePillWidget(Side side, Services services, ConfigService& config, wl_output* output, Options options)
    : m_side(side), m_activities(services.activities), m_output(output),
      m_faces(services, config, options, LiveFaces::Hooks{
                                             .changed = [this] { requestUpdate(); },
                                             .panel = [this](std::string_view panel, std::string_view page) {
                                               requestPanelToggle(panel, page);
                                             },
                                         }) {}

LivePillWidget::~LivePillWidget() {
  if (m_animations != nullptr) {
    m_animations->cancelForOwner(this);
  }
}

void LivePillWidget::create() {
  m_view = std::make_unique<LivePlaceView>(
      m_contentScale,
      LivePlaceView::Callbacks{
          .open = [this] { open(); },
          .action = [this] { act(); },
          .hover = [this](bool) { requestUpdate(); }, // the words change to what a press does
          .redraw = [this] { requestRedraw(); },
      },
      LivePlaceView::Form::Pill
  );
  m_view->setAnimationManager(m_animations);
  setRoot(m_view->takeRoot());
  sync();
}

bool LivePillWidget::speaks() const noexcept { return m_view != nullptr && m_view->face().has_value(); }

// A pill that leaves keeps its glass until it has faded.
bool LivePillWidget::vacant() const noexcept { return !speaks() && m_presence <= 0.0F; }

void LivePillWidget::doLayout(Renderer& renderer, float containerWidth, float /*containerHeight*/) {
  if (m_view == nullptr) {
    return;
  }
  // Without room for its words it is a round symbol: as wide as high, and a press opens the card of everything live.
  if (std::exchange(m_dot, containerWidth < kNarrowestBar * m_contentScale) != m_dot) {
    requestUpdate();
  }
  const bool fits = containerWidth >= kNarrowestDot * m_contentScale;
  root()->setVisible(fits);
  root()->setParticipatesInLayout(fits);
  if (!fits) {
    return;
  }
  // The root is the whole pill: the bar gives it no inset of its own.
  place(renderer, std::round(Tokens::sizeControlM * m_contentScale));
}

void LivePillWidget::place(Renderer& renderer, float height) {
  // The bar builds its pills anew on every change of a setting: one that had something to say is simply there.
  const bool first = m_drawn <= 0.0F;
  const float to = width(renderer);
  m_view->layout(renderer, root()->x(), to, height);
  const bool comes = speaks() && !std::exchange(m_there, speaks());
  if (comes && m_presence <= 0.0F && m_drawn > 0.0F && m_animations != nullptr) {
    m_animations->cancel(std::exchange(m_widthId, 0));
    m_drawn = std::min(height, to);
    m_goal = m_drawn;
  }
  if (m_animations == nullptr || m_drawn <= 0.0F || m_dot) {
    if (m_animations != nullptr) {
      m_animations->cancel(std::exchange(m_widthId, 0));
    }
    m_drawn = to;
    m_goal = to;
  } else if (std::abs(to - m_goal) >= 0.5F) {
    m_goal = to;
    m_widthId = m_animations->drive(
        m_widthId, m_drawn, to, Style::spring(to > m_drawn ? Tokens::springMorph : Tokens::springCollapse),
        [this, height](float v) {
          m_drawn = std::max(0.0F, v);
          m_view->holdEnd(m_drawn);
          resizeLaidOut(m_drawn, height);
        },
        [this] {
          m_widthId = 0;
          root()->setClipChildren(false);
        },
        this, 0.0F, Unit::Px
    );
  }
  root()->setClipChildren(m_widthId != 0);
  m_view->holdEnd(m_drawn);
  root()->setSize(m_drawn, height);
  showPresence(!first);
}

void LivePillWidget::showPresence(bool animate) {
  const float to = speaks() ? 1.0F : 0.0F;
  const auto apply = [this](float v) {
    m_presence = std::clamp(v, 0.0F, 1.0F);
    layoutBoundsNode()->setOpacity(m_presence);
  };
  if (m_animations == nullptr || !animate) {
    apply(to);
    return;
  }
  if (m_presenceId == 0 && m_presence == to) {
    return;
  }
  m_presenceId = m_animations->drive(
      m_presenceId, m_presence, to, Style::spring(to > 0.0F ? Tokens::springFade : Tokens::springFadeOut),
      [this, apply](float v) {
        apply(v);
        resizeLaidOut(m_drawn, root()->height()); // the bar fades the island along
      },
      [this] { m_presenceId = 0; }, this
  );
}

float LivePillWidget::width(Renderer& renderer) {
  if (m_dot) {
    return std::round(Tokens::sizeControlM * m_contentScale);
  }
  const float widest = std::round(Tokens::componentIslandCenterRestWidth * m_contentScale);
  if (!speaks()) {
    return m_width > 0.0F ? m_width : widest; // its room stays
  }
  const float words = std::min(widest, m_view->pillWidth(renderer));
  m_width = m_view->hovered() ? std::max(words, m_width) : words; // never away from under the pointer
  return m_width;
}

void LivePillWidget::doUpdate(Renderer& renderer) {
  if (m_view == nullptr) {
    return;
  }
  m_view->setAnimationManager(m_animations);
  sync();
  place(renderer, root()->height());
}

void LivePillWidget::setCovered(bool covered) {
  if (std::exchange(m_covered, covered) != covered) {
    requestUpdate();
  }
}

void LivePillWidget::sync() {
  std::optional<LiveFaces::Shown> shown;
  m_running.clear();
  if (!m_covered) {
    shown = m_side == Side::Left ? m_faces.left() : running();
    if (!shown.has_value() && m_side == Side::Ahead) {
      shown = m_alone ? m_faces.both() : m_faces.ahead();
    }
  }
  m_open = shown.has_value() ? std::move(shown->open) : nullptr;
  m_act = shown.has_value() ? std::move(shown->act) : nullptr;
  if (m_dot && shown.has_value()) {
    m_open = [this] { requestPanelToggle("live"); };
    LivePlaceFace& face = shown->face;
    face.opens = true;
    if (face.tooltip.empty()) {
      face.tooltip = face.subtitle.empty() ? face.title : face.title + " " + face.subtitle;
    }
  }
  if (m_view->show(shown.has_value() ? std::optional(std::move(shown->face)) : std::nullopt)) {
    requestRedraw();
  }
  count();
}

// The next moment the time of a timer reads differently.
void LivePillWidget::count() {
  const LiveActivity* item = m_running.empty() ? nullptr : m_activities->find(m_running);
  const auto wait = item != nullptr ? live_activity::untilNextText(*item, countdown::Clock::now()) : std::nullopt;
  if (!wait.has_value()) {
    m_second.stop();
    return;
  }
  m_second.start(*wait, [this] {
    requestUpdate();
    count(); // a hidden bar takes no update, and must count on when it shows
  });
}

// Calls and recordings live in the clock itself; everything else the user started runs in the pill after it. A timer of
// the user keeps the pill as long as there is one; else the one that shows keeps it until it ends.
std::optional<LiveFaces::Shown> LivePillWidget::running() {
  const LiveActivity* running = nullptr;
  std::size_t waiting = 0;
  if (m_activities != nullptr) {
    for (const LiveActivity& item : m_activities->items()) {
      if (item.overFullscreen || item.since.has_value()) {
        continue;
      }
      if (running == nullptr) {
        running = &item;
      } else {
        ++waiting;
        const bool shows = m_view->face().has_value() && m_view->face()->key == item.key;
        if (item.timers.has_value() || (shows && !running->timers.has_value())) {
          running = &item;
        }
      }
    }
  }
  if (running == nullptr) {
    return std::nullopt;
  }
  m_running = running->key;
  if (m_alone && m_faces.fresh()) {
    ++waiting; // the card has it
  }
  LiveFaces::Shown shown{.face = runningPillFace(*running), .open = {}, .act = running->action};
  shown.face.more = waiting;
  if (waiting > 0) {
    shown.face.opens = true;
    shown.open = [this] { requestPanelToggle("live"); }; // "+1": all of them
  } else if (!running->panel.empty()) {
    shown.open = [this, panel = running->panel] { requestPanelToggle(panel); };
  } else if (running->open) {
    shown.open = [this, open = running->open] { open(m_output); };
  }
  return shown;
}

const Node* LivePillWidget::panelSource(std::string_view panelId) const {
  const LiveActivity* item = m_running.empty() ? nullptr : m_activities->find(m_running);
  return item != nullptr && item->panel == panelId ? root() : nullptr;
}

void LivePillWidget::open() {
  if (const auto open = m_open; open) { // a copy: what it opens can bring a new face, and with it a new action
    open();
    requestUpdate();
  }
}

void LivePillWidget::act() {
  if (const auto act = m_act; act) {
    act();
    requestUpdate();
  }
}

std::string LivePillWidget::describe() const {
  if (!speaks()) {
    return "-";
  }
  const LivePlaceFace& face = *m_view->face();
  return face.title + "|" + face.subtitle + "|" + face.actionGlyph;
}
