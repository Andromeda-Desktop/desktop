#include "shell/settings/settings_content_bluetooth.h"

#include "dbus/bluetooth/bluetooth_service.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "shell/control_center/bluetooth_glyph.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

#include <algorithm>
#include <format>
#include <string_view>
#include <utility>

namespace settings {
  namespace {

    using namespace page_rows;

    std::string text(std::string_view key) { return i18n::tr("settings.bluetooth." + std::string(key)); }

    std::string nameOf(const BluetoothDeviceInfo& device) {
      return device.alias.empty() ? device.address : device.alias;
    }

    // Detail ids carry the alias for the title and the object path to find the device again.
    std::string detailId(const BluetoothDeviceInfo& device) { return "bt:" + nameOf(device) + "\t" + device.path; }

    // How much charge is left, as a bar and in figures; empty for a device that does not say.
    std::unique_ptr<Flex> batteryRow(const BluetoothDeviceInfo& device, float scale) {
      auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
      if (!device.hasBattery) {
        line->addChild(ui::spacer());
        return line;
      }
      constexpr int kLow = 20;
      const float height = Tokens::spaceP8 * scale;
      line->addChild(
          ui::progressBar({
              .fill = colorSpecFromRole(device.batteryPercent <= kLow ? ColorRole::Warning : ColorRole::Success),
              .track = colorSpecFromRole(ColorRole::Fill2),
              .radius = height * 0.5F,
              .progress = static_cast<float>(device.batteryPercent) / 100.0F,
              .height = height,
              .flexGrow = 1.0F,
          })
      );
      line->addChild(valueText(std::format("{} %", device.batteryPercent), scale));
      return line;
    }

    // One that is connected: its charge, and the way to let it go.
    std::unique_ptr<Flex> connectedPiece(const SettingsBluetoothContext& ctx, const BluetoothDeviceInfo& device) {
      const float scale = ctx.scale;
      auto foot = batteryRow(device, scale);
      foot->setMinHeight(Tokens::sizeControlM * scale);
      foot->addChild(plainButton(
          i18n::tr("settings.wifi.disconnect"), ButtonVariant::Default, scale,
          [bt = ctx.bluetooth, path = device.path] { bt->disconnectDevice(path); }
      ));
      return pieces::app(
          symbol(bluetoothDeviceGlyph(device.kind), Tokens::spaceP20 * scale, ColorRole::AccentText), nameOf(device),
          chevronButton(
              i18n::tr("settings.wifi.details"), scale, [open = ctx.openDetail, id = detailId(device)] { open(id); }
          ),
          std::move(foot), scale
      );
    }

    // A press connects it, or pairs one that is new.
    std::unique_ptr<Node> deviceButton(const SettingsBluetoothContext& ctx, const BluetoothDeviceInfo& device) {
      const float scale = ctx.scale;
      const std::string name = nameOf(device);
      return ui::button({
          .enabled = !device.connecting,
          .contentAlign = ButtonContentAlign::Start,
          .variant = ButtonVariant::Ghost,
          .customPalette = rovingRowPalette(),
          .tooltip = text("connect"),
          .minHeight = Tokens::sizeRow * scale,
          .paddingV = 0.0F,
          .paddingH = Tokens::spaceP8 * scale,
          .gap = Tokens::spaceP8 * scale,
          .radius = Style::scaledRadius(Tokens::radiusR8, scale),
          .flexGrow = 1.0F,
          .onClick =
              [bt = ctx.bluetooth, path = device.path, known = device.paired] {
                if (known) {
                  bt->connect(path);
                } else {
                  bt->pair(path);
                }
              },
          .configure =
              [&](Button& button) {
                button.setAccessible({
                    .role = AccessibleRole::Button,
                    .name = i18n::tr("settings.bluetooth.connect-named", "name", name),
                    .actionName = "press",
                });
                button.addChild(
                    symbol(bluetoothDeviceGlyph(device.kind), Tokens::sizeSymbol * scale, ColorRole::Label2)
                );
                button.addChild(
                    ui::label({
                        .text = name,
                        .fontSize = Style::fontSizeBody * scale,
                        .color = colorSpecFromRole(ColorRole::Label1),
                        .maxLines = 1,
                        .ellipsize = TextEllipsize::End,
                        .flexGrow = 1.0F,
                    })
                );
                if (device.connecting) {
                  button.addChild(pieces::amountWord(text("connecting"), scale));
                }
              },
      });
    }

    std::unique_ptr<Flex> deviceGrid(float scale) {
      auto grid = pieces::pairs(scale);
      grid->setGap(Tokens::spaceP8 * scale);
      return grid;
    }

    void addDetail(Flex& content, const SettingsBluetoothContext& ctx) {
      const float scale = ctx.scale;
      const auto tab = ctx.detail.find('\t');
      const std::string path = tab == std::string::npos ? std::string{} : ctx.detail.substr(tab + 1);
      const auto& devices = ctx.bluetooth->devices();
      const auto it = std::ranges::find(devices, path, &BluetoothDeviceInfo::path);
      if (it == devices.end()) {
        addEmptyState(content, "bluetooth-off", text("gone"), scale);
        return;
      }
      const BluetoothDeviceInfo& device = *it;
      BluetoothService* bt = ctx.bluetooth;
      auto body = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
      body->addChild(symbol(
          bluetoothDeviceGlyph(device.kind), Tokens::spaceP20 * scale,
          device.connected ? ColorRole::AccentText : ColorRole::Label2
      ));
      body->addChild(pieces::figure(device.address, text("address"), scale));
      if (device.hasBattery) {
        body->addChild(pieces::figure(std::format("{} %", device.batteryPercent), text("battery"), scale));
      }
      body->addChild(ui::spacer());
      body->addChild(plainButton(text("forget"), ButtonVariant::Ghost, scale, [bt, path, back = ctx.back] {
        bt->forget(path);
        back();
      }));
      body->addChild(plainButton(
          device.connected ? i18n::tr("settings.wifi.disconnect") : text("connect"), ButtonVariant::Default, scale,
          [bt, path, on = device.connected] {
            if (on) {
              bt->disconnectDevice(path);
            } else {
              bt->connect(path);
            }
          }
      ));
      content.addChild(
          pieces::titled(
              text(
                  device.connecting      ? "connecting"
                      : device.connected ? "connected"
                                         : "not-connected"
              ),
              std::move(body), scale
          )
      );
    }

  } // namespace

  void addSettingsBluetooth(Flex& content, const SettingsBluetoothContext& ctx) {
    const float scale = ctx.scale;
    const bool present = ctx.bluetooth != nullptr && ctx.bluetooth->state().adapterPresent;
    if (!present) {
      addEmptyState(content, "bluetooth-off", text("unavailable"), scale);
    } else if (ctx.detail.starts_with("bt:")) {
      addDetail(content, ctx);
      return;
    } else if (const BluetoothState& state = ctx.bluetooth->state(); !state.powered) {
      content.addChild(pieces::note(text(state.rfkillSoftBlocked ? "blocked" : "off-body"), scale));
    } else {
      auto connected = pieces::pairs(scale);
      auto mine = deviceGrid(scale);
      auto nearby = deviceGrid(scale);
      for (const auto& device : ctx.bluetooth->devices()) {
        if (device.connected) {
          connected->addChild(connectedPiece(ctx, device));
        } else if (device.paired) {
          auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * scale, .fillWidth = true});
          row->addChild(deviceButton(ctx, device));
          row->addChild(chevronButton(
              i18n::tr("settings.wifi.details"), scale, [open = ctx.openDetail, id = detailId(device)] { open(id); }
          ));
          mine->addChild(std::move(row));
        } else if (!device.alias.empty() && device.alias != device.address) {
          // Unnamed devices are address-only noise; macOS hides them too.
          nearby->addChild(deviceButton(ctx, device));
        }
      }
      if (!connected->children().empty()) {
        content.addChild(std::move(connected));
      }
      if (!mine->children().empty()) {
        content.addChild(pieces::titled(text("mine"), std::move(mine), scale));
      }
      std::unique_ptr<Node> scan;
      if (state.discovering) {
        scan = ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true});
      } else {
        scan = iconButton("refresh", i18n::tr("settings.wifi.scan"), scale, [bt = ctx.bluetooth] {
          bt->startDiscovery();
        });
      }
      std::unique_ptr<Flex> found = std::move(nearby);
      if (found->children().empty()) {
        found = pieces::note(state.discovering ? i18n::tr("settings.wifi.searching") : text("none"), scale);
      }
      content.addChild(pieces::titled(text("nearby"), std::move(found), scale, pieces::Room::Full, std::move(scan)));
      content.addChild(pieces::note(i18n::tr("settings.bluetooth.discoverable-as", "name", state.adapterName), scale));
    }

    const RowPieces page(*ctx.factory, ctx.rows);
    auto more = pieces::pairs(scale);
    page.line(*more, page.row("bluetooth.connect_when_enabled"), text("reconnect"));
    page.line(*more, page.row("bluetooth.connection_notifications"), text("notify"));
    if (!more->children().empty()) {
      content.addChild(pieces::heading(text("more"), scale));
      content.addChild(std::move(more));
    }
  }

} // namespace settings
