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
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_columns.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/wallpaper/panel/wallpaper_scanner.h"
#include "shell/wallpaper/panel/wallpaper_tile.h"
#include "shell/wallpaper/wallpaper_day.h"
#include "shell/wallpaper/wallpaper_paths.h"
#include "shell/wallpaper/wallpaper_selection.h"
#include "ui/builders.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <optional>
#include <utility>
#include <vector>

namespace settings {
  namespace {

    constexpr float kMinTileWidth = 144.0F;
    constexpr float kTileAspect = 10.0F / 16.0F;
    // The path in a third of the page, beside its folder button.
    constexpr float kFolderWidth = 196.0F;
    constexpr std::size_t kMaxRows = 2;
    constexpr float kDayPictureWidth = 96.0F;

    // Picture tiles that wrap to the width, at most two rows of them.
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

      // A current picture past the last row takes the last place, so it is always in sight.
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

    std::string text(std::string_view key) { return i18n::tr("settings.wallpaper-page." + std::string(key)); }

    // What stands in the pictures' place while there are none.
    std::unique_ptr<Flex> sentence(std::string words, float scale, std::unique_ptr<Node> action = nullptr) {
      auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
      row->addChild(
          ui::label({
              .text = std::move(words),
              .fontSize = Style::fontSizeBody * scale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxLines = 2,
              .flexGrow = 1.0F,
          })
      );
      if (action != nullptr) {
        row->addChild(std::move(action));
      }
      return row;
    }

    // The picture on the screen, as each way of filling it shows one that is wider than the screen.
    std::unique_ptr<Node> fillPicture(const Miniature& mini, const std::string& mode, float width) {
      using picture::Place;
      Picture art(width, pieces::kChoiceWidth, pieces::kChoiceHeight, Tokens::radiusR8);
      const auto put = [&](const Place& at) { art.wallpaper(mini.renderer, mini.wallpaper, at, 0.0F); };
      if (mode == "crop" || mode == "span") {
        art.wallpaper(mini.renderer, mini.wallpaper, {0, 0, 80, 50}, Tokens::radiusR8);
      } else if (mode == "fit") {
        put({0, 9, 80, 32});
      } else if (mode == "center") {
        put({20, 12, 40, 26});
      } else if (mode == "stretch") {
        art.wallpaper(mini.renderer, mini.wallpaper, {0, 0, 80, 50}, Tokens::radiusR8);
      } else {
        for (const float x : {0.0F, 27.0F, 54.0F}) {
          for (const float y : {0.0F, 17.0F, 34.0F}) {
            put({x, y, 26, 16});
          }
        }
      }
      art.art([mode] {
        const std::string line = picture::fill(picture::brightColor(), 0.9F);
        if (mode == "stretch") {
          // Pulled to the edges.
          return picture::rect({8, 24, 18, 2}, 1.0F, line)
              + picture::rect({54, 24, 18, 2}, 1.0F, line)
              + picture::rect({8, 21, 2, 8}, 1.0F, line)
              + picture::rect({70, 21, 2, 8}, 1.0F, line);
        }
        // Across two screens.
        return mode == "span" ? picture::rect({39, 0, 2, 50}, 0.0F, picture::fill(rgbHex(0x17181C))) : std::string{};
      });
      art.root().setHitTestVisible(false);
      return art.take();
    }

    struct DayPicture {
      std::string_view key; // of [wallpaper.automation]
      wallpaper::DayPart part;
    };
    constexpr std::array<DayPicture, 4> kDayPictures{{
        {"morning", wallpaper::DayPart::Morning},
        {"day", wallpaper::DayPart::Day},
        {"evening", wallpaper::DayPart::Evening},
        {"night", wallpaper::DayPart::Night},
    }};

    // What the screen shows in this part of the day: its picture, the nearest part's, or the one there now.
    std::string shownIn(const WallpaperAutomationConfig& automation, wallpaper::DayPart part, const std::string& now) {
      const std::string picture = wallpaper::dayPicture(automation, part, [](const std::string& path) {
        std::error_code ec;
        return std::filesystem::is_regular_file(path, ec);
      });
      return picture.empty() ? now : picture;
    }

    // The parts of the day as small pictures; the grid under them sets the picture of the chosen one.
    std::unique_ptr<Flex> dayParts(
        const WallpaperAutomationConfig& automation, const WallpaperPickerContext& picker, const std::string& now,
        float scale, std::function<void()> rebuild
    ) {
      std::vector<pieces::PictureChoice> choices;
      for (const DayPicture& day : kDayPictures) {
        choices.push_back({
            .value = std::string(day.key),
            .label = i18n::tr("settings.schema.wallpaper.automation-" + std::string(day.key) + ".label"),
            .selected = picker.dayPart == day.key,
            .draw =
                [renderer = picker.renderer, path = shownIn(automation, day.part, now)](float width) {
                  Picture art(width, pieces::kChoiceWidth, pieces::kChoiceHeight, Tokens::radiusR8);
                  art.wallpaper(renderer, path, {0, 0, 80, 50}, Tokens::radiusR8);
                  art.root().setHitTestVisible(false);
                  return art.take();
                },
        });
      }
      auto row = pieces::pictures(
          std::move(choices), scale,
          [part = &picker.dayPart, rebuild = std::move(rebuild)](std::string chosen) {
            *part = std::move(chosen);
            rebuild();
          },
          kDayPictureWidth
      );
      // Together at the start of the line, as tabs over the grid.
      row->setJustify(FlexJustify::Start);
      row->setGap(Tokens::spaceP12 * scale);
      return row;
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
    const RowPieces page(*picker.factory, std::move(picker.rows));
    // The pictures of the day are the same on every display.
    const WallpaperAutomationConfig& automation = ctx.config.wallpaper.automation;
    const auto day = std::ranges::find(kDayPictures, picker.dayPart, &DayPicture::key);
    const bool byTheDay = automation.enabled && automation.order == WallpaperAutomationConfig::Order::TimeOfDay
        && day != kDayPictures.end();
    if (byTheDay) {
      picker.display.clear();
    }

    // The name of the picture in use, the way back to the one before, and whose screen it is.
    auto top = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
    const std::string now = wallpaper::selectionWallpaper(*config, picker.display);
    const std::string current = byTheDay ? shownIn(automation, day->part, now) : now;
    if (const std::filesystem::path file(current); file.is_absolute()) {
      if (!byTheDay
          && !picker.replaced.empty()
          && picker.replaced.back().connector == picker.display
          && wallpaper::samePicture(picker.replaced.back().picked, current)) {
        top->addChild(
            page_rows::iconButton(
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
            )
        );
      }
      top->addChild(
          ui::label({
              .text = file.stem().string(),
              .fontSize = Style::fontSizeCaption * scale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxWidth = 200.0F * scale,
              .maxLines = 1,
          })
      );
    }
    if (connectors.size() > 1 && !byTheDay) {
      std::vector<std::string> labels{i18n::tr("wallpaper.panel.all-displays")};
      labels.insert(labels.end(), connectors.begin(), connectors.end());
      const auto picked = std::ranges::find(connectors, picker.display);
      top->addChild(
          ui::select({
              .options = std::move(labels),
              .selectedIndex = picked == connectors.end() ? std::size_t{0}
                                                          : static_cast<std::size_t>(picked - connectors.begin()) + 1,
              .fontSize = Style::fontSizeBody * scale,
              .onSelectionChanged = [display = &picker.display, connectors,
                                     rebuild = ctx.requestContentRebuild](std::size_t i, std::string_view) {
                *display = i == 0 || i > connectors.size() ? std::string{} : connectors[i - 1];
                rebuild();
              },
          })
      );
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
    const auto chooseFolder =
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
        };

    std::unique_ptr<Node> shown;
    if (scan == nullptr && !fresh) {
      shown = sentence(i18n::tr("wallpaper.panel.loading"), scale);
    } else if (pictures.empty()) {
      std::error_code ec;
      const bool missing = !std::filesystem::is_directory(directory, ec);
      shown = sentence(
          i18n::tr(
              missing ? "settings.schema.wallpaper.picture.missing-folder"
                      : "settings.schema.wallpaper.picture.empty-folder"
          ),
          scale,
          page_rows::plainButton(
              i18n::tr("settings.schema.wallpaper.picture.choose-folder"), ButtonVariant::Default, scale, chooseFolder
          )
      );
    } else {
      const auto match = std::ranges::find_if(pictures, [&current](const WallpaperEntry& e) {
        return !current.empty() && wallpaper::samePicture(e.absPath.string(), current);
      });
      const std::optional<std::size_t> currentIndex = match == pictures.end()
          ? std::nullopt
          : std::optional<std::size_t>(static_cast<std::size_t>(match - pictures.begin()));
      std::function<void(const std::string&)> pick = [config, wayland, connector = picker.display, current,
                                                      replaced = &picker.replaced,
                   rebuild = ctx.requestContentRebuild](const std::string& path) {
        const auto displays = wayland != nullptr ? std::span<const WaylandOutput>(wayland->outputs())
                                                 : std::span<const WaylandOutput>();
        if (!current.empty() && !wallpaper::samePicture(path, current)) {
          replaced->push_back(wallpaper::replacedSelection(*config, displays, connector, path));
        }
        wallpaper::applySelection(*config, displays, connector, path, wallpaper::favoriteTheme(*config, path));
        rebuild();
      };
      if (byTheDay) {
        pick = [setOverride = ctx.setOverride, part = picker.dayPart,
                rebuild = ctx.requestContentRebuild](const std::string& path) {
          setOverride({"wallpaper", "automation", part}, path);
          rebuild();
        };
      }
      shown = std::make_unique<PictureGrid>(
          std::move(pictures), currentIndex, scale, picker.thumbnails, std::move(picker.requestFrame), std::move(pick)
      );
      top->addChild(
          page_rows::iconButton(
              "folder", i18n::tr("settings.schema.wallpaper.picture.choose-folder"), scale, chooseFolder
          )
      );
    }
    if (picker.openPanel) {
      top->addChild(
          page_rows::plainButton(
              i18n::tr("settings.schema.wallpaper.picture.show-all"), ButtonVariant::Default, scale,
              std::move(picker.openPanel)
          )
      );
    }
    std::vector<const SettingEntry*> pictureRows{page.row("wallpaper.picture")};
    if (byTheDay) {
      auto both = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * scale, .fillWidth = true});
      both->addChild(dayParts(automation, picker, now, scale, ctx.requestContentRebuild));
      both->addChild(std::move(shown));
      shown = std::move(both);
      for (const DayPicture& part : kDayPictures) {
        pictureRows.push_back(page.row("wallpaper.automation." + std::string(part.key)));
      }
    }
    std::string title = text(byTheDay ? "pictures-day" : "picture");
    page.add(
        content, pieces::titled(std::move(title), std::move(shown), scale, pieces::Room::Full, std::move(top)),
        pictureRows
    );

    auto how = pieces::pairs(scale);
    if (const auto* row = page.row("wallpaper.fill_mode"); row != nullptr) {
      // Across screens means nothing with one.
      SettingEntry ways = *row;
      auto& select = std::get<SelectSetting>(ways.control);
      if (connectors.size() < 2 && select.selectedValue != "span") {
        std::erase_if(select.options, [](const SelectOption& option) { return option.value == "span"; });
      }
      const Miniature mini{.renderer = picker.renderer, .wallpaper = picker.wallpaper};
      page.add(
          *how,
          pieces::titled(
              text("fill"),
              page.pictures(
                  ways, {"crop", "fit", "stretch", "center", "repeat", "span"},
                  [mini](const std::string& value, float width) { return fillPicture(mini, value, width); },
                  [](const SelectOption& option) { return text("fill-" + option.value); }
              ),
              scale
          ),
          {row}
      );
    }
    auto change = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * scale});
    page.line(*change, page.row("wallpaper.automation.enabled"), text("change"));
    const auto* order = page.row("wallpaper.automation.order");
    if (order != nullptr) {
      page.line(*change, order, text("order"));
      page.line(*change, page.row("wallpaper.automation.interval_seconds"), text("every"));
    } else {
      page.line(*change, page.row("wallpaper.transition"), text("effect"));
    }
    for (const auto& line : change->children()) {
      line->setFlexGrow(1.0F);
    }
    how->addChild(std::move(change));
    content.addChild(std::move(how));

    if (const auto* icons = page.row("desktop_icons.enabled"); icons != nullptr) {
      page.add(content, pieces::heading(text("icons"), scale, page.factory().makeEntryControl(*icons)), {icons});
      auto grid = pieces::pairs(scale);
      page.amount(
          *grid, page.row("desktop_icons.icon_size"), text("icon-size"),
          page_rows::symbol("folder", Tokens::sizeSymbolInline * scale, ColorRole::Label2),
          page_rows::symbol("folder", Tokens::sizeSymbolL * scale, ColorRole::Label2)
      );
      page.line(*grid, page.row("desktop_icons.start_corner"), text("icon-corner"));
      page.line(*grid, page.row("desktop_icons.stacks"), text("icon-stacks"));
      page.line(*grid, page.row("desktop_icons.snap_to_grid"), text("icon-grid"));
      if (!grid->children().empty()) {
        content.addChild(std::move(grid));
      }
    }

    content.addChild(pieces::heading(text("more"), scale));
    auto more = pieces::pairs(scale);
    page.line(*more, page.row("wallpaper.enabled"), text("show"));
    if (const auto* row = page.row("desktop_widgets.enabled"); row != nullptr) {
      auto controls = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale});
      if (picker.editWidgets != nullptr) {
        controls->addChild(page.factory().makeEntryControl(*picker.editWidgets));
      }
      controls->addChild(page.factory().makeEntryControl(*row));
      page.add(*more, pieces::line({}, text("widgets"), std::move(controls), scale), {row, picker.editWidgets});
    }
    if (order != nullptr) {
      page.line(*more, page.row("wallpaper.transition"), text("effect"));
    }
    page.line(*more, page.row("wallpaper.fill_color"), text("around"));
    page.line(*more, page.row("wallpaper.per_monitor_directories"), text("folder-each"));
    content.addChild(std::move(more));

    const auto addFolders = [&](const std::string& root, std::string title) {
      auto folders = pieces::thirds(scale);
      for (const auto& [key, name] : std::initializer_list<std::pair<std::string_view, std::string_view>>{
               {".directory", "folder"}, {".directory_light", "folder-light"}, {".directory_dark", "folder-dark"}
           }) {
        const auto* row = page.row(root + std::string(key));
        if (row == nullptr) {
          continue;
        }
        TextSetting setting = std::get<TextSetting>(row->control);
        setting.width = kFolderWidth;
        page.add(*folders, pieces::titled(text(name), page.factory().makePathBrowse(setting, row->path), scale), {row});
      }
      if (!folders->children().empty()) {
        content.addChild(pieces::heading(std::move(title), scale));
        content.addChild(std::move(folders));
      }
      if (const auto* row = page.row(root + ".fill_color"); row != nullptr && root != "wallpaper") {
        page.line(
            content, row, i18n::tr("settings.wallpaper-page.around-on", "screen", root.substr(root.rfind('.') + 1))
        );
      }
    };
    addFolders("wallpaper", text("folders"));
    for (const auto& connector : connectors) {
      addFolders("wallpaper.monitor." + connector, i18n::tr("settings.wallpaper-page.folders-on", "screen", connector));
    }
  }

} // namespace settings
