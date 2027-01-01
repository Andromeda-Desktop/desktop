#include "bar/bar_widget_config.h"
#include "shell/setup_wizard/setup_wizard_panel.h"

#include "auth/biometric_enrollment.h"
#include "compositors/settings_control.h"
#include "compositors/shell_wayland_connection.h"
#include "config/config_service.h"
#include "config/theme_settings.h"
#include "core/deferred_call.h"
#include "core/files/directory_scanner.h"
#include "core/files/resource_paths.h"
#include "core/input/cursor_shape.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "dbus/andromeda/software_update_service.h"
#include "dbus/link/link_service.h"
#include "dbus/system_bus.h"
#include "dbus/system_interactive_call.h"
#include "dbus/timedate/timedate_service.h"
#include "i18n/i18n.h"
#include "i18n/i18n_service.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/scene/countdown_ring_node.h"
#include "shell/desktop_layout/desktop_layout.h"
#include "shell/panel/panel_manager.h"
#include "shell/settings/settings_content_setup.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/setup_wizard/setup_wizard_import.h"
#include "system/default_app_candidates.h"
#include "app_catalog/desktop_entry.h"
#include "system/display_manager.h"
#include "system/index_client.h"
#include "system/xkb_layout_catalog.h"
#include "ui/builders.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/palette.h"
#include "ui/scroll_into_view.h"
#include "ui/style.h"
#include "util/qr_image.h"
#include "wallpaper/wallpaper_choices.h"
#include "tokens/sheet.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <glib.h>
#include <iterator>
#include <memory>
#include <optional>
#include <pwd.h>
#include <sdbus-c++/Error.h>
#include <sdbus-c++/IConnection.h>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/Types.h>
#include <sstream>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  constexpr Logger kLog("setup-wizard");

  enum PageId : int {
    kWelcome,
    kBring,
    kAppearance,
    kLayout,
    kKeyboard,
    kTimezone,
    kPhone,
    kUnlock,
    kLogin,
    kApps,
    kSearch,
    kUpdate,
    kDone
  };
  constexpr const char* kPageNames[] = {"welcome", "bring", "appearance", "layout", "keyboard", "timezone", "phone",
                                        "unlock",  "login", "apps",       "search", "update",   "done"};
  static_assert(std::size(kPageNames) == SetupWizardPanel::kPageCount);

  // Thumbnail cell: 3 equal columns in the 640 sheet (592 content - 2 x 4 card - 2 x 8 thumbs - 2 x 8 gaps) / 3.
  constexpr float kThumbWidth = 184.0F;
  constexpr float kThumbHeight = 80.0F;
  constexpr float kRingOutset = 4.0F;
  constexpr float kSlotWidth = 208.0F;
  constexpr float kQrSize = 160.0F;
  constexpr float kQrPadding = 12.0F;
  constexpr float kQrCode = kQrSize - 2.0F * kQrPadding;
  // Text column beside the QR box: 592 content - 8 card - 32 padding - 160 QR - 24 gap.
  constexpr float kQrTextWidth = 368.0F;
  constexpr float kEnrolCircle = 128.0F;
  constexpr float kLogoSize = 96.0F;
  constexpr float kKeycapSize = 20.0F;
  constexpr float kHeroTextWidth = 400.0F;
  constexpr float kPageDotSize = 6.0F;

  // Installed with the andromeda-link package; without it the Phone page has nothing to offer.
  constexpr auto kLinkUnit = "/usr/lib/systemd/user/andromeda-linkd.service";

  constexpr auto kFaceName = "Face";

  constexpr auto kLayoutKey = "input.keyboard.layout";
  constexpr float kChoiceWidth = 260.0F;
  constexpr float kLanguageWidth = kHeroTextWidth * 0.5F; // it shares the column with the button beside it
  // The default apps a first login asks about; Settings › Default Apps has the rest.
  constexpr default_apps::Category kWizardApps[] = {
      default_apps::Category::WebBrowser, default_apps::Category::FileManager, default_apps::Category::Mail};

  std::string_view appLabelKey(default_apps::Category category) {
    switch (category) {
    case default_apps::Category::WebBrowser:
      return "settings.default-apps.web-browser";
    case default_apps::Category::FileManager:
      return "settings.default-apps.file-manager";
    default:
      return "settings.default-apps.mail";
    }
  }


  constexpr auto kPairingPoll = std::chrono::seconds(1);
  // A StartPairing that brings neither a code nor an outcome (a malformed reply) is asked again after this.
  constexpr auto kPairingReplyWait = std::chrono::seconds(30);

  constexpr const char* kModeValues[] = {"light", "dark", "auto"};

  std::unique_ptr<Label> makeLabel(
      std::string_view text, const Tokens::Type& type, float scale, ColorRole role,
      FontWeight weight = FontWeight::Normal
  ) {
    return ui::label({
        .text = std::string(text),
        .fontSize = type.size * scale,
        .fontWeight = weight,
        .color = colorSpecFromRole(role),
    });
  }

  void styleCard(Flex& card, float scale) {
    card.setFill(colorSpecFromRole(ColorRole::GlassCard));
    card.setRadius(Style::scaledRadius(Tokens::radiusR12, scale));
    card.setBorder(colorSpecFromRole(ColorRole::GlassCardEdge), 0.5F * scale);
  }

  std::unique_ptr<Flex> makeCard(float scale) {
    auto card = ui::column({.align = FlexAlign::Stretch, .padding = Tokens::spaceP4 * scale});
    styleCard(*card, scale);
    return card;
  }

  std::unique_ptr<Flex> makeListRow(float scale, float height = Tokens::sizeRow) {
    return ui::row({
        .align = FlexAlign::Center,
        .gap = Tokens::spaceP8 * scale,
        .paddingH = Tokens::spaceP12 * scale,
        .height = height * scale,
    });
  }

  void addSeparator(Flex* card, float inset, float scale) {
    auto line = ui::column({.align = FlexAlign::Stretch});
    line->setPadding(0.0F, 0.0F, 0.0F, inset * scale);
    line->addChild(ui::separator({.color = colorSpecFromRole(ColorRole::Separator), .thickness = 1.0F * scale, .spacing = 0.0F}));
    card->addChild(std::move(line));
  }

  std::unique_ptr<Label> makeGrowLabel(std::string_view text, float scale) {
    auto label = makeLabel(text, Tokens::typeBody, scale, ColorRole::Label1, FontWeight::Medium);
    label->setFlexGrow(1.0F);
    label->setMaxLines(1);
    return label;
  }

  std::unique_ptr<Button> makeRowButton(std::string_view text, ButtonVariant variant, float scale, std::function<void()> onClick, Button** out = nullptr) {
    return ui::button({
        .out = out,
        .text = std::string(text),
        .fontSize = Style::fontSizeBody * scale,
        .variant = variant,
        .minWidth = 64.0F * scale,
        .minHeight = Style::controlHeight * scale,
        .paddingH = Tokens::spaceP12 * scale,
        .radius = Style::scaledRadius(Tokens::radiusR8, scale),
        .onClick = std::move(onClick),
    });
  }

  std::unique_ptr<Flex> makeKeycap(std::string_view text, float scale) {
    auto cap = ui::row({
        .align = FlexAlign::Center,
        .justify = FlexJustify::Center,
        .paddingH = 6.0F * scale,
        .radius = Style::scaledRadius(Tokens::radiusR4, scale),
        .border = colorSpecFromRole(ColorRole::Separator),
        .borderWidth = 1.0F * scale,
        .minWidth = kKeycapSize * scale,
        .height = kKeycapSize * scale,
    });
    cap->addChild(makeLabel(text, Tokens::typeCaption, scale, ColorRole::Label2, FontWeight::Medium));
    return cap;
  }

  std::unique_ptr<Flex> makeChip(std::string_view text, float scale) {
    auto chip = ui::row({
        .align = FlexAlign::Center,
        .paddingH = Tokens::spaceP8 * scale,
        .fill = colorSpecFromRole(ColorRole::Fill2),
        .radius = Style::scaledRadius(Tokens::radiusR12, scale),
        .height = Tokens::sizeControlS * scale,
    });
    chip->addChild(makeLabel(text, Tokens::typeFootnote, scale, ColorRole::Label2, FontWeight::Medium));
    return chip;
  }

  void setRing(Flex* ring, bool on, ColorRole role, float scale) {
    if (ring == nullptr) {
      return;
    }
    if (on) {
      ring->setBorder(colorSpecFromRole(role), 2.0F * scale);
    } else {
      ring->clearBorder();
    }
  }

  void show(Node* node, bool on) {
    if (node != nullptr) {
      node->setVisible(on);
      node->setParticipatesInLayout(on);
    }
  }

  // callMethodAsync throws, not replies, when the connection itself is gone.

  std::string currentUser() {
    if (const passwd* pw = getpwuid(getuid()); pw != nullptr && pw->pw_name != nullptr) {
      return pw->pw_name;
    }
    const char* user = std::getenv("USER");
    return user != nullptr ? user : "";
  }

  std::string spacedCode(const std::string& code) {
    return code.size() == 6 ? code.substr(0, 3) + " " + code.substr(3) : code;
  }

} // namespace

SetupWizardPanel::SetupWizardPanel(
    ConfigService* config, ShellWaylandConnection* wayland, LinkService* link, SystemBus* systemBus,
    std::function<SoftwareUpdateService*()> updates
)
    : m_config(config), m_link(link), m_systemBus(systemBus), m_updates(std::move(updates)), m_user(currentUser()),
      m_wayland(wayland) {
  // An import, and its undo, change which pages the wizard still has to ask.
  if (m_config != nullptr) {
    m_config->addReloadCallback(
        // An open wizard relabels its pages and asks again which to show.
        [this, alive = std::weak_ptr<bool>(m_alive)](const ConfigChangeSet&) {
          return !alive.expired() && m_root != nullptr;
        },
        [this, alive = std::weak_ptr<bool>(m_alive)] {
          if (!alive.expired()) {
            syncPages();
          }
        },
        "setup-wizard"
    );
  }
}

SetupWizardPanel::~SetupWizardPanel() { stopEnrol(); }

bool SetupWizardPanel::isFirstRun(const ConfigService& config) { return config.shouldRunSetupWizard(); }

void SetupWizardPanel::addOverlay(Node* node, Node* host, float outset) {
  node->setParticipatesInLayout(false);
  m_overlays.push_back({.node = node, .host = host, .outset = outset});
}

void SetupWizardPanel::create() {
  const float scale = contentScale();
  m_pickedLoaded = false;
  m_preview = false;
  // Update1 lists pacman or apt updates; the client exists whenever there is a session bus.
  m_updateChecker = static_cast<bool>(m_updates);
  // Back from a password prompt, the switch that asked for it may still run or have its answer to show.
  if (m_firstStart != first_start::State::Prompted) {
    probeLogin();
  }
  probeKeyboard();
  if (m_systemBus != nullptr && m_timedate == nullptr) {
    m_timedate = std::make_unique<TimeDateService>(*m_systemBus, [this] { syncTimezone(); });
  }
  std::error_code linkEc;
  m_linkInstalled = (m_link != nullptr && m_link->available()) || std::filesystem::exists(kLinkUnit, linkEc);

  if (m_import == nullptr) {
    m_import = std::make_unique<SetupWizardImport>(SetupWizardImport::Host{
        .config = m_config,
        .scale = [this] { return contentScale(); },
        .compositor = [this]() -> const SettingsControl* { return m_compositorSettings.get(); },
        .switched =
            [this] {
              if (m_root != nullptr && m_step == kBring) {
                advance(1);
              }
            },
        .folder = m_setupFolder,
        .steps = m_setupSteps,
    });
  }
  m_import->opened();

  auto frame = ui::node({.out = &m_frame});
  // The import sheet dims the whole card and keeps its round corners.
  const float card = Style::scaledRadius(Tokens::componentSheetRadius, scale);
  frame->setClipRadii(Radii(card, card, card, card));
  frame->addChild(buildCard(scale));
  setRoot(std::move(frame));
  probeUnlock();
  probeSearch();
  m_step = kWelcome;
  m_qrUri.clear();
  kLog.info("page {}", kPageNames[m_step]);
  syncPages();
  syncSelection();
}

// The pages and the footer under them.
std::unique_ptr<Flex> SetupWizardPanel::buildCard(float scale) {
  m_overlays.clear();
  m_modeArts.clear();
  auto root = ui::column({.out = &m_root, .align = FlexAlign::Stretch});

  auto pages = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
  m_crests = {};
  // A page with a picture keeps it and the title; the others keep the title.
  const auto pictured = [this, &pages, scale](int page, std::unique_ptr<Flex> column) {
    pages->addChild(scrollBelow(page, std::move(column), 2, FlexAlign::Center, scale));
  };
  const auto titled = [this, &pages, scale](int page, std::unique_ptr<Flex> column) {
    pages->addChild(scrollBelow(page, std::move(column), 1, FlexAlign::Stretch, scale));
  };
  pictured(kWelcome, buildWelcome(scale));
  pictured(kBring, buildBring(scale));
  titled(kAppearance, buildAppearance(scale));
  titled(kLayout, buildLayout(scale));
  titled(kKeyboard, buildKeyboard(scale));
  titled(kTimezone, buildTimezone(scale));
  titled(kPhone, buildPhone(scale));
  titled(kUnlock, buildUnlock(scale));
  titled(kLogin, buildLogin(scale));
  titled(kApps, buildApps(scale));
  titled(kSearch, buildSearch(scale));
  titled(kUpdate, buildUpdate(scale));
  pictured(kDone, buildDone(scale));
  root->addChild(std::move(pages));

  auto footer = ui::row({
      .out = &m_footer,
      .align = FlexAlign::Center,
      .padding = Tokens::spaceP24 * scale,
  });
  auto lead = ui::row({.align = FlexAlign::Center, .width = kSlotWidth * scale});
  lead->addChild(makeRowButton(i18n::tr("setup-wizard.skip"), ButtonVariant::Ghost, scale, [this] {
    if (m_step == kWelcome) {
      commit();
    } else {
      advance(-1);
    }
  }, &m_leadButton));
  footer->addChild(std::move(lead));

  auto dots = ui::row({
      .align = FlexAlign::Center,
      .justify = FlexJustify::Center,
      .gap = kPageDotSize * scale,
      .height = Style::spaceLg * scale,
      .flexGrow = 1.0F,
  });
  for (int i = 0; i < kPageCount; ++i) {
    dots->addChild(ui::row({
        .out = &m_dots[static_cast<std::size_t>(i)],
        .radius = kPageDotSize * 0.5F * scale,
        .width = kPageDotSize * scale,
        .height = kPageDotSize * scale,
    }));
  }
  footer->addChild(std::move(dots));

  auto trail = ui::row({
      .align = FlexAlign::Center,
      .justify = FlexJustify::End,
      .gap = Tokens::spaceP8 * scale,
      .width = kSlotWidth * scale,
  });
  trail->addChild(makeRowButton(
      i18n::tr("setup-wizard.set-up-later"), ButtonVariant::Ghost, scale, [this] { advance(1); }, &m_laterButton
  ));
  trail->addChild(ui::button({
      .out = &m_primaryButton,
      .text = i18n::tr("setup-wizard.get-started"),
      .fontSize = Style::fontSizeBody * scale,
      .variant = ButtonVariant::Primary,
      .minWidth = 96.0F * scale,
      .minHeight = Style::controlHeight * scale,
      .paddingH = Tokens::spaceP12 * scale,
      .radius = Style::controlHeight * scale * 0.5F,
      .onClick = [this] { advance(1); },
  }));
  footer->addChild(std::move(trail));
  root->addChild(std::move(footer));
  return root;
}

// Every word of the card is set while it is built, so another language builds it again.
void SetupWizardPanel::pickLanguage(std::string_view code) {
  if (m_config == nullptr || i18n::Service::instance().language() == code) {
    return;
  }
  m_config->setOverride({"shell", "lang"}, std::string(code));
  // Deferred: this runs inside the menu of the select that goes away.
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    if (m_root == nullptr || m_frame == nullptr) {
      return;
    }
    kLog.info("language {}", i18n::Service::instance().language());
    m_frame->removeChild(m_root);
    m_frame->insertChildAt(0, buildCard(contentScale()));
    syncKeyboard();
    syncTimezone();
    syncPages();
    syncSelection();
    PanelManager::instance().refreshPanel("setup-wizard");
  });
}

std::unique_ptr<Flex> SetupWizardPanel::makePage(int page, float scale, std::string_view titleKey, std::string_view bodyKey) {
  auto column = ui::column({
      .out = &m_pages[static_cast<std::size_t>(page)],
      .align = FlexAlign::Stretch,
      .flexGrow = 1.0F,
      .configure = [scale](Flex& f) { f.setPadding(Tokens::spaceP24 * scale, Tokens::spaceP24 * scale, 0.0F, Tokens::spaceP24 * scale); },
  });
  auto title = makeLabel(i18n::tr(titleKey), Tokens::typeTitle1, scale, ColorRole::Label1, FontWeight::SemiBold);
  title->setTextAlign(TextAlign::Center);
  column->addChild(std::move(title));
  auto text = ui::column({.align = FlexAlign::Center});
  text->setPadding(Tokens::spaceP4 * scale, 0.0F, 0.0F, 0.0F);
  auto body = makeLabel(i18n::tr(bodyKey), Tokens::typeBody, scale, ColorRole::Label2, FontWeight::Medium);
  body->setTextAlign(TextAlign::Center);
  body->setMaxWidth(560.0F * scale);
  body->setMaxLines(2);
  text->addChild(std::move(body));
  column->addChild(std::move(text));
  column->addChild(ui::node({.height = Tokens::spaceP24 * scale}));
  return column;
}

std::unique_ptr<Flex>
SetupWizardPanel::scrollBelow(int page, std::unique_ptr<Flex> column, std::size_t fixed, FlexAlign align, float scale) {
  // Room for the selection rings, which reach past their frames, inside the scroll view's clip.
  const float ring = kRingOutset * scale;
  const float side = Tokens::spaceP24 * scale - ring;
  // A centred page keeps clear of the sheet's edges once its content fills it.
  const float top = align == FlexAlign::Center ? Tokens::spaceP8 * scale : column->paddingTop();
  const float bottom = align == FlexAlign::Center ? Tokens::spaceP8 * scale : column->paddingBottom();
  column->setPadding(top, side, bottom, side);
  auto scroll = ui::scrollView({
      .out = &m_scrolls[static_cast<std::size_t>(page)],
      .contentScale = scale,
      .viewportPaddingH = ring,
      .viewportPaddingV = 0.0F,
      .configure = [scale](ScrollView& view) {
        view.setFlexShrink(1.0F);
        view.setEdgeFade(Tokens::spaceP24 * scale);
      },
  });
  Flex* content = scroll->content();
  content->setAlign(align);
  while (column->children().size() > fixed) {
    content->addChild(column->removeChild(column->children()[fixed].get()));
  }
  // A scroll view takes its width from a stretching column only; the fixed children keep their alignment in their own.
  for (std::size_t i = 0; align == FlexAlign::Center && i < fixed; ++i) {
    auto child = column->removeChild(column->children().front().get());
    auto centred = ui::column({.align = align});
    centred->addChild(std::move(child));
    column->addChild(std::move(centred));
  }
  column->setAlign(FlexAlign::Stretch);
  column->addChild(std::move(scroll));
  return column;
}

std::unique_ptr<Flex> SetupWizardPanel::makeCrest(int page, float scale, std::unique_ptr<Node> picture, float gap) {
  auto crest = ui::column({.out = &m_crests[static_cast<std::size_t>(page)], .align = FlexAlign::Center});
  crest->addChild(std::move(picture));
  crest->addChild(ui::node({.height = gap * scale}));
  return crest;
}

std::unique_ptr<Flex> SetupWizardPanel::makeAlertRow(float scale, Label** textOut, std::function<void()> onRetry) {
  auto row = makeListRow(scale);
  row->addChild(ui::glyph({.glyph = "alert-circle", .glyphSize = Tokens::sizeSymbol * scale, .color = colorSpecFromRole(ColorRole::DangerText)}));
  auto text = makeGrowLabel("", scale);
  *textOut = text.get();
  row->addChild(std::move(text));
  if (onRetry) {
    row->addChild(makeRowButton(i18n::tr("setup-wizard.try-again"), ButtonVariant::Ghost, scale, std::move(onRetry)));
  }
  return row;
}

std::unique_ptr<Flex> SetupWizardPanel::buildWelcome(float scale) {
  auto page = ui::column({
      .out = &m_pages[kWelcome],
      .align = FlexAlign::Center,
      .justify = FlexJustify::Center,
      .paddingH = Tokens::spaceP24 * scale,
      .flexGrow = 1.0F,
  });
  page->addChild(makeCrest(
      kWelcome, scale, ui::image({.out = &m_logo, .width = kLogoSize * scale, .height = kLogoSize * scale}),
      Tokens::spaceP24
  ));
  auto title = makeLabel(i18n::tr("setup-wizard.title"), Tokens::typeLarge, scale, ColorRole::Label1, FontWeight::SemiBold);
  title->setTextAlign(TextAlign::Center);
  title->setMaxWidth(480.0F * scale);
  title->setMaxLines(2);
  page->addChild(std::move(title));
  page->addChild(ui::node({.height = Tokens::spaceP8 * scale}));
  auto body = makeLabel(i18n::tr("setup-wizard.welcome-body"), Tokens::typeBody, scale, ColorRole::Label2, FontWeight::Medium);
  body->setTextAlign(TextAlign::Center);
  body->setMaxWidth(400.0F * scale);
  body->setMaxLines(2);
  page->addChild(std::move(body));
  page->addChild(ui::node({.height = Tokens::spaceP24 * scale}));
  const float buttonHeight = Tokens::sizeControlL * scale;
  auto choices = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
  std::vector<std::string> languages;
  std::optional<std::size_t> language;
  for (const auto& option : i18n::kSupportedLanguages) {
    if (option.code == i18n::Service::instance().language()) {
      language = languages.size();
    }
    languages.emplace_back(option.displayName);
  }
  choices->addChild(ui::select({
      .options = std::move(languages),
      .selectedIndex = language,
      .fontSize = Style::fontSizeBody * scale,
      .controlHeight = buttonHeight,
      .horizontalPadding = Tokens::spaceP16 * scale,
      .width = kLanguageWidth * scale,
      .onSelectionChanged =
          [this](std::size_t index, std::string_view /*label*/) { pickLanguage(i18n::kSupportedLanguages[index].code); },
      .configure = [&](Select& select) { select.setFieldRadius(Style::pillRadius(buttonHeight, buttonHeight)); },
  }));
  choices->addChild(ui::button({
      .text = i18n::tr("settings.navigation.sections.accessibility"),
      .glyph = "accessible",
      .fontSize = Style::fontSizeBody * scale,
      .glyphSize = Tokens::sizeSymbolL * scale,
      .variant = ButtonVariant::Secondary,
      .minHeight = buttonHeight,
      .paddingRight = Tokens::spaceP20 * scale,
      .paddingLeft = Tokens::spaceP16 * scale,
      .gap = Tokens::spaceP8 * scale,
      .radius = Style::pillRadius(buttonHeight, buttonHeight),
      .onClick = [this] { apply(first_start::Event::AccessibilityPressed); },
  }));
  page->addChild(std::move(choices));
  return page;
}

std::unique_ptr<Flex> SetupWizardPanel::buildBring(float scale) {
  auto page = ui::column({
      .out = &m_pages[kBring],
      .align = FlexAlign::Center,
      .justify = FlexJustify::Center,
      .paddingH = Tokens::spaceP24 * scale,
      .flexGrow = 1.0F,
  });
  auto tile = ui::column({
      .align = FlexAlign::Center,
      .justify = FlexJustify::Center,
      .fill = colorSpecFromRole(ColorRole::Accent),
      .radius = Style::scaledRadius(Tokens::radiusR20, scale),
      .width = Tokens::spaceP64 * scale,
      .height = Tokens::spaceP64 * scale,
  });
  tile->addChild(
      ui::glyph(
          {.glyph = "package-import",
           .glyphSize = Tokens::spaceP32 * scale,
           .color = colorSpecFromRole(ColorRole::OnAccent)}
      )
  );
  page->addChild(makeCrest(kBring, scale, std::move(tile), Tokens::spaceP16));
  page->addChild(
      makeLabel(i18n::tr("setup-wizard.bring-title"), Tokens::typeLarge, scale, ColorRole::Label1, FontWeight::SemiBold)
  );
  page->addChild(ui::node({.height = Tokens::spaceP8 * scale}));
  auto body =
      makeLabel(i18n::tr("setup-wizard.bring-body"), Tokens::typeBody, scale, ColorRole::Label2, FontWeight::Medium);
  body->setTextAlign(TextAlign::Center);
  body->setMaxWidth(480.0F * scale);
  body->setMaxLines(2);
  page->addChild(std::move(body));
  page->addChild(ui::node({.height = Tokens::spaceP24 * scale}));

  auto card = makeCard(scale);
  card->setFillWidth(true);
  const auto addRow = [this, scale, &card](
                          std::string_view glyph, const char* title, const char* subtitle, std::function<void()> onClick
                      ) {
    Flex* row = settings::page_rows::addTwoLineRow(*card, glyph, i18n::tr(title), i18n::tr(subtitle), scale);
    row->setPadding(0.0F, Tokens::spaceP12 * scale, 0.0F, Tokens::spaceP12 * scale);
    row->addChild(settings::page_rows::chevronButton(i18n::tr(title), scale, [this, onClick = std::move(onClick)] {
      if (!m_preview) {
        onClick();
      }
    }));
  };
  addRow("file-settings", "setup-wizard.bring-file", "setup-wizard.bring-file-sub", [this] {
    m_import->choose(false);
  });
  addSeparator(card.get(), 12.0F, scale);
  addRow("folder", "setup-wizard.bring-folder", "setup-wizard.bring-folder-sub", [this] { m_import->choose(true); });
  addSeparator(card.get(), 12.0F, scale);
  addRow("device-desktop", "setup-wizard.bring-new", "setup-wizard.bring-new-sub", [this] { advance(1); });
  settings::SettingsControlFactory::bindRowClicks(*card);
  page->addChild(std::move(card));
  return page;
}

std::unique_ptr<Flex> SetupWizardPanel::makeThumb(
    float scale, std::string_view label, std::function<void()> onClick, Flex** frameOut, Flex** ringOut,
    Label** labelOut
) {
  auto cell = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Tokens::spaceP8 * scale,
      .width = kThumbWidth * scale,
  });
  auto frame = ui::column({
      .out = frameOut,
      .align = FlexAlign::Stretch,
      .fill = colorSpecFromRole(ColorRole::Fill1),
      .radius = Style::scaledRadius(Tokens::radiusR8, scale),
      .clipChildren = true,
      .height = kThumbHeight * scale,
  });
  Flex* framePtr = frame.get();
  cell->addChild(std::move(frame));

  auto ring = ui::row({.out = ringOut, .radius = Style::scaledRadius(Tokens::radiusR8, scale) + kRingOutset * scale});
  addOverlay(cell->addChild(std::move(ring)), framePtr, kRingOutset * scale);

  auto text = makeLabel(label, Tokens::typeFootnote, scale, ColorRole::Label2, FontWeight::Medium);
  text->setTextAlign(TextAlign::Center);
  text->setMaxWidth(kThumbWidth * scale);
  text->setMaxLines(1);
  if (labelOut != nullptr) {
    *labelOut = text.get();
  }
  cell->addChild(std::move(text));

  auto area = ui::inputArea({});
  area->setCursorShape(CursorShape::Pointer);
  area->setOnClick([onClick = std::move(onClick)](const InputArea::PointerData&) { onClick(); });
  Flex* cellPtr = cell.get();
  addOverlay(cell->addChild(std::move(area)), cellPtr, 0.0F);
  return cell;
}

std::unique_ptr<Flex> SetupWizardPanel::buildAppearance(float scale) {
  const auto& cfg = m_config->config();
  auto page = makePage(kAppearance, scale, "setup-wizard.appearance-title", "setup-wizard.appearance-body");

  const ThemeMode mode = themeSettings(cfg).mode;
  m_mode = mode == ThemeMode::Dark ? 1 : (mode == ThemeMode::Auto ? 2 : 0);
  {
    auto card = makeCard(scale);
    auto thumbs = ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP8 * scale, .padding = Tokens::spaceP8 * scale});
    const std::string labels[] = {
        i18n::tr("settings.options.theme.mode.light"), i18n::tr("settings.options.theme.mode.dark"),
        i18n::tr("common.states.auto")
    };
    for (int i = 0; i < 3; ++i) {
      Flex* frame = nullptr;
      auto cell = makeThumb(
          scale, labels[i],
          [this, i] {
            m_mode = i;
            m_config->setOverride({"theme", "mode"}, std::string(kModeValues[i]));
            syncSelection();
          },
          &frame, &m_modeRings[static_cast<std::size_t>(i)], &m_modeLabels[static_cast<std::size_t>(i)]
      );
      ModeArt art{.box = frame, .mode = i};
      art.wallpaper = static_cast<Image*>(frame->addChild(ui::image({.fit = ImageFit::Cover})));
      art.wallpaper->setParticipatesInLayout(false);
      const bool light = i != 1;
      const auto pill = light ? Color{1.0F, 1.0F, 1.0F, 0.72F} : Color{0.11F, 0.11F, 0.125F, 0.72F};
      const auto win = light ? Color{0.949F, 0.949F, 0.965F, 1.0F} : Color{0.118F, 0.118F, 0.133F, 1.0F};
      const auto bar = light ? Color{0.0F, 0.0F, 0.0F, 0.12F} : Color{1.0F, 1.0F, 1.0F, 0.16F};
      const auto darkPill = Color{0.11F, 0.11F, 0.125F, 0.72F};
      const auto darkWin = Color{0.118F, 0.118F, 0.133F, 1.0F};
      const auto darkBar = Color{1.0F, 1.0F, 1.0F, 0.16F};
      const Color colors[] = {pill, i == 2 ? darkPill : pill, win, bar};
      for (const auto& color : colors) {
        auto part = ui::row({});
        part->setFill(color);
        art.parts.push_back(static_cast<Flex*>(frame->addChild(std::move(part))));
      }
      if (i == 2) {
        for (const auto& color : {darkWin, darkBar}) {
          auto part = ui::row({});
          part->setFill(color);
          art.parts.push_back(static_cast<Flex*>(frame->addChild(std::move(part))));
        }
      }
      for (Flex* part : art.parts) {
        part->setParticipatesInLayout(false);
      }
      m_modeArts.push_back(std::move(art));
      thumbs->addChild(std::move(cell));
    }
    card->addChild(std::move(thumbs));
    page->addChild(std::move(card));
  }
  page->addChild(ui::node({.height = Tokens::spaceP16 * scale}));


  {
    const std::string bundled = paths::assetPath("andromeda-wallpaper.png").string();
    const std::string current = wallpaperChoices(*m_config).getDefaultWallpaperPath();
    if (!current.empty() && current != bundled) {
      m_pickedPath = current;
      m_wallpaper = 1;
    }
    auto card = makeCard(scale);
    auto thumbs = ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP8 * scale, .padding = Tokens::spaceP8 * scale});
    Flex* frame = nullptr;
    auto andromeda = makeThumb(
        scale, i18n::tr("setup-wizard.andromeda-wallpaper"),
        [this, bundled] {
          m_wallpaper = 0;
          wallpaperChoices(*m_config).setWallpaperPath(std::nullopt, bundled);
          syncSelection();
        },
        &frame, &m_wallpaperRings[0], &m_wallpaperLabels[0]
    );
    m_bundledImage = static_cast<Image*>(frame->addChild(ui::image({.fit = ImageFit::Cover, .flexGrow = 1.0F})));
    thumbs->addChild(std::move(andromeda));

    auto choose = makeThumb(
        scale, m_pickedPath.empty() ? i18n::tr("setup-wizard.choose") : std::filesystem::path(m_pickedPath).filename().string(),
        [this] { chooseWallpaper(); }, &frame, &m_wallpaperRings[1], &m_wallpaperLabels[1]
    );
    frame->setAlign(FlexAlign::Center);
    frame->setJustify(FlexJustify::Center);
    m_addGlyph = frame->addChild(ui::glyph({
        .glyph = "plus",
        .glyphSize = 20.0F * scale,
        .color = colorSpecFromRole(ColorRole::Label2),
    }));
    m_pickedImage = static_cast<Image*>(frame->addChild(ui::image({.fit = ImageFit::Cover})));
    m_pickedImage->setParticipatesInLayout(false);
    thumbs->addChild(std::move(choose));
    card->addChild(std::move(thumbs));
    page->addChild(std::move(card));
  }
  return page;
}

std::unique_ptr<Flex> SetupWizardPanel::buildPhone(float scale) {
  auto page = makePage(kPhone, scale, "setup-wizard.phone-title", "setup-wizard.phone-body");

  auto card = makeCard(scale);
  m_phoneCard = card.get();
  auto wrap = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP24 * scale, .padding = Tokens::spaceP16 * scale});
  auto qr = ui::column({
      .out = &m_qrBox,
      .align = FlexAlign::Center,
      .justify = FlexJustify::Center,
      .fill = colorSpecFromRole(ColorRole::Fill1),
      .radius = Style::scaledRadius(Tokens::radiusR12, scale),
      .width = kQrSize * scale,
      .height = kQrSize * scale,
  });
  m_qrGlyph = qr->addChild(ui::glyph({.glyph = "qrcode", .glyphSize = 48.0F * scale, .color = colorSpecFromRole(ColorRole::Label3)}));
  m_qrImage = static_cast<Image*>(qr->addChild(ui::image({
      .fit = ImageFit::Contain,
      .width = kQrCode * scale,
      .height = kQrCode * scale,
  })));
  m_pairedGlyph = qr->addChild(ui::glyph({.glyph = "circle-check", .glyphSize = 48.0F * scale, .color = colorSpecFromRole(ColorRole::Success)}));
  wrap->addChild(std::move(qr));

  auto text = ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F});
  auto headline = makeLabel("", Tokens::typeHeadline, scale, ColorRole::Label1, FontWeight::SemiBold);
  headline->setMaxWidth(kQrTextWidth * scale);
  headline->setMaxLines(1);
  m_phoneHeadline = headline.get();
  text->addChild(std::move(headline));
  text->addChild(ui::node({.height = Tokens::spaceP4 * scale}));
  auto body = makeLabel("", Tokens::typeParagraph, scale, ColorRole::Label2, FontWeight::Medium);
  body->setMaxWidth(kQrTextWidth * scale);
  body->setMaxLines(3);
  m_phoneBody = body.get();
  text->addChild(std::move(body));
  auto code = ui::label({
      .text = "",
      .fontSize = Tokens::typeTitle1.size * scale,
      .fontWeight = FontWeight::SemiBold,
      .fontFeatures = "tnum",
      .color = colorSpecFromRole(ColorRole::Label1),
  });
  m_phoneCodeLabel = code.get();
  auto codeBox = ui::column({.align = FlexAlign::Start});
  codeBox->setPadding(Tokens::spaceP12 * scale, 0.0F, 0.0F, 0.0F);
  codeBox->addChild(std::move(code));
  text->addChild(std::move(codeBox));
  auto status = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
  status->setPadding(Tokens::spaceP12 * scale, 0.0F, 0.0F, 0.0F);
  m_phoneStatus = status.get();
  status->addChild(ui::spinner({.color = colorSpecFromRole(ColorRole::Label2), .spinnerSize = Tokens::sizeSymbol * scale, .spinning = true}));
  status->addChild(makeLabel(i18n::tr("setup-wizard.phone-waiting"), Tokens::typeFootnote, scale, ColorRole::Label2, FontWeight::Medium));
  text->addChild(std::move(status));
  wrap->addChild(std::move(text));
  card->addChild(std::move(wrap));
  page->addChild(std::move(card));

  auto alert = makeCard(scale);
  m_phoneAlert = alert.get();
  alert->addChild(makeAlertRow(scale, &m_phoneAlertText, [this] {
    if (m_preview) {
      return;
    }
    if (m_phoneState == PhoneState::Failed && m_link != nullptr) {
      startPairing();
    }
    syncPhone();
  }));
  page->addChild(std::move(alert));
  return page;
}

std::unique_ptr<Flex> SetupWizardPanel::makeMethodRow(float scale, Method method) {
  UnlockMethod& m = method == Method::Face ? m_face : m_finger;
  auto row = makeListRow(scale, Tokens::sizeRowTwo);
  row->setGap(Tokens::spaceP12 * scale);
  m.row = row.get();
  row->addChild(ui::glyph({
      .glyph = method == Method::Face ? "face-id" : "fingerprint",
      .glyphSize = Tokens::sizeSymbolL * scale,
      .color = colorSpecFromRole(ColorRole::Label2),
  }));
  auto text = ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F});
  text->addChild(makeLabel(i18n::tr(method == Method::Face ? "setup-wizard.face" : "setup-wizard.fingerprint"), Tokens::typeBody, scale, ColorRole::Label1, FontWeight::Medium));
  auto sub = makeLabel("", Tokens::typeFootnote, scale, ColorRole::Label2, FontWeight::Medium);
  sub->setMaxLines(1);
  m.sub = sub.get();
  text->addChild(std::move(sub));
  row->addChild(std::move(text));
  row->addChild(makeRowButton(i18n::tr("setup-wizard.set-up"), ButtonVariant::Default, scale, [this, method] { startEnrol(method); }, &m.setUp));
  auto on = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
  m.on = on.get();
  on->addChild(ui::glyph({.glyph = "circle-check", .glyphSize = Tokens::sizeSymbol * scale, .color = colorSpecFromRole(ColorRole::Success)}));
  on->addChild(makeLabel(i18n::tr("setup-wizard.on"), Tokens::typeBody, scale, ColorRole::Success, FontWeight::Medium));
  row->addChild(std::move(on));
  return row;
}

std::unique_ptr<Flex> SetupWizardPanel::buildUnlock(float scale) {
  auto page = makePage(kUnlock, scale, "setup-wizard.unlock-title", "setup-wizard.unlock-body");

  auto card = makeCard(scale);
  m_methodCard = card.get();
  card->addChild(makeMethodRow(scale, Method::Face));
  addSeparator(card.get(), 44.0F, scale);
  m_unlockSeparator = card->children().back().get();
  card->addChild(makeMethodRow(scale, Method::Finger));
  page->addChild(std::move(card));

  auto enrol = makeCard(scale);
  m_enrolCard = enrol.get();
  auto block = ui::column({.align = FlexAlign::Center, .padding = Tokens::spaceP24 * scale});
  auto circle = ui::column({
      .align = FlexAlign::Center,
      .justify = FlexJustify::Center,
      .fill = colorSpecFromRole(ColorRole::Fill1),
      .radius = kEnrolCircle * 0.5F * scale,
      .width = kEnrolCircle * scale,
      .height = kEnrolCircle * scale,
  });
  auto ring = std::make_unique<CountdownRingNode>();
  ring->setThickness(Style::spaceXs * scale);
  ring->setParticipatesInLayout(false);
  m_enrolRing = static_cast<CountdownRingNode*>(circle->addChild(std::move(ring)));
  m_enrolFaceGlyph = circle->addChild(ui::glyph({.glyph = "face-id", .glyphSize = 48.0F * scale, .color = colorSpecFromRole(ColorRole::Label2)}));
  m_enrolFingerGlyph = circle->addChild(ui::glyph({.glyph = "fingerprint", .glyphSize = 48.0F * scale, .color = colorSpecFromRole(ColorRole::Label2)}));
  block->addChild(std::move(circle));
  block->addChild(ui::node({.height = Tokens::spaceP16 * scale}));
  auto headline = makeLabel("", Tokens::typeHeadline, scale, ColorRole::Label1, FontWeight::SemiBold);
  m_enrolHeadline = headline.get();
  block->addChild(std::move(headline));
  block->addChild(ui::node({.height = Tokens::spaceP4 * scale}));
  auto prompt = makeLabel("", Tokens::typeParagraph, scale, ColorRole::Label2, FontWeight::Medium);
  prompt->setTextAlign(TextAlign::Center);
  prompt->setMaxWidth(480.0F * scale);
  prompt->setMaxLines(2);
  m_enrolPromptLabel = prompt.get();
  block->addChild(std::move(prompt));
  block->addChild(ui::node({.height = Tokens::spaceP16 * scale}));
  block->addChild(makeRowButton(i18n::tr("setup-wizard.cancel"), ButtonVariant::Default, scale, [this] { stopEnrol(); syncPages(); }));
  enrol->addChild(std::move(block));
  page->addChild(std::move(enrol));
  return page;
}

std::unique_ptr<Flex> SetupWizardPanel::buildLayout(float scale) {
  auto page = makePage(kLayout, scale, "setup-wizard.layout-title", "setup-wizard.layout-body");
  m_layoutPick = desktop_layout::current(m_config->config(), m_compositorSettings.get());
  auto card = makeCard(scale);
  auto grid = ui::column({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .padding = Tokens::spaceP8 * scale});
  std::unique_ptr<Flex> row;
  for (std::size_t i = 0; i < desktop_layout::kPresets.size(); ++i) {
    const std::string preset(desktop_layout::kPresets[i]);
    if (row == nullptr) {
      row = ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP8 * scale});
    }
    Flex* frame = nullptr;
    auto cell = makeThumb(
        scale, i18n::tr("settings.desktop-layout.options." + preset), [this, preset] { applyLayout(preset); }, &frame,
        &m_layoutRings[i], &m_layoutLabels[i]
    );
    // The 64 x 40 card at 2x, centred in the wider thumb (the same card as Settings › Appearance).
    auto card = desktop_layout::preview(
        preset, 128.0F * scale, kThumbHeight * scale, scale, settings::metrics::kPickerRadius
    );
    card->setParticipatesInLayout(false);
    card->setPosition((kThumbWidth - 128.0F) * 0.5F * scale, 0.0F);
    frame->addChild(std::move(card));
    row->addChild(std::move(cell));
    if (i % 2 == 1) {
      grid->addChild(std::move(row));
    }
  }
  card->addChild(std::move(grid));
  page->addChild(std::move(card));
  return page;
}

void SetupWizardPanel::applyLayout(const std::string& preset) {
  m_layoutPick = preset;
  desktop_layout::apply(preset, *m_config, m_compositorSettings.get());
  syncSelection();
}

std::unique_ptr<Flex> SetupWizardPanel::buildKeyboard(float scale) {
  auto page = makePage(kKeyboard, scale, "setup-wizard.keyboard-title", "setup-wizard.keyboard-body");
  auto card = makeCard(scale);
  auto row = makeListRow(scale);
  row->addChild(makeGrowLabel(i18n::tr("setup-wizard.keyboard-layout"), scale));
  std::vector<std::string> labels;
  const xkb::Catalog catalog = xkb::loadCatalog();
  m_layoutNames.clear();
  m_layout.clear();
  for (const xkb::Layout& layout : catalog.layouts) {
    if (layout.name == "custom") {
      continue; // "A user-defined custom Layout": an empty file unless the user wrote one
    }
    m_layoutNames.push_back(layout.name);
    labels.push_back(layout.description);
  }
  row->addChild(ui::select({
      .out = &m_layoutSelect,
      .options = std::move(labels),
      .clearSelection = true,
      .placeholder = i18n::tr("setup-wizard.keyboard-system"),
      .fontSize = Style::fontSizeBody * scale,
      .controlHeight = Style::controlHeightSm * scale,
      .horizontalPadding = Tokens::spaceP8 * scale,
      .width = kChoiceWidth * scale,
      .onSelectionChanged =
          [this](std::size_t index, std::string_view /*label*/) {
            if (index >= m_layoutNames.size() || m_compositorSettings == nullptr) {
              return;
            }
            // Replace only the default (first) input source; the others and their variants stay.
            m_layout = m_layoutNames[index];
            std::string layouts = m_compositorSettings->value(kLayoutKey);
            std::string variants = m_compositorSettings->value("input.keyboard.variant");
            const auto rest = [](const std::string& list) {
              const auto comma = list.find(',');
              return comma == std::string::npos ? std::string{} : list.substr(comma);
            };
            m_compositorSettings->set(kLayoutKey, m_layout + rest(layouts));
            m_compositorSettings->set("input.keyboard.variant", rest(variants));
          },
  }));
  card->addChild(std::move(row));
  addSeparator(card.get(), 12.0F, scale);
  auto test = makeListRow(scale);
  test->addChild(ui::input({
      .placeholder = i18n::tr("setup-wizard.keyboard-test"),
      .fontSize = Style::fontSizeBody * scale,
      .controlHeight = Style::controlHeightSm * scale,
      .flexGrow = 1.0F,
  }));
  card->addChild(std::move(test));
  page->addChild(std::move(card));
  return page;
}

std::unique_ptr<Flex> SetupWizardPanel::buildTimezone(float scale) {
  auto page = makePage(kTimezone, scale, "setup-wizard.timezone-title", "setup-wizard.timezone-body");
  auto card = makeCard(scale);
  auto zone = makeListRow(scale);
  zone->addChild(makeGrowLabel(i18n::tr("setup-wizard.timezone-zone"), scale));
  m_zoneCount = 0;
  zone->addChild(ui::select({
      .out = &m_zoneSelect,
      .fontSize = Style::fontSizeBody * scale,
      .controlHeight = Style::controlHeightSm * scale,
      .horizontalPadding = Tokens::spaceP8 * scale,
      .width = kChoiceWidth * scale,
      .onSelectionChanged =
          [this](std::size_t index, std::string_view /*label*/) {
            if (m_timedate != nullptr && index < m_timedate->timezones().size()) {
              m_timedate->setTimezone(m_timedate->timezones()[index]);
            }
          },
  }));
  card->addChild(std::move(zone));
  addSeparator(card.get(), 12.0F, scale);
  auto ntp = makeListRow(scale);
  ntp->addChild(makeGrowLabel(i18n::tr("setup-wizard.timezone-auto"), scale));
  ntp->addChild(ui::toggle({
      .out = &m_ntpToggle,
      .checked = m_timedate != nullptr && m_timedate->ntp(),
      .scale = scale,
      .onChange =
          [this](bool on) {
            if (m_timedate != nullptr) {
              m_timedate->setNtp(on);
            }
          },
  }));
  card->addChild(std::move(ntp));
  page->addChild(std::move(card));
  auto error = makeLabel("", Tokens::typeFootnote, scale, ColorRole::DangerText, FontWeight::Medium);
  error->setMaxLines(2);
  m_zoneError = error.get();
  page->addChild(ui::node({.height = Tokens::spaceP8 * scale}));
  page->addChild(std::move(error));
  return page;
}

std::unique_ptr<Flex> SetupWizardPanel::buildApps(float scale) {
  auto page = makePage(kApps, scale, "setup-wizard.apps-title", "setup-wizard.apps-body");
  auto card = makeCard(scale);
  m_appRows = 0;
  const auto entries = desktopEntriesSnapshot();
  for (const default_apps::Category category : kWizardApps) {
    const std::vector<const DesktopEntry*> candidates =
        entries != nullptr ? default_apps::candidatesForCategory(*entries, category) : std::vector<const DesktopEntry*>{};
    if (candidates.size() < 2) {
      continue;
    }
    const std::string current = default_apps::effectiveDefault(category);
    std::vector<std::string> labels;
    std::vector<std::string> ids;
    std::optional<std::size_t> selected;
    for (const DesktopEntry* entry : candidates) {
      if (entry->id + ".desktop" == current) {
        selected = ids.size();
      }
      ids.push_back(entry->id + ".desktop");
      labels.push_back(entry->name);
    }
    if (m_appRows > 0) {
      addSeparator(card.get(), 12.0F, scale);
    }
    ++m_appRows;
    auto row = makeListRow(scale);
    row->addChild(makeGrowLabel(i18n::tr(appLabelKey(category)), scale));
    row->addChild(ui::select({
        .options = std::move(labels),
        .selectedIndex = selected,
        .clearSelection = !selected.has_value(),
        .placeholder = i18n::tr("setup-wizard.apps-none"),
        .fontSize = Style::fontSizeBody * scale,
        .controlHeight = Style::controlHeightSm * scale,
        .horizontalPadding = Tokens::spaceP8 * scale,
        .width = kChoiceWidth * scale,
        .onSelectionChanged =
            [this, category, ids = std::move(ids)](std::size_t index, std::string_view /*label*/) {
              if (index < ids.size()) {
                default_apps::setUserDefault(
                    category, ids[index], [config = m_config](bool ok, const std::filesystem::path& failedPath) {
                      if (!ok && config != nullptr) {
                        config->notifySaveFailed(failedPath);
                      }
                    }
                );
              }
            },
    }));
    card->addChild(std::move(row));
  }
  page->addChild(std::move(card));
  return page;
}

std::unique_ptr<Flex> SetupWizardPanel::buildLogin(float scale) {
  auto page = makePage(kLogin, scale, "setup-wizard.login-title", "setup-wizard.login-body");
  auto card = makeCard(scale);
  auto row = makeListRow(scale, Tokens::sizeRowTwo);
  row->setGap(Tokens::spaceP12 * scale);
  row->addChild(ui::glyph({.glyph = "lock", .glyphSize = Tokens::sizeSymbolL * scale, .color = colorSpecFromRole(ColorRole::Label2)}));
  auto text = ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F});
  auto title = makeLabel(i18n::tr("setup-wizard.login-row"), Tokens::typeBody, scale, ColorRole::Label1, FontWeight::Medium);
  title->setMaxLines(1);
  text->addChild(std::move(title));
  auto sub = makeLabel("", Tokens::typeFootnote, scale, ColorRole::Label2, FontWeight::Medium);
  sub->setMaxLines(2);
  sub->setMaxWidth(400.0F * scale);
  m_loginSubLabel = sub.get();
  text->addChild(std::move(sub));
  row->addChild(std::move(text));
  row->addChild(makeRowButton(i18n::tr("setup-wizard.login-switch"), ButtonVariant::Default, scale, [this] {
    if (!m_preview) {
      switchLogin();
    }
  }, &m_loginSwitch));
  row->addChild(ui::glyph({.out = &m_loginOn, .glyph = "circle-check", .glyphSize = Tokens::sizeSymbolL * scale, .color = colorSpecFromRole(ColorRole::Success)}));
  card->addChild(std::move(row));
  page->addChild(std::move(card));
  return page;
}

std::unique_ptr<Flex> SetupWizardPanel::buildSearch(float scale) {
  auto page = makePage(kSearch, scale, "setup-wizard.search-title", "setup-wizard.search-body");

  auto card = makeCard(scale);
  const char* rows[][2] = {{"setup-wizard.search-contents", "setup-wizard.on"}, {"setup-wizard.search-folders", "setup-wizard.home"}};
  bool first = true;
  for (const auto& entry : rows) {
    if (!first) {
      addSeparator(card.get(), 12.0F, scale);
    }
    first = false;
    auto row = makeListRow(scale);
    row->addChild(makeGrowLabel(i18n::tr(entry[0]), scale));
    row->addChild(makeLabel(i18n::tr(entry[1]), Tokens::typeBody, scale, ColorRole::Label2, FontWeight::Medium));
    card->addChild(std::move(row));
  }
  page->addChild(std::move(card));
  page->addChild(ui::node({.height = Tokens::spaceP16 * scale}));

  auto alert = makeCard(scale);
  m_searchAlert = alert.get();
  Label* alertText = nullptr;
  alert->addChild(makeAlertRow(scale, &alertText, [this] {
    if (!m_preview) {
      probeSearch();
      syncPages();
    }
  }));
  alertText->setText(i18n::tr("setup-wizard.search-not-running"));
  page->addChild(std::move(alert));

  auto info = makeCard(scale);
  m_searchInfo = info.get();
  auto row = makeListRow(scale);
  row->addChild(ui::glyph({.glyph = "info-circle", .glyphSize = Tokens::sizeSymbol * scale, .color = colorSpecFromRole(ColorRole::Label2)}));
  row->addChild(makeGrowLabel(i18n::tr("setup-wizard.search-no-progress"), scale));
  info->addChild(std::move(row));
  page->addChild(std::move(info));
  return page;
}

std::unique_ptr<Flex> SetupWizardPanel::buildUpdate(float scale) {
  auto page = makePage(kUpdate, scale, "setup-wizard.update-title", "setup-wizard.update-body");

  auto checking = makeCard(scale);
  m_updateChecking = checking.get();
  auto row = makeListRow(scale);
  row->addChild(ui::spinner({.color = colorSpecFromRole(ColorRole::Label2), .spinnerSize = Tokens::sizeSymbol * scale, .spinning = true}));
  row->addChild(makeGrowLabel(i18n::tr("setup-wizard.update-checking"), scale));
  checking->addChild(std::move(row));
  page->addChild(std::move(checking));

  auto result = makeCard(scale);
  m_updateResult = result.get();
  auto two = makeListRow(scale, Tokens::sizeRowTwo);
  two->setGap(Tokens::spaceP12 * scale);
  two->addChild(ui::glyph({.out = &m_updateGlyph, .glyph = "download", .glyphSize = Tokens::sizeSymbolL * scale, .color = colorSpecFromRole(ColorRole::Label2)}));
  auto text = ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F});
  auto title = makeLabel("", Tokens::typeBody, scale, ColorRole::Label1, FontWeight::Medium);
  title->setMaxLines(1);
  m_updateTitleLabel = title.get();
  text->addChild(std::move(title));
  auto sub = makeLabel("", Tokens::typeFootnote, scale, ColorRole::Label2, FontWeight::Medium);
  sub->setMaxLines(1);
  sub->setMaxWidth(440.0F * scale);
  m_updateSubLabel = sub.get();
  text->addChild(std::move(sub));
  two->addChild(std::move(text));
  two->addChild(makeRowButton(i18n::tr("setup-wizard.try-again"), ButtonVariant::Ghost, scale, [this] {
    if (!m_preview) {
      checkUpdates();
    }
  }, &m_updateRetry));
  result->addChild(std::move(two));
  page->addChild(std::move(result));
  return page;
}

std::unique_ptr<Flex> SetupWizardPanel::buildDone(float scale) {
  auto page = ui::column({
      .out = &m_pages[kDone],
      .align = FlexAlign::Center,
      .justify = FlexJustify::Center,
      .paddingH = Tokens::spaceP24 * scale,
      .flexGrow = 1.0F,
  });
  page->addChild(makeCrest(
      kDone, scale,
      ui::glyph({
          .glyph = "circle-check",
          .glyphSize = 48.0F * scale,
          .color = colorSpecFromRole(ColorRole::Success),
      }),
      Tokens::spaceP16
  ));
  page->addChild(makeLabel(i18n::tr("setup-wizard.done-title"), Tokens::typeLarge, scale, ColorRole::Label1, FontWeight::SemiBold));
  page->addChild(ui::node({.height = Tokens::spaceP8 * scale}));
  page->addChild(makeLabel(i18n::tr("setup-wizard.done-body"), Tokens::typeBody, scale, ColorRole::Label2, FontWeight::Medium));
  page->addChild(ui::node({.height = Tokens::spaceP24 * scale}));

  auto column = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * scale, .width = kHeroTextWidth * scale});
  column->addChild(ui::column({.out = &m_stepsBox, .align = FlexAlign::Stretch}));
  syncSteps();
  auto tips = makeCard(scale);
  {
    auto row = makeListRow(scale);
    row->addChild(ui::glyph({.glyph = "search", .glyphSize = Tokens::sizeSymbol * scale, .color = colorSpecFromRole(ColorRole::Label2)}));
    row->addChild(makeGrowLabel(i18n::tr("setup-wizard.tip-search"), scale));
    auto keys = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * scale});
    // config.toml binds a Super tap to the launcher; Super+Space switches the typing language.
    keys->addChild(makeKeycap("Super", scale));
    row->addChild(std::move(keys));
    tips->addChild(std::move(row));
  }
  const char* chips[][3] = {
      {andromeda::config::kControlCenterGlyph, "setup-wizard.tip-control-center",
       "setup-wizard.tip-control-center-how"},
      {"arrow-bar-to-right", "setup-wizard.tip-workspaces", "setup-wizard.tip-workspaces-how"},
  };
  for (const auto& tip : chips) {
    addSeparator(tips.get(), 36.0F, scale);
    auto row = makeListRow(scale);
    row->addChild(ui::glyph({.glyph = tip[0], .glyphSize = Tokens::sizeSymbol * scale, .color = colorSpecFromRole(ColorRole::Label2)}));
    row->addChild(makeGrowLabel(i18n::tr(tip[1]), scale));
    row->addChild(makeChip(i18n::tr(tip[2]), scale));
    tips->addChild(std::move(row));
  }
  column->addChild(std::move(tips));
  page->addChild(std::move(column));
  return page;
}

void SetupWizardPanel::syncSteps() {
  if (m_stepsBox == nullptr) {
    return;
  }
  while (!m_stepsBox->children().empty()) {
    m_stepsBox->removeChild(m_stepsBox->children().back().get());
  }
  if (m_setupSteps != nullptr) {
    const float scale = contentScale();
    settings::addSetupSteps(*m_stepsBox, scale, *m_setupSteps, [scale](Flex& card) {
      styleCard(card, scale);
      // The text starts where that of the tips card does.
      card.setPadding(Tokens::spaceP4 * scale, Tokens::spaceP12 * scale);
    });
  }
  m_stepsBox->setVisible(!m_stepsBox->children().empty());
}

void SetupWizardPanel::onSetupStepsChanged() {
  if (m_root == nullptr) {
    return;
  }
  syncSteps();
  if (m_import != nullptr) {
    m_import->stepsChanged();
  }
  refreshUi();
}

bool SetupWizardPanel::pageShown(int page) const {
  // An imported setup brought its own look, layout and keyboard.
  if ((page == kAppearance || page == kLayout || page == kKeyboard) && m_import != nullptr && m_import->imported()) {
    return false;
  }
  if (page == kUnlock) {
    return m_face.present || m_finger.present;
  }
  if (page == kUpdate) {
    return m_updateChecker;
  }
  if (page == kLogin) {
    return m_loginState != LoginState::Hidden;
  }
  if (page == kPhone) {
    return m_linkInstalled;
  }
  if (page == kKeyboard) {
    return m_compositorSettings != nullptr && !m_layoutNames.empty();
  }
  if (page == kTimezone) {
    // Shown while ListTimezones is on its way; hidden once it failed (no timedated).
    return m_timedate != nullptr && !m_timedate->timezonesFailed();
  }
  if (page == kApps) {
    return m_appRows > 0;
  }
  return true;
}

void SetupWizardPanel::advance(int direction) {
  if (m_enrolling != Method::None) {
    stopEnrol();
  }
  int next = m_step + direction;
  while (next >= 0 && next < kPageCount && !pageShown(next)) {
    next += direction;
  }
  if (next >= kPageCount) {
    commit();
    return;
  }
  if (next >= 0) {
    setStep(next);
  }
}

void SetupWizardPanel::setStep(int step) {
  step = std::clamp(step, 0, kPageCount - 1);
  if (step != m_step) {
    leavePage(m_step);
  }
  m_step = step;
  if (ScrollView* view = m_scrolls[static_cast<std::size_t>(m_step)]) {
    view->setScrollOffset(0.0F);
  }
  kLog.info("page {}", kPageNames[m_step]);
  if (!m_preview) {
    enterPage(m_step);
  }
  syncPages();
}

void SetupWizardPanel::enterPage(int page) {
  if (page == kPhone) {
    syncPhone();
    m_phoneTimer.startRepeating(kPairingPoll, [this] {
      syncPhone();
      syncPages();
    });
  } else if (page == kKeyboard) {
    syncKeyboard();
  } else if (page == kTimezone) {
    syncTimezone();
  } else if (page == kUnlock) {
    probeUnlock();
  } else if (page == kSearch) {
    probeSearch();
  } else if (page == kUpdate && m_updateState == UpdateState::Idle) {
    checkUpdates();
  }
}

void SetupWizardPanel::leavePage(int page) {
  if (page == kPhone) {
    m_phoneTimer.stop();
    m_pairingRequested = false;
    if (m_link != nullptr && m_link->pairing().has_value()) {
      m_link->cancelPairing();
    }
  } else if (page == kUnlock) {
    stopEnrol();
  }
}

void SetupWizardPanel::refreshUi() {
  if (m_root != nullptr) {
    m_root->markLayoutDirty();
    PanelManager::instance().refresh();
  }
}

void SetupWizardPanel::syncPages() {
  if (m_root == nullptr) {
    return;
  }
  // A re-probe can hide the open page (Unlock with no hardware left); every later page path ends at Done.
  if (!m_preview && !pageShown(m_step)) {
    advance(1);
    return;
  }
  const float scale = contentScale();
  int shown = 0;
  int current = 0;
  for (int i = 0; i < kPageCount; ++i) {
    const auto index = static_cast<std::size_t>(i);
    show(m_pages[index], i == m_step);
    if (i == m_step) {
      current = shown;
    }
    if (pageShown(i)) {
      ++shown;
    }
  }
  for (int i = 0; i < kPageCount; ++i) {
    Flex* dot = m_dots[static_cast<std::size_t>(i)];
    show(dot, i < shown);
    dot->setSize((i == current ? Style::spaceLg : kPageDotSize) * scale, kPageDotSize * scale);
    dot->setFill(colorSpecFromRole(i == current ? ColorRole::Label1 : ColorRole::Label3));
  }

  const bool unlockSet = m_face.enrolled > 0 || m_finger.enrolled > 0;
  m_leadButton->setText(i18n::tr(m_step == kWelcome ? "setup-wizard.skip" : "setup-wizard.back"));
  m_leadButton->setVariant(m_step == kWelcome ? ButtonVariant::Ghost : ButtonVariant::Default);
  show(
      m_laterButton,
      m_step == kBring
          || (m_step == kPhone && m_phoneState != PhoneState::Paired)
          || (m_step == kUnlock && !unlockSet)
          || m_step == kUpdate
          || (m_step == kLogin && m_loginState != LoginState::On)
  );
  m_laterButton->setText(i18n::tr(m_step == kBring ? "setup-wizard.skip" : "setup-wizard.set-up-later"));
  // "Bring your setup" goes on through its rows.
  show(m_primaryButton, m_step != kBring);
  m_primaryButton->setText(i18n::tr(
      m_step == kWelcome ? "setup-wizard.get-started" : (m_step == kDone ? "setup-wizard.done" : "setup-wizard.continue")
  ));
  const bool primaryOn = m_step != kPhone || m_phoneState == PhoneState::Paired;
  m_primaryButton->setEnabled(primaryOn);

  const bool linkUp = m_phoneState == PhoneState::Waiting || m_phoneState == PhoneState::Paired;
  show(m_phoneCard, linkUp);
  show(m_phoneAlert, !linkUp);
  const bool paired = m_phoneState == PhoneState::Paired;
  const bool qrShown = !paired && !m_phoneUri.empty();
  show(m_qrGlyph, !paired && !qrShown);
  show(m_qrImage, qrShown);
  if (qrShown) {
    m_qrBox->setFill(rgba(1.0F, 1.0F, 1.0F));
  } else {
    m_qrBox->setFill(colorSpecFromRole(ColorRole::Fill1));
  }
  show(m_pairedGlyph, paired);
  show(m_phoneCodeLabel, !paired && !m_phoneCode.empty());
  show(m_phoneStatus, !paired);
  m_phoneHeadline->setText(paired ? i18n::tr("setup-wizard.phone-paired-title", "name", m_phoneDetail) : i18n::tr("setup-wizard.phone-headline"));
  m_phoneBody->setText(i18n::tr(paired ? "setup-wizard.phone-paired-body" : "setup-wizard.phone-instructions"));
  m_phoneCodeLabel->setText(spacedCode(m_phoneCode));
  m_phoneAlertText->setText(
      m_phoneState == PhoneState::Failed ? i18n::tr("setup-wizard.phone-failed", "reason", m_phoneDetail) : i18n::tr("setup-wizard.phone-not-running")
  );

  const bool enrolling = m_enrolling != Method::None;
  show(m_methodCard, !enrolling);
  show(m_enrolCard, enrolling);
  for (UnlockMethod* m : {&m_face, &m_finger}) {
    const bool face = m == &m_face;
    show(m->row, m->present);
    show(m->setUp, m->enrolled == 0);
    show(m->on, m->enrolled > 0);
    std::string sub;
    if (m->failed) {
      sub = i18n::tr("setup-wizard.unlock-failed");
    } else if (m->enrolled > 0) {
      sub = i18n::trp(face ? "setup-wizard.faces-enrolled" : "setup-wizard.fingers-enrolled", m->enrolled);
    } else {
      sub = i18n::tr(face ? "setup-wizard.face-found" : "setup-wizard.fingerprint-found");
    }
    m->sub->setText(sub);
    m->sub->setColor(colorSpecFromRole(m->failed ? ColorRole::DangerText : ColorRole::Label2));
  }
  show(m_unlockSeparator, m_face.present && m_finger.present);
  show(m_enrolFaceGlyph, m_enrolling == Method::Face);
  show(m_enrolFingerGlyph, m_enrolling == Method::Finger);
  m_enrolRing->setProgress(m_enrolProgress);
  m_enrolHeadline->setText(i18n::tr(m_enrolling == Method::Finger ? "setup-wizard.finger-touch" : "setup-wizard.face-look"));
  m_enrolPromptLabel->setText(m_enrolPrompt);

  const bool loginOn = m_loginState == LoginState::On;
  show(m_loginSwitch, m_loginState == LoginState::Offer || m_loginState == LoginState::Failed);
  show(m_loginOn, loginOn);
  std::string loginSub;
  if (m_loginState == LoginState::Failed) {
    loginSub = m_loginError;
  } else if (m_loginState == LoginState::Switching) {
    loginSub = i18n::tr("setup-wizard.login-switching");
  } else if (loginOn) {
    loginSub = m_loginCurrent.empty() ? i18n::tr("setup-wizard.login-on") : i18n::tr("setup-wizard.login-on-keeps", "name", m_loginCurrent);
  } else {
    loginSub = m_loginCurrent.empty() ? i18n::tr("setup-wizard.login-now-none") : i18n::tr("setup-wizard.login-now", "name", m_loginCurrent);
  }
  m_loginSubLabel->setText(loginSub);
  m_loginSubLabel->setColor(colorSpecFromRole(m_loginState == LoginState::Failed ? ColorRole::DangerText : ColorRole::Label2));

  show(m_searchAlert, m_searchState == SearchState::NotRunning);
  show(m_searchInfo, m_searchState == SearchState::NoProgress);

  show(m_updateChecking, m_updateState == UpdateState::Checking || m_updateState == UpdateState::Idle);
  show(m_updateResult, m_updateState != UpdateState::Checking && m_updateState != UpdateState::Idle);
  show(m_updateRetry, m_updateState == UpdateState::Failed);
  m_updateGlyph->setGlyph(
      m_updateState == UpdateState::Available ? "download" : (m_updateState == UpdateState::Failed ? "alert-circle" : "circle-check")
  );
  m_updateTitleLabel->setText(m_updateTitle);
  m_updateSubLabel->setText(m_updateSub);
  refreshUi();
}

void SetupWizardPanel::syncSelection() {
  if (m_root == nullptr) {
    return;
  }
  const float scale = contentScale();
  for (std::size_t i = 0; i < m_modeRings.size(); ++i) {
    const bool on = static_cast<int>(i) == m_mode;
    setRing(m_modeRings[i], on, ColorRole::Label1, scale);
    if (m_modeLabels[i] != nullptr) {
      m_modeLabels[i]->setColor(colorSpecFromRole(on ? ColorRole::Label1 : ColorRole::Label2));
      m_modeLabels[i]->setFontWeight(on ? FontWeight::SemiBold : FontWeight::Medium);
    }
  }
  for (std::size_t i = 0; i < m_layoutRings.size(); ++i) {
    const bool on = desktop_layout::kPresets[i] == m_layoutPick;
    setRing(m_layoutRings[i], on, ColorRole::Accent, scale);
    if (m_layoutLabels[i] != nullptr) {
      m_layoutLabels[i]->setColor(colorSpecFromRole(on ? ColorRole::Label1 : ColorRole::Label2));
      m_layoutLabels[i]->setFontWeight(on ? FontWeight::SemiBold : FontWeight::Medium);
    }
  }
  for (std::size_t i = 0; i < m_wallpaperRings.size(); ++i) {
    const bool on = static_cast<int>(i) == m_wallpaper && (i == 0 || !m_pickedPath.empty());
    setRing(m_wallpaperRings[i], on, ColorRole::Label1, scale);
    if (m_wallpaperLabels[i] != nullptr) {
      m_wallpaperLabels[i]->setColor(colorSpecFromRole(on ? ColorRole::Label1 : ColorRole::Label2));
      m_wallpaperLabels[i]->setFontWeight(on ? FontWeight::SemiBold : FontWeight::Medium);
    }
  }
  if (m_addGlyph != nullptr) {
    m_addGlyph->setVisible(m_pickedPath.empty());
  }
  refreshUi();
}

void SetupWizardPanel::chooseWallpaper() {
  FileDialogOptions options;
  options.mode = FileDialogMode::Open;
  options.defaultViewMode = FileDialogViewMode::Grid;
  options.title = i18n::tr("setup-wizard.select-wallpaper");
  options.extensions = DirectoryScanner::imageExtensionFilter(false);
  std::filesystem::path startDir;
  if (!m_wallpaperDir.empty()) {
    startDir = m_wallpaperDir;
  } else if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
    startDir = std::filesystem::path(home) / "Pictures";
  }
  options.startDirectory = std::move(startDir);
  (void)FileDialog::open(std::move(options), [this](std::optional<std::filesystem::path> result) {
    if (!result.has_value()) {
      return;
    }
    m_pickedPath = result->string();
    m_pickedLoaded = false;
    m_wallpaperDir = result->parent_path().string();
    m_wallpaper = 1;
    if (m_root != nullptr && m_wallpaperLabels[1] != nullptr) {
      m_wallpaperLabels[1]->setText(result->filename().string());
    }
    m_config->setOverride({"wallpaper", "directory"}, m_wallpaperDir);
    wallpaperChoices(*m_config).setWallpaperPath(std::nullopt, m_pickedPath);
    syncSelection();
  });
}

void SetupWizardPanel::syncPhone() {
  if (m_preview) {
    return;
  }
  if (m_link == nullptr || !m_link->available()) {
    m_phoneState = PhoneState::NotRunning;
    m_pairingRequested = false;
    return;
  }
  const auto& outcome = m_link->outcome();
  if (outcome.has_value() && outcome->paired) {
    m_phoneState = PhoneState::Paired;
    m_phoneDetail = outcome->detail;
  } else if (const auto& devices = m_link->devices(); !devices.empty()) {
    m_phoneState = PhoneState::Paired;
    m_phoneDetail = devices.front().name;
  } else if (const auto& pairing = m_link->pairing(); pairing.has_value()) {
    m_phoneState = PhoneState::Waiting;
    m_phoneCode = pairing->code;
    m_phoneUri = pairing->uri;
    m_pairingRequested = false;
  } else if (outcome.has_value()) {
    m_phoneState = PhoneState::Failed;
    m_phoneDetail = outcome->expired ? i18n::tr("setup-wizard.phone-expired") : outcome->detail;
    m_pairingRequested = false;
  } else if (!m_pairingRequested || std::chrono::steady_clock::now() - m_pairingRequestedAt > kPairingReplyWait) {
    // No window open: the first visit, or the request went unanswered; open a fresh code.
    startPairing();
  }
}

void SetupWizardPanel::renderQr(Renderer& renderer) {
  if (m_qrImage == nullptr || m_phoneUri == m_qrUri) {
    return;
  }
  m_qrUri = m_phoneUri;
  m_qrImage->clear(renderer);
  if (m_qrUri.empty()) {
    return;
  }
  const auto qr = qr_image::render(m_qrUri, kQrCode * contentScale());
  if (!qr.has_value()) {
    kLog.warn("pairing QR: cannot encode the URI");
    return;
  }
  (void)m_qrImage->setSourceRaw(
      renderer, qr->rgba.data(), qr->rgba.size(), qr->side, qr->side, qr->side * 4, PixmapFormat::RGBA
  );
}

void SetupWizardPanel::startPairing() {
  m_pairingRequested = true;
  m_pairingRequestedAt = std::chrono::steady_clock::now();
  m_phoneState = PhoneState::Waiting;
  m_phoneCode.clear();
  m_phoneUri.clear();
  m_link->startPairing();
}

void SetupWizardPanel::probeUnlock() {
  if (m_preview || m_enrolling != Method::None || m_systemBus == nullptr) {
    return;
  }
  if (m_enroll == nullptr) {
    m_enroll = std::make_unique<BiometricEnrollment>(m_systemBus, m_user);
    m_enroll->setChangedCallback([this] {
      if (m_preview) {
        return;
      }
      m_face.present = m_enroll->facePresent();
      m_face.enrolled = static_cast<int>(m_enroll->faces().size());
      m_finger.present = m_enroll->fingerPresent();
      m_finger.enrolled = static_cast<int>(m_enroll->fingers().size());
      m_enrolProgress = m_enroll->progress();
      m_enrolPrompt = m_enroll->prompt();
      syncPages();
    });
    m_enroll->setFinishedCallback([this](BiometricEnrollment::Method /*method*/, bool ok) { finishEnrol(ok); });
  }
  m_enroll->probe();
}

void SetupWizardPanel::startEnrol(Method method) {
  if (m_preview || m_enrolling != Method::None || m_enroll == nullptr) {
    return;
  }
  UnlockMethod& m = method == Method::Face ? m_face : m_finger;
  m.failed = false;
  m_enrolling = method;
  m_enroll->start(
      method == Method::Face ? BiometricEnrollment::Method::Face : BiometricEnrollment::Method::Finger,
      method == Method::Face ? std::string{kFaceName} : std::string{}
  );
}

void SetupWizardPanel::stopEnrol() {
  m_enrolling = Method::None;
  if (m_enroll != nullptr) {
    m_enroll->stop();
  }
}

void SetupWizardPanel::finishEnrol(bool ok) {
  if (m_enrolling == Method::None) {
    return;
  }
  UnlockMethod& m = m_enrolling == Method::Face ? m_face : m_finger;
  m_enrolling = Method::None;
  m.failed = !ok;
  syncPages();
}

void SetupWizardPanel::probeKeyboard() {
  if (m_compositorSettings != nullptr || m_wayland == nullptr) {
    return;
  }
  const auto [name, version] = m_wayland->desktopSettingsGlobal();
  if (name == 0) {
    return;
  }
  m_compositorSettings = std::make_unique<SettingsControl>(m_wayland->registry(), name, version, [this] { syncKeyboard(); });
  if (m_systemBus == nullptr) {
    return;
  }
  try {
    auto locale = std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(
        m_systemBus->connection(), sdbus::ServiceName{"org.freedesktop.locale1"}, sdbus::ObjectPath{"/org/freedesktop/locale1"}
    ));
    locale->getPropertyAsync("X11Layout").onInterface("org.freedesktop.locale1").uponReplyInvoke(
        [this, locale, alive = std::weak_ptr<bool>(m_alive)](std::optional<sdbus::Error> error, sdbus::Variant value) {
          if (alive.expired() || error.has_value()) {
            return;
          }
          const auto layouts = value.get<std::string>();
          m_systemLayout = layouts.substr(0, layouts.find(','));
          syncKeyboard();
        }
    );
  } catch (const sdbus::Error& e) {
    kLog.debug("no localed keymap: {}", e.what());
  }
}

// The compositor's layout key holds the input sources comma separated; unset, the compositor uses the system
// (localed) keymap, which the Select then leaves unselected until the user picks one.
void SetupWizardPanel::syncKeyboard() {
  if (m_root == nullptr || m_compositorSettings == nullptr || m_layoutSelect == nullptr) {
    return;
  }
  const std::string value = m_compositorSettings->value(kLayoutKey);
  const std::string first = value.empty() ? m_systemLayout : value.substr(0, value.find(','));
  if (!first.empty() && first != m_layout) {
    m_layout = first;
    if (const auto it = std::ranges::find(m_layoutNames, first); it != m_layoutNames.end()) {
      m_layoutSelect->setSelectedIndexSilently(static_cast<std::size_t>(it - m_layoutNames.begin()));
    }
  }
  syncPages();
}

void SetupWizardPanel::syncTimezone() {
  if (m_root == nullptr || m_timedate == nullptr || m_zoneSelect == nullptr) {
    return;
  }
  const auto& zones = m_timedate->timezones();
  if (zones.size() != m_zoneCount) {
    m_zoneCount = zones.size();
    m_zoneSelect->setOptions(zones);
  }
  if (const auto it = std::ranges::find(zones, m_timedate->timezone()); it != zones.end()) {
    m_zoneSelect->setSelectedIndexSilently(static_cast<std::size_t>(it - zones.begin()));
  } else {
    m_zoneSelect->clearSelection();
  }
  m_ntpToggle->setChecked(m_timedate->ntp());
  m_zoneError->setText(m_timedate->lastError().empty() ? std::string{} : i18n::tr("setup-wizard.timezone-failed"));
  syncPages();
}

void SetupWizardPanel::probeLogin() {
  m_loginState = LoginState::Hidden;
  const auto dms = display_manager::installed();
  const std::string unit = display_manager::activeUnit();
  if (dms.empty() || dms.front().unit != "greetd.service" || unit == "greetd.service") {
    return;
  }
  m_loginCurrent = unit.empty() ? std::string{} : display_manager::nameOf(unit);
  m_loginState = LoginState::Offer;
}

// The old display manager stays installed; Settings › Lock screen switches back.
void SetupWizardPanel::switchLogin() {
  m_loginState = LoginState::Switching;
  syncPages();
  display_manager::switchTo(m_systemBus, "greetd.service", [this, alive = std::weak_ptr<bool>(m_alive)](bool ok, bool denied, std::string error) {
    if (alive.expired()) {
      return;
    }
    m_loginState = ok ? LoginState::On : LoginState::Failed;
    if (ok) {
      kLog.info("login screen: greetd enabled");
    } else {
      m_loginError = denied ? i18n::tr("setup-wizard.login-denied") : i18n::tr("setup-wizard.login-failed", "reason", error);
      kLog.warn("login screen: enabling greetd failed: {}", error);
    }
    syncPages();
  });
}

void SetupWizardPanel::probeSearch() {
  if (!m_preview) {
    m_searchState = IndexClient::reachable() ? SearchState::NoProgress : SearchState::NotRunning;
  }
}

void SetupWizardPanel::checkUpdates() {
  SoftwareUpdateService* updates = m_updates ? m_updates() : nullptr;
  if (updates == nullptr) {
    m_updateState = UpdateState::Failed;
    m_updateTitle = i18n::tr("setup-wizard.update-failed");
    m_updateSub.clear();
    syncPages();
    return;
  }
  m_updateState = UpdateState::Checking;
  m_updateCheckStart =
      std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  syncPages();
  updates->check();
}

void SetupWizardPanel::onSoftwareUpdateChanged() {
  SoftwareUpdateService* updates = m_updates ? m_updates() : nullptr;
  if (m_preview || m_updateState != UpdateState::Checking || updates == nullptr) {
    return;
  }
  if (!updates->available()) {
    m_updateState = UpdateState::Failed;
    m_updateTitle = i18n::tr("setup-wizard.update-failed");
    m_updateSub.clear();
    syncPages();
    return;
  }
  if (!updates->checkError().empty()) {
    m_updateState = UpdateState::Failed;
    m_updateTitle = i18n::tr("setup-wizard.update-failed");
    m_updateSub = updates->checkError();
    syncPages();
    return;
  }
  if (updates->checking() || updates->lastCheck() < m_updateCheckStart) {
    return;
  }
  // The wizard reports the System group (pacman or apt), as the Software Update hero does.
  std::vector<const SoftwareUpdate*> system;
  for (const auto& update : updates->updates()) {
    if (update.group == "system") {
      system.push_back(&update);
    }
  }
  const SoftwareUpdateSource* source = updates->source("system");
  if (source != nullptr && source->state == "failed") {
    m_updateState = UpdateState::Failed;
    m_updateTitle = i18n::tr("setup-wizard.update-failed");
    m_updateSub = i18n::tr("settings.update.reason." + source->reason);
  } else if (system.empty()) {
    m_updateState = UpdateState::UpToDate;
    m_updateTitle = i18n::tr("setup-wizard.update-current");
    m_updateSub = i18n::tr("setup-wizard.update-checked");
  } else {
    const auto count = static_cast<long>(system.size());
    const auto lead = std::ranges::find_if(system, [](const SoftwareUpdate* u) { return u->name.starts_with("andromeda"); });
    const SoftwareUpdate& shown = lead != system.end() ? **lead : *system.front();
    m_updateState = UpdateState::Available;
    m_updateTitle = i18n::trp("setup-wizard.update-available", count);
    m_updateSub = count == 1
        ? i18n::tr("setup-wizard.update-one", "name", shown.name, "version", shown.newVersion)
        : i18n::trp("setup-wizard.update-summary", count - 1, "name", shown.name, "version", shown.newVersion);
  }
  syncPages();
}

void SetupWizardPanel::layoutModeArt(const ModeArt& art) {
  const float s = contentScale();
  const float w = art.box->width();
  const float h = art.box->height();
  art.wallpaper->setPosition(0.0F, 0.0F);
  art.wallpaper->setSize(w, h);
  const float r4 = Style::scaledRadius(Tokens::radiusR4, s);
  const float r8 = Style::scaledRadius(Tokens::radiusR8, s);
  const float wx = 32.0F * s;
  const float wy = 24.0F * s;
  const float ww = w - 64.0F * s;
  const float wh = h - 36.0F * s;
  auto place = [](Flex* part, float x, float y, float width, float height, const Radii& radii) {
    part->setPosition(x, y);
    part->setSize(width, height);
    part->setRadii(radii);
  };
  place(art.parts[0], 8.0F * s, 8.0F * s, 40.0F * s, 8.0F * s, r4);
  place(art.parts[1], w - 36.0F * s, 8.0F * s, 28.0F * s, 8.0F * s, r4);
  place(art.parts[2], wx, wy, ww, wh, r8);
  place(art.parts[3], wx + 8.0F * s, wy + 8.0F * s, ww - 16.0F * s, 4.0F * s, 2.0F * s);
  if (art.parts.size() > 4) {
    const float half = w * 0.5F;
    place(art.parts[4], half, wy, wx + ww - half, wh, Radii(0.0F, r8, r8, 0.0F));
    place(art.parts[5], half, wy + 8.0F * s, wx + ww - 8.0F * s - half, 4.0F * s, Radii(0.0F, 2.0F * s, 2.0F * s, 0.0F));
  }
}

void SetupWizardPanel::doLayout(Renderer& renderer, float width, float height) {
  const float scale = contentScale();
  if (m_logo != nullptr && !m_logo->hasImage()) {
    m_logo->load(renderer, paths::assetPath("andromeda.svg").string(), {.targetSize = static_cast<int>(96.0F * scale)});
  }
  const std::string bundled = paths::assetPath("andromeda-wallpaper.png").string();
  const int thumbSize = static_cast<int>(kThumbWidth * scale);
  for (auto& art : m_modeArts) {
    if (!art.wallpaper->hasImage()) {
      art.wallpaper->load(renderer, bundled, {.targetSize = thumbSize});
    }
  }
  if (m_bundledImage != nullptr && !m_bundledImage->hasImage()) {
    m_bundledImage->load(renderer, bundled, {.targetSize = thumbSize});
  }
  if (m_pickedImage != nullptr && !m_pickedLoaded && !m_pickedPath.empty()) {
    m_pickedLoaded = m_pickedImage->load(renderer, m_pickedPath, {.targetSize = thumbSize}) != ImageLoad::Failed;
  }
  if (m_pickedImage != nullptr) {
    m_pickedImage->setVisible(!m_pickedPath.empty());
  }
  renderQr(renderer);
  if (m_root != nullptr) {
    m_root->setPosition(0.0F, 0.0F);
    m_root->setSize(width, height);
    m_frame->setSize(width, height);
    if (Flex* crest = m_crests[static_cast<std::size_t>(m_step)]) {
      show(crest, true);
      LayoutConstraints across;
      across.setExactWidth(width);
      const float room = height - m_footer->measure(renderer, {}).height;
      show(crest, m_pages[static_cast<std::size_t>(m_step)]->measure(renderer, across).height <= room);
    }
    if (m_import != nullptr) {
      m_import->layout(*m_frame, *m_root, renderer, width, height);
    }
    m_frame->layout(renderer);
  }
  for (const auto& art : m_modeArts) {
    layoutModeArt(art);
  }
  if (m_pickedImage != nullptr && m_pickedImage->parent() != nullptr) {
    m_pickedImage->setPosition(0.0F, 0.0F);
    m_pickedImage->setSize(m_pickedImage->parent()->width(), m_pickedImage->parent()->height());
  }
  if (m_enrolRing != nullptr) {
    m_enrolRing->setColor(colorForRole(ColorRole::Accent));
    m_enrolRing->setPosition(0.0F, 0.0F);
    m_enrolRing->setSize(kEnrolCircle * scale, kEnrolCircle * scale);
  }
  for (const auto& overlay : m_overlays) {
    const float hx = overlay.host->parent() == overlay.node->parent() ? overlay.host->x() : 0.0F;
    const float hy = overlay.host->parent() == overlay.node->parent() ? overlay.host->y() : 0.0F;
    overlay.node->setPosition(hx - overlay.outset, hy - overlay.outset);
    const float grow = 2.0F * overlay.outset;
    overlay.node->setSize(overlay.host->width() + grow, overlay.host->height() + grow);
  }
}

void SetupWizardPanel::doUpdate(Renderer& renderer) {
  if (m_import != nullptr) {
    m_import->update(renderer);
  }
}

void SetupWizardPanel::scrollFocusedInputIntoView(InputArea* area) {
  if (ScrollView* view = findEnclosingScrollView(area); view != nullptr) {
    scrollNodeIntoScrollView(*view, nullptr, *area, Tokens::spaceP8 * contentScale());
    PanelManager::instance().requestLayout();
  }
}

bool SetupWizardPanel::handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool /*preedit*/) {
  if (!pressed) {
    return false;
  }
  // Under the import sheet the keys are the sheet's; Escape closes it, not the page.
  if (m_import != nullptr && m_import->sheetOpen()) {
    if (!KeybindMatcher::matches(KeybindAction::Cancel, sym, modifiers)) {
      return false;
    }
    m_import->escape(sym, modifiers);
    return true;
  }
  if (KeybindMatcher::matches(KeybindAction::Cancel, sym, modifiers)) {
    if (m_enrolling != Method::None) {
      stopEnrol();
      syncPages();
    } else if (m_step == kWelcome) {
      commit();
    } else {
      advance(-1);
    }
    return true;
  }
  if ((sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) && modifiers == 0 && m_step != kBring) {
    // A control reached by Tab keeps its own Return; a text field's still moves on.
    const InputArea* focused = PanelManager::instance().inputDispatcher().focusedArea();
    bool usable = focused != nullptr && focused->enabled() && focused->textInputClient() == nullptr;
    // Focus stays on a control whose page has since been hidden.
    for (const Node* node = focused; usable && node != nullptr; node = node->parent()) {
      usable = node->visible();
    }
    if (usable) {
      return false;
    }
    // A disabled Continue hands Enter to Set Up Later, so the keyboard never stalls on an optional page.
    const bool primaryOn = m_primaryButton != nullptr && m_primaryButton->enabled();
    const bool laterOn = m_laterButton != nullptr && m_laterButton->visible();
    if (primaryOn || laterOn) {
      advance(1);
    }
    return true;
  }
  return false;
}

void SetupWizardPanel::commit() {
  apply(first_start::Event::Finished);
  PanelManager::instance().close();
}

void SetupWizardPanel::apply(first_start::Event event) {
  const auto [state, action] = first_start::transition(m_firstStart, event);
  m_firstStart = state;
  switch (action) {
  case first_start::Action::None:
    break;
  case first_start::Action::OpenSettings:
    kLog.info("aside for Settings");
    PanelManager::instance().openSettingsWindow("accessibility", true);
    if (!PanelManager::instance().settingsWindowOpen()) {
      onSettingsGone();
    }
    break;
  case first_start::Action::ShowCard:
    kLog.info("back from {}", m_firstStart == first_start::State::Aside ? "Settings" : "a password prompt");
    PanelManager::instance().openPanel("setup-wizard", PanelOpenRequest{.context = kPageNames[m_step]});
    break;
  case first_start::Action::RecordFinished:
    if (m_config != nullptr) {
      m_config->markSetupWizardCompleted();
    }
    kLog.info("setup complete");
    break;
  }
}

void SetupWizardPanel::onSettingsGone() {
  // Deferred: this runs inside the closing window's teardown or the button's own click.
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    if (!PanelManager::instance().settingsWindowOpen()) {
      apply(first_start::Event::SettingsGone);
    }
  });
}

void SetupWizardPanel::onPromptShown() { apply(first_start::Event::PromptShown); }

void SetupWizardPanel::onPromptGone() { apply(first_start::Event::PromptGone); }

void SetupWizardPanel::onOpen(std::string_view context) {
  apply(first_start::Event::CardOpened);
  const auto colon = context.find(':');
  const std::string_view name = context.substr(0, colon);
  const std::string_view state = colon == std::string_view::npos ? std::string_view{} : context.substr(colon + 1);
  int page = -1;
  for (int i = 0; i < kPageCount; ++i) {
    if (name == kPageNames[i]) {
      page = i;
    }
  }
  if (page < 0) {
    return;
  }
  // A state after the page name is a still for screenshots: it shows that state's look and calls no backend.
  if (!state.empty()) {
    m_preview = true;
    m_linkInstalled = true;
    m_phoneTimer.stop();
    if (state == "norun") {
      m_phoneState = PhoneState::NotRunning;
      m_searchState = SearchState::NotRunning;
    } else if (state == "waiting") {
      m_phoneState = PhoneState::Waiting;
      m_phoneCode = "482913";
      m_phoneUri = "andromeda-link://pair?fp=preview&secret=preview&addr=192.168.1.20:47100";
    } else if (state == "paired") {
      m_phoneState = PhoneState::Paired;
      m_phoneDetail = "Pixel 8";
    } else if (state == "failed" && page == kPhone) {
      m_phoneState = PhoneState::Failed;
      m_phoneDetail = "the code expired";
    } else if (state == "methods" || state == "face" || state == "finger" || state == "fingerdone") {
      m_face = {.present = state != "fingerdone", .row = m_face.row, .sub = m_face.sub, .setUp = m_face.setUp, .on = m_face.on};
      m_finger = {.present = true, .enrolled = state == "fingerdone" ? 2 : 0, .row = m_finger.row, .sub = m_finger.sub, .setUp = m_finger.setUp, .on = m_finger.on};
      m_enrolling = state == "face" ? Method::Face : (state == "finger" ? Method::Finger : Method::None);
      m_enrolProgress = 0.62F;
      m_enrolPrompt = i18n::tr(state == "finger" ? "setup-wizard.finger-again" : "setup-wizard.face-turn");
    } else if (page == kLogin) {
      m_loginState = state == "on" ? LoginState::On : (state == "failed" ? LoginState::Failed : LoginState::Offer);
      m_loginCurrent = state == "none" ? std::string{} : "GDM";
      m_loginError = i18n::tr("setup-wizard.login-denied");
    } else if (state == "noprogress") {
      m_searchState = SearchState::NoProgress;
    } else if (state == "checking") {
      m_updateChecker = true;
      m_updateState = UpdateState::Checking;
    } else if (state == "current") {
      m_updateChecker = true;
      m_updateState = UpdateState::UpToDate;
      m_updateTitle = i18n::tr("setup-wizard.update-current");
      m_updateSub = i18n::tr("setup-wizard.update-checked");
    } else if (state == "available") {
      m_updateChecker = true;
      m_updateState = UpdateState::Available;
      m_updateTitle = i18n::trp("setup-wizard.update-available", 23);
      m_updateSub = i18n::trp("setup-wizard.update-summary", 22, "name", "andromeda", "version", "0.9.2-1");
    } else if (state == "failed") {
      m_updateChecker = true;
      m_updateState = UpdateState::Failed;
      m_updateTitle = i18n::tr("setup-wizard.update-failed");
      m_updateSub = "Cannot fetch updates";
    }
  }
  setStep(page);
}

void SetupWizardPanel::onClose() {
  m_phoneTimer.stop();
  if (m_import != nullptr) {
    m_import->close();
  }
  m_root = nullptr;
  m_frame = nullptr;
  m_stepsBox = nullptr;
  if (m_firstStart == first_start::State::Prompted) {
    return; // the wizard comes back: its services stay bound, and a pairing or enrollment goes on behind the prompt
  }
  if (m_link != nullptr && m_link->pairing().has_value()) {
    m_link->cancelPairing();
  }
  stopEnrol();
  if (m_import != nullptr) {
    m_import->finished();
  }
  // Both bind only while the wizard is open; their callbacks touch the page widgets freed with the scene.
  m_compositorSettings.reset();
  m_timedate.reset();
  m_layoutSelect = nullptr;
  m_zoneSelect = nullptr;
  apply(first_start::Event::CardClosed);
}
