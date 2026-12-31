#include "shell/settings/settings_content_wifi.h"

#include "dbus/network/network_display.h"
#include "dbus/network/nm_hotspot.h"
#include "i18n/i18n.h"
#include "render/core/texture_manager.h"
#include "render/scene/accessible.h"
#include "shell/control_center/detail/wifi_other_form.h"
#include "shell/network/enterprise_sign_in.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/segmented.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "core/sys/secure_wipe.h"
#include "tokens/settings.h"
#include "tokens/share_qr.h"

#include <algorithm>
#include <map>
#include <tuple>
#include <vector>

namespace settings {

  void WifiPageState::reset() {
    open = Open::Nothing;
    showAll = false;
    forget.clear();
    if (secret.psk.has_value()) {
      util::secureWipe(*secret.psk);
    }
    secret = {};
    util::secureWipe(typed);
    revealed = false;
    details.reset();
    detailsFor.clear();
    other = false;
    otherName.clear();
    util::secureWipe(otherPassword);
    otherError.clear();
    otherSecurity = INetworkService::HiddenSecurity::Password;
  }

  namespace {

    using namespace page_rows;

    // Networks listed before "Show all".
    constexpr std::size_t kShownNetworks = 6;

    std::string text(const char* key) { return i18n::tr(std::string("settings.wifi.") + key); }

    // One entry per SSID: the backend lists every BSSID; keep the strongest, and the active one when present.
    std::vector<AccessPointInfo> uniqueNetworks(const std::vector<AccessPointInfo>& aps) {
      std::map<std::string, AccessPointInfo> best;
      for (const auto& ap : aps) {
        if (ap.ssid.empty()) {
          continue;
        }
        auto [it, inserted] = best.try_emplace(ap.ssid, ap);
        if (!inserted && (ap.active || (!it->second.active && ap.strength > it->second.strength))) {
          it->second = ap;
        }
      }
      std::vector<AccessPointInfo> out;
      out.reserve(best.size());
      for (auto& [ssid, ap] : best) {
        out.push_back(std::move(ap));
      }
      return out;
    }

    std::string signalWords(std::uint8_t strength) {
      const int band = network_display::wifiSignalBand(strength);
      return text(band >= 3 ? "signal-strong" : band == 2 ? "signal-good" : "signal-weak");
    }

    const char* failureKey(JoinFailureKind kind) {
      switch (kind) {
      case JoinFailureKind::Rejected:
        return "failed-password";
      case JoinFailureKind::NoAnswer:
        return "failed-no-answer";
      case JoinFailureKind::NotFound:
        return "failed-not-found";
      case JoinFailureKind::NoAddress:
        return "failed-no-address";
      default:
        return "failed";
      }
    }

    std::unique_ptr<Node> errorLine(std::string message, float scale) {
      auto line = ui::row({.align = FlexAlign::Center, .minHeight = Tokens::sizeControlM * scale, .fillWidth = true});
      line->addChild(ui::label({.text = std::move(message), .fontSize = Style::fontSizeBody * scale,
                                .color = colorSpecFromRole(ColorRole::DangerText), .maxLines = 2, .flexGrow = 1.0F}));
      return line;
    }

    void toggleOpen(const SettingsWifiContext& ctx, WifiPageState::Open which) {
      WifiPageState& page = *ctx.page;
      const bool close = page.open == which;
      util::secureWipe(page.typed);
      page.revealed = false;
      page.open = close ? WifiPageState::Open::Nothing : which;
      ctx.rebuild();
    }

    void requestSecret(const SettingsWifiContext& ctx, const std::string& ssid) {
      WifiPageState* page = ctx.page;
      page->secret = {};
      page->secret.ssid = ssid;
      ctx.network->requestWifiSecret(
          ssid, [page, ssid, alive = std::weak_ptr<const void>(page->alive), rebuild = ctx.rebuild](
                    std::optional<std::string> psk, network_qr::Security security, bool hidden
                ) {
            if (alive.expired() || page->secret.ssid != ssid) {
              return;
            }
            page->secret = {ssid, true, std::move(psk), security, hidden};
            rebuild();
          }
      );
    }

    void addShare(Flex& card, const SettingsWifiContext& ctx) {
      const float scale = ctx.scale;
      WifiPageState& page = *ctx.page;
      const NetworkState& state = ctx.network->state();
      if (page.secret.ssid != state.ssid) {
        requestSecret(ctx, state.ssid);
      }
      const wifi_share::Code code = wifi_share::code(ctx.network, page.secret, page.typed);
      using Kind = wifi_share::Code::Kind;
      auto body = ui::column(
          {.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .paddingV = Tokens::spaceP16 * scale,
           .fillWidth = true}
      );
      const auto say = [&](std::string message) {
        body->addChild(ui::label({.text = std::move(message), .fontSize = Style::fontSizeBody * scale,
                                  .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 2,
                                  .textAlign = TextAlign::Center}));
      };
      if (code.kind == Kind::Reading) {
        say(i18n::tr("control-center.detail.wifi.share-reading"));
      } else if (code.kind == Kind::Unsupported) {
        say(i18n::tr("control-center.detail.wifi.share-unsupported"));
      }
      if (!code.payload.empty() && ctx.renderer != nullptr) {
        if (const auto qr = qr_image::render(code.payload, Tokens::componentShareQrSize * scale); qr.has_value()) {
          auto paper = wifi_share::paperCard(FlexDirection::Vertical, Tokens::componentShareQrPadding, scale);
          Image* image = nullptr;
          paper->addChild(wifi_share::qrImage(image, Tokens::componentShareQrSize, scale));
          const auto pixels = wifi_share::qrPixels(*qr);
          (void)image->setSourceRaw(*ctx.renderer, pixels->data.data(), pixels->data.size(), pixels->width,
                                    pixels->height, pixels->rowStride, PixmapFormat::RGBA, true);
          body->addChild(std::move(paper));
          say(i18n::tr("control-center.detail.wifi.share-subtitle"));
        }
      }
      if (code.kind == Kind::Saved) {
        auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
        if (page.revealed) {
          line->addChild(ui::label({.text = code.psk, .fontSize = Style::fontSizeBody * scale,
                                    .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
        }
        line->addChild(group::button(
            i18n::tr(page.revealed ? "control-center.detail.wifi.share-hide" : "control-center.detail.wifi.share-show"),
            ButtonVariant::Default, scale,
            [page = ctx.page, rebuild = ctx.rebuild] {
              page->revealed = !page->revealed;
              rebuild();
            }
        ));
        line->addChild(group::button(
            i18n::tr("control-center.detail.wifi.share-copy"), ButtonVariant::Default, scale,
            [copy = ctx.copy, psk = code.psk] { copy(psk); }
        ));
        body->addChild(std::move(line));
      } else if (code.kind == Kind::Typing) {
        say(i18n::tr("control-center.detail.wifi.share-hint"));
        body->addChild(ui::input({
            .value = page.typed,
            .placeholder = i18n::tr("control-center.detail.wifi.share-password"),
            .passwordMode = true,
            .width = Tokens::componentSettingsControlWide * scale,
            .onChange = [page = ctx.page](const std::string& value) { page->typed = value; },
            .onSubmit = [rebuild = ctx.rebuild](const std::string&) { rebuild(); },
        }));
      }
      card.addChild(std::move(body));
    }

    void addFigure(Flex& card, const char* key, std::string value, const SettingsWifiContext& ctx) {
      if (value.empty()) {
        return;
      }
      auto end = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * ctx.scale});
      end->addChild(valueText(value, ctx.scale));
      end->addChild(iconButton("copy", i18n::tr("settings.wifi.copy"), ctx.scale,
                               [copy = ctx.copy, value] { copy(value); }));
      card.addChild(group::row(i18n::tr(key), std::move(end), ctx.scale));
    }

    void addDetails(Flex& card, const SettingsWifiContext& ctx) {
      WifiPageState& page = *ctx.page;
      const NetworkState& state = ctx.network->state();
      const std::string signature = state.ssid + "|" + state.ipv4 + "|" + std::to_string(state.frequencyMhz);
      if (page.detailsFor != signature) {
        page.detailsFor = signature;
        ctx.network->requestConnectionDetails(
            [state = ctx.page, signature, alive = std::weak_ptr<const void>(page.alive),
             rebuild = ctx.rebuild](std::optional<ConnectionDetails> details) {
              if (alive.expired() || state->detailsFor != signature) {
                return;
              }
              state->details = std::move(details);
              rebuild();
            }
        );
      }
      const ConnectionDetails* details = page.details.has_value() ? &*page.details : nullptr;
      addFigure(card, "control-center.detail.wifi.ip-address",
                details != nullptr && !details->ipv4.empty() ? wifi_share::addressText(details->ipv4.front())
                                                             : state.ipv4,
                ctx);
      if (details != nullptr) {
        for (const IpAddressInfo& address : details->ipv6) {
          addFigure(card, "control-center.detail.wifi.ipv6-address", wifi_share::addressText(address), ctx);
        }
        addFigure(card, "control-center.detail.wifi.gateway", details->gateway, ctx);
        addFigure(card, "control-center.detail.wifi.dns", wifi_share::joinList(details->dns), ctx);
      }
      const std::uint32_t frequency =
          details != nullptr && details->frequencyMhz.has_value() ? *details->frequencyMhz : state.frequencyMhz;
      if (const char* band = network_display::wifiFrequencyBandLabel(frequency); band != nullptr) {
        const auto channel = network_display::wifiChannelForFrequency(frequency);
        addFigure(card, "control-center.detail.wifi.band",
                  channel.has_value()
                      ? i18n::tr("control-center.detail.wifi.band-channel", "band", band, "channel", *channel)
                      : std::string(band),
                  ctx);
      }
      if (details != nullptr) {
        addFigure(card, "control-center.detail.wifi.security", wifi_share::securityLabel(details->security), ctx);
        addFigure(card, "control-center.detail.wifi.mac-address", details->macAddress, ctx);
        if (details->linkSpeedMbps.has_value()) {
          addFigure(card, "control-center.detail.wifi.link-speed",
                    i18n::tr("control-center.detail.wifi.link-speed-value", "speed", *details->linkSpeedMbps), ctx);
        }
        if (details->autoconnect.has_value() && ctx.network->supportsAutoconnect()) {
          card.addChild(group::row(
              text("autoconnect"),
              ui::toggle({
                  .checked = *details->autoconnect,
                  .scale = ctx.scale,
                  .onChange =
                      [network = ctx.network, ssid = state.ssid, page = ctx.page](bool on) {
                        // Read again on the next build.
                        page->detailsFor.clear();
                        (void)network->setAutoconnect(ssid, on);
                      },
              }),
              ctx.scale
          ));
        }
      }
    }

    // Forget asks once: the second press does it.
    std::unique_ptr<Node> forgetButton(const SettingsWifiContext& ctx, const std::string& ssid) {
      const bool asked = ctx.page->forget == ssid;
      return group::button(
          text(asked ? "forget-confirm" : "forget"), asked ? ButtonVariant::Destructive : ButtonVariant::Default,
          ctx.scale,
          [asked, ssid, page = ctx.page, network = ctx.network, rebuild = ctx.rebuild,
           back = ctx.detail.empty() ? std::function<void()>{} : ctx.back] {
            if (!asked) {
              page->forget = ssid;
              rebuild();
              return;
            }
            page->forget.clear();
            page->open = WifiPageState::Open::Nothing;
            network->forgetSsid(ssid);
            if (back) {
              back();
            }
          }
      );
    }

    // The network the computer is on or is joining, or the lack of one.
    void addStatus(Flex& content, const SettingsWifiContext& ctx) {
      const float scale = ctx.scale;
      const NetworkState& state = ctx.network->state();
      group::Feature feature;
      if (!state.wirelessEnabled) {
        feature = {.glyph = "wifi-off", .on = false, .title = text("off-title"), .status = text("off-body")};
        feature.actions.push_back(group::button(text("turn-on"), ButtonVariant::Primary, scale,
                                                [network = ctx.network] { network->setWirelessEnabled(true); }));
        group::feature(content, std::move(feature), scale);
        return;
      }
      if (state.resolving) {
        feature = {.glyph = "wifi", .title = state.ssid.empty() ? text("connecting") : state.ssid,
                   .status = state.ssid.empty() ? std::string{} : text("connecting")};
        feature.actions.push_back(group::button(text("stop"), ButtonVariant::Default, scale,
                                                [network = ctx.network] { network->disconnect(); }));
        group::feature(content, std::move(feature), scale);
        return;
      }
      if (!wifi_share::wirelessConnected(state)) {
        group::feature(
            content, {.glyph = "wifi", .on = false, .title = text("not-connected"), .status = text("choose-below")},
            scale
        );
        return;
      }
      const bool portal = state.internet == InternetReach::Portal;
      const bool offline = !portal && network_display::noInternet(state);
      feature = {.glyph = network_display::wifiGlyphForSignal(state.signalStrength), .title = state.ssid};
      if (portal || offline) {
        feature.status = text(portal ? "needs-sign-in" : "no-internet");
        feature.statusGlyph = "alert-triangle";
        feature.statusRole = ColorRole::WarningText;
      } else {
        const bool reached = state.internet == InternetReach::Full;
        feature.status = text(reached ? "works" : "connected");
        feature.statusRest = "· " + signalWords(state.signalStrength);
        const auto& points = ctx.network->accessPoints();
        if (std::ranges::any_of(points, [](const AccessPointInfo& ap) { return ap.active && ap.secured; })) {
          feature.statusRest += " · " + text("protected");
        }
        if (reached) {
          feature.statusGlyph = "circle-check";
          feature.statusRole = ColorRole::Success;
        }
      }
      if (portal && ctx.openPortal) {
        feature.actions.push_back(group::button(text("sign-in"), ButtonVariant::Primary, scale, ctx.openPortal));
      }
      using Open = WifiPageState::Open;
      if (wifi_share::canShare(ctx.network)) {
        feature.actions.push_back(group::button(
            ctx.page->open == Open::Share ? text("done") : i18n::tr("control-center.detail.wifi.share"),
            ButtonVariant::Default, scale, [ctx] { toggleOpen(ctx, Open::Share); }
        ));
      }
      feature.actions.push_back(group::button(
          text(ctx.page->open == Open::Details ? "hide-details" : "details"), ButtonVariant::Default, scale,
          [ctx] { toggleOpen(ctx, Open::Details); }
      ));
      feature.actions.push_back(group::button(text("disconnect"), ButtonVariant::Default, scale,
                                              [network = ctx.network] { network->disconnect(); }));
      Flex& card = group::feature(content, std::move(feature), scale);
      if (ctx.page->open == Open::Share) {
        addShare(card, ctx);
      } else if (ctx.page->open == Open::Details) {
        addDetails(card, ctx);
        if (ctx.network->hasSavedConnection(state.ssid)) {
          card.addChild(group::row(text("saved-network"), forgetButton(ctx, state.ssid), scale));
        }
      }
      group::rule(card, scale);
    }

    void addJoinRow(Flex& entry, const AccessPointInfo& ap, const SettingsWifiContext& ctx) {
      const float scale = ctx.scale;
      if (ctx.joinRowShown) {
        ctx.joinRowShown();
      }
      auto join = [network = ctx.network, ap, close = ctx.setJoinSsid,
                   fail = ctx.setJoinError](const std::string& secret) {
        if (secret.empty()) {
          fail(i18n::tr("settings.wifi.password-required"));
          return;
        }
        network->activateAccessPoint(ap, secret);
        close({});
      };
      auto r = row(scale);
      Input* field = nullptr;
      r->addChild(ui::input({
          .out = &field,
          .value = ctx.password(),
          .placeholder = text("password"),
          .passwordMode = true,
          .flexGrow = 1.0F,
          .onChange = ctx.setPassword,
          .onSubmit = join,
      }));
      r->addChild(plainButton(i18n::tr("common.actions.cancel"), ButtonVariant::Ghost, scale,
                              [close = ctx.setJoinSsid] { close({}); }));
      r->addChild(plainButton(text("join"), ButtonVariant::Default, scale,
                              [join, password = ctx.password] { join(password()); }));
      entry.addChild(std::move(r));
      // What is typed next is the password, not a search.
      if (ctx.focusArea) {
        ctx.focusArea(field->inputArea());
      }
      if (!ctx.joinError.empty()) {
        entry.addChild(errorLine(ctx.joinError, scale));
      }
    }

    // The 802.1X sheet under the network's row, when it is open for that network.
    void addSignInRow(Flex& entry, const AccessPointInfo& ap, const SettingsWifiContext& ctx) {
      if (ctx.signIn == nullptr || !ctx.signIn->isOpen() || ctx.signIn->ssid() != ap.ssid) {
        return;
      }
      if (ctx.signInShown) {
        ctx.signInShown();
      }
      auto sheet = ui::column({.align = FlexAlign::Stretch, .paddingV = Style::spaceSm * ctx.scale, .fillWidth = true});
      sheet->addChild(ctx.signIn->build({.scale = ctx.scale, .surfaceOpacity = 1.0F}));
      entry.addChild(std::move(sheet));
    }

    // A network's row and what opens under it. A press joins it.
    void addNetwork(Flex& card, const AccessPointInfo& ap, bool saved, const SettingsWifiContext& ctx) {
      const float scale = ctx.scale;
      const bool signsIn = network_sign_in::EnterpriseSignIn::needsSheet(*ctx.network, ap);
      const bool usable = saved || signsIn || !ap.isEnterprise();
      auto entry = ui::column({.align = FlexAlign::Stretch, .fillWidth = true});
      auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * scale, .fillWidth = true});
      auto join = [ap, saved, signsIn, network = ctx.network, open = ctx.setJoinSsid, openSignIn = ctx.openSignIn] {
        if (signsIn) {
          openSignIn(ap);
        } else if (!saved && ap.requiresCredentials()) {
          open(ap.ssid);
        } else {
          network->activateAccessPoint(ap);
        }
      };
      line->addChild(ui::button({
          .enabled = usable,
          .contentAlign = ButtonContentAlign::Start,
          .variant = ButtonVariant::Ghost,
          .customPalette = rovingRowPalette(),
          .minHeight = metrics::kGroupRowHeight * scale,
          .paddingV = 0.0F,
          .paddingH = 0.0F,
          .gap = Tokens::spaceP12 * scale,
          .radius = Style::scaledRadiusMd(scale),
          .flexGrow = 1.0F,
          .onClick = std::move(join),
          .configure = [&](Button& button) {
            button.setAccessible({
                .role = AccessibleRole::Button,
                .name = i18n::tr("settings.wifi.join-named", "name", ap.ssid),
                .actionName = "press",
            });
            button.addChild(
                symbol(network_display::wifiGlyphForSignal(ap.strength), Tokens::sizeSymbol * scale, ColorRole::Label2)
            );
            button.addChild(ui::label({
                .text = ap.ssid,
                .fontSize = Style::fontSizeBody * scale,
                .color = colorSpecFromRole(usable ? ColorRole::Label1 : ColorRole::Label3),
                .maxLines = 1,
                .ellipsize = TextEllipsize::End,
                .flexGrow = 1.0F,
            }));
            if (saved) {
              button.addChild(ui::label({.text = text("saved"), .fontSize = Tokens::typeFootnote.size * scale,
                                         .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
            }
            if (ap.secured) {
              button.addChild(symbol("lock", Tokens::sizeSymbolInline * scale, ColorRole::Label3));
            }
          },
      }));
      if (saved) {
        line->addChild(iconButton("info-circle", text("details"), scale,
                                  [open = ctx.openDetail, ssid = ap.ssid] { open("wifi:" + ssid); }));
      } else {
        line->addChild(ui::row({.width = Tokens::sizeControlS * scale}));
      }
      entry->addChild(std::move(line));
      const auto& failure = ctx.network->state().joinFailure;
      const bool failed = failure.has_value() && failure->ssid == ap.ssid;
      if (signsIn) {
        addSignInRow(*entry, ap, ctx);
      } else if (ctx.joinSsid == ap.ssid) {
        addJoinRow(*entry, ap, ctx);
      } else if (failed) {
        auto r = row(scale);
        r->addChild(ui::label({.text = text(failureKey(failure->kind)), .fontSize = Style::fontSizeBody * scale,
                               .color = colorSpecFromRole(ColorRole::DangerText), .maxLines = 2, .flexGrow = 1.0F}));
        r->addChild(group::button(
            text("try-again"), ButtonVariant::Default, scale,
            [ap, network = ctx.network, open = ctx.setJoinSsid] {
              if (ap.requiresCredentials()) {
                open(ap.ssid);
              } else {
                network->activateAccessPoint(ap);
              }
            }
        ));
        entry->addChild(std::move(r));
      }
      card.addChild(std::move(entry));
    }

    void addOtherForm(Flex& card, const SettingsWifiContext& ctx) {
      const float scale = ctx.scale;
      WifiPageState& page = *ctx.page;
      using Security = INetworkService::HiddenSecurity;
      auto join = [network = ctx.network, state = ctx.page, rebuild = ctx.rebuild](const std::string&) {
        if (!control_center::hiddenJoinEnabled(state->otherName, state->otherSecurity, state->otherPassword)) {
          state->otherError = i18n::tr("settings.wifi.other-incomplete");
        } else if (!network->joinHiddenNetwork(state->otherName, state->otherSecurity, state->otherPassword)) {
          state->otherError = i18n::tr("control-center.detail.wifi.connect-failed", "ssid", state->otherName);
        } else {
          state->other = false;
          state->otherName.clear();
          util::secureWipe(state->otherPassword);
          state->otherError.clear();
        }
        rebuild();
      };
      const auto field = [&](const std::string& value, const char* placeholder, bool secret, auto changed) {
        return ui::input({
            .value = value,
            .placeholder = text(placeholder),
            .passwordMode = secret,
            .width = Tokens::componentSettingsControlWide * scale,
            .onChange = std::move(changed),
            .onSubmit = join,
        });
      };
      card.addChild(group::row(
          text("network-name"),
          field(page.otherName, "network-name", false,
                [state = ctx.page](const std::string& value) { state->otherName = value; }),
          scale
      ));
      card.addChild(group::row(
          text("security"),
          ui::segmented({
              .options = std::vector<ui::SegmentedOption>{{.label = text("security-none")},
                                                          {.label = text("password")}},
              .selectedIndex = page.otherSecurity == Security::Open ? std::size_t{0} : std::size_t{1},
              .scale = scale,
              .onChange =
                  [state = ctx.page, rebuild = ctx.rebuild](std::size_t index) {
                    state->otherSecurity = index == 0 ? Security::Open : Security::Password;
                    rebuild();
                  },
          }),
          scale
      ));
      if (page.otherSecurity != Security::Open) {
        card.addChild(group::row(
            text("password"),
            field(page.otherPassword, "password", true,
                  [state = ctx.page](const std::string& value) { state->otherPassword = value; }),
            scale
        ));
      }
      auto buttons = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::spaceP8 * scale,
                              .minHeight = metrics::kGroupRowHeight * scale, .fillWidth = true});
      buttons->addChild(group::button(i18n::tr("common.actions.cancel"), ButtonVariant::Ghost, scale,
                                      [state = ctx.page, rebuild = ctx.rebuild] {
                                        state->other = false;
                                        util::secureWipe(state->otherPassword);
                                        state->otherError.clear();
                                        rebuild();
                                      }));
      buttons->addChild(group::button(text("join"), ButtonVariant::Primary, scale, [join] { join({}); }));
      card.addChild(std::move(buttons));
      if (!page.otherError.empty()) {
        card.addChild(errorLine(page.otherError, scale));
      }
    }

    void addNetworks(Flex& content, const SettingsWifiContext& ctx) {
      const float scale = ctx.scale;
      const NetworkState& state = ctx.network->state();
      std::vector<std::pair<bool, AccessPointInfo>> list;
      for (auto& ap : uniqueNetworks(ctx.network->accessPoints())) {
        if (!ap.active) {
          const bool saved = ctx.network->hasSavedConnection(ap.ssid);
          list.emplace_back(saved, std::move(ap));
        }
      }
      // Saved first, then the stronger signal; the band, not the raw percent, which jitters.
      std::ranges::stable_sort(list, [](const auto& a, const auto& b) {
        return std::tuple(a.first, network_display::wifiSignalBand(a.second.strength))
            > std::tuple(b.first, network_display::wifiSignalBand(b.second.strength));
      });

      auto tools = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
      if (state.scanning) {
        tools->addChild(ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true}));
      }
      tools->addChild(group::button(text("join-qr"), ButtonVariant::Ghost, scale,
                                    [open = ctx.openDetail] { open("wifi-scan"); }, "qrcode"));
      if (ctx.network->supportsHiddenJoin()) {
        tools->addChild(group::button(i18n::tr("control-center.detail.wifi.other-network"), ButtonVariant::Ghost, scale,
                                      [page = ctx.page, rebuild = ctx.rebuild] {
                                        page->other = true;
                                        rebuild();
                                      }, "plus"));
      }
      Flex& card = group::add(content, text("nearby"), scale, std::move(tools));
      if (list.empty()) {
        card.addChild(group::row(text(state.scanning ? "searching" : "none"),
                                 ui::row({}), scale));
      }
      const std::size_t shown = ctx.page->showAll ? list.size() : std::min(list.size(), kShownNetworks);
      for (std::size_t i = 0; i < list.size(); ++i) {
        const auto& [saved, ap] = list[i];
        // A row with something open under it, or a join that failed, stays however far down.
        const bool failed = state.joinFailure.has_value() && state.joinFailure->ssid == ap.ssid;
        if (i < shown || failed || ctx.joinSsid == ap.ssid
            || (ctx.signIn != nullptr && ctx.signIn->ssid() == ap.ssid)) {
          addNetwork(card, ap, saved, ctx);
        }
      }
      if (list.size() > kShownNetworks) {
        addActionRow(card, text(ctx.page->showAll ? "show-fewer" : "show-all"), false, scale,
                     [page = ctx.page, rebuild = ctx.rebuild] {
                       page->showAll = !page->showAll;
                       rebuild();
                     });
      }
      if (ctx.page->other) {
        addOtherForm(card, ctx);
      }
      group::rule(card, scale);
    }

    // The hotspot and the cable, whether Wi-Fi is on or off.
    void addOtherWays(Flex& content, const SettingsWifiContext& ctx) {
      const float scale = ctx.scale;
      const NetworkState& state = ctx.network->state();
      const bool wired = state.kind == NetworkConnectivity::Wired && state.connected;
      const bool canCable = ctx.network->canActivateWiredConnection();
      if (ctx.hotspot == nullptr && !wired && !canCable) {
        return;
      }
      Flex& card = group::add(content, text("other-ways"), scale);
      if (ctx.hotspot != nullptr) {
        card.addChild(group::link(text("hotspot"), text(ctx.hotspot->active() ? "on" : "off"), scale,
                                  [open = ctx.openDetail] { open("hotspot"); }, "access-point"));
      }
      if (wired || canCable) {
        auto line = labelRow("ethernet", text("cable"), scale);
        line->setMinHeight(metrics::kGroupRowHeight * scale);
        if (wired) {
          line->addChild(valueText(i18n::tr("settings.wifi.cable-connected", "address", state.ipv4), scale));
        }
        line->addChild(group::button(
            text(wired ? "disconnect" : "connect"), ButtonVariant::Default, scale,
            [wired, network = ctx.network] {
              if (wired) {
                (void)network->deactivateWiredConnection();
              } else {
                (void)network->activateWiredConnection();
              }
            }
        ));
        card.addChild(std::move(line));
      }
      group::rule(card, scale);
    }

    // A saved network opened from the list.
    void addSavedNetwork(Flex& content, const std::string& ssid, const SettingsWifiContext& ctx) {
      const NetworkState& state = ctx.network->state();
      const bool current = wifi_share::wirelessConnected(state) && state.ssid == ssid;
      group::Feature feature{.glyph = "wifi", .on = current, .title = ssid,
                             .status = text(current ? "connected" : "saved")};
      if (ctx.network->hasSavedConnection(ssid)) {
        feature.actions.push_back(forgetButton(ctx, ssid));
      }
      for (const AccessPointInfo& ap : ctx.network->accessPoints()) {
        if (!current && ap.ssid == ssid) {
          feature.actions.push_back(group::button(text("join"), ButtonVariant::Primary, ctx.scale,
                                                  [ap, network = ctx.network, back = ctx.back] {
                                                    network->activateAccessPoint(ap);
                                                    back();
                                                  }));
          break;
        }
      }
      group::feature(content, std::move(feature), ctx.scale);
    }

  } // namespace

  std::unique_ptr<Flex>
  hotspotCards(const HotspotView& view, Renderer* renderer, float scale, const HotspotCopy& copy) {
    const auto say = [](std::string_view key) { return i18n::tr("control-center.detail.hotspot." + std::string(key)); };
    const NmHotspot& hotspot = view.hotspot;
    auto page = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * scale, .fillWidth = true});

    group::Feature feature{
        .glyph = "access-point", .on = hotspot.active(), .title = say("title"), .status = view.status
    };
    feature.actions.push_back(ui::toggle({.checked = hotspot.active(), .scale = scale, .onChange = view.setEnabled}));
    Flex& head = group::feature(*page, std::move(feature), scale);
    const auto failed = [&](const std::string& message, const std::function<void()>& again) {
      auto line = errorLine(message, scale);
      line->addChild(group::button(i18n::tr("control-center.detail.try-again"), ButtonVariant::Default, scale, again));
      head.addChild(std::move(line));
    };
    if (!hotspot.lastError().empty()) {
      failed(hotspot.lastError(), view.retry);
    }
    if (!view.regenerateError.empty()) {
      failed(view.regenerateError, view.regenerate);
    }
    if (hotspot.state() != HotspotState::On) {
      return page;
    }

    if (const auto& credentials = hotspot.credentials(); credentials.has_value()) {
      auto card = group::card(scale);
      auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP16 * scale,
                           .paddingV = Tokens::spaceP16 * scale, .fillWidth = true});
      if (!credentials->psk.empty() && renderer != nullptr) {
        if (const auto qr = qr_image::render(
                network_qr::wifiPayload(credentials->ssid, network_qr::Security::Wpa, credentials->psk, false),
                Tokens::componentShareQrSizeSmall * scale
            );
            qr.has_value()) {
          // White behind the code alone: a scanner needs it.
          auto paper = wifi_share::paperCard(FlexDirection::Vertical, Tokens::componentShareQrPaddingSmall, scale);
          Image* image = nullptr;
          paper->addChild(wifi_share::qrImage(image, Tokens::componentShareQrSizeSmall, scale));
          const auto pixels = wifi_share::qrPixels(*qr);
          (void)image->setSourceRaw(*renderer, pixels->data.data(), pixels->data.size(), pixels->width,
                                    pixels->height, pixels->rowStride, PixmapFormat::RGBA, true);
          line->addChild(std::move(paper));
        }
      }
      auto words = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP8 * scale, .flexGrow = 1.0F});
      words->addChild(ui::label({.text = credentials->ssid, .fontSize = Style::fontSizeBody * scale,
                                 .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
      words->addChild(valueText(say(credentials->psk.empty() ? "no-password" : "scan-to-join"), scale));
      if (!credentials->psk.empty()) {
        auto password = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
        if (view.regenerating) {
          password->addChild(valueText(say("password-changing"), scale));
        } else {
          password->addChild(valueText(say("password"), scale));
          password->addChild(ui::label({.text = credentials->psk, .fontSize = Style::fontSizeBody * scale,
                                        .fontFamily = std::string("monospace"),
                                        .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
          password->addChild(iconButton("refresh", say("regenerate"), scale, view.regenerate));
          password->addChild(
              iconButton("copy", say("copy"), scale, [copy, psk = credentials->psk] { copy(psk); })
          );
        }
        words->addChild(std::move(password));
      }
      line->addChild(std::move(words));
      card->addChild(std::move(line));
      page->addChild(std::move(card));
    }

    const std::vector<hotspot_clients::Client>& clients = hotspot.clients();
    Flex& devices = group::add(*page, i18n::tr("control-center.detail.hotspot.clients", "count", clients.size()), scale);
    if (clients.empty()) {
      devices.addChild(group::row(say("no-clients"), nullptr, scale));
    }
    for (const hotspot_clients::Client& client : clients) {
      devices.addChild(group::row(
          client.name.has_value() && !client.name->empty() ? *client.name : say("unknown-device"),
          valueText(client.ip, scale), scale
      ));
    }
    group::rule(devices, scale);
    return page;
  }

  void addSettingsWifi(Flex& content, const SettingsWifiContext& ctx) {
    const float scale = ctx.scale;
    if (ctx.network == nullptr || !ctx.network->available() || ctx.page == nullptr) {
      group::Feature feature{.glyph = "wifi-off", .on = false, .title = text("unavailable")};
      feature.actions.push_back(
          group::button(text("open-network"), ButtonVariant::Default, scale, ctx.openNetworkPage)
      );
      group::feature(content, std::move(feature), scale);
      return;
    }
    if (ctx.detail.starts_with("wifi:")) {
      addSavedNetwork(content, ctx.detail.substr(5), ctx);
      return;
    }
    addStatus(content, ctx);
    if (ctx.network->state().wirelessEnabled) {
      addNetworks(content, ctx);
    }
    addOtherWays(content, ctx);
  }

} // namespace settings
