#include "shell/settings/vpn_page.h"

#include "core/blocking_pool.h"
#include "core/sys/secure_wipe.h"
#include "dbus/network/inetwork_service.h"
#include "dbus/network/openvpn_import.h"
#include "i18n/i18n.h"
#include "ui/dialogs/file_dialog.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <glib.h>
#include <sodium.h>
#include <system_error>
#include <utility>

namespace settings {
  namespace {

    constexpr std::size_t kMostFound = 3;
    constexpr std::uintmax_t kMaxFoundBytes = 256UZ << 10U;
    constexpr auto kFoundMaxAge = std::chrono::days(30);

    std::filesystem::path downloads() {
      const char* directory = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
      return directory != nullptr ? directory : std::filesystem::path(g_get_home_dir()) / "Downloads";
    }

    std::string base64(const std::array<unsigned char, 32>& bytes) {
      std::array<char, sodium_base64_ENCODED_LEN(32, sodium_base64_VARIANT_ORIGINAL)> text{};
      sodium_bin2base64(text.data(), text.size(), bytes.data(), bytes.size(), sodium_base64_VARIANT_ORIGINAL);
      return text.data();
    }

    std::string publicKeyOf(const std::string& privateKey) {
      std::array<unsigned char, crypto_scalarmult_SCALARBYTES> secret{};
      std::array<unsigned char, crypto_scalarmult_BYTES> open{};
      std::size_t length = 0;
      const bool ok = sodium_base642bin(
                          secret.data(), secret.size(), privateKey.data(), privateKey.size(), nullptr, &length, nullptr,
                          sodium_base64_VARIANT_ORIGINAL
                      ) == 0
          && length == secret.size()
          && crypto_scalarmult_base(open.data(), secret.data()) == 0;
      util::secureWipe(secret.data(), secret.size());
      return ok ? base64(open) : std::string{};
    }

    std::string newPrivateKey() {
      std::array<unsigned char, crypto_scalarmult_SCALARBYTES> secret{};
      randombytes_buf(secret.data(), secret.size());
      // The clamping of Curve25519, as "wg genkey" stores it.
      secret[0] &= 248U;
      secret[31] = static_cast<unsigned char>((secret[31] & 127U) | 64U);
      std::string text = base64(secret);
      util::secureWipe(secret.data(), secret.size());
      return text;
    }

    std::vector<VpnPage::FoundFile> vpnFilesIn(const std::filesystem::path& directory) {
      std::vector<VpnPage::FoundFile> files;
      std::error_code error;
      const auto now = std::filesystem::file_time_type::clock::now();
      for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
        std::error_code entryError;
        const std::string ending = it->path().extension().string();
        if ((ending != ".conf" && ending != ".ovpn")
            || !it->is_regular_file(entryError)
            || it->file_size(entryError) > kMaxFoundBytes
            || entryError) {
          continue;
        }
        const auto modified = it->last_write_time(entryError);
        if (entryError || now - modified > kFoundMaxAge) {
          continue;
        }
        std::ifstream in(it->path(), std::ios::binary);
        std::string text(std::istreambuf_iterator<char>(in), {});
        const bool wireguard = wireguard_config::looksLikeWireguard(text);
        if (wireguard || openvpn_config::looksLikeOpenVpn(text)) {
          files.push_back({
              .path = it->path(),
              .kind = wireguard ? VpnKind::WireGuard : VpnKind::OpenVpn,
              .modified = std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::file_clock::to_sys(modified).time_since_epoch()
              )
                              .count(),
          });
        }
        util::secureWipe(text);
      }
      std::ranges::sort(files, std::ranges::greater{}, &VpnPage::FoundFile::modified);
      if (files.size() > kMostFound) {
        files.resize(kMostFound);
      }
      return files;
    }

    void wipe(VpnDraft& draft) {
      if (auto* wireguard = std::get_if<wireguard_config::Config>(&draft.config)) {
        util::secureWipe(wireguard->privateKey);
        for (auto& peer : wireguard->peers) {
          util::secureWipe(peer.presharedKey);
        }
      } else {
        auto& openvpn = std::get<OpenVpnDraft>(draft.config);
        util::secureWipe(openvpn.password);
        for (auto& [key, value] : openvpn.profile.secrets) {
          util::secureWipe(value);
        }
      }
      draft = {};
    }

  } // namespace

  VpnPage::VpnPage(Host host) : m_host(std::move(host)) {}

  VpnPage::~VpnPage() {
    if (VpnSetup* vpn = setup(); vpn != nullptr && m_stage == Stage::Checking) {
      vpn->cancelCheck();
    }
    dropDraft();
    util::secureWipe(m_byHand.privateKey);
  }

  VpnSetup* VpnPage::setup() const {
    INetworkService* network = m_host.network();
    return network != nullptr ? network->vpnSetup() : nullptr;
  }

  void VpnPage::show(const std::string& detail) {
    if (detail == m_detail && !m_firstShow) {
      return;
    }
    m_firstShow = false;
    const bool wasAdding = m_detail != detail && (m_detail == kAddDetail || m_stage != Stage::Choose);
    m_detail = detail;
    const bool adding = detail == kAddDetail;
    if (wasAdding && !adding) {
      leaveAdd();
    }
    std::string path;
    if (detail.starts_with(kVpnDetail)) {
      path = detail.substr(std::min(detail.find('\t'), detail.size() - 1) + 1);
    }
    if (path != m_path) {
      m_path = std::move(path);
      m_details.reset();
      m_editingSignIn = false;
      m_changeFailed = false;
      if (!m_path.empty()) {
        readDetails();
      }
    }
    if (m_path.empty() && m_stage == Stage::Choose) {
      findFiles();
    }
  }

  void VpnPage::hide() {
    m_firstShow = true;
    m_connectedPath.clear();
    if (m_stage == Stage::Scanning) {
      m_scanner.stop();
      m_feed->frame.reset();
      m_stage = Stage::Choose;
    }
  }

  bool VpnPage::holdsTyping() const {
    return m_stage == Stage::Review || m_stage == Stage::ByHand || m_editingSignIn;
  }

  void VpnPage::changed() {
    // A proxy's page draws none of this, and may hold what the user types.
    if (m_detail.empty() || m_detail == kAddDetail || m_detail.starts_with(kVpnDetail)) {
      m_host.changed();
    }
  }

  void VpnPage::setStage(Stage stage) {
    if (m_stage == Stage::Scanning && stage != Stage::Scanning) {
      m_scanner.stop();
      m_feed->frame.reset();
    }
    m_stage = stage;
    changed();
  }

  void VpnPage::leaveAdd() {
    ++m_read;
    if (VpnSetup* vpn = setup(); vpn != nullptr && m_stage == Stage::Checking) {
      vpn->cancelCheck();
    }
    m_scanner.stop();
    m_feed->frame.reset();
    dropDraft();
    util::secureWipe(m_byHand.privateKey);
    m_byHand = {};
    m_problem.reset();
    m_sourceName.clear();
    m_replacing.reset();
    m_stage = Stage::Choose;
  }

  void VpnPage::dropDraft() {
    if (std::exchange(m_haveDraft, false)) {
      // A VPN that is being saved needs its certificates; addAnyway removes them when that fails.
      if (!std::exchange(m_saving, false)) {
        vpn_read::discard(m_draft);
      }
      wipe(m_draft);
    }
  }

  void VpnPage::toStart() {
    auto replacing = m_replacing;
    leaveAdd();
    m_replacing = std::move(replacing);
    findFiles();
    changed();
  }

  void VpnPage::findFiles() {
    const auto folder = downloads();
    BlockingPool::instance().run<std::vector<FoundFile>>(
        folder, m_alive, [directory = folder] { return vpnFilesIn(directory); },
        [this](std::vector<FoundFile> files) {
          const bool same = std::ranges::equal(files, m_found, {}, &FoundFile::path, &FoundFile::path);
          m_found = std::move(files);
          if (!same) {
            changed();
          }
        }
    );
  }

  std::function<void(std::expected<VpnDraft, vpn_read::Problem>)> VpnPage::reader() {
    dropDraft();
    m_problem.reset();
    setStage(Stage::Reading);
    return [this, alive = std::weak_ptr<int>(m_alive),
            read = ++m_read](std::expected<VpnDraft, vpn_read::Problem> result) {
      if (!alive.expired() && read == m_read) {
        take(std::move(result));
      } else if (result.has_value()) {
        vpn_read::discard(*result);
      }
    };
  }

  void VpnPage::take(std::expected<VpnDraft, vpn_read::Problem> read) {
    if (!read.has_value()) {
      m_problem = std::move(read.error());
      setStage(Stage::Choose);
      return;
    }
    review(std::move(*read));
  }

  void VpnPage::review(VpnDraft draft) {
    m_draft = std::move(draft);
    m_haveDraft = true;
    if (m_replacing.has_value()) {
      m_draft.name = m_replacing->name;
      m_draft.turnOn = m_replacing->turnOn;
    }
    m_saveFailed = false;
    setStage(Stage::Review);
  }

  void VpnPage::readFile(const std::filesystem::path& path) {
    m_sourceName = path.filename().string();
    vpn_read::fromFile(path, reader());
  }

  void VpnPage::readText(std::string_view text) {
    m_sourceName.clear();
    vpn_read::fromText(text, {}, {}, reader());
  }

  void VpnPage::chooseFile() {
    FileDialogOptions options;
    options.mode = FileDialogMode::Open;
    options.title = i18n::tr("settings.vpn.choose-title");
    options.extensions = {".conf", ".ovpn", ".txt"};
    (void)FileDialog::open(
        std::move(options),
        [this, alive = std::weak_ptr<int>(m_alive)](std::optional<std::filesystem::path> picked) {
          if (!alive.expired() && picked.has_value()) {
            readFile(*picked);
          }
        }
    );
  }

  void VpnPage::scanWithCamera() {
    m_problem.reset();
    m_scanState = ScanState::Looking;
    setStage(Stage::Scanning);
    m_scanner.startCamera(
        [this](qr_scan::Frame&& frame) {
          m_feed->frame = std::move(frame);
          if (m_feed->changed) {
            m_feed->changed();
            m_host.frameReady();
          }
        },
        [this](qr_scan::Result&& result) { onScanned(std::move(result)); }
    );
  }

  void VpnPage::scanPicture() {
    FileDialogOptions options;
    options.mode = FileDialogMode::Open;
    options.title = i18n::tr("settings.vpn.picture-title");
    options.extensions = {".png", ".jpg", ".jpeg", ".webp"};
    (void)FileDialog::open(
        std::move(options),
        [this, alive = std::weak_ptr<int>(m_alive)](std::optional<std::filesystem::path> picked) {
          if (alive.expired() || !picked.has_value() || m_stage != Stage::Scanning) {
            return;
          }
          m_feed->frame.reset();
          m_scanState = ScanState::Looking;
          m_scanner.scanImage(picked->string(), [this](qr_scan::Result&& result) { onScanned(std::move(result)); });
          changed();
        }
    );
  }

  void VpnPage::onScanned(qr_scan::Result&& result) {
    std::string text;
    switch (result.kind) {
    case qr_scan::Result::Kind::Found:
      if (result.payload.kind == qr_scan::Payload::Kind::Text) {
        text = result.payload.text;
      }
      m_scanState = ScanState::NotAVpn;
      break;
    case qr_scan::Result::Kind::NotFound:
      m_scanState = ScanState::NoCode;
      break;
    case qr_scan::Result::Kind::NoCamera:
      m_scanState = ScanState::NoCamera;
      break;
    case qr_scan::Result::Kind::Failed:
      m_scanState = ScanState::Failed;
      break;
    }
    result.wipe();
    if (wireguard_config::looksLikeWireguard(text) || openvpn_config::looksLikeOpenVpn(text)) {
      readText(text);
    } else {
      changed();
    }
    util::secureWipe(text);
  }

  void VpnPage::setUpByHand() {
    m_problem.reset();
    m_byHand = {.privateKey = newPrivateKey()};
    m_byHand.publicKey = publicKeyOf(m_byHand.privateKey);
    setStage(Stage::ByHand);
  }

  void VpnPage::reviewByHand() {
    std::string text = "[Interface]\nPrivateKey = " + m_byHand.privateKey + "\nAddress = " + m_byHand.address + "\n";
    if (!m_byHand.dns.empty()) {
      text += "DNS = " + m_byHand.dns + "\n";
    }
    // The usual home of a VPN server that carries only its own network.
    const std::string own = m_byHand.address.contains(':') ? "fd00::/8" : "10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16";
    text += "[Peer]\nPublicKey = " + m_byHand.serverKey + "\nEndpoint = " + m_byHand.server + "\nAllowedIPs = "
        + (m_byHand.everything ? std::string("0.0.0.0/0, ::/0") : own) + "\nPersistentKeepalive = 25\n";
    auto config = wireguard_config::parse(text);
    util::secureWipe(text);
    if (!config.has_value()) {
      m_problem = vpn_read::Problem{.kind = vpn_read::Problem::Kind::Wireguard, .wireguard = config.error()};
      m_problem->wireguard.line = 0;
      changed();
      return;
    }
    m_sourceName.clear();
    dropDraft();
    m_problem.reset();
    review(vpn_read::fromWireguard(std::move(*config), {}));
  }

  std::string VpnPage::publicKey() const {
    const auto* config = std::get_if<wireguard_config::Config>(&m_draft.config);
    return config != nullptr ? publicKeyOf(config->privateKey) : std::string{};
  }

  bool VpnPage::readyToCheck() const {
    if (m_draft.name.find_first_not_of(' ') == std::string::npos) {
      return false;
    }
    // Without a password it is asked at each connect.
    const auto* openvpn = std::get_if<OpenVpnDraft>(&m_draft.config);
    return openvpn == nullptr || !openvpn->asksSignIn || !openvpn->userName.empty();
  }

  void VpnPage::check() {
    VpnSetup* vpn = setup();
    if (vpn == nullptr || m_saving || !readyToCheck()) {
      return;
    }
    m_saveFailed = false;
    m_step = VpnCheckStep::FindingServer;
    setStage(Stage::Checking);
    const std::weak_ptr<int> alive = m_alive;
    vpn->checkAndAdd(
        m_draft,
        {
            .step =
                [this, alive](VpnCheckStep step) {
                  if (alive.expired() || m_stage != Stage::Checking) {
                    return;
                  }
                  m_step = step;
                  if (step == VpnCheckStep::Connected) {
                    finish();
                  } else {
                    changed();
                  }
                },
            .failed =
                [this, alive](VpnCheckFailure failure) {
                  if (!alive.expired() && m_stage == Stage::Checking) {
                    m_failure = failure;
                    setStage(Stage::Failed);
                  }
                },
            .ruleNotSaved =
                [this, alive, uuid = m_draft.uuid] {
                  if (!alive.expired()) {
                    keepUnsavedRule(uuid);
                  }
                },
        }
    );
  }

  void VpnPage::backToReview() {
    if (m_saving) {
      return;
    }
    if (m_stage == Stage::Checking) {
      if (VpnSetup* vpn = setup(); vpn != nullptr) {
        vpn->cancelCheck();
      }
    }
    setStage(Stage::Review);
  }

  void VpnPage::addAnyway() {
    VpnSetup* vpn = setup();
    if (vpn == nullptr || m_saving) {
      return;
    }
    m_saving = true;
    const std::string replaced = m_replacing.has_value() ? m_replacing->path : std::string{};
    vpn->addUnchecked(
        m_draft, [this, vpn, replaced, uuid = m_draft.uuid, alive = std::weak_ptr<int>(m_alive)](bool success) {
          const bool here = !alive.expired() && m_haveDraft && m_draft.uuid == uuid;
          if (here) {
            m_saving = false;
          }
          if (here && success) {
            finish();
          } else if (here) {
            m_saveFailed = true;
            changed();
          } else if (!success) {
            openvpn_import::removeStored(uuid);
          } else if (!replaced.empty()) {
            vpn->remove(replaced, {});
          }
        },
        [this, uuid = m_draft.uuid, alive = std::weak_ptr<int>(m_alive)] {
          if (!alive.expired()) {
            keepUnsavedRule(uuid);
          }
        }
    );
  }

  void VpnPage::keepUnsavedRule(const std::string& uuid) {
    m_unsavedRules.insert(uuid);
    // An open page can be this VPN's, read while the rule was still being written.
    if (!m_path.empty()) {
      readDetails();
    }
  }

  void VpnPage::finish() {
    // Saved: its certificates stay.
    if (std::exchange(m_haveDraft, false)) {
      wipe(m_draft);
    }
    const bool replaced = m_replacing.has_value();
    if (VpnSetup* vpn = setup(); vpn != nullptr && replaced) {
      vpn->remove(m_replacing->path, {});
    }
    m_stage = Stage::Choose;
    leaveAdd();
    m_host.back();
    if (replaced) {
      m_host.back(); // Past the page of the VPN that is gone.
    }
    changed();
  }

  const std::optional<VpnDetails>& VpnPage::connected(const std::string& path) {
    if (VpnSetup* vpn = setup(); vpn != nullptr && path != m_connectedPath) {
      m_connectedPath = path;
      m_connected.reset();
      vpn->requestDetails(path, [this, alive = std::weak_ptr<int>(m_alive), path](std::optional<VpnDetails> details) {
        if (!alive.expired() && path == m_connectedPath) {
          m_connected = std::move(details);
          changed();
        }
      });
    }
    return m_connected;
  }

  void VpnPage::readDetails() {
    // A change to one VPN is read again for the page itself too.
    m_connectedPath.clear();
    if (VpnSetup* vpn = setup(); vpn != nullptr) {
      vpn->requestDetails(m_path, [this, alive = std::weak_ptr<int>(m_alive),
                                   path = m_path](std::optional<VpnDetails> details) {
        if (!alive.expired() && path == m_path) {
          m_details = std::move(details);
          changed();
        }
      });
    }
  }

  void VpnPage::change(const VpnChange& change) {
    if (VpnSetup* vpn = setup(); vpn != nullptr) {
      if (change.turnOn.has_value() && m_details.has_value()) {
        m_unsavedRules.erase(m_details->uuid); // a new choice, told of by changeFailed
      }
      vpn->change(m_path, change, [this, alive = std::weak_ptr<int>(m_alive), path = m_path](bool success) {
        if (!alive.expired() && path == m_path) {
          m_changeFailed = !success;
          m_editingSignIn = m_editingSignIn && !success;
          readDetails();
        }
      });
    }
  }

  void VpnPage::remove() {
    if (VpnSetup* vpn = setup(); vpn != nullptr) {
      vpn->remove(m_path, [this, alive = std::weak_ptr<int>(m_alive), path = m_path](bool success) {
        if (alive.expired() || path != m_path) {
          return;
        }
        if (success) {
          m_host.back();
        } else {
          m_changeFailed = true;
        }
        changed();
      });
    }
  }

  void VpnPage::replaceFile(const std::function<void(std::string)>& openDetail) {
    if (!m_details.has_value()) {
      return;
    }
    const Replacing replacing{.path = m_path, .name = m_details->name, .turnOn = m_details->turnOn};
    openDetail(std::string(kAddDetail));
    show(std::string(kAddDetail));
    m_replacing = replacing;
  }

  void VpnPage::editSignIn(bool on) {
    m_editingSignIn = on;
    changed();
  }

} // namespace settings
