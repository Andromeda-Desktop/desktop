#include "launcher/sticker_provider.h"

#include "clipboard/clipboard_service.h"
#include "i18n/i18n.h"
#include "net/http_client.h"
#include "net/uri.h"
#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"
#include "util/file_utils.h"
#include "util/string_utils.h"

#include <fstream>
#include <nlohmann/json.hpp>

namespace {
  constexpr auto kRefreshDelay = std::chrono::milliseconds(150);
  constexpr std::string_view kIdPrefix = "fluent-";
  constexpr std::size_t kMaxResults = 64;
  constexpr std::string_view kTreeUrl =
      "https://api.github.com/repos/microsoft/fluentui-emoji/git/trees/main?recursive=1";
  constexpr std::string_view kRawUrl = "https://raw.githubusercontent.com/microsoft/fluentui-emoji/main/";

  std::filesystem::path cacheRoot() {
    if (const std::string cache = xdg::cacheHome(); !cache.empty()) {
      return std::filesystem::path(cache) / "andromeda" / "stickers";
    }
    return std::filesystem::path(xdg::runtimeDir()) / "andromeda" / "stickers";
  }
} // namespace

StickerProvider::StickerProvider(HttpClient* http, ClipboardService* clipboard)
    : m_http(http), m_clipboard(clipboard), m_cacheDir(cacheRoot()) {}

std::string StickerProvider::displayName() const { return i18n::tr("launcher.providers.stickers.title"); }

// The index loads at startup, so opening the Stickers tab reads no file.
void StickerProvider::initialize() {
  if (std::filesystem::exists(m_cacheDir / "index.tsv")) {
    loadIndex();
  }
}

void StickerProvider::scheduleRefresh() const {
  // Images land one by one; refresh at most every kRefreshDelay so the grid does not rebuild per file.
  if (!m_refresh.active()) {
    m_refresh.start(kRefreshDelay, [this] {
      if (m_onResultsChanged) {
        m_onResultsChanged();
      }
    });
  }
}

void StickerProvider::loadIndex() const {
  m_indexRequested = true;
  const std::filesystem::path index = m_cacheDir / "index.tsv";
  if (std::ifstream in(index); in.is_open()) {
    std::string line;
    while (std::getline(in, line)) {
      if (const auto tab = line.find('\t'); tab != std::string::npos) {
        m_stickers.push_back({line.substr(0, tab), line.substr(tab + 1)});
      }
    }
    return;
  }
  // One listing of the repository finds every 3D image; each image downloads when a result first shows it.
  std::error_code ec;
  std::filesystem::create_directories(m_cacheDir, ec);
  HttpRequest request{.url = std::string(kTreeUrl), .headers = {"User-Agent: andromeda-shell"}};
  m_http->request(std::move(request), [this, alive = m_alive, index](const HttpResponse& response) {
    if (!*alive || !response.transportOk || response.status != 200) {
      return;
    }
    try {
      for (const auto& entry : nlohmann::json::parse(response.body).at("tree")) {
        const std::string path = entry.value("path", std::string());
        // assets/<Name>/3D/<file>.png, or assets/<Name>/Default/3D/<file>.png for skin-toned emoji.
        if (!path.starts_with("assets/") || !path.ends_with(".png")
            || (!path.contains("/Default/3D/") && path.find("/3D/") != path.find('/', 7))) {
          continue;
        }
        m_stickers.push_back({path.substr(7, path.find('/', 7) - 7), path});
      }
    } catch (const nlohmann::json::exception&) {
      m_stickers.clear();
      return;
    }
    std::string text;
    for (const Sticker& sticker : m_stickers) {
      text += sticker.name + '\t' + sticker.path + '\n';
    }
    andromeda::writeFileAsync(index, std::move(text));
    if (m_onResultsChanged) {
      m_onResultsChanged();
    }
  });
}

std::vector<LauncherResult> StickerProvider::query(std::string_view text) const {
  if (m_http == nullptr) {
    return {};
  }
  if (!m_indexRequested) {
    loadIndex();
  }
  const std::string lower = StringUtils::toLower(StringUtils::trim(text));
  const std::string section = i18n::tr("launcher.klipy.fluent");
  std::vector<LauncherResult> results;
  for (const Sticker& sticker : m_stickers) {
    if (results.size() >= kMaxResults) {
      break;
    }
    if (!lower.empty() && !StringUtils::toLower(sticker.name).contains(lower)) {
      continue;
    }
    const std::string file = sticker.path.substr(sticker.path.rfind('/') + 1);
    const std::filesystem::path local = m_cacheDir / file;
    LauncherResult r;
    r.id = std::string(kIdPrefix) + file;
    r.title = sticker.name;
    r.glyphName = "sticker";
    r.presentation = "sticker";
    r.category = section;
    std::error_code ec;
    if (m_local.contains(file) || (!m_downloads.contains(file) && std::filesystem::exists(local, ec))) {
      m_local.insert(file);
      r.iconPath = local.string();
    } else if (!m_downloads.contains(file)) {
      m_downloads.insert(file);
      const std::string url = std::string(kRawUrl) + uri::encodeComponent(sticker.path, "/");
      m_http->download(url, local, [this, alive = m_alive, file](bool ok) {
        if (*alive) {
          m_downloads.erase(file);
          if (ok) {
            m_local.insert(file);
          }
          scheduleRefresh();
        }
      });
    }
    results.push_back(std::move(r));
  }
  return results;
}

bool StickerProvider::activate(const LauncherResult& result) {
  auto png = FileUtils::readBinaryFile(result.iconPath);
  return m_clipboard != nullptr && m_clipboard->copyImagePng(std::move(png));
}
