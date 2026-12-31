#pragma once

#include "core/timer_manager.h"
#include "dbus/network/vpn_read.h"
#include "dbus/network/vpn_setup.h"
#include "shell/network/qr_scan.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

class INetworkService;

namespace settings {

  // What the VPN pages show: adding one step by step, and the saved VPN whose own page is open. Holds a draft's keys
  // and passwords only while its page is open.
  class VpnPage {
  public:
    // m_detail of the pages; a VPN's own page is kVpnDetail, its name, a tab and its path.
    static constexpr std::string_view kAddDetail = "vpn-add";
    static constexpr std::string_view kVpnDetail = "vpn:";

    enum class Stage : std::uint8_t { Choose, Reading, Scanning, ByHand, Review, Checking, Failed };
    enum class ScanState : std::uint8_t { Looking, NoCamera, NoCode, NotAVpn, Failed };

    struct FoundFile {
      std::filesystem::path path;
      VpnKind kind = VpnKind::WireGuard;
      std::int64_t modified = 0; // Unix seconds
    };

    struct ByHand {
      std::string privateKey;
      std::string publicKey; // This computer's
      std::string address;
      std::string server;
      std::string serverKey;
      std::string dns;
      bool everything = true;
    };

    // The camera's newest picture, for the view that shows it.
    struct CameraFeed {
      std::optional<qr_scan::Frame> frame;
      std::function<void()> changed;
      const void* view = nullptr; // Whose `changed` it is: a rebuilt page makes its new view first.
    };

    struct Host {
      std::function<INetworkService*()> network;
      std::function<void()> changed;
      // Leaves the page that adds or shows a VPN.
      std::function<void()> back;
      // A frame of the camera is ready to be drawn.
      std::function<void()> frameReady;
    };

    explicit VpnPage(Host host);
    ~VpnPage();
    VpnPage(const VpnPage&) = delete;
    VpnPage& operator=(const VpnPage&) = delete;

    // Called at each build with the page that is open; a page that is left is forgotten.
    void show(const std::string& detail);
    // Another page shows. A draft stays, so that joining another network and coming back can check it again.
    void hide();
    // Builds the page again after a change to the draft.
    void refresh() { changed(); }
    // The user types here, so news from the network must not build the page again.
    [[nodiscard]] bool holdsTyping() const;

    [[nodiscard]] Stage stage() const { return m_stage; }
    void readFile(const std::filesystem::path& path);
    void readText(std::string_view text);
    void chooseFile();
    void scanWithCamera();
    void scanPicture();
    void setUpByHand();
    void toStart();
    [[nodiscard]] const std::optional<vpn_read::Problem>& problem() const { return m_problem; }
    // Files in Downloads that hold a VPN, newest first.
    [[nodiscard]] const std::vector<FoundFile>& found() const { return m_found; }
    [[nodiscard]] const std::string& sourceName() const { return m_sourceName; }
    [[nodiscard]] ScanState scanState() const { return m_scanState; }
    [[nodiscard]] const std::shared_ptr<CameraFeed>& feed() const { return m_feed; }
    [[nodiscard]] ByHand& byHand() { return m_byHand; }
    void reviewByHand();

    [[nodiscard]] VpnDraft& draft() { return m_draft; }
    // This computer's public key; empty for OpenVPN.
    [[nodiscard]] std::string publicKey() const;
    [[nodiscard]] bool readyToCheck() const;
    void check();
    void backToReview();
    void addAnyway();
    [[nodiscard]] VpnCheckStep step() const { return m_step; }
    [[nodiscard]] const VpnCheckFailure& failure() const { return m_failure; }
    [[nodiscard]] bool saveFailed() const { return m_saveFailed; }

    // Of the VPN whose page is open, once read.
    [[nodiscard]] const std::optional<VpnDetails>& details() const { return m_details; }
    // The connected VPN's, for the card on the page itself; read once per connection, and empty until then.
    [[nodiscard]] const std::optional<VpnDetails>& connected(const std::string& path);
    void change(const VpnChange& change);
    void remove();
    // Its networks and sign-in come from a new file; its name and its rule to turn on by itself stay. The old one goes
    // once the new one is saved.
    void replaceFile(const std::function<void(std::string)>& openDetail);
    [[nodiscard]] bool editingSignIn() const { return m_editingSignIn; }
    void editSignIn(bool on);
    [[nodiscard]] bool changeFailed() const { return m_changeFailed; }
    // The VPN was added here, and its rule to turn on by itself could not be saved.
    [[nodiscard]] bool ruleNotSaved() const { return m_details.has_value() && m_unsavedRules.contains(m_details->uuid); }

    // Null without NetworkManager.
    [[nodiscard]] VpnSetup* setup() const;

  private:
    void changed();
    void setStage(Stage stage);
    void leaveAdd();
    void dropDraft();
    void findFiles();
    void take(std::expected<VpnDraft, vpn_read::Problem> read);
    void onScanned(qr_scan::Result&& result);
    void readDetails();
    void review(VpnDraft draft);
    void finish();
    void keepUnsavedRule(const std::string& uuid);
    [[nodiscard]] std::function<void(std::expected<VpnDraft, vpn_read::Problem>)> reader();

    Host m_host;
    std::string m_detail;
    bool m_firstShow = true;
    Stage m_stage = Stage::Choose;
    std::optional<vpn_read::Problem> m_problem;
    std::vector<FoundFile> m_found;
    std::string m_sourceName;
    std::uint64_t m_read = 0; // Reads that a later step overtook are dropped.
    qr_scan::Scanner m_scanner;
    ScanState m_scanState = ScanState::Looking;
    std::shared_ptr<CameraFeed> m_feed = std::make_shared<CameraFeed>();
    ByHand m_byHand;
    VpnDraft m_draft;
    bool m_haveDraft = false;
    VpnCheckStep m_step = VpnCheckStep::FindingServer;
    VpnCheckFailure m_failure;
    bool m_saveFailed = false;
    bool m_saving = false; // Without a check. The page can be left meanwhile.

    std::string m_path; // The VPN whose page is open.
    std::optional<VpnDetails> m_details;
    std::string m_connectedPath;
    std::optional<VpnDetails> m_connected;
    bool m_editingSignIn = false;
    bool m_changeFailed = false;
    std::set<std::string> m_unsavedRules; // uuids
    // The VPN that the one being added takes the place of.
    struct Replacing {
      std::string path;
      std::string name;
      VpnTurnOn turnOn = VpnTurnOn::Never;
    };
    std::optional<Replacing> m_replacing;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace settings
