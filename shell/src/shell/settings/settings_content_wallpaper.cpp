#include "shell/settings/settings_content_wallpaper.h"

#include "config/config_service.h"
#include "config/config_types.h"
#include "core/input/keybind_matcher.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/core/thumbnail_service.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "shell/settings/path_browse.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_page_columns.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/wallpaper/panel/wallpaper_scanner.h"
#include "shell/wallpaper/panel/wallpaper_tile.h"
#include "shell/wallpaper/wallpaper_paths.h"
#include "shell/wallpaper/wallpaper_selection.h"
#include "ui/builders.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <optional>
#include <utility>
#include <vector>

namespace settings {
  namespace {

    constexpr float kMinTileWidth = 144.0F;
    constexpr float kTileAspect = 10.0F / 16.0F;
    constexpr std::size_t kMaxRows = 3;

    // Picture tiles that wrap to the width, at most three rows of them.
    class PictureGrid final : public Node {
    public:
      PictureGrid(
          std::vector<WallpaperEntry> entries, std::optional<std::size_t> current, float scale,
          ThumbnailService* thumbnails, std::function<void()> requestFrame,
          std::function<void(const std::string&)> pick
      )
          : m_entries(std::move(entries)), m_current(current), m_scale(scale), m_thumbnails(thumbnails),
            m_requestFrame(std::move(requestFrame)), m_pick(std::move(pick)) {
        if (m_thumbnails != nullptr) {
          m_subscription = m_thumbnails->subscribePendingUpload([this] {
            m_uploadPending = true;
            markLayoutDirty();
            if (m_requestFrame) {
              m_requestFrame();
            }
          });
        }
        auto keys = std::make_unique<InputArea>();
        keys->setFocusable(true);
        keys->setHitTestVisible(false);
        keys->setTabFocusKey("settings.wallpaper.pictures");
        keys->setOnFocusGain([this] {
          m_keySlot.reset();
          markKeySlot();
        });
        keys->setOnFocusLoss([this] { markKeySlot(); });
        keys->setOnFocusVisibleChange([this] { markKeySlot(); });
        keys->setOnKeyDown([this](const InputArea::KeyData& key) { (void)onKey(key); });
        keys->setOnFocusMoveKey([this](const InputArea::KeyData& key) { return onKey(key); });
        m_keys = static_cast<InputArea*>(addChild(std::move(keys)));
        m_keys->setParticipatesInLayout(false);
        m_keys->setZIndex(2);
      }

    protected:
      LayoutSize doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) override {
        const float width = constraints.hasMaxWidth ? constraints.maxWidth : kMinTileWidth * m_scale * 3.0F;
        return constraints.constrain(LayoutSize{.width = width, .height = shapeFor(width).height});
      }

      void doArrange(Renderer& renderer, const LayoutRect& rect) override {
        setPosition(rect.x, rect.y);
        setSize(rect.width, rect.height);
        place(renderer);
      }

      void doLayout(Renderer& renderer) override { place(renderer); }

    private:
      struct Shape {
        std::size_t columns = 1;
        std::size_t shown = 0;
        float cellWidth = 0.0F;
        float cellHeight = 0.0F;
        float gap = 0.0F;
        float height = 0.0F;
      };

      [[nodiscard]] Shape shapeFor(float width) const {
        Shape shape;
        shape.gap = Style::spaceSm * m_scale;
        shape.columns = std::max<std::size_t>(
            1, static_cast<std::size_t>((width + shape.gap) / (kMinTileWidth * m_scale + shape.gap))
        );
        const auto columns = static_cast<float>(shape.columns);
        shape.cellWidth = std::max(0.0F, std::floor((width - shape.gap * (columns - 1.0F)) / columns));
        shape.cellHeight = std::round(shape.cellWidth * kTileAspect);
        shape.shown = std::min(m_entries.size(), shape.columns * kMaxRows);
        const auto rows = static_cast<float>((shape.shown + shape.columns - 1) / shape.columns);
        shape.height = rows > 0.0F ? rows * shape.cellHeight + (rows - 1.0F) * shape.gap : 0.0F;
        return shape;
      }

      WallpaperTile* addTile() {
        auto tile = std::make_unique<WallpaperTile>(0.0F, 0.0F, m_scale);
        auto* ptr = tile.get();
        ptr->setShowName(false);
        ptr->setShowStar(false);
        ptr->setThumbnailService(m_thumbnails);
        ptr->setOnTileEnter([ptr] { ptr->setHoveredVisual(true); });
        ptr->setOnTileLeave([ptr] { ptr->setHoveredVisual(false); });
        ptr->setOnTileClick([this](const WallpaperEntry& entry) { m_pick(entry.absPath.string()); });
        addChild(std::move(tile));
        m_tiles.push_back(ptr);
        return ptr;
      }

      // A current picture past the third row takes the last place, so it is always in sight.
      [[nodiscard]] std::size_t entryAt(std::size_t slot) const {
        return slot + 1 == m_shape.shown && m_current.has_value() && *m_current >= m_shape.shown ? *m_current : slot;
      }

      [[nodiscard]] std::size_t keySlot() const {
        const std::size_t last = m_shape.shown == 0 ? 0 : m_shape.shown - 1;
        return std::min(m_keySlot.value_or(m_current.value_or(0)), last);
      }

      void markKeySlot() {
        const bool marked = m_keys->focused() && InputDispatcher::focusVisible();
        for (std::size_t slot = 0; slot < m_tiles.size(); ++slot) {
          m_tiles[slot]->setSelected(marked && slot == keySlot());
        }
      }

      // False at the grid's edge, where Up and Down leave the grid.
      bool onKey(const InputArea::KeyData& key) {
        if (!key.pressed || m_shape.shown == 0) {
          return false;
        }
        const auto pressed = [&key](KeybindAction action) {
          return KeybindMatcher::matches(action, key.sym, key.modifiers);
        };
        if (pressed(KeybindAction::Validate)) {
          m_pick(m_entries[entryAt(keySlot())].absPath.string());
          return true;
        }
        const auto columns = static_cast<std::ptrdiff_t>(m_shape.columns);
        const std::ptrdiff_t step = pressed(KeybindAction::Left) ? -1
            : pressed(KeybindAction::Right)                      ? 1
            : pressed(KeybindAction::Up)                         ? -columns
            : pressed(KeybindAction::Down)                       ? columns
                                                                 : 0;
        const std::ptrdiff_t next = static_cast<std::ptrdiff_t>(keySlot()) + step;
        if (step == 0 || next < 0 || next >= static_cast<std::ptrdiff_t>(m_shape.shown)) {
          return false;
        }
        m_keySlot = static_cast<std::size_t>(next);
        markKeySlot();
        return true;
      }

      void place(Renderer& renderer) {
        if (m_uploadPending && m_thumbnails != nullptr) {
          (void)m_thumbnails->uploadPending(renderer.textureManager());
          m_uploadPending = false;
        }
        m_shape = shapeFor(width());
        const Shape& shape = m_shape;
        m_keys->setPosition(0.0F, 0.0F);
        m_keys->setFrameSize(width(), height());
        while (m_tiles.size() < shape.shown) {
          addTile();
        }
        for (std::size_t slot = 0; slot < m_tiles.size(); ++slot) {
          auto* tile = m_tiles[slot];
          if (slot >= shape.shown) {
            tile->setVisible(false);
            continue;
          }
          const std::size_t index = entryAt(slot);
          if (tile->width() != shape.cellWidth || tile->height() != shape.cellHeight) {
            tile->setCellSize(shape.cellWidth, shape.cellHeight);
          }
          tile->setPosition(
              static_cast<float>(slot % shape.columns) * (shape.cellWidth + shape.gap),
              static_cast<float>(slot / shape.columns) * (shape.cellHeight + shape.gap)
          );
          tile->setEntry(m_entries[index], renderer);
          tile->setCurrent(m_current == index);
          tile->layout(renderer);
        }
        markKeySlot();
      }

      std::vector<WallpaperEntry> m_entries;
      std::optional<std::size_t> m_current;
      float m_scale;
      ThumbnailService* m_thumbnails;
      std::function<void()> m_requestFrame;
      std::function<void(const std::string&)> m_pick;
      std::vector<WallpaperTile*> m_tiles;
      // One tab stop for the grid; the arrow keys move the slot. Unset follows the current picture.
      InputArea* m_keys = nullptr;
      std::optional<std::size_t> m_keySlot;
      Shape m_shape;
      ThumbnailService::Subscription m_subscription;
      bool m_uploadPending = true;
    };

    void addSentence(Flex& card, std::string text, float scale, std::unique_ptr<Node> action = nullptr) {
      auto row = page_rows::row(scale);
      row->addChild(ui::label({
          .text = std::move(text),
          .fontSize = Style::fontSizeBody * scale,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 2,
          .flexGrow = 1.0F,
      }));
      if (action != nullptr) {
        row->addChild(std::move(action));
      }
      card.addChild(std::move(row));
    }

  } // namespace

  void addSettingsWallpaper(Flex& content, const SettingsContentContext& ctx, WallpaperPickerContext picker) {
    if (ctx.configService == nullptr) {
      return;
    }
    const float scale = ctx.scale;
    ConfigService* config = ctx.configService;
    const WaylandConnection* wayland = picker.wayland;
    const std::span<const WaylandOutput> outputs =
        wayland != nullptr ? std::span<const WaylandOutput>(wayland->outputs()) : std::span<const WaylandOutput>();

    const auto connectors = wallpaper::displayConnectors(outputs);
    // One display: "All Displays" and the display itself are the same choice.
    if (connectors.size() < 2 || !std::ranges::contains(connectors, picker.display)) {
      picker.display.clear();
    }

    Flex* body = addSettingsGroupCard(content, {}, scale);
    spanPageColumns(content);
    auto* card = static_cast<Flex*>(body->addChild(ui::column({.align = FlexAlign::Stretch, .fillWidth = true})));

    if (connectors.size() > 1) {
      auto row = page_rows::labelRow({}, i18n::tr("settings.schema.wallpaper.picture.display"), scale);
      std::vector<std::string> labels{i18n::tr("wallpaper.panel.all-displays")};
      labels.insert(labels.end(), connectors.begin(), connectors.end());
      const auto picked = std::ranges::find(connectors, picker.display);
      row->addChild(ui::select({
          .options = std::move(labels),
          .selectedIndex = picked == connectors.end()
              ? std::size_t{0}
              : static_cast<std::size_t>(picked - connectors.begin()) + 1,
          .fontSize = Style::fontSizeBody * scale,
          .onSelectionChanged = [display = &picker.display, connectors,
                                 rebuild = ctx.requestContentRebuild](std::size_t i, std::string_view) {
            *display = i == 0 || i > connectors.size() ? std::string{} : connectors[i - 1];
            rebuild();
          },
      }));
      card->addChild(std::move(row));
    }

    const std::string current = wallpaper::selectionWallpaper(*config, picker.display);
    if (const std::filesystem::path picture(current); picture.is_absolute()) {
      auto row = page_rows::labelRow({}, i18n::tr("settings.schema.wallpaper.picture.label"), scale);
      if (!picker.replaced.empty()
          && picker.replaced.back().connector == picker.display
          && wallpaper::samePicture(picker.replaced.back().picked, current)) {
        row->addChild(page_rows::iconButton(
            "arrow-back-up", i18n::tr("settings.schema.wallpaper.picture.previous"), scale,
            [config, wayland, replaced = &picker.replaced, rebuild = ctx.requestContentRebuild] {
              const wallpaper::ReplacedSelection last = std::move(replaced->back());
              replaced->pop_back();
              wallpaper::restoreSelection(
                  *config,
                  wayland != nullptr ? std::span<const WaylandOutput>(wayland->outputs())
                                     : std::span<const WaylandOutput>(),
                  last
              );
              rebuild();
            }
        ));
      }
      row->addChild(ui::label({
          .text = picture.filename().string(),
          .fontSize = Style::fontSizeBody * scale,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxWidth = 280.0F * scale,
          .maxLines = 1,
      }));
      card->addChild(std::move(row));
    }

    const WallpaperConfig& wallpaperConfig = ctx.config.wallpaper;
    const ThemeMode mode = wallpaper::effectiveThemeMode(shellThemeMode(ctx.config.theme), picker.lightMode);
    const std::filesystem::path directory =
        wallpaper::selectionDirectory(wallpaperConfig, outputs, picker.display, mode);
    const bool subfolders = wallpaper::includesSubfolders(*config);
    const bool fresh = picker.scanner.requestScan(directory, subfolders);
    const WallpaperScanResult* scan = picker.scanner.cached(directory, subfolders);

    std::vector<WallpaperEntry> pictures;
    if (scan != nullptr) {
      std::ranges::copy_if(scan->entries, std::back_inserter(pictures), [](const WallpaperEntry& e) {
        return !e.isDir;
      });
    }

    if (scan == nullptr && !fresh) {
      addSentence(*card, i18n::tr("wallpaper.panel.loading"), scale);
    } else if (pictures.empty()) {
      std::error_code ec;
      const bool missing = !std::filesystem::is_directory(directory, ec);
      auto choose = page_rows::plainButton(
          i18n::tr("settings.schema.wallpaper.picture.choose-folder"), ButtonVariant::Default, scale,
          [setting = wallpaper::selectionDirectorySetting(wallpaperConfig, outputs, picker.display, mode),
           start = directory.string(), setOverride = ctx.setOverride, rebuild = ctx.requestContentRebuild] {
            FileDialogOptions options;
            options.mode = FileDialogMode::SelectFolder;
            options.defaultViewMode = FileDialogViewMode::List;
            options.title = i18n::tr("settings.controls.path-browse.folder-title");
            applyPathDialogStartValue(options, start, PathBrowseKind::Folder);
            (void)FileDialog::open(
                std::move(options), [setting, setOverride, rebuild](std::optional<std::filesystem::path> folder) {
                  if (folder.has_value()) {
                    setOverride(setting, folder->string());
                    rebuild();
                  }
                }
            );
          }
      );
      addSentence(
          *card,
          i18n::tr(
              missing ? "settings.schema.wallpaper.picture.missing-folder"
                      : "settings.schema.wallpaper.picture.empty-folder"
          ),
          scale, std::move(choose)
      );
    } else {
      const auto match = std::ranges::find_if(pictures, [&current](const WallpaperEntry& e) {
        return !current.empty() && wallpaper::samePicture(e.absPath.string(), current);
      });
      const std::optional<std::size_t> currentIndex = match == pictures.end()
          ? std::nullopt
          : std::optional<std::size_t>(static_cast<std::size_t>(match - pictures.begin()));
      auto pick = [config, wayland, connector = picker.display, current, replaced = &picker.replaced,
                   rebuild = ctx.requestContentRebuild](const std::string& path) {
        const auto displays = wayland != nullptr ? std::span<const WaylandOutput>(wayland->outputs())
                                                 : std::span<const WaylandOutput>();
        if (!current.empty() && !wallpaper::samePicture(path, current)) {
          replaced->push_back(wallpaper::replacedSelection(*config, displays, connector, path));
        }
        wallpaper::applySelection(*config, displays, connector, path, wallpaper::favoriteTheme(*config, path));
        rebuild();
      };
      auto padded = ui::column({.align = FlexAlign::Stretch, .padding = Style::spaceSm * scale});
      padded->addChild(
          std::make_unique<PictureGrid>(
              std::move(pictures), currentIndex, scale, picker.thumbnails, std::move(picker.requestFrame),
              std::move(pick)
          )
      );
      card->addChild(std::move(padded));
    }

    if (picker.openPanel) {
      card->addChild(makeSettingsLinkRow(
          i18n::tr("settings.schema.wallpaper.picture.show-all"), {}, scale, std::move(picker.openPanel)
      ));
    }
    addSettingsRowSeparators(*card, scale);

    // The search result for the picker lands on its card.
    if (ctx.highlightKey == "wallpaper.picture") {
      card->setFill(selectionStyle().highlightFill);
      card->setRadius(Style::scaledRadiusMd(scale));
      if (ctx.setScrollTarget) {
        ctx.setScrollTarget(card);
      }
      if (ctx.fadeHighlight) {
        ctx.fadeHighlight(*card, clearColorSpec());
      }
    }
  }

} // namespace settings
