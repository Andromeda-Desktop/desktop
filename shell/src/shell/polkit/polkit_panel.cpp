#include "shell/polkit/polkit_panel.h"

#include "config/config_service.h"
#include "config/config_types.h"
#include "core/files/resource_paths.h"
#include "core/input/key_modifiers.h"
#include "core/input/keybind_matcher.h"
#include "design_tokens.h"
#include "dbus/polkit/polkit_agent.h"
#include "shell/polkit/askpass_broker.h"
#include "system/distro_info.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "shell/panel/panel_manager.h"
#include "shell/auth/auth_column.h"
#include "ui/builders.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/select.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/secure_wipe.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <memory>
#include <string>
#include <utility>

namespace {

  std::string wrapLongRuns(const std::string& text, std::size_t maxRun = 48) {
    std::string out;
    out.reserve(text.size() + text.size() / maxRun);
    std::size_t run = 0;
    for (char ch : text) {
      const bool breakable = std::isspace(static_cast<unsigned char>(ch)) != 0 || ch == '/' || ch == ':' || ch == '-';
      out.push_back(ch);
      if (breakable) {
        run = 0;
        continue;
      }
      ++run;
      if (run >= maxRun) {
        out.push_back('\n');
        run = 0;
      }
    }
    return out;
  }

} // namespace

PolkitPanel::PolkitPanel(
    ConfigService* config, std::function<PolkitAgent*()> agentProvider, AskpassBroker* askpass,
    std::function<AuthDialogMode()> authMode, std::function<void(AuthDialogEvent)> authEvent
)
    : m_config(config), m_agentProvider(std::move(agentProvider)), m_askpass(askpass), m_authMode(std::move(authMode)),
      m_authEvent(std::move(authEvent)) {}

PanelPlacement PolkitPanel::panelPlacement() const noexcept { return PanelPlacement::Floating; }

float PolkitPanel::measureContentHeight(Renderer& renderer, float contentWidth) {
  if (m_rootLayout == nullptr) {
    return 0.0F;
  }
  // Drop the height doLayout gave the root so it reports its natural one.
  m_rootLayout->setSize(contentWidth, 0.0F);
  LayoutConstraints constraints;
  constraints.setExactWidth(contentWidth);
  return m_rootLayout->measure(renderer, constraints).height;
}

void PolkitPanel::create() {
  const float scale = contentScale();
  const float iconSize = scaled(40.0F); // concept C .o-shield: 40 accent circle
  auto root = ui::column({
      .out = &m_rootLayout,
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
      .padding = Tokens::componentDialogAuthPadding * scale,
  });

  auto focusArea = ui::inputArea({});
  focusArea->setFocusable(true);
  focusArea->setVisible(false);
  m_focusArea = static_cast<InputArea*>(root->addChild(std::move(focusArea)));

  auto iconContainer = ui::row({
      .align = FlexAlign::Center,
      .justify = FlexJustify::Center,
      .fill = colorSpecFromRole(ColorRole::Accent),
      .radius = iconSize * 0.5F,
      .width = iconSize,
      .height = iconSize,
  });
  m_iconContainer = iconContainer.get();
  auto iconFallback = ui::glyph({
      .out = &m_fallbackIcon,
      .glyph = "shield",
      .glyphSize = iconSize * 0.5F,
      .color = colorSpecFromRole(ColorRole::OnAccent),
  });
  iconContainer->addChild(std::move(iconFallback));
  auto iconImage = ui::image({
      .out = &m_icon,
      .fit = ImageFit::Contain,
      .visible = false,
  });
  iconContainer->addChild(std::move(iconImage));

  auto topContent = ui::row(
      {.align = FlexAlign::Center, .gap = Style::spaceMd * scale}, std::move(iconContainer),
      ui::column(
          {.align = FlexAlign::Stretch, .flexGrow = 1.0F},
          ui::label({
              .out = &m_titleLabel,
              .text = i18n::tr("auth.polkit.title"),
              .fontSize = Tokens::typeTitle3.size * scale,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label1),
          }),
          ui::label({
              .out = &m_messageLabel,
              .fontSize = Style::fontSizeBody * scale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxLines = 6,
          })
      )
  );
  root->addChild(std::move(topContent));

  // Concept C .o-user: the asked user's picture (the initial on an accent circle until it loads) and name.
  const float avatarSize = Tokens::sizeControlM * scale;
  auto avatar = ui::row(
      {.align = FlexAlign::Center, .justify = FlexJustify::Center, .fill = colorSpecFromRole(ColorRole::Accent),
       .radius = avatarSize * 0.5F, .width = avatarSize, .height = avatarSize},
      ui::label({.out = &m_avatarInitial,
                 .fontSize = Style::fontSizeBody * scale,
                 .fontWeight = FontWeight::SemiBold,
                 .color = colorSpecFromRole(ColorRole::OnAccent),
                 .maxLines = 1})
  );
  avatar->addChild(ui::image({
      .out = &m_avatar,
      .fit = ImageFit::Cover,
      .radius = avatarSize * 0.5F,
      .width = avatarSize,
      .height = avatarSize,
      .visible = false,
  }));
  auto bottomContent = ui::column(
      {.align = FlexAlign::Stretch, .gap = Style::spaceSm * scale},
      ui::row(
          {.align = FlexAlign::Center, .gap = Style::spaceSm * scale}, std::move(avatar),
          ui::label({
              .out = &m_identityLabel,
              .fontSize = Style::fontSizeBody * scale,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = 1,
              .flexGrow = 1.0F,
          })
      ),
      ui::select({
          .out = &m_identitySelect,
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = Tokens::sizeControlM * scale,
          .surfaceOpacity = panelCardOpacity(),
          .visible = false,
          .onSelectionChanged =
              [this](std::size_t index, std::string_view /*label*/) {
                PolkitAgent* agent = m_agentProvider != nullptr ? m_agentProvider() : nullptr;
                if (agent != nullptr && index < m_identityUids.size()) {
                  agent->selectIdentity(m_identityUids[index]);
                }
              },
      }),
      ui::row(
          {.align = FlexAlign::Center, .gap = Style::spaceSm * scale},
          ui::glyph({
              .out = &m_faceGlyph,
              .glyph = "face-id",
              .glyphSize = Style::fontSizeTitle * scale,
              .color = colorSpecFromRole(ColorRole::AccentText),
              .visible = false,
          }),
          ui::label({
              .out = &m_promptLabel,
              .fontSize = Style::fontSizeBody * scale,
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = 3,
              .flexGrow = 1.0F,
          })
      ),
      ui::input({
          .out = &m_input,
          .placeholder = i18n::tr("auth.polkit.password-placeholder"),
          .controlHeight = Tokens::sizeControlL * scale,
          .passwordMode = true,
          .surfaceOpacity = panelCardOpacity(),
          .onChange =
              [this](const std::string& value) {
                if (m_submitButton != nullptr) {
                  PolkitAgent* agent = m_agentProvider != nullptr ? m_agentProvider() : nullptr;
                  const bool faceConfirm =
                      agent != nullptr && (agent->faceConfirmPending() || agent->faceOnRequestPending());
                  m_submitButton->setEnabled(m_lastResponseRequired && (faceConfirm || !value.empty()));
                }
              },
          .onSubmit = [this](const std::string& value) { submit(value); },
          .onKeyEvent =
              [this](std::uint32_t sym, std::uint32_t modifiers) { return handleInputKeyEvent(sym, modifiers); },
      }),
      ui::label({
          .out = &m_supplementaryLabel,
          .fontSize = Style::fontSizeCaption * scale,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 4,
      }),
      ui::row(
          {.align = FlexAlign::Center},
          ui::button({
              .out = &m_detailsButton,
              .text = i18n::tr("auth.polkit.details"),
              .glyph = "chevron-right",
              .fontSize = Style::fontSizeCaption * scale,
              .glyphSize = Style::fontSizeCaption * scale,
              .variant = ButtonVariant::Ghost,
              .paddingV = 0.0F,
              .paddingH = 0.0F,
              .onClick =
                  [this] {
                    m_detailsOpen = !m_detailsOpen;
                    m_detailsButton->setGlyph(m_detailsOpen ? "chevron-down" : "chevron-right");
                    m_detailsLabel->setVisible(m_detailsOpen);
                    PanelManager::instance().requestLayout();
                  },
          })
      ),
      ui::label({
          .out = &m_detailsLabel,
          .fontSize = Style::fontSizeCaption * scale,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 4,
          .visible = false,
      }),
      ui::row(
          {
              .align = FlexAlign::Center,
              .justify = FlexJustify::End,
              .wrap = true,
              .gap = Style::spaceSm * scale,
              .fillWidth = true,
          },
          ui::button({
              .out = &m_cancelButton,
              .text = i18n::tr("common.actions.cancel"),
              .fontSize = Style::fontSizeBody * scale,
              .variant = ButtonVariant::Default,
              .minHeight = Tokens::sizeControlM * scale,
              .paddingV = 0.0F,
              .paddingH = Style::spaceMd * scale,
              .radius = Tokens::sizeControlM * scale * 0.5F,
              .onClick =
                  [this] { cancelAuth(); },
          }),
          ui::button({
              .out = &m_submitButton,
              .text = i18n::tr("auth.polkit.authenticate"),
              .fontSize = Style::fontSizeBody * scale,
              .variant = ButtonVariant::Primary,
              .minHeight = Tokens::sizeControlM * scale,
              .paddingV = 0.0F,
              .paddingH = Style::spaceMd * scale,
              .radius = Tokens::sizeControlM * scale * 0.5F,
              .onClick = [this] { submit(); },
          })
      )
  );
  root->addChild(std::move(bottomContent));
  setRoot(std::move(root));
}

bool PolkitPanel::isContextActive(std::string_view context) const { return !m_closeTold && context.empty(); }

void PolkitPanel::onOpen(std::string_view /*context*/) {
  m_closeTold = false;
  m_lastResponseRequired = showsAskpass();
  m_iconResolved = false;
  clearInput();
  if (m_authEvent) {
    m_authEvent(AuthDialogEvent::PanelOpened);
  }
}

void PolkitPanel::clearInput() {
  if (m_input != nullptr) {
    m_input->setValue("");
  }
}

// The dialog state decides what a close does to the request it showed. A request that comes while the panel animates
// out is not that one.
void PolkitPanel::tellClosed() {
  if (!std::exchange(m_closeTold, true) && m_authEvent) {
    m_authEvent(AuthDialogEvent::PanelClosed);
  }
}

void PolkitPanel::onCloseStarted() { tellClosed(); }

void PolkitPanel::onClose() {
  tellClosed();
  m_lastResponseRequired = false;
  clearReleasedRoot();

  m_rootLayout = nullptr;
  m_focusArea = nullptr;
  m_titleLabel = nullptr;
  m_messageLabel = nullptr;
  m_promptLabel = nullptr;
  m_identityLabel = nullptr;
  m_identitySelect = nullptr;
  m_identityUids.clear();
  m_faceGlyph = nullptr;
  m_supplementaryLabel = nullptr;
  m_input = nullptr;
  m_submitButton = nullptr;
  m_cancelButton = nullptr;
  m_iconContainer = nullptr;
  m_icon = nullptr;
  m_fallbackIcon = nullptr;
}

void PolkitPanel::cancelAuth() {
  if (m_authEvent) {
    m_authEvent(AuthDialogEvent::UserCancel);
  }
}

bool PolkitPanel::handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool /*preedit*/) {
  if (!pressed || !KeybindMatcher::matches(KeybindAction::Cancel, sym, modifiers)) {
    return false;
  }
  cancelAuth();
  return true;
}

InputArea* PolkitPanel::initialFocusArea() const {
  PolkitAgent* agent = m_agentProvider != nullptr ? m_agentProvider() : nullptr;
  if (!showsAskpass() && agent != nullptr && !agent->isResponseRequired()) {
    return m_focusArea;
  }
  return m_input != nullptr ? m_input->inputArea() : m_focusArea;
}

void PolkitPanel::doLayout(Renderer& renderer, float width, float height) {
  if (m_rootLayout == nullptr) {
    return;
  }
  m_rootLayout->setSize(width, height);
  m_rootLayout->layout(renderer);
  if (m_iconContainer != nullptr) {
    if (m_icon != nullptr && m_icon->visible()) {
      m_icon->setSize(m_iconContainer->width(), m_iconContainer->height());
      m_icon->setPosition(0.0F, 0.0F);
    }
    if (m_fallbackIcon != nullptr && m_fallbackIcon->visible()) {
      const float ox = std::round((m_iconContainer->width() - m_fallbackIcon->width()) * 0.5F);
      const float oy = std::round((m_iconContainer->height() - m_fallbackIcon->height()) * 0.5F);
      m_fallbackIcon->setPosition(ox, oy);
    }
  }
}

void PolkitPanel::doUpdate(Renderer& renderer) {
  if (showsAskpass()) {
    if (m_icon != nullptr && m_fallbackIcon != nullptr) {
      resolveIcon(renderer, PolkitRequest{});
      // The polkit request queued behind this one resolves its own icon.
      m_iconResolved = false;
    }
    updateAskpass();
    updateAvatar(renderer);
    return;
  }
  PolkitAgent* agent = m_agentProvider != nullptr ? m_agentProvider() : nullptr;
  if (agent == nullptr
      || m_messageLabel == nullptr
      || m_promptLabel == nullptr
      || m_supplementaryLabel == nullptr
      || m_submitButton == nullptr
      || m_input == nullptr
      || m_icon == nullptr
      || m_fallbackIcon == nullptr) {
    return;
  }
  const PolkitRequest request = agent->pendingRequest();
  m_shownCookie = request.cookie;
  if (m_titleLabel != nullptr) {
    m_titleLabel->setText(i18n::tr("auth.polkit.title"));
  }
  m_messageLabel->setMaxLines(6);
  const bool needsInput = agent->isResponseRequired();
  const std::string supplementaryRaw = agent->supplementaryMessage();
  const bool supplementaryError = agent->supplementaryIsError();
  const bool isInvalidPassword = supplementaryError && supplementaryRaw == i18n::tr("auth.polkit.invalid-password");
  std::string promptText = wrapLongRuns(agent->inputPrompt());
  std::string supplementaryText = wrapLongRuns(supplementaryRaw);
  if (!supplementaryText.empty()
      && (!needsInput || supplementaryError || supplementaryText == i18n::tr("auth.polkit.authenticating"))) {
    promptText = supplementaryText;
    supplementaryText.clear();
  }
  if (agent->faceConfirmPending()) {
    promptText = i18n::tr("auth.face.verified-confirm");
    supplementaryText.clear();
  }
  m_messageLabel->setText(wrapLongRuns(request.message.empty() ? request.actionId : request.message));
  if (m_detailsLabel != nullptr) {
    std::string details = i18n::tr("auth.polkit.details-action", "id", request.actionId);
    if (!request.commandLine.empty()) {
      details += "\n" + i18n::tr("auth.polkit.details-command", "command", wrapLongRuns(request.commandLine));
    }
    m_detailsLabel->setText(details);
  }
  updateIdentity(request);
  m_promptLabel->setText(promptText);
  m_promptLabel->setColor(
      isInvalidPassword ? colorSpecFromRole(ColorRole::Danger) : colorSpecFromRole(ColorRole::Label1)
  );
  m_promptLabel->setVisible(!promptText.empty());
  m_supplementaryLabel->setText(supplementaryText);
  m_supplementaryLabel->setVisible(!supplementaryText.empty());
  m_supplementaryLabel->setColor(colorSpecFromRole(ColorRole::Label2));
  const PolkitFaceState face = agent->faceState();
  // An empty answer is valid for the on-request prompt: it asks for one face scan.
  const bool faceConfirm = agent->faceConfirmPending() || agent->faceOnRequestPending();
  if (m_faceGlyph != nullptr) {
    m_faceGlyph->setVisible(face != PolkitFaceState::None);
    m_faceGlyph->setGlyph(face == PolkitFaceState::Failed ? "face-id-error" : "face-id");
    m_faceGlyph->setColor(colorSpecFromRole(face == PolkitFaceState::Failed ? ColorRole::DangerText : ColorRole::AccentText));
  }
  m_input->setVisible(needsInput && !agent->faceConfirmIsPrompt());
  m_submitButton->setVisible(needsInput);
  m_submitButton->setText(i18n::tr(agent->faceConfirmPending() ? "auth.face.confirm" : "auth.polkit.authenticate"));
  m_submitButton->setEnabled(needsInput && (faceConfirm || !m_input->value().empty()));
  if (needsInput && !m_lastResponseRequired) {
    if (auto* manager = PanelManager::current(); manager != nullptr && manager->isOpenPanel("polkit")) {
      manager->focusArea(m_input->inputArea());
    }
  }
  m_lastResponseRequired = needsInput;

  if (request.iconName != m_lastIconName || !m_iconResolved) {
    m_lastIconName = request.iconName;
    m_iconResolved = true;
    resolveIcon(renderer, request);
    updateAvatar(renderer);
  }
}

void PolkitPanel::updateAskpass() {
  if (m_titleLabel == nullptr
      || m_messageLabel == nullptr
      || m_promptLabel == nullptr
      || m_identityLabel == nullptr
      || m_identitySelect == nullptr
      || m_supplementaryLabel == nullptr
      || m_submitButton == nullptr
      || m_input == nullptr
      || !m_askpass->hasPendingRequest()) {
    return;
  }
  const AskpassRequest& request = m_askpass->pendingRequest();
  m_titleLabel->setText(i18n::tr("auth.askpass.title"));
  m_messageLabel->setText(wrapLongRuns(request.command));
  m_messageLabel->setMaxLines(8);
  m_promptLabel->setText(wrapLongRuns(
      request.cwd.empty()
          ? i18n::tr("auth.askpass.requested-by", "process", request.requester, "pid", std::to_string(request.requesterPid))
          : i18n::tr("auth.askpass.requested-by-in", "process", request.requester, "pid",
                     std::to_string(request.requesterPid), "cwd", request.cwd)
  ));
  m_promptLabel->setColor(colorSpecFromRole(ColorRole::Label2));
  m_promptLabel->setVisible(true);
  // sudo -A asks for the password of the user who runs it: this session's user.
  showIdentity(sessionDisplayName(), sessionUserName());
  m_identitySelect->setVisible(false);
  m_supplementaryLabel->setVisible(false);
  if (m_faceGlyph != nullptr) {
    m_faceGlyph->setVisible(false);
  }
  m_input->setVisible(true);
  m_submitButton->setVisible(true);
  m_submitButton->setText(i18n::tr("auth.polkit.authenticate"));
  m_submitButton->setEnabled(!m_input->value().empty());
}

void PolkitPanel::updateIdentity(const PolkitRequest& request) {
  if (m_identityLabel == nullptr || m_identitySelect == nullptr) {
    return;
  }
  std::vector<std::uint32_t> uids;
  std::vector<std::string> options;
  std::string activeName;
  std::string activeLogin;
  std::size_t activeIndex = 0;
  for (const PolkitRequestIdentity& identity : request.identities) {
    if (identity.kind != "unix-user") {
      continue;
    }
    const std::string name = identity.realName.empty() ? identity.userName : identity.realName;
    if (request.activeUid == identity.uid) {
      activeName = name;
      activeLogin = identity.userName;
      activeIndex = uids.size();
    }
    uids.push_back(identity.uid);
    options.push_back(identity.realName.empty() ? identity.userName
                                                : std::format("{} ({})", identity.realName, identity.userName));
  }
  showIdentity(activeName, activeLogin);
  m_identitySelect->setVisible(uids.size() > 1);
  if (uids != m_identityUids) {
    m_identityUids = std::move(uids);
    m_identitySelect->setOptions(std::move(options));
  }
  if (!m_identityUids.empty()) {
    m_identitySelect->setSelectedIndexSilently(activeIndex);
  }
}

void PolkitPanel::showIdentity(const std::string& name, const std::string& login) {
  m_identityLabel->setText(name);
  m_identityLabel->setVisible(true);
  if (m_avatarInitial != nullptr) {
    m_avatarInitial->setText(
        name.empty() ? std::string{}
                     : std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(name.front()))))
    );
  }
  m_avatarPath = login.empty() ? std::string{} : accountPicturePath(login);
}

void PolkitPanel::updateAvatar(Renderer& renderer) {
  if (m_avatar == nullptr || m_avatarPath == m_avatarShown) {
    return;
  }
  const int size = static_cast<int>(std::round(m_avatar->width()));
  m_avatarShown = !m_avatarPath.empty()
          && m_avatar->load(renderer, m_avatarPath, {.targetSize = size, .mipmap = true, .decode = {.centerSquareCrop = true}})
              != ImageLoad::Failed
      ? m_avatarPath
      : std::string{};
  if (m_avatarShown.empty()) {
    m_avatar->clear(renderer);
  }
  m_avatar->setVisible(!m_avatarShown.empty());
}

void PolkitPanel::resolveIcon(Renderer& renderer, const PolkitRequest& request) {
  const float iconSize = scaled(40.0F); // concept C .o-shield: 40 accent circle
  if (m_iconContainer != nullptr) {
    m_iconContainer->setSize(iconSize, iconSize);
  }

  if (request.isInternal) {
    const auto logoPath = paths::assetPath("andromeda.svg");
    m_fallbackIcon->setVisible(false);
    m_icon->setSize(iconSize, iconSize);
    m_icon->load(renderer, logoPath.string(), {.targetSize = static_cast<int>(std::round(iconSize)), .mipmap = true});
    m_icon->setVisible(true);
    return;
  }

  if (!request.iconName.empty()) {
    const std::string& resolved = m_iconResolver.resolve(request.iconName, static_cast<int>(std::round(iconSize)));
    if (!resolved.empty()) {
      m_fallbackIcon->setVisible(false);
      m_icon->setSize(iconSize, iconSize);
      m_icon->load(renderer, resolved, {.targetSize = static_cast<int>(std::round(iconSize)), .mipmap = true});
      m_icon->setVisible(true);
      return;
    }
  }

  m_icon->clear(renderer);
  m_icon->setVisible(false);
  m_fallbackIcon->setVisible(true);
}

void PolkitPanel::submit(std::string_view response) {
  if (showsAskpass()) {
    if (m_input == nullptr || !m_askpass->hasPendingRequest()) {
      return;
    }
    std::string password = response.empty() ? m_input->value() : std::string(response);
    if (password.empty()) {
      return;
    }
    m_input->setValue("");
    m_askpass->submitResponse(password);
    util::secureWipe(password);
    return;
  }
  PolkitAgent* agent = m_agentProvider != nullptr ? m_agentProvider() : nullptr;
  if (agent == nullptr || m_input == nullptr || agent->pendingRequest().cookie != m_shownCookie) {
    return;
  }
  std::string password = response.empty() ? m_input->value() : std::string(response);
  if (password.empty()) {
    if (agent->faceConfirmPending()) {
      agent->confirmFace();
    } else if (agent->faceOnRequestPending()) {
      agent->submitResponse("");
    }
    return;
  }
  agent->submitResponse(password);
  util::secureWipe(password);
  m_input->setValue("");
}

bool PolkitPanel::handleInputKeyEvent(std::uint32_t sym, std::uint32_t modifiers) {
  if (KeybindMatcher::matches(KeybindAction::Validate, sym, modifiers)) {
    submit();
    return true;
  }
  const bool shift = (modifiers & KeyMod::Shift) != 0;
  if (KeybindMatcher::matches(KeybindAction::Left, sym, modifiers)) {
    if (m_input != nullptr) {
      m_input->moveCaretLeft(shift);
    }
    return true;
  }
  if (KeybindMatcher::matches(KeybindAction::Right, sym, modifiers)) {
    if (m_input != nullptr) {
      m_input->moveCaretRight(shift);
    }
    return true;
  }
  return false;
}

void PolkitPanel::onPanelCardOpacityChanged(float opacity) {
  if (m_input != nullptr) {
    m_input->setSurfaceOpacity(opacity);
  }
}
