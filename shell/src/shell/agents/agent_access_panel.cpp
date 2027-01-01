#include "shell/agents/agent_access_panel.h"

#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "shell/panel/panel_manager.h"
#include "tokens/agents.h"
#include "tokens/dialog.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/checkbox.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/file_utils.h"

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <span>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  const float& kWidth = Tokens::componentAgentsAccessWidth;
  const float& kPictureHeight = Tokens::componentAgentsAccessPictureHeight;
  constexpr std::size_t kMostWindows = 8;
  constexpr std::array kScopes = {agents::Scope::Separate, agents::Scope::Windows, agents::Scope::All};

  const float& kPadding = Tokens::componentDialogAlertPadding;

  float cardWidth() { return (kWidth - 2.0F * kPadding - 2.0F * Tokens::spaceP8) / 3.0F; }

  const char* key(agents::Scope scope) {
    switch (scope) {
    case agents::Scope::Separate: return "separate";
    case agents::Scope::Windows: return "windows";
    case agents::Scope::All: return "all";
    }
    std::unreachable();
  }

  // One little window of a picture; the agent works in the marked ones.
  struct Little {
    float x, y, width, height;
    bool marked;
  };

  std::span<const Little> littles(agents::Scope scope) {
    static constexpr std::array kSeparate = {Little{12, 14, 60, 44, false}, Little{62, 26, 66, 46, true}};
    static constexpr std::array kWindows = {Little{14, 12, 62, 46, false}, Little{64, 28, 66, 46, true}};
    static constexpr std::array kAll = {Little{12, 12, 62, 46, true}, Little{80, 28, 48, 46, true}};
    switch (scope) {
    case agents::Scope::Separate: return kSeparate;
    case agents::Scope::Windows: return kWindows;
    case agents::Scope::All: return kAll;
    }
    std::unreachable();
  }

  std::unique_ptr<Node> scopePicture(agents::Scope scope, float scale) {
    const float width = cardWidth() - 2.0F * Tokens::spaceP12;
    auto root = ui::node({.width = width * scale, .height = kPictureHeight * scale});
    root->addChild(ui::box({
        .fill = colorSpecFromRole(ColorRole::Fill2),
        .radius = Style::scaledRadius(Tokens::radiusR8, scale),
        .width = width * scale,
        .height = kPictureHeight * scale,
    }));
    for (const Little& little : littles(scope)) {
      auto window = ui::box({
          .fill = colorSpecFromRole(ColorRole::Popover),
          .border = colorSpecFromRole(little.marked ? ColorRole::Accent : ColorRole::Stroke),
          .borderWidth = (little.marked ? 2.0F : 1.0F) * scale,
          .radius = Style::scaledRadius(Tokens::radiusR4, scale),
          .width = little.width * scale,
          .height = little.height * scale,
      });
      window->setPosition(little.x * scale, little.y * scale);
      root->addChild(std::move(window));
    }
    const Little& last = littles(scope).back();
    auto pointer = ui::glyph({
        .glyph = "pointer-filled",
        .glyphSize = Tokens::sizeSymbol * scale,
        .color = colorSpecFromRole(ColorRole::Accent),
    });
    pointer->setPosition((last.x + last.width * 0.5F) * scale, (last.y + last.height * 0.45F) * scale);
    root->addChild(std::move(pointer));
    return root;
  }

  std::unique_ptr<Label> words(Label** out, std::string text, const Tokens::Type& type, FontWeight weight, ColorRole color,
                               float scale, int lines, TextAlign align) {
    return ui::label({
        .out = out,
        .text = std::move(text),
        .fontSize = type.size * scale,
        .fontWeight = weight,
        .color = colorSpecFromRole(color),
        .maxLines = lines,
        .textAlign = align,
    });
  }

} // namespace

AgentAccessPanel::AgentAccessPanel(Hooks hooks) : m_hooks(std::move(hooks)) {}

float AgentAccessPanel::preferredWidth() const { return scaled(kWidth); }

float AgentAccessPanel::preferredHeight() const { return scaled(720.0F); }

float AgentAccessPanel::contentPadding() const noexcept { return kPadding; }

void AgentAccessPanel::create() {
  const float scale = contentScale();
  auto root = ui::column({.out = &m_root, .align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * scale});

  auto focus = ui::inputArea({});
  focus->setFocusable(true);
  focus->setVisible(false);
  m_focus = static_cast<InputArea*>(root->addChild(std::move(focus)));

  const float icon = Tokens::sizeControlL * scale;
  root->addChild(ui::column(
      {.align = FlexAlign::Center, .gap = Tokens::spaceP4 * scale},
      ui::row(
          {.align = FlexAlign::Center, .justify = FlexJustify::Center, .fill = colorSpecFromRole(ColorRole::Fill2),
           .radius = Style::scaledRadius(Tokens::radiusR12, scale), .width = icon, .height = icon},
          ui::glyph({
              .glyph = "pointer-plus",
              .glyphSize = Tokens::sizeSymbolL * scale,
              .color = colorSpecFromRole(ColorRole::Label1),
          })
      ),
      words(&m_title, {}, Tokens::typeTitle2, FontWeight::SemiBold, ColorRole::Label1, scale, 2, TextAlign::Center),
      words(&m_from, {}, Tokens::typeFootnote, FontWeight::Medium, ColorRole::Label2, scale, 1, TextAlign::Center)
  ));

  root->addChild(ui::column(
      {.out = &m_saysBox, .align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * scale,
       .paddingV = Tokens::spaceP12 * scale, .paddingH = Tokens::spaceP16 * scale,
       .fill = colorSpecFromRole(ColorRole::Fill1), .radius = Style::scaledRadius(Tokens::radiusR12, scale)},
      words(nullptr, i18n::tr("agents.access.own-words"), Tokens::typeCaption, FontWeight::Medium, ColorRole::Label2, scale,
            1, TextAlign::Start),
      words(&m_says, {}, Tokens::typeParagraph, FontWeight::Medium, ColorRole::Label1, scale, 4, TextAlign::Start)
  ));

  auto cards = ui::row({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale});
  for (std::size_t i = 0; i < kScopes.size(); ++i) {
    const agents::Scope scope = kScopes[i];
    const std::string name = std::string("agents.access.") + key(scope);
    cards->addChild(ui::column(
        {.out = &m_cards[i], .align = FlexAlign::Center, .gap = Tokens::spaceP4 * scale,
         .padding = Tokens::spaceP12 * scale, .radius = Style::scaledRadius(Tokens::radiusR16, scale), .width = cardWidth() * scale,
         .onClick = [this, scope] {
           m_touched = true;
           choose(scope);
         }},
        scopePicture(scope, scale),
        words(nullptr, i18n::tr(name), Tokens::typeHeadline, FontWeight::SemiBold, ColorRole::Label1, scale, 1,
              TextAlign::Center),
        words(nullptr, i18n::tr(name + "-hint"), Tokens::typeFootnote, FontWeight::Medium, ColorRole::Label2, scale, 2,
              TextAlign::Center)
    ));
  }
  root->addChild(ui::column(
      {.out = &m_wherePage, .align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * scale}, std::move(cards),
      words(nullptr, i18n::tr("agents.access.as-you"), Tokens::typeFootnote, FontWeight::Medium, ColorRole::Label2, scale, 2,
            TextAlign::Center)
  ));
  root->addChild(ui::column(
      {.out = &m_windowsPage, .align = FlexAlign::Stretch, .visible = false, .participatesInLayout = false},
      ui::column({.out = &m_windowRows, .align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * scale})
  ));

  const auto button = [scale](Button** out, ButtonVariant variant, std::string text, std::function<void()> run) {
    return ui::button({
        .out = out,
        .text = std::move(text),
        .fontSize = Tokens::typeBody.size * scale,
        .variant = variant,
        .minWidth = Tokens::componentDialogButtonMinWidth * scale,
        .minHeight = Tokens::sizeControlL * scale,
        .paddingV = 0.0F,
        .paddingH = Tokens::spaceP20 * scale,
        .radius = Tokens::sizeControlL * scale * 0.5F,
        .onClick = std::move(run),
    });
  };
  root->addChild(ui::row(
      {.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale},
      ui::row(
          {.out = &m_rememberRow, .align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale},
          ui::checkbox({.out = &m_remember, .checked = false, .scale = scale, .onChange = [this](bool) { m_touched = true; }}),
          words(nullptr, i18n::tr("agents.access.remember"), Tokens::typeBody, FontWeight::Medium, ColorRole::Label1, scale,
                1, TextAlign::Start)
      ),
      ui::spacer(), button(&m_refuse, ButtonVariant::Default, {}, [this] { back(); }),
      button(&m_allow, ButtonVariant::Primary, {}, [this] { next(); })
  ));
  setRoot(std::move(root));
  choose(m_scope);
  show(m_page);
}

void AgentAccessPanel::onOpen(std::string_view /*context*/) {
  const agents::Agent* asking = m_hooks.list().asking();
  m_agent = asking != nullptr ? asking->id : std::string();
  m_picked.clear();
  m_touched = false;
  if (m_root != nullptr) {
    m_remember->setChecked(false);
    choose(agents::Scope::Separate);
    show(Page::Where);
  }
}

// An answer empties m_agent before it closes the sheet.
void AgentAccessPanel::onCloseStarted() {
  if (const std::string agent = std::exchange(m_agent, {}); !agent.empty()) {
    m_hooks.dismiss(agent);
  }
}

void AgentAccessPanel::onClose() {
  onCloseStarted();
  clearReleasedRoot();
  m_root = nullptr;
  m_focus = nullptr;
  m_shownWindows.clear();
  m_page = Page::Where;
  m_scope = agents::Scope::Separate;
  m_hooks.closed();
}

void AgentAccessPanel::choose(agents::Scope scope) {
  m_scope = scope;
  for (std::size_t i = 0; i < kScopes.size(); ++i) {
    const bool on = kScopes[i] == scope;
    m_cards[i]->setFill(colorSpecFromRole(ColorRole::Lens, on ? 1.0F : 0.0F));
    m_cards[i]->setBorder(colorSpecFromRole(ColorRole::LensEdge, on ? 1.0F : 0.0F), 1.0F);
  }
  // A remembered yes covers only the agent's own desktop.
  m_rememberRow->setVisible(scope == agents::Scope::Separate);
  m_allow->setText(i18n::tr(scope == agents::Scope::Windows ? "agents.access.pick" : "agents.access.allow"));
  PanelManager::instance().requestLayout();
}

void AgentAccessPanel::show(Page page) {
  m_page = page;
  const bool where = page == Page::Where;
  for (const auto& [node, shown] : {std::pair{m_wherePage, where}, std::pair{m_windowsPage, !where}}) {
    node->setVisible(shown);
    node->setParticipatesInLayout(shown);
  }
  m_refuse->setText(i18n::tr(where ? "agents.access.refuse" : "agents.access.back"));
  if (where) {
    choose(m_scope);
    m_allow->setEnabled(true);
  } else {
    m_rememberRow->setVisible(false);
    m_allow->setText(i18n::tr("agents.access.allow"));
    fillWindows();
  }
  PanelManager::instance().requestLayout();
}

void AgentAccessPanel::fillWindows() {
  const float scale = contentScale();
  m_shownWindows = m_hooks.list().windows;
  std::erase_if(m_picked, [this](const std::string& id) {
    return !std::ranges::contains(m_shownWindows, id, &agents::Window::id);
  });
  while (!m_windowRows->children().empty()) {
    (void)m_windowRows->removeChild(m_windowRows->children().back().get());
  }
  if (m_shownWindows.empty()) {
    m_windowRows->addChild(words(nullptr, i18n::tr("agents.access.no-windows"), Tokens::typeBody, FontWeight::Medium,
                                 ColorRole::Label2, scale, 1, TextAlign::Center));
  }
  for (const agents::Window& window : m_shownWindows | std::views::take(kMostWindows)) {
    const bool on = m_picked.contains(window.id);
    m_windowRows->addChild(ui::row(
        {.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .paddingH = Tokens::spaceP12 * scale,
         .fill = colorSpecFromRole(ColorRole::Lens, on ? 1.0F : 0.0F), .radius = Style::scaledRadius(Tokens::radiusR12, scale),
         .height = Tokens::sizeRowTwoCompact * scale,
         .onClick = [this, id = window.id] {
           m_touched = true;
           if (!m_picked.erase(id)) {
             m_picked.insert(id);
           }
           // The row that was pressed goes away with the old rows.
           DeferredCall::callLaterIfAlive(m_alive, [this] {
             if (m_root != nullptr && m_page == Page::Windows) {
               fillWindows();
             }
           });
         }},
        ui::glyph({
            .glyph = on ? "circle-check-filled" : "circle",
            .glyphSize = Tokens::sizeSymbolL * scale,
            .color = colorSpecFromRole(on ? ColorRole::Accent : ColorRole::Label3),
        }),
        ui::column(
            {.align = FlexAlign::Stretch, .flexGrow = 1.0F},
            words(nullptr, window.title.empty() ? window.app : window.title, Tokens::typeHeadline, FontWeight::SemiBold,
                  ColorRole::Label1, scale, 1, TextAlign::Start),
            words(nullptr, window.app, Tokens::typeFootnote, FontWeight::Medium, ColorRole::Label2, scale, 1,
                  TextAlign::Start)
        )
    ));
  }
  m_allow->setEnabled(!m_picked.empty());
  PanelManager::instance().requestLayout();
}

void AgentAccessPanel::answered() {
  m_agent.clear();
  PanelManager::instance().closePanelById(kPanelId);
}

void AgentAccessPanel::next() {
  if (m_agent.empty() || (m_page == Page::Windows && m_picked.empty())) {
    return;
  }
  if (m_page == Page::Where && m_scope == agents::Scope::Windows) {
    show(Page::Windows);
    return;
  }
  m_hooks.allow(m_agent, m_scope, {m_picked.begin(), m_picked.end()}, m_remember->checked());
  answered();
}

void AgentAccessPanel::back() {
  if (m_page == Page::Windows) {
    show(Page::Where);
  } else if (!m_agent.empty()) {
    m_hooks.refuse(m_agent);
    answered();
  }
}

bool AgentAccessPanel::handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) {
  if (!pressed || preedit || modifiers != 0 || m_root == nullptr) {
    return false;
  }
  switch (sym) {
  case XKB_KEY_Escape:
    if (m_page == Page::Windows) {
      show(Page::Where);
    } else {
      PanelManager::instance().closePanelById(kPanelId);
    }
    return true;
  case XKB_KEY_Left:
  case XKB_KEY_Right: {
    if (m_page != Page::Where) {
      return false;
    }
    m_touched = true;
    const auto at = static_cast<std::size_t>(m_scope);
    choose(kScopes[sym == XKB_KEY_Left ? (at == 0 ? 0 : at - 1) : std::min(at + 1, kScopes.size() - 1)]);
    return true;
  }
  case XKB_KEY_Return:
  case XKB_KEY_KP_Enter: {
    // On a focused button Enter presses that button.
    const InputDispatcher* input = InputDispatcher::owning(m_root);
    if (input != nullptr && input->focusedArea() != nullptr && input->focusedArea() != m_focus) {
      return false;
    }
    if (m_touched) {
      next();
    }
    return true;
  }
  default:
    return false;
  }
}

float AgentAccessPanel::measureContentHeight(Renderer& renderer, float contentWidth) {
  if (m_root == nullptr) {
    return 0.0F;
  }
  m_root->setSize(contentWidth, 0.0F);
  LayoutConstraints constraints;
  constraints.setExactWidth(contentWidth);
  return m_root->measure(renderer, constraints).height;
}

void AgentAccessPanel::doLayout(Renderer& renderer, float width, float height) {
  if (m_root != nullptr) {
    m_root->setSize(width, height);
    m_root->layout(renderer);
  }
}

void AgentAccessPanel::doUpdate(Renderer& /*renderer*/) {
  const agents::Agent* agent = m_root != nullptr ? m_hooks.list().find(m_agent) : nullptr;
  if (agent == nullptr) {
    return;
  }
  m_title->setText(i18n::tr("agents.access.title", "agent", agent->name));
  const std::string folder = agent->cwd.empty() ? std::string() : FileUtils::contractUserPath(agent->cwd);
  m_from->setText(
      agent->program.empty() ? folder
          : folder.empty()   ? i18n::tr("agents.access.from", "program", agent->program)
                             : i18n::tr("agents.access.from-in", "program", agent->program, "folder", folder)
  );
  m_from->setVisible(!m_from->text().empty());
  m_says->setText(agent->reason);
  m_saysBox->setVisible(!agent->reason.empty());
  if (m_page == Page::Windows && m_shownWindows != m_hooks.list().windows) {
    fillWindows();
  }
}
