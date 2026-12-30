#include "shell/control_center/detail/wifi_scan_page.h"

#include "dbus/network/inetwork_service.h"
#include "i18n/i18n.h"
#include "render/core/color.h"
#include "shell/panel/panel_manager.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/palette.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "tokens/button.h"
#include "tokens/field.h"
#include "tokens/scan.h"
#include "tokens/share_qr.h"

#include <filesystem>
#include <format>
#include <memory>
#include <utility>

namespace control_center {

  namespace {

    constexpr std::size_t kJoinNameCodePoints = 16;
    constexpr std::int32_t kOverlayZ = 2;

    std::string tr(const char* key) { return i18n::tr(key); }

    std::string joinLabel(const std::string& ssid) {
      std::string name = StringUtils::truncateUtf8CodePoints(ssid, kJoinNameCodePoints);
      if (name.size() < ssid.size()) {
        name += "\xE2\x80\xA6";
      }
      return i18n::tr("control-center.scan.join", "ssid", name);
    }

    std::string securityText(qr_scan::Security security) {
      switch (security) {
      case qr_scan::Security::Wpa:
        return tr("control-center.scan.sub.wpa");
      case qr_scan::Security::Sae:
        return tr("control-center.scan.sub.wpa3");
      case qr_scan::Security::Wep:
        return tr("control-center.scan.sub.wep");
      case qr_scan::Security::Eap:
        return tr("control-center.scan.sub.eap");
      case qr_scan::Security::Nopass:
        break;
      }
      return tr("control-center.scan.sub.open");
    }

    std::string failureText(const std::string& error) {
      if (error == "too-large") {
        return tr("control-center.scan.picture-too-large");
      }
      if (error == "read-failed" || error == "unsupported-image" || error == "invalid-image") {
        return tr("control-center.scan.picture-unreadable");
      }
      return tr("control-center.scan.failed");
    }

    // One corner of the viewfinder: the quadrant of a bordered square that holds its outer rounded corner.
    std::unique_ptr<Flex> cornerMark(bool right, bool bottom, float scale) {
      const float side = Tokens::componentScanMark * scale;
      const float ringSide = side + side;
      auto ring = ui::column({
          .radius = Style::scaledRadius(Tokens::componentScanMarkRadius, scale),
          .border = fixedColorSpec(rgbaHex(Tokens::componentScanMarkColor)),
          .borderWidth = Tokens::componentScanMarkStroke * scale,
          .width = ringSide,
          .height = ringSide,
          .participatesInLayout = false,
      });
      ring->setPosition(right ? -side : 0.0F, bottom ? -side : 0.0F);
      auto mark = ui::column({.clipChildren = true, .width = side, .height = side});
      mark->addChild(std::move(ring));
      return mark;
    }

    std::unique_ptr<Flex> viewfinder(float scale) {
      auto overlay = ui::column({
          .align = FlexAlign::Stretch,
          .justify = FlexJustify::SpaceBetween,
          .paddingV = Tokens::componentScanMarkInsetV * scale,
          .paddingH = Tokens::componentScanMarkInsetH * scale,
          .flexGrow = 1.0F,
      });
      overlay->addChild(ui::row({.justify = FlexJustify::SpaceBetween}, cornerMark(false, false, scale),
                                cornerMark(true, false, scale)));
      overlay->addChild(ui::row({.justify = FlexJustify::SpaceBetween}, cornerMark(false, true, scale),
                                cornerMark(true, true, scale)));
      overlay->setZIndex(kOverlayZ);
      return overlay;
    }

    std::unique_ptr<Flex> hitPill(const std::string& name, const std::string& detail, float scale) {
      const ColorSpec ink = fixedColorSpec(rgbaHex(Tokens::componentScanHitInk));
      const ColorSpec sub = fixedColorSpec(rgbaHex(Tokens::componentScanHitSub));
      auto text = ui::column(
          {.align = FlexAlign::Start, .flexGrow = 1.0F},
          ui::label({
              .text = name,
              .fontSize = Tokens::typeBody.size * scale,
              .fontWeight = static_cast<FontWeight>(Style::glassWeight(600)),
              .color = ink,
              .maxLines = 1,
              .ellipsize = TextEllipsize::End,
          }),
          ui::label({
              .text = detail,
              .fontSize = Tokens::typeFootnote.size * scale,
              .fontWeight = static_cast<FontWeight>(Style::glassWeight(Tokens::typeFootnote.weight)),
              .color = sub,
              .maxLines = 1,
              .ellipsize = TextEllipsize::End,
          })
      );
      auto pill = ui::row(
          {
              .align = FlexAlign::Center,
              .gap = Tokens::componentScanHitGap * scale,
              .paddingH = Tokens::componentScanHitPadding * scale,
              .fill = fixedColorSpec(rgbaHex(Tokens::componentScanHitFill)),
              .radius = Style::scaledRadius(Tokens::componentScanHitHeight * 0.5F, scale),
              .minHeight = Tokens::componentScanHitHeight * scale,
          },
          ui::glyph({.glyph = "wifi", .glyphSize = Tokens::sizeSymbol * scale, .color = ink}), std::move(text)
      );
      auto centered = ui::column(
          {
              .align = FlexAlign::Stretch,
              .justify = FlexJustify::Center,
              .paddingH = Tokens::componentScanHitPadding * scale,
              .flexGrow = 1.0F,
          },
          std::move(pill)
      );
      centered->setZIndex(kOverlayZ);
      return centered;
    }

  } // namespace

  WifiScanDetailPage::WifiScanDetailPage(INetworkService* network, std::function<void()> back, OpenSignIn openSignIn)
      : m_network(network), m_back(std::move(back)), m_openSignIn(std::move(openSignIn)) {}

  bool WifiScanDetailPage::available() const { return m_network != nullptr && m_network->available(); }

  void WifiScanDetailPage::forget() {
    m_payload.wipe();
    m_payload = {};
    m_message.clear();
    m_joinError.clear();
  }

  void WifiScanDetailPage::setActive(bool active) {
    if (active == m_active) {
      return;
    }
    m_active = active;
    if (active) {
      if (available()) {
        startCamera();
      }
      return;
    }
    m_scanner.stop();
    m_started = false;
    forget();
    m_frame.reset();
    m_phase = Phase::Scanning;
  }

  void WifiScanDetailPage::onClose() {
    setActive(false);
    DetailPage::onClose();
  }

  std::string WifiScanDetailPage::headerSubtitle() const {
    return tr(m_phase == Phase::Found ? "control-center.scan.found-subtitle" : "control-center.scan.subtitle");
  }

  std::string WifiScanDetailPage::detailLine() const {
    std::vector<std::string> parts;
    if (m_payload.hidden) {
      parts.push_back(tr("control-center.scan.sub.hidden"));
    }
    parts.push_back(securityText(m_payload.security));
    const bool secured = m_payload.security != qr_scan::Security::Nopass && m_payload.security != qr_scan::Security::Eap;
    if (secured) {
      parts.push_back(tr(m_payload.password.has_value() ? "control-center.scan.sub.password-included"
                                                         : "control-center.scan.sub.password-missing"));
    }
    std::string line;
    for (const std::string& part : parts) {
      line += line.empty() ? part : " \xC2\xB7 " + part;
    }
    return line;
  }

  void WifiScanDetailPage::startCamera() {
    forget();
    m_frame.reset();
    m_phase = Phase::Scanning;
    m_started = true;
    m_scanner.startCamera([this](qr_scan::Frame&& frame) { onFrame(std::move(frame)); },
                          [this](qr_scan::Result&& result) { onResult(std::move(result)); });
    requestRebuild();
  }

  void WifiScanDetailPage::scanPicture(const std::string& path) {
    forget();
    m_phase = Phase::Scanning;
    m_started = true;
    m_scanner.scanImage(path, [this](qr_scan::Result&& result) { onResult(std::move(result)); });
    requestRebuild();
  }

  void WifiScanDetailPage::choosePicture() {
    FileDialogOptions options;
    options.mode = FileDialogMode::Open;
    options.title = tr("control-center.scan.picture-title");
    options.extensions = {".png", ".jpg", ".jpeg", ".webp"};
    (void)FileDialog::open(std::move(options), [this, alive = std::weak_ptr<const void>(m_alive)](
                                                   std::optional<std::filesystem::path> picked) {
      if (alive.expired() || !picked.has_value() || !m_active) {
        return;
      }
      scanPicture(picked->string());
    });
  }

  void WifiScanDetailPage::onFrame(qr_scan::Frame&& frame) {
    m_frame = std::move(frame);
    m_frameUploaded = false;
    requestFrame(false);
  }

  void WifiScanDetailPage::onResult(qr_scan::Result&& result) {
    switch (result.kind) {
    case qr_scan::Result::Kind::Found:
      if (result.payload.kind == qr_scan::Payload::Kind::Wifi) {
        m_payload = result.payload;
        m_phase = Phase::Found;
      } else {
        m_message = tr("control-center.scan.not-wifi");
        m_phase = Phase::Message;
      }
      break;
    case qr_scan::Result::Kind::NotFound:
      m_message = tr("control-center.scan.no-code");
      m_phase = Phase::Message;
      break;
    case qr_scan::Result::Kind::NoCamera:
      m_phase = Phase::NoCamera;
      break;
    case qr_scan::Result::Kind::Failed:
      m_message = failureText(result.error);
      m_phase = Phase::Message;
      break;
    }
    result.wipe();
    if (m_phase == Phase::Found && m_payload.security == qr_scan::Security::Eap) {
      join();
      return;
    }
    requestRebuild();
  }

  void WifiScanDetailPage::join() {
    if (m_phase != Phase::Found || !available()) {
      return;
    }
    const AccessPointInfo* scanned = nullptr;
    for (const AccessPointInfo& ap : m_network->accessPoints()) {
      if (ap.ssid == m_payload.ssid) {
        scanned = &ap;
        break;
      }
    }

    if (m_payload.security == qr_scan::Security::Eap) {
      AccessPointInfo ap;
      if (scanned != nullptr) {
        ap = *scanned;
      } else {
        ap.ssid = m_payload.ssid;
        ap.secured = true;
        ap.keyManagement = network_manager_security::KeyManagement::Enterprise;
      }
      network_sign_in::EnterpriseSignIn::Prefill prefill;
      if (m_payload.eap.has_value()) {
        prefill = {.identity = m_payload.eap->identity,
                   .anonymousIdentity = m_payload.eap->anonymousIdentity,
                   .method = m_payload.eap->method};
      }
      forget();
      if (m_openSignIn) {
        m_openSignIn(ap, prefill);
      }
      return;
    }

    const bool open = m_payload.security == qr_scan::Security::Nopass;
    bool started = false;
    if (scanned != nullptr) {
      started = m_payload.password.has_value() ? m_network->activateAccessPoint(*scanned, *m_payload.password)
                                               : m_network->activateAccessPoint(*scanned);
    } else if (m_network->supportsHiddenJoin()) {
      started = m_network->joinHiddenNetwork(
          m_payload.ssid,
          open ? INetworkService::HiddenSecurity::Open : INetworkService::HiddenSecurity::Password,
          m_payload.password.value_or(std::string{})
      );
    }
    if (!started) {
      m_joinError = i18n::tr("control-center.scan.join-failed", "ssid", m_payload.ssid);
      requestRebuild();
      return;
    }
    forget();
    if (m_back) {
      m_back();
    }
  }

  std::string WifiScanDetailPage::structureKey() const {
    return std::format("{}|{}|{}|{}|{}|{}|{}|{}", available(), static_cast<int>(m_phase), m_payload.ssid,
                       static_cast<int>(m_payload.security), m_payload.password.has_value(), m_payload.hidden,
                       m_message, m_joinError);
  }

  void WifiScanDetailPage::releaseControls() { m_image = nullptr; }

  void WifiScanDetailPage::sync() {
    if (m_active && !m_started && available()) {
      startCamera();
    }
  }

  void WifiScanDetailPage::syncWithRenderer(Renderer& renderer) {
    if (m_image == nullptr || !m_frame.has_value() || m_frameUploaded) {
      return;
    }
    const qr_scan::Frame& frame = *m_frame;
    if (m_image->setSourceRaw(renderer, frame.rgba.data(), frame.rgba.size(), frame.width, frame.height,
                              frame.width * 4, PixmapFormat::RGBA)) {
      m_frameUploaded = true;
    }
  }

  std::vector<DetailPage::FooterButton> WifiScanDetailPage::footerButtons() {
    return {{tr("control-center.scan.choose-picture"), [this] { choosePicture(); }, "photo"}};
  }

  void WifiScanDetailPage::build() {
    m_image = nullptr;
    m_frameUploaded = false;
    setFooterVisible(available() && m_phase != Phase::Found);
    if (!available()) {
      addEmpty("wifi-off", tr("control-center.detail.wifi.unavailable"), tr("control-center.detail.wifi.unavailable-body"));
      return;
    }
    if (m_phase == Phase::NoCamera) {
      addEmpty("camera-off", tr("control-center.scan.no-camera"), tr("control-center.scan.no-camera-body"));
      return;
    }

    const float s = contentScale();
    const float radius = Style::scaledRadius(Tokens::componentShareQrRadius, s);
    auto camera = ui::column({
        .align = FlexAlign::Stretch,
        .radius = radius,
        .height = Tokens::componentScanCameraHeight * s,
    });
    camera->setFillGradient(GradientDirection::Vertical,
                            {GradientStop{0.0F, rgbaHex(Tokens::componentScanCameraTop)},
                             GradientStop{0.0F, rgbaHex(Tokens::componentScanCameraTop)},
                             GradientStop{1.0F, rgbaHex(Tokens::componentScanCameraBottom)},
                             GradientStop{1.0F, rgbaHex(Tokens::componentScanCameraBottom)}});
    auto picture = ui::image({.out = &m_image, .fit = ImageFit::Cover, .radius = radius});
    camera->setCover(std::move(picture));
    camera->addChild(m_phase == Phase::Found ? hitPill(m_payload.ssid, detailLine(), s) : viewfinder(s));
    addBlock(std::move(camera));

    if (m_phase == Phase::Message) {
      addError(m_message, [this] { startCamera(); });
      return;
    }
    if (m_phase != Phase::Found) {
      return;
    }
    if (!m_joinError.empty()) {
      addError(m_joinError, [this] { join(); });
    }
    const auto action = [s](std::string text, ButtonVariant variant, std::function<void()> onClick) {
      return ui::button({
          .text = std::move(text),
          .fontSize = Tokens::typeBody.size * s,
          .controlHeight = Tokens::componentFieldHeight * s,
          .variant = variant,
          .paddingH = Tokens::componentButtonInsetM * s,
          .radius = Style::scaledRadius(Tokens::componentButtonRadius, s),
          .onClick = std::move(onClick),
      });
    };
    addBlock(ui::row(
        {.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::componentButtonGap * s},
        action(tr("control-center.scan.scan-again"), ButtonVariant::Default, [this] { startCamera(); }),
        action(joinLabel(m_payload.ssid), ButtonVariant::Primary, [this] { join(); })
    ));
  }

} // namespace control_center
