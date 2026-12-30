#include "shell/network/vpn_prompt_panel.h"

#include "core/input/keybind_matcher.h"
#include "core/sys/secure_wipe.h"
#include "dbus/network/network_secret_agent.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "shell/panel/panel_manager.h"
#include "tokens/dialog.h"
#include "ui/builders.h"
#include "ui/controls/input.h"
#include "ui/style.h"

#include <algorithm>
#include <memory>
#include <string_view>
#include <utility>

namespace {

  using nm_vpn_secrets::Field;
  using nm_vpn_secrets::FieldKind;

  std::string fieldLabel(const Field& field) {
    switch (field.kind) {
    case FieldKind::Password:
      return i18n::tr("vpn-prompt.password");
    case FieldKind::Code:
      return i18n::tr("vpn-prompt.code");
    case FieldKind::KeyPassword:
      return i18n::tr("vpn-prompt.key-password");
    case FieldKind::ProxyPassword:
      return i18n::tr("vpn-prompt.proxy-password");
    case FieldKind::PrivateKey:
      return i18n::tr("vpn-prompt.private-key");
    case FieldKind::PresharedKey:
      return i18n::tr("vpn-prompt.preshared-key");
    case FieldKind::Other:
      break;
    }
    return field.key;
  }

  std::string messageFor(const nm_vpn_secrets::Ask& ask) {
    if (!ask.message.empty()) {
      return ask.message;
    }
    if (ask.again) {
      return i18n::tr("vpn-prompt.message-again");
    }
    const bool code = std::ranges::contains(ask.fields, FieldKind::Code, &Field::kind);
    return i18n::tr(code ? "vpn-prompt.message-code" : "vpn-prompt.message");
  }

} // namespace

VpnPromptPanel::VpnPromptPanel(std::function<NetworkSecretAgent*()> agentProvider, std::function<void()> closed)
    : m_agentProvider(std::move(agentProvider)), m_closed(std::move(closed)) {}

float VpnPromptPanel::measureContentHeight(Renderer& renderer, float contentWidth) {
  if (m_rootLayout == nullptr) {
    return 0.0F;
  }
  // Drop the height doLayout gave the root so it reports its natural one.
  m_rootLayout->setSize(contentWidth, 0.0F);
  LayoutConstraints constraints;
  constraints.setExactWidth(contentWidth);
  return m_rootLayout->measure(renderer, constraints).height;
}

void VpnPromptPanel::create() {
  const float scale = contentScale();
  const float iconSize = scaled(40.0F);
  const float buttonHeight = Tokens::sizeControlM * scale;
  setRoot(
      ui::column(
          {.out = &m_rootLayout,
           .align = FlexAlign::Stretch,
           .gap = Style::spaceMd * scale,
           .padding = Tokens::componentDialogAuthPadding * scale},
          ui::row(
              {.align = FlexAlign::Center, .gap = Style::spaceMd * scale},
              ui::row(
                  {.align = FlexAlign::Center,
                   .justify = FlexJustify::Center,
                   .fill = colorSpecFromRole(ColorRole::Accent),
                   .radius = iconSize * 0.5F,
                   .width = iconSize,
                   .height = iconSize},
                  ui::glyph(
                      {.glyph = "shield", .glyphSize = iconSize * 0.5F, .color = colorSpecFromRole(ColorRole::OnAccent)}
                  )
              ),
              ui::column(
                  {.align = FlexAlign::Stretch, .flexGrow = 1.0F},
                  ui::label(
                      {.out = &m_titleLabel,
                       .fontSize = Tokens::typeTitle3.size * scale,
                       .fontWeight = FontWeight::SemiBold,
                       .color = colorSpecFromRole(ColorRole::Label1),
                       .maxLines = 2}
                  ),
                  ui::label(
                      {.out = &m_messageLabel,
                       .fontSize = Style::fontSizeBody * scale,
                       .color = colorSpecFromRole(ColorRole::Label2),
                       .maxLines = 5}
                  )
              )
          ),
          ui::column({.out = &m_fieldsLayout, .align = FlexAlign::Stretch, .gap = Style::spaceSm * scale}),
          ui::row(
              {.align = FlexAlign::Center,
               .justify = FlexJustify::End,
               .wrap = true,
               .gap = Style::spaceSm * scale,
               .fillWidth = true},
              ui::button(
                  {.text = i18n::tr("common.actions.cancel"),
                   .fontSize = Style::fontSizeBody * scale,
                   .variant = ButtonVariant::Default,
                   .minHeight = buttonHeight,
                   .paddingV = 0.0F,
                   .paddingH = Style::spaceMd * scale,
                   .radius = buttonHeight * 0.5F,
                   .onClick = [this] { cancel(); }}
              ),
              ui::button(
                  {.out = &m_submitButton,
                   .text = i18n::tr("vpn-prompt.connect"),
                   .fontSize = Style::fontSizeBody * scale,
                   .variant = ButtonVariant::Primary,
                   .minHeight = buttonHeight,
                   .paddingV = 0.0F,
                   .paddingH = Style::spaceMd * scale,
                   .radius = buttonHeight * 0.5F,
                   .onClick = [this] { submit(); }}
              )
          )
      )
  );
  showRequest();
}

void VpnPromptPanel::showRequest() {
  NetworkSecretAgent* agent = m_agentProvider();
  const auto* request = agent != nullptr ? agent->pendingRequest() : nullptr;
  if (request == nullptr) {
    return;
  }
  const float scale = contentScale();
  m_shownRequest = request->id;
  m_titleLabel->setText(
      request->name.empty() ? i18n::tr("vpn-prompt.title-unnamed") : i18n::tr("vpn-prompt.title", "name", request->name)
  );
  m_messageLabel->setText(messageFor(request->ask));
  for (std::size_t i = 0; i < request->ask.fields.size(); ++i) {
    const Field& field = request->ask.fields[i];
    Input* input = nullptr;
    m_fieldsLayout->addChild(
        ui::input({
            .out = &input,
            .placeholder = fieldLabel(field),
            .controlHeight = Tokens::sizeControlL * scale,
            .passwordMode = !field.visible,
            .surfaceOpacity = panelCardOpacity(),
            .onChange = [this](const std::string& /*value*/) { updateSubmit(); },
            .onSubmit = [this, i](const std::string& /*value*/) { advanceFrom(i); },
        })
    );
    m_inputs.push_back(input);
  }
  updateSubmit();
}

void VpnPromptPanel::updateSubmit() {
  if (m_submitButton != nullptr) {
    m_submitButton->setEnabled(std::ranges::none_of(m_inputs, [](const Input* input) {
      return input->value().empty();
    }));
  }
}

void VpnPromptPanel::advanceFrom(std::size_t index) {
  for (std::size_t step = 1; step <= m_inputs.size(); ++step) {
    Input* next = m_inputs[(index + step) % m_inputs.size()];
    if (next->value().empty()) {
      PanelManager::instance().focusArea(next->inputArea());
      return;
    }
  }
  submit();
}

void VpnPromptPanel::submit() {
  NetworkSecretAgent* agent = m_agentProvider();
  const auto* request = agent != nullptr ? agent->pendingRequest() : nullptr;
  if (request == nullptr || request->id != m_shownRequest || std::ranges::any_of(m_inputs, [](const Input* input) {
        return input->value().empty();
      })) {
    return;
  }
  std::vector<std::string> values;
  values.reserve(m_inputs.size());
  for (const Input* input : m_inputs) {
    values.push_back(input->value());
  }
  wipeInputs();
  agent->submit(std::move(values));
}

void VpnPromptPanel::cancel() {
  NetworkSecretAgent* agent = m_agentProvider();
  const auto* request = agent != nullptr ? agent->pendingRequest() : nullptr;
  if (request != nullptr && request->id == m_shownRequest) {
    agent->cancel();
  }
}

void VpnPromptPanel::wipeInputs() {
  for (Input* input : m_inputs) {
    input->setValue("");
  }
}

void VpnPromptPanel::onClose() {
  cancel();
  m_shownRequest = 0;
  m_inputs.clear();
  clearReleasedRoot();
  m_rootLayout = nullptr;
  m_fieldsLayout = nullptr;
  m_titleLabel = nullptr;
  m_messageLabel = nullptr;
  m_submitButton = nullptr;
  m_closed();
}

InputArea* VpnPromptPanel::initialFocusArea() const {
  return m_inputs.empty() ? nullptr : m_inputs.front()->inputArea();
}

bool VpnPromptPanel::handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool /*preedit*/) {
  if (!pressed || !KeybindMatcher::matches(KeybindAction::Cancel, sym, modifiers)) {
    return false;
  }
  cancel();
  return true;
}

void VpnPromptPanel::doLayout(Renderer& renderer, float width, float height) {
  if (m_rootLayout != nullptr) {
    m_rootLayout->setSize(width, height);
    m_rootLayout->layout(renderer);
  }
}

void VpnPromptPanel::onPanelCardOpacityChanged(float opacity) {
  for (Input* input : m_inputs) {
    input->setSurfaceOpacity(opacity);
  }
}
