#pragma once

#include "core/latest_request.h"
#include "core/timer_manager.h"
#include "dbus/network/enterprise_credentials.h"
#include "dbus/network/network_types.h"
#include "shell/network/enterprise_certificate.h"
#include "shell/network/enterprise_failure.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Button;
class Flex;
class INetworkService;
class Input;
class Label;

namespace network_sign_in {

  enum class Mode : std::uint8_t { Password, Certificate };

  // How the host draws the sheet: its scale, and the opacity of the field and card surfaces under it.
  struct Look {
    float scale = 1.0F;
    float surfaceOpacity = 1.0F;
  };

  struct Host {
    // The sheet's nodes no longer match what build() would draw; the host calls build() again.
    std::function<void()> changed;
    // Cancel was pressed.
    std::function<void()> cancel;
    // The network connected; the host closes the sheet.
    std::function<void()> joined;
  };

  // The 802.1X sign-in sheet of one network, for the Control Center and Settings: password or certificate, the
  // options, the join and the failure with its retry. It owns what was typed; the host owns the page around it.
  class EnterpriseSignIn {
  public:
    EnterpriseSignIn(INetworkService* network, Host host);
    ~EnterpriseSignIn();
    EnterpriseSignIn(const EnterpriseSignIn&) = delete;
    EnterpriseSignIn& operator=(const EnterpriseSignIn&) = delete;

    // True when joining `ap` starts at the sheet: an 802.1X network this backend can sign in to that has no saved
    // profile, or whose saved profile was just refused.
    [[nodiscard]] static bool needsSheet(const INetworkService& network, const AccessPointInfo& ap);

    // What a scanned code already says about the sign-in; each field is optional.
    struct Prefill {
      std::string identity;
      std::string anonymousIdentity;
      std::string method; // PEAP, TTLS or TLS in any case; another name is ignored
    };

    // Opens the sheet for `ap` with an empty form; an earlier form is wiped first.
    void open(const AccessPointInfo& ap);
    // Like open(ap), with the fields of `prefill` filled in. A method the network cannot use is ignored.
    void open(const AccessPointInfo& ap, const Prefill& prefill);
    // Wipes the typed secrets and closes the sheet.
    void close();
    [[nodiscard]] bool isOpen() const noexcept { return !m_ap.ssid.empty(); }
    [[nodiscard]] const std::string& ssid() const noexcept { return m_ap.ssid; }

    [[nodiscard]] std::string subtitle() const;
    // Changes whenever build() would draw a different structure.
    [[nodiscard]] std::string structureKey() const;
    // Follows the join, which ends in joined() or in a failure on the sheet; calls changed() when the drawing is stale.
    void update();

    [[nodiscard]] std::unique_ptr<Flex> build(const Look& look);
    // Drops the pointers into nodes the host freed.
    void releaseControls();
    // The field the sheet wants focused now, once.
    [[nodiscard]] Input* takeFocusTarget();

  private:
    enum class FileKind : std::uint8_t { Client, Server };
    enum class FocusRequest : std::uint8_t { None, Identity, KeyPassword };
    enum class Inspection : std::uint8_t { None, Reading, Done, Unavailable };

    // What the sheet knows about the server certificate a failed join reports.
    struct ServerView {
      ServerChain chain;
      Inspection state = Inspection::Reading;
      std::optional<CertificateSummary> leaf;
      std::optional<CertificateSummary> anchor;
      int pending = 0;
    };

    [[nodiscard]] bool passwordAllowed() const noexcept;
    [[nodiscard]] bool certificateAllowed() const noexcept;
    [[nodiscard]] network_enterprise::EapMethod method() const noexcept;
    [[nodiscard]] network_enterprise::EnterpriseCredentials credentials() const;
    [[nodiscard]] AccessPointInfo currentAccessPoint() const;
    [[nodiscard]] bool canJoin() const;
    [[nodiscard]] std::optional<JoinFailure> failure() const;
    [[nodiscard]] std::string fileSubtitle() const;
    [[nodiscard]] bool keyPasswordWrong() const noexcept;

    void notifyChanged();
    void join();
    void finishJoin(const JoinFailure& failure);
    void runAction(Action action);
    void chooseFile(FileKind kind);
    void startInspection();
    void onInspected(LatestRequest::Ticket ticket, std::optional<CertificateSummary> summary);
    void applyInspection();
    // Reads the server certificates of an UntrustedServer failure that carries a chain; drops the view otherwise.
    void syncServerView();
    void onServerInspected(LatestRequest::Ticket ticket, bool anchor, std::optional<CertificateSummary> summary);
    // The server was read, its top certificate is self-signed and a name to pin it to is known.
    [[nodiscard]] bool serverTrustable() const;
    // The inspected server's name: its first DNS name, else its common name.
    [[nodiscard]] std::string serverName() const;
    [[nodiscard]] std::unique_ptr<Flex> buildServerView(float scale) const;
    void refreshJoinButton();
    void wipe();

    INetworkService* m_network = nullptr;
    Host m_host;
    std::shared_ptr<const void> m_alive;

    AccessPointInfo m_ap;
    Mode m_mode = Mode::Password;
    network_enterprise::EapMethod m_eap = network_enterprise::EapMethod::Peap;
    network_enterprise::Phase2Auth m_phase2 = network_enterprise::Phase2Auth::MsChapV2;
    std::string m_identity;
    std::string m_password;
    std::string m_anonymous;
    std::string m_domain;
    std::string m_caPath;
    std::vector<std::uint8_t> m_trustedServer; // DER the user trusted on this sheet; replaces the system store.
    std::string m_trustedName;                 // The trusted server's name, for the Options select.
    std::string m_clientPath;
    std::string m_keyPassword;
    bool m_identityFromCertificate = false;
    bool m_optionsOpen = false;
    bool m_asksServerName = false; // Join was pressed without one, and the user name does not give it

    Inspection m_inspection = Inspection::None;
    std::optional<CertificateSummary> m_summary;
    LatestRequest m_inspectRequest;
    Timer m_inspectTimer;
    std::optional<ServerView> m_server;
    LatestRequest m_serverRequest;

    bool m_joining = false;
    bool m_sawResolving = false;
    std::optional<JoinFailure> m_localFailure;
    std::optional<JoinFailure> m_dismissed;
    Timer m_joinTimeout;

    FocusRequest m_focusRequest = FocusRequest::None;
    mutable std::string m_builtKey;
    bool m_applying = false;

    Input* m_identityInput = nullptr;
    Input* m_passwordInput = nullptr;
    Input* m_keyPasswordInput = nullptr;
    Button* m_joinButton = nullptr;
    Label* m_fileSubtitle = nullptr;
  };

} // namespace network_sign_in
