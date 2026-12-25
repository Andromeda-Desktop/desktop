#include "shell/settings/settings_content_network.h"

#include "dbus/network/inetwork_service.h"
#include "i18n/i18n.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/settings/vpn_page.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

namespace settings {
  namespace {

    using namespace page_rows;

    void addConnection(Flex& content, const SettingsNetworkContext& ctx) {
      const float scale = ctx.scale;
      INetworkService* net = ctx.network;
      const NetworkState& state = net->state();
      auto facts = pieces::pairs(scale);
      const bool wiredUp = state.kind == NetworkConnectivity::Wired && state.connected;
      if (wiredUp || net->canActivateWiredConnection()) {
        facts->addChild(
            pieces::line(
                wiredUp ? "ethernet" : "ethernet-off", i18n::tr("settings.network.ethernet"),
                wiredUp ? valueText(i18n::tr("settings.network.connected-on", "interface", state.interfaceName), scale)
                        : plainButton(
                              i18n::tr("settings.bluetooth.connect"), ButtonVariant::Default, scale,
                              [net] { net->activateWiredConnection(); }
                          ),
                scale
            )
        );
      }
      if (net->canActivateCellularConnection()) {
        facts->addChild(
            pieces::line(
                "antenna-bars-5", i18n::tr("settings.network.cellular"),
                ui::toggle({
                    .checked = state.cellularActive,
                    .scale = scale,
                    .onChange =
                        [net](bool on) {
                          if (on) {
                            net->activateCellularConnection();
                          } else {
                            net->deactivateCellularConnection();
                          }
                        },
                }),
                scale
            )
        );
      }
      if (state.connected && !state.ipv4.empty()) {
        facts->addChild(
            pieces::line({}, i18n::tr("settings.wifi.ip-address"), valueText(state.ipv4, scale), scale)
        );
      }
      if (state.connected && !wiredUp && !state.interfaceName.empty()) {
        facts->addChild(
            pieces::line({}, i18n::tr("settings.wifi.interface"), valueText(state.interfaceName, scale), scale)
        );
      }
      if (!facts->children().empty()) {
        content.addChild(pieces::heading(i18n::tr("settings.network.connection"), scale));
        content.addChild(std::move(facts));
      }
    }

    void addOfflineMode(Flex& content, const SettingsNetworkContext& ctx) {
      const float scale = ctx.scale;
      const SettingEntry& entry = *ctx.offlineMode;
      const auto& calls = ctx.factory->context();
      auto words = ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F});
      words->addChild(
          makeLabel(entry.title, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::Label1), FontWeight::Medium)
      );
      words->addChild(makeLabel(entry.subtitle, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Label2)));
      auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
      row->addChild(std::move(words));
      row->addChild(ctx.factory->makeEntryControl(entry));
      auto piece = pieces::piece(scale);
      piece->addChild(std::move(row));
      Flex* shown = static_cast<Flex*>(content.addChild(std::move(piece)));
      // A search result lights the piece up.
      if (!calls.highlightKey.empty() && calls.highlightKey == settingEntryKey(entry)) {
        if (calls.setScrollTarget) {
          calls.setScrollTarget(shown);
        }
        const ColorSpec rest = shown->fill();
        shown->setFill(selectionStyle().highlightFill);
        if (calls.fadeHighlight) {
          calls.fadeHighlight(*shown, rest);
        }
      }
    }

  } // namespace

  void addSettingsNetwork(Flex& content, const SettingsNetworkContext& ctx) {
    if (ctx.network == nullptr || !ctx.network->available()) {
      addEmptyState(content, "world-off", i18n::tr("settings.network.unavailable"), ctx.scale);
      return;
    }
    if (ctx.detail == VpnPage::kAddDetail) {
      addVpnAdd(content, ctx);
    } else if (ctx.detail.starts_with(VpnPage::kVpnDetail)) {
      addVpnDetails(content, ctx);
    } else {
      addVpnList(content, ctx);
      addConnection(content, ctx);
      if (ctx.offlineMode != nullptr) {
        addOfflineMode(content, ctx);
      }
    }
  }

} // namespace settings
