#include "shell/settings/settings_content_bluetooth.h"

#include "dbus/bluetooth/bluetooth_agent.h"
#include "dbus/bluetooth/bluetooth_service.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "shell/pairing_prompt.h"
#include "shell/control_center/bluetooth_glyph.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/countdown_ring.h"
#include "ui/controls/flex.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "core/sys/secure_wipe.h"
#include "tokens/settings.h"

#include <algorithm>
#include <format>
#include <string_view>
#include <utility>
#include <vector>

namespace settings {

  void BluetoothPageState::reset() {
    open.clear();
    forget.clear();
    options = false;
    util::secureWipe(code);
    codeFor = 0;
    findableError.clear();
  }

  namespace {

    using namespace page_rows;

    constexpr int kLowBattery = 20;
    constexpr float kRing = 40.0F;
    constexpr float kDetailRow = 44.0F;
    constexpr float kDeviceRow = 56.0F;

    std::string text(std::string_view key) { return i18n::tr("settings.bluetooth." + std::string(key)); }

    std::string nameOf(const BluetoothDeviceInfo& device) {
      return device.alias.empty() ? device.address : device.alias;
    }

    bool hasSound(BluetoothDeviceKind kind) {
      return kind == BluetoothDeviceKind::Headset || kind == BluetoothDeviceKind::Headphones
          || kind == BluetoothDeviceKind::Earbuds || kind == BluetoothDeviceKind::Speaker
          || kind == BluetoothDeviceKind::Microphone;
    }

    std::unique_ptr<Label> words(std::string value, float size, ColorRole role, int lines = 1) {
      return ui::label({
          .text = std::move(value),
          .fontSize = size,
          .color = colorSpecFromRole(role),
          .maxLines = lines,
          .ellipsize = TextEllipsize::End,
      });
    }

    // The device's symbol; its charge runs round it.
    std::unique_ptr<Node> batteryRing(const BluetoothDeviceInfo& device, float scale) {
      const float size = kRing * scale;
      const bool charge = device.connected && device.hasBattery;
      auto ring = ui::row({.align = FlexAlign::Center,
                           .justify = FlexJustify::Center,
                           .radius = size * 0.5F,
                           .width = size,
                           .height = size});
      if (!charge) {
        ring->setFill(colorSpecFromRole(ColorRole::Fill2));
      }
      ring->addChild(symbol(bluetoothDeviceGlyph(device.kind), Tokens::spaceP20 * scale, ColorRole::Label1));
      if (charge) {
        const auto arc = [&](float progress, ColorRole role) {
          auto node = std::make_unique<CountdownRing>();
          node->setRingSize(size);
          node->setThickness(Tokens::componentSettingsChargeRing * scale);
          node->setColor(colorSpecFromRole(role));
          node->setProgress(progress);
          node->setParticipatesInLayout(false);
          ring->addChild(std::move(node));
        };
        arc(1.0F, ColorRole::Fill2);
        arc(
            static_cast<float>(device.batteryPercent) / 100.0F,
            device.batteryPercent <= kLowBattery ? ColorRole::Warning : ColorRole::Success
        );
      }
      return ring;
    }

    std::unique_ptr<Flex> deviceLine(float scale, float height) {
      return ui::row({.align = FlexAlign::Center,
                      .gap = Tokens::spaceP12 * scale,
                      .minHeight = height * scale,
                      .fillWidth = true});
    }

    std::unique_ptr<Flex> endRow(float scale) {
      auto line = ui::row({.align = FlexAlign::Center,
                           .justify = FlexJustify::End,
                           .gap = Tokens::spaceP8 * scale,
                           .fillWidth = true});
      line->setPadding(0.0F, 0.0F, Tokens::spaceP12 * scale, 0.0F);
      return line;
    }

    // The question of one pairing, under the device's row or at the top of the page.
    std::unique_ptr<Flex> question(const SettingsBluetoothContext& ctx, const BluetoothPairingRequest& request) {
      const float scale = ctx.scale;
      BluetoothPageState* page = ctx.page;
      BluetoothAgent* agent = ctx.agent;
      auto body = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
      body->setPadding(Tokens::spaceP8 * scale, 0.0F, 0.0F, 0.0F);
      body->addChild(words(pairing_prompt::detail(request), Style::fontSizeBody * scale, ColorRole::Label1, 3));
      if (const std::string code = pairing_prompt::shownCode(request); !code.empty()) {
        auto shown = words(code, Tokens::typeTitle1.size * scale, ColorRole::Label1);
        shown->setFontWeight(FontWeight::SemiBold);
        body->addChild(std::move(shown));
      }
      const auto submit = [page, agent, kind = request.kind, id = request.id, rebuild = ctx.rebuild]() {
        pairing_prompt::submit(*agent, kind, id, page->code);
        util::secureWipe(page->code);
        rebuild();
      };
      if (pairing_prompt::needsInput(request.kind)) {
        body->addChild(ui::input({
            .value = page->code,
            .placeholder = i18n::tr("control-center.detail.bluetooth.code"),
            .width = Tokens::componentSettingsControlNarrow * scale,
            .onChange =
                [page, id = request.id](const std::string& value) {
                  page->code = value;
                  page->codeFor = id;
                },
            .onSubmit = [submit](const std::string&) { submit(); },
        }));
      }
      auto buttons = endRow(scale);
      buttons->addChild(group::button(
          text("stop"), ButtonVariant::Default, scale,
          [agent, id = request.id, page, rebuild = ctx.rebuild] {
            agent->cancel(id);
            util::secureWipe(page->code);
            rebuild();
          }
      ));
      if (pairing_prompt::isYesNo(request.kind)) {
        buttons->addChild(group::button(
            text("pair"), ButtonVariant::Primary, scale,
            [agent, id = request.id, rebuild = ctx.rebuild] {
              agent->acceptConfirm(id);
              rebuild();
            }
        ));
      } else if (pairing_prompt::needsInput(request.kind)) {
        buttons->addChild(group::button(text("pair"), ButtonVariant::Primary, scale, submit));
      }
      body->addChild(std::move(buttons));
      return body;
    }

    std::unique_ptr<Node> statusLine(const BluetoothDeviceInfo& device, bool failed, float scale) {
      const float size = Tokens::typeFootnote.size * scale;
      if (failed) {
        return words(text("failed-connect"), size, ColorRole::DangerText, 2);
      }
      if (device.connecting) {
        return words(text("connecting"), size, ColorRole::Label2);
      }
      if (!device.connected) {
        return words(text("not-connected"), size, ColorRole::Label2);
      }
      if (!device.hasBattery) {
        return words(text("connected"), size, ColorRole::Label2);
      }
      const bool low = device.batteryPercent <= kLowBattery;
      return words(
          i18n::tr(
              low ? "settings.bluetooth.low-battery" : "settings.bluetooth.connected-battery", "percent",
              static_cast<int>(device.batteryPercent)
          ),
          size, low ? ColorRole::Warning : ColorRole::Label2
      );
    }

    // What a known device's "…" opens: connecting by itself, the ways onwards, its address and Forget.
    void addOpened(Flex& block, const SettingsBluetoothContext& ctx, const BluetoothDeviceInfo& device) {
      const float scale = ctx.scale;
      BluetoothService* bluetooth = ctx.bluetooth;
      BluetoothPageState* page = ctx.page;
      const std::string path = device.path;
      // Rows of an opened device stand closer than a page's own.
      const auto add = [&block, scale](std::unique_ptr<Flex> line) {
        line->setMinHeight(kDetailRow * scale);
        block.addChild(std::move(line));
      };
      add(group::row(
          text("auto-connect"),
          ui::toggle({
              .checked = device.trusted,
              .scale = scale,
              .onChange = [bluetooth, path](bool on) { bluetooth->setTrusted(path, on); },
          }),
          scale
      ));
      if (hasSound(device.kind)) {
        add(group::link(text("sound"), text("sound-value"), scale, ctx.openSound));
      }
      if (const auto warning = ctx.batteryWarning ? ctx.batteryWarning(device.address) : std::nullopt;
          device.hasBattery && warning.has_value()) {
        add(group::link(
            text("battery-warning"), *warning > 0 ? std::format("{}%", *warning) : text("battery-off"), scale,
            ctx.openBattery
        ));
      }
      add(group::row(text("address"), valueText(device.address, scale), scale));
      // Over the device's own line and these rows; none before the button under them.
      group::rule(block, scale);
      if (page->forget != path) {
        auto foot = endRow(scale);
        foot->addChild(group::button(text("forget"), ButtonVariant::Default, scale, [page, path, rebuild = ctx.rebuild] {
          page->forget = path;
          rebuild();
        }));
        block.addChild(std::move(foot));
        return;
      }
      block.addChild(words(
          i18n::tr("settings.bluetooth.forget-confirm", "name", nameOf(device)), Style::fontSizeBody * scale,
          ColorRole::Label1, 2
      ));
      block.addChild(words(text("forget-body"), Tokens::typeFootnote.size * scale, ColorRole::Label2));
      auto foot = endRow(scale);
      foot->addChild(group::button(text("cancel"), ButtonVariant::Default, scale, [page, rebuild = ctx.rebuild] {
        page->forget.clear();
        rebuild();
      }));
      foot->addChild(group::button(
          text("forget-yes"), ButtonVariant::Primary, scale,
          [bluetooth, page, path, rebuild = ctx.rebuild] {
            page->forget.clear();
            page->open.clear();
            bluetooth->forget(path);
            rebuild();
          }
      ));
      block.addChild(std::move(foot));
    }

    std::unique_ptr<Flex> knownDevice(const SettingsBluetoothContext& ctx, const BluetoothDeviceInfo& device) {
      const float scale = ctx.scale;
      BluetoothService* bluetooth = ctx.bluetooth;
      const std::string path = device.path;
      auto block = ui::column({.align = FlexAlign::Stretch, .fillWidth = true});
      auto line = deviceLine(scale, kDeviceRow);
      line->addChild(batteryRing(device, scale));
      auto about = ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F});
      auto name = words(nameOf(device), Style::fontSizeBody * scale, ColorRole::Label1, 2);
      name->setFontWeight(FontWeight::SemiBold);
      about->addChild(std::move(name));
      about->addChild(statusLine(device, !device.connected && bluetooth->hasFailed(path), scale));
      line->addChild(std::move(about));
      if (device.connected) {
        line->addChild(group::button(text("disconnect"), ButtonVariant::Default, scale, [bluetooth, path] {
          bluetooth->disconnectDevice(path);
        }));
      } else if (device.connecting) {
        line->addChild(group::button(text("stop"), ButtonVariant::Default, scale, [bluetooth, path] {
          bluetooth->disconnectDevice(path);
        }));
      } else {
        line->addChild(group::button(text("connect"), ButtonVariant::Default, scale, [bluetooth, path] {
          bluetooth->connect(path);
        }));
      }
      const bool opened = ctx.page->open == path;
      line->addChild(iconButton(
          "dots", i18n::tr("settings.bluetooth.details", "name", nameOf(device)), scale,
          [page = ctx.page, path, opened, rebuild = ctx.rebuild] {
            page->open = opened ? std::string{} : path;
            page->forget.clear();
            rebuild();
          }
      ));
      block->addChild(std::move(line));
      if (opened) {
        addOpened(*block, ctx, device);
      }
      return block;
    }

    std::unique_ptr<Flex> nearbyDevice(
        const SettingsBluetoothContext& ctx, const BluetoothDeviceInfo& device, const BluetoothPairingRequest* request
    ) {
      const float scale = ctx.scale;
      BluetoothService* bluetooth = ctx.bluetooth;
      const std::string path = device.path;
      const bool pairing = bluetooth->isPairing(path);
      const bool failed = !pairing && bluetooth->hasFailed(path);
      auto block = ui::column({.align = FlexAlign::Stretch, .fillWidth = true});
      auto line = deviceLine(scale, metrics::kGroupRowHeight);
      line->addChild(symbol(bluetoothDeviceGlyph(device.kind), Tokens::sizeSymbol * scale, ColorRole::Label2));
      auto name = words(nameOf(device), Style::fontSizeBody * scale, ColorRole::Label1);
      name->setFlexGrow(1.0F);
      line->addChild(std::move(name));
      if (pairing) {
        line->addChild(words(text("pairing"), Style::fontSizeBody * scale, ColorRole::Label2));
        if (request == nullptr) {
          line->addChild(group::button(text("stop"), ButtonVariant::Default, scale, [bluetooth, path] {
            bluetooth->cancelPair(path);
          }));
        }
      } else {
        line->addChild(group::button(text(failed ? "try-again" : "pair"), ButtonVariant::Default, scale, [bluetooth, path] {
          bluetooth->pair(path);
        }));
      }
      block->addChild(std::move(line));
      if (failed) {
        block->addChild(words(text("failed-pair"), Tokens::typeFootnote.size * scale, ColorRole::DangerText, 2));
      }
      if (request != nullptr) {
        block->addChild(question(ctx, *request));
      }
      return block;
    }

    // Two centred lines, for a card with nothing to list yet.
    std::unique_ptr<Flex> emptyRows(std::string title, std::string body, float scale) {
      auto out = ui::column({.align = FlexAlign::Center,
                             .justify = FlexJustify::Center,
                             .gap = Tokens::spaceP4 * scale,
                             .minHeight = 88.0F * scale,
                             .fillWidth = true});
      out->addChild(words(std::move(title), Style::fontSizeBody * scale, ColorRole::Label1));
      out->addChild(words(std::move(body), Tokens::typeFootnote.size * scale, ColorRole::Label2, 2));
      return out;
    }

    void addOptions(Flex& content, const SettingsBluetoothContext& ctx) {
      const float scale = ctx.scale;
      BluetoothService* bluetooth = ctx.bluetooth;
      BluetoothPageState* page = ctx.page;
      const RowPieces pieces(*ctx.factory, ctx.rows);
      const SettingEntry* reconnect = pieces.row("bluetooth.connect_when_enabled");
      const SettingEntry* notify = pieces.row("bluetooth.connection_notifications");
      for (const SettingEntry* entry : {reconnect, notify}) {
        if (entry != nullptr && !ctx.highlight.empty() && settingEntryKey(*entry) == ctx.highlight) {
          page->options = true;
        }
      }
      auto card = group::card(scale);
      const bool findable = bluetooth->state().discoverable;
      card->addChild(group::link(
          text("options"), text(findable ? "visible" : "hidden"), scale,
          [page, rebuild = ctx.rebuild] {
            page->options = !page->options;
            rebuild();
          },
          "settings"
      ));
      if (page->options) {
        for (const auto& [entry, key] : {std::pair{reconnect, "reconnect"}, std::pair{notify, "notify"}}) {
          if (entry != nullptr) {
            pieces.add(*card, group::row(text(key), pieces.factory().makeEntryControl(*entry), scale), {entry});
          }
        }
        card->addChild(group::row(
            text("findable"),
            ui::toggle({
                .checked = findable,
                .scale = scale,
                .onChange =
                    [bluetooth, page, alive = std::weak_ptr<int>(page->alive), rebuild = ctx.rebuild](bool on) {
                      page->findableError.clear();
                      bluetooth->setDiscoverable(on, [page, alive, rebuild](std::string error) {
                        if (!alive.expired()) {
                          page->findableError = std::move(error);
                          rebuild();
                        }
                      });
                    },
            }),
            scale
        ));
        if (!page->findableError.empty()) {
          card->addChild(words(
              i18n::tr("settings.bluetooth.findable-failed", "error", page->findableError),
              Tokens::typeFootnote.size * scale, ColorRole::DangerText, 3
          ));
        }
      }
      group::rule(*card, scale);
      content.addChild(std::move(card));
    }

  } // namespace

  void addSettingsBluetooth(Flex& content, const SettingsBluetoothContext& ctx) {
    const float scale = ctx.scale;
    BluetoothService* bluetooth = ctx.bluetooth;
    if (bluetooth == nullptr || !bluetooth->state().adapterPresent) {
      group::feature(
          content,
          {.glyph = "bluetooth-off", .on = false, .title = text("unavailable"), .status = text("unavailable-body")},
          scale
      );
      return;
    }
    const BluetoothState& state = bluetooth->state();

    BluetoothPairingRequest request;
    const bool asked = ctx.agent != nullptr && ctx.agent->hasPendingRequest();
    if (asked) {
      request = ctx.agent->pendingRequest();
    }
    if (!asked || ctx.page->codeFor != request.id) {
      util::secureWipe(ctx.page->code);
    }

    std::vector<const BluetoothDeviceInfo*> known;
    std::vector<const BluetoothDeviceInfo*> nearby;
    for (const auto& device : bluetooth->devices()) {
      if (device.paired || device.connected) {
        known.push_back(&device);
      } else if (!device.alias.empty() && device.alias != device.address) {
        // Unnamed devices are address-only noise.
        nearby.push_back(&device);
      }
    }
    std::ranges::stable_partition(known, [](const BluetoothDeviceInfo* device) { return device->connected; });

    // A question about a device this page is pairing stands under its row; any other one at the top.
    const bool inRow = asked && state.powered && std::ranges::any_of(nearby, [&](const BluetoothDeviceInfo* device) {
                         return device->path == request.devicePath;
                       });
    if (asked && !inRow) {
      std::string device = request.devicePath;
      for (const auto& candidate : bluetooth->devices()) {
        if (candidate.path == request.devicePath) {
          device = nameOf(candidate);
        }
      }
      Flex& card = group::add(content, i18n::tr("control-center.bluetooth.pair-title", "device", device), scale);
      card.addChild(question(ctx, request));
    }

    if (!state.powered) {
      std::vector<std::unique_ptr<Node>> actions;
      actions.push_back(group::button(text("turn-on"), ButtonVariant::Primary, scale, [bluetooth] {
        bluetooth->setPowered(true);
      }));
      group::feature(
          content,
          {.glyph = "bluetooth-off",
           .on = false,
           .title = text(state.rfkillSoftBlocked ? "blocked-title" : "off-title"),
           .status = text(state.rfkillSoftBlocked ? "blocked-body" : "off-body"),
           .actions = std::move(actions)},
          scale
      );
      addOptions(content, ctx);
      return;
    }

    Flex& mine = group::add(content, text("mine"), scale);
    if (known.empty()) {
      mine.addChild(emptyRows(text("no-devices"), text("no-devices-body"), scale));
    }
    for (const BluetoothDeviceInfo* device : known) {
      mine.addChild(knownDevice(ctx, *device));
    }
    group::rule(mine, scale);

    std::unique_ptr<Node> search;
    if (state.discovering) {
      auto running = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
      running->addChild(ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true}));
      running->addChild(words(text("searching"), Style::fontSizeBody * scale, ColorRole::Label2));
      search = std::move(running);
    } else {
      search = group::button(text("search-again"), ButtonVariant::Ghost, scale, [bluetooth] {
        bluetooth->startDiscovery();
      });
    }
    auto adding = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
    Flex& found = group::add(*adding, text("add"), scale, std::move(search));
    if (nearby.empty()) {
      found.addChild(emptyRows(text("nothing-yet"), text("nothing-yet-body"), scale));
    }
    for (const BluetoothDeviceInfo* device : nearby) {
      found.addChild(nearbyDevice(ctx, *device, inRow && device->path == request.devicePath ? &request : nullptr));
    }
    group::rule(found, scale);
    adding->addChild(words(
        i18n::tr("settings.bluetooth.pairing-hint", "name", state.adapterName), Tokens::typeFootnote.size * scale,
        ColorRole::Label2, 2
    ));
    content.addChild(std::move(adding));

    addOptions(content, ctx);
  }

} // namespace settings
