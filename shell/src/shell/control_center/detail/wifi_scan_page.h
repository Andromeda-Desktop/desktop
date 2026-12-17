#pragma once

#include "dbus/network/network_types.h"
#include "shell/control_center/detail/detail_page.h"
#include "shell/network/enterprise_sign_in.h"
#include "shell/network/qr_scan.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class INetworkService;

namespace control_center {

  // Join with QR: the camera shows what a Wi-Fi code says (or a picture of one is read); nothing joins until Join is
  // tapped. The camera runs only while the page is active, and the password in the code is wiped when it ends.
  class WifiScanDetailPage final : public DetailPage {
  public:
    using OpenSignIn = std::function<void(const AccessPointInfo&, const network_sign_in::EnterpriseSignIn::Prefill&)>;

    WifiScanDetailPage(INetworkService* network, std::function<void()> back, OpenSignIn openSignIn);

    void setActive(bool active) override;
    void onClose() override;
    [[nodiscard]] std::string headerSubtitle() const override;

  private:
    enum class Phase : std::uint8_t { Scanning, NoCamera, Found, Message };

    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override;
    void sync() override;
    void syncWithRenderer(Renderer& renderer) override;
    void releaseControls() override;

    [[nodiscard]] bool available() const;
    [[nodiscard]] std::string detailLine() const;
    void startCamera();
    void scanPicture(const std::string& path);
    void choosePicture();
    void onFrame(qr_scan::Frame&& frame);
    void onResult(qr_scan::Result&& result);
    void join();
    void forget();

    INetworkService* m_network = nullptr;
    std::function<void()> m_back;
    OpenSignIn m_openSignIn;
    qr_scan::Scanner m_scanner;

    bool m_active = false;
    bool m_started = false;
    Phase m_phase = Phase::Scanning;
    qr_scan::Payload m_payload;
    std::string m_message;
    std::string m_joinError;

    Image* m_image = nullptr;
    std::optional<qr_scan::Frame> m_frame;
    bool m_frameUploaded = false;
    std::shared_ptr<const void> m_alive = std::make_shared<char>();
  };

} // namespace control_center
