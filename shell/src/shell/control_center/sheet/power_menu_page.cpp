#include "shell/control_center/sheet/power_menu_page.h"

#include "config/config_service.h"
#include "dbus/andromeda/software_update_service.h"
#include "dbus/upower/upower_service.h"
#include "i18n/i18n.h"
#include "ipc/ipc_service.h"
#include "render/core/async_texture_cache.h"
#include "render/scene/input_area.h"
#include "shell/control_center/control_center_services.h"
#include "shell/panel/panel_manager.h"
#include "shell/profile/avatar_path.h"
#include "shell/profile/people_tile.h"
#include "session/session_action_meta.h"
#include "session/session_guard.h"
#include "system/distro_info.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "tokens/round_icon.h"
#include "tokens/tile.h"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>

namespace {

  constexpr float kAvatar = 40.0F;
  // The bottom row is 40 high (mockup power-menu.html section 0); the four tiles are taller with a round icon.
  constexpr float kTile = 56.0F;
  constexpr float kRowTile = 40.0F;
  // DESIGN.md: the update tile hides on battery below 30 % while not charging.
  constexpr double kUpdateMinBattery = 30.0;

} // namespace

PowerMenuPage::PowerMenuPage(const ControlCenterServices& services) : m_services(services) {}

PowerMenuPage::~PowerMenuPage() = default;

std::unique_ptr<Flex> PowerMenuPage::create() {
  const float s = contentScale();
  const float gap = Tokens::componentTileGap * s;
  auto tab = ui::column({.out = &m_rootLayout, .align = FlexAlign::Stretch, .gap = gap});

  const std::string name = sessionDisplayName();
  // The initial on an accent circle shows until (or unless) the account picture loads over it.
  auto avatar = ui::row(
      {.align = FlexAlign::Center, .justify = FlexJustify::Center, .fill = colorSpecFromRole(ColorRole::Accent),
       .radius = kAvatar * 0.5F * s, .width = kAvatar * s, .height = kAvatar * s},
      ui::label({.text = name.empty() ? std::string{} : std::string(1, static_cast<char>(std::toupper(
                                                                           static_cast<unsigned char>(name.front())))),
                 .fontSize = Tokens::typeHeadline.size * s,
                 .fontWeight = static_cast<FontWeight>(Style::glassWeight(Tokens::typeHeadline.weight)),
                 .color = colorSpecFromRole(ColorRole::OnAccent), .maxLines = 1})
  );
  avatar->addChild(ui::image({
      .out = &m_avatar,
      .fit = ImageFit::Cover,
      .radius = kAvatar * 0.5F * s,
      .width = kAvatar * s,
      .height = kAvatar * s,
      .participatesInLayout = false,
      .configure = [](Image& image) { image.setAsyncReadyCallback([] { PanelManager::instance().refresh(); }); },
  }));
  tab->addChild(ui::row(
      {.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s, .paddingV = Tokens::spaceP4 * s,
       .paddingH = Tokens::spaceP4 * s},
      std::move(avatar),
      ui::column(
          {.align = FlexAlign::Start, .flexGrow = 1.0F},
          ui::label({.text = name, .fontSize = Tokens::typeHeadline.size * s,
                     .fontWeight = static_cast<FontWeight>(Style::glassWeight(Tokens::typeHeadline.weight)),
                     .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}),
          ui::label({.out = &m_subtitle, .fontSize = Tokens::typeFootnote.size * s,
                     .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1})
      )
  ));

  const auto pair = [&](std::unique_ptr<Flex> a, std::unique_ptr<Flex> b) {
    auto row = ui::row({.align = FlexAlign::Stretch, .gap = gap});
    a->setFlexGrow(1.0F);
    b->setFlexGrow(1.0F);
    row->addChild(std::move(a));
    row->addChild(std::move(b));
    return row;
  };
  tab->addChild(ui::column({.out = &m_peopleHost, .align = FlexAlign::Stretch, .visible = false}));
  tab->addChild(makeUpdateTile());
  tab->addChild(makeBlockerRow());
  tab->addChild(pair(
      makeTile(session_action::defaultGlyph("lock"), i18n::tr("control-center.power-menu.lock"), "lock", kTile, true),
      makeTile("moon", i18n::tr("control-center.power-menu.sleep"), "suspend", kTile, true)
  ));
  tab->addChild(pair(
      makeTile(session_action::defaultGlyph("reboot"), i18n::tr("control-center.power-menu.restart"), "reboot", kTile,
               true, &m_restartLabel),
      makeTile(session_action::defaultGlyph("shutdown"), i18n::tr("control-center.power-menu.shut-down"), "shutdown",
               kTile, true, &m_shutdownLabel)
  ));
  tab->addChild(makeTile(session_action::defaultGlyph("logout"), i18n::tr("control-center.power-menu.log-out"),
                         "logout", kRowTile, false));
  if (m_services.sessionGuard != nullptr && !m_watching) {
    m_services.sessionGuard->watch(true);
    m_watching = true;
  }
  if (m_services.people != nullptr) {
    m_services.people->refresh();
  }
  // An update from a terminal, or from before this shell started, may not have reached the service yet.
  if (SoftwareUpdateService* updates = m_services.softwareUpdates ? m_services.softwareUpdates() : nullptr) {
    updates->readRestart();
  }
  syncPeople();
  syncState();
  return tab;
}

void PowerMenuPage::syncPeople() {
  if (m_peopleHost == nullptr || m_services.people == nullptr || m_services.people->others() == m_peopleShown) {
    return;
  }
  const bool open = m_people != nullptr && m_people->open();
  if (m_people != nullptr) {
    m_people->removeFrom(*m_rootLayout, *m_peopleHost);
    m_people.reset();
  }
  m_peopleShown = m_services.people->others();
  m_peopleHost->setVisible(!m_peopleShown.empty());
  if (m_peopleShown.empty()) {
    return;
  }
  m_people = std::make_unique<PeopleTile>(
      authPeople(m_services.people), PeopleTile::Look{.scale = contentScale(), .cardOpacity = panelCardOpacity()},
      [switchUser = m_services.switchUser](const AuthPerson& person) {
        // Asked first: the panel's close frees this tile and what it holds.
        switchUser(person.login, person.name);
        PanelManager::instance().closePanel();
      },
      [] { PanelManager::instance().refresh(); }
  );
  m_peopleHost->addChild(m_people->createTile());
  m_people->createList(*m_rootLayout);
  m_people->setOpen(open);
}

bool PowerMenuPage::dismissTransientUi() {
  if (m_people == nullptr || !m_people->open()) {
    return false;
  }
  m_people->setOpen(false);
  return true;
}

bool PowerMenuPage::updateOffered() const {
  SoftwareUpdateService* updates = m_services.softwareUpdates ? m_services.softwareUpdates() : nullptr;
  if (updates == nullptr) {
    return false;
  }
  if (m_services.upower != nullptr) {
    const UPowerState& power = m_services.upower->state();
    if (power.isPresent && !power.pluggedIn() && power.percentage < kUpdateMinBattery) {
      return false;
    }
  }
  const bool install = updates->available() && updates->canInstall() && !updates->newsBlocksSystem();
  return install || updates->restartNeeded();
}

std::unique_ptr<Flex> PowerMenuPage::makeUpdateTile() {
  const float s = contentScale();
  auto button = std::make_unique<Button>();
  button->setVariant(ButtonVariant::Primary);
  button->setRadius(Style::scaledRadius(Tokens::componentTileRadius, s));
  button->setControlHeight(kRowTile * s);
  button->setGap(Tokens::spaceP8 * s);
  button->setContentAlign(ButtonContentAlign::Center);
  button->setDirection(FlexDirection::Horizontal);
  button->setAlign(FlexAlign::Center);
  auto glyph = ui::glyph({.glyph = "refresh", .glyphSize = Tokens::componentRoundIconGlyph * s,
                          .color = colorSpecFromRole(ColorRole::OnAccent)});
  glyph->setHitTestVisible(false);
  button->addChild(std::move(glyph));
  auto text = ui::label({.out = &m_updateLabel, .fontSize = Tokens::typeHeadline.size * s,
                         .fontWeight = static_cast<FontWeight>(Style::glassWeight(Tokens::typeHeadline.weight)),
                         .color = colorSpecFromRole(ColorRole::OnAccent), .maxLines = 1});
  text->setHitTestVisible(false);
  button->addChild(std::move(text));
  button->setOnClick([this] {
    SoftwareUpdateService* updates = m_services.softwareUpdates ? m_services.softwareUpdates() : nullptr;
    if (updates == nullptr || m_services.sessionGuard == nullptr || m_services.sessionGuard->updating()) {
      return;
    }
    PanelManager::instance().closePanel();
    if (updates->available() && updates->canInstall() && !updates->newsBlocksSystem()) {
      m_services.sessionGuard->updateAndRestart(*updates);
    } else {
      m_services.sessionGuard->queue("reboot");
    }
  });
  auto row = ui::row({.out = &m_updateRow, .align = FlexAlign::Stretch});
  button->setFlexGrow(1.0F);
  row->addChild(std::move(button));
  return row;
}

std::unique_ptr<Flex> PowerMenuPage::makeBlockerRow() {
  const float s = contentScale();
  const float iconSize = Tokens::componentRoundIconSize * s;
  // A block inhibitor (pacman, firmware, a format) is a live row: it names who holds the machine and why.
  return ui::row(
      {.out = &m_blockerRow, .align = FlexAlign::Center, .gap = Tokens::spaceP12 * s, .paddingV = Tokens::spaceP8 * s,
       .paddingH = Tokens::componentTilePadding * s,
       .fill = colorSpecFromRole(ColorRole::GlassCard, panelCardOpacity()), .radius = Style::scaledRadius(Tokens::componentTileRadius, s)},
      ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center,
               .fill = colorSpecFromRole(ColorRole::Fill2), .radius = iconSize * 0.5F, .width = iconSize,
               .height = iconSize},
              ui::glyph({.glyph = "package", .glyphSize = Tokens::componentRoundIconGlyph * s,
                         .color = colorSpecFromRole(ColorRole::Label1)})),
      ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F},
                 ui::label({.out = &m_blockerTitle, .fontSize = Tokens::typeHeadline.size * s,
                            .fontWeight = static_cast<FontWeight>(Style::glassWeight(Tokens::typeHeadline.weight)),
                            .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}),
                 ui::label({.out = &m_blockerBody, .fontSize = Tokens::typeFootnote.size * s,
                            .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 2}))
  );
}

void PowerMenuPage::syncState() {
  const SessionGuard* guard = m_services.sessionGuard;
  const bool blocked = guard != nullptr && !guard->blockers().empty();
  if (m_blockerRow != nullptr) {
    m_blockerRow->setVisible(blocked);
    if (blocked) {
      const SessionGuard::Blocker& first = guard->blockers().front();
      m_blockerTitle->setText(first.who);
      m_blockerBody->setText(guard->blockers().size() > 1
                                 ? i18n::tr("control-center.power-menu.blocked-more", "why", first.why, "count",
                                            std::to_string(guard->blockers().size() - 1))
                                 : first.why);
    }
  }
  if (m_updateRow != nullptr) {
    const bool offered = updateOffered();
    m_updateRow->setVisible(offered);
    if (offered && m_updateLabel != nullptr) {
      SoftwareUpdateService* updates = m_services.softwareUpdates();
      const bool install = updates->available() && updates->canInstall() && !updates->newsBlocksSystem();
      m_updateLabel->setText(i18n::tr(guard != nullptr && guard->updating() ? "control-center.power-menu.updating"
                                          : install ? "control-center.power-menu.update-restart"
                                                    : "control-center.power-menu.restart-update"));
    }
  }
  if (m_restartLabel != nullptr) {
    const bool firmware = (m_leftAlt || m_rightAlt) && guard != nullptr && guard->firmwareSetup();
    // A release may only activate what was pressed, even if Alt toggles twice.
    if (firmware != m_restartToFirmware && m_restartInput != nullptr && m_restartInput->pressed()) {
      m_restartInput->dispatchCancel();
    }
    m_restartToFirmware = firmware;
    m_restartLabel->setText(i18n::tr(m_restartToFirmware ? "control-center.power-menu.restart-firmware"
                                     : blocked           ? "control-center.power-menu.restart-when-done"
                                                         : "control-center.power-menu.restart"));
  }
  if (m_shutdownLabel != nullptr) {
    m_shutdownLabel->setText(i18n::tr(blocked ? "control-center.power-menu.shut-down-when-done"
                                              : "control-center.power-menu.shut-down"));
  }
}

bool PowerMenuPage::handleKey(std::uint32_t sym, std::uint32_t /*modifiers*/, bool pressed, bool /*preedit*/) {
  if (sym == XKB_KEY_Escape && pressed && dismissTransientUi()) {
    return true;
  }
  if (sym != XKB_KEY_Alt_L && sym != XKB_KEY_Alt_R) {
    return false;
  }
  if (sym == XKB_KEY_Alt_L) {
    m_leftAlt = pressed;
  } else {
    m_rightAlt = pressed;
  }
  syncState();
  PanelManager::instance().refresh();
  return false;
}

std::unique_ptr<Flex> PowerMenuPage::makeTile(std::string_view glyph, const std::string& label, std::string action,
                                           float height, bool roundIcon, Label** labelOut) {
  const float s = contentScale();
  const float opacity = panelCardOpacity();
  auto button = std::make_unique<Button>();
  Button::ButtonPalette colors;
  colors.borderWidth = 0.5F * s;
  colors.normal = {.bg = colorSpecFromRole(ColorRole::GlassCard, opacity),
                    .border = colorSpecFromRole(ColorRole::GlassCardEdge),
                    .label = colorSpecFromRole(ColorRole::Label1)};
  colors.hover = colors.normal;
  colors.hover.bg = colorSpecFromRole(ColorRole::Fill2, opacity);
  colors.pressed = colors.normal;
  colors.pressed.bg = colorSpecFromRole(ColorRole::Fill3, opacity);
  colors.disabled = colors.normal;
  button->setCustomPalette(colors);
  button->setRadius(Style::scaledRadius(Tokens::componentTileRadius, s));
  button->setControlHeight(height * s);
  button->setPadding(0.0F, Tokens::componentTilePadding * s);
  button->setGap(Tokens::spaceP12 * s);
  button->setContentAlign(roundIcon ? ButtonContentAlign::Start : ButtonContentAlign::Center);
  button->setDirection(FlexDirection::Horizontal);
  button->setAlign(FlexAlign::Center);
  const float iconSize = roundIcon ? Tokens::componentRoundIconSize * s : Tokens::componentRoundIconGlyph * s;
  auto iconBox = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center,
                          .fill = roundIcon ? std::optional(colorSpecFromRole(ColorRole::Fill2)) : std::nullopt,
                          .radius = iconSize * 0.5F, .width = iconSize, .height = iconSize},
                         ui::glyph({.glyph = std::string(glyph), .glyphSize = Tokens::componentRoundIconGlyph * s,
                                    .color = colorSpecFromRole(ColorRole::Label1)}));
  iconBox->setHitTestVisible(false);
  button->addChild(std::move(iconBox));
  auto text = ui::label({.out = labelOut, .text = label, .fontSize = Tokens::typeHeadline.size * s,
                         .fontWeight = static_cast<FontWeight>(Style::glassWeight(Tokens::typeHeadline.weight)),
                         .color = colorSpecFromRole(ColorRole::Label1), .maxLines = roundIcon ? 2 : 1});
  text->setHitTestVisible(false);
  // A half-width tile gives its label the rest of the row, so "Shut Down When Done" wraps inside the tile.
  if (roundIcon) {
    text->setFlexGrow(1.0F);
  }
  button->addChild(std::move(text));
  if (action == "reboot") {
    m_restartInput = button->inputArea();
    button->setOnClick([this, input = m_restartInput] {
      if (input == m_restartInput) { // Reject an activation from a closed or rebuilt page.
        run("reboot");
      }
    });
  } else {
    button->setOnClick([this, action = std::move(action)] { run(action); });
  }
  auto card = ui::row({.align = FlexAlign::Stretch});
  button->setFlexGrow(1.0F);
  card->addChild(std::move(button));
  return card;
}

void PowerMenuPage::run(const std::string& action) { runSessionAction(action, m_services, m_restartToFirmware); }

void runSessionAction(std::string action, const ControlCenterServices& services, bool toFirmware) {
  SessionGuard* guard = services.sessionGuard;
  if (action == "reboot" && toFirmware) {
    // Never downgrade a firmware-labelled click to ordinary Restart.
    if (guard == nullptr || !guard->firmwareSetup()) {
      return;
    }
    // The session IPC is deliberately unattended. Only this explicit click may prompt.
    // Copy before closing the panel: the services belong to the page we're dismissing.
    if (auto request = services.requestFirmwareReboot) {
      PanelManager::instance().closePanel();
      request();
    }
    return;
  }
  IpcService* ipc = services.ipc;
  PanelManager::instance().closePanel();
  if (ipc == nullptr) {
    return;
  }
  // A block inhibitor holds the machine: Restart and Shut Down wait for it ("When done", island live activity).
  if ((action == "reboot" || action == "shutdown") && guard != nullptr && !guard->blockers().empty()) {
    guard->queue(action);
    return;
  }
  // Restart, Shut Down and Log Out first ask every window to close (D3 session end).
  const bool ends = action == "reboot" || action == "shutdown" || action == "logout";
  (void)ipc->execute((ends ? "power-overlay end " : "session ") + action);
}

void PowerMenuPage::syncWho(Renderer& renderer) {
  if (m_subtitle != nullptr) {
    std::string line;
    if (const auto uptime = systemUptime(); uptime.has_value()) {
      line = i18n::tr("control-center.power-menu.up", "uptime", formatDuration(*uptime));
    }
    const UPowerState* power = m_services.upower != nullptr ? &m_services.upower->state() : nullptr;
    if (power != nullptr && power->isPresent) {
      const std::string level = std::format("{:.0F} %", power->percentage);
      const std::string battery = power->state == BatteryState::Charging
          ? i18n::tr("control-center.power-menu.charging", "level", level)
          : level;
      line = line.empty() ? battery : line + " · " + battery;
    }
    m_subtitle->setText(line);
  }
  if (m_avatar != nullptr && m_services.config != nullptr) {
    const std::string path = shell::avatarDisplayPath(m_services.accounts, m_services.config->config());
    if (path != m_avatarPath && !path.empty()) {
      m_avatarPath = path;
      m_avatar->load(
          renderer, path,
          {.targetSize = static_cast<int>(std::round(m_avatar->width())), .decode = {.centerSquareCrop = true}}
      );
    }
  }
}

void PowerMenuPage::onClose() {
  if (m_watching && m_services.sessionGuard != nullptr) {
    m_services.sessionGuard->watch(false);
  }
  m_watching = false;
  m_leftAlt = false;
  m_rightAlt = false;
  m_restartToFirmware = false;
  m_people.reset();
  m_peopleHost = nullptr;
  m_peopleShown.clear();
  m_updateRow = nullptr;
  m_updateLabel = nullptr;
  m_blockerRow = nullptr;
  m_blockerTitle = nullptr;
  m_blockerBody = nullptr;
  m_restartLabel = nullptr;
  m_restartInput = nullptr;
  m_shutdownLabel = nullptr;
  m_rootLayout = nullptr;
  m_avatar = nullptr;
  m_subtitle = nullptr;
  m_avatarPath.clear();
}

void PowerMenuPage::doLayout(Renderer& renderer, float contentWidth, float bodyHeight) {
  if (m_rootLayout == nullptr) {
    return;
  }
  syncWho(renderer);
  m_rootLayout->setSize(contentWidth, bodyHeight);
  m_rootLayout->layout(renderer);
  if (m_people != nullptr) {
    m_people->layout(renderer, *m_peopleHost, *m_rootLayout);
  }
}

void PowerMenuPage::doUpdate(Renderer& renderer) {
  syncWho(renderer);
  syncPeople();
  syncState();
}

float PowerMenuPage::measureHeight(Renderer& renderer, float width) {
  if (m_rootLayout == nullptr) {
    return 0.0F;
  }
  syncWho(renderer);
  syncPeople();
  syncState();
  m_rootLayout->setSize(width, 0.0F);
  LayoutConstraints constraints;
  constraints.setExactWidth(width);
  const float height = m_rootLayout->measure(renderer, constraints).height;
  if (m_people == nullptr || !m_people->open()) {
    return height;
  }
  // A long list reaches further down than the tiles it covers.
  m_rootLayout->setSize(width, height);
  m_rootLayout->layout(renderer);
  return std::max(height, m_people->listBottom(*m_peopleHost));
}
