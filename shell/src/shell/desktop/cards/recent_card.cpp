#include "shell/desktop/cards/recent_card.h"

#include "core/blocking_pool.h"
#include "core/files/directory_watcher.h"
#include "i18n/i18n.h"
#include "net/url_open.h"
#include "render/core/renderer.h"
#include "shelf/listing.h"
#include "shell/desktop/cards/card_color.h"
#include "shell/desktop/cards/card_samples.h"
#include "ui/builders.h"
#include "ui/controls/label.h"
#include "ui/files/file_icon.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <glib.h>
#include <utility>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;

    // An app that saves writes the list several times in a row.
    constexpr std::chrono::milliseconds kSettle{800};
    constexpr const char* kRecentName = "recently-used.xbel";

    struct Place {
      float x = 0.0F;
      float y = 0.0F;
      float side = 0.0F;
      // Of the whole button.
      float left = 0.0F;
      float top = 0.0F;
      float width = 0.0F;
      float height = 0.0F;
    };

    // Rows of an icon and its name; the medium card has the names under a row of larger icons.
    constexpr float kLargeRow = 46.0F;
    constexpr float kLargeIcon = 34.0F;
    constexpr float kSmallRow = 36.0F;
    constexpr float kSmallIcon = 28.0F;
    constexpr float kColumn = 77.0F;
    constexpr float kColumnIcon = 52.0F;
    constexpr float kColumnTop = 42.0F;
    constexpr float kColumnFoot = 146.0F;

    Place placeOf(WidgetSize size, std::size_t index) {
      const auto i = static_cast<float>(index);
      const auto row = [i, &size](float left, float inset, float first, float pitch, float side) {
        const float top = first + i * pitch;
        return Place{
            .x = left + inset,
            .y = top + (pitch - side) * 0.5F,
            .side = side,
            .left = left,
            .top = top,
            .width = cardUnits(size).width - left - left,
            .height = pitch,
        };
      };
      if (size == WidgetSize::Large) {
        return row(12.0F, 8.0F, 44.0F, kLargeRow, kLargeIcon);
      }
      if (size == WidgetSize::Medium) {
        const float left = (cardUnits(size).width - 4.0F * kColumn) * 0.5F + i * kColumn;
        return {
            .x = left + (kColumn - kColumnIcon) * 0.5F,
            .y = 48.0F,
            .side = kColumnIcon,
            .left = left,
            .top = kColumnTop,
            .width = kColumn,
            .height = kColumnFoot - kColumnTop,
        };
      }
      return row(8.0F, 6.0F, 37.0F, kSmallRow, kSmallIcon);
    }

  } // namespace

  std::size_t recentRows(WidgetSize size) {
    return size == WidgetSize::Large ? 6 : (size == WidgetSize::Medium ? 4 : 3);
  }

  RecentCard::RecentCard(WidgetSize size, Services services) : WidgetCard(size), m_services(std::move(services)) {}

  RecentCard::~RecentCard() {
    if (m_peek >= 0) {
      FileIcon::removePeekListener(m_peek);
    }
    for (const int id : m_watches) {
      m_services.dirs->unwatch(id);
    }
  }

  void RecentCard::build(Node& content) {
    setGlassInks({{.ink = white(kInkDimmed)}});
    m_title = addText(content);
    m_entries.resize(recentRows(size()));
    for (std::size_t i = 0; i < m_entries.size(); ++i) {
      Entry& entry = m_entries[i];
      entry.button = makeButton(content, [this, i] {
        if (!sampled() && i < m_files.size()) {
          (void)net::openFile(m_files[i].path.string());
        }
      });
      entry.holder = content.addChild(ui::node({}));
      entry.holder->setHitTestVisible(false);
      entry.name = addText(content);
    }
    if (sampled()) {
      m_files = sample::files();
      m_read = true;
      return;
    }
    const auto again = [this] {
      m_changed = true;
      requestUpdate();
    };
    if (m_services.thumbnails != nullptr) {
      m_uploads = m_services.thumbnails->subscribePendingUpload(again);
    }
    m_peek = FileIcon::addPeekListener(again);
    // The list is replaced as a whole at every save, so its folder is watched, not the file.
    watch(g_get_user_data_dir(), kRecentName);
    watch(shelf::folder(shelf::Tab::Downloads, {}), {});
    watch(shelf::folder(shelf::Tab::Screenshots, screenshots()), {});
    read();
  }

  void RecentCard::watch(const std::filesystem::path& folder, std::string only) {
    if (m_services.dirs == nullptr) {
      return;
    }
    const int id = m_services.dirs->watch(
        folder,
        [this, only = std::move(only)](
            DirectoryWatcher::Event event, const std::string& name, const std::string& newName
        ) {
          if (only.empty() || name == only || newName == only || event == DirectoryWatcher::Event::Overflow) {
            readSoon();
          }
        },
        DirectoryWatcher::Follow::Path
    );
    if (id >= 0) {
      m_watches.push_back(id);
    }
  }

  std::string RecentCard::screenshots() const {
    return m_services.screenshotFolder ? m_services.screenshotFolder() : std::string();
  }

  void RecentCard::readSoon() {
    // Read as it shows again instead.
    if (isShown()) {
      m_settle.start(kSettle, [this] { read(); });
    }
  }

  void RecentCard::read() {
    BlockingPool::instance().run<std::vector<RecentFile>>(
        shelf::readPaths(shelf::Tab::Recent, screenshots()), m_alive,
        [folder = screenshots(), rows = recentRows(size())] {
          const shelf::Listing listing = shelf::list(shelf::Tab::Recent, folder, {});
          std::vector<RecentFile> files;
          for (std::size_t i = 0; i < listing.paths.size() && files.size() < rows; ++i) {
            if (listing.infos[i] != nullptr) {
              files.push_back({.path = listing.paths[i], .info = *listing.infos[i]});
            }
          }
          return files;
        },
        [this](std::vector<RecentFile> files) {
          if (m_read && files == m_files) {
            return;
          }
          m_read = true;
          m_files = std::move(files);
          m_changed = true;
          requestUpdate();
        }
    );
  }

  void RecentCard::onShownChanged(bool shown) {
    if (sampled()) {
      return;
    }
    if (shown) {
      m_changed = true;
      read();
    } else {
      m_settle.stop();
      dropIcons();
    }
  }

  void RecentCard::dropIcons() {
    for (Entry& entry : m_entries) {
      if (entry.icon != nullptr) {
        (void)entry.holder->removeChild(entry.icon);
        entry.icon = nullptr;
      }
    }
  }

  std::optional<std::filesystem::path> RecentCard::fileAt(float x, float y) const {
    if (sampled()) {
      return std::nullopt;
    }
    for (std::size_t i = 0; i < m_entries.size() && i < m_files.size(); ++i) {
      const Node* node = m_entries[i].button->node();
      float localX = 0.0F;
      float localY = 0.0F;
      if (node->visible() && Node::mapFromScene(node, x, y, localX, localY) && localX >= 0.0F && localY >= 0.0F
          && localX < node->width() && localY < node->height()) {
        return m_files[i].path;
      }
    }
    return std::nullopt;
  }

  bool RecentCard::sync() { return std::exchange(m_changed, false); }

  void RecentCard::drawIcon(Entry& entry, const RecentFile& file, Renderer& renderer, float x, float y, float side) {
    const float wanted = std::round(px(side));
    if (entry.icon == nullptr || wanted != m_iconSide) {
      if (entry.icon != nullptr) {
        (void)entry.holder->removeChild(entry.icon);
      }
      auto icon = std::make_unique<FileIcon>(wanted);
      icon->setParticipatesInLayout(false);
      icon->setHitTestVisible(false);
      entry.icon = static_cast<FileIcon*>(entry.holder->addChild(std::move(icon)));
    }
    entry.icon->bind(renderer, file.info, file.path, sampled() ? nullptr : m_services.thumbnails);
    entry.icon->layout(renderer);
    entry.icon->setPosition(std::round(px(x)), std::round(px(y)));
  }

  void RecentCard::present(Renderer& renderer) {
    const bool none = m_read && m_files.empty();
    showNotice(
        renderer,
        none ? CardNotice{
                   .symbol = "file",
                   .title = i18n::tr("desktop-widgets.cards.recent.none-title"),
                   .line = i18n::tr("desktop-widgets.cards.recent.none-line"),
                   .button = {},
               }
             : CardNotice{},
        {}
    );
    const std::string title = i18n::tr("desktop-widgets.gallery.names.recent-files");
    // Its files are the buttons.
    setCardAction(title, {});
    const bool large = size() == WidgetSize::Large;
    const bool medium = size() == WidgetSize::Medium;
    const float left = large || medium ? 20.0F : 14.0F;
    text(
        *m_title, renderer, large ? CardText::TrackLarge : (medium ? CardText::TrackMedium : CardText::Track),
        none ? std::string() : title, left, 14.0F, cardUnits(size()).width - 2.0F * left
    );
    if (!sampled() && m_services.thumbnails != nullptr) {
      (void)m_services.thumbnails->uploadPending(renderer.textureManager());
    }
    for (std::size_t i = 0; i < m_entries.size(); ++i) {
      Entry& entry = m_entries[i];
      const bool filled = i < m_files.size();
      entry.holder->setVisible(filled);
      entry.button->setVisible(filled);
      const Place place = placeOf(size(), i);
      const std::string name = filled ? m_files[i].info.displayName() : std::string();
      if (medium) {
        textCentred(
            *entry.name, renderer, CardText::Footnote, name, place.left + place.width * 0.5F, 112.0F,
            place.width - 8.0F
        );
      } else {
        const float from = place.x + place.side + 10.0F;
        text(
            *entry.name, renderer, large ? CardText::Body : CardText::Footnote, name, from,
            place.y + (place.side - (large ? 20.0F : 16.0F)) * 0.5F, place.left + place.width - from - 6.0F
        );
      }
      if (!filled) {
        continue;
      }
      entry.button->place(px(1.0F), place.left, place.top, place.width, place.height, 12.0F);
      entry.button->setName(i18n::tr("desktop-widgets.cards.recent.open", "name", name));
      if (isShown()) {
        drawIcon(entry, m_files[i], renderer, place.x, place.y, place.side);
      }
    }
    m_iconSide = std::round(px(placeOf(size(), 0).side));
  }

} // namespace desktop_cards
