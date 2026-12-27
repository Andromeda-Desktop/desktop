#include "photos_page.h"

#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/files/file_info.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "files_app.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/core/renderer.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/segmented.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <format>
#include <glib.h>
#include <set>
#include <sstream>
#include <system_error>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {
  constexpr Logger kLog("photos-page");
  constexpr float kSearchWidth = 212.0F;
  constexpr float kSearchMin = 120.0F;
  constexpr auto kPatience = 250ms;
  constexpr std::size_t kMaxWatches = 4096; // the kernel gives each user a limited number

  fs::path picturesFolder() {
    const char* pictures = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
    return pictures != nullptr ? fs::path(pictures) : fs::path(g_get_home_dir()) / "Pictures";
  }

  // The title at the start, the search at the end, and the tabs in the middle of the window, not of what is left.
  class PhotosHeader final : public Node {
  public:
    PhotosHeader(float scale, std::unique_ptr<Node> title, std::unique_ptr<Node> tabs, std::unique_ptr<Node> search)
        : m_scale(scale), m_title(addChild(std::move(title))), m_tabs(addChild(std::move(tabs))), m_search(addChild(std::move(search))) {}

  protected:
    LayoutSize doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) override {
      return constraints.constrain(LayoutSize{.width = 1.0F, .height = Tokens::sizeControlM * m_scale});
    }
    void doArrange(Renderer& renderer, const LayoutRect& rect) override {
      setPosition(rect.x, rect.y);
      setSize(rect.width, rect.height);
      doLayout(renderer);
    }
    void doLayout(Renderer& renderer) override {
      const float gap = Tokens::spaceP16 * m_scale;
      const LayoutSize title = m_title->measure(renderer, {});
      const LayoutSize tabs = m_tabs->measure(renderer, {});
      const bool titleFits = title.width + tabs.width + kSearchMin * m_scale + gap * 2.0F <= width();
      const float titleW = titleFits ? title.width + gap : 0.0F;
      const float search = std::clamp(width() - titleW - tabs.width - gap, 0.0F, kSearchWidth * m_scale);
      // This node is in the title row of the header: three steps up, and the header is as wide as the window.
      float at = 0.0F;
      const Node* node = this;
      for (int i = 0; i < 3 && node->parent() != nullptr; ++i) {
        at += node->x();
        node = node->parent();
      }
      const float centred = std::round((node->width() - tabs.width) / 2.0F) - at;
      const float tabsX = std::clamp(centred, titleW, std::max(titleW, width() - search - gap - tabs.width));
      m_title->setVisible(titleFits);
      place(renderer, *m_title, 0.0F, title.width, title.height);
      place(renderer, *m_tabs, tabsX, tabs.width, tabs.height);
      m_search->setVisible(search >= kSearchMin * m_scale / 2.0F);
      (void)m_search->measure(renderer, LayoutConstraints::available(search, height())); // it takes its shape there
      place(renderer, *m_search, width() - search, search, Tokens::sizeControlM * m_scale);
    }

  private:
    void place(Renderer& renderer, Node& node, float x, float w, float h) {
      node.arrange(renderer, LayoutRect{.x = Style::rtl() ? width() - x - w : x, .y = std::round((height() - h) / 2.0F), .width = w, .height = h});
    }

    float m_scale;
    Node* m_title;
    Node* m_tabs;
    Node* m_search;
  };
} // namespace

PhotosPage::PhotosPage(FilesApp& app, AppWindow& window, FileBrowser& browser, Host host)
    : m_app(app), m_window(window), m_browser(browser), m_host(std::move(host)),
      m_images("image", [this](IndexFiles::Found found) {
        m_foundImages = std::move(found);
        lookEverywhere();
      }),
      m_videos("video", [this](IndexFiles::Found found) {
        m_foundVideos = std::move(found);
        lookEverywhere();
      }) {}

PhotosPage::~PhotosPage() {
  m_app.loop().removeSource(&m_images);
  m_app.loop().removeSource(&m_videos);
  for (const DirectoryWatcher::WatchId id : m_watches) {
    m_app.watcher().unwatch(id);
  }
}

void PhotosPage::show() {
  apply();
  if (std::exchange(m_looking, true)) {
    load();
    return;
  }
  // The index answers in a moment. When it does not, the Pictures folder does not wait for it.
  m_firstLoad.start(kPatience, [this] { load(); });
  for (IndexFiles* files : {&m_images, &m_videos}) {
    m_app.loop().addSource(files);
    files->start();
  }
}

// The images and the videos answer one after the other: one reading for both.
void PhotosPage::lookEverywhere() {
  if (m_photos == nullptr && !m_loading) {
    m_firstLoad.start(m_foundImages.roots.empty() || m_foundVideos.roots.empty() ? kPatience : 0ms, [this] { load(); });
  } else {
    changedOnDisk();
  }
}

void PhotosPage::load() {
  if (std::exchange(m_loading, true)) {
    m_again = true;
    return;
  }
  photo_library::Sources sources{.folder = picturesFolder(), .found = {}, .roots = m_foundImages.roots};
  sources.found.reserve(m_foundImages.files.size() + m_foundVideos.files.size());
  for (const IndexFiles::Found* found : {&m_foundImages, &m_foundVideos}) {
    for (const IndexFiles::File& file : found->files) {
      // The deepest of the drives it is on: one can be mounted inside the home folder.
      const fs::path* below = nullptr;
      for (const fs::path& root : found->roots) {
        const bool holds = file.path.native().starts_with(root.native()) && (below == nullptr || root.native().size() > below->native().size());
        below = holds ? &root : below;
      }
      sources.found.push_back({.file = file.path, .below = below != nullptr ? *below : fs::path()});
    }
  }
  photo_library::load(std::move(sources), m_alive, [this](photo_library::Answer answer) {
    m_loading = answer.more;
    m_photos = std::move(answer.photos);
    watch(answer.folders);
    const auto videos = std::ranges::count_if(*m_photos, &LibraryPhoto::video);
    kLog.info("photos: {} images, {} videos", std::ssize(*m_photos) - videos, videos); // tests/e2e/files_gallery.sh
    apply();
    if (!m_loading && std::exchange(m_again, false)) {
      changedOnDisk();
    }
  });
}

void PhotosPage::watch(const std::vector<fs::path>& folders) {
  if (folders == m_folders) {
    return;
  }
  for (const DirectoryWatcher::WatchId id : std::exchange(m_watches, {})) {
    m_app.watcher().unwatch(id);
  }
  // What was put into a new folder before it was watched has told nobody.
  m_again = m_again || (!m_folders.empty() && std::ranges::any_of(folders, [&](const fs::path& folder) { return !std::ranges::contains(m_folders, folder); }));
  m_folders = folders;
  for (std::size_t i = 0; i < std::min(folders.size(), kMaxWatches); ++i) {
    const auto id = m_app.watcher().watch(folders[i], [this, folder = folders[i]](DirectoryWatcher::Event event, const std::string& name, const std::string&) {
      using Event = DirectoryWatcher::Event;
      std::error_code ec;
      // A new file is complete when it is Written, a new folder brings no such word.
      if (name.starts_with('.') || event == Event::Changed || (event == Event::Created && !fs::is_directory(folder / name, ec))) {
        return;
      }
      changedOnDisk();
    });
    if (id >= 0) {
      m_watches.push_back(id);
    }
  }
}

// Photos that arrive one after another come in steps, not one reading each.
void PhotosPage::changedOnDisk() {
  if (!m_reload.active()) {
    m_reload.start(1s, [this] { load(); });
  }
}

void PhotosPage::apply() {
  const auto start = std::chrono::steady_clock::now();
  m_ask.starred = [this](const fs::path& path) { return m_app.starred().contains(path); };
  m_ask.now = std::time(nullptr);
  static const photo_library::Photos none;
  m_shown = photo_library::page(m_photos != nullptr ? *m_photos : none, m_ask);
  if (m_photos != nullptr && m_shown.data->items.empty()) {
    using photo_library::Tab;
    auto data = std::make_shared<PhotoGrid::Data>(*m_shown.data);
    const char* kind = !m_ask.text.empty()             ? "search"
                       : m_ask.tab == Tab::Starred ? "starred"
                       : m_ask.tab == Tab::Videos  ? "videos"
                       : m_ask.tab == Tab::Places  ? "places"
                                                   : "all";
    const char* glyph = !m_ask.text.empty()             ? "search"
                        : m_ask.tab == Tab::Starred ? "star"
                        : m_ask.tab == Tab::Videos  ? "movie"
                        : m_ask.tab == Tab::Places  ? "map-pin"
                                                    : "photo";
    data->emptyGlyph = glyph;
    data->emptyTitle = i18n::tr(std::format("files.photos.empty.{}", kind), "text", m_ask.text);
    data->emptyBody = i18n::tr(std::format("files.photos.empty.{}-body", kind));
    m_shown.data = std::move(data);
  }
  if (!m_one || m_ask.tab != photo_library::Tab::Places) { // on Places the Gallery holds one place
    setRows(m_shown.rows);
  }
  if (m_grid != nullptr) {
    m_grid->setData(m_shown.data);
  }
  kLog.debug("photos page {} tab {} text {} in {} ms", m_shown.data->items.size(), std::to_underlying(m_ask.tab), !m_ask.text.empty(),
             std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
}

void PhotosPage::setRows(std::vector<std::shared_ptr<const FileInfo>> rows) {
  m_browser.showListing({.id = kListing, .title = i18n::tr("files.window.photos"), .rows = std::move(rows), .activatable = true,
                         .page = [this](float scale) { return buildGrid(scale); }, .pageOfRows = true,
                         .sort = FileSort{.key = FileSortKey::Added, .descending = true, .foldersFirst = false}});
}

std::unique_ptr<Node> PhotosPage::buildGrid(float scale) {
  auto grid = std::make_unique<PhotoGrid>(scale, &m_app.thumbnails(), m_window.animations(),
      PhotoGrid::Host{
          .invalidate = [this] { m_window.invalidate(); },
          .open = [this](std::size_t item) { open(item); },
          .openSection = [this](const std::string& place) {
            // Runs inside the grid's own press.
            DeferredCall::callLater([this, place, alive = std::weak_ptr<bool>(m_alive)] {
              if (!alive.expired()) {
                ask(photo_library::Tab::All, place);
                rebuildHeader();
              }
            });
          },
          .selectionChanged = [this] { selectionChanged(); },
          .menu = [this](std::size_t item, float x, float y) {
            const auto& rows = m_browser.rows();
            const auto row = std::ranges::find(rows, m_shown.data->items[item].path, [](const auto& r) -> const std::string& { return r->name; });
            if (row != rows.end()) {
              m_host.menu(static_cast<std::size_t>(row - rows.begin()), x, y);
            }
          },
          .drag = [this](const std::string& path) {
            m_browser.setSelection(m_state->selected.contains(path) ? m_state->selected : std::set<std::string>{path});
            const bool started = m_host.drag();
            selectionChanged(); // what is not picked must not stay under the Delete key
            return started;
          },
          .action = [this](std::string_view action, float x, float y) { m_host.action(action, x, y); },
          .pasteFrom = [this]() -> std::string {
            const auto& copied = m_app.copiedEdit();
            const bool some = copied && std::ranges::any_of(m_state->selected, [&](const std::string& p) {
              return p != copied->photo.native() && photo_save::editable(p);
            });
            return some ? copied->photo.string() : std::string();
          },
          .starred = [this](const std::string& path) { return m_app.starred().contains(path); },
          .modifiers = [this] { return m_app.loop().wayland().keyboardModifiers(); },
          .focus = [this](InputArea* area) { m_window.input().setFocus(area); },
          .gone = [this, alive = std::weak_ptr<bool>(m_alive)](PhotoGrid* grid) {
            if (!alive.expired() && m_grid == grid) {
              m_grid = nullptr;
            }
          },
      },
      m_state);
  m_grid = grid.get();
  m_grid->setData(m_shown.data);
  return grid;
}

void PhotosPage::open(std::size_t item) {
  const PhotoGrid::Item picked = m_shown.data->items[item]; // the page can change below
  DeferredCall::callLater([this, picked, alive = std::weak_ptr<bool>(m_alive)] {
    if (alive.expired() || m_photos == nullptr) {
      return;
    }
    if (m_ask.tab == photo_library::Tab::Places) {
      // The page shows a few photos of each place: the Gallery steps through all of this one.
      const auto of = std::ranges::find(*m_photos, picked.path, [](const LibraryPhoto& p) -> const std::string& { return p.row->name; });
      if (of != m_photos->end()) {
        std::vector<std::shared_ptr<const FileInfo>> rows;
        for (const LibraryPhoto& photo : *m_photos) {
          if ((photo.still < 0 ? photo : (*m_photos)[static_cast<std::size_t>(photo.still)]).place == of->place) {
            rows.push_back(photo.row);
          }
        }
        setRows(std::move(rows));
      }
    }
    m_state->cursor = picked.path;
    (void)m_browser.openInGallery(picked.path);
  });
}

bool PhotosPage::leaveGallery() {
  if (const auto seen = m_browser.selectedPaths(); !seen.empty()) {
    m_state->reveal = m_state->cursor = seen.front().string();
  }
  if (m_browser.listingId() != kListing) { // a photo opened from elsewhere: the library is behind it
    m_browser.setView(FileBrowser::View::Icons);
    show();
    return true;
  }
  m_browser.setView(FileBrowser::View::Icons);
  if (m_ask.tab == photo_library::Tab::Places) {
    setRows(m_shown.rows);
  }
  selectionChanged();
  return true;
}

void PhotosPage::viewChanged(FileBrowser::View view) {
  if (const bool one = view == FileBrowser::View::Gallery; std::exchange(m_one, one) != one) {
    rebuildHeader();
  }
}

void PhotosPage::selectionChanged() { m_browser.setSelection(m_state->acting()); }

void PhotosPage::ask(photo_library::Tab tab, std::string text) {
  if (tab == m_ask.tab && text == m_ask.text) {
    return;
  }
  m_ask.tab = tab;
  m_ask.text = std::move(text);
  m_state->scroll = {};
  m_state->cursor.clear();
  m_state->ring = false;
  apply();
}

void PhotosPage::search(const std::string& text) { ask(m_ask.tab, text); }

bool PhotosPage::onKey(const KeyboardEvent& event) {
  if (m_one || m_grid == nullptr) {
    return false;
  }
  if (m_grid->onKey(event)) {
    return true;
  }
  if (!event.pressed || event.preedit || (event.modifiers & (KeyMod::Ctrl | KeyMod::Alt)) != 0) {
    return false;
  }
  if (event.sym == XKB_KEY_Escape && !m_ask.text.empty()) {
    ask(m_ask.tab, {});
    rebuildHeader();
    return true;
  }
  // Typing starts a search, as in every other page of the browser.
  if (event.utf32 > 0x20 && event.utf32 != 0x7f && m_search != nullptr) {
    focusSearch();
    m_window.input().keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
    return true;
  }
  return false;
}

void PhotosPage::selectAll() {
  if (!m_one && m_grid != nullptr) {
    m_grid->selectAll();
  }
}

void PhotosPage::focusSearch() {
  if (m_search != nullptr) {
    m_window.input().setFocus(m_search->inputArea());
  }
}

void PhotosPage::copiedEditChanged() {
  if (m_grid != nullptr) {
    m_grid->refresh();
  }
}

void PhotosPage::starsChanged() {
  if (m_ask.tab == photo_library::Tab::Starred && !m_one) {
    apply();
  } else if (m_grid != nullptr) {
    m_grid->refresh();
  }
}

float PhotosPage::bottomRoom() const { return !m_one && m_grid != nullptr ? m_grid->bottomRoom() : 0.0F; }

void PhotosPage::logGeometry() {
  std::string out;
  if (!m_one && m_grid != nullptr) {
    m_grid->appendGeometry(out);
  }
  if (m_tabs != nullptr) {
    for (int i = 0; i < 4; ++i) {
      float x = 0.0F;
      float y = 0.0F;
      Node::mapToScene(m_tabs, m_tabs->width() * (static_cast<float>(i) + 0.5F) / 4.0F, m_tabs->height() / 2.0F, x, y);
      out += std::format("photos-tab {} {} {}\n", i, static_cast<int>(x), static_cast<int>(y));
    }
  }
  if (out != m_geometry) {
    m_geometry = out;
    std::istringstream lines(out);
    for (std::string line; std::getline(lines, line);) {
      kLog.debug("geometry {}", line);
    }
  }
}

void PhotosPage::rebuildHeader() {
  DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
    if (!alive.expired()) {
      m_window.refreshTitleSlot();
    }
  });
}

std::unique_ptr<Node> PhotosPage::buildHeader(float s) {
  m_search = nullptr;
  m_tabs = nullptr;
  auto title = ui::row({.align = FlexAlign::Center});
  title->setPadding(0.0F, 0.0F, 0.0F, Tokens::spaceP8 * s);
  title->addChild(ui::label({.text = i18n::tr("files.window.photos"), .fontSize = Tokens::typeTitle3.size * s, .fontWeight = FontWeight::SemiBold,
                             .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
  title->setHitTestVisible(false);
  if (m_one) { // the photo has its own way back, beside its name
    return title;
  }
  auto tabs = ui::segmented({.out = &m_tabs, .options = std::vector<ui::SegmentedOption>{{.label = i18n::tr("files.photos.tab-all")},
                                                                         {.label = i18n::tr("files.photos.tab-starred")},
                                                                         {.label = i18n::tr("files.photos.tab-videos")},
                                                                         {.label = i18n::tr("files.photos.tab-places")}},
                             .selectedIndex = static_cast<std::size_t>(m_ask.tab), .scale = s, .height = Tokens::sizeControlM * s,
                             .onChange = [this](std::size_t i) { ask(static_cast<photo_library::Tab>(i), m_ask.text); }});
  auto capsule = ui::searchCapsule({.out = &m_search, .placeholder = i18n::tr("files.photos.search"), .scale = s, .value = m_ask.text, .clearButton = true,
                                    .onChange = [this](const std::string& text) { search(text); },
                                    .onKeyEvent = [this](std::uint32_t sym, std::uint32_t /*modifiers*/) {
                                      if (sym != XKB_KEY_Escape && sym != XKB_KEY_Return && sym != XKB_KEY_KP_Enter && sym != XKB_KEY_Down) {
                                        return false;
                                      }
                                      if (sym == XKB_KEY_Escape && !m_ask.text.empty()) {
                                        ask(m_ask.tab, {});
                                        rebuildHeader();
                                      }
                                      if (m_grid != nullptr) {
                                        m_window.input().setFocus(m_grid->focusArea());
                                      }
                                      return true;
                                    }});
  return std::make_unique<PhotosHeader>(s, std::move(title), std::move(tabs), std::move(capsule));
}
