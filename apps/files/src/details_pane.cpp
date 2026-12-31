#include "details_pane.h"

#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/files/directory_scanner.h"
#include "core/files/file_info.h"
#include "core/files/media_info.h"
#include "core/log.h"
#include "design_tokens.h"
#include "file_icon_node.h"
#include "i18n/i18n.h"
#include "open_with_menu.h"
#include "portal_sheets.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "tags.h"
#include "file_kind.h"
#include "text_card.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/files/file_format.h"
#include "ui/files/file_icon.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <fcntl.h>
#include <format>
#include <fstream>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <thread>

namespace fs = std::filesystem;

namespace {
  constexpr Logger kLog("details");
  constexpr float kPreviewHeight = 160.0F;
  constexpr float kKeyWidth = 88.0F;    // mockup .kv span:first-child
  constexpr float kPreviewIcon = 96.0F;

  std::int64_t birthNs(const fs::path& path) {
    struct statx st{};
    if (::statx(AT_FDCWD, path.c_str(), 0, STATX_BTIME, &st) != 0 || (st.stx_mask & STATX_BTIME) == 0) {
      return 0;
    }
    return static_cast<std::int64_t>(st.stx_btime.tv_sec) * 1'000'000'000 + st.stx_btime.tv_nsec;
  }
} // namespace

struct DetailsPane::Facts {
  fs::path folder;
  std::vector<fs::path> selection;
  std::optional<FileInfo> info; // the selected item, or the folder
  std::uint64_t total = 0;      // several selected: their file bytes
  std::size_t count = 0;
  std::size_t visibleCount = 0;
  std::optional<std::uint64_t> free;
  MediaInfo media;
  std::int64_t born = 0;
  std::vector<std::string> tags;
  std::vector<TagDef> tagDefs;
  std::optional<preview::TextCard> card;
  std::optional<open_with::DefaultApp> app; // what opens the selected file

  static Facts read(fs::path folder, std::vector<fs::path> selection) {
    Facts f{.folder = std::move(folder), .selection = std::move(selection)};
    if (f.selection.size() > 1) {
      for (const fs::path& p : f.selection) {
        if (const auto info = statFile(p); info && !info->isDir) {
          f.total += info->size;
        }
      }
      f.info = statFile(f.selection.front());
      return f;
    }
    const fs::path path = f.selection.empty() ? f.folder : f.selection.front();
    f.info = statFile(path);
    if (f.info && f.info->isDir) {
      std::error_code ec;
      for (auto it = fs::directory_iterator(path, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        ++f.count;
        f.visibleCount += !DirectoryScanner::isHiddenName(it->path().filename().native());
      }
      if (struct statvfs v{}; f.selection.empty() && ::statvfs(path.c_str(), &v) == 0) {
        f.free = static_cast<std::uint64_t>(v.f_bavail) * v.f_frsize;
      }
    } else if (f.info) {
      const std::string& type = f.info->contentType;
      if (!f.selection.empty()) {
        f.app = open_with::defaultApp(type);
      }
      if (type.starts_with("image/") || type.starts_with("video/") || type.starts_with("audio/")) {
        f.media = readMediaInfo(path);
      } else if (S_ISREG(f.info->mode) && preview::kindForContentType(type) == preview::FileKind::Text) {
        if (auto helper = preview::HelperClient::start(preview::HelperKind::Text, path.string())) {
          helper->request(preview::TextCard::request(path.string()), [&](const preview::HelperReply& reply) {
            f.card = preview::TextCard::from(reply);
          });
          helper->drain();
        }
      }
    }
    f.born = birthNs(path);
    f.tags = readTags(path);
    if (!f.tags.empty()) {
      f.tagDefs = loadTagConfig();
    }
    return f;
  }
};

DetailsPane::DetailsPane(ThumbnailService* thumbnails, Actions actions)
    : m_thumbnails(thumbnails), m_actions(std::move(actions)) {}

DetailsPane::~DetailsPane() { *m_alive = false; }

std::unique_ptr<Flex> DetailsPane::build(float scale) {
  m_scale = scale;
  // The 0.5 px sep hairline on the left edge (mockup .info border-left), then the content column.
  auto pane = ui::row({.align = FlexAlign::Stretch});
  const float separator = std::max(1.0F, 0.5F * scale);
  pane->addChild(ui::column({.fill = colorSpecFromRole(ColorRole::Separator), .width = separator}));
  auto root = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * scale, .padding = Tokens::spaceP16 * scale,
                          .width = kPaneWidth * scale - separator});
  m_root = static_cast<Flex*>(pane->addChild(std::move(root)));
  fill();
  return pane;
}

void DetailsPane::update(const fs::path& folder, std::vector<fs::path> selection, bool showHidden) {
  const bool hiddenChanged = m_showHidden != showHidden;
  m_showHidden = showHidden;
  if (folder != m_folder || selection != m_selection) {
    m_folder = folder;
    m_selection = std::move(selection);
    read();
  } else if (hiddenChanged) {
    fill();
  }
}

void DetailsPane::refresh() {
  if (m_reading) {
    m_readAgain = true;
    return;
  }
  read();
}

void DetailsPane::read() {
  // One reader at a time: a held arrow key reads the newest selection once the current read is in, and a hung
  // network mount blocks one thread, not one per key press. The old content stays until the new facts are read.
  if (m_reading) {
    return;
  }
  m_reading = true;
  std::vector<std::filesystem::path> paths = m_selection;
  paths.push_back(m_folder);
  BlockingPool::instance().run(paths, [this, folder = m_folder, selection = m_selection,
                                       alive = std::weak_ptr<bool>(m_alive)] {
    auto facts = std::make_shared<const Facts>(Facts::read(folder, selection));
    DeferredCall::callLater([this, facts = std::move(facts), alive] {
      if (alive.expired()) {
        return;
      }
      m_reading = false;
      if (facts->folder != m_folder || facts->selection != m_selection) {
        m_readAgain = false;
        read(); // the selection moved on while this one was read
        return;
      }
      if (std::exchange(m_readAgain, false)) {
        read(); // a refresh() came in during the read: its facts may be stale
      }
      m_facts = facts;
      fill();
      if (m_actions.changed) {
        m_actions.changed();
      }
    });
  });
}

void DetailsPane::fill() {
  if (m_root == nullptr) {
    return;
  }
  while (!m_root->children().empty()) {
    m_root->removeChild(m_root->children().back().get());
  }
  const float s = m_scale;
  const auto text = [&](std::string t, float size, FontWeight weight, ColorRole role, int lines) {
    return ui::label({.text = std::move(t), .fontSize = size, .fontWeight = weight, .color = colorSpecFromRole(role),
                      .maxLines = lines, .ellipsize = TextEllipsize::Middle});
  };
  const auto kv = [&](const std::string& key, std::string value) {
    // Mockup .kv: 12/16 type, so rows sit 28 apart with the 12 gap.
    auto row = ui::row({.align = FlexAlign::Center, .minHeight = Tokens::spaceP16 * s});
    row->addChild(ui::label({.text = std::string(key), .fontSize = Style::fontSizeCaption * s,
                             .color = colorSpecFromRole(ColorRole::Label2), .minWidth = kKeyWidth * s, .maxWidth = kKeyWidth * s}));
    row->addChild(ui::label({.text = std::move(value), .fontSize = Style::fontSizeCaption * s,
                             .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1,
                             .ellipsize = TextEllipsize::Middle, .flexGrow = 1.0F}));
    m_root->addChild(std::move(row));
  };
  const float previewW = (kPaneWidth - 2.0F * Tokens::spaceP16) * s;
  const auto preview = [&](const fs::path& path, const std::optional<FileInfo>& info) {
    if (m_facts && m_facts->card && !m_facts->card->rows.empty()) {
      const auto& value = *m_facts->card;
      m_root->addChild(value.build(previewW, kPreviewHeight * s, s, "files.details"));
      kLog.debug("details {} text-card {}", Private{path.filename().string()},
                 value.style);
      return;
    }
    const bool image = info && info->contentType.starts_with("image/");
    if (image) {
      m_root->addChild(pictureNode(path.string(), previewW, kPreviewHeight * s, Style::scaledRadius(Tokens::radiusR12, s))); // mockup .info .prev
      return;
    }
    auto card = ui::column({.align = FlexAlign::Center, .justify = FlexJustify::Center,
                            .fill = colorSpecFromRole(ColorRole::Fill1), .radius = Style::scaledRadius(Tokens::radiusR12, s),
                            .height = kPreviewHeight * s});
    if (info) {
      kLog.debug("details {} icon", Private{path.filename().string()});
      card->addChild(std::make_unique<FileIconNode>(*info, path, m_thumbnails, kPreviewIcon * s));
    }
    m_root->addChild(std::move(card));
  };

  if (m_facts == nullptr || m_facts->folder != m_folder || m_facts->selection != m_selection) {
    m_root->markLayoutDirty();
    return; // read on a worker; fill() runs again when it is in
  }
  const Facts& f = *m_facts;
  if (m_selection.size() > 1) {
    preview(m_selection.front(), f.info);
    m_root->addChild(text(i18n::tr("files.details.items", "count", m_selection.size()), Tokens::typeHeadline.size * s,
                          FontWeight::SemiBold, ColorRole::Label1, 1));
    m_root->addChild(text(formatFileSize(f.total), Style::fontSizeCaption * s, FontWeight::Medium, ColorRole::Label2, 1));
  } else {
    const fs::path path = m_selection.empty() ? m_folder : m_selection.front();
    const auto& info = f.info;
    preview(path, info);
    auto names = ui::column({.align = FlexAlign::Stretch});
    const std::string name = info ? info->displayName() : path.filename().string();
    auto nameLabel = text(fileNameWrapMarkup(name, info && !info->isDir), Tokens::typeTitle3.size * s,
                          FontWeight::SemiBold, ColorRole::Label1, 4);
    nameLabel->setUseMarkup(true);
    nameLabel->accessibleState().name = name;
    names->addChild(std::move(nameLabel));
    std::string detail = info ? fileKindLabel(*info) : std::string();
    if (info && info->isDir) {
      const auto count = m_showHidden ? f.count : f.visibleCount;
      detail += std::format(" · {} item{}", count, count == 1 ? "" : "s");
      if (f.free) {
        detail += std::format(" · {} free", formatFileSize(*f.free));
      }
    } else if (info) {
      detail += " · " + formatFileSize(info->size);
    }
    names->addChild(text(detail, Style::fontSizeCaption * s, FontWeight::Medium, ColorRole::Label2, 2));
    m_root->addChild(std::move(names));
    if (info && !info->isDir && !m_selection.empty() && m_actions.openWithMenu) {
      auto row = ui::row({.align = FlexAlign::Center, .minHeight = Tokens::sizeControlS * s});
      row->addChild(ui::label({.text = i18n::tr("files.details.opens-with"), .fontSize = Style::fontSizeCaption * s,
                               .color = colorSpecFromRole(ColorRole::Label2), .minWidth = kKeyWidth * s,
                               .maxWidth = kKeyWidth * s}));
      const float room = (kPaneWidth - 2.0F * Tokens::spaceP16 - kKeyWidth) * s - std::max(1.0F, 0.5F * s);
      row->addChild(open_with::popupButton(f.app, s, room, [this, path](float x, float y) {
        m_actions.openWithMenu(path, x, y);
      }));
      m_root->addChild(std::move(row));
    }
    const MediaInfo& media = f.media;
    if (media.size) {
      kv(i18n::tr("files.details.dimensions"), std::format("{} × {}", media.size->first, media.size->second));
      kLog.debug("details {} {}x{}", Private{path.filename().string()},
                 media.size->first, media.size->second);
    }
    if (media.seconds) {
      kv(i18n::tr("files.details.duration"), formatDuration(*media.seconds));
    }
    if (!media.artist.empty()) {
      kv(i18n::tr("files.details.artist"), media.artist);
    }
    if (f.born != 0) {
      kv(i18n::tr("files.details.created"), formatFileDate(f.born));
    }
    if (info) {
      kv(i18n::tr("files.details.modified"), formatFileDate(info->mtimeNs));
    }
    kv(i18n::tr("files.details.where"), path.parent_path().parent_path().filename().string() + " › " + path.parent_path().filename().string());
    if (!f.tags.empty()) {
      auto row = ui::row({.align = FlexAlign::Center});
      row->addChild(ui::label({.text = i18n::tr("files.details.tags"), .fontSize = Style::fontSizeCaption * s,
                               .color = colorSpecFromRole(ColorRole::Label2), .minWidth = kKeyWidth * s, .maxWidth = kKeyWidth * s}));
      auto dots = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s});
      for (const std::string& tag : f.tags) {
        std::uint32_t rgb = 0x8E8E93; // an unknown tag shows grey
        for (const TagDef& d : f.tagDefs) {
          rgb = d.name == tag ? d.rgb : rgb;
        }
        dots->addChild(ui::column({.fill = ColorSpec{.role = std::nullopt, .fixed = rgbHex(rgb), .alpha = 1.0F}, .radius = Tokens::spaceP4 * s, .width = Tokens::spaceP8 * s,
                                   .height = Tokens::spaceP8 * s}));
      }
      row->addChild(std::move(dots));
      m_root->addChild(std::move(row));
    }
  }
  if (!m_selection.empty() && m_actions.open) {
    auto buttons = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    // Mockup .btn: 32 high r8 rectangles, fill_2 with no outline, Open in the accent.
    const auto button = [&](const std::string& label, ButtonVariant variant, std::function<void()> onClick) {
      Button::ButtonPalette palette = Button::defaultPalette(variant);
      palette.borderWidth = 0.0F;
      return ui::button({.text = std::string(label), .fontSize = Style::fontSizeBody * s, .variant = variant,
                         .customPalette = palette, .paddingH = Tokens::spaceP12 * s, .radius = Style::scaledRadius(Tokens::radiusR8, s),
                         .height = Tokens::sizeControlM * s, .onClick = std::move(onClick)});
    };
    buttons->addChild(button(i18n::tr("files.details.open"), ButtonVariant::Primary, [this] { m_actions.open(); }));
    if (m_selection.size() == 1 && !(f.info && f.info->isDir)) {
      buttons->addChild(button(i18n::tr("files.details.open-with"), ButtonVariant::Default, [this] { m_actions.openWith(); }));
    }
    if (m_actions.share) {
      Button::ButtonPalette palette = Button::defaultPalette(ButtonVariant::Default);
      palette.borderWidth = 0.0F;
      Button* share = nullptr;
      buttons->addChild(ui::button({.out = &share, .glyph = std::string("share"), .glyphSize = Tokens::sizeSymbol * s,
                                    .controlHeight = Tokens::sizeControlM * s,
                                    .variant = ButtonVariant::Default, .customPalette = palette,
                                    .paddingH = Tokens::spaceP12 * s, .radius = Style::scaledRadius(Tokens::radiusR8, s)})); // mockup .btn
      share->setOnClick([this, share] {
        float x = 0.0F;
        float y = 0.0F;
        Node::mapToScene(share, 0.0F, share->height(), x, y);
        m_actions.share(x, y);
      });
    }
    m_root->addChild(std::move(buttons));
  }
  m_root->markLayoutDirty();
}
