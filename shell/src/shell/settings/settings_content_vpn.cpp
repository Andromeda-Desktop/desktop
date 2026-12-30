#include "dbus/network/inetwork_service.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_content_network.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_vpn_route.h"
#include "shell/settings/vpn_page.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <utility>

namespace settings {
  namespace {

    using namespace page_rows;
    using Stage = VpnPage::Stage;

    constexpr float kIcon = 32.0F;
    constexpr float kStepIcon = 20.0F;
    constexpr float kDropTextWidth = 440.0F;
    constexpr float kCameraWidth = 320.0F;
    constexpr float kCameraHeight = 200.0F;

    std::string text(std::string_view key) { return i18n::tr("settings.vpn." + std::string(key)); }

    std::string kindName(VpnKind kind) {
      switch (kind) {
      case VpnKind::WireGuard:
        return "WireGuard";
      case VpnKind::OpenVpn:
        return "OpenVPN";
      case VpnKind::Other:
        break;
      }
      return text("kind-other");
    }

    std::string hostOf(const std::vector<std::string>& servers) {
      for (const std::string& server : servers) {
        if (const auto parts = wireguard_config::splitEndpoint(server)) {
          return parts->host;
        }
      }
      return servers.empty() ? std::string{} : servers.front();
    }

    std::string hostOf(const VpnDraft& draft) {
      if (const auto* config = std::get_if<wireguard_config::Config>(&draft.config)) {
        std::vector<std::string> servers;
        std::ranges::transform(config->peers, std::back_inserter(servers), &wireguard_config::Peer::endpoint);
        std::erase_if(servers, [](const std::string& server) { return server.empty(); });
        return hostOf(servers);
      }
      return hostOf(std::get<OpenVpnDraft>(draft.config).servers);
    }

    std::string failureText(VpnFailureKind kind) {
      switch (kind) {
      case VpnFailureKind::Rejected:
        return text("failed-rejected");
      case VpnFailureKind::NoSecret:
        return text("failed-no-secret");
      case VpnFailureKind::NoAnswer:
        return text("failed-no-answer");
      case VpnFailureKind::ServerNotFound:
        return text("failed-not-found");
      case VpnFailureKind::BadAddress:
        return text("failed-address");
      case VpnFailureKind::ProgramMissing:
        return text("failed-program-missing");
      case VpnFailureKind::ProgramStopped:
        return text("failed-program-stopped");
      case VpnFailureKind::NoNetwork:
        return text("failed-no-network");
      case VpnFailureKind::NotAllowed:
        return text("failed-not-allowed");
      case VpnFailureKind::Other:
        break;
      }
      return text("failed-other");
    }

    std::string wireguardProblem(const wireguard_config::Problem& problem) {
      using Kind = wireguard_config::ProblemKind;
      const std::string line = problem.line > 0
          ? i18n::tr("settings.vpn.problem-line", "line", std::to_string(problem.line)) + " "
          : std::string{};
      switch (problem.kind) {
      case Kind::Amnezia:
        return text("problem-amnezia");
      case Kind::UnknownLine:
        return line + text("problem-unknown-line");
      case Kind::BadKey:
        return line + i18n::tr("settings.vpn.problem-key", "field", problem.field);
      case Kind::BadAddress:
      case Kind::BadServer:
      case Kind::BadNumber:
        return line + i18n::tr("settings.vpn.problem-value", "field", problem.field);
      case Kind::NoPrivateKey:
        return i18n::tr("settings.vpn.problem-missing", "field", "PrivateKey");
      case Kind::NoAddress:
        return i18n::tr("settings.vpn.problem-missing", "field", "Address");
      case Kind::NoPeer:
        return i18n::tr("settings.vpn.problem-missing", "field", "[Peer]");
      case Kind::NoPublicKey:
        return i18n::tr("settings.vpn.problem-missing", "field", "PublicKey");
      case Kind::NoServer:
        return i18n::tr("settings.vpn.problem-missing", "field", "Endpoint");
      case Kind::TooLong:
      case Kind::NotWireguard:
        break;
      }
      return text("problem-not-vpn");
    }

    std::string problemText(const vpn_read::Problem& problem) {
      using Kind = vpn_read::Problem::Kind;
      switch (problem.kind) {
      case Kind::Unreadable:
        return text("problem-unreadable");
      case Kind::NotAVpn:
        return text("problem-not-vpn");
      case Kind::Wireguard:
        return wireguardProblem(problem.wireguard);
      case Kind::OpenVpn:
        switch (problem.openvpn.kind) {
        case openvpn_config::ProblemKind::MissingFile:
          return i18n::tr("settings.vpn.problem-missing-file", "file", problem.openvpn.file);
        case openvpn_config::ProblemKind::ServerFile:
          return text("problem-server-file");
        case openvpn_config::ProblemKind::NoServer:
          return i18n::tr("settings.vpn.problem-missing", "field", "remote");
        case openvpn_config::ProblemKind::OpenBlock:
          return text("problem-cut-off");
        case openvpn_config::ProblemKind::TooLong:
        case openvpn_config::ProblemKind::NotOpenVpn:
          break;
        }
        return text("problem-not-vpn");
      case Kind::NoPlugin:
        return text("problem-no-plugin");
      case Kind::Refused:
        return text("problem-refused");
      case Kind::ImportFailed:
        break;
      }
      return text("problem-import-failed");
    }

    std::unique_ptr<Node> round(std::string_view glyph, ColorRole fill, ColorRole ink, float size, float scale) {
      return ui::row(
          {.align = FlexAlign::Center,
           .justify = FlexJustify::Center,
           .fill = colorSpecFromRole(fill),
           .radius = size * 0.5F * scale,
           .width = size * scale,
           .height = size * scale},
          symbol(glyph, size * 0.55F * scale, ink)
      );
    }

    std::unique_ptr<Flex> twoLines(std::string title, std::string status, ColorRole statusRole, float scale) {
      auto copy = ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F});
      copy->addChild(
          ui::label({
              .text = std::move(title),
              .fontSize = Style::fontSizeBody * scale,
              .fontWeight = FontWeight::Medium,
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = 1,
              .ellipsize = TextEllipsize::End,
          })
      );
      if (!status.empty()) {
        copy->addChild(
            ui::label({
                .text = std::move(status),
                .fontSize = Style::fontSizeCaption * scale,
                .color = colorSpecFromRole(statusRole),
                .maxLines = 2,
            })
        );
      }
      return copy;
    }

    std::unique_ptr<Node> note(std::string words, ColorRole role, float scale) {
      return ui::label({
          .text = std::move(words),
          .fontSize = Style::fontSizeCaption * scale,
          .color = colorSpecFromRole(role),
          .maxLines = 3,
      });
    }

    std::unique_ptr<Button> action(
        std::string label, std::string_view glyph, ButtonVariant variant, float scale, std::function<void()> press
    ) {
      return ui::button({
          .text = std::move(label),
          .glyph = glyph.empty() ? std::nullopt : std::optional(std::string(glyph)),
          .fontSize = Style::fontSizeBody * scale,
          .glyphSize = Tokens::sizeSymbol * scale,
          .variant = variant,
          .minHeight = Tokens::sizeControlM * scale,
          .paddingV = 0.0F,
          .paddingH = Tokens::spaceP12 * scale,
          .gap = Tokens::spaceP8 * scale,
          .radius = Tokens::sizeControlM * 0.5F * scale,
          .onClick = std::move(press),
      });
    }

    std::unique_ptr<Flex> actions(float scale) {
      return ui::row({
          .align = FlexAlign::Center,
          .justify = FlexJustify::End,
          .wrap = true,
          .gap = Tokens::spaceP8 * scale,
          .fillWidth = true,
      });
    }

    std::unique_ptr<Node> field(
        std::string value, std::string placeholder, bool secret, float scale,
        std::function<void(const std::string&)> changed, std::function<void()> submit = {}
    ) {
      return ui::input({
          .value = std::move(value),
          .placeholder = std::move(placeholder),
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = Tokens::sizeControlM * scale,
          .passwordMode = secret,
          .onChange = std::move(changed),
          .onSubmit = [submit = std::move(submit)](const std::string&) {
            if (submit) {
              submit();
            }
          },
      });
    }

    // Off, on its way, up, or why not.
    struct Status {
      std::string words;
      bool up = false;
      bool wrong = false;
    };

    Status statusOf(const VpnConnectionInfo& vpn) {
      if (vpn.connected) {
        return {.words = text("on"), .up = true};
      }
      if (vpn.dropped) {
        return {.words = text(vpn.failure.has_value() ? "dropped" : "dropped-trying"), .wrong = true};
      }
      if (vpn.active) {
        return {.words = text("connecting")};
      }
      if (vpn.failure.has_value()) {
        return {.words = failureText(*vpn.failure), .wrong = true};
      }
      switch (vpn.turnOn) {
      case VpnTurnOn::Always:
        return {.words = text("off-always")};
      case VpnTurnOn::OpenWifi:
        return {.words = text("off-open-wifi")};
      case VpnTurnOn::Never:
        break;
      }
      return {.words = text("off")};
    }

    std::unique_ptr<Node> shieldOf(const Status& status, float scale) {
      return round(
          status.up ? "shield-check" : "shield",
          status.wrong    ? ColorRole::Danger
              : status.up ? ColorRole::Accent
                          : ColorRole::Fill2,
          status.wrong || status.up ? ColorRole::OnAccent : ColorRole::Label2, kIcon, scale
      );
    }

    std::unique_ptr<Node> trafficChoice(bool everything, float scale, std::function<void(bool)> choose) {
      return ui::segmented({
          .options = std::vector<ui::SegmentedOption>{{.label = text("only-private")}, {.label = text("everything")}},
          .selectedIndex = everything ? 1 : 0,
          .scale = scale,
          .onChange = [choose = std::move(choose)](std::size_t index) { choose(index == 1); },
      });
    }

    // What goes through it, and the choice when there is one.
    std::unique_ptr<Flex>
    traffic(
        const std::string& name, bool everything, std::unique_ptr<Node> choice, std::string words, float scale,
        Label** nameLabel = nullptr
    ) {
      auto piece = pieces::piece(scale);
      auto head = ui::row({
          .align = FlexAlign::Center,
          .gap = Tokens::spaceP12 * scale,
          .minHeight = Tokens::sizeControlM * scale,
          .fillWidth = true,
      });
      head->addChild(
          ui::label({
              .text = text("traffic"),
              .fontSize = Style::fontSizeBody * scale,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label1),
              .flexGrow = 1.0F,
          })
      );
      if (choice != nullptr) {
        head->addChild(std::move(choice));
      }
      piece->addChild(std::move(head));
      piece->addChild(makeVpnRoute({.name = name, .everything = everything, .nameLabel = nameLabel}, scale));
      if (!words.empty()) {
        piece->addChild(note(std::move(words), ColorRole::Label2, scale));
      }
      return piece;
    }

    // Shows the newest picture of the camera.
    class CameraView final : public Flex {
    public:
      CameraView(std::shared_ptr<VpnPage::CameraFeed> feed, float scale) : m_feed(std::move(feed)) {
        m_feed->changed = [this] { markLayoutDirty(); };
        m_feed->view = this;
        const float radius = Style::scaledRadius(Tokens::radiusR8, scale);
        setSize(kCameraWidth * scale, kCameraHeight * scale);
        setMinWidth(kCameraWidth * scale);
        setMinHeight(kCameraHeight * scale);
        setRadius(radius);
        setClipChildren(true);
        setFill(colorSpecFromRole(ColorRole::Fill3));
        addChild(
            ui::image({
                .out = &m_image,
                .fit = ImageFit::Cover,
                .radius = radius,
                .width = kCameraWidth * scale,
                .height = kCameraHeight * scale,
            })
        );
      }

      ~CameraView() override {
        if (m_feed->view == this) {
          m_feed->changed = nullptr;
        }
      }
      CameraView(const CameraView&) = delete;
      CameraView& operator=(const CameraView&) = delete;

    protected:
      void doLayout(Renderer& renderer) override {
        if (const auto& frame = m_feed->frame; frame.has_value()) {
          (void)m_image->setSourceRaw(
              renderer, frame->rgba.data(), frame->rgba.size(), frame->width, frame->height, frame->width * 4,
              PixmapFormat::RGBA
          );
        }
        Flex::doLayout(renderer);
      }

    private:
      std::shared_ptr<VpnPage::CameraFeed> m_feed;
      Image* m_image = nullptr;
    };

    // Drop, choose, paste or scan. On the page itself while there is no VPN yet, so that adding the first takes no
    // extra press.
    void addSources(Flex& content, const SettingsNetworkContext& ctx) {
      const float scale = ctx.scale;
      VpnPage* vpn = ctx.vpn;
      // On the page itself a source opens the adding page first.
      const auto start = [vpn, open = ctx.openDetail, adding = ctx.detail == VpnPage::kAddDetail](auto then) {
        return [vpn, open, adding, then] {
          if (!adding) {
            open(std::string(VpnPage::kAddDetail));
            vpn->show(std::string(VpnPage::kAddDetail));
          }
          then();
        };
      };

      auto piece = pieces::piece(scale);
      piece->setAlign(FlexAlign::Center);
      piece->setPadding(Tokens::spaceP24 * scale);
      if (ctx.dropping) {
        piece->setBorder(colorSpecFromRole(ColorRole::Accent), Style::focusRingWidth * scale);
      }
      const bool reading = vpn->stage() == Stage::Reading;
      piece->addChild(symbol("file-import", Tokens::sizeSymbolL * scale, ColorRole::Accent));
      auto words = ui::column({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * scale});
      words->addChild(
          ui::label({
              .text = text(reading ? "reading" : "drop"),
              .fontSize = Tokens::typeTitle3.size * scale,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label1),
          })
      );
      words->addChild(
          ui::label({
              .text = text("drop-more"),
              .fontSize = Style::fontSizeBody * scale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxWidth = kDropTextWidth * scale,
              .maxLines = 3,
              .textAlign = TextAlign::Center,
          })
      );
      piece->addChild(std::move(words));
      if (vpn->problem().has_value()) {
        auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
        line->addChild(symbol("alert-triangle", Tokens::sizeSymbol * scale, ColorRole::DangerText));
        line->addChild(
            ui::label({
                .text = problemText(*vpn->problem()),
                .fontSize = Style::fontSizeBody * scale,
                .color = colorSpecFromRole(ColorRole::DangerText),
                .maxWidth = kDropTextWidth * scale,
                .maxLines = 3,
            })
        );
        piece->addChild(std::move(line));
      }
      auto ways = ui::row({
          .align = FlexAlign::Center,
          .justify = FlexJustify::Center,
          .wrap = true,
          .gap = Tokens::spaceP8 * scale,
      });
      ways->addChild(
          action(text("choose"), "folder", ButtonVariant::Primary, scale, start([vpn] { vpn->chooseFile(); }))
      );
      ways->addChild(action(text("paste"), "clipboard", ButtonVariant::Default, scale, start(ctx.paste)));
      ways->addChild(
          action(text("scan"), "qrcode", ButtonVariant::Default, scale, start([vpn] { vpn->scanWithCamera(); }))
      );
      piece->addChild(std::move(ways));
      content.addChild(std::move(piece));

      if (!vpn->found().empty()) {
        content.addChild(pieces::heading(text("found"), scale));
        Flex* card = addCard(content, scale);
        for (const auto& file : vpn->found()) {
          auto r = row(scale);
          r->setGap(Tokens::spaceP12 * scale);
          r->setMinHeight(Tokens::sizeRowTwo * scale);
          r->addChild(symbol("file-text", Tokens::sizeSymbol * scale, ColorRole::Label2));
          const auto when = std::chrono::system_clock::time_point(std::chrono::seconds(file.modified));
          r->addChild(twoLines(
              file.path.filename().string(), kindName(file.kind) + ", " + formatTimeAgo(when), ColorRole::Label2, scale
          ));
          r->addChild(plainButton(
              text("add-this"), ButtonVariant::Default, scale,
              start([vpn, path = file.path] { vpn->readFile(path); })
          ));
          card->addChild(std::move(r));
        }
        addSettingsRowSeparators(*card, scale);
      }

      content.addChild(pieces::heading(text("no-file"), scale));
      auto others = pieces::pairs(scale);
      others->addChild(
          pieces::line(
              "key", text("by-hand"),
              chevronButton(text("by-hand"), scale, start([vpn] { vpn->setUpByHand(); })), scale
          )
      );
      others->addChild(
          pieces::line(
              "message", text("ask"),
              plainButton(
                  text("ask-copy"), ButtonVariant::Default, scale, [copy = ctx.copy] { copy(text("ask-message")); }
              ),
              scale
          )
      );
      content.addChild(std::move(others));
    }

    void addScan(Flex& content, const SettingsNetworkContext& ctx) {
      const float scale = ctx.scale;
      VpnPage* vpn = ctx.vpn;
      auto piece = pieces::piece(scale);
      piece->setAlign(FlexAlign::Center);
      piece->setPadding(Tokens::spaceP24 * scale);
      std::string_view words = "scan-looking";
      switch (vpn->scanState()) {
      case VpnPage::ScanState::Looking:
        piece->addChild(std::make_unique<CameraView>(vpn->feed(), scale));
        break;
      case VpnPage::ScanState::NoCamera:
        words = "scan-no-camera";
        break;
      case VpnPage::ScanState::NoCode:
        words = "scan-no-code";
        break;
      case VpnPage::ScanState::NotAVpn:
        words = "scan-not-vpn";
        break;
      case VpnPage::ScanState::Failed:
        words = "scan-failed";
        break;
      }
      if (vpn->scanState() != VpnPage::ScanState::Looking) {
        piece->addChild(symbol("qrcode", Tokens::sizeSymbolL * scale, ColorRole::Label3));
      }
      piece->addChild(
          ui::label({
              .text = text(words),
              .fontSize = Style::fontSizeBody * scale,
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxWidth = kDropTextWidth * scale,
              .maxLines = 3,
              .textAlign = TextAlign::Center,
          })
      );
      content.addChild(std::move(piece));
      auto ends = actions(scale);
      ends->addChild(action(text("cancel"), {}, ButtonVariant::Default, scale, [vpn] { vpn->toStart(); }));
      ends->addChild(action(text("choose-picture"), {}, ButtonVariant::Default, scale, [vpn] { vpn->scanPicture(); }));
      if (vpn->scanState() != VpnPage::ScanState::Looking) {
        ends->addChild(
            action(text("scan-again"), {}, ButtonVariant::Primary, scale, [vpn] { vpn->scanWithCamera(); })
        );
      }
      content.addChild(std::move(ends));
    }

    void addByHand(Flex& content, const SettingsNetworkContext& ctx) {
      const float scale = ctx.scale;
      VpnPage* vpn = ctx.vpn;
      VpnPage::ByHand& hand = vpn->byHand();
      auto key = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
      key->addChild(twoLines(hand.publicKey, text("own-key-more"), ColorRole::Label2, scale));
      key->addChild(plainButton(text("copy-key"), ButtonVariant::Default, scale, [copy = ctx.copy, open = hand.publicKey] {
        copy(open);
      }));
      content.addChild(pieces::titled(text("own-key"), std::move(key), scale));

      const auto next = [vpn] { vpn->reviewByHand(); };
      auto fields = pieces::pairs(scale);
      const auto add = [&](std::string_view label, std::string& value, std::string example) {
        fields->addChild(
            pieces::titled(
                text(label),
                field(value, std::move(example), false, scale, [&value](const std::string& typed) { value = typed; }, next),
                scale
            )
        );
      };
      add("server", hand.server, "vpn.example.com:51820");
      add("server-key", hand.serverKey, text("server-key-more"));
      add("own-address", hand.address, "10.0.0.2/32");
      add("dns", hand.dns, text("dns-more"));
      content.addChild(std::move(fields));
      content.addChild(
          pieces::line({}, text("send"), trafficChoice(hand.everything, scale, [&hand](bool on) { hand.everything = on; }), scale)
      );
      if (vpn->problem().has_value()) {
        content.addChild(note(problemText(*vpn->problem()), ColorRole::DangerText, scale));
      }
      auto ends = actions(scale);
      ends->addChild(action(text("cancel"), {}, ButtonVariant::Default, scale, [vpn] { vpn->toStart(); }));
      ends->addChild(action(text("continue"), {}, ButtonVariant::Primary, scale, next));
      content.addChild(std::move(ends));
    }

    // What a WireGuard file sends through the VPN; an OpenVPN server only tells it while connecting.
    std::string networksOf(const VpnDraft& draft) {
      std::string networks;
      if (const auto* config = std::get_if<wireguard_config::Config>(&draft.config)) {
        for (const auto& peer : config->peers) {
          for (const auto& range : peer.allowedIps) {
            networks += std::format("{}{}/{}", networks.empty() ? "" : ", ", range.address, range.prefix);
          }
        }
      }
      return networks;
    }

    void addReview(Flex& content, const SettingsNetworkContext& ctx) {
      const float scale = ctx.scale;
      VpnPage* vpn = ctx.vpn;
      VpnDraft& draft = vpn->draft();
      auto* openvpn = std::get_if<OpenVpnDraft>(&draft.config);

      // Set once the button exists, which is after the fields that change it.
      auto ready = std::make_shared<Button*>(nullptr);
      auto routeName = std::make_shared<Label*>(nullptr);
      const auto changed = [vpn, ready] {
        if (*ready != nullptr) {
          (*ready)->setEnabled(vpn->readyToCheck());
        }
      };
      const auto check = [vpn] { vpn->check(); };

      auto top = pieces::pairs(scale);
      top->addChild(
          pieces::titled(
              text("name"),
              field(
                  draft.name, text("name-example"), false, scale,
                  [&draft, changed, routeName](const std::string& typed) {
                    draft.name = typed;
                    if (*routeName != nullptr) {
                      (*routeName)->setText(typed);
                    }
                    changed();
                  },
                  check
              ),
              scale
          )
      );
      auto server = ui::row({
          .align = FlexAlign::Center,
          .gap = Tokens::spaceP8 * scale,
          .minHeight = Tokens::sizeControlM * scale,
          .fillWidth = true,
      });
      server->addChild(title(hostOf(draft), scale));
      server->addChild(valueText(kindName(openvpn != nullptr ? VpnKind::OpenVpn : VpnKind::WireGuard), scale));
      top->addChild(pieces::titled(text("server"), std::move(server), scale));
      content.addChild(std::move(top));

      if (openvpn != nullptr && openvpn->asksSignIn) {
        auto signIn = pieces::pairs(scale);
        signIn->addChild(
            pieces::titled(
                text("user-name"),
                field(
                    openvpn->userName, text("user-name-more"), false, scale,
                    [openvpn, changed](const std::string& typed) {
                      openvpn->userName = typed;
                      changed();
                    },
                    check
                ),
                scale
            )
        );
        signIn->addChild(
            pieces::titled(
                text("password"),
                field(
                    openvpn->password,
                    text(openvpn->codeQuestion.has_value() ? "password-with-code" : "password-more"), true, scale,
                    [openvpn, changed](const std::string& typed) {
                      openvpn->password = typed;
                      changed();
                    },
                    check
                ),
                scale
            )
        );
        content.addChild(std::move(signIn));
      }

      content.addChild(traffic(
          draft.name, draft.everything,
          openvpn != nullptr ? trafficChoice(
                                   draft.everything, scale,
                                   [&draft, vpn](bool everything) {
                                     draft.everything = everything;
                                     vpn->refresh();
                                   }
                               )
                             : nullptr,
          draft.everything ? std::string{} : networksOf(draft), scale, routeName.get()
      ));
      if (draft.commandsLeftOut) {
        auto left = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
        left->addChild(symbol("terminal", Tokens::sizeSymbol * scale, ColorRole::Warning));
        left->addChild(twoLines(text("commands"), text("commands-more"), ColorRole::Label2, scale));
        auto piece = pieces::piece(scale);
        piece->addChild(std::move(left));
        content.addChild(std::move(piece));
      }

      auto ends = actions(scale);
      ends->addChild(action(text("cancel"), {}, ButtonVariant::Default, scale, [vpn] { vpn->toStart(); }));
      auto go = action(text("check"), {}, ButtonVariant::Primary, scale, check);
      go->setEnabled(vpn->readyToCheck());
      *ready = go.get();
      ends->addChild(std::move(go));
      content.addChild(std::move(ends));
    }

    enum class StepState : std::uint8_t { Done, Now, Failed, Later };

    void addStep(Flex& card, StepState state, std::string title, std::string more, float scale) {
      auto r = row(scale);
      r->setGap(Tokens::spaceP12 * scale);
      r->setMinHeight(Tokens::sizeRowTwo * scale);
      switch (state) {
      case StepState::Done:
        r->addChild(round("check", ColorRole::Success, ColorRole::OnAccent, kStepIcon, scale));
        break;
      case StepState::Failed:
        r->addChild(round("x", ColorRole::Danger, ColorRole::OnAccent, kStepIcon, scale));
        break;
      case StepState::Later:
        r->addChild(round("minus", ColorRole::Fill2, ColorRole::Label2, kStepIcon, scale));
        break;
      case StepState::Now:
        r->addChild(
            ui::spinner({
                .color = colorSpecFromRole(ColorRole::Accent),
                .spinnerSize = kStepIcon * scale,
                .spinning = true,
            })
        );
        break;
      }
      r->addChild(twoLines(
          std::move(title), std::move(more), state == StepState::Failed ? ColorRole::DangerText : ColorRole::Label2,
          scale
      ));
      card.addChild(std::move(r));
    }

    void addSteps(Flex& content, const SettingsNetworkContext& ctx) {
      const float scale = ctx.scale;
      VpnPage* vpn = ctx.vpn;
      const VpnDraft& draft = vpn->draft();
      const bool failed = vpn->stage() == Stage::Failed;
      const VpnCheckStep at = failed ? vpn->failure().at : vpn->step();
      const bool finding = at == VpnCheckStep::FindingServer;
      const std::string server = hostOf(draft);

      auto picture = pieces::piece(scale);
      picture->addChild(makeVpnRoute(
          {.lane = VpnRoute::Lane::Server,
           .reached = VpnRoute::Reached::Computer,
           .broken = failed,
           .name = draft.name,
           .everything = draft.everything},
          scale
      ));
      content.addChild(std::move(picture));

      Flex* card = addCard(content, scale);
      if (!finding) {
        addStep(*card, StepState::Done, text("step-found"), server, scale);
      } else if (failed) {
        const bool offline = vpn->failure().kind == VpnFailureKind::NoNetwork;
        addStep(*card, StepState::Failed, failureText(vpn->failure().kind), offline ? std::string{} : server, scale);
      } else {
        addStep(*card, StepState::Now, text("step-finding"), server, scale);
      }
      const bool signsIn = std::holds_alternative<OpenVpnDraft>(draft.config);
      if (finding) {
        addStep(*card, StepState::Later, text(signsIn ? "step-sign-in" : "step-answer"), text("step-later"), scale);
      } else if (failed) {
        const VpnFailureKind kind = vpn->failure().kind;
        const std::string_view tried = kind != VpnFailureKind::NoAnswer ? std::string_view{}
            : signsIn                                                   ? std::string_view("tried-minute")
                                                                        : std::string_view("tried-seconds");
        addStep(
            *card, StepState::Failed, failureText(kind), tried.empty() ? std::string{} : text(tried), scale
        );
      } else {
        addStep(*card, StepState::Now, text(signsIn ? "step-signing-in" : "step-waiting"),
                text(signsIn ? "step-minute" : "step-seconds"), scale);
      }
      addSettingsRowSeparators(*card, scale);
    }

    void addFix(
        Flex& card, std::string_view glyph, std::string_view key, std::unique_ptr<Node> control, float scale
    ) {
      auto r = row(scale);
      r->setGap(Tokens::spaceP12 * scale);
      r->setMinHeight(Tokens::sizeRowTwo * scale);
      r->addChild(symbol(glyph, Tokens::sizeSymbol * scale, ColorRole::Label2));
      r->addChild(twoLines(text(key), text(std::string(key) + "-more"), ColorRole::Label2, scale));
      if (control != nullptr) {
        r->addChild(std::move(control));
      }
      card.addChild(std::move(r));
    }

    void addFixes(Flex& content, const SettingsNetworkContext& ctx) {
      const float scale = ctx.scale;
      VpnPage* vpn = ctx.vpn;
      const std::string publicKey = vpn->publicKey();
      const auto button = [scale](std::string_view key, std::function<void()> press) {
        return plainButton(text(key), ButtonVariant::Default, scale, std::move(press));
      };
      content.addChild(pieces::heading(text("fixes"), scale));
      Flex* card = addCard(content, scale);
      const auto otherFile = [&] {
        addFix(*card, "file-text", "fix-file", button("other-file", [vpn] {
                 vpn->toStart();
                 vpn->chooseFile();
               }), scale);
      };
      const auto otherNetwork = [&](std::string_view key) {
        addFix(*card, "wifi", key, button("open-wifi", [open = ctx.openPage] { open("wifi"); }), scale);
      };
      switch (vpn->failure().kind) {
      case VpnFailureKind::NoAnswer:
        if (!publicKey.empty()) {
          addFix(*card, "key", "fix-key", button("copy-key", [copy = ctx.copy, publicKey] { copy(publicKey); }), scale);
        } else {
          addFix(*card, "server", "fix-server", nullptr, scale);
        }
        otherNetwork("fix-blocked");
        break;
      case VpnFailureKind::NoNetwork:
        otherNetwork("fix-offline");
        break;
      case VpnFailureKind::Rejected:
      case VpnFailureKind::NoSecret:
        addFix(*card, "key", "fix-sign-in", button("edit", [vpn] { vpn->backToReview(); }), scale);
        break;
      case VpnFailureKind::ProgramMissing:
        addFix(*card, "download", "fix-program", nullptr, scale);
        break;
      default:
        otherFile();
        break;
      }
      addSettingsRowSeparators(*card, scale);
      if (vpn->failure().kind == VpnFailureKind::NoAnswer && !publicKey.empty()) {
        content.addChild(note(text("silent"), ColorRole::Label2, scale));
      }
      if (vpn->saveFailed()) {
        content.addChild(note(text("save-failed"), ColorRole::DangerText, scale));
      }
      auto ends = actions(scale);
      ends->addChild(action(text("edit"), {}, ButtonVariant::Default, scale, [vpn] { vpn->backToReview(); }));
      ends->addChild(action(text("add-anyway"), {}, ButtonVariant::Default, scale, [vpn] { vpn->addAnyway(); }));
      ends->addChild(action(text("check-again"), {}, ButtonVariant::Primary, scale, [vpn] { vpn->check(); }));
      content.addChild(std::move(ends));
    }

  } // namespace

  void addVpnAdd(Flex& content, const SettingsNetworkContext& ctx) {
    switch (ctx.vpn->stage()) {
    case Stage::Choose:
    case Stage::Reading:
      addSources(content, ctx);
      break;
    case Stage::Scanning:
      addScan(content, ctx);
      break;
    case Stage::ByHand:
      addByHand(content, ctx);
      break;
    case Stage::Review:
      addReview(content, ctx);
      break;
    case Stage::Checking: {
      addSteps(content, ctx);
      auto ends = actions(ctx.scale);
      ends->addChild(
          action(text("cancel"), {}, ButtonVariant::Default, ctx.scale, [vpn = ctx.vpn] { vpn->backToReview(); })
      );
      content.addChild(std::move(ends));
      break;
    }
    case Stage::Failed:
      addSteps(content, ctx);
      addFixes(content, ctx);
      break;
    }
  }

  void addVpnList(Flex& content, const SettingsNetworkContext& ctx) {
    const float scale = ctx.scale;
    INetworkService* net = ctx.network;
    const auto& vpns = net->vpnConnections();
    if (vpns.empty()) {
      if (net->vpnSetup() != nullptr) {
        addSources(content, ctx);
      }
      return;
    }
    // What goes through the one that is on, once that is read.
    if (const auto on = std::ranges::find_if(vpns, &VpnConnectionInfo::connected); on != vpns.end()) {
      if (const auto& details = ctx.vpn->connected(on->path); details.has_value()) {
        std::string networks;
        for (const std::string& network : details->networks) {
          networks += (networks.empty() ? "" : ", ") + network;
        }
        content.addChild(
            traffic(on->name, details->everything, nullptr, details->everything ? std::string{} : networks, scale)
        );
      }
    }
    Flex& card = group::add(content, text("saved"), scale);
    for (const VpnConnectionInfo& vpn : vpns) {
      const Status status = statusOf(vpn);
      auto ends = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale});
      ends->addChild(
          ui::toggle({
              .checked = net->vpnWanted(vpn),
              .scale = scale,
              .onChange =
                  [net, vpn](bool on) {
                    if (on) {
                      net->activateVpnConnection(vpn);
                    } else {
                      net->deactivateVpnConnection(vpn);
                    }
                  },
          })
      );
      if (net->vpnSetup() != nullptr) {
        ends->addChild(chevronButton(vpn.name, scale, [open = ctx.openDetail, vpn] {
          open(std::string(VpnPage::kVpnDetail) + vpn.name + "\t" + vpn.path);
        }));
      }
      auto line = group::row(vpn.name, std::move(ends), scale, status.words);
      lead(*line, status.wrong ? "alert-triangle" : status.up ? "shield-check" : "shield", scale);
      card.addChild(std::move(line));
    }
    if (net->vpnSetup() != nullptr) {
      card.addChild(group::row(
          text("add"),
          chevronButton(
              text("add"), scale, [open = ctx.openDetail] { open(std::string(VpnPage::kAddDetail)); }, "plus"
          ),
          scale, text(ctx.dropping ? "drop-now" : "drop-note")
      ));
    }
    group::rule(card, scale);
  }

  void addVpnDetails(Flex& content, const SettingsNetworkContext& ctx) {
    const float scale = ctx.scale;
    INetworkService* net = ctx.network;
    VpnPage* page = ctx.vpn;
    const std::string path = ctx.detail.substr(ctx.detail.find('\t') + 1);
    const auto& vpns = net->vpnConnections();
    const auto it = std::ranges::find(vpns, path, &VpnConnectionInfo::path);
    if (it == vpns.end()) {
      addEmptyState(content, "shield", text("gone"), scale);
      return;
    }
    const VpnConnectionInfo vpn = *it;
    const Status state = statusOf(vpn);

    auto top = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
    top->addChild(shieldOf(state, scale));
    top->addChild(twoLines(
        state.wrong ? text(vpn.dropped ? "disconnected" : "off") : state.words,
        state.wrong ? (vpn.failure.has_value() ? failureText(*vpn.failure) : state.words) : std::string{},
        ColorRole::DangerText, scale
    ));
    top->addChild(
        ui::toggle({
            .checked = net->vpnWanted(vpn),
            .scale = scale,
            .onChange =
                [net, vpn](bool on) {
                  if (on) {
                    net->activateVpnConnection(vpn);
                  } else {
                    net->deactivateVpnConnection(vpn);
                  }
                },
        })
    );
    auto status = pieces::piece(scale);
    status->addChild(std::move(top));
    content.addChild(std::move(status));

    if (!page->details().has_value()) {
      return;
    }
    const VpnDetails& details = *page->details();
    std::string networks;
    for (const std::string& network : details.networks) {
      networks += (networks.empty() ? "" : ", ") + network;
    }
    content.addChild(traffic(
        vpn.name, details.everything,
        details.canChooseTraffic
            ? trafficChoice(
                  details.everything, scale, [page](bool everything) { page->change({.everything = everything}); }
              )
            : nullptr,
        details.everything ? std::string{} : networks, scale
    ));
    if (details.ipv6Around) {
      auto around = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
      around->addChild(symbol("alert-triangle", Tokens::sizeSymbol * scale, ColorRole::Warning));
      around->addChild(twoLines(text("ipv6-around"), text("ipv6-around-more"), ColorRole::Label2, scale));
      around->addChild(plainButton(text("ipv6-block"), ButtonVariant::Default, scale, [page] {
        page->change({.everything = true});
      }));
      auto piece = pieces::piece(scale);
      piece->addChild(std::move(around));
      content.addChild(std::move(piece));
    }

    content.addChild(
        pieces::line(
            {}, text("turn-on"),
            ui::segmented({
                .options =
                    std::vector<ui::SegmentedOption>{
                        {.label = text("turn-on-never")},
                        {.label = text("turn-on-open-wifi")},
                        {.label = text("turn-on-always")},
                    },
                .selectedIndex = static_cast<std::size_t>(details.turnOn),
                .scale = scale,
                .onChange =
                    [page](std::size_t index) { page->change({.turnOn = static_cast<VpnTurnOn>(index)}); },
            }),
            scale
        )
    );

    auto facts = pieces::pairs(scale);
    facts->addChild(pieces::line({}, text("server"), valueText(hostOf(details.servers), scale), scale));
    facts->addChild(pieces::line({}, text("kind"), valueText(kindName(details.kind), scale), scale));
    content.addChild(std::move(facts));

    if (details.asksSignIn && !page->editingSignIn()) {
      auto control = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale});
      control->addChild(valueText(text(details.savesPassword ? "sign-in-saved" : "sign-in-asked"), scale));
      control->addChild(
          plainButton(text("sign-in-change"), ButtonVariant::Default, scale, [page] { page->editSignIn(true); })
      );
      content.addChild(pieces::line({}, text("sign-in"), std::move(control), scale));
    } else if (details.asksSignIn) {
      struct Typed {
        std::string userName;
        std::string password;
      };
      auto typed = std::make_shared<Typed>(Typed{.userName = details.userName, .password = {}});
      const auto save = [page, typed] {
        page->change({.userName = typed->userName, .password = typed->password});
      };
      auto fields = pieces::pairs(scale);
      fields->addChild(
          pieces::titled(
              text("user-name"),
              field(
                  typed->userName, text("user-name-more"), false, scale,
                  [typed](const std::string& value) { typed->userName = value; }, save
              ),
              scale
          )
      );
      fields->addChild(
          pieces::titled(
              text("password"),
              field(
                  {}, text(details.asksCode ? "password-with-code" : "password-more"), true, scale,
                  [typed](const std::string& value) { typed->password = value; }, save
              ),
              scale
          )
      );
      content.addChild(std::move(fields));
      auto ends = actions(scale);
      ends->addChild(action(text("cancel"), {}, ButtonVariant::Default, scale, [page] { page->editSignIn(false); }));
      ends->addChild(action(text("save"), {}, ButtonVariant::Primary, scale, save));
      content.addChild(std::move(ends));
    }
    if (page->changeFailed()) {
      content.addChild(note(text("change-failed"), ColorRole::DangerText, scale));
    }
    if (page->ruleNotSaved()) {
      content.addChild(note(text("rule-not-saved"), ColorRole::DangerText, scale));
    }

    auto ends = actions(scale);
    ends->addChild(action(text("replace"), {}, ButtonVariant::Default, scale, [page, open = ctx.openDetail] {
      page->replaceFile(open);
    }));
    ends->addChild(action(
        text("remove"), {}, ButtonVariant::Destructive, scale, [confirm = ctx.confirm, page, name = vpn.name] {
          confirm(
              i18n::tr("settings.vpn.remove-title", "name", name), text("remove-body"), text("remove-action"),
              [page] { page->remove(); }
          );
        }
    ));
    content.addChild(std::move(ends));
  }

} // namespace settings
