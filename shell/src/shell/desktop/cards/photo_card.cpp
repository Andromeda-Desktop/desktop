#include "shell/desktop/cards/photo_card.h"

#include "core/files/directory_scanner.h"
#include "core/shared_worker.h"
#include "i18n/i18n.h"
#include "net/url_open.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/scene/node.h"
#include "shell/desktop/cards/card_color.h"
#include "shell/desktop/cards/photo_paint.h"
#include "ui/builders.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/style.h"
#include "util/file_utils.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <system_error>
#include <utility>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;

    struct ScanResult {
      bool isFolder = false;
      bool missing = false;
      std::vector<PhotoFile> files;
    };

    bool isSupportedPhotoFile(const std::filesystem::path& path) {
      if (DirectoryScanner::isImagePath(path)) {
        return true;
      }
      std::string ext = path.extension().string();
      std::ranges::transform(ext, ext.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
      return ext == ".svg";
    }

    ScanResult scanPhotoPath(const std::string& rawPath) {
      if (rawPath.empty()) {
        return {};
      }
      std::error_code ec;
      const std::filesystem::path path = FileUtils::expandUserPath(rawPath);
      const auto status = std::filesystem::status(path, ec);
      if (ec || status.type() == std::filesystem::file_type::not_found) {
        return {.missing = true};
      }
      if (std::filesystem::is_directory(status)) {
        ScanResult result{.isFolder = true};
        const auto itOpts = std::filesystem::directory_options::skip_permission_denied;
        for (const auto& entry : std::filesystem::directory_iterator(path, itOpts, ec)) {
          if (ec) {
            break;
          }
          std::error_code entryEc;
          if (!entry.is_regular_file(entryEc) || entryEc) {
            continue;
          }
          const std::filesystem::path& candidate = entry.path();
          if (DirectoryScanner::isHiddenName(candidate.filename().string())) {
            continue;
          }
          if (isSupportedPhotoFile(candidate)) {
            result.files.push_back({.path = candidate.string(), .modified = entry.last_write_time(entryEc)});
          }
        }
        std::ranges::sort(result.files, {}, &PhotoFile::path);
        return result;
      }
      if (std::filesystem::is_regular_file(status)) {
        return {.files = {{.path = path.string(), .modified = std::filesystem::last_write_time(path, ec)}}};
      }
      return {.missing = true};
    }

    std::string shapeKey(const PhotoShape& shape) {
      return std::visit(
          [](const auto& variant) -> std::string {
            using T = std::decay_t<decltype(variant)>;
            if constexpr (std::is_same_v<T, PhotoRounded>) {
              return std::format("rounded:{}", variant.radius);
            } else if constexpr (std::is_same_v<T, PhotoCircle>) {
              return "circle";
            } else if constexpr (std::is_same_v<T, PhotoArch>) {
              return std::format("arch:{}", variant.bottomRadius);
            } else if constexpr (std::is_same_v<T, PhotoPill>) {
              return "pill";
            } else {
              std::string out = "outline";
              for (const PhotoPoint& pt : variant.points) {
                out += std::format(":{},{}", pt.x, pt.y);
              }
              return out;
            }
          },
          shape
      );
    }

  } // namespace

  PhotoCard::PhotoCard(WidgetSize size, PhotoSettings settings, DirectoryWatcher* dirWatcher)
      : WidgetCard(size), m_settings(std::move(settings)), m_dirWatcher(dirWatcher) {}

  PhotoCard::~PhotoCard() { stopWatch(); }

  void PhotoCard::setPathWriter(PathWriter writer) { m_pathWriter = std::move(writer); }

  void PhotoCard::setPath(const std::string& path) {
    if (path == m_settings.path) {
      return;
    }
    m_settings.path = path;
    m_scannedPath.clear();
    m_scanDone = false;
    m_scanInFlight = false;
    m_scanDirty = false;
    m_isFolder = false;
    m_pathMissing = false;
    m_files.clear();
    m_failedPath.clear();
    m_current = {};
    m_scanRequest.cancel();
    stopWatch();
    requestUpdate();
  }

  bool PhotoCard::acceptDrop(const std::vector<std::filesystem::path>& paths) {
    for (const auto& candidate : paths) {
      std::error_code ec;
      const auto status = std::filesystem::status(candidate, ec);
      if (ec) {
        continue;
      }
      if (std::filesystem::is_directory(status) || (std::filesystem::is_regular_file(status) && isSupportedPhotoFile(candidate))) {
        const std::string chosen = candidate.string();
        setPath(chosen);
        if (m_pathWriter) {
          m_pathWriter(chosen);
        }
        return true;
      }
    }
    return false;
  }

  bool PhotoCard::applySetting(
      const std::string& key, const WidgetSettingValue& value,
      const std::unordered_map<std::string, WidgetSettingValue>& allSettings, Renderer& renderer
  ) {
    if (key == "path") {
      if (const auto* path = std::get_if<std::string>(&value)) {
        setPath(*path);
        return true;
      }
      return false;
    }
    return WidgetCard::applySetting(key, value, allSettings, renderer);
  }

  std::vector<Image*> PhotoCard::pictures() const {
    return m_state == PhotoState::Photo ? groundImages() : std::vector<Image*>{};
  }

  float PhotoCard::cornerRadius() const {
    const CardUnits units = cardUnits(size());
    if (m_state == PhotoState::Photo) {
      if (std::holds_alternative<PhotoCircle>(m_settings.shape)) {
        const float side = std::min(units.width, units.height);
        return Style::pillRadius(px(side), px(side));
      }
      if (std::holds_alternative<PhotoPill>(m_settings.shape)) {
        return units.width > units.height ? Style::pillRadius(px(units.width), px(units.height))
                                          : Style::pillRadius(px(units.width * kPillWidthRatio), px(units.height));
      }
    }
    return WidgetCard::cornerRadius();
  }

  float PhotoCard::groundInset() const { return m_state == PhotoState::Photo ? 0.0F : kGroundInset; }

  float PhotoCard::groundRadius() const {
    return m_state == PhotoState::Photo ? 0.0F : std::max(0.0F, cornerRadius() - groundInset());
  }

  void PhotoCard::build(Node& content) {
    m_emptyNode = content.addChild(ui::node({}));
    m_emptyNode->setHitTestVisible(false);
    m_dashedFrame = static_cast<Image*>(m_emptyNode->addChild(std::make_unique<Image>()));
    m_dashedFrame->setFit(ImageFit::Stretch);
    m_dashedFrame->setHitTestVisible(false);
    m_emptySymbol = static_cast<Glyph*>(m_emptyNode->addChild(std::make_unique<Glyph>()));
    m_emptySymbol->setHitTestVisible(false);
    m_emptyTitle = addText(*m_emptyNode);
    m_emptyLine = addText(*m_emptyNode);
  }

  void PhotoCard::beginScan() {
    if (m_settings.path.empty()) {
      return;
    }
    if (m_scanInFlight) {
      m_scanDirty = true;
      return;
    }
    m_scanInFlight = true;
    m_scanDirty = false;
    m_scannedPath = m_settings.path;
    const LatestRequest::Ticket request = m_scanRequest.begin();
    SharedWorker::instance().post<ScanResult>(
        m_alive, [path = m_settings.path] { return scanPhotoPath(path); },
        [this, request](ScanResult result) {
          if (!m_scanRequest.current(request)) {
            return;
          }
          m_scanInFlight = false;
          m_scanDone = true;
          m_isFolder = result.isFolder;
          m_pathMissing = result.missing;
          m_files = std::move(result.files);
          if (!m_pathMissing) {
            // A folder or file that came back should be tried again.
            m_failedPath.clear();
          }
          updateWatch();
          requestUpdate();
          if (m_scanDirty) {
            beginScan();
          }
        }
    );
  }

  void PhotoCard::updateWatch() {
    if (m_dirWatcher == nullptr || !isShown() || m_settings.path.empty()) {
      stopWatch();
      return;
    }
    const std::filesystem::path expanded = FileUtils::expandUserPath(m_settings.path);
    const std::string targetDir = m_isFolder ? expanded.string() : expanded.parent_path().string();
    if (targetDir.empty()) {
      stopWatch();
      return;
    }
    if (m_watchId >= 0 && m_watchedDir == targetDir) {
      return;
    }
    stopWatch();
    const std::string singleFileName = m_isFolder ? std::string{} : expanded.filename().string();
    m_watchedDir = targetDir;
    m_watchId = m_dirWatcher->watch(
        targetDir,
        [this, singleFileName](
            DirectoryWatcher::Event event, const std::string& name, const std::string& newName
        ) {
          if (!singleFileName.empty()
              && event != DirectoryWatcher::Event::Gone
              && event != DirectoryWatcher::Event::Overflow
              && name != singleFileName
              && newName != singleFileName) {
            return;
          }
          // A writer that is still busy; Written follows.
          if (event == DirectoryWatcher::Event::Changed) {
            return;
          }
          beginScan();
        },
        DirectoryWatcher::Follow::Path
    );
  }

  void PhotoCard::stopWatch() {
    if (m_dirWatcher != nullptr && m_watchId >= 0) {
      m_dirWatcher->unwatch(m_watchId);
    }
    m_watchId = -1;
    m_watchedDir.clear();
  }

  void PhotoCard::onShownChanged(bool shown) {
    if (shown) {
      if (!m_settings.path.empty()) {
        // Nothing watched the files while the card was hidden.
        beginScan();
      }
    } else {
      stopWatch();
    }
  }

  bool PhotoCard::sync() {
    PhotoState nextState = PhotoState::Empty;
    PhotoFile nextPhoto;

    if (m_settings.path.empty()) {
      nextState = PhotoState::Empty;
    } else if (!m_scanDone || m_scannedPath != m_settings.path) {
      beginScan();
      // present() shows nothing for a first scan, so no error flashes at the start.
      nextState = m_synced ? m_state : PhotoState::Empty;
      nextPhoto = m_synced ? m_current : PhotoFile{};
    } else if (m_pathMissing) {
      nextState = PhotoState::Missing;
    } else if (m_isFolder && m_files.empty()) {
      nextState = PhotoState::EmptyFolder;
    } else if (const auto idx = choosePhotoIndex(m_files.size(), m_settings.show, std::chrono::system_clock::now())) {
      nextPhoto = m_files[*idx];
      nextState = nextPhoto.path == m_failedPath ? PhotoState::Missing : PhotoState::Photo;
    } else {
      nextState = PhotoState::Missing;
    }

    const bool changed = !m_synced || nextState != m_state || nextPhoto != m_current;
    m_state = nextState;
    m_current = std::move(nextPhoto);
    m_synced = true;
    return changed;
  }

  std::optional<std::chrono::milliseconds> PhotoCard::nextChange() const {
    if (m_state != PhotoState::Photo || !m_isFolder || m_files.size() <= 1) {
      return std::nullopt;
    }
    return nextPhotoChange(m_settings.show, std::chrono::system_clock::now());
  }

  void PhotoCard::groundReady(bool empty) {
    if (!empty || m_state != PhotoState::Photo || m_paintPath.empty()) {
      return;
    }
    m_failedPath = m_paintPath;
    requestUpdate();
  }

  void PhotoCard::updateGround() {
    if (m_state != PhotoState::Photo || m_current.path.empty()) {
      if (!m_groundKey.empty()) {
        m_groundKey.clear();
        m_paintPath.clear();
        setGround({});
      }
      return;
    }
    std::string key = std::format(
        "{}\n{}\n{}\n{},{},{}\n{}", m_current.path, m_current.modified.time_since_epoch().count(),
        shapeKey(m_settings.shape), m_settings.crop.cx, m_settings.crop.cy, m_settings.crop.zoom, radiusScale()
    );
    if (key == m_groundKey) {
      return;
    }
    m_groundKey = std::move(key);
    m_paintPath = m_current.path;
    const PhotoPaint paint{
        .path = m_current.path,
        .shape = m_settings.shape,
        .crop = m_settings.crop,
        .radiusScale = radiusScale(),
    };
    setGround([paint, size = size()](float pixelsPerUnit) { return paintPhoto(paint, size, pixelsPerUnit); });
  }

  void PhotoCard::presentEmpty(Renderer& renderer, bool shown) {
    m_emptyNode->setVisible(shown);
    if (!shown) {
      return;
    }
    const CardUnits units = cardUnits(size());
    const float pixelsPerUnit = px(1.0F) * renderer.renderScale();
    m_emptyNode->setSize(px(units.width), px(units.height));
    m_dashedFrame->setPosition(0.0F, 0.0F);
    m_dashedFrame->setSize(px(units.width), px(units.height));
    if (std::abs(pixelsPerUnit - m_frameScale) > 0.001F) {
      const Raster frame = paintPhotoDashedFrame(size(), pixelsPerUnit);
      if (!frame.empty()) {
        m_dashedFrame->setSourceRaw(
            renderer, frame.rgba.data(), frame.rgba.size(), frame.width, frame.height, frame.width * 4,
            PixmapFormat::RGBA
        );
        m_frameScale = pixelsPerUnit;
      }
    }

    const float top = units.height * 0.5F - 36.0F;
    const float centre = units.width * 0.5F;
    setOutlineGlyph(*m_emptySymbol, "photo");
    m_emptySymbol->setGlyphSize(px(24.0F));
    m_emptySymbol->setColor(white(kInk));
    m_emptySymbol->measure(renderer);
    m_emptySymbol->setPosition(
        std::round((px(units.width) - m_emptySymbol->width()) * 0.5F), std::round(px(top))
    );
    textCentred(
        *m_emptyTitle, renderer, CardText::Body, i18n::tr("desktop-widgets.cards.photo.choose-title"), centre,
        top + 36.0F, units.width - 32.0F
    );
    textCentred(
        *m_emptyLine, renderer, CardText::Footnote,
        onLock() ? std::string() : i18n::tr("desktop-widgets.cards.photo.choose-line"), centre, top + 56.0F, units.width - 32.0F, kInkSecondary
    );
  }

  void PhotoCard::openChooser() {
    FileDialogOptions options;
    options.mode = FileDialogMode::Open;
    options.defaultViewMode = FileDialogViewMode::Grid;
    options.title = i18n::tr("desktop-widgets.cards.photo.dialog-title");
    options.extensions = DirectoryScanner::imageExtensionFilter(true);
    (void)FileDialog::open(
        std::move(options), [alive = std::weak_ptr<void>(m_alive), this](std::optional<std::filesystem::path> result) {
          if (alive.expired() || !result.has_value()) {
            return;
          }
          const std::string chosen = result->string();
          setPath(chosen);
          if (m_pathWriter) {
            m_pathWriter(chosen);
          }
        }
    );
  }

  void PhotoCard::openViewer() const {
    if (!m_current.path.empty()) {
      (void)net::openFile(m_current.path);
    }
  }

  void PhotoCard::present(Renderer& renderer) {
    const bool waitingInitialScan = !m_settings.path.empty() && (!m_scanDone || m_scannedPath != m_settings.path);
    const bool isPhoto = m_state == PhotoState::Photo;
    const bool isEmpty = m_state == PhotoState::Empty && !waitingInitialScan;

    setGlassEnabled(!isPhoto && !waitingInitialScan);
    updateGround();
    presentEmpty(renderer, isEmpty);
    showNotice(renderer, waitingInitialScan ? CardNotice{} : photoNotice(m_state), [this] { openChooser(); });

    if (isEmpty) {
      setGlassInks({{.ink = white(kInk)}, {.ink = white(kInkSecondary)}});
      setCardAction(i18n::tr("desktop-widgets.cards.photo.choose-title"), [this] { openChooser(); });
    } else if (isPhoto) {
      setGlassInks({});
      setCardAction(i18n::tr("desktop-widgets.cards.photo.open"), [this] { openViewer(); });
    } else {
      setGlassInks({});
      setCardAction(i18n::tr("desktop-widgets.cards.photo.choose-another"), [this] { openChooser(); });
    }
  }

} // namespace desktop_cards
