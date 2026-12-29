#include "shell/network/enterprise_sign_in.h"

#include "core/deferred_call.h"
#include "core/sys/secure_wipe.h"
#include "dbus/network/inetwork_service.h"
#include "i18n/i18n.h"
#include "time/time_format.h"
#include "tokens/button.h"
#include "tokens/field.h"
#include "tokens/list.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/segmented.h"
#include "ui/controls/select.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <format>
#include <string_view>
#include <utility>
#include <vector>

namespace network_sign_in {

  namespace {

    using network_enterprise::EapMethod;
    using network_enterprise::Phase2Auth;

    constexpr auto kJoinTimeout = std::chrono::seconds(60);
    constexpr auto kInspectDelay = std::chrono::milliseconds(500);
    constexpr std::array<Phase2Auth, 4> kPhase2Order{Phase2Auth::MsChapV2, Phase2Auth::Pap, Phase2Auth::MsChap,
                                                     Phase2Auth::Chap};

    std::string_view phase2Label(Phase2Auth auth) noexcept {
      switch (auth) {
      case Phase2Auth::Pap:
        return "PAP";
      case Phase2Auth::MsChap:
        return "MSCHAP";
      case Phase2Auth::Chap:
        return "CHAP";
      case Phase2Auth::MsChapV2:
        break;
      }
      return "MSCHAPv2";
    }

    std::string fileName(const std::string& path) { return std::filesystem::path(path).filename().string(); }

    std::string monthYear(const std::string& isoDate) {
      const auto seconds = expiryUnixSeconds(isoDate);
      return seconds.has_value() ? formatLocalUnixTime(*seconds, "{:%b %Y}") : std::string{};
    }

    std::unique_ptr<Label> text(std::string value, const Tokens::Type& type, float scale, ColorRole role,
                                int weight = 0, Label** out = nullptr) {
      return ui::label({
          .out = out,
          .text = std::move(value),
          .fontSize = type.size * scale,
          .fontWeight = static_cast<FontWeight>(Style::glassWeight(weight > 0 ? weight : type.weight)),
          .color = colorSpecFromRole(role),
          .maxLines = 1,
          .ellipsize = TextEllipsize::End,
      });
    }

    std::unique_ptr<Glyph> symbol(std::string name, float size, ColorRole role) {
      return ui::glyph({.glyph = std::move(name), .glyphSize = size, .color = colorSpecFromRole(role)});
    }

    std::unique_ptr<Button> pill(Button** out, std::string label, ButtonVariant variant, float scale, bool enabled,
                                 std::function<void()> onClick, float flexGrow = 0.0F) {
      return ui::button({
          .out = out,
          .text = std::move(label),
          .fontSize = Tokens::typeBody.size * scale,
          .controlHeight = Tokens::componentFieldHeight * scale,
          .enabled = enabled,
          .variant = variant,
          .paddingH = Tokens::componentButtonInsetM * scale,
          .radius = Style::scaledRadius(Tokens::componentButtonRadius, scale),
          .flexGrow = flexGrow,
          .onClick = std::move(onClick),
      });
    }

    std::unique_ptr<Input> captioned(Input** out, std::string caption, bool password, const std::string& value,
                                     const Look& look, std::function<void(const std::string&)> onChange,
                                     std::function<void(const std::string&)> onSubmit) {
      auto input = ui::input({
          .out = out,
          .value = value,
          .caption = std::move(caption),
          .controlHeight = Tokens::componentFieldCaptionedHeight * look.scale,
          .passwordMode = password,
          .surfaceOpacity = look.surfaceOpacity,
          .surfaceRole = ColorRole::Fill2,
          .onChange = std::move(onChange),
          .onSubmit = std::move(onSubmit),
      });
      (*out)->setFrameRadius(Tokens::componentFieldCaptionedRadius);
      return input;
    }

    // One row of the options card: the name, then its control at the end.
    std::unique_ptr<Flex> optionRow(std::string caption, std::unique_ptr<Node> control, float scale) {
      auto row = ui::row({.align = FlexAlign::Center,
                          .gap = Tokens::spaceP8 * scale,
                          .minHeight = Tokens::componentFieldHeight * scale});
      auto name = text(std::move(caption), Tokens::typeBody, scale, ColorRole::Label2);
      name->setFlexGrow(1.0F);
      row->addChild(std::move(name));
      row->addChild(std::move(control));
      return row;
    }

    std::unique_ptr<Flex> hairline() {
      return ui::flex(FlexDirection::Vertical, {.fill = colorSpecFromRole(ColorRole::Separator), .minHeight = 1.0F});
    }

    std::unique_ptr<Input> optionInput(const std::string& value, std::string placeholder, const Look& look,
                                       std::function<void(const std::string&)> onChange) {
      return ui::input({
          .value = value,
          .placeholder = std::move(placeholder),
          .controlHeight = Tokens::componentFieldHeight * look.scale,
          .horizontalPadding = 0.0F,
          .frameVisible = false,
          .textAlign = TextAlign::End,
          .surfaceOpacity = look.surfaceOpacity,
          .flexGrow = 1.0F,
          .onChange = std::move(onChange),
      });
    }

  } // namespace

  EnterpriseSignIn::EnterpriseSignIn(INetworkService* network, Host host)
      : m_network(network), m_host(std::move(host)), m_alive(std::make_shared<int>(0)) {}

  EnterpriseSignIn::~EnterpriseSignIn() { wipe(); }

  bool EnterpriseSignIn::needsSheet(const INetworkService& network, const AccessPointInfo& ap) {
    if (!ap.isEnterprise() || !network.supportsEnterprise() || !network_enterprise::certAuthUsable(ap.keyManagement)) {
      return false;
    }
    if (!network.hasSavedConnection(ap.ssid)) {
      return true;
    }
    const auto& failure = network.state().joinFailure;
    return failure.has_value() && failure->ssid == ap.ssid
        && (failure->kind == JoinFailureKind::Rejected || failure->kind == JoinFailureKind::BadCertificate
            || failure->kind == JoinFailureKind::UntrustedServer);
  }

  bool EnterpriseSignIn::passwordAllowed() const noexcept {
    return network_enterprise::passwordAuthUsable(m_ap.keyManagement);
  }

  bool EnterpriseSignIn::certificateAllowed() const noexcept {
    return network_enterprise::certAuthUsable(m_ap.keyManagement);
  }

  EapMethod EnterpriseSignIn::method() const noexcept { return m_mode == Mode::Certificate ? EapMethod::Tls : m_eap; }

  void EnterpriseSignIn::open(const AccessPointInfo& ap) {
    wipe();
    m_ap = ap;
    m_mode = passwordAllowed() ? Mode::Password : Mode::Certificate;
    m_focusRequest = m_mode == Mode::Password ? FocusRequest::Identity : FocusRequest::None;
    m_builtKey.clear();
  }

  void EnterpriseSignIn::open(const AccessPointInfo& ap, const Prefill& prefill) {
    open(ap);
    m_identity = prefill.identity;
    m_anonymous = prefill.anonymousIdentity;
    std::string method = prefill.method;
    std::ranges::transform(method, method.begin(), [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
    if (method == "TLS") {
      if (certificateAllowed()) {
        m_mode = Mode::Certificate;
        m_focusRequest = FocusRequest::None;
      }
    } else if (passwordAllowed() && m_mode == Mode::Password) {
      if (method == "PEAP") {
        m_eap = EapMethod::Peap;
      } else if (method == "TTLS") {
        m_eap = EapMethod::Ttls;
      }
    }
    m_optionsOpen = m_mode == Mode::Password && (!m_anonymous.empty() || m_eap != EapMethod::Peap);
  }

  void EnterpriseSignIn::close() {
    wipe();
    m_ap = {};
    releaseControls();
  }

  void EnterpriseSignIn::wipe() {
    m_inspectTimer.stop();
    m_joinTimeout.stop();
    m_inspectRequest.cancel();
    m_serverRequest.cancel();
    m_server.reset();
    util::secureWipe(m_password);
    util::secureWipe(m_keyPassword);
    m_identity.clear();
    m_anonymous.clear();
    m_domain.clear();
    m_caPath.clear();
    m_trustedServer.clear();
    m_trustedName.clear();
    m_clientPath.clear();
    m_mode = Mode::Password;
    m_eap = EapMethod::Peap;
    m_phase2 = Phase2Auth::MsChapV2;
    m_identityFromCertificate = false;
    m_optionsOpen = false;
    m_asksServerName = false;
    m_inspection = Inspection::None;
    m_summary.reset();
    m_joining = false;
    m_sawResolving = false;
    m_localFailure.reset();
    m_dismissed.reset();
    m_focusRequest = FocusRequest::None;
  }

  void EnterpriseSignIn::releaseControls() {
    m_identityInput = nullptr;
    m_passwordInput = nullptr;
    m_keyPasswordInput = nullptr;
    m_joinButton = nullptr;
    m_fileSubtitle = nullptr;
  }

  Input* EnterpriseSignIn::takeFocusTarget() {
    Input* target = nullptr;
    switch (m_focusRequest) {
    case FocusRequest::Identity:
      target = m_identityInput;
      break;
    case FocusRequest::KeyPassword:
      target = m_keyPasswordInput;
      break;
    case FocusRequest::None:
      break;
    }
    if (target != nullptr && target->inputArea() != nullptr) {
      m_focusRequest = FocusRequest::None;
      return target;
    }
    return nullptr;
  }

  std::string EnterpriseSignIn::subtitle() const {
    return i18n::tr(m_mode == Mode::Certificate ? "control-center.sign-in.subtitle-certificate"
                                                 : "control-center.sign-in.subtitle-password");
  }

  std::optional<JoinFailure> EnterpriseSignIn::failure() const {
    if (m_joining) {
      return std::nullopt;
    }
    // The backend's failure is always the latest attempt's (a new attempt clears it) and may land after the sheet's
    // own guess, so it wins.
    std::optional<JoinFailure> found = m_localFailure;
    const auto& reported = m_network->state().joinFailure;
    if (reported.has_value() && reported->ssid == m_ap.ssid) {
      found = reported;
    }
    if (found.has_value() && m_dismissed.has_value() && *found == *m_dismissed) {
      return std::nullopt;
    }
    return found;
  }

  std::string EnterpriseSignIn::structureKey() const {
    const auto reported = failure();
    return std::format(
        "{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}", m_asksServerName, static_cast<int>(m_mode), static_cast<int>(m_eap),
        static_cast<int>(m_phase2), m_optionsOpen, m_joining, m_caPath, m_clientPath,
        reported.has_value() ? std::format("{}.{}", reported->method.has_value() ? static_cast<int>(*reported->method) : -1,
                                           static_cast<int>(reported->kind))
                             : std::string("-"),
        passwordAllowed(), certificateAllowed(),
        m_server.has_value() ? std::format("{}.{}", static_cast<int>(m_server->state), m_server->chain.anchorSha256)
                             : std::string("-"),
        m_trustedName
    );
  }

  network_enterprise::EnterpriseCredentials EnterpriseSignIn::credentials() const {
    network_enterprise::EnterpriseCredentials result;
    result.eap = method();
    result.identity = m_identity;
    // The system store vouches for every server with a public certificate, so the server's name has to fit as well.
    result.domainSuffixMatch = m_domain.empty() && m_caPath.empty() && m_trustedServer.empty() && m_mode == Mode::Password
        ? network_enterprise::serverDomainOf(m_identity)
        : m_domain;
    result.caCertPath = m_caPath;
    result.trustedServerCert = m_trustedServer;
    if (m_mode == Mode::Certificate) {
      result.clientCertPath = m_clientPath;
      result.privateKeyPassword = security::SecureBuffer(std::string_view(m_keyPassword));
    } else {
      result.phase2 = m_phase2;
      result.anonymousIdentity = m_anonymous;
      result.password = security::SecureBuffer(std::string_view(m_password));
    }
    return result;
  }

  AccessPointInfo EnterpriseSignIn::currentAccessPoint() const {
    const AccessPointInfo* best = nullptr;
    for (const AccessPointInfo& ap : m_network->accessPoints()) {
      if (ap.ssid != m_ap.ssid) {
        continue;
      }
      if (best == nullptr || ap.active || (!best->active && ap.strength > best->strength)) {
        best = &ap;
      }
    }
    return best != nullptr ? *best : m_ap;
  }

  bool EnterpriseSignIn::keyPasswordWrong() const noexcept {
    return m_mode == Mode::Certificate && m_summary.has_value() && m_summary->wrongPassword;
  }

  bool EnterpriseSignIn::canJoin() const {
    if (!isOpen() || m_joining || m_network == nullptr || !m_network->available()) {
      return false;
    }
    if (m_mode == Mode::Certificate
        && (keyPasswordWrong() || (m_summary.has_value() && m_summary->needsPassword && m_keyPassword.empty()))) {
      return false;
    }
    const auto valid = network_enterprise::validate(credentials());
    // Pressed without a server name, Join asks for it.
    return valid == network_enterprise::Validation::Ok || valid == network_enterprise::Validation::MissingServerName;
  }

  void EnterpriseSignIn::notifyChanged() {
    if (m_host.changed) {
      m_host.changed();
    }
  }

  void EnterpriseSignIn::refreshJoinButton() {
    if (m_joinButton != nullptr) {
      m_joinButton->setEnabled(canJoin());
    }
  }

  void EnterpriseSignIn::join() {
    if (!canJoin()) {
      return;
    }
    m_asksServerName = network_enterprise::validate(credentials()) == network_enterprise::Validation::MissingServerName;
    if (m_asksServerName) {
      m_optionsOpen = true;
      notifyChanged();
      return;
    }
    m_localFailure.reset();
    m_dismissed.reset();
    const AccessPointInfo target = currentAccessPoint();
    const bool started = m_network->activateEnterpriseAccessPoint(target, credentials());
    if (!started) {
      const auto& reported = m_network->state().joinFailure;
      if (!reported.has_value() || reported->ssid != m_ap.ssid) {
        m_localFailure = JoinFailure{m_ap.ssid, method(), JoinFailureKind::Other};
      }
      notifyChanged();
      return;
    }
    m_joining = true;
    m_sawResolving = false;
    m_joinTimeout.start(kJoinTimeout, [this] {
      if (m_joining) {
        finishJoin(JoinFailure{m_ap.ssid, method(), JoinFailureKind::NoAnswer});
      }
    });
    notifyChanged();
  }

  void EnterpriseSignIn::finishJoin(const JoinFailure& ended) {
    m_joining = false;
    m_joinTimeout.stop();
    m_localFailure = ended;
    notifyChanged();
  }

  void EnterpriseSignIn::update() {
    if (!isOpen()) {
      return;
    }
    if (m_joining) {
      const NetworkState& state = m_network->state();
      if (state.joinFailure.has_value() && state.joinFailure->ssid == m_ap.ssid) {
        m_joining = false;
        m_joinTimeout.stop();
      } else if (state.connected && !state.resolving && state.ssid == m_ap.ssid) {
        m_joining = false;
        m_joinTimeout.stop();
        DeferredCall::callLaterIfAlive(m_alive, [this] {
          if (isOpen() && m_host.joined) {
            m_host.joined();
          }
        });
        return;
      } else if (state.resolving) {
        m_sawResolving = true;
      } else if (m_sawResolving) {
        finishJoin(JoinFailure{m_ap.ssid, method(), JoinFailureKind::Other});
        return;
      }
    }
    syncServerView();
    if (structureKey() != m_builtKey) {
      notifyChanged();
    }
  }

  void EnterpriseSignIn::runAction(Action action) {
    switch (action) {
    case Action::TryTtls:
      m_mode = Mode::Password;
      m_eap = EapMethod::Ttls;
      join();
      break;
    case Action::TryPeap:
      m_mode = Mode::Password;
      m_eap = EapMethod::Peap;
      m_phase2 = Phase2Auth::MsChapV2;
      join();
      break;
    case Action::UseCertificate:
      m_dismissed = failure();
      m_mode = Mode::Certificate;
      notifyChanged();
      break;
    case Action::ChooseFileAgain:
      chooseFile(m_mode == Mode::Certificate ? FileKind::Client : FileKind::Server);
      break;
    case Action::TrustServer: {
      const auto reported = failure();
      if (!reported.has_value() || !reported->server.has_value() || !serverTrustable()
          || m_server->chain != *reported->server) {
        break;
      }
      m_trustedServer = m_server->chain.anchorDer;
      const std::string name = serverName();
      m_caPath.clear();
      if (!name.empty()) { // over a guess too: this is the server they just looked at
        m_domain = name.starts_with("*.") ? name.substr(2) : name;
      }
      m_trustedName = name.empty() ? m_domain : name;
      join();
      break;
    }
    case Action::ChooseServerFile:
      chooseFile(FileKind::Server);
      break;
    case Action::TryAgain:
      join();
      break;
    case Action::None:
      break;
    }
  }

  void EnterpriseSignIn::chooseFile(FileKind kind) {
    FileDialogOptions options;
    options.mode = FileDialogMode::Open;
    if (kind == FileKind::Client) {
      options.title = i18n::tr("control-center.sign-in.client-file-title");
      options.extensions = {".p12", ".pfx", ".pem", ".crt", ".der", ".cer", ".key"};
    } else {
      options.title = i18n::tr("control-center.sign-in.server-file-title");
      options.extensions = {".pem", ".crt", ".cer", ".der"};
    }
    (void)FileDialog::open(std::move(options), [this, alive = std::weak_ptr<const void>(m_alive),
                                                kind](std::optional<std::filesystem::path> picked) {
      if (alive.expired() || !picked.has_value() || !isOpen()) {
        return;
      }
      m_dismissed = failure();
      if (kind == FileKind::Client) {
        m_clientPath = picked->string();
        startInspection();
      } else {
        m_caPath = picked->string();
        m_trustedServer.clear();
        m_trustedName.clear();
      }
      notifyChanged();
    });
  }

  void EnterpriseSignIn::startInspection() {
    m_inspectTimer.stop();
    const LatestRequest::Ticket ticket = m_inspectRequest.begin();
    m_summary.reset();
    if (m_clientPath.empty()) {
      m_inspection = Inspection::None;
      return;
    }
    m_inspection = Inspection::Reading;
    inspectCertificate(
        m_clientPath, m_keyPassword,
        [this, alive = std::weak_ptr<const void>(m_alive), ticket](std::optional<CertificateSummary> summary) {
          if (!alive.expired()) {
            onInspected(ticket, std::move(summary));
          }
        }
    );
  }

  void EnterpriseSignIn::onInspected(LatestRequest::Ticket ticket, std::optional<CertificateSummary> summary) {
    if (!m_inspectRequest.current(ticket) || !isOpen()) {
      return;
    }
    m_inspection = summary.has_value() ? Inspection::Done : Inspection::Unavailable;
    m_summary = std::move(summary);
    applyInspection();
  }

  std::string EnterpriseSignIn::fileSubtitle() const {
    if (m_inspection != Inspection::Done || !m_summary.has_value()) {
      return {};
    }
    if (m_summary->wrongPassword || m_summary->needsPassword) {
      return i18n::tr("control-center.sign-in.file-locked");
    }
    const std::string date = monthYear(m_summary->notAfter);
    if (!m_summary->issuerCn.empty() && !date.empty()) {
      return i18n::tr("control-center.sign-in.file-issued-until", "issuer", m_summary->issuerCn, "date", date);
    }
    if (!m_summary->issuerCn.empty()) {
      return i18n::tr("control-center.sign-in.file-issued", "issuer", m_summary->issuerCn);
    }
    if (!date.empty()) {
      return i18n::tr("control-center.sign-in.file-until", "date", date);
    }
    return {};
  }

  void EnterpriseSignIn::applyInspection() {
    m_applying = true;
    if (m_summary.has_value() && !m_summary->wrongPassword && !m_summary->needsPassword) {
      const std::string suggestion = suggestedIdentity(*m_summary);
      if (!suggestion.empty() && (m_identity.empty() || m_identityFromCertificate)) {
        m_identity = suggestion;
        m_identityFromCertificate = true;
      }
    }
    if (m_identityInput != nullptr) {
      m_identityInput->setValue(m_identity);
      m_identityInput->setCaption(i18n::tr(m_identityFromCertificate ? "control-center.sign-in.user-name-from-certificate"
                                                                      : "control-center.sign-in.user-name"));
    }
    if (m_keyPasswordInput != nullptr) {
      const bool wrong = keyPasswordWrong();
      m_keyPasswordInput->setCaption(
          i18n::tr(wrong ? "control-center.sign-in.wrong-certificate-password" : "control-center.sign-in.certificate-password")
      );
      m_keyPasswordInput->setInvalid(wrong);
    }
    if (m_fileSubtitle != nullptr) {
      const std::string subtitleText = fileSubtitle();
      m_fileSubtitle->setText(subtitleText);
      m_fileSubtitle->setVisible(!subtitleText.empty());
    }
    m_applying = false;
    refreshJoinButton();
    if (m_summary.has_value() && m_summary->needsPassword && m_keyPassword.empty()) {
      m_focusRequest = FocusRequest::KeyPassword;
      notifyChanged();
    }
  }

  void EnterpriseSignIn::syncServerView() {
    const auto reported = failure();
    if (!reported.has_value() || reported->kind != JoinFailureKind::UntrustedServer || !reported->server.has_value()) {
      if (m_server.has_value()) {
        m_serverRequest.cancel();
        m_server.reset();
      }
      return;
    }
    const ServerChain& chain = *reported->server;
    if (m_server.has_value() && m_server->chain == chain) {
      return;
    }
    const LatestRequest::Ticket ticket = m_serverRequest.begin();
    const bool single = chain.leafDer == chain.anchorDer;
    m_server = ServerView{.chain = chain, .state = Inspection::Reading, .leaf = std::nullopt, .anchor = std::nullopt,
                          .pending = single ? 1 : 2};
    const auto bytesOf = [](const std::vector<std::uint8_t>& der) {
      return std::string(reinterpret_cast<const char*>(der.data()), der.size());
    };
    const std::weak_ptr<const void> alive = m_alive;
    inspectCertificateBytes(bytesOf(chain.anchorDer), [this, alive, ticket](std::optional<CertificateSummary> summary) {
      if (!alive.expired()) {
        onServerInspected(ticket, true, std::move(summary));
      }
    });
    if (!single) {
      inspectCertificateBytes(bytesOf(chain.leafDer), [this, alive, ticket](std::optional<CertificateSummary> summary) {
        if (!alive.expired()) {
          onServerInspected(ticket, false, std::move(summary));
        }
      });
    }
  }

  void EnterpriseSignIn::onServerInspected(
      LatestRequest::Ticket ticket, bool anchor, std::optional<CertificateSummary> summary
  ) {
    if (!m_serverRequest.current(ticket) || !m_server.has_value()) {
      return;
    }
    if (anchor) {
      m_server->anchor = summary;
      if (m_server->chain.leafDer == m_server->chain.anchorDer) {
        m_server->leaf = std::move(summary);
      }
    } else {
      m_server->leaf = std::move(summary);
    }
    if (--m_server->pending > 0) {
      return;
    }
    m_server->state = m_server->anchor.has_value() ? Inspection::Done : Inspection::Unavailable;
    DeferredCall::callLaterIfAlive(m_alive, [this] { notifyChanged(); });
  }

  bool EnterpriseSignIn::serverTrustable() const {
    return m_server.has_value() && m_server->state == Inspection::Done && m_server->anchor.has_value()
        && m_server->anchor->selfSigned && (!serverName().empty() || !m_domain.empty());
  }

  std::string EnterpriseSignIn::serverName() const {
    if (!m_server.has_value() || !m_server->leaf.has_value()) {
      return {};
    }
    const CertificateSummary& leaf = *m_server->leaf;
    return leaf.dnsNames.empty() ? leaf.subjectCn : leaf.dnsNames.front();
  }

  std::unique_ptr<Flex> EnterpriseSignIn::buildServerView(float s) const {
    const auto row = [s](std::string name, std::string value) {
      auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .minHeight = Tokens::sizeControlS * s});
      auto caption = text(std::move(name), Tokens::typeBody, s, ColorRole::Label2);
      line->addChild(std::move(caption));
      line->addChild(ui::label({.text = std::move(value),
                                .fontSize = Tokens::typeBody.size * s,
                                .fontWeight = static_cast<FontWeight>(Style::glassWeight(600)),
                                .color = colorSpecFromRole(ColorRole::Label1),
                                .maxLines = 1,
                                .textAlign = TextAlign::End,
                                .ellipsize = TextEllipsize::Middle,
                                .flexGrow = 1.0F}));
      return line;
    };
    const ServerView& view = *m_server;
    const bool read = view.state == Inspection::Done;
    auto column = ui::column({.align = FlexAlign::Stretch, .gap = 0.0F, .paddingV = Tokens::spaceP4 * s});
    column->addChild(row(i18n::tr("control-center.sign-in.server-view-name"), read ? serverName() : std::string{}));
    column->addChild(row(i18n::tr("control-center.sign-in.server-view-signed-by"),
                         read ? view.anchor->subjectCn : std::string{}));
    column->addChild(row(i18n::tr("control-center.sign-in.server-view-valid-until"),
                         read ? monthYear(view.anchor->notAfter) : std::string{}));

    std::string fingerprint;
    for (const char ch : view.chain.anchorSha256) {
      if (!fingerprint.empty() && fingerprint.size() % 3 == 2) {
        fingerprint += ' ';
      }
      fingerprint += static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    auto print = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .paddingV = Tokens::spaceP4 * s});
    print->addChild(text("SHA-256", Tokens::typeBody, s, ColorRole::Label2));
    print->addChild(ui::label({.text = std::move(fingerprint),
                               .fontSize = Tokens::typeMono.size * s,
                               .fontWeight = static_cast<FontWeight>(Style::glassWeight(Tokens::typeMono.weight)),
                               .fontFamily = std::string(Tokens::fontMono),
                               .color = colorSpecFromRole(ColorRole::Label1),
                               .maxLines = 6}));
    column->addChild(std::move(print));
    return column;
  }

  std::unique_ptr<Flex> EnterpriseSignIn::build(const Look& look) {
    releaseControls();
    syncServerView();
    const float s = look.scale;
    auto column = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s, .fillWidth = true});

    if (passwordAllowed() && certificateAllowed()) {
      column->addChild(ui::row(
          {.align = FlexAlign::Center},
          ui::segmented({
              .options =
                  std::vector<ui::SegmentedOption>{
                      ui::SegmentedOption{.label = i18n::tr("control-center.sign-in.mode-password"), .glyph = "key"},
                      ui::SegmentedOption{.label = i18n::tr("control-center.sign-in.mode-certificate"),
                                          .glyph = "certificate"},
                  },
              .selectedIndex = m_mode == Mode::Password ? 0U : 1U,
              .scale = s,
              .surfaceOpacity = look.surfaceOpacity,
              .onChange =
                  [this](std::size_t index) {
                    m_mode = index == 0 ? Mode::Password : Mode::Certificate;
                    m_dismissed = failure();
                    notifyChanged();
                  },
          })
      ));
    }

    if (const auto reported = failure(); reported.has_value()) {
      FailureNote note = describeFailure(*reported, certificateAllowed());
      const bool serverChain = reported->kind == JoinFailureKind::UntrustedServer && m_server.has_value();
      if (serverChain && !serverTrustable()) {
        std::erase(note.actions, Action::TrustServer);
        if (m_server->state != Inspection::Reading) {
          note.titleKey = "control-center.sign-in.failure.untrusted-server-fixed-title";
          note.bodyKey = "control-center.sign-in.failure.untrusted-server-fixed-body";
        }
      }
      auto card = ui::row({.align = FlexAlign::Start,
                           .gap = Tokens::spaceP12 * s,
                           .padding = Tokens::spaceP12 * s,
                           .fill = colorSpecFromRole(ColorRole::Danger, Tokens::componentListDangerWash),
                           .radius = Style::scaledRadius(Tokens::componentListCardRadius, s)});
      card->addChild(symbol(serverChain ? "shield-question" : "alert-triangle", Tokens::sizeSymbolL * s,
                            ColorRole::DangerText));
      auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s, .flexGrow = 1.0F});
      words->addChild(ui::label({.text = i18n::tr(std::string(note.titleKey)),
                                 .fontSize = Tokens::typeHeadline.size * s,
                                 .fontWeight = static_cast<FontWeight>(Style::glassWeight(Tokens::typeHeadline.weight)),
                                 .color = colorSpecFromRole(ColorRole::Label1),
                                 .maxLines = 2}));
      words->addChild(ui::label({.text = i18n::tr(std::string(note.bodyKey)),
                                 .fontSize = Tokens::typeFootnote.size * s,
                                 .color = colorSpecFromRole(ColorRole::Label2),
                                 .maxLines = 4}));
      if (serverChain && (m_server->state == Inspection::Reading || serverTrustable())) {
        words->addChild(buildServerView(s));
      }
      card->addChild(std::move(words));
      column->addChild(std::move(card));
      if (!note.actions.empty()) {
        auto actions = ui::row({.align = FlexAlign::Stretch, .gap = Tokens::componentButtonGap * s, .fillWidth = true});
        for (std::size_t i = 0; i < note.actions.size(); ++i) {
          const Action action = note.actions[i];
          actions->addChild(pill(nullptr, i18n::tr(std::string(actionLabelKey(action))),
                                 i == 0 ? ButtonVariant::Primary : ButtonVariant::Default, s, true,
                                 [this, action] { runAction(action); }, 1.0F));
        }
        column->addChild(std::move(actions));
      }
    }

    if (m_mode == Mode::Certificate) {
      auto file = ui::row({.align = FlexAlign::Center,
                           .gap = Tokens::spaceP12 * s,
                           .paddingV = Tokens::spaceP8 * s,
                           .paddingH = Tokens::componentFieldInset * s,
                           .fill = colorSpecFromRole(ColorRole::Fill2, look.surfaceOpacity),
                           .radius = Style::scaledRadius(Tokens::componentFieldCaptionedRadius, s),
                           .minHeight = Tokens::componentFieldCaptionedHeight * s});
      file->addChild(symbol("certificate", Tokens::sizeSymbolL * s, ColorRole::Label2));
      auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
      const bool chosen = !m_clientPath.empty();
      words->addChild(text(chosen ? fileName(m_clientPath) : i18n::tr("control-center.sign-in.file-none"),
                           Tokens::typeBody, s, chosen ? ColorRole::Label1 : ColorRole::Label2, 600));
      if (chosen) {
        const std::string subtitleText = fileSubtitle();
        auto line = text(subtitleText, Tokens::typeFootnote, s, ColorRole::Label2, 0, &m_fileSubtitle);
        line->setVisible(!subtitleText.empty());
        words->addChild(std::move(line));
      }
      file->addChild(std::move(words));
      file->addChild(ui::button({
          .text = i18n::tr(chosen ? "control-center.sign-in.file-change" : "control-center.sign-in.file-choose"),
          .fontSize = Tokens::typeBody.size * s,
          .controlHeight = Tokens::componentButtonHeightS * s,
          .variant = ButtonVariant::Default,
          .paddingH = Tokens::componentButtonInsetS * s,
          .radius = Style::scaledRadius(Tokens::componentButtonRadius, s),
          .onClick = [this] { chooseFile(FileKind::Client); },
      }));
      column->addChild(std::move(file));

      column->addChild(captioned(
          &m_keyPasswordInput, i18n::tr(keyPasswordWrong() ? "control-center.sign-in.wrong-certificate-password"
                                                           : "control-center.sign-in.certificate-password"),
          true, m_keyPassword, look,
          [this](const std::string& value) {
            util::secureWipe(m_keyPassword);
            m_keyPassword = value;
            if (!m_clientPath.empty()) {
              m_inspectTimer.start(kInspectDelay, [this] {
                startInspection();
                applyInspection();
              });
            }
            refreshJoinButton();
          },
          [this](const std::string&) { join(); }
      ));
      m_keyPasswordInput->setInvalid(keyPasswordWrong());
    }

    column->addChild(captioned(
        &m_identityInput,
        i18n::tr(m_identityFromCertificate ? "control-center.sign-in.user-name-from-certificate"
                                           : "control-center.sign-in.user-name"),
        false, m_identity, look,
        [this](const std::string& value) {
          if (m_applying) {
            return;
          }
          m_identity = value;
          m_identityFromCertificate = false;
          refreshJoinButton();
        },
        m_mode == Mode::Certificate ? std::function<void(const std::string&)>([this](const std::string&) { join(); })
                                    : nullptr
    ));
    if (m_mode == Mode::Password) {
      column->addChild(captioned(
          &m_passwordInput, i18n::tr("control-center.sign-in.password"), true, m_password, look,
          [this](const std::string& value) {
            util::secureWipe(m_password);
            m_password = value;
            refreshJoinButton();
          },
          [this](const std::string&) { join(); }
      ));
    }

    auto options = ui::column({.align = FlexAlign::Stretch,
                               .paddingV = Tokens::componentListCardPadding * s,
                               .paddingH = Tokens::componentListRowInset * s,
                               .fill = colorSpecFromRole(ColorRole::GlassCard, look.surfaceOpacity),
                               .radius = Style::scaledRadius(Tokens::componentListCardRadius, s),
                               .border = colorSpecFromRole(ColorRole::GlassCardEdge, look.surfaceOpacity),
                               .borderWidth = 0.5F * s});
    auto header = ui::row({.align = FlexAlign::Center,
                           .gap = Tokens::spaceP8 * s,
                           .minHeight = Tokens::componentFieldHeight * s,
                           .onClick =
                               [this] {
                                 m_optionsOpen = !m_optionsOpen;
                                 notifyChanged();
                               }});
    auto headerText = text(i18n::tr("control-center.sign-in.options"), Tokens::typeBody, s, ColorRole::Label1, 600);
    headerText->setFlexGrow(1.0F);
    header->addChild(std::move(headerText));
    header->addChild(symbol(m_optionsOpen ? "chevron-down" : "chevron-right", Tokens::sizeSymbol * s, ColorRole::Label2));
    options->addChild(std::move(header));

    if (m_optionsOpen) {
      const float pickerHeight = Tokens::componentFieldHeight * s;
      if (m_mode == Mode::Password) {
        options->addChild(hairline());
        options->addChild(optionRow(
            i18n::tr("control-center.sign-in.method"),
            ui::select({
                .options = std::vector<std::string>{"PEAP", "TTLS"},
                .selectedIndex = m_eap == EapMethod::Peap ? 0U : 1U,
                .fontSize = Tokens::typeBody.size * s,
                .controlHeight = pickerHeight,
                .surfaceOpacity = look.surfaceOpacity,
                .onSelectionChanged =
                    [this](std::size_t index, std::string_view) {
                      m_eap = index == 0 ? EapMethod::Peap : EapMethod::Ttls;
                      if (!network_enterprise::phase2Supported(m_eap, m_phase2)) {
                        m_phase2 = Phase2Auth::MsChapV2;
                      }
                      notifyChanged();
                    },
            }),
            s
        ));
        options->addChild(hairline());
        std::vector<std::string> inner;
        std::vector<Phase2Auth> innerAuth;
        for (const Phase2Auth auth : kPhase2Order) {
          if (network_enterprise::phase2Supported(m_eap, auth)) {
            inner.emplace_back(phase2Label(auth));
            innerAuth.push_back(auth);
          }
        }
        std::size_t innerIndex = 0;
        for (std::size_t i = 0; i < innerAuth.size(); ++i) {
          if (innerAuth[i] == m_phase2) {
            innerIndex = i;
          }
        }
        const bool innerChoice = innerAuth.size() > 1;
        options->addChild(optionRow(
            i18n::tr("control-center.sign-in.inner"),
            ui::select({
                .options = std::move(inner),
                .selectedIndex = innerIndex,
                .fontSize = Tokens::typeBody.size * s,
                .controlHeight = pickerHeight,
                .enabled = innerChoice,
                .surfaceOpacity = look.surfaceOpacity,
                .onSelectionChanged =
                    [this, innerAuth](std::size_t index, std::string_view) {
                      if (index < innerAuth.size()) {
                        m_phase2 = innerAuth[index];
                      }
                    },
            }),
            s
        ));
        options->addChild(hairline());
      } else {
        options->addChild(hairline());
      }

      std::vector<std::string> serverOptions{i18n::tr("control-center.sign-in.system-store")};
      if (!m_caPath.empty()) {
        serverOptions.push_back(fileName(m_caPath));
      } else if (!m_trustedServer.empty()) {
        serverOptions.push_back(m_trustedName);
      }
      options->addChild(optionRow(
          i18n::tr("control-center.sign-in.server-certificate"),
          ui::select({
              .options = std::move(serverOptions),
              .selectedIndex = m_caPath.empty() && m_trustedServer.empty() ? 0U : 1U,
              .fontSize = Tokens::typeBody.size * s,
              .controlHeight = pickerHeight,
              .actions = {i18n::tr("control-center.sign-in.choose-file")},
              .onAction = [this](std::size_t) { chooseFile(FileKind::Server); },
              .surfaceOpacity = look.surfaceOpacity,
              .onSelectionChanged =
                  [this](std::size_t index, std::string_view) {
                    if (index == 0 && (!m_caPath.empty() || !m_trustedServer.empty())) {
                      m_caPath.clear();
                      m_trustedServer.clear();
                      m_trustedName.clear();
                      notifyChanged();
                    }
                  },
          }),
          s
      ));
      options->addChild(hairline());
      // What Join uses while the field is empty.
      const std::string fromName = network_enterprise::serverDomainOf(m_identity);
      options->addChild(optionRow(
          i18n::tr("control-center.sign-in.server-name"),
          optionInput(m_domain, fromName.empty() ? i18n::tr("control-center.sign-in.server-name-placeholder") : fromName, look,
                      [this](const std::string& value) { m_domain = value; }),
          s
      ));
      if (m_asksServerName) {
        options->addChild(ui::label({
            .text = i18n::tr("control-center.sign-in.server-name-needed"),
            .fontSize = Tokens::typeCaption.size * s,
            .color = colorSpecFromRole(ColorRole::DangerText),
            .maxLines = 3,
        }));
      }
      if (m_mode == Mode::Password) {
        options->addChild(hairline());
        options->addChild(optionRow(
            i18n::tr("control-center.sign-in.anonymous"),
            optionInput(m_anonymous, i18n::tr("control-center.sign-in.optional"), look,
                        [this](const std::string& value) { m_anonymous = value; }),
            s
        ));
      }
    }
    column->addChild(std::move(options));

    auto actions = ui::row({.align = FlexAlign::Center,
                            .justify = FlexJustify::End,
                            .gap = Tokens::componentButtonGap * s,
                            .fillWidth = true});
    actions->addChild(pill(nullptr, i18n::tr("common.actions.cancel"), ButtonVariant::Default, s, true, [this] {
      if (m_host.cancel) {
        m_host.cancel();
      }
    }));
    actions->addChild(pill(&m_joinButton,
                           i18n::tr(m_joining ? "control-center.sign-in.joining" : "control-center.network.join"),
                           ButtonVariant::Primary, s, canJoin(), [this] { join(); }));
    column->addChild(std::move(actions));

    m_builtKey = structureKey();
    return column;
  }

} // namespace network_sign_in
