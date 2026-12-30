#include "shell/live_activity/live_panel.h"

#include "compositors/compositor_platform.h"
#include "core/input/key_modifiers.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "shell/live_activity/live_running_face.h"
#include "shell/live_activity.h"
#include "shell/panel/panel_manager.h"
#include "ui/style.h"
#include "tokens/island_center.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  const float& kRowHeight = Tokens::sizeRowTwoCompact;
  constexpr std::size_t kMaxRows = 8;
  const float& kPadding = Tokens::spaceP8;
  const float& kGap = Tokens::spaceP4;
  const float& kGroupGap = Tokens::spaceP12;

} // namespace

LivePanel::LivePanel(LiveFaces::Services services, ConfigService& config, CompositorPlatform& platform)
    : m_activities(services.activities), m_platform(platform),
      m_faces(services, config, {}, LiveFaces::Hooks{
                                        .changed = [] { PanelManager::instance().refreshPanel("live"); },
                                        .panel = [this](std::string_view panel, std::string_view page) {
                                          PanelManager::instance().openPanel(
                                              std::string(panel),
                                              PanelOpenRequest{
                                                  .output = m_platform.preferredInteractiveOutput(), .context = page
                                              }
                                          );
                                        },
                                    }) {}

LivePanel::~LivePanel() = default;

float LivePanel::preferredWidth() const {
  return scaled(2.0F * Tokens::componentIslandCenterRestWidth + 2.0F * kPadding); // a row is as wide as two pills
}

float LivePanel::preferredHeight() const {
  constexpr auto kMost = static_cast<float>(kMaxRows);
  return scaled(kMost * kRowHeight + (kMost - 2.0F) * kGap + kGroupGap + 2.0F * kPadding);
}

float LivePanel::contentPadding() const noexcept { return kPadding; }

void LivePanel::create() {
  auto column = std::make_unique<Node>();
  m_column = column.get();
  setRoot(std::move(column));
  if (m_animations != nullptr) {
    root()->setAnimationManager(m_animations);
  }
  sync();
}

void LivePanel::onOpen(std::string_view /*context*/) {
  m_faces.setMinutes(true);
  count();
}

// The next moment a time in the card reads differently.
void LivePanel::count() {
  using namespace std::chrono_literals;
  std::optional<std::chrono::milliseconds> wait;
  for (const LiveActivity& item : m_activities->items()) {
    if (const auto next = item.since.has_value() ? std::optional(1000ms) : live_activity::untilNextText(item, countdown::Clock::now());
        next.has_value()) {
      wait = std::min(wait.value_or(*next), *next);
    }
  }
  if (!wait.has_value()) {
    m_second.stop();
    return;
  }
  m_second.start(*wait, [this] {
    PanelManager::instance().refreshPanel("live");
    count();
  });
}

void LivePanel::onClose() {
  m_faces.setMinutes(false);
  m_second.stop();
  m_pendingFocus = nullptr;
  m_views.clear();
  m_nodes.clear();
  m_rows.clear();
  m_column = nullptr;
  clearReleasedRoot();
}

InputArea* LivePanel::initialFocusArea() const { return m_views.empty() ? nullptr : m_views.front()->focusArea(); }

bool LivePanel::handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) {
  if (!pressed || preedit || modifiers != 0 || m_views.empty() || (sym != XKB_KEY_Down && sym != XKB_KEY_Up)) {
    return false;
  }
  const auto at = std::ranges::find_if(m_views, [](const auto& view) { return view->hasFocus(); });
  const auto last = m_views.size() - 1;
  std::size_t to = sym == XKB_KEY_Down ? 0 : last;
  if (at != m_views.end()) {
    const auto row = static_cast<std::size_t>(at - m_views.begin());
    to = sym == XKB_KEY_Down ? std::min(row + 1, last) : row - std::min<std::size_t>(row, 1);
  }
  if (InputDispatcher* input = InputDispatcher::owning(m_column); input != nullptr) {
    input->setKeyboardFocus(m_views[to]->focusArea());
  }
  return true;
}

std::vector<LivePanel::Row> LivePanel::rows() {
  std::vector<Row> out;
  if (m_activities != nullptr) {
    for (const LiveActivity& item : m_activities->items()) {
      if (out.size() + 2 == kMaxRows) { // two stay for what was left and what is ahead
        break;
      }
      Row row{.face = runningPlaceFace(item), .open = {}, .act = item.action, .second = item.secondaryAction};
      row.face.secondGlyph = item.secondaryAction ? item.secondaryGlyph : std::string();
      row.face.secondDestructive = item.secondaryDestructive;
      if (!item.panel.empty()) {
        row.open = [this, panel = item.panel] {
          PanelManager::instance().openPanel(panel, PanelOpenRequest{.output = m_platform.preferredInteractiveOutput()});
        };
      } else if (item.open) {
        row.open = [this, open = item.open] { open(m_platform.preferredInteractiveOutput()); };
      }
      out.push_back(std::move(row));
    }
  }
  m_running = out.size();
  for (auto shown : {m_faces.left(), m_faces.ahead()}) {
    if (shown.has_value()) {
      LiveFaces::Shown two = LiveFaces::twoLines(*std::move(shown));
      out.push_back({.face = std::move(two.face), .open = std::move(two.open), .act = std::move(two.act), .second = {}});
    }
  }
  return out;
}

void LivePanel::sync() {
  if (m_column == nullptr) {
    return;
  }
  m_rows = rows();
  bool counted = false;
  while (m_views.size() > m_rows.size()) {
    if (m_views.back()->hasFocus() && !m_rows.empty()) {
      m_pendingFocus = m_views[m_rows.size() - 1]->focusArea();
    }
    m_column->removeChild(m_nodes.back());
    m_nodes.pop_back();
    m_views.pop_back();
    counted = true;
  }
  while (m_views.size() < m_rows.size()) {
    const std::size_t row = m_views.size();
    auto view = std::make_unique<LivePlaceView>(
        m_contentScale,
        LivePlaceView::Callbacks{
            .open = [this, row] { press(row, &Row::open); },
            .action = [this, row] { press(row, &Row::act); },
            .second = [this, row] { press(row, &Row::second); },
            .hover = {},
            .redraw = [this] {
              if (m_column != nullptr) {
                m_column->markPaintDirty();
              }
            },
        }
    );
    view->takeKeys();
    view->setAnimationManager(m_animations);
    m_nodes.push_back(m_column->addChild(view->takeRoot()));
    m_views.push_back(std::move(view));
    counted = true;
  }
  for (std::size_t i = 0; i < m_rows.size(); ++i) {
    if (m_views[i]->show(m_rows[i].face)) {
      m_column->markLayoutDirty();
    }
  }
  if (counted) {
    m_column->markLayoutDirty();
  }
}

void LivePanel::press(std::size_t row, std::function<void()> Row::* what) {
  if (row >= m_rows.size()) {
    return;
  }
  const auto action = m_rows[row].*what; // a copy: the action can end the thing its row shows
  if (!action) {
    return;
  }
  if (what == &Row::open) {
    PanelManager::instance().close(); // what opens takes the card's place
    action();
    return;
  }
  action();
  PanelManager::instance().refreshPanel("live");
}

float LivePanel::rowsHeight() const {
  if (m_rows.empty()) {
    return 0.0F;
  }
  const auto count = static_cast<float>(m_rows.size());
  const float group = m_running > 0 && m_running < m_rows.size() ? kGroupGap - kGap : 0.0F;
  return std::round((count * kRowHeight + (count - 1.0F) * kGap + group) * m_contentScale);
}

float LivePanel::measureContentHeight(Renderer& /*renderer*/, float /*contentWidth*/) { return rowsHeight(); }

void LivePanel::doLayout(Renderer& renderer, float width, float /*height*/) {
  if (m_column == nullptr) {
    return;
  }
  m_column->setSize(width, rowsHeight());
  float y = 0.0F;
  for (std::size_t i = 0; i < m_views.size(); ++i) {
    m_views[i]->layout(renderer, 0.0F, width, std::round(kRowHeight * m_contentScale));
    m_nodes[i]->setPosition(0.0F, std::round(y));
    y += (kRowHeight + (i + 1 == m_running ? kGroupGap : kGap)) * m_contentScale;
  }
}

void LivePanel::doUpdate(Renderer& /*renderer*/) {
  sync();
  count();
}

std::string LivePanel::describe() const {
  std::string out;
  for (const Row& row : m_rows) {
    out += out.empty() ? "" : "\n";
    out += row.face.title + "|" + row.face.subtitle + "|" + row.face.secondGlyph + "|" + row.face.actionGlyph;
  }
  return out;
}
