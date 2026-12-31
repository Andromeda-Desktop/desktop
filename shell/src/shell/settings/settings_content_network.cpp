#include "shell/settings/settings_content_network.h"

#include "dbus/network/inetwork_service.h"
#include "i18n/i18n.h"
#include "shell/settings/proxy_page.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/vpn_page.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

namespace settings {
  namespace {

    using namespace page_rows;

    // The cable and mobile data; "More" holds the address, the interface and offline mode.
    void addConnection(Flex& content, const SettingsNetworkContext& ctx) {
      const float scale = ctx.scale;
      INetworkService* net = ctx.network;
      const NetworkState& state = net->state();
      std::vector<const SettingEntry*> rows;
      if (ctx.offlineMode != nullptr) {
        rows.push_back(ctx.offlineMode);
      }
      const RowPieces page(*ctx.factory, std::move(rows));
      const SettingEntry* offline = ctx.offlineMode;
      const bool more = page.opened(ctx.parts, "network-more", {offline});
      const bool address = state.connected && !state.ipv4.empty();

      auto card = group::card(scale);
      const bool wiredUp = state.kind == NetworkConnectivity::Wired && state.connected;
      if (wiredUp || net->canActivateWiredConnection()) {
        auto line = group::row(
            i18n::tr("settings.network.ethernet"),
            group::button(
                i18n::tr(wiredUp ? "settings.bluetooth.disconnect" : "settings.bluetooth.connect"), ButtonVariant::Default,
                scale,
                [net, wiredUp] {
                  if (wiredUp) {
                    net->deactivateWiredConnection();
                  } else {
                    net->activateWiredConnection();
                  }
                }
            ),
            scale,
            wiredUp ? i18n::tr("settings.network.connected-on", "interface", state.interfaceName) : std::string{}
        );
        lead(*line, wiredUp ? "ethernet" : "ethernet-off", scale);
        card->addChild(std::move(line));
      }
      if (net->canActivateCellularConnection()) {
        auto line = group::row(
            i18n::tr("settings.network.cellular"),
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
        );
        lead(*line, "antenna-bars-5", scale);
        card->addChild(std::move(line));
      }
      if (more) {
        if (address) {
          card->addChild(group::row(i18n::tr("settings.wifi.ip-address"), valueText(state.ipv4, scale), scale));
        }
        if (state.connected && !state.interfaceName.empty()) {
          card->addChild(group::row(i18n::tr("settings.wifi.interface"), valueText(state.interfaceName, scale), scale));
        }
        if (offline != nullptr) {
          page.add(
              *card,
              group::row(offline->title, ctx.factory->makeEntryControl(*offline), scale, offline->subtitle), {offline}
          );
        }
      }
      if (offline == nullptr && !address && !group::hasRows(*card)) {
        return;
      }
      content.addChild(
          pieces::heading(
              i18n::tr("settings.network.this-computer"), scale,
              page.more(ctx.parts, "network-more", i18n::tr("settings.network.more"))
          )
      );
      if (group::hasRows(*card)) {
        group::rule(*card, scale);
        content.addChild(std::move(card));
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
    } else if (ctx.proxy != nullptr && ctx.detail == ProxyPage::kAddDetail) {
      addProxyAdd(content, ctx);
    } else if (ctx.proxy != nullptr && ctx.detail.starts_with(ProxyPage::kProxyDetail)) {
      addProxyDetails(content, ctx);
    } else {
      addVpnList(content, ctx);
      addProxyList(content, ctx);
      addConnection(content, ctx);
    }
  }

} // namespace settings
