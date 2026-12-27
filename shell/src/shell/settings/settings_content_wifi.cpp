#include "shell/settings/settings_content_wifi.h"

#include "dbus/network/inetwork_service.h"
#include "dbus/network/network_display.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "shell/network/enterprise_sign_in.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <format>
#include <map>
#include <vector>

namespace settings {
  namespace {

    using namespace page_rows;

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
      std::ranges::sort(out, std::greater<>{}, &AccessPointInfo::strength);
      return out;
    }

    // The network the computer is on, or a known one opened from the list: what it is like, and the way off it.
    std::unique_ptr<Flex> networkPiece(const SettingsWifiContext& ctx, const std::string& ssid) {
      const float scale = ctx.scale;
      const NetworkState& state = ctx.network->state();
      const bool current = state.connected && state.ssid == ssid;
      auto body = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * scale});

      auto top = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
      top->addChild(symbol(
          current ? network_display::wifiGlyphForSignal(state.signalStrength) : "wifi", Tokens::spaceP20 * scale,
          current ? ColorRole::AccentText : ColorRole::Label2
      ));
      top->addChild(
          ui::label({
              .text = ssid,
              .fontSize = Tokens::typeTitle3.size * scale,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = 1,
              .ellipsize = TextEllipsize::End,
              .flexGrow = 1.0F,
          })
      );
      if (ctx.network->hasSavedConnection(ssid)) {
        top->addChild(plainButton(
            i18n::tr("settings.wifi.forget"), ButtonVariant::Ghost, scale,
            [network = ctx.network, ssid, back = ctx.detail.empty() ? std::function<void()>{} : ctx.back] {
              network->forgetSsid(ssid);
              if (back) {
                back();
              }
            }
        ));
      }
      if (current) {
        top->addChild(
            plainButton(i18n::tr("settings.wifi.disconnect"), ButtonVariant::Default, scale, [network = ctx.network] {
              network->disconnect();
            })
        );
      }
      body->addChild(std::move(top));

      if (current) {
        auto figures = pieces::quarters(scale);
        figures->addChild(
            pieces::figure(std::format("{} %", state.signalStrength), i18n::tr("settings.wifi.signal"), scale)
        );
        if (state.frequencyMhz != 0) {
          figures->addChild(
              pieces::figure(
                  network_display::wifiFrequencyBandLabel(state.frequencyMhz), i18n::tr("settings.wifi.band"), scale
              )
          );
        }
        if (!state.ipv4.empty()) {
          figures->addChild(pieces::figure(state.ipv4, i18n::tr("settings.wifi.ip-address"), scale));
        }
        if (!state.interfaceName.empty()) {
          figures->addChild(pieces::figure(state.interfaceName, i18n::tr("settings.wifi.interface"), scale));
        }
        body->addChild(std::move(figures));
      }
      return pieces::titled(
          i18n::tr(
              !current                                       ? "settings.wifi.not-connected"
                  : state.internet == InternetReach::Portal ? "settings.wifi.needs-sign-in"
                  : network_display::noInternet(state)      ? "settings.wifi.no-internet"
                                                            : "settings.wifi.connected"
          ),
          std::move(body), scale
      );
    }

    // A press joins it.
    std::unique_ptr<Node>
    networkButton(const AccessPointInfo& ap, float scale, bool usable, std::function<void()> join) {
      return ui::button({
          .enabled = usable,
          .contentAlign = ButtonContentAlign::Start,
          .variant = ButtonVariant::Ghost,
          .customPalette = rovingRowPalette(),
          .tooltip = usable ? i18n::tr("settings.wifi.join") : std::string{},
          .minHeight = Tokens::sizeRow * scale,
          .paddingV = 0.0F,
          .paddingH = Tokens::spaceP8 * scale,
          .gap = Tokens::spaceP8 * scale,
          .radius = Style::scaledRadius(Tokens::radiusR8, scale),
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
            button.addChild(
                ui::label({
                    .text = ap.ssid,
                    .fontSize = Style::fontSizeBody * scale,
                    .color = colorSpecFromRole(usable ? ColorRole::Label1 : ColorRole::Label3),
                    .maxLines = 1,
                    .ellipsize = TextEllipsize::End,
                    .flexGrow = 1.0F,
                })
            );
            if (ap.secured) {
              button.addChild(symbol("lock", Tokens::sizeSymbolInline * scale, ColorRole::Label3));
            }
          },
      });
    }

    void addJoinRow(Flex& card, const AccessPointInfo& ap, const SettingsWifiContext& ctx) {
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
      r->setPadding(0.0F, Tokens::spaceP8 * scale);
      r->addChild(ui::input({
          .value = ctx.password(),
          .placeholder = i18n::tr("settings.wifi.password"),
          .passwordMode = true,
          .flexGrow = 1.0F,
          .onChange = ctx.setPassword,
          .onSubmit = join,
      }));
      r->addChild(plainButton(i18n::tr("common.actions.cancel"), ButtonVariant::Ghost, scale,
                                [close = ctx.setJoinSsid] { close({}); }));
      r->addChild(plainButton(i18n::tr("settings.wifi.join"), ButtonVariant::Default, scale,
                                [join, password = ctx.password] { join(password()); }));
      card.addChild(std::move(r));
      if (!ctx.joinError.empty()) {
        auto e = row(scale);
        e->setPadding(0.0F, Tokens::spaceP8 * scale);
        e->addChild(ui::label({.text = ctx.joinError, .fontSize = Style::fontSizeCaption * scale,
                               .color = colorSpecFromRole(ColorRole::DangerText), .maxLines = 2, .flexGrow = 1.0F}));
        card.addChild(std::move(e));
      }
    }

    // A network and what opens under it.
    Flex& addEntry(Flex& list) {
      return static_cast<Flex&>(*list.addChild(ui::column({.align = FlexAlign::Stretch, .fillWidth = true})));
    }

    // The 802.1X sheet under the network's row, when it is open for that network.
    void addSignInRow(Flex& card, const AccessPointInfo& ap, const SettingsWifiContext& ctx) {
      if (ctx.signIn == nullptr || !ctx.signIn->isOpen() || ctx.signIn->ssid() != ap.ssid) {
        return;
      }
      if (ctx.signInShown) {
        ctx.signInShown();
      }
      const float scale = ctx.scale;
      auto sheet = ui::column(
          {.align = FlexAlign::Stretch,
           .paddingV = Style::spaceSm * scale,
           .paddingH = Tokens::spaceP8 * scale,
           .fillWidth = true}
      );
      sheet->addChild(ctx.signIn->build({.scale = scale, .surfaceOpacity = 1.0F}));
      card.addChild(std::move(sheet));
    }

    void addLists(Flex& content, const SettingsWifiContext& ctx) {
      const float scale = ctx.scale;
      const NetworkState& state = ctx.network->state();
      std::vector<AccessPointInfo> known;
      std::vector<AccessPointInfo> other;
      for (auto& ap : uniqueNetworks(ctx.network->accessPoints())) {
        if (!ap.active) {
          (ctx.network->hasSavedConnection(ap.ssid) ? known : other).push_back(std::move(ap));
        }
      }
      const auto signsIn = [&](const AccessPointInfo& ap) {
        return network_sign_in::EnterpriseSignIn::needsSheet(*ctx.network, ap);
      };

      if (!known.empty()) {
        auto list = pieces::pairs(scale);
        list->setGap(Tokens::spaceP8 * scale);
        for (const auto& ap : known) {
          Flex& entry = addEntry(*list);
          auto r = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * scale, .fillWidth = true});
          auto button = networkButton(
              ap, scale, true, [network = ctx.network, ap, signIn = signsIn(ap), openSignIn = ctx.openSignIn] {
                if (signIn) {
                  openSignIn(ap);
                } else {
                  network->activateAccessPoint(ap);
                }
              }
          );
          button->setFlexGrow(1.0F);
          r->addChild(std::move(button));
          r->addChild(chevronButton(i18n::tr("settings.wifi.details"), scale, [open = ctx.openDetail, ssid = ap.ssid] {
            open("wifi:" + ssid);
          }));
          entry.addChild(std::move(r));
          addSignInRow(entry, ap, ctx);
        }
        content.addChild(pieces::titled(i18n::tr("settings.wifi.known"), std::move(list), scale));
      }

      std::unique_ptr<Node> scan;
      if (state.scanning) {
        scan = ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true});
      } else {
        scan = iconButton("refresh", i18n::tr("settings.wifi.scan"), scale, [network = ctx.network] {
          network->requestScan();
        });
      }
      std::unique_ptr<Flex> list;
      if (other.empty()) {
        list = pieces::note(i18n::tr(state.scanning ? "settings.wifi.searching" : "settings.wifi.none"), scale);
      } else {
        list = pieces::pairs(scale);
        list->setGap(Tokens::spaceP8 * scale);
      }
      for (const auto& ap : other) {
        const bool signIn = signsIn(ap);
        Flex& entry = addEntry(*list);
        entry.addChild(networkButton(
            ap, scale, signIn || !ap.isEnterprise(),
            [network = ctx.network, ap, signIn, open = ctx.setJoinSsid, openSignIn = ctx.openSignIn] {
              if (signIn) {
                openSignIn(ap);
              } else if (ap.requiresCredentials()) {
                open(ap.ssid);
              } else {
                network->activateAccessPoint(ap);
              }
            }
        ));
        if (signIn) {
          addSignInRow(entry, ap, ctx);
        } else if (ctx.joinSsid == ap.ssid) {
          addJoinRow(entry, ap, ctx);
        }
      }
      content.addChild(
          pieces::titled(i18n::tr("settings.wifi.other"), std::move(list), scale, pieces::Room::Full, std::move(scan))
      );
    }

  } // namespace

  void addSettingsWifi(Flex& content, const SettingsWifiContext& ctx) {
    const float scale = ctx.scale;
    if (ctx.network == nullptr || !ctx.network->available()) {
      addEmptyState(content, "wifi-off", i18n::tr("settings.wifi.unavailable"), scale);
      return;
    }
    if (ctx.detail.starts_with("wifi:")) {
      content.addChild(networkPiece(ctx, ctx.detail.substr(5)));
      return;
    }
    const NetworkState& state = ctx.network->state();
    if (!state.wirelessEnabled) {
      content.addChild(pieces::note(i18n::tr("settings.wifi.off-body"), scale));
      return;
    }
    if (state.connected && !state.ssid.empty()) {
      content.addChild(networkPiece(ctx, state.ssid));
    } else {
      content.addChild(
          pieces::note(i18n::tr(state.resolving ? "settings.wifi.connecting" : "settings.wifi.not-connected"), scale)
      );
    }
    addLists(content, ctx);
  }

} // namespace settings
