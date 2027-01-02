#include "clipboard/clipboard_service.h"

#include "config/config_limits.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/shared_worker.h"
#include "core/sys/secure_wipe.h"
#include "ext-data-control-v1-client-protocol.h"
#include "net/uri.h"
#include "protocols/async_file_writer.h"
#include "render/core/image_encoder.h"
#include "render/core/image_file_loader.h"
#include "security/encrypted_file_store.h"
#include "util/file_utils.h"
#include "util/json_text.h"
#include "wayland/file_transfer.h"
#include "wayland/pipe_io.h"
#include "wayland/primary_selection.h"
#include "wayland/wayland_connection.h"
#include "wlr-data-control-unstable-v1-client-protocol.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <glib.h>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <poll.h>
#include <sodium.h>
#include <stdexcept>
#include <string_view>
#include <unistd.h>
#include <unordered_set>
#include <utility>

namespace {

  constexpr std::size_t kMinHistoryMaxEntries =
      static_cast<std::size_t>(andromeda::config::kClipboardHistoryMinEntries);
  constexpr std::size_t kMaxHistoryMaxEntries =
      static_cast<std::size_t>(andromeda::config::kClipboardHistoryMaxEntries);
  // Sized against the per-entry image limit rather than against text: at 64 MiB,
  // two full-screen screenshots filled the entire budget and evicted every text
  // entry behind them.
  constexpr std::size_t kDefaultMaxHistoryBytes = 256U * 1024U * 1024U;
  // Per-entry limits are split by kind because the two have nothing in common:
  // a 4 MiB text item is pathological, while a full-screen grab of photographic
  // content on a 4K display lands around 20 MiB as ordinary PNG. mutter draws
  // the same distinction (MAX_TEXT_SIZE 4 MiB, MAX_IMAGE_SIZE 200 MiB).
  constexpr std::size_t kMaxTextEntryBytes = 4U * 1024U * 1024U;
  constexpr std::size_t kMaxImageEntryBytes = 32U * 1024U * 1024U;
  // Ceiling on the live selection kept for adoption. Deliberately far above the
  // history limits, because an item too large to store is still one the user
  // expects to paste; it only exists to keep a pathological copy out of a
  // process that stays resident. Matches mutter's MAX_IMAGE_SIZE, which bounds
  // the equivalent cache in GNOME.
  constexpr std::size_t kMaxSelectionBackupBytes = 200U * 1024U * 1024U;
  constexpr std::size_t kMaxManifestBytes = 16U * 1024U * 1024U;
  constexpr std::size_t kPreviewBytes = 200;
  constexpr std::string_view kManifestPurpose = "clipboard-manifest-v1";
  constexpr std::string_view kPayloadPurpose = "clipboard-payload-v1";
  // Past either, the next change writes the whole index again and starts an empty journal.
  constexpr std::uint32_t kMaxJournalRecords = 500;
  constexpr std::uint64_t kMaxJournalBytes = 1024U * 1024U;
  constexpr std::array kTextMimeTypes = {
      std::string_view{"text/plain;charset=utf-8"},
      std::string_view{"text/plain"},
      std::string_view{"UTF8_STRING"},
  };

  // Copied files (file managers): the entry keeps the URI list and serves the other forms from it.
  constexpr std::string_view kCopiedFilesMimeType = "x-special/gnome-copied-files";

  std::string joinLines(const std::vector<std::string>& lines) {
    std::string out;
    for (const std::string& line : lines) {
      out += (out.empty() ? "" : "\n") + line;
    }
    return out;
  }

  std::vector<std::string> urisOf(std::span<const std::uint8_t> data) {
    return uri::parseUriList(std::string_view(reinterpret_cast<const char*>(data.data()), data.size()));
  }

  // The served bytes for one requested type of a copied-files payload.
  std::shared_ptr<const std::vector<std::uint8_t>> copiedFilesAs(std::string_view mimeType,
                                                                 std::span<const std::uint8_t> uriList) {
    std::string text;
    if (mimeType == kCopiedFilesMimeType) {
      text = "copy\n" + joinLines(urisOf(uriList));
    } else {
      std::vector<std::string> paths;
      for (const auto& path : ClipboardService::filePaths(uriList)) {
        paths.push_back(path.string());
      }
      text = joinLines(paths);
    }
    return wipedOnRelease({text.begin(), text.end()});
  }

  constexpr std::array kImageMimeTypes = {
      std::string_view{"image/png"},  std::string_view{"image/jpeg"}, std::string_view{"image/jxl"},
      std::string_view{"image/avif"}, std::string_view{"image/heic"}, std::string_view{"image/heif"},
  };

  constexpr std::array kPasswordHintMimeTypes = {
      std::string_view{"x-kde-passwordManagerHint"},
  };

  [[nodiscard]] bool selectionAdvertisesPasswordHint(const std::vector<std::string>& mimeTypes) {
    for (const std::string& advertised : mimeTypes) {
      for (const std::string_view hint : kPasswordHintMimeTypes) {
        if (advertised == hint) {
          return true;
        }
      }
    }
    return false;
  }

  constexpr Logger kLog("clipboard");
  std::uint64_t gStorageCounter = 0;

  void secureFile(const std::filesystem::path& path) {
    std::error_code ec;
    if (!FileUtils::setPrivateFilePermissions(path, ec)) {
      kLog.warn("failed to secure clipboard storage path {}: {}", path.string(), ec.message());
    }
  }

  void secureDirectory(const std::filesystem::path& path) {
    std::error_code ec;
    if (!FileUtils::setPrivateDirectoryPermissions(path, ec)) {
      kLog.warn("failed to secure clipboard storage path {}: {}", path.string(), ec.message());
    }
  }

  void secureClipboardStorage(const std::filesystem::path& root) {
    namespace fs = std::filesystem;

    std::error_code ec;
    if (!fs::exists(root, ec)) {
      if (ec) {
        kLog.warn("failed to inspect clipboard storage {}: {}", root.string(), ec.message());
      }
      return;
    }

    secureDirectory(root);
    fs::recursive_directory_iterator current(root, fs::directory_options::skip_permission_denied, ec);
    const fs::recursive_directory_iterator end;
    while (!ec && current != end) {
      const fs::file_status status = current->status(ec);
      if (ec) {
        break;
      }
      if (fs::is_directory(status)) {
        secureDirectory(current->path());
      } else if (fs::is_regular_file(status)) {
        secureFile(current->path());
      }
      current.increment(ec);
    }
    if (ec) {
      kLog.warn("failed to inspect clipboard storage {}: {}", root.string(), ec.message());
    }
  }

  void ensurePrivateDirectory(const std::filesystem::path& path) {
    std::error_code ec;
    if (!FileUtils::createPrivateDirectories(path, ec)) {
      throw std::filesystem::filesystem_error("failed to create private clipboard directory", path, ec);
    }
  }

  std::string_view binaryView(std::span<const std::uint8_t> data) {
    return {reinterpret_cast<const char*>(data.data()), data.size()};
  }

  std::string_view extensionForImageMimeType(std::string_view mimeType) {
    if (mimeType == "image/png")
      return ".png";
    if (mimeType == "image/jpeg" || mimeType == "image/jpg")
      return ".jpg";
    if (mimeType == "image/webp")
      return ".webp";
    if (mimeType == "image/jxl")
      return ".jxl";
    if (mimeType == "image/gif")
      return ".gif";
    if (mimeType == "image/bmp")
      return ".bmp";
    if (mimeType == "image/tiff")
      return ".tiff";
    if (mimeType == "image/svg+xml")
      return ".svg";
    if (mimeType == "image/avif")
      return ".avif";
    if (mimeType == "image/heic")
      return ".heic";
    if (mimeType == "image/heif")
      return ".heif";
    return ".img";
  }

  std::string exportExtensionForEntry(const ClipboardEntry& entry) {
    std::string extension(extensionForImageMimeType(entry.dataMimeType));
    if (extension != ".img") {
      return extension;
    }

    for (const auto& mimeType : *entry.mimeTypes) {
      extension = extensionForImageMimeType(mimeType);
      if (extension != ".img") {
        return extension;
      }
    }
    return extension;
  }

  void closeFd(int& fd) {
    if (fd >= 0) {
      close(fd);
      fd = -1;
    }
  }

  void* bindExtManager(wl_registry* registry, std::uint32_t name, std::uint32_t version) {
    const auto bindVersion = std::min(version, 1U);
    return wl_registry_bind(registry, name, &ext_data_control_manager_v1_interface, bindVersion);
  }

  void destroyExtManager(void* manager) {
    ext_data_control_manager_v1_destroy(static_cast<ext_data_control_manager_v1*>(manager));
  }

  void* getExtDataDevice(void* manager, wl_seat* seat) {
    return ext_data_control_manager_v1_get_data_device(static_cast<ext_data_control_manager_v1*>(manager), seat);
  }

  void destroyExtDevice(void* device) {
    ext_data_control_device_v1_destroy(static_cast<ext_data_control_device_v1*>(device));
  }

  int addExtDeviceListener(void* device, const void* listener, void* data) {
    return ext_data_control_device_v1_add_listener(
        static_cast<ext_data_control_device_v1*>(device),
        static_cast<const ext_data_control_device_v1_listener*>(listener), data
    );
  }

  void* createExtDataSource(void* manager) {
    return ext_data_control_manager_v1_create_data_source(static_cast<ext_data_control_manager_v1*>(manager));
  }

  void destroyExtSource(void* source) {
    ext_data_control_source_v1_destroy(static_cast<ext_data_control_source_v1*>(source));
  }

  int addExtSourceListener(void* source, const void* listener, void* data) {
    return ext_data_control_source_v1_add_listener(
        static_cast<ext_data_control_source_v1*>(source),
        static_cast<const ext_data_control_source_v1_listener*>(listener), data
    );
  }

  void extSourceOffer(void* source, const char* mimeType) {
    ext_data_control_source_v1_offer(static_cast<ext_data_control_source_v1*>(source), mimeType);
  }

  void extDeviceSetSelection(void* device, void* source) {
    ext_data_control_device_v1_set_selection(
        static_cast<ext_data_control_device_v1*>(device), static_cast<ext_data_control_source_v1*>(source)
    );
  }

  void destroyExtOffer(void* offer) {
    ext_data_control_offer_v1_destroy(static_cast<ext_data_control_offer_v1*>(offer));
  }

  int addExtOfferListener(void* offer, const void* listener, void* data) {
    return ext_data_control_offer_v1_add_listener(
        static_cast<ext_data_control_offer_v1*>(offer),
        static_cast<const ext_data_control_offer_v1_listener*>(listener), data
    );
  }

  void extOfferReceive(void* offer, const char* mimeType, int fd) {
    ext_data_control_offer_v1_receive(static_cast<ext_data_control_offer_v1*>(offer), mimeType, fd);
  }

  void* bindWlrManager(wl_registry* registry, std::uint32_t name, std::uint32_t version) {
    const auto bindVersion = std::min(version, 2U);
    return wl_registry_bind(registry, name, &zwlr_data_control_manager_v1_interface, bindVersion);
  }

  void destroyWlrManager(void* manager) {
    zwlr_data_control_manager_v1_destroy(static_cast<zwlr_data_control_manager_v1*>(manager));
  }

  void* getWlrDataDevice(void* manager, wl_seat* seat) {
    return zwlr_data_control_manager_v1_get_data_device(static_cast<zwlr_data_control_manager_v1*>(manager), seat);
  }

  void destroyWlrDevice(void* device) {
    zwlr_data_control_device_v1_destroy(static_cast<zwlr_data_control_device_v1*>(device));
  }

  int addWlrDeviceListener(void* device, const void* listener, void* data) {
    return zwlr_data_control_device_v1_add_listener(
        static_cast<zwlr_data_control_device_v1*>(device),
        static_cast<const zwlr_data_control_device_v1_listener*>(listener), data
    );
  }

  void* createWlrDataSource(void* manager) {
    return zwlr_data_control_manager_v1_create_data_source(static_cast<zwlr_data_control_manager_v1*>(manager));
  }

  void destroyWlrSource(void* source) {
    zwlr_data_control_source_v1_destroy(static_cast<zwlr_data_control_source_v1*>(source));
  }

  int addWlrSourceListener(void* source, const void* listener, void* data) {
    return zwlr_data_control_source_v1_add_listener(
        static_cast<zwlr_data_control_source_v1*>(source),
        static_cast<const zwlr_data_control_source_v1_listener*>(listener), data
    );
  }

  void wlrSourceOffer(void* source, const char* mimeType) {
    zwlr_data_control_source_v1_offer(static_cast<zwlr_data_control_source_v1*>(source), mimeType);
  }

  void wlrDeviceSetSelection(void* device, void* source) {
    zwlr_data_control_device_v1_set_selection(
        static_cast<zwlr_data_control_device_v1*>(device), static_cast<zwlr_data_control_source_v1*>(source)
    );
  }

  void destroyWlrOffer(void* offer) {
    zwlr_data_control_offer_v1_destroy(static_cast<zwlr_data_control_offer_v1*>(offer));
  }

  int addWlrOfferListener(void* offer, const void* listener, void* data) {
    return zwlr_data_control_offer_v1_add_listener(
        static_cast<zwlr_data_control_offer_v1*>(offer),
        static_cast<const zwlr_data_control_offer_v1_listener*>(listener), data
    );
  }

  void wlrOfferReceive(void* offer, const char* mimeType, int fd) {
    zwlr_data_control_offer_v1_receive(static_cast<zwlr_data_control_offer_v1*>(offer), mimeType, fd);
  }

  const DataControlOps kExtDataControlOps = {
      .managerInterfaceName = ext_data_control_manager_v1_interface.name,
      .bindManager = &bindExtManager,
      .destroyManager = &destroyExtManager,
      .getDataDevice = &getExtDataDevice,
      .destroyDevice = &destroyExtDevice,
      .addDeviceListener = &addExtDeviceListener,
      .createDataSource = &createExtDataSource,
      .destroySource = &destroyExtSource,
      .addSourceListener = &addExtSourceListener,
      .sourceOffer = &extSourceOffer,
      .deviceSetSelection = &extDeviceSetSelection,
      .destroyOffer = &destroyExtOffer,
      .addOfferListener = &addExtOfferListener,
      .offerReceive = &extOfferReceive,
  };

  const DataControlOps kWlrDataControlOps = {
      .managerInterfaceName = zwlr_data_control_manager_v1_interface.name,
      .bindManager = &bindWlrManager,
      .destroyManager = &destroyWlrManager,
      .getDataDevice = &getWlrDataDevice,
      .destroyDevice = &destroyWlrDevice,
      .addDeviceListener = &addWlrDeviceListener,
      .createDataSource = &createWlrDataSource,
      .destroySource = &destroyWlrSource,
      .addSourceListener = &addWlrSourceListener,
      .sourceOffer = &wlrSourceOffer,
      .deviceSetSelection = &wlrDeviceSetSelection,
      .destroyOffer = &destroyWlrOffer,
      .addOfferListener = &addWlrOfferListener,
      .offerReceive = &wlrOfferReceive,
  };

  void handleExtDataOffer(void* data, ext_data_control_device_v1* /*device*/, ext_data_control_offer_v1* offer) {
    static_cast<ClipboardService*>(data)->handleDataOffer(offer);
  }

  void handleExtSelection(void* data, ext_data_control_device_v1* /*device*/, ext_data_control_offer_v1* offer) {
    static_cast<ClipboardService*>(data)->handleSelection(offer);
  }

  void handleExtFinished(void* data, ext_data_control_device_v1* /*device*/) {
    static_cast<ClipboardService*>(data)->handleDeviceFinished();
  }

  void handleExtPrimarySelection(void* data, ext_data_control_device_v1* /*device*/, ext_data_control_offer_v1* offer) {
    static_cast<ClipboardService*>(data)->handlePrimarySelection(offer);
  }

  const ext_data_control_device_v1_listener kExtDeviceListener = {
      .data_offer = &handleExtDataOffer,
      .selection = &handleExtSelection,
      .finished = &handleExtFinished,
      .primary_selection = &handleExtPrimarySelection,
  };

  void handleExtOfferMimeType(void* data, ext_data_control_offer_v1* offer, const char* mimeType) {
    static_cast<ClipboardService*>(data)->handleOfferMimeType(offer, mimeType);
  }

  const ext_data_control_offer_v1_listener kExtOfferListener = {
      .offer = &handleExtOfferMimeType,
  };

  void handleExtSourceSend(void* data, ext_data_control_source_v1* source, const char* mimeType, int fd) {
    static_cast<ClipboardService*>(data)->handleSourceSend(source, mimeType, fd);
  }

  void handleExtSourceCancelled(void* data, ext_data_control_source_v1* source) {
    static_cast<ClipboardService*>(data)->handleSourceCancelled(source);
  }

  const ext_data_control_source_v1_listener kExtSourceListener = {
      .send = &handleExtSourceSend,
      .cancelled = &handleExtSourceCancelled,
  };

  void handleWlrDataOffer(void* data, zwlr_data_control_device_v1* /*device*/, zwlr_data_control_offer_v1* offer) {
    static_cast<ClipboardService*>(data)->handleDataOffer(offer);
  }

  void handleWlrSelection(void* data, zwlr_data_control_device_v1* /*device*/, zwlr_data_control_offer_v1* offer) {
    static_cast<ClipboardService*>(data)->handleSelection(offer);
  }

  void handleWlrFinished(void* data, zwlr_data_control_device_v1* /*device*/) {
    static_cast<ClipboardService*>(data)->handleDeviceFinished();
  }

  void
  handleWlrPrimarySelection(void* data, zwlr_data_control_device_v1* /*device*/, zwlr_data_control_offer_v1* offer) {
    static_cast<ClipboardService*>(data)->handlePrimarySelection(offer);
  }

  const zwlr_data_control_device_v1_listener kWlrDeviceListener = {
      .data_offer = &handleWlrDataOffer,
      .selection = &handleWlrSelection,
      .finished = &handleWlrFinished,
      .primary_selection = &handleWlrPrimarySelection,
  };

  void handleWlrOfferMimeType(void* data, zwlr_data_control_offer_v1* offer, const char* mimeType) {
    static_cast<ClipboardService*>(data)->handleOfferMimeType(offer, mimeType);
  }

  const zwlr_data_control_offer_v1_listener kWlrOfferListener = {
      .offer = &handleWlrOfferMimeType,
  };

  void handleWlrSourceSend(void* data, zwlr_data_control_source_v1* source, const char* mimeType, int fd) {
    static_cast<ClipboardService*>(data)->handleSourceSend(source, mimeType, fd);
  }

  void handleWlrSourceCancelled(void* data, zwlr_data_control_source_v1* source) {
    static_cast<ClipboardService*>(data)->handleSourceCancelled(source);
  }

  const zwlr_data_control_source_v1_listener kWlrSourceListener = {
      .send = &handleWlrSourceSend,
      .cancelled = &handleWlrSourceCancelled,
  };

  const void* deviceListenerFor(const DataControlOps& ops) {
    return &ops == &kExtDataControlOps ? static_cast<const void*>(&kExtDeviceListener)
                                       : static_cast<const void*>(&kWlrDeviceListener);
  }

  const void* offerListenerFor(const DataControlOps& ops) {
    return &ops == &kExtDataControlOps ? static_cast<const void*>(&kExtOfferListener)
                                       : static_cast<const void*>(&kWlrOfferListener);
  }

  const void* sourceListenerFor(const DataControlOps& ops) {
    return &ops == &kExtDataControlOps ? static_cast<const void*>(&kExtSourceListener)
                                       : static_cast<const void*>(&kWlrSourceListener);
  }

} // namespace

struct ClipboardService::EntryParser {
  std::size_t totalBytes = 0;
  std::unordered_set<std::string> ids;
  std::map<std::vector<std::string>, std::shared_ptr<const std::vector<std::string>>> typeLists;

  // nullopt for an entry that is not valid or repeats an id; throws on a field of the wrong kind.
  std::optional<ClipboardEntry> parse(const nlohmann::json& item, bool legacy) {
    if (!item.is_object()) {
      return std::nullopt;
    }

    ClipboardEntry entry;
    entry.storageId = item.at("id").get<std::string>();
    const auto types = typeLists.try_emplace(item.at("mime_types").get<std::vector<std::string>>()).first;
    if (types->second == nullptr) {
      types->second = std::make_shared<const std::vector<std::string>>(types->first);
    }
    entry.mimeTypes = types->second;
    entry.dataMimeType = item.at("data_mime_type").get<std::string>();
    entry.textPreview = item.value("text_preview", "");
    entry.byteSize = item.at("byte_size").get<std::size_t>();
    entry.pinned = item.value("pinned", false);
    entry.contentHash = item.value("hash", std::uint64_t{0});
    entry.payloadLoaded = false;
    // A legacy entry's payload is plaintext: migration still has to write the encrypted file.
    entry.payloadOnDisk = !legacy;

    const std::chrono::milliseconds sinceEpoch(item.value("captured_at_ms", std::int64_t{0}));
    entry.capturedAt = std::chrono::system_clock::time_point(sinceEpoch);

    if (!isValidStorageId(entry.storageId)
        || !ids.insert(entry.storageId).second
        || entry.dataMimeType.empty()
        || entry.byteSize == 0
        || entry.byteSize > maxEntryBytesFor(entry.dataMimeType)
        || totalBytes > std::numeric_limits<std::size_t>::max() - entry.byteSize) {
      return std::nullopt;
    }
    totalBytes += entry.byteSize;
    return entry;
  }
};

ClipboardService::ClipboardService(security::StorageKeyProvider& storageKeyProvider)
    : m_maxHistoryBytes(kDefaultMaxHistoryBytes), m_storageKeyProvider(storageKeyProvider) {}

void ClipboardService::setMaxHistoryBytesForTesting(std::size_t maxBytes) {
  m_maxHistoryBytes = maxBytes;
  if (!trimHistoryToBudget().empty()) {
    (void)persistHistory();
  }
}

void ClipboardService::setHistoryRetentionEnabled(bool enabled) {
  if (m_historyRetention == enabled) {
    return;
  }
  if (!enabled) {
    foldJournal();
  }
  m_historyRetention = enabled;
  m_journal.reset();

  if (enabled) {
    if (m_dataKey != nullptr) {
      openPersistence();
    }
  } else {
    // Keep only the most recent unpinned entry in memory; drop pins and
    // older/persisted history.
    std::deque<ClipboardEntry> live;
    for (auto& entry : m_history) {
      if (!entry.pinned) {
        live.push_back(std::move(entry));
        break;
      }
    }
    m_history = std::move(live);
    m_historyBytes = m_history.empty() ? 0 : m_history.front().byteSize;
  }

  ++m_changeVersion;
  notifyChanged();
}

void ClipboardService::setKeepFromClosedApps(bool enabled) {
  if (m_keepFromClosedApps == enabled) {
    return;
  }
  m_keepFromClosedApps = enabled;
  if (!enabled) {
    m_selectionBackup.reset();
    m_pendingOrphanAdopt = false;
  }
}

void ClipboardService::setMaxHistoryEntries(std::size_t maxEntries) {
  maxEntries = std::clamp(maxEntries, kMinHistoryMaxEntries, kMaxHistoryMaxEntries);
  if (m_maxHistoryEntries == maxEntries) {
    return;
  }
  m_maxHistoryEntries = maxEntries;
  if (!m_historyRetention) {
    return;
  }
  if (!trimHistoryToBudget().empty()) {
    (void)persistHistory();
  }
  ++m_changeVersion;
  notifyChanged();
}

ClipboardService::~ClipboardService() {
  foldJournal();
  drainPendingWrites();
  cleanup();
}

void ClipboardService::foldJournal() {
  const bool due = m_journal ? m_journal->records > 0 : !m_history.empty() || hasEncryptedPersistence();
  if (due) {
    (void)persistHistory();
  }
}

const DataControlOps* extDataControlOps() { return &kExtDataControlOps; }

const DataControlOps* wlrDataControlOps() { return &kWlrDataControlOps; }

bool ClipboardEntry::isFiles() const { return dataMimeType == uri::kUriListMime; }

std::vector<std::filesystem::path> ClipboardService::filePaths(std::span<const std::uint8_t> uriList) {
  std::vector<std::filesystem::path> paths;
  for (const std::string& item : urisOf(uriList)) {
    paths.emplace_back(uri::pathFromFileUri(item).value_or(item));
  }
  return paths;
}

ClipboardService::FilesPreview ClipboardService::parseFilesPreview(std::string_view preview) {
  FilesPreview result;
  const std::size_t end = preview.find('\n');
  std::from_chars(preview.data(), preview.data() + std::min(end, preview.size()), result.count);
  for (std::size_t start = end; start != std::string_view::npos && start + 1 < preview.size();) {
    const std::size_t next = preview.find('\n', start + 1);
    result.paths.push_back(preview.substr(start + 1, next == std::string_view::npos ? next : next - start - 1));
    start = next;
  }
  return result;
}

std::string ClipboardService::previewText(std::string_view mimeType, std::span<const std::uint8_t> data) {
  if (isTextMimeType(mimeType)) {
    return buildTextPreview(data);
  }
  if (mimeType == uri::kUriListMime) {
    // The file count, then one path per line up to the preview size (always the first path).
    const auto paths = filePaths(data);
    std::string preview = std::to_string(paths.size());
    for (const auto& path : paths) {
      if (paths.size() > 1 && preview.size() + path.native().size() >= kPreviewBytes && &path != &paths.front()) {
        break;
      }
      preview += "\n" + path.string();
    }
    return preview;
  }
  return {};
}

bool ClipboardEntry::isImage() const {
  return !isFiles() && std::ranges::any_of(*mimeTypes, [](const std::string& mimeType) { return mimeType.starts_with("image/"); });
}

bool ClipboardService::bind(void* manager, const DataControlOps* ops, wl_seat* seat) {
  if (manager == nullptr || ops == nullptr || seat == nullptr) {
    cleanup();
    return false;
  }

  if (m_manager == manager && m_ops == ops && m_seat == seat && m_device != nullptr) {
    return true;
  }

  cleanup();

  m_manager = manager;
  m_ops = ops;
  m_seat = seat;
  m_device = m_ops->getDataDevice(m_manager, m_seat);
  if (m_device == nullptr) {
    kLog.warn("failed to create data control device");
    return false;
  }

  if (m_ops->addDeviceListener(m_device, deviceListenerFor(*m_ops), this) != 0) {
    kLog.warn("failed to attach clipboard device listener");
    cleanup();
    return false;
  }

  kLog.info("clipboard service bound via {}", m_ops->managerInterfaceName);
  return true;
}

void ClipboardService::cleanup() {
  m_pendingOrphanAdopt = false;
  cancelActiveRead();
  cancelActiveWrites();
  clearOffers();

  for (auto& outgoing : m_outgoingSources) {
    closeWaiting(outgoing);
    if (m_ops != nullptr && outgoing.source != nullptr) {
      m_ops->destroySource(outgoing.source);
    }
  }
  m_outgoingSources.clear();

  if (m_device != nullptr && m_ops != nullptr) {
    m_ops->destroyDevice(m_device);
  }

  m_device = nullptr;
  m_selectionOffer = nullptr;
  m_primaryOffer = nullptr;
  setSelectionText(std::nullopt);
  m_seat = nullptr;
  m_ops = nullptr;
  m_manager = nullptr;
}

bool ClipboardService::isAvailable() const noexcept { return m_device != nullptr; }

const std::deque<ClipboardEntry>& ClipboardService::history() const noexcept { return m_history; }

std::uint64_t ClipboardService::changeSerial() const noexcept { return m_changeVersion; }

ClipboardPersistenceState ClipboardService::persistenceState() const noexcept { return m_persistenceState; }

bool ClipboardService::persistenceMigrationPending() const noexcept { return m_persistenceMigrationPending; }

void ClipboardService::syncPersistence() {
  m_dataKey.reset();
  setPersistenceState(ClipboardPersistenceState::Opening, m_persistenceMigrationPending);

  if (m_storageKeyProvider.state() == security::StorageKeyState::Ready) {
    auto key = m_storageKeyProvider.deriveKey(security::StorageKeyPurpose::ClipboardHistory);
    if (!key.has_value()) {
      setPersistenceState(ClipboardPersistenceState::BackendError, m_persistenceMigrationPending);
      return;
    }
    activatePersistenceKey(std::move(*key));
    return;
  }

  ClipboardPersistenceState state = ClipboardPersistenceState::BackendError;
  switch (m_storageKeyProvider.state()) {
  case security::StorageKeyState::Opening:
    state = ClipboardPersistenceState::Opening;
    break;
  case security::StorageKeyState::Unavailable:
    state = ClipboardPersistenceState::Unavailable;
    break;
  case security::StorageKeyState::Cancelled:
    state = ClipboardPersistenceState::Cancelled;
    break;
  case security::StorageKeyState::DeniedOrLocked:
    state = ClipboardPersistenceState::DeniedOrLocked;
    break;
  case security::StorageKeyState::MissingKey:
    state = ClipboardPersistenceState::MissingKey;
    break;
  case security::StorageKeyState::Ready:
  case security::StorageKeyState::BackendError:
    break;
  }
  setPersistenceState(state, m_persistenceMigrationPending);
}

void ClipboardService::retryPersistence() { m_storageKeyProvider.retry(); }

void ClipboardService::clearEncryptedPersistenceForRecovery(std::function<void(bool)> done) {
  cancelPendingWrites();
  m_openRequest.cancel();
  m_dataKey.reset();
  postStorageJob<bool>([] { return removeEncryptedStorage(); }, [this, done = std::move(done)](bool cleared) {
    if (!cleared) {
      setPersistenceState(ClipboardPersistenceState::BackendError, m_persistenceMigrationPending);
      done(false);
      return;
    }
    m_history.clear();
    m_historyBytes = 0;
    ++m_changeVersion;
    notifyChanged();
    setPersistenceState(ClipboardPersistenceState::Opening, m_persistenceMigrationPending);
    done(true);
  });
}

bool ClipboardService::removeEncryptedStorage() {
  namespace fs = std::filesystem;

  std::error_code ec;
  fs::remove(manifestPath(), ec);
  if (!ec) {
    fs::remove(journalPath(), ec);
  }
  if (ec) {
    kLog.warn("failed to remove encrypted clipboard manifest during recovery");
    return false;
  }
  const fs::path entriesDir(entriesDirectory());
  if (fs::exists(entriesDir, ec)) {
    for (const auto& entry : fs::directory_iterator(entriesDir, ec)) {
      if (entry.is_regular_file(ec) && entry.path().extension() == ".enc") {
        fs::remove(entry.path(), ec);
      }
      if (ec) {
        break;
      }
    }
  }
  if (ec) {
    kLog.warn("failed to remove encrypted clipboard payloads during recovery");
    return false;
  }
  return true;
}

bool ClipboardService::hasEncryptedPersistence() const {
  std::error_code ec;
  const bool exists = std::filesystem::exists(manifestPath(), ec);
  return !ec && exists;
}

bool ClipboardService::persistenceBusy() const noexcept { return m_storageJobs > 0; }

void ClipboardService::activatePersistenceKey(security::SecureKey key) {
  cancelPendingWrites();
  m_dataKey = std::make_shared<const security::SecureKey>(std::move(key));
  openPersistence();
}

void ClipboardService::openPersistence() {
  m_journal.reset();
  m_storeRead = false;
  setPersistenceState(ClipboardPersistenceState::Opening, m_persistenceMigrationPending);
  const LatestRequest::Ticket open = m_openRequest.begin();
  postStorageJob<OpenResult>(
      [key = m_dataKey] { return readStorage(*key); },
      [this, open](OpenResult result) {
        // An older open read the disk before this one was asked for; only the newest snapshot applies.
        if (m_openRequest.current(open)) {
          applyOpen(std::move(result));
        }
      }
  );
}

void ClipboardService::applyOpen(OpenResult result) {
  if (result.state != ClipboardPersistenceState::Ready && m_savedClear != SavedClear::All) {
    setPersistenceState(result.state, m_persistenceMigrationPending);
    return;
  }
  m_storeRead = true;
  if (result.state != ClipboardPersistenceState::Ready) {
    // Everything saved is to go, so it need not be readable: an empty list replaces it.
    m_savedClear = SavedClear::None;
    m_savedPins = true; // pins may be among it
    setPersistenceState(ClipboardPersistenceState::Ready, m_persistenceMigrationPending);
    std::deque<ClipboardEntry> none;
    (void)persistEntries(m_historyRetention ? m_history : none);
    return;
  }
  const bool sessionEntries = !m_history.empty();
  m_savedPins = m_savedPins || std::ranges::any_of(result.entries, &ClipboardEntry::pinned);
  const bool cleared = applySavedClear(result.entries);
  setPersistenceState(ClipboardPersistenceState::Ready, result.migrationPending);
  if (result.source == OpenResult::Source::Legacy) {
    migrateLegacyHistory(std::move(result.entries));
    return;
  }
  if (!m_historyRetention) {
    if (cleared) {
      (void)persistEntries(result.entries);
    }
    return;
  }
  bool trimmed = false;
  if (!result.entries.empty()) {
    mergePersistedHistory(std::move(result.entries));
    trimmed = !trimHistoryToBudget().empty();
    ++m_changeVersion;
    notifyChanged();
  }
  // Captures and a clear made while Opening are not on disk yet.
  if (sessionEntries || cleared) {
    (void)persistHistory();
  } else if (result.journal && !trimmed) {
    m_journal = Journal{
        .at = std::make_shared<clipboard_journal::Position>(*result.journal),
        .records = result.journal->records,
        .bytes = result.journal->bytes,
    };
  }
}

void ClipboardService::clearSavedHistory(SavedClear clear) {
  if (m_historyRetention && m_persistenceState == ClipboardPersistenceState::Ready) {
    return; // all of it is in m_history
  }
  m_savedClear = std::max(m_savedClear, clear);
  if (m_dataKey != nullptr && m_persistenceState != ClipboardPersistenceState::Opening) {
    openPersistence();
  }
}

bool ClipboardService::applySavedClear(std::deque<ClipboardEntry>& entries) {
  const SavedClear clear = std::exchange(m_savedClear, SavedClear::None);
  if (clear == SavedClear::None) {
    return false;
  }
  return std::erase_if(entries, [this, clear](const ClipboardEntry& entry) {
    return (clear == SavedClear::All || !entry.pinned) && findEntry(entry.storageId) == nullptr;
  }) > 0;
}

ClipboardService::OpenResult ClipboardService::readStorage(const security::SecureKey& key) {
  namespace fs = std::filesystem;

  OpenResult result;
  secureClipboardStorage(stateDirectory());
  std::error_code ec;
  if (fs::exists(manifestPath(), ec)) {
    const auto read = security::readEncryptedFile(
        manifestPath(), key, security::EncryptionContext{.purpose = std::string(kManifestPurpose), .objectId = "index"},
        kMaxManifestBytes
    );
    if (!read.succeeded()) {
      kLog.warn("failed to decrypt clipboard manifest (status={})", static_cast<int>(read.status));
      result.state = read.status == security::EncryptedReadStatus::IoError ? ClipboardPersistenceState::BackendError
                                                                           : ClipboardPersistenceState::RecoveryRequired;
      return result;
    }
    EntryParser parser;
    std::string journalId;
    if (!parseManifest(read.plaintext, false, parser, result.entries, journalId)) {
      kLog.warn("decrypted clipboard manifest is invalid");
      result.state = ClipboardPersistenceState::RecoveryRequired;
      return result;
    }
    // An index from before the journal names none.
    auto journal = clipboard_journal::read(journalPath(), key, journalId);
    if (!journal) {
      kLog.warn("failed to read the clipboard journal");
      result.state = ClipboardPersistenceState::BackendError;
      return result;
    }
    if (journal->foreign) {
      fs::remove(journalPath(), ec);
    }
    std::size_t applied = 0;
    for (const auto& record : journal->records) {
      applied += applyChange(record, parser, result.entries) ? 1U : 0U;
    }
    if (!journal->next || applied != journal->records.size()) {
      kLog.warn("the clipboard journal is damaged: {} changes read", applied);
    } else if (!journalId.empty()) {
      result.journal = std::move(journal->next);
    }
    result.source = OpenResult::Source::Encrypted;
    if (!removeLegacyStorage()) {
      kLog.warn("encrypted clipboard history loaded, but legacy plaintext cleanup is incomplete");
    }
    kLog.info("loaded encrypted clipboard history");
  } else if (ec) {
    kLog.warn("failed to inspect encrypted clipboard manifest: {}", ec.message());
    result.state = ClipboardPersistenceState::BackendError;
    return result;
  } else if (fs::exists(legacyManifestPath(), ec)) {
    if (!readLegacyHistory(result.entries)) {
      result.state = ClipboardPersistenceState::BackendError;
      return result;
    }
    result.source = OpenResult::Source::Legacy;
  } else if (ec) {
    kLog.warn("failed to inspect legacy clipboard manifest: {}", ec.message());
    result.state = ClipboardPersistenceState::BackendError;
    return result;
  }
  // A write cancelled between its payloads and its manifest leaves unlisted payloads.
  std::unordered_set<std::string> listed;
  if (result.source == OpenResult::Source::Encrypted) {
    for (const auto& entry : result.entries) {
      listed.insert(entry.storageId);
    }
  }
  if (!removeUnlistedPayloads(listed)) {
    kLog.warn("failed to remove unlisted clipboard payloads");
  }
  result.migrationPending = legacyStorageRemains();
  return result;
}

bool ClipboardService::removeUnlistedPayloads(const std::unordered_set<std::string>& listed) {
  std::error_code ec;
  if (!std::filesystem::exists(entriesDirectory(), ec)) {
    return !ec;
  }
  for (const auto& entry : std::filesystem::directory_iterator(entriesDirectory(), ec)) {
    if (entry.is_regular_file(ec) && entry.path().extension() == ".enc"
        && !listed.contains(entry.path().stem().string())) {
      std::filesystem::remove(entry.path(), ec);
    }
    if (ec) {
      return false;
    }
  }
  return !ec;
}

bool ClipboardService::legacyStorageRemains() {
  std::error_code ec;
  if (std::filesystem::exists(legacyManifestPath(), ec)) {
    return true;
  }
  if (ec || !std::filesystem::exists(entriesDirectory(), ec)) {
    return false;
  }
  for (const auto& entry : std::filesystem::directory_iterator(entriesDirectory(), ec)) {
    if (entry.is_regular_file(ec) && entry.path().extension() == ".bin") {
      return !ec;
    }
    if (ec) {
      return false;
    }
  }
  return false;
}

void ClipboardService::setPersistenceState(ClipboardPersistenceState state, bool migrationPending) {
  if (m_persistenceState == state && m_persistenceMigrationPending == migrationPending) {
    return;
  }
  m_persistenceState = state;
  m_persistenceMigrationPending = migrationPending;
  if (m_persistenceChangeCallback) {
    m_persistenceChangeCallback();
  }
}

void ClipboardService::addPollFds(std::vector<pollfd>& fds, std::vector<PollTicket>& tickets) const {
  tickets.clear();
  if (m_activeRead.fd >= 0) {
    fds.push_back({.fd = m_activeRead.fd, .events = POLLIN | POLLHUP | POLLERR, .revents = 0});
    tickets.push_back({.kind = PollTicket::Kind::Read, .generation = m_activeRead.generation});
  }
  for (const auto& write : m_activeWrites) {
    if (write.fd >= 0) {
      fds.push_back({.fd = write.fd, .events = POLLOUT | POLLHUP | POLLERR, .revents = 0});
      tickets.push_back({.kind = PollTicket::Kind::Write, .generation = write.generation});
    }
  }
}

bool ClipboardService::hasPendingOrphanAdopt() const noexcept { return m_pendingOrphanAdopt; }

ClipboardEntry* ClipboardService::findEntry(std::string_view storageId) {
  const auto it = std::ranges::find(m_history, storageId, &ClipboardEntry::storageId);
  return it == m_history.end() ? nullptr : &*it;
}

std::optional<ClipboardService::DecryptedPayload> ClipboardService::decryptPayload(
    const security::SecureKey& key, const std::string& storageId, std::size_t byteSize, std::string_view mimeType
) {
  auto result = security::readEncryptedFile(
      payloadPathForId(storageId), key,
      security::EncryptionContext{.purpose = std::string(kPayloadPurpose), .objectId = storageId},
      maxEntryBytesFor(mimeType)
  );
  if (!result.succeeded() || result.plaintext.empty() || result.plaintext.size() != byteSize) {
    if (result.status != security::EncryptedReadStatus::NotFound) {
      kLog.warn("failed to decrypt clipboard payload {} (status={})", storageId, static_cast<int>(result.status));
    }
    return std::nullopt;
  }
  const std::uint64_t hash = contentHash(result.plaintext);
  return DecryptedPayload{.bytes = ClipboardBytes(std::move(result.plaintext)), .hash = hash};
}

std::shared_ptr<const std::vector<std::uint8_t>> wipedOnRelease(std::vector<std::uint8_t> bytes) {
  return {new std::vector<std::uint8_t>(std::move(bytes)), [](std::vector<std::uint8_t>* owned) {
            util::secureWipe(owned->data(), owned->size());
            delete owned;
          }};
}

std::uint64_t ClipboardService::contentHash(std::span<const std::uint8_t> data) {
  std::uint64_t hash = 0;
  crypto_generichash(reinterpret_cast<unsigned char*>(&hash), sizeof(hash), data.data(), data.size(), nullptr, 0);
  return hash == 0 ? 1 : hash;
}

void ClipboardService::withEntryPayload(const std::string& storageId, std::function<void(const ClipboardEntry*)> done) {
  ClipboardEntry* entry = findEntry(storageId);
  if (entry != nullptr && entry->payloadLoaded) {
    handPayload(*entry, done);
    return;
  }
  if (entry == nullptr || m_dataKey == nullptr || !isValidStorageId(storageId)) {
    DeferredCall::callLater([alive = std::weak_ptr<void>(m_alive), done = std::move(done)] {
      if (!alive.expired()) {
        done(nullptr);
      }
    });
    return;
  }
  postStorageJob<std::optional<DecryptedPayload>>(
      [key = m_dataKey, storageId, byteSize = entry->byteSize, mimeType = entry->dataMimeType] {
        return decryptPayload(*key, storageId, byteSize, mimeType);
      },
      [this, storageId, done = std::move(done)](std::optional<DecryptedPayload> payload) {
        ClipboardEntry* entry = findEntry(storageId);
        if (entry == nullptr) {
          done(nullptr);
          return;
        }
        if (!entry->payloadLoaded) {
          if (!payload.has_value()) {
            setPersistenceState(ClipboardPersistenceState::RecoveryRequired, m_persistenceMigrationPending);
            done(nullptr);
            return;
          }
          entry->data = std::move(payload->bytes);
          entry->payloadLoaded = true;
          entry->contentHash = payload->hash;
          if (entry->textPreview.empty()) {
            entry->textPreview = previewText(entry->dataMimeType, entry->data.span());
          }
        }
        handPayload(*entry, done);
      }
  );
}

void ClipboardService::handPayload(
    const ClipboardEntry& entry, const std::function<void(const ClipboardEntry*)>& done
) {
  // `done` may reorder or remove history entries.
  const std::string storageId = entry.storageId;
  done(entry.data.empty() ? nullptr : &entry);
  if (m_payloadHold.expired()) {
    const auto it = std::ranges::find(m_history, storageId, &ClipboardEntry::storageId);
    evictEntryPayload(static_cast<std::size_t>(it - m_history.begin()));
  }
}

ClipboardService::PayloadHold ClipboardService::holdPayloads() {
  std::shared_ptr<void> token = m_payloadHold.lock();
  if (token == nullptr) {
    token = std::shared_ptr<void>(this, [alive = std::weak_ptr<int>(m_alive)](ClipboardService* service) {
      if (!alive.expired()) {
        service->evictAllPayloads();
      }
    });
    m_payloadHold = token;
  }
  return PayloadHold(std::move(token));
}

namespace {
  std::optional<std::string> toDataUri(const std::vector<std::uint8_t>& data) {
    const std::size_t encodedSize = sodium_base64_encoded_len(data.size(), sodium_base64_VARIANT_ORIGINAL);
    std::string source = "data:application/octet-stream;base64,";
    const std::size_t prefixSize = source.size();
    source.resize(prefixSize + encodedSize);
    if (sodium_bin2base64(
            source.data() + static_cast<std::ptrdiff_t>(prefixSize), encodedSize, data.data(), data.size(),
            sodium_base64_VARIANT_ORIGINAL
        )
        == nullptr) {
      return std::nullopt;
    }
    source.resize(
        prefixSize + std::char_traits<char>::length(source.c_str() + static_cast<std::ptrdiff_t>(prefixSize))
    );
    return source;
  }

  // Views hash and copy this URI on every layout; a full-size payload can be tens of MB.
  constexpr std::size_t kImageUriMaxBytes = 256U * 1024U;
  constexpr int kImageUriMaxEdge = 1024;

  std::optional<std::string> imageDataUri(const std::vector<std::uint8_t>& data) {
    if (sodium_base64_encoded_len(data.size(), sodium_base64_VARIANT_ORIGINAL) <= kImageUriMaxBytes) {
      return toDataUri(data);
    }
    const auto image = loadImageData(data, kImageUriMaxEdge);
    if (!image.has_value()) {
      return std::nullopt;
    }
    const auto bytes = encodeWebp(image->rgba.data(), image->width, image->height, 90);
    if (bytes.empty()) {
      return std::nullopt;
    }
    return toDataUri(bytes);
  }
} // namespace

void ClipboardService::imageDataUriAsync(
    const std::string& storageId, std::function<void(std::optional<std::string>)> done
) {
  const auto entry = std::ranges::find_if(m_history, [&storageId](const ClipboardEntry& e) {
    return e.storageId == storageId;
  });
  if (entry == m_history.end() || !entry->isImage()) {
    done(std::nullopt);
    return;
  }
  std::function<std::optional<std::string>()> work;
  if (entry->payloadLoaded) {
    work = [bytes = entry->data.shared()] { return imageDataUri(*bytes); };
  } else if (m_dataKey != nullptr && isValidStorageId(storageId)) {
    work = [key = m_dataKey, storageId, byteSize = entry->byteSize,
            mimeType = entry->dataMimeType]() -> std::optional<std::string> {
      const auto payload = decryptPayload(*key, storageId, byteSize, mimeType);
      return payload.has_value() ? imageDataUri(*payload->bytes.shared()) : std::nullopt;
    };
  } else {
    done(std::nullopt);
    return;
  }
  SharedWorker::instance().post<std::optional<std::string>>(m_alive, std::move(work), std::move(done));
}

void ClipboardService::exportEntryAsync(
    const std::string& storageId, std::function<void(std::optional<std::string>)> done
) {
  namespace fs = std::filesystem;

  const ClipboardEntry* entry = findEntry(storageId);
  std::function<std::optional<ClipboardBytes>()> bytes;
  if (entry != nullptr && entry->isImage() && entry->payloadLoaded) {
    bytes = [data = entry->data] { return std::optional<ClipboardBytes>(data); };
  } else if (entry != nullptr && entry->isImage() && m_dataKey != nullptr && isValidStorageId(storageId)) {
    bytes = [key = m_dataKey, storageId, byteSize = entry->byteSize,
             mimeType = entry->dataMimeType]() -> std::optional<ClipboardBytes> {
      auto payload = decryptPayload(*key, storageId, byteSize, mimeType);
      return payload.has_value() ? std::optional(std::move(payload->bytes)) : std::nullopt;
    };
  } else {
    DeferredCall::callLater([alive = std::weak_ptr<void>(m_alive), done = std::move(done)] {
      if (!alive.expired()) {
        done(std::nullopt);
      }
    });
    return;
  }
  postStorageJob<std::optional<std::string>>(
      [bytes = std::move(bytes), name = storageId + exportExtensionForEntry(*entry)]() -> std::optional<std::string> {
        const auto data = bytes();
        if (!data.has_value()) {
          return std::nullopt;
        }
        try {
          const fs::path exportDir = fs::path(stateDirectory()) / "exports";
          ensurePrivateDirectory(stateDirectory());
          ensurePrivateDirectory(exportDir);
          const fs::path exportPath = exportDir / name;
          if (!andromeda::writeFileReplacing(exportPath, binaryView(data->span()), {.fileMode = 0600, .synced = true})) {
            throw std::runtime_error("failed to write exported clipboard image");
          }
          return exportPath.string();
        } catch (const std::exception& e) {
          kLog.warn("failed to export clipboard image: {}", e.what());
          return std::nullopt;
        }
      },
      std::move(done)
  );
}

void ClipboardService::evictEntryPayload(std::size_t index) {
  if (index >= m_history.size()) {
    return;
  }
  const ClipboardEntry& entry = m_history[index];
  // Only a landed write can bring the bytes back.
  if (m_dataKey == nullptr || !entry.payloadOnDisk || m_queuedPayloads.contains(entry.storageId)) {
    return;
  }
  evictPayloadData(m_history[index]);
}

void ClipboardService::evictAllPayloads() {
  for (std::size_t i = 0; i < m_history.size(); ++i) {
    evictEntryPayload(i);
  }
}

std::optional<std::string> ClipboardService::clipboardText() { return m_selectionText; }

void ClipboardService::setSelectionText(std::optional<std::string> text) {
  if (m_selectionText.has_value()) {
    // May hold a password-hinted secret; do not leave it in freed memory.
    util::secureWipe(m_selectionText->data(), m_selectionText->size());
  }
  m_selectionText = std::move(text);
  ++m_copies;
}

void ClipboardService::setClipboardText(std::string text) { (void)copyText(std::move(text)); }

void ClipboardService::setPrimarySelectionSource(WaylandConnection* wayland) {
  m_primaryWayland = wayland;
  if (wayland != nullptr) {
    (void)wayland->primarySelection(); // its device must exist to hear selections before the first middle click
  }
}

std::optional<std::string> ClipboardService::primaryText() {
  PrimarySelection* primary = m_primaryWayland != nullptr ? m_primaryWayland->primarySelection() : nullptr;
  return primary != nullptr ? primary->text() : std::nullopt;
}

void ClipboardService::setPrimaryText(std::string text) {
  if (PrimarySelection* primary = m_primaryWayland != nullptr ? m_primaryWayland->primarySelection() : nullptr) {
    primary->setText(m_primaryWayland->lastInputSerial(), std::move(text));
  }
}

bool ClipboardService::copyText(std::string text) {
  std::vector<std::uint8_t> data(text.begin(), text.end());
  return copyData({"text/plain;charset=utf-8", "text/plain"}, std::move(data));
}

bool ClipboardService::copyText(std::string text, const std::string& mimeType) {
  std::vector<std::uint8_t> data(text.begin(), text.end());
  return copyData(mimeTypesForPayload(mimeType), std::move(data));
}

bool ClipboardService::copySecretText(std::string text) {
  std::vector<std::uint8_t> data(text.begin(), text.end());
  util::secureWipe(text.data(), text.size());
  return copyData({"text/plain;charset=utf-8", "text/plain", std::string(kPasswordHintMimeTypes.front())}, std::move(data));
}

bool ClipboardService::copyImagePng(std::vector<std::uint8_t> png) {
  if (png.empty()) {
    return false;
  }
  return copyData({"image/png"}, std::move(png));
}

std::size_t ClipboardService::maxEntryBytesFor(std::string_view mimeType) {
  return isTextMimeType(mimeType) || mimeType == uri::kUriListMime ? kMaxTextEntryBytes : kMaxImageEntryBytes;
}

// Only one flavour of the selection is ever read, and every advertised type is
// served from that same buffer, so the offer must not claim types the payload
// cannot actually satisfy — text aliases are the one safe widening.
std::vector<std::string> ClipboardService::mimeTypesForPayload(const std::string& dataMimeType) {
  std::vector<std::string> mimeTypes;
  mimeTypes.push_back(dataMimeType);
  if (dataMimeType == uri::kUriListMime) {
    mimeTypes.emplace_back(kCopiedFilesMimeType);
    mimeTypes.emplace_back(file_transfer::kMime);
    mimeTypes.emplace_back("text/plain;charset=utf-8");
    mimeTypes.emplace_back("text/plain");
  }
  if (isTextMimeType(dataMimeType)) {
    if (!std::ranges::contains(mimeTypes, "text/plain;charset=utf-8")) {
      mimeTypes.emplace_back("text/plain;charset=utf-8");
    }
    if (!std::ranges::contains(mimeTypes, "text/plain")) {
      mimeTypes.emplace_back("text/plain");
    }
  }
  return mimeTypes;
}

bool ClipboardService::copyEntry(const ClipboardEntry& entry) {
  if (entry.data.empty() || entry.dataMimeType.empty()) {
    return false;
  }

  return copyData(mimeTypesForPayload(entry.dataMimeType), entry.data.shared());
}

std::size_t ClipboardService::pinnedCount(const std::deque<ClipboardEntry>& entries) noexcept {
  std::size_t count = 0;
  while (count < entries.size() && entries[count].pinned) {
    ++count;
  }
  return count;
}

void ClipboardService::insertNewest(std::deque<ClipboardEntry>& entries, ClipboardEntry entry) {
  entries.insert(entries.begin() + static_cast<std::ptrdiff_t>(pinnedCount(entries)), std::move(entry));
}

void ClipboardService::makeNewest(
    std::deque<ClipboardEntry>& entries, std::size_t index, std::chrono::system_clock::time_point capturedAt
) {
  ClipboardEntry entry = std::move(entries[index]);
  entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(index));
  entry.capturedAt = capturedAt;
  insertNewest(entries, std::move(entry));
}

void ClipboardService::changePin(std::deque<ClipboardEntry>& entries, std::size_t index, bool pinned) {
  ClipboardEntry entry = std::move(entries[index]);
  entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(index));
  entry.pinned = pinned;
  if (pinned) {
    // Most-recently-pinned first: new pins go to the very front.
    entries.push_front(std::move(entry));
  } else {
    insertNewest(entries, std::move(entry));
  }
}

bool ClipboardService::promoteEntry(std::size_t index) {
  if (index >= m_history.size()) {
    return false;
  }
  // Pinned entries keep their position in the pinned block; copying one must
  // not reorder the user's pins.
  if (m_history[index].pinned) {
    return true;
  }

  // Unpinned entries move to the top of the unpinned region (just below the
  // contiguous pinned block at the front).
  const std::size_t target = pinnedCount(m_history);
  if (index == target) {
    return true;
  }

  makeNewest(m_history, index, std::chrono::system_clock::now());
  ClipboardEntry& entry = m_history[target];
  entry.timestamp = std::chrono::steady_clock::now();
  ++m_changeVersion;
  (void)persistChange(MadeNewest{.id = entry.storageId, .capturedAtMs = capturedAtMs(entry)});
  notifyChanged();
  return true;
}

bool ClipboardService::setEntryPinned(std::size_t index, bool pinned) {
  if (index >= m_history.size()) {
    return false;
  }
  if (m_history[index].pinned == pinned) {
    return true;
  }

  PinChanged change{.id = m_history[index].storageId, .pinned = pinned};
  m_savedPins = true;
  if (pinned) {
    m_unsyncedPins.insert(change.id);
  } else {
    m_unsyncedPins.erase(change.id);
  }
  changePin(m_history, index, pinned);
  ++m_changeVersion;
  (void)persistChange(std::move(change));
  notifyChanged();
  return true;
}

bool ClipboardService::removeHistoryEntry(std::size_t index) {
  if (index >= m_history.size()) {
    return false;
  }
  const std::size_t removedBytes = m_history[index].byteSize;
  m_history.erase(m_history.begin() + static_cast<std::ptrdiff_t>(index));
  if (m_historyBytes >= removedBytes) {
    m_historyBytes -= removedBytes;
  } else {
    m_historyBytes = 0;
  }
  ++m_changeVersion;
  persistHistory();
  notifyChanged();
  return true;
}

void ClipboardService::clearUnpinnedHistory() {
  const std::size_t firstUnpinned = pinnedCount(m_history);
  if (firstUnpinned >= m_history.size()) {
    clearSavedHistory(SavedClear::Unpinned);
    return;
  }

  std::size_t removedBytes = 0;
  for (std::size_t i = firstUnpinned; i < m_history.size(); ++i) {
    removedBytes += m_history[i].byteSize;
  }
  m_history.erase(m_history.begin() + static_cast<std::ptrdiff_t>(firstUnpinned), m_history.end());
  if (m_historyBytes >= removedBytes) {
    m_historyBytes -= removedBytes;
  } else {
    m_historyBytes = 0;
  }
  ++m_changeVersion;
  if (!persistHistory()) {
    clearSavedHistory(SavedClear::Unpinned);
  }
  notifyChanged();
}

void ClipboardService::clearHistory() {
  if (m_history.empty()) {
    clearSavedHistory(SavedClear::All);
    return;
  }
  m_history.clear();
  m_historyBytes = 0;
  ++m_changeVersion;
  if (!persistHistory()) {
    clearSavedHistory(SavedClear::All);
  }
  notifyChanged();
}

bool ClipboardService::copyData(std::vector<std::string> mimeTypes, std::vector<std::uint8_t> data) {
  if (data.empty()) {
    return false;
  }
  return copyData(std::move(mimeTypes), wipedOnRelease(std::move(data)));
}

bool ClipboardService::copyData(
    std::vector<std::string> mimeTypes, std::shared_ptr<const std::vector<std::uint8_t>> data
) {
  if (mimeTypes.empty() || data == nullptr || data->empty()) {
    return false;
  }
  OutgoingSource* outgoing = setSource(std::move(mimeTypes));
  if (outgoing == nullptr) {
    return false;
  }
  // No paste reaches the source before this dispatch returns.
  outgoing->data = std::move(data);
  return true;
}

ClipboardService::OutgoingSource* ClipboardService::setSource(std::vector<std::string> mimeTypes) {
  if (m_device == nullptr || m_ops == nullptr) {
    return nullptr;
  }

  void* source = m_ops->createDataSource(m_manager);
  if (source == nullptr) {
    return nullptr;
  }

  if (m_ops->addSourceListener(source, sourceListenerFor(*m_ops), this) != 0) {
    m_ops->destroySource(source);
    return nullptr;
  }

  for (const auto& mimeType : mimeTypes) {
    m_ops->sourceOffer(source, mimeType.c_str());
  }
  m_outgoingSources.push_back(
      OutgoingSource{
          .source = source,
          .mimeTypes = std::move(mimeTypes),
          .data = nullptr,
      }
  );
  m_ops->deviceSetSelection(m_device, source);
  return &m_outgoingSources.back();
}

std::optional<std::uint64_t> ClipboardService::offerImagePng() {
  OutgoingSource* outgoing = setSource({"image/png"});
  if (outgoing == nullptr) {
    return std::nullopt;
  }
  outgoing->imageOffer = ++m_lastImageOffer;
  return outgoing->imageOffer;
}

void ClipboardService::fillImageOffer(std::uint64_t offer, std::shared_ptr<const std::vector<std::uint8_t>> png) {
  const auto it = std::ranges::find(m_outgoingSources, offer, &OutgoingSource::imageOffer);
  if (offer == 0 || it == m_outgoingSources.end() || png == nullptr || png->empty()) {
    return;
  }
  it->data = std::move(png);
  for (const int fd : std::exchange(it->waiting, {})) {
    if (!queueOutgoingWrite(it->source, fd, it->data)) {
      ::close(fd);
    }
  }
}

void ClipboardService::endImageOffer(std::uint64_t offer) {
  const auto it = std::ranges::find(m_outgoingSources, offer, &OutgoingSource::imageOffer);
  if (offer != 0 && it != m_outgoingSources.end()) {
    handleSourceCancelled(it->source);
  }
}

void ClipboardService::closeWaiting(OutgoingSource& outgoing) {
  for (const int fd : std::exchange(outgoing.waiting, {})) {
    ::close(fd);
  }
}

void ClipboardService::setChangeCallback(ChangeCallback callback) { m_changeCallback = std::move(callback); }

void ClipboardService::setPersistenceChangeCallback(ChangeCallback callback) {
  m_persistenceChangeCallback = std::move(callback);
}

void ClipboardService::dispatchReadEvents(short revents) {
  if (m_activeRead.fd < 0) {
    return;
  }

  if ((revents & POLLERR) != 0) {
    finishRead(true);
    return;
  }

  std::array<std::uint8_t, 16384> buffer{};
  for (;;) {
    const ssize_t bytesRead = read(m_activeRead.fd, buffer.data(), buffer.size());
    if (bytesRead > 0) {
      const auto nextSize = m_activeRead.buffer.size() + static_cast<std::size_t>(bytesRead);
      // The read has to run to the ceiling of whatever might still want the
      // bytes: an item too large for history can still be worth keeping alive
      // for paste, so aborting at the history limit would silently cap
      // adoption too.
      const std::size_t readLimit =
          m_keepFromClosedApps ? kMaxSelectionBackupBytes : maxEntryBytesFor(m_activeRead.mimeType);
      if (nextSize > readLimit) {
        kLog.warn("discarding oversized clipboard selection ({} bytes)", nextSize);
        finishRead(true);
        return;
      }
      m_activeRead.buffer.insert(m_activeRead.buffer.end(), buffer.begin(), buffer.begin() + bytesRead);
      continue;
    }

    if (bytesRead == 0) {
      finishRead(false);
      return;
    }

    if (errno == EINTR) {
      continue;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      break;
    }

    finishRead(true);
    return;
  }

  if ((revents & POLLHUP) != 0) {
    finishRead(false);
  }
}

void ClipboardService::dispatchPollEvents(
    const std::vector<pollfd>& fds, std::size_t startIdx, std::span<const PollTicket> tickets
) {
  const std::size_t end = std::min(fds.size(), startIdx + tickets.size());
  // Wayland dispatch can replace a transfer between poll and delivery of its readiness.
  for (std::size_t i = startIdx; i < end; ++i) {
    const auto& ticket = tickets[i - startIdx];
    const auto& event = fds[i];
    if (event.revents == 0) {
      continue;
    }
    if (ticket.kind == PollTicket::Kind::Read) {
      if (event.fd == m_activeRead.fd && ticket.generation == m_activeRead.generation) {
        dispatchReadEvents(event.revents);
      }
    } else {
      dispatchWriteEvents(event.fd, ticket.generation, event.revents);
    }
  }

  flushPendingOrphanAdopt();
}

void ClipboardService::handleDataOffer(void* offer) {
  if (offer == nullptr || m_ops == nullptr) {
    return;
  }

  m_offers.push_back(
      OfferState{
          .offer = offer,
          .mimeTypes = {},
      }
  );
  if (m_ops->addOfferListener(offer, offerListenerFor(*m_ops), this) != 0) {
    kLog.warn("failed to attach clipboard offer listener");
  }
}

void ClipboardService::handleOfferMimeType(void* offer, const char* mimeType) {
  auto* state = findOffer(offer);
  if (state == nullptr || mimeType == nullptr) {
    return;
  }
  state->mimeTypes.emplace_back(mimeType);
}

void ClipboardService::handleSelection(void* offer) {
  cancelActiveRead();
  destroyOffer(m_selectionOffer);
  m_selectionOffer = offer;

  if (offer == nullptr) {
    // A null selection is normal during handoff between clients. Defer adoption
    // until the next poll tick so a replacement offer in the same dispatch batch
    // can arrive first; only adopt if the selection is still empty then.
    m_pendingOrphanAdopt = true;
    if (m_selectionText.has_value()) {
      setSelectionText(std::nullopt);
      notifyChanged();
    }
    return;
  }

  m_pendingOrphanAdopt = false;
  m_selectionBackup.reset();
  // Cleared without notifying: the read that follows reports the new content.
  const bool hadText = m_selectionText.has_value();
  setSelectionText(std::nullopt);
  if (!startReceive(offer)) {
    kLog.debug("selection offer has no supported MIME types");
    if (hadText) {
      notifyChanged();
    }
  }
}

// A short read is indistinguishable from a complete one at the protocol level:
// there is no length, and a writer that dies mid-transfer just closes the pipe.
// Re-offering truncated bytes would hand every paste target a corrupt file, so
// formats that say where they end are checked before the shell adopts them.
bool ClipboardService::payloadLooksComplete(std::string_view mimeType, std::span<const std::uint8_t> data) {
  static constexpr std::array kPngTrailer =
      std::to_array<std::uint8_t>({0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82});
  static constexpr std::array kJpegTrailer = std::to_array<std::uint8_t>({0xFF, 0xD9});
  static constexpr std::array kGifTrailer = std::to_array<std::uint8_t>({0x3B});

  const auto endsWith = [&data](std::span<const std::uint8_t> trailer) {
    return data.size() >= trailer.size() && std::ranges::equal(data.last(trailer.size()), trailer);
  };

  if (mimeType == "image/png") {
    return endsWith(kPngTrailer);
  }
  if (mimeType == "image/jpeg" || mimeType == "image/jpg") {
    return endsWith(kJpegTrailer);
  }
  if (mimeType == "image/gif") {
    return endsWith(kGifTrailer);
  }

  // Everything else carries no end marker worth trusting (ISOBMFF images such as
  // HEIC and AVIF have no trailer); text in particular is still useful when partial.
  return true;
}

void ClipboardService::flushPendingOrphanAdopt() {
  if (!m_pendingOrphanAdopt) {
    return;
  }
  // Cleared before the selection check so the pending state always lasts a
  // single tick; the poll source keys its immediate timeout on it.
  m_pendingOrphanAdopt = false;
  if (m_selectionOffer != nullptr) {
    return;
  }
  adoptOrphanedSelection();
}

void ClipboardService::adoptOrphanedSelection() {
  if (!m_keepFromClosedApps || !m_selectionBackup.has_value()) {
    return;
  }

  const SelectionBackup backup = std::move(*m_selectionBackup);
  m_selectionBackup.reset();

  if (backup.data == nullptr || backup.data->empty()) {
    return;
  }

  if (!payloadLooksComplete(backup.dataMimeType, *backup.data)) {
    kLog.warn("not adopting orphaned selection: {} payload is truncated", backup.dataMimeType);
    return;
  }

  if (copyData(backup.mimeTypes, backup.data)) {
    kLog.debug("adopted orphaned selection: {} ({} bytes)", backup.dataMimeType, backup.data->size());
  }
}

void ClipboardService::handlePrimarySelection(void* offer) {
  if (offer != m_primaryOffer) {
    destroyOffer(m_primaryOffer);
    m_primaryOffer = offer;
  }
}

void ClipboardService::readPrimarySelection(std::function<void(std::optional<std::string>)> done) {
  const OfferState* state = m_ops != nullptr ? findOffer(m_primaryOffer) : nullptr;
  if (state == nullptr || selectionAdvertisesPasswordHint(state->mimeTypes)) {
    done(std::nullopt);
    return;
  }
  const auto mime = std::ranges::find_first_of(state->mimeTypes, kTextMimeTypes);
  int pipeFds[2] = {-1, -1};
  if (mime == state->mimeTypes.end() || pipe2(pipeFds, O_CLOEXEC) != 0) {
    done(std::nullopt);
    return;
  }
  m_ops->offerReceive(m_primaryOffer, mime->c_str(), pipeFds[1]);
  close(pipeFds[1]);
  pipe_io::readPipeAsync(
      pipeFds[0], kMaxSelectionBackupBytes, std::weak_ptr<void>(m_alive),
      [done = std::move(done)](pipe_io::ReadResult read) {
        done(read.ok() && !read.bytes.empty() ? std::optional(std::move(read.bytes)) : std::nullopt);
      }
  );
}

void ClipboardService::handleDeviceFinished() { cleanup(); }

void ClipboardService::handleSourceSend(void* source, const char* mimeType, int fd) {
  const auto it = std::ranges::find(m_outgoingSources, source, &OutgoingSource::source);
  if (it != m_outgoingSources.end() && mimeType != nullptr) {
    const auto mimeIt = std::ranges::find(it->mimeTypes, std::string_view(mimeType));
    if (mimeIt != it->mimeTypes.end() && *mimeIt == kPasswordHintMimeTypes.front()) {
      // The hint's own payload is the word "secret", never the text it marks.
      static const auto kSecret =
          std::make_shared<const std::vector<std::uint8_t>>(std::vector<std::uint8_t>{'s', 'e', 'c', 'r', 'e', 't'});
      if (queueOutgoingWrite(source, fd, kSecret)) {
        return;
      }
    } else if (mimeIt != it->mimeTypes.end() && *mimeIt == file_transfer::kMime && fd >= 0) {
      const bool files = it->data != nullptr && it->mimeTypes.front() == uri::kUriListMime;
      file_transfer::key(
          files ? std::string(it->data->begin(), it->data->end()) : std::string(),
          [fd](const std::string& key) { pipe_io::sendBytes(fd, key); }
      );
      return;
    } else if (mimeIt != it->mimeTypes.end() && it->data != nullptr) {
      const bool derived = it->mimeTypes.front() == uri::kUriListMime && *mimeIt != uri::kUriListMime;
      if (queueOutgoingWrite(source, fd, derived ? copiedFilesAs(*mimeIt, *it->data) : it->data)) {
        return;
      }
    } else if (mimeIt != it->mimeTypes.end() && it->imageOffer != 0 && fd >= 0) {
      it->waiting.push_back(fd);
      return;
    }
  }
  if (fd >= 0) {
    close(fd);
  }
}

void ClipboardService::handleSourceCancelled(void* source) {
  const auto it = std::ranges::find(m_outgoingSources, source, &OutgoingSource::source);
  if (it == m_outgoingSources.end()) {
    return;
  }

  if (m_ops != nullptr && it->source != nullptr) {
    m_ops->destroySource(it->source);
  }
  for (auto& write : m_activeWrites) {
    if (write.source == source) {
      write.source = nullptr;
    }
  }
  closeWaiting(*it);
  m_outgoingSources.erase(it);
}

const ClipboardService::OfferState* ClipboardService::findOffer(void* offer) const {
  const auto it = std::ranges::find(m_offers, offer, &OfferState::offer);
  return it != m_offers.end() ? &*it : nullptr;
}

ClipboardService::OfferState* ClipboardService::findOffer(void* offer) {
  const auto it = std::ranges::find(m_offers, offer, &OfferState::offer);
  return it != m_offers.end() ? &*it : nullptr;
}

void ClipboardService::destroyOffer(void* offer) {
  if (offer == nullptr || m_ops == nullptr) {
    return;
  }

  const auto it = std::ranges::find(m_offers, offer, &OfferState::offer);
  if (it == m_offers.end()) {
    return;
  }

  m_ops->destroyOffer(offer);
  m_offers.erase(it);
}

void ClipboardService::clearOffers() {
  if (m_ops != nullptr) {
    for (auto& offer : m_offers) {
      if (offer.offer != nullptr) {
        m_ops->destroyOffer(offer.offer);
      }
    }
  }
  m_offers.clear();
}

void ClipboardService::cancelActiveRead() {
  closeFd(m_activeRead.fd);
  if (m_activeRead.sensitive) {
    util::secureWipe(m_activeRead.buffer.data(), m_activeRead.buffer.size());
  }
  m_activeRead.buffer.clear();
  m_activeRead.mimeType.clear();
  m_activeRead.offeredMimeTypes.clear();
  m_activeRead.offer = nullptr;
  m_activeRead.sensitive = false;
}

void ClipboardService::cancelActiveWrites() {
  for (auto& write : m_activeWrites) {
    closeFd(write.fd);
  }
  m_activeWrites.clear();
}

bool ClipboardService::startReceive(void* offer) {
  if (m_ops == nullptr) {
    return false;
  }

  const OfferState* state = findOffer(offer);
  if (state == nullptr) {
    return false;
  }

  // A password-hinted selection is still read so it can be pasted into shell
  // text fields; finishRead keeps it out of history and adoption. Only its text
  // flavour is useful for that.
  const bool sensitive = selectionAdvertisesPasswordHint(state->mimeTypes);
  const std::string mimeType = chooseMimeType(*state);
  if (mimeType.empty() || (sensitive && !isTextMimeType(mimeType))) {
    return false;
  }

  int pipeFds[2] = {-1, -1};
  if (pipe2(pipeFds, O_CLOEXEC | O_NONBLOCK) != 0) {
    return false;
  }

  m_ops->offerReceive(offer, mimeType.c_str(), pipeFds[1]);
  close(pipeFds[1]);

  m_activeRead.fd = pipeFds[0];
  m_activeRead.generation = m_nextPollGeneration++;
  m_activeRead.offer = offer;
  m_activeRead.mimeType = mimeType;
  m_activeRead.buffer.clear();
  m_activeRead.offeredMimeTypes = state->mimeTypes;
  m_activeRead.sensitive = sensitive;
  return true;
}

void ClipboardService::finishRead(bool discard) {
  const bool shouldStore = !discard && !m_activeRead.buffer.empty();
  const bool sensitive = m_activeRead.sensitive;
  const std::string mimeType = m_activeRead.mimeType;
  auto mimeTypes = std::move(m_activeRead.offeredMimeTypes);
  auto data = std::move(m_activeRead.buffer);
  const void* offer = m_activeRead.offer;

  cancelActiveRead();

  if (offer == m_selectionOffer) {
    destroyOffer(m_selectionOffer);
    m_selectionOffer = nullptr;
  }

  if (!shouldStore) {
    if (sensitive) {
      util::secureWipe(data.data(), data.size());
    }
    // handleSelection cleared the live text without notifying, expecting this
    // read to report the new content.
    notifyChanged();
    return;
  }

  // Paste follows the live selection whatever history makes of it below.
  if (isTextMimeType(mimeType)) {
    setSelectionText(std::string(data.begin(), data.end()));
  }

  if (sensitive) {
    kLog.debug("keeping clipboard selection out of history: password-hint MIME advertised");
    util::secureWipe(data.data(), data.size());
    notifyChanged();
    return;
  }
  // Paste and scripts follow the live text, so a selection history declines to
  // keep still has to be reported.
  const std::uint64_t serialBefore = m_changeVersion;

  // A selection too large to hold is simply not backed up; the reset in
  // handleSelection already dropped the previous one, so nothing stale can be
  // adopted in its place.
  if (m_keepFromClosedApps && data.size() > kMaxSelectionBackupBytes) {
    kLog.debug("selection of {} bytes is too large to keep for adoption", data.size());
  }

  ClipboardEntry entry;
  if (m_keepFromClosedApps && data.size() <= kMaxSelectionBackupBytes) {
    // One buffer for the backup, the history entry and, after a copy by the shell itself, its paste: it can be large.
    const auto own = std::ranges::find_if(m_outgoingSources, [&data](const OutgoingSource& outgoing) {
      return outgoing.data != nullptr && *outgoing.data == data;
    });
    const auto copy = wipedOnRelease(std::move(data));
    const auto payload = own != m_outgoingSources.end() ? own->data : copy;
    m_selectionBackup = SelectionBackup{
        .mimeTypes = mimeTypesForPayload(mimeType),
        .dataMimeType = mimeType,
        .data = payload,
    };

    if (payload->size() > maxEntryBytesFor(mimeType)) {
      // History would drop it: only the backup keeps it.
      notifyChanged();
      return;
    }
    entry.data = ClipboardBytes(payload);
  } else {
    entry.data = ClipboardBytes(std::move(data));
  }

  entry.storageId = generateStorageId();
  if (!std::ranges::contains(mimeTypes, mimeType)) {
    mimeTypes.push_back(mimeType);
  }
  const auto sameTypes = std::ranges::find_if(m_history, [&](const ClipboardEntry& e) { return *e.mimeTypes == mimeTypes; });
  entry.mimeTypes = sameTypes != m_history.end()
      ? sameTypes->mimeTypes
      : std::make_shared<const std::vector<std::string>>(std::move(mimeTypes));
  entry.dataMimeType = mimeType;
  entry.byteSize = entry.data.size();
  entry.payloadLoaded = true;
  entry.capturedAt = std::chrono::system_clock::now();
  entry.timestamp = std::chrono::steady_clock::now();
  entry.textPreview = previewText(mimeType, entry.data.span());

  addToHistory(std::move(entry));
  if (m_changeVersion == serialBefore) {
    notifyChanged();
  }
}

void ClipboardService::addToHistory(ClipboardEntry entry) {
  if (entry.byteSize == 0) {
    entry.byteSize = entry.data.size();
  }

  if (entry.byteSize == 0) {
    return;
  }

  if (!entry.data.empty() && (isTextMimeType(entry.dataMimeType) || entry.isFiles()) && isEmptyTextPayload(entry.data.span())) {
    return;
  }

  if (entry.storageId.empty()) {
    entry.storageId = generateStorageId();
  }
  if (entry.textPreview.empty() && !entry.data.empty()) {
    entry.textPreview = previewText(entry.dataMimeType, entry.data.span());
  }
  if (entry.contentHash == 0 && !entry.data.empty()) {
    entry.contentHash = contentHash(entry.data.span());
  }

  if (!m_historyRetention) {
    // History is disabled: retain only the latest capture in memory and never
    // persist. Ignore the self-copy echo of unchanged content to avoid
    // needless churn.
    if (!m_history.empty()
        && !entry.data.empty()
        && m_history.front().byteSize == entry.byteSize
        && m_history.front().data == entry.data
        && m_history.front().dataMimeType == entry.dataMimeType) {
      return;
    }
    m_history.clear();
    m_historyBytes = entry.byteSize;
    m_history.push_back(std::move(entry));
    ++m_changeVersion;
    notifyChanged();
    return;
  }

  // Pinned entries form a contiguous block at the front; new captures join the
  // top of the unpinned region just below it.
  const std::size_t insertAt = pinnedCount(m_history);

  // Dedup against the most recent capture (the first unpinned entry) and
  // against every pinned entry. The latter matters because copying/actioning a
  // pinned entry echoes its content back as a fresh selection, which would
  // otherwise reappear as a duplicate unpinned entry at the top.
  if (!entry.data.empty()) {
    // An unloaded entry compares by hash; one from a manifest without hashes (0) is not a duplicate.
    auto matchesExisting = [&](const ClipboardEntry& current) {
      const bool samePayload = current.byteSize == entry.byteSize
          && (current.payloadLoaded ? current.data == entry.data
                                    : current.contentHash != 0 && current.contentHash == entry.contentHash);
      const bool sameMime = current.dataMimeType == entry.dataMimeType;
      const bool equivalentText = isTextMimeType(current.dataMimeType) && isTextMimeType(entry.dataMimeType);
      return samePayload && (sameMime || equivalentText);
    };

    for (std::size_t i = 0; i < insertAt && i < m_history.size(); ++i) {
      if (matchesExisting(m_history[i])) {
        return;
      }
    }
    if (insertAt < m_history.size() && matchesExisting(m_history[insertAt])) {
      return;
    }
  }

  const std::size_t entryBytes = entry.byteSize;
  if (entryBytes > maxEntryBytesFor(entry.dataMimeType)) {
    return;
  }

  const std::string storageId = entry.storageId;
  insertNewest(m_history, std::move(entry));
  m_historyBytes += entryBytes;
  auto dropped = trimHistoryToBudget();

  ++m_changeVersion;
  // Trimming can take the entry that was just inserted straight back out, when
  // that entry alone does not fit the budget, so the slot cannot be indexed
  // unconditionally afterwards.
  const bool entryKept = insertAt < m_history.size() && m_history[insertAt].storageId == storageId;
  const bool persisted = entryKept
      ? persistChange(Added{.row = savedRow(m_history[insertAt]), .dropped = std::move(dropped)}, &m_history[insertAt])
      : persistHistory();
  if (persisted && entryKept) {
    m_evictAfterWrite.insert(storageId);
  }
  const std::string latestMime =
      !entryKept || m_history[insertAt].mimeTypes->empty() ? "" : m_history[insertAt].mimeTypes->front();
  kLog.debug("clipboard history size={} entries={} latest_mime={}", m_historyBytes, m_history.size(), latestMime);
  notifyChanged();
}

bool ClipboardService::readLegacyHistory(std::deque<ClipboardEntry>& entries) {
  std::ifstream file(legacyManifestPath(), std::ios::binary | std::ios::ate);
  if (!file.is_open()) {
    kLog.warn("failed to open legacy clipboard manifest");
    return false;
  }
  const auto manifestSize = file.tellg();
  if (manifestSize <= 0 || static_cast<std::uintmax_t>(manifestSize) > kMaxManifestBytes) {
    kLog.warn("legacy clipboard manifest has an invalid size");
    return false;
  }

  std::vector<std::uint8_t> contents(static_cast<std::size_t>(manifestSize));
  file.seekg(0);
  file.read(reinterpret_cast<char*>(contents.data()), manifestSize);
  if (!file.good()) {
    kLog.warn("failed to read legacy clipboard manifest");
    return false;
  }

  EntryParser parser;
  std::string journalId;
  if (!parseManifest(contents, true, parser, entries, journalId)) {
    kLog.warn("legacy clipboard manifest is invalid");
    return false;
  }
  for (auto& entry : entries) {
    if (!loadLegacyEntryPayload(entry) || entry.data.size() != entry.byteSize) {
      kLog.warn("failed to read legacy clipboard payload {}", entry.storageId);
      return false;
    }
    entry.contentHash = contentHash(entry.data.span());
  }
  return true;
}

void ClipboardService::migrateLegacyHistory(std::deque<ClipboardEntry> entries) {
  // Without retention the legacy entries are encrypted but not shown.
  bool queued = false;
  if (m_historyRetention) {
    mergePersistedHistory(std::move(entries));
    trimHistoryToBudget();
    ++m_changeVersion;
    notifyChanged();
    queued = persistHistory();
  } else {
    queued = persistEntries(entries);
  }
  if (queued) {
    removeLegacyAfterWrite();
  }
}

void ClipboardService::removeLegacyAfterWrite() {
  const auto pending = m_pendingWrites;
  const std::uint64_t generation = writeGeneration();
  postStorageJob<bool>(
      [pending, generation] {
        {
          // The plaintext goes only after the encrypted write queued before this job landed.
          const std::lock_guard lock(pending->mutex);
          if (pending->generation != generation || pending->failed) {
            return legacyStorageRemains();
          }
        }
        if (!removeLegacyStorage()) {
          kLog.warn("legacy clipboard plaintext cleanup is incomplete");
        } else {
          kLog.info("migrated clipboard history to encrypted storage");
        }
        return legacyStorageRemains();
      },
      [this](bool remains) { setPersistenceState(m_persistenceState, remains); }
  );
}

bool ClipboardService::parseManifest(
    std::span<const std::uint8_t> contents, bool legacy, EntryParser& parser, std::deque<ClipboardEntry>& entries,
    std::string& journalId
) {
  try {
    const nlohmann::json json = nlohmann::json::parse(contents.begin(), contents.end());
    if (!json.is_object() || !json.contains("entries") || !json.at("entries").is_array()) {
      return false;
    }
    for (const auto& item : json.at("entries")) {
      auto entry = parser.parse(item, legacy);
      if (!entry) {
        return false;
      }
      entries.push_back(std::move(*entry));
    }
    journalId = json.value("journal", "");

    std::ranges::stable_partition(entries, [](const ClipboardEntry& entry) { return entry.pinned; });
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

nlohmann::json ClipboardService::rowJson(const SavedRow& row) {
  return {
      {"id", row.id},
      {"mime_types", *row.mimeTypes},
      {"data_mime_type", row.dataMimeType},
      {"text_preview", row.textPreview},
      {"byte_size", row.byteSize},
      {"captured_at_ms", row.capturedAtMs},
      {"pinned", row.pinned},
      {"hash", row.hash},
  };
}

nlohmann::json ClipboardService::changeJson(const HistoryChange& change) {
  struct {
    nlohmann::json operator()(const Added& added) const {
      return {{"add", rowJson(added.row)}, {"drop", added.dropped}};
    }
    nlohmann::json operator()(const MadeNewest& newest) const {
      return {{"newest", newest.id}, {"captured_at_ms", newest.capturedAtMs}};
    }
    nlohmann::json operator()(const PinChanged& pin) const { return {{"pin", pin.id}, {"pinned", pin.pinned}}; }
  } const toJson;
  return std::visit(toJson, change);
}

bool ClipboardService::applyChange(
    std::span<const std::uint8_t> record, EntryParser& parser, std::deque<ClipboardEntry>& entries
) {
  try {
    const nlohmann::json json = nlohmann::json::parse(record.begin(), record.end());
    const auto find = [&entries](const std::string& id) { return std::ranges::find(entries, id, &ClipboardEntry::storageId); };
    const auto indexOf = [&entries](auto it) { return static_cast<std::size_t>(it - entries.begin()); };
    if (json.contains("add")) {
      auto entry = parser.parse(json.at("add"), false);
      if (!entry || entry->pinned) {
        return false;
      }
      insertNewest(entries, std::move(*entry));
      for (const auto& id : json.at("drop").get<std::vector<std::string>>()) {
        if (const auto it = find(id); it != entries.end()) {
          entries.erase(it);
        }
      }
      return true;
    }
    if (json.contains("newest")) {
      const std::chrono::milliseconds capturedAt(json.at("captured_at_ms").get<std::int64_t>());
      const auto it = find(json.at("newest").get<std::string>());
      if (it == entries.end() || it->pinned) {
        return false;
      }
      makeNewest(entries, indexOf(it), std::chrono::system_clock::time_point(capturedAt));
      return true;
    }
    const bool pinned = json.at("pinned").get<bool>();
    const auto it = find(json.at("pin").get<std::string>());
    if (it == entries.end() || it->pinned == pinned) {
      return false;
    }
    changePin(entries, indexOf(it), pinned);
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

void ClipboardService::mergePersistedHistory(std::deque<ClipboardEntry> entries) {
  std::unordered_set<std::string> activeIds;
  activeIds.reserve(m_history.size() + entries.size());
  for (const auto& entry : m_history) {
    activeIds.insert(entry.storageId);
  }

  for (auto& entry : entries) {
    if (!activeIds.insert(entry.storageId).second) {
      continue;
    }
    m_historyBytes += entry.byteSize;
    if (entry.pinned) {
      m_history.insert(m_history.begin() + static_cast<std::ptrdiff_t>(pinnedCount(m_history)), std::move(entry));
    } else {
      m_history.push_back(std::move(entry));
    }
  }
}

bool ClipboardService::removeLegacyStorage() {
  namespace fs = std::filesystem;

  std::error_code ec;
  const fs::path entriesDir(entriesDirectory());
  // The encrypted history is on the disk before the plaintext goes.
  if (legacyStorageRemains()) {
    if (fs::exists(entriesDir, ec)) {
      for (const auto& entry : fs::directory_iterator(entriesDir, ec)) {
        if (entry.is_regular_file(ec) && entry.path().extension() != ".bin"
            && !andromeda::syncPublishedPath(entry.path())) {
          return false;
        }
      }
    }
    for (const fs::path& path : {entriesDir, fs::path(manifestPath()), fs::path(stateDirectory())}) {
      if (fs::exists(path, ec) && !andromeda::syncPublishedPath(path)) {
        return false;
      }
    }
  }
  if (fs::exists(entriesDir, ec)) {
    for (const auto& entry : fs::directory_iterator(entriesDir, ec)) {
      if (entry.is_regular_file(ec) && entry.path().extension() == ".bin") {
        fs::remove(entry.path(), ec);
      }
      if (ec) {
        return false;
      }
    }
  }
  if (ec) {
    return false;
  }
  fs::remove(legacyManifestPath(), ec);
  return !ec;
}

template <typename Result>
void ClipboardService::postStorageJob(std::function<Result()> work, std::function<void(Result)> done) {
  const auto pending = m_pendingWrites;
  {
    const std::lock_guard lock(pending->mutex);
    ++pending->count;
  }
  ++m_storageJobs;
  SharedWorker::instance().post<Result>(
      m_alive,
      [pending, work = std::move(work)] {
        Result result = work();
        {
          const std::lock_guard lock(pending->mutex);
          --pending->count;
        }
        pending->finished.notify_all();
        return result;
      },
      [this, done = std::move(done)](Result result) {
        --m_storageJobs;
        done(std::move(result));
      }
  );
}

std::uint64_t ClipboardService::writeGeneration() const {
  const std::lock_guard lock(m_pendingWrites->mutex);
  return m_pendingWrites->generation;
}

bool ClipboardService::canPersist() const {
  return m_historyRetention && m_dataKey != nullptr && m_storeRead;
}

bool ClipboardService::persistHistory() {
  if (!canPersist()) {
    return false;
  }
  // The write replaces everything that is saved, so a clear has nothing left to take.
  m_savedClear = SavedClear::None;
  return persistEntries(m_history);
}

std::int64_t ClipboardService::capturedAtMs(const ClipboardEntry& entry) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(entry.capturedAt.time_since_epoch()).count();
}

ClipboardService::SavedRow ClipboardService::savedRow(const ClipboardEntry& entry) {
  return {
      .id = entry.storageId,
      .mimeTypes = entry.mimeTypes,
      .dataMimeType = entry.dataMimeType,
      .textPreview = entry.textPreview,
      .byteSize = entry.byteSize,
      .capturedAtMs = capturedAtMs(entry),
      .pinned = entry.pinned,
      .hash = entry.contentHash,
  };
}

void ClipboardService::takePayload(ClipboardEntry& entry, std::vector<PayloadWrite>& payloads) {
  // A payload never changes after capture: write it once.
  if (!entry.payloadLoaded || entry.data.empty() || entry.payloadOnDisk) {
    return;
  }
  payloads.push_back(
      {.storageId = entry.storageId, .path = payloadPathForId(entry.storageId), .data = entry.data, .synced = entry.pinned}
  );
  entry.payloadOnDisk = true;
  m_queuedPayloads.insert(entry.storageId);
}

bool ClipboardService::persistEntries(std::deque<ClipboardEntry>& entries) {
  namespace fs = std::filesystem;

  std::unordered_set<std::string> activeStorageIds;
  // Plain rows on the main thread; JSON building and dumping run on the worker (tens of ms at 10000 entries).
  std::vector<SavedRow> rows;
  rows.reserve(entries.size());
  activeStorageIds.reserve(entries.size());
  bool namesPin = false;
  std::vector<std::string> pins;
  for (auto& entry : entries) {
    if (entry.storageId.empty()) {
      entry.storageId = generateStorageId();
    }
    if (!isValidStorageId(entry.storageId)) {
      kLog.warn("failed to persist clipboard history: invalid clipboard storage id");
      return false;
    }
    activeStorageIds.insert(entry.storageId);
    rows.push_back(savedRow(entry));
    namesPin = namesPin || entry.pinned;
    if (entry.pinned && m_unsyncedPins.contains(entry.storageId)) {
      pins.push_back(entry.storageId);
    }
  }
  // An index that keeps a pin, or takes the last one out, is on the disk before the save counts.
  const bool hadPins = std::exchange(m_savedPins, namesPin);
  const bool pinsAtStake = namesPin || hadPins;
  std::vector<PayloadWrite> payloads;
  for (auto& entry : entries) {
    takePayload(entry, payloads);
  }

  m_journal = Journal{
      .at = std::make_shared<clipboard_journal::Position>(clipboard_journal::Position{.id = clipboard_journal::newId()})
  };
  queueWrite(
      std::move(payloads), std::move(pins), m_journal->at,
      [key = m_dataKey, rows = std::move(rows), activeStorageIds = std::move(activeStorageIds), at = m_journal->at,
       manifest = fs::path(manifestPath()), journal = fs::path(journalPath()), pinsAtStake] {
        nlohmann::json manifestEntries = nlohmann::json::array();
        for (const SavedRow& row : rows) {
          manifestEntries.push_back(rowJson(row));
        }
        const std::string content = jsonText(nlohmann::json{{"entries", manifestEntries}, {"journal", at->id}}, 2);
        // The journal holds changes that the old index lacks: the new index is safe on disk before it goes.
        std::error_code ec;
        const bool synced = pinsAtStake || fs::exists(journal, ec);
        if (!security::writeEncryptedFile(
                manifest, std::span(reinterpret_cast<const std::uint8_t*>(content.data()), content.size()), *key,
                security::EncryptionContext{.purpose = std::string(kManifestPurpose), .objectId = "index"}, synced
            )) {
          throw std::runtime_error("failed to write clipboard manifest");
        }
        fs::remove(journal, ec);
        if (ec) {
          throw std::runtime_error("failed to remove the old clipboard journal");
        }
        if (!removeUnlistedPayloads(activeStorageIds)) {
          throw std::runtime_error("failed to remove unlisted clipboard payloads");
        }
      }
  );
  return true;
}

bool ClipboardService::persistChange(HistoryChange change, ClipboardEntry* added) {
  if (!canPersist()) {
    return false;
  }
  if (!m_journal || m_journal->records >= kMaxJournalRecords || m_journal->bytes >= kMaxJournalBytes) {
    return persistHistory();
  }

  std::vector<PayloadWrite> payloads;
  if (added != nullptr) {
    takePayload(*added, payloads);
  }
  std::vector<std::string> droppedPaths;
  if (const auto* add = std::get_if<Added>(&change)) {
    for (const auto& id : add->dropped) {
      droppedPaths.push_back(payloadPathForId(id));
    }
  }
  const auto* pin = std::get_if<PinChanged>(&change);
  const bool pinRecord = pin != nullptr;
  std::vector<std::string> pins;
  if (pin != nullptr && m_unsyncedPins.contains(pin->id)) {
    pins.push_back(pin->id);
  }
  ++m_journal->records;
  queueWrite(
      std::move(payloads), std::move(pins), m_journal->at,
      [key = m_dataKey, change = std::move(change), droppedPaths = std::move(droppedPaths), at = m_journal->at,
       manifest = std::filesystem::path(manifestPath()), journal = std::filesystem::path(journalPath()), pinRecord] {
        const std::string content = jsonText(changeJson(change));
        // The index that names this journal may not have been synced, and without it the record is lost.
        if (pinRecord && !andromeda::syncPublishedPath(manifest)) {
          throw std::runtime_error("failed to sync the clipboard manifest");
        }
        if (!clipboard_journal::append(
                journal, *key, *at, std::span(reinterpret_cast<const std::uint8_t*>(content.data()), content.size())
            )) {
          throw std::runtime_error("failed to append to the clipboard journal");
        }
        if (pinRecord
            && (!andromeda::syncPublishedPath(journal) || !andromeda::syncPublishedPath(journal.parent_path()))) {
          throw std::runtime_error("failed to sync the clipboard journal");
        }
        for (const auto& path : droppedPaths) {
          std::error_code ec;
          std::filesystem::remove(path, ec); // one that stays goes at the next open, as unlisted
        }
      }
  );
  return true;
}

void ClipboardService::queueWrite(
    std::vector<PayloadWrite> payloads, std::vector<std::string> pins,
    std::shared_ptr<const clipboard_journal::Position> journal, std::function<void()> save
) {
  // Runs on SharedWorker: touches only its own copies, and the journal's position, which only these jobs use.
  const auto pending = m_pendingWrites;
  const std::uint64_t generation = writeGeneration();
  auto write = [pending, generation, key = m_dataKey, payloads = std::move(payloads), pins = std::move(pins),
                journal = std::move(journal), save = std::move(save), stateDir = stateDirectory(),
                entriesDir = std::filesystem::path(entriesDirectory())]() -> PersistResult {
    PersistResult result;
    result.generation = generation;
    result.journal = journal;
    for (const auto& payload : payloads) {
      result.payloadIds.push_back(payload.storageId);
    }
    const auto skip = [&pending, generation] {
      const std::lock_guard lock(pending->mutex);
      return pending->generation != generation || pending->failed;
    };
    const auto startedAt = std::chrono::steady_clock::now();
    try {
      if (skip()) {
        throw std::runtime_error("cancelled, or an earlier clipboard write failed");
      }
      ensurePrivateDirectory(stateDir);
      ensurePrivateDirectory(entriesDir);
      for (const auto& payload : payloads) {
        if (skip()) {
          throw std::runtime_error("cancelled");
        }
        if (!security::writeEncryptedFile(
                payload.path, payload.data, *key,
                security::EncryptionContext{.purpose = std::string(kPayloadPurpose), .objectId = payload.storageId},
                payload.synced
            )) {
          throw std::runtime_error("failed to write clipboard payload");
        }
        result.payloadBytes += payload.data.size();
      }
      if (skip()) {
        throw std::runtime_error("cancelled");
      }
      // A pinned clip is on the disk before anything names it as pinned.
      for (const auto& id : pins) {
        const std::filesystem::path path = entriesDir / (id + ".enc");
        std::error_code ec;
        if (std::filesystem::exists(path, ec) && !andromeda::syncPublishedPath(path)) {
          throw std::runtime_error("failed to sync a pinned clipboard payload");
        }
      }
      if (!pins.empty() && !andromeda::syncPublishedPath(entriesDir)) {
        throw std::runtime_error("failed to sync the clipboard payload directory");
      }
      result.pinIds = pins;
      save();
      result.journalBytes = journal->bytes;
      result.ok = true;
    } catch (const std::exception& e) {
      result.error = e.what();
      const std::lock_guard lock(pending->mutex);
      if (pending->generation == generation) {
        pending->failed = true;
      }
    }
    result.elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startedAt).count();
    return result;
  };

  postStorageJob<PersistResult>(std::move(write), [this](PersistResult result) { finishPersist(result); });
}

void ClipboardService::finishPersist(const PersistResult& result) {
  kLog.debug(
      "clipboard history write: {} payloads, {} KiB, {} ms off the main thread", result.payloadIds.size(),
      result.payloadBytes / 1024, result.elapsedMs
  );
  {
    const std::lock_guard lock(m_pendingWrites->mutex);
    if (result.generation != m_pendingWrites->generation) {
      // cancelPendingWrites() already returned these payloads to "unwritten".
      return;
    }
  }
  if (!result.ok) {
    kLog.warn("failed to persist clipboard history: {}", result.error);
    // The writes queued behind it skip too. Without a journal the next one is the whole index, and it runs.
    cancelPendingWrites();
    return;
  }
  const auto inJob = [&result](const std::string& id) {
    return std::ranges::find(result.payloadIds, id) != result.payloadIds.end();
  };
  for (const auto& id : result.payloadIds) {
    m_queuedPayloads.erase(id);
  }
  for (const auto& id : result.pinIds) {
    m_unsyncedPins.erase(id);
  }
  if (m_journal && m_journal->at == result.journal) {
    m_journal->bytes = result.journalBytes;
  }
  m_storageKeyProvider.noteEncryptedDataExists();
  for (auto& entry : m_history) {
    // Under a hold the payload stays; the last hold evicts it.
    if (inJob(entry.storageId) && m_evictAfterWrite.erase(entry.storageId) > 0 && m_payloadHold.expired()) {
      evictPayloadData(entry);
    }
  }
  std::erase_if(m_evictAfterWrite, [this](const std::string& id) {
    return std::ranges::none_of(m_history, [&id](const ClipboardEntry& entry) { return entry.storageId == id; });
  });
}

void ClipboardService::cancelPendingWrites() {
  {
    const std::lock_guard lock(m_pendingWrites->mutex);
    ++m_pendingWrites->generation;
    m_pendingWrites->failed = false;
  }
  m_journal.reset();
  m_savedPins = true; // a write that did not land can have left pins in the saved index
  for (auto& entry : m_history) {
    if (m_queuedPayloads.contains(entry.storageId)) {
      entry.payloadOnDisk = false;
    }
  }
  m_queuedPayloads.clear();
}

void ClipboardService::drainPendingWrites() {
  std::unique_lock lock(m_pendingWrites->mutex);
  if (!m_pendingWrites->finished.wait_for(lock, std::chrono::seconds(10), [this] {
        return m_pendingWrites->count == 0;
      })) {
    kLog.warn("clipboard history writes still pending after 10 s");
  }
}

std::vector<std::string> ClipboardService::trimHistoryToBudget() {
  std::vector<std::string> dropped;
  // Pinned entries are exempt from the budget and do not count toward it.
  // Only the unpinned tail is trimmed; since the pinned block is contiguous at
  // the front, the back is always unpinned while any unpinned entry remains.
  std::size_t unpinnedCount = 0;
  std::size_t unpinnedBytes = 0;
  for (const auto& entry : m_history) {
    if (!entry.pinned) {
      ++unpinnedCount;
      unpinnedBytes += entry.byteSize;
    }
  }

  const auto eraseAt = [this, &unpinnedCount, &unpinnedBytes, &dropped](std::size_t index) {
    const std::size_t removedBytes = m_history[index].byteSize;
    dropped.push_back(m_history[index].storageId);
    unpinnedBytes -= removedBytes;
    --unpinnedCount;
    m_historyBytes = m_historyBytes >= removedBytes ? m_historyBytes - removedBytes : 0;
    m_history.erase(m_history.begin() + static_cast<std::ptrdiff_t>(index));
  };

  // Oldest first, since entries are inserted at the front of the unpinned run.
  const auto oldestUnpinnedImage = [this] -> std::optional<std::size_t> {
    for (std::size_t i = m_history.size(); i-- > 0;) {
      if (!m_history[i].pinned && m_history[i].isImage()) {
        return i;
      }
    }
    return std::nullopt;
  };

  while (!m_history.empty() && !m_history.back().pinned) {
    // Too many items is about how far back the history reaches, so it drops the
    // oldest whatever it is.
    if (unpinnedCount > m_maxHistoryEntries) {
      eraseAt(m_history.size() - 1);
      continue;
    }

    // Byte pressure is a different problem with a different cause: text entries
    // are kilobytes, so the budget is only ever exhausted by images. Dropping
    // the oldest image instead of the oldest entry keeps a screenshot from
    // evicting a day of copied snippets. Falls back to the oldest entry when no
    // unpinned image is left, so this always terminates.
    if (unpinnedBytes > m_maxHistoryBytes) {
      eraseAt(oldestUnpinnedImage().value_or(m_history.size() - 1));
      continue;
    }

    break;
  }
  return dropped;
}

bool ClipboardService::loadLegacyEntryPayload(ClipboardEntry& entry) {
  if (!isValidStorageId(entry.storageId)
      || entry.byteSize == 0
      || entry.byteSize > maxEntryBytesFor(entry.dataMimeType)) {
    return false;
  }
  std::ifstream file(legacyPayloadPathForId(entry.storageId), std::ios::binary | std::ios::ate);
  if (!file.is_open()) {
    return false;
  }
  const auto size = file.tellg();
  if (size <= 0
      || static_cast<std::uintmax_t>(size) > maxEntryBytesFor(entry.dataMimeType)
      || static_cast<std::size_t>(size) != entry.byteSize) {
    return false;
  }

  std::vector<std::uint8_t> bytes(entry.byteSize);
  file.seekg(0);
  file.read(reinterpret_cast<char*>(bytes.data()), size);
  if (!file.good()) {
    return false;
  }
  entry.data = ClipboardBytes(std::move(bytes));
  entry.payloadLoaded = true;
  if (entry.textPreview.empty()) {
    entry.textPreview = previewText(entry.dataMimeType, entry.data.span());
  }
  return true;
}

void ClipboardService::evictPayloadData(ClipboardEntry& entry) {
  if (entry.data.empty()) {
    return;
  }
  entry.data = {};
  entry.payloadLoaded = false;
}

std::string ClipboardService::stateDirectory() {
  const std::string dir = FileUtils::stateDir();
  if (!dir.empty()) {
    return dir + "/clipboard";
  }
  return "/tmp/andromeda-clipboard";
}

std::string ClipboardService::manifestPath() { return stateDirectory() + "/index.enc"; }

std::string ClipboardService::journalPath() { return stateDirectory() + "/index.log"; }

std::string ClipboardService::legacyManifestPath() { return stateDirectory() + "/index.json"; }

std::string ClipboardService::entriesDirectory() { return stateDirectory() + "/entries"; }

std::string ClipboardService::payloadPathForId(std::string_view storageId) {
  return entriesDirectory() + "/" + std::string(storageId) + ".enc";
}

std::string ClipboardService::legacyPayloadPathForId(std::string_view storageId) {
  return entriesDirectory() + "/" + std::string(storageId) + ".bin";
}

bool ClipboardService::isValidStorageId(std::string_view storageId) {
  return !storageId.empty() && storageId.size() <= 128 && std::ranges::all_of(storageId, [](char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
  });
}

std::string ClipboardService::generateStorageId() {
  const auto now =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
          .count();
  return std::to_string(now) + "-" + std::to_string(++gStorageCounter);
}

std::string ClipboardService::chooseMimeType(const OfferState& offer) const {
  const auto choose = [&offer](const auto& preferred) -> std::string {
    for (std::string_view mimeType : preferred) {
      const auto it = std::ranges::find(offer.mimeTypes, mimeType);
      if (it != offer.mimeTypes.end()) {
        return *it;
      }
    }
    return {};
  };

  // A file manager offers the paths as text too; a URI list without text is also files.
  const bool files = std::ranges::contains(offer.mimeTypes, uri::kUriListMime)
      && (std::ranges::contains(offer.mimeTypes, kCopiedFilesMimeType) || choose(kTextMimeTypes).empty());
  if (files) {
    return std::string(uri::kUriListMime);
  }
  if (std::string mimeType = choose(kTextMimeTypes); !mimeType.empty()) {
    return mimeType;
  }
  return choose(kImageMimeTypes);
}

bool ClipboardService::isTextMimeType(std::string_view mimeType) {
  return std::ranges::contains(kTextMimeTypes, mimeType);
}

bool ClipboardService::isEmptyTextPayload(std::span<const std::uint8_t> data) {
  bool sawContent = false;
  for (std::uint8_t byte : data) {
    if (byte == 0) {
      continue;
    }
    if (byte == ' ' || byte == '\n' || byte == '\r' || byte == '\t' || byte == '\f' || byte == '\v') {
      continue;
    }
    sawContent = true;
    break;
  }
  return !sawContent;
}

bool ClipboardService::queueOutgoingWrite(void* source, int fd, std::shared_ptr<const std::vector<std::uint8_t>> data) {
  if (fd < 0 || data == nullptr || data->empty()) {
    return false;
  }

  const int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
    kLog.warn("failed to make clipboard send fd nonblocking");
    return false;
  }

  m_activeWrites.push_back(
      ActiveWrite{
          .fd = fd,
          .generation = m_nextPollGeneration++,
          .source = source,
          .data = std::move(data),
          .offset = 0,
      }
  );
  drainOutgoingWrite(m_activeWrites.size() - 1);
  return true;
}

void ClipboardService::dispatchWriteEvents(int fd, std::uint64_t generation, short revents) {
  if (fd < 0 || revents == 0) {
    return;
  }

  const auto findWrite = [this, fd, generation] {
    return std::ranges::find_if(m_activeWrites, [fd, generation](const ActiveWrite& write) {
      return write.fd == fd && write.generation == generation;
    });
  };

  auto it = findWrite();
  if (it == m_activeWrites.end()) {
    return;
  }

  if ((revents & POLLOUT) != 0) {
    drainOutgoingWrite(static_cast<std::size_t>(it - m_activeWrites.begin()));
    it = findWrite();
  }

  if (it != m_activeWrites.end() && (revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
    closeActiveWrite(static_cast<std::size_t>(it - m_activeWrites.begin()));
  }
}

void ClipboardService::drainOutgoingWrite(std::size_t index) {
  if (index >= m_activeWrites.size()) {
    return;
  }

  auto& writeState = m_activeWrites[index];
  if (writeState.fd < 0 || writeState.data == nullptr) {
    closeActiveWrite(index);
    return;
  }

  const auto& data = *writeState.data;
  while (writeState.offset < data.size()) {
    const auto* bytes = reinterpret_cast<const char*>(data.data() + writeState.offset);
    const std::size_t remaining = data.size() - writeState.offset;
    const ssize_t written = write(writeState.fd, bytes, remaining);
    if (written > 0) {
      writeState.offset += static_cast<std::size_t>(written);
      continue;
    }
    if (written < 0 && errno == EINTR) {
      continue;
    }
    if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      return;
    }
    closeActiveWrite(index);
    return;
  }

  closeActiveWrite(index);
}

void ClipboardService::closeActiveWrite(std::size_t index) {
  if (index >= m_activeWrites.size()) {
    return;
  }
  closeFd(m_activeWrites[index].fd);
  if (index + 1 < m_activeWrites.size()) {
    m_activeWrites[index] = std::move(m_activeWrites.back());
  }
  m_activeWrites.pop_back();
}

std::string ClipboardService::buildTextPreview(std::span<const std::uint8_t> data) {
  const std::size_t limit = std::min<std::size_t>(data.size(), kPreviewBytes);
  // Forward-scan to find the last complete UTF-8 sequence within the byte limit.
  std::size_t safeSize = 0;
  std::size_t i = 0;
  while (i < limit) {
    const auto b = static_cast<uint8_t>(data[i]);
    std::size_t seqLen = 1;
    if ((b & 0x80) == 0)
      seqLen = 1;
    else if ((b & 0xE0) == 0xC0)
      seqLen = 2;
    else if ((b & 0xF0) == 0xE0)
      seqLen = 3;
    else if ((b & 0xF8) == 0xF0)
      seqLen = 4;
    if (i + seqLen > limit)
      break;
    safeSize = i + seqLen;
    i += seqLen;
  }
  std::string preview(reinterpret_cast<const char*>(data.data()), safeSize);
  std::ranges::replace(preview, '\n', ' ');
  std::ranges::replace(preview, '\r', ' ');
  std::ranges::replace(preview, '\t', ' ');
  return preview;
}

void ClipboardService::notifyChanged() const {
  if (m_changeCallback) {
    m_changeCallback();
  }
}

void ClipboardService::requestPrimaryText(std::function<void(std::optional<std::string>)> done) {
  if (PrimarySelection* primary = (m_primaryWayland != nullptr ? m_primaryWayland->primarySelection() : nullptr)) {
    primary->whenText(std::move(done));
  } else {
    done(std::nullopt);
  }
}
