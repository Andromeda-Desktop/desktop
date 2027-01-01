#include "shell/agents/agent_panel.h"

#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "shell/agents/agent_text.h"
#include "shell/panel/panel_manager.h"
#include "tokens/agents.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <utility>

namespace {

  const float& kWidth = Tokens::componentAgentsPanelWidth;
  const float& kLargeWidth = Tokens::componentAgentsPanelLargeWidth;
  constexpr float kPictureRatio = 9.0F / 16.0F;
  const float& kPadding = Tokens::spaceP12;

  std::unique_ptr<Label> words(Label** out, std::string text, const Tokens::Type& type, FontWeight weight, ColorRole color,
                               float scale) {
    return ui::label({
        .out = out,
        .text = std::move(text),
        .fontSize = type.size * scale,
        .fontWeight = weight,
        .fontFeatures = "tnum",
        .color = colorSpecFromRole(color),
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
    });
  }

} // namespace

AgentPanel::AgentPanel(Hooks hooks) : m_hooks(std::move(hooks)) {}

// Asked before create().
float AgentPanel::preferredWidth() const {
  return scaled(pendingOpenContext() == kWatchContext ? kLargeWidth : kWidth);
}

float AgentPanel::preferredHeight() const { return scaled(720.0F); }

float AgentPanel::contentPadding() const noexcept { return kPadding; }

float AgentPanel::pictureHeight() const {
  return ((m_large ? kLargeWidth : kWidth) - 2.0F * kPadding) * kPictureRatio * contentScale();
}

void AgentPanel::create() {
  m_large = pendingOpenContext() == kWatchContext;
  const float scale = contentScale();
  const float icon = Tokens::sizeControlL * scale;
  auto root = ui::column({.out = &m_root, .align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * scale});
  root->addChild(ui::row(
      {.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale},
      ui::row(
          {.align = FlexAlign::Center, .justify = FlexJustify::Center, .fill = colorSpecFromRole(ColorRole::Fill2),
           .radius = Style::scaledRadius(Tokens::radiusR12, scale), .width = icon, .height = icon},
          ui::glyph({
              .glyph = "pointer-plus",
              .glyphSize = Tokens::sizeSymbolL * scale,
              .color = colorSpecFromRole(ColorRole::Label1),
          })
      ),
      ui::column(
          {.align = FlexAlign::Stretch, .flexGrow = 1.0F},
          words(&m_name, {}, Tokens::typeHeadline, FontWeight::SemiBold, ColorRole::Label1, scale),
          words(&m_what, {}, Tokens::typeFootnote, FontWeight::Medium, ColorRole::Label2, scale)
      )
  ));
  auto frame = ui::row(
      {.out = &m_frame, .align = FlexAlign::Center, .justify = FlexJustify::Center,
       .fill = colorSpecFromRole(ColorRole::Fill1), .radius = Style::scaledRadius(Tokens::radiusR12, scale), .height = pictureHeight()},
      words(&m_noPicture, i18n::tr("agents.card.no-picture"), Tokens::typeFootnote, FontWeight::Medium, ColorRole::Label2,
            scale)
  );
  frame->addChild(ui::image({
      .out = &m_picture,
      .fit = ImageFit::Contain,
      .radius = Style::scaledRadius(Tokens::radiusR12, scale),
      .visible = false,
      .participatesInLayout = false,
  }));
  root->addChild(std::move(frame));

  const auto button = [scale](Button** out, ButtonVariant variant, std::string text, std::function<void()> run) {
    return ui::button({
        .out = out,
        .text = std::move(text),
        .fontSize = Tokens::typeBody.size * scale,
        .contentAlign = ButtonContentAlign::Center,
        .variant = variant,
        .minHeight = Tokens::sizeControlM * scale,
        .paddingV = 0.0F,
        .radius = Tokens::sizeControlM * scale * 0.5F,
        .flexGrow = 1.0F,
        .onClick = std::move(run),
    });
  };
  root->addChild(
      ui::row(
          {.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale},
          button(
              &m_watch, ButtonVariant::Default, {},
              [this] {
                // The large card is a new size: the panel opens again at it, without this button.
                DeferredCall::callLaterIfAlive(m_alive, [context = m_large ? std::string_view() : kWatchContext] {
                  PanelManager::instance().openPanel(kPanelId, PanelOpenRequest{.context = context});
                });
              }
          ),
          button(
              &m_takeOver, ButtonVariant::Default, i18n::tr("agents.card.take-over"),
              [this] {
                m_hooks.takeOver(m_agent);
                DeferredCall::callLaterIfAlive(m_alive, [] { PanelManager::instance().closePanelById(kPanelId); });
              }
          ),
          button(
              &m_pause, ButtonVariant::Default, {},
              [this] {
                if (const agents::Agent* agent = m_hooks.list().find(m_agent)) {
                  m_hooks.pause(m_agent, agent->state == agents::State::Running);
                }
              }
          ),
          button(nullptr, ButtonVariant::Destructive, i18n::tr("agents.card.stop"), [this] { m_hooks.stop(m_agent); })
      )
  );
  root->addChild(ui::column({.out = &m_others, .align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * scale}));
  auto keys = words(nullptr, i18n::tr("agents.card.keys"), Tokens::typeCaption, FontWeight::Medium, ColorRole::Label2, scale);
  keys->setTextAlign(TextAlign::Center);
  root->addChild(std::move(keys));
  showOthers();
  setRoot(std::move(root));
}

void AgentPanel::onOpen(std::string_view /*context*/) {
  m_open = true;
  const auto active = m_hooks.list().active();
  const bool kept = std::ranges::contains(active, m_agent, [](const agents::Agent* agent) { return agent->id; });
  select(kept ? m_agent : active.empty() ? std::string() : active.front()->id);
}

void AgentPanel::onClose() {
  m_open = false;
  m_second.stop();
  m_hooks.pictures({}, 0, nullptr);
  m_png.clear();
  m_shownOthers.clear();
  clearReleasedRoot();
  m_root = nullptr;
}

void AgentPanel::select(const std::string& agent) {
  m_agent = agent;
  m_png.clear();
  if (m_picture != nullptr) {
    m_picture->setVisible(false);
    m_noPicture->setVisible(true);
  }
  if (!agent.empty()) {
    const float width = (m_large ? kLargeWidth : kWidth) * 2.0F;
    m_hooks.pictures(agent, static_cast<int>(width * width * kPictureRatio), [this](std::string png) {
      m_png = std::move(png);
      PanelManager::instance().refreshPanel(kPanelId);
    });
  }
  tick();
  PanelManager::instance().refreshPanel(kPanelId);
}

void AgentPanel::tick() {
  m_second.start(std::chrono::seconds(1), [this] {
    if (m_open) {
      PanelManager::instance().refreshPanel(kPanelId);
      tick();
    }
  });
}

void AgentPanel::refresh() {
  if (!m_open) {
    return;
  }
  const auto active = m_hooks.list().active();
  if (active.empty()) {
    DeferredCall::callLaterIfAlive(m_alive, [] { PanelManager::instance().closePanelById(kPanelId); });
  } else if (!std::ranges::contains(active, m_agent, [](const agents::Agent* agent) { return agent->id; })) {
    select(active.front()->id);
  } else {
    PanelManager::instance().refreshPanel(kPanelId);
  }
}

// An empty list keeps no gap.
void AgentPanel::showOthers() {
  m_others->setVisible(!m_shownOthers.empty());
  m_others->setParticipatesInLayout(!m_shownOthers.empty());
}

void AgentPanel::fillOthers() {
  std::vector<agents::Agent> others;
  for (const agents::Agent* agent : m_hooks.list().active()) {
    if (agent->id != m_agent) {
      others.push_back(*agent);
      others.back().since.reset(); // each list counts it anew
    }
  }
  if (others == m_shownOthers) {
    return;
  }
  m_shownOthers = std::move(others);
  while (!m_others->children().empty()) {
    (void)m_others->removeChild(m_others->children().back().get());
  }
  const float scale = contentScale();
  for (const agents::Agent& agent : m_shownOthers) {
    m_others->addChild(ui::column(
        {.align = FlexAlign::Stretch, .justify = FlexJustify::Center, .paddingH = Tokens::spaceP12 * scale,
         .fill = colorSpecFromRole(ColorRole::Fill1), .radius = Style::scaledRadius(Tokens::radiusR12, scale),
         .height = Tokens::sizeRowTwoCompact * scale,
         .onClick = [this, id = agent.id] { DeferredCall::callLaterIfAlive(m_alive, [this, id] { select(id); }); },
         .hoverFill = colorSpecFromRole(ColorRole::Fill2)},
        words(nullptr, agent.name, Tokens::typeHeadline, FontWeight::SemiBold, ColorRole::Label1, scale),
        words(nullptr, agents::statusText(agent, agent.app),Tokens::typeFootnote, FontWeight::Medium, ColorRole::Label2, scale)
    ));
  }
  showOthers();
  PanelManager::instance().requestLayout();
}

float AgentPanel::measureContentHeight(Renderer& renderer, float contentWidth) {
  if (m_root == nullptr) {
    return 0.0F;
  }
  m_frame->setMinHeight(pictureHeight());
  m_frame->setMaxHeight(pictureHeight());
  m_root->setSize(contentWidth, 0.0F);
  LayoutConstraints constraints;
  constraints.setExactWidth(contentWidth);
  return m_root->measure(renderer, constraints).height;
}

void AgentPanel::doLayout(Renderer& renderer, float width, float height) {
  if (m_root == nullptr) {
    return;
  }
  // On a short screen the picture gives way, never the buttons under it.
  if (const float over = measureContentHeight(renderer, width) - height; over > 0.0F) {
    const float left = std::max(0.0F, pictureHeight() - over);
    m_frame->setMinHeight(left);
    m_frame->setMaxHeight(left);
  }
  m_root->setSize(width, height);
  m_root->layout(renderer);
  m_picture->setPosition(0.0F, 0.0F);
  m_picture->setSize(m_frame->width(), m_frame->height());
}

void AgentPanel::doUpdate(Renderer& renderer) {
  const agents::Agent* agent = m_root != nullptr ? m_hooks.list().find(m_agent) : nullptr;
  if (agent == nullptr || !agent->scope.has_value()) {
    return;
  }
  m_name->setText(agent->name);
  m_what->setText(agents::statusText(*agent, agent->app));
  m_watch->setText(i18n::tr(m_large ? "agents.card.smaller" : "agents.card.watch"));
  m_pause->setText(agents::pauseText(agent->state));
  const bool taken = agent->state == agents::State::Taken;
  const bool takeable = m_large && !taken && agent->scope == agents::Scope::Separate;
  m_takeOver->setVisible(takeable);
  m_takeOver->setParticipatesInLayout(takeable);
  if (taken) {
    m_picture->setVisible(false);
    m_noPicture->setVisible(true);
  }
  if (const std::string png = std::exchange(m_png, {}); !png.empty()) {
    const bool shown = m_picture->setSourceBytes(
        renderer, reinterpret_cast<const std::uint8_t*>(png.data()), png.size()
    );
    m_picture->setVisible(shown);
    m_noPicture->setVisible(!shown);
  }
  fillOthers();
}
