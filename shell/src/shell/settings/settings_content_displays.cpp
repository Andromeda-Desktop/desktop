#include "shell/settings/settings_content_displays.h"

#include "core/input/cursor_shape.h"
#include "i18n/i18n.h"
#include "render/core/color.h"
#include "render/scene/input_area.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_display_models.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_columns.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/controls/segmented.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

  // An SVG drawing rasterised at layout. `draw` builds the document for a size in pixels; it runs again when the size,
  // the render scale or the palette (theme, accent) changes. It takes no pointer hits: a model drawn past its tile
  // would otherwise catch the presses meant for the tile under it.
  class SvgArt final : public Flex {
  public:
    using Draw = std::function<std::string(float width, float height)>;

    SvgArt(Draw draw, float width, float height) : m_draw(std::move(draw)) {
      setParticipatesInLayout(false);
      setHitTestVisible(false);
      auto image = std::make_unique<Image>();
      image->setFit(ImageFit::Stretch);
      m_image = image.get();
      addChild(std::move(image));
      resize(width, height);
      m_paletteConn = paletteChanged().connect([this] { redraw(); });
    }

    // Draws again at the next layout, for a state the drawing reads (hover, drag).
    void redraw() {
      m_stale = true;
      markLayoutDirty();
    }

    void resize(float width, float height) {
      setSize(width, height);
      setMinWidth(width);
      setMinHeight(height);
      m_image->setSize(width, height);
    }

  protected:
    void doLayout(Renderer& renderer) override {
      const float renderScale = renderer.renderScale();
      if (m_stale || renderScale != m_renderScale || width() != m_drawnWidth || height() != m_drawnHeight) {
        m_stale = false;
        m_renderScale = renderScale;
        m_drawnWidth = width();
        m_drawnHeight = height();
        (void)m_image->load(
            renderer, "data:image/svg+xml," + m_draw(width(), height()),
            {.targetSize = static_cast<int>(std::ceil(std::max(width(), height()))), .mipmap = true}
        );
      }
      Flex::doLayout(renderer);
    }

  private:
    Draw m_draw;
    Image* m_image = nullptr;
    bool m_stale = true;
    float m_renderScale = 0.0F;
    float m_drawnWidth = 0.0F;
    float m_drawnHeight = 0.0F;
    Signal<>::ScopedConnection m_paletteConn;
  };

  // The arrangement canvas row: the floor fills it behind the centred layout, at the row's real size.
  class ArrangementCanvas final : public Flex {
  public:
    explicit ArrangementCanvas(std::unique_ptr<SvgArt> floor) {
      m_floor = floor.get();
      addChild(std::move(floor));
    }

  protected:
    void doLayout(Renderer& renderer) override {
      Flex::doLayout(renderer);
      layoutFloor(renderer);
    }
    void doArrange(Renderer& renderer, const LayoutRect& rect) override {
      Flex::doArrange(renderer, rect);
      layoutFloor(renderer);
    }

  private:
    void layoutFloor(Renderer& renderer) {
      m_floor->setPosition(0.0F, 0.0F);
      m_floor->resize(width(), height());
      m_floor->layout(renderer);
    }
    SvgArt* m_floor = nullptr;
  };

  // The arrangement canvas places each output by hand (participatesInLayout false). Flex skips such children, so their
  // own content would never lay out; lay them out at the size they were given, and so the drawing each one holds
  // outside its own box (also participatesInLayout false).
  // A parent Flex reaches this node through arrange(), which skips doLayout, so both entry points do it.
  class PositionedLayout final : public Flex {
  protected:
    void doLayout(Renderer& renderer) override {
      Flex::doLayout(renderer);
      layoutPositioned(renderer);
    }
    void doArrange(Renderer& renderer, const LayoutRect& rect) override {
      Flex::doArrange(renderer, rect);
      layoutPositioned(renderer);
    }

  private:
    void layoutPositioned(Renderer& renderer) {
      for (const auto& child : children()) {
        if (child->visible() && !child->participatesInLayout()) {
          child->layout(renderer);
          for (const auto& part : child->children()) {
            if (part->visible() && !part->participatesInLayout()) {
              part->layout(renderer);
            }
          }
        }
      }
    }
  };

} // namespace

namespace settings {

  namespace {
    constexpr float kRingInset = Style::focusRingWidth + Style::focusRingGap;

    constexpr float kSelectWidth = metrics::kSelectWidth;
    float wideSelectWidth() { return kSelectWidth + Style::spaceLg * 2.0F; }
    constexpr float kDragStartPx = 4.0F;
    constexpr float kCanvasSnapScreenPx = 14.0F;

    const OutputMode* findMode(const OutputHead& head, const zwlr_output_mode_v1* handle) {
      const auto it = std::ranges::find(head.modes, handle, &OutputMode::handle);
      return it != head.modes.end() ? &*it : nullptr;
    }

    // Best fallback mode when a head has no active mode (for example while disabled).
    const OutputMode* defaultMode(const OutputHead& head) {
      if (head.modes.empty()) {
        return nullptr;
      }
      const auto preferred = std::ranges::find_if(head.modes, &OutputMode::preferred);
      const OutputMode* base = preferred != head.modes.end() ? &*preferred : &head.modes.front();
      const OutputMode* best = base;
      for (const OutputMode& mode : head.modes) {
        if (mode.width == base->width && mode.height == base->height && mode.refreshMhz > best->refreshMhz) {
          best = &mode;
        }
      }
      return best;
    }

    const OutputMode* effectiveMode(const OutputHead& head, const OutputHeadConfig& config) {
      if (const OutputMode* active = findMode(head, config.mode)) {
        return active;
      }
      return defaultMode(head);
    }

    // Virtual outputs report 0 mHz.
    std::string formatRefresh(std::int32_t refreshMhz) {
      if (refreshMhz <= 0) {
        return i18n::tr("settings.displays.refresh-default");
      }
      return std::format("{:.2f} Hz", static_cast<double>(refreshMhz) / 1000.0);
    }

    const std::string* mirrorSourceOf(const SettingsDisplaysContext& ctx, const std::string& name) {
      if (ctx.mirrors == nullptr) {
        return nullptr;
      }
      const auto it = ctx.mirrors->mirrors().find(name);
      return it != ctx.mirrors->mirrors().end() ? &it->second : nullptr;
    }

    // Distinct sizes, largest first.
    std::vector<std::pair<int, int>> modeSizes(const OutputHead& head) {
      std::vector<std::pair<int, int>> sizes;
      for (const OutputMode& mode : head.modes) {
        if (!std::ranges::contains(sizes, std::pair{mode.width, mode.height})) {
          sizes.emplace_back(mode.width, mode.height);
        }
      }
      std::ranges::sort(sizes, [](const auto& a, const auto& b) { return a.first * a.second > b.first * b.second; });
      return sizes;
    }

    // Modes of one size, highest refresh first.
    std::vector<const OutputMode*> modesOfSize(const OutputHead& head, std::pair<int, int> size) {
      std::vector<const OutputMode*> modes;
      for (const OutputMode& mode : head.modes) {
        if (mode.width == size.first && mode.height == size.second) {
          modes.push_back(&mode);
        }
      }
      std::ranges::sort(modes, [](const OutputMode* a, const OutputMode* b) { return a->refreshMhz > b->refreshMhz; });
      return modes;
    }

    bool isBuiltIn(const OutputHead& head) {
      return head.name.starts_with("eDP") || head.name.starts_with("LVDS") || head.name.starts_with("DSI");
    }

    std::string productName(const OutputHead& head) {
      std::string product = head.make.empty() ? head.model : head.model.empty() ? head.make : head.make + " " + head.model;
      return product.empty() ? head.name : product;
    }

    std::string shortProductName(const OutputHead& head) { return shortDisplayName(head.make, head.model, head.name); }

    // The name in the display head.
    std::string displayName(const OutputHead& head) {
      return isBuiltIn(head) ? i18n::tr("settings.displays.built-in") : productName(head);
    }

    // Concise name in the canvas tile, switcher pill, and multi-display placement labels.
    std::string compactDisplayName(const OutputHead& head) {
      return isBuiltIn(head) ? i18n::tr("settings.displays.built-in-short") : shortProductName(head);
    }

    std::string property(const SettingsDisplaysContext& ctx, const OutputHead& head, std::string_view key) {
      return ctx.mirrors != nullptr && ctx.mirrors->ready() ? ctx.mirrors->property(head.name, key) : std::string();
    }

    // config_keys: the [output] keys config.toml sets for this display; Settings shows them read-only.
    bool locked(const SettingsDisplaysContext& ctx, const OutputHead& head, std::string_view key) {
      const std::string keys = property(ctx, head, "config_keys");
      std::size_t at = 0;
      while (at < keys.size()) {
        const std::size_t end = std::min(keys.find(' ', at), keys.size());
        if (std::string_view(keys).substr(at, end - at) == key) {
          return true;
        }
        at = end + 1;
      }
      return false;
    }

    // The config.toml table that sets this display's locked keys, as written in the file. config_tables lists one per
    // line; an EDID descriptor name needs TOML quotes.
    std::string lockTable(const SettingsDisplaysContext& ctx, const OutputHead& head) {
      const std::string tables = property(ctx, head, "config_tables");
      std::string name = tables.empty() ? head.name : tables.substr(0, tables.find('\n'));
      const bool bare = std::ranges::all_of(name, [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '-';
      });
      return bare ? name : "\"" + name + "\"";
    }

    std::unique_ptr<Flex> makeLockLine(const SettingsDisplaysContext& ctx, const OutputHead& head, float scale) {
      return ui::row(
          {.align = FlexAlign::Center, .gap = Style::spaceXs * scale},
          ui::glyph({.glyph = "lock", .glyphSize = 12.0F * scale, .color = colorSpecFromRole(ColorRole::Label2)}),
          makeSettingSubtitleLabel(i18n::tr("settings.displays.locked", "name", lockTable(ctx, head)), scale)
      );
    }

    bool lidHeld(const SettingsDisplaysContext& ctx, const OutputHead& head) {
      return property(ctx, head, "lid_hold") == "1";
    }

    std::string roundedHz(std::int32_t refreshMhz) {
      return std::format("{} Hz", static_cast<int>(std::lround(static_cast<double>(refreshMhz) / 1000.0)));
    }

    std::unique_ptr<Node> makeDisplaySelect(
        std::vector<std::string> options, std::optional<std::size_t> selected, float scale,
        std::function<void(std::size_t)> onSelect, bool enabled = true, float width = kSelectWidth
    ) {
      return ui::select({
          .options = std::move(options),
          .selectedIndex = selected,
          .clearSelection = !selected.has_value(),
          .placeholder = i18n::tr("settings.displays.custom"),
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = Style::controlHeight * scale,
          .glyphSize = Style::fontSizeBody * scale,
          .enabled = enabled,
          .width = width * scale,
          .height = Style::controlHeight * scale,
          .onSelectionChanged = [onSelect = std::move(onSelect)](std::size_t index, std::string_view) {
            onSelect(index);
          },
      });
    }

    // A row whose key config.toml owns keeps its value but takes no input, and says where to change it.
    std::unique_ptr<Flex> makeDisplayRow(
        std::string_view title, std::unique_ptr<Node> control, const SettingsDisplaysContext& ctx,
        const OutputHead& head, bool isLocked, std::string_view subtitle = {}
    ) {
      if (!isLocked) {
        return SettingsControlFactory::makeRow(title, std::move(control), ctx.scale, subtitle);
      }
      return SettingsControlFactory::makeRow(title, std::move(control), ctx.scale, makeLockLine(ctx, head, ctx.scale));
    }

    void addModeRows(
        Flex& body, const OutputHead& head, const OutputHeadConfig& config, const SettingsDisplaysContext& ctx
    ) {
      const OutputMode* current = findMode(head, config.mode);
      const auto sizes = modeSizes(head);
      if (sizes.empty()) {
        return;
      }
      const bool modeLocked = locked(ctx, head, "mode");
      const std::pair<int, int> currentSize =
          current != nullptr ? std::pair{current->width, current->height} : sizes.front();

      std::vector<std::string> sizeLabels;
      std::vector<zwlr_output_mode_v1*> bestModes;
      for (std::size_t i = 0; i < sizes.size(); ++i) {
        const auto& size = sizes[i];
        sizeLabels.push_back(
            i == 0 && sizes.size() > 1
                ? i18n::tr("settings.displays.resolution-best", "size", std::format("{} × {}", size.first, size.second))
                : std::format("{} × {}", size.first, size.second)
        );
        bestModes.push_back(modesOfSize(head, size).front()->handle);
      }
      const auto sizeIt = std::ranges::find(sizes, currentSize);
      body.addChild(makeDisplayRow(
          i18n::tr("settings.displays.resolution"),
          sizes.size() == 1
              ? makeLabel(sizeLabels.front(), Style::fontSizeBody * ctx.scale, colorSpecFromRole(ColorRole::Label2))
              : makeDisplaySelect(
                    std::move(sizeLabels), static_cast<std::size_t>(sizeIt - sizes.begin()), ctx.scale,
                    [edit = ctx.edit, config, bestModes = std::move(bestModes)](std::size_t index) {
                      OutputHeadConfig next = config;
                      next.mode = bestModes[index];
                      edit(std::move(next));
                    },
                    !modeLocked
                ),
          ctx, head, modeLocked
      ));

      std::vector<zwlr_output_mode_v1*> refreshModes;
      std::vector<std::string> refreshLabels;
      std::optional<std::size_t> refreshIndex;
      const auto sameSize = modesOfSize(head, currentSize);
      // Whole hertz unless two modes round to the same number (59.94 and 60.00 Hz).
      std::vector<std::string> rounded;
      for (const OutputMode* mode : sameSize) {
        rounded.push_back(mode->refreshMhz > 0 ? roundedHz(mode->refreshMhz) : formatRefresh(mode->refreshMhz));
      }
      const bool roundedUnique = std::ranges::all_of(rounded, [&](const std::string& label) {
        return std::ranges::count(rounded, label) == 1;
      });
      for (std::size_t i = 0; i < sameSize.size(); ++i) {
        if (sameSize[i] == current) {
          refreshIndex = refreshModes.size();
        }
        refreshModes.push_back(sameSize[i]->handle);
        refreshLabels.push_back(roundedUnique ? rounded[i] : formatRefresh(sameSize[i]->refreshMhz));
      }
      // "<hz> <reason>" while the compositor's refresh cap holds this display below its fastest mode.
      const std::string cap = property(ctx, head, "refresh_cap");
      const std::string capNote = cap.empty()
          ? std::string()
          : i18n::tr("settings.displays.refresh-capped", "hz", cap.substr(0, cap.find(' ')));
      body.addChild(makeDisplayRow(
          i18n::tr("settings.displays.refresh-rate"),
          makeDisplaySelect(
              std::move(refreshLabels), refreshIndex, ctx.scale,
              [edit = ctx.edit, config, refreshModes = std::move(refreshModes)](std::size_t index) {
                OutputHeadConfig next = config;
                next.mode = refreshModes[index];
                edit(std::move(next));
              },
              !modeLocked
          ),
          ctx, head, modeLocked, capNote
      ));
    }

    // Scale as five thumbnails from larger text (high scale) to more space: more text lines per thumbnail.
    void addScaleRow(
        Flex& body, const OutputHead& head, const OutputHeadConfig& config, const SettingsDisplaysContext& ctx
    ) {
      std::vector<double> thumbScales = {2.0, 1.75, 1.5, 1.25, 1.0};
      if (!std::ranges::any_of(thumbScales, [&](double v) { return std::abs(v - config.scale) < 0.001; })) {
        thumbScales.push_back(config.scale);
        std::ranges::sort(thumbScales, std::greater<>{});
      }
      const bool scaleLocked = locked(ctx, head, "scale");
      const float scale = ctx.scale;
      auto strip = ui::row({.align = FlexAlign::Start, .wrap = true, .gap = Style::spaceSm * scale, .fillWidth = true});
      for (std::size_t i = 0; i < thumbScales.size(); ++i) {
        const double value = thumbScales[i];
        const bool selected = std::abs(value - config.scale) < 0.001;
        const ColorSpec none = clearColorSpec();
        const Button::ButtonStateColors state{
            .bg = none, .border = selected ? colorSpecFromRole(ColorRole::Label1) : none, .label = none
        };
        auto preview = ui::column({
            .align = FlexAlign::Stretch,
            .gap = Style::spaceXs * scale,
            .fill = colorSpecFromRole(ColorRole::Fill1),
            .radius = (metrics::kPickerRadius - (Style::focusRingWidth + Style::focusRingGap)) * scale,
            .height = (metrics::kThumbHeight - kRingInset - kRingInset) * scale,
            .flexGrow = 1.0F,
            // The end inset keeps the text lines clear of the selection badge (20 at inset 8).
            .configure = [scale](Flex& flex) {
              flex.setPadding(Style::spaceSm * scale, (Style::spaceSm + metrics::kSelectionBadgeSize + Style::spaceXs) * scale,
                              Style::spaceSm * scale, Style::spaceSm * scale);
            },
        });
        for (std::size_t line = 0; line < 3 + i; ++line) {
          preview->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Label3), .radius = Style::spaceXs * scale,
                                     .height = 2.0F * scale}));
        }
        auto tile = ui::button({
            .enabled = !scaleLocked,
            .variant = ButtonVariant::Ghost,
            .customPalette = Button::ButtonPalette{
                .borderWidth = Style::focusRingWidth * scale, .normal = state, .hover = state, .pressed = state,
                .disabled = state
            },
            .minHeight = metrics::kThumbHeight * scale,
            .padding = (Style::focusRingWidth + Style::focusRingGap) * scale,
            .radius = metrics::kPickerRadius * scale,
            .onClick = [edit = ctx.edit, config, value] {
              OutputHeadConfig next = config;
              next.scale = value;
              edit(std::move(next));
            },
            .configure = [](Button& button) {
              button.setTabStop(false);
              button.setFlexGrow(1.0F);
            },
        });
        tile->addChild(std::move(preview));
        tile->setCheckBadge(selected, scale, metrics::kPickerRadius * scale);
        const char* captionKey = value == 2.0 ? "settings.displays.scale-larger" : value == 1.5
            ? "settings.displays.scale-default" : value == 1.0 ? "settings.displays.scale-space" : nullptr;
        const std::string caption =
            captionKey != nullptr ? i18n::tr(captionKey) : std::format("{} %", static_cast<int>(std::lround(value * 100.0)));
        strip->addChild(ui::column(
            {.align = FlexAlign::Stretch, .gap = Style::spaceSm * scale, .minWidth = metrics::kPickerTileWidth * scale,
             .flexGrow = 1.0F},
            std::move(tile),
            ui::row(
                {.justify = FlexJustify::Center},
                makeLabel(
                    caption, Style::fontSizeCaption * scale,
                    colorSpecFromRole(selected ? ColorRole::Label1 : ColorRole::Label2),
                    selected ? FontWeight::Bold : FontWeight::Medium
                )
            )
        ));
      }
      auto column = ui::column(
          {.align = FlexAlign::Stretch, .gap = Style::spaceSm * scale, .paddingV = Style::spaceSm * scale,
           .paddingH = Style::spaceSm * scale},
          std::move(strip)
      );
      if (scaleLocked) {
        column->addChild(makeLockLine(ctx, head, scale));
      }
      body.addChild(std::move(column));
    }

    void addRotationRow(
        Flex& body, const OutputHead& head, const OutputHeadConfig& config, const SettingsDisplaysContext& ctx
    ) {
      std::vector<std::string> labels = {i18n::tr("settings.displays.rotation-normal"), "90°", "180°", "270°"};
      const std::optional<std::size_t> selected =
          config.transform <= 3 ? std::optional<std::size_t>{static_cast<std::size_t>(config.transform)} : std::nullopt;
      const bool rotationLocked = locked(ctx, head, "transform");
      body.addChild(makeDisplayRow(
          i18n::tr("settings.displays.rotation"),
          makeDisplaySelect(
              std::move(labels), selected, ctx.scale,
              [edit = ctx.edit, config](std::size_t index) {
                OutputHeadConfig next = config;
                next.transform = static_cast<std::int32_t>(index);
                edit(std::move(next));
              },
              !rotationLocked
          ),
          ctx, head, rotationLocked
      ));
    }

    std::optional<DisplayPlacement> placementSide(
        const OutputHeadConfig& config, std::pair<int, int> size, const OutputHeadConfig& other,
        std::pair<int, int> otherSize
    ) {
      for (const DisplayPlacement placement :
           {DisplayPlacement::LeftOf, DisplayPlacement::RightOf, DisplayPlacement::Above, DisplayPlacement::Below}) {
        if (displayPlacementPosition(other, otherSize, size, placement) == std::pair{config.x, config.y}) {
          return placement;
        }
      }
      if (config.x >= other.x + otherSize.first) {
        return DisplayPlacement::RightOf;
      }
      if (config.x + size.first <= other.x) {
        return DisplayPlacement::LeftOf;
      }
      if (config.y >= other.y + otherSize.second) {
        return DisplayPlacement::Below;
      }
      if (config.y + size.second <= other.y) {
        return DisplayPlacement::Above;
      }
      return std::nullopt;
    }

    void addPlacementRow(
        Flex& body, const OutputHead& head, const OutputHeadConfig& config, const SettingsDisplaysContext& ctx
    ) {
      const auto& heads = ctx.outputs->heads();
      const auto size = effectiveDisplayLogicalSize(head, config);
      if (size.first <= 0 || size.second <= 0) {
        return;
      }
      struct Target {
        std::size_t index;
        std::pair<int, int> size;
      };
      std::vector<Target> targets;
      for (std::size_t i = 0; i < heads.size() && i < ctx.edits.size(); ++i) {
        const OutputHeadConfig& other = ctx.edits[i];
        if (heads[i].name == head.name || !other.enabled || mirrorSourceOf(ctx, heads[i].name) != nullptr) {
          continue;
        }
        const auto otherSize = effectiveDisplayLogicalSize(heads[i], other);
        if (otherSize.first > 0 && otherSize.second > 0) {
          targets.push_back({i, otherSize});
        }
      }
      if (targets.empty()) {
        return;
      }
      const bool positionLocked = locked(ctx, head, "position");
      if (targets.size() == 1) {
        const Target target = targets.front();
        const OutputHeadConfig& other = ctx.edits[target.index];
        const std::optional<DisplayPlacement> active = placementSide(config, size, other, target.size);
        const float scale = ctx.scale;
        const float pillRadius = Tokens::componentSegmentedHeight * 0.5F * scale;
        const float btnRadius = (Tokens::componentSegmentedHeight * 0.5F - Tokens::componentSegmentedInset) * scale;
        const float btnHeight =
            (Tokens::componentSegmentedHeight - Tokens::componentSegmentedInset - Tokens::componentSegmentedInset) * scale;
        auto strip = ui::row({
            .align = FlexAlign::Center,
            .gap = 0.0F,
            .padding = Tokens::componentSegmentedInset * scale,
            .fill = colorSpecFromRole(ColorRole::Fill1),
            .radius = pillRadius,
            .opacity = positionLocked ? 0.55F : 1.0F,
        });
        for (const auto [placement, key] : std::array{
                 std::pair{DisplayPlacement::LeftOf, "settings.displays.place-left"},
                 std::pair{DisplayPlacement::RightOf, "settings.displays.place-right"},
                 std::pair{DisplayPlacement::Above, "settings.displays.place-above"},
                 std::pair{DisplayPlacement::Below, "settings.displays.place-below"},
             }) {
          const bool on = active == placement;
          const Button::ButtonStateColors offColors{
              .bg = clearColorSpec(), .border = clearColorSpec(), .label = colorSpecFromRole(ColorRole::Label2)
          };
          const Button::ButtonStateColors onColors{
              .bg = colorSpecFromRole(ColorRole::Lens),
              .border = colorSpecFromRole(ColorRole::LensEdge),
              .label = colorSpecFromRole(ColorRole::Label1),
          };
          const auto& state = on ? onColors : offColors;
          const auto pos = displayPlacementPosition(other, target.size, size, placement);
          strip->addChild(ui::button({
              .text = i18n::tr(key),
              .fontSize = Style::fontSizeBody * scale,
              .enabled = !positionLocked,
              .variant = ButtonVariant::Ghost,
              .customPalette = Button::ButtonPalette{
                  .borderWidth = on ? 0.5F * scale : 0.0F,
                  .normal = state,
                  .hover = state,
                  .pressed = state,
                  .disabled = state,
              },
              .minHeight = btnHeight,
              .radius = btnRadius,
              .onClick = [edit = ctx.edit, config, pos] {
                OutputHeadConfig next = config;
                std::tie(next.x, next.y) = pos;
                edit(std::move(next));
              },
              .configure = [scale](Button& btn) {
                btn.setPadding(0.0F, Style::spaceMd * scale);
                btn.setContentAlign(ButtonContentAlign::Center);
              },
          }));
        }
        body.addChild(makeDisplayRow(
            i18n::tr("settings.displays.position"), std::move(strip), ctx, head, positionLocked,
            i18n::tr("settings.displays.position-relative", "name", compactDisplayName(heads[target.index]))
        ));
        return;
      }

      std::vector<std::pair<int, int>> positions;
      std::vector<std::string> labels;
      std::optional<std::size_t> selected;
      for (const Target& target : targets) {
        const OutputHeadConfig& other = ctx.edits[target.index];
        for (const auto [placement, key] : std::array{
                 std::pair{DisplayPlacement::RightOf, "settings.displays.right-of"},
                 std::pair{DisplayPlacement::LeftOf, "settings.displays.left-of"},
                 std::pair{DisplayPlacement::Above, "settings.displays.above"},
                 std::pair{DisplayPlacement::Below, "settings.displays.below"},
             }) {
          const auto position = displayPlacementPosition(other, target.size, size, placement);
          if (position == std::pair{config.x, config.y}) {
            selected = positions.size();
          }
          positions.push_back(position);
          labels.push_back(i18n::tr(key, "name", compactDisplayName(heads[target.index])));
        }
      }
      body.addChild(makeDisplayRow(
          i18n::tr("settings.displays.position"),
          makeDisplaySelect(
              std::move(labels), selected, ctx.scale,
              [edit = ctx.edit, config, positions = std::move(positions)](std::size_t index) {
                OutputHeadConfig next = config;
                std::tie(next.x, next.y) = positions[index];
                edit(std::move(next));
              },
              !positionLocked, wideSelectWidth()
          ),
          ctx, head, positionLocked
      ));
    }

    void addChoiceProperty(
        Flex& body, const OutputHead& head, const SettingsDisplaysContext& ctx, std::string_view key,
        std::string_view labelKey, std::initializer_list<std::string_view> values
    ) {
      const std::string current = ctx.mirrors->property(head.name, key);
      std::vector<std::string> labels;
      std::vector<std::string> choices;
      std::optional<std::size_t> selected;
      for (const std::string_view value : values) {
        if (value == current) {
          selected = choices.size();
        }
        choices.emplace_back(value);
        labels.push_back(i18n::tr(std::string(labelKey) + "-options." + std::string(value)));
      }
      const bool isLocked = locked(ctx, head, key);
      body.addChild(makeDisplayRow(
          i18n::tr(labelKey),
          makeDisplaySelect(
              std::move(labels), selected, ctx.scale,
              [setProperty = ctx.setProperty, target = head.name, key = std::string(key),
               choices = std::move(choices)](std::size_t index) { setProperty(target, key, choices[index]); },
              !isLocked
          ),
          ctx, head, isLocked
      ));
    }

    void addToggleProperty(
        Flex& body, const OutputHead& head, const SettingsDisplaysContext& ctx, std::string_view key,
        std::string_view labelKey, std::string_view subtitle = {}
    ) {
      const bool isLocked = locked(ctx, head, key);
      body.addChild(makeDisplayRow(
          i18n::tr(labelKey),
          ui::toggle({
              .checked = ctx.mirrors->property(head.name, key) == "true",
              .enabled = !isLocked,
              .scale = ctx.scale,
              .onChange = [setProperty = ctx.setProperty, target = head.name, key = std::string(key)](
                              bool enabled
                          ) { setProperty(target, key, enabled ? "true" : "false"); },
          }),
          ctx, head, isLocked, subtitle
      ));
    }

    void addStepperProperty(
        Flex& body, const OutputHead& head, const SettingsDisplaysContext& ctx, std::string_view key,
        std::string_view labelKey, int min, int max, int step, int fallback
    ) {
      const std::string current = ctx.mirrors->property(head.name, key);
      int value = fallback;
      std::from_chars(current.data(), current.data() + current.size(), value);
      const bool isLocked = locked(ctx, head, key);
      body.addChild(makeDisplayRow(
          i18n::tr(labelKey),
          ui::stepper({
              .minValue = min,
              .maxValue = max,
              .step = step,
              .value = value,
              .enabled = !isLocked,
              .scale = ctx.scale,
              .onValueCommitted = [setProperty = ctx.setProperty, target = head.name, key = std::string(key)](
                                      int committed
                                  ) { setProperty(target, key, std::to_string(committed)); },
          }),
          ctx, head, isLocked
      ));
    }

    // The display's workspaces: as needed or a fixed count, their axis, and wrap-around.
    void addWorkspacesGroup(Flex& content, const OutputHead& head, const SettingsDisplaysContext& ctx) {
      Flex* body = addSettingsGroupCard(content, i18n::tr("settings.displays.workspaces"), ctx.scale);
      const std::string workspaces = ctx.mirrors->property(head.name, "workspaces");
      if (workspaces == "named") {
        body->addChild(makeSettingSubtitleLabel(i18n::tr("settings.displays.workspaces-named"), ctx.scale));
      } else {
        const bool dynamic = workspaces == "dynamic" || workspaces.empty();
        const bool countLocked = locked(ctx, head, "workspaces");
        int count = 4;
        if (!dynamic) {
          std::from_chars(workspaces.data(), workspaces.data() + workspaces.size(), count);
        }
        body->addChild(makeDisplayRow(
            i18n::tr("settings.displays.workspace-count"),
            ui::segmented({
                .options = std::vector<ui::SegmentedOption>{
                    {.label = i18n::tr("settings.displays.workspaces-options.dynamic")},
                    {.label = dynamic ? i18n::tr("settings.displays.workspaces-options.fixed")
                                      : i18n::tr("settings.displays.workspaces-options.fixed-count", "count",
                                                 std::to_string(count))},
                },
                .selectedIndex = dynamic ? 0U : 1U,
                .scale = ctx.scale,
                .enabled = !countLocked,
                .onChange = [setProperty = ctx.setProperty, target = head.name, dynamic](std::size_t index) {
                  if ((index == 0) != dynamic) {
                    setProperty(target, "workspaces", index == 0 ? "dynamic" : "4");
                  }
                },
            }),
            ctx, head, countLocked
        ));
        if (!dynamic) {
          addStepperProperty(*body, head, ctx, "workspaces", "settings.displays.workspace-fixed-count", 1, 64, 1, 4);
        }
      }
      addChoiceProperty(
          *body, head, ctx, "workspace_axis", "settings.displays.workspace-axis", {"vertical", "horizontal"}
      );
      addToggleProperty(*body, head, ctx, "cyclic_workspaces", "settings.displays.cyclic-workspaces");
      addSettingsRowSeparators(*body, ctx.scale);
    }

    // What most people never change: VRR, HDR, tearing, and the least number of workspaces kept when they grow.
    void addAdvancedGroup(Flex& content, const OutputHead& head, const SettingsDisplaysContext& ctx) {
      Flex* card = addSettingsGroupCard(content, {}, ctx.scale);
      card->addChild(makeSettingsLinkRow(
          i18n::tr("settings.displays.advanced"), i18n::tr("settings.displays.advanced-summary"), ctx.scale,
          [set = ctx.setAdvancedOpen, open = ctx.advancedOpen] {
            if (set) {
              set(!open);
            }
          },
          ctx.advancedOpen ? "chevron-down" : "chevron-right"
      ));
      if (!ctx.advancedOpen) {
        return;
      }
      if (head.adaptiveSyncReported) {
        addChoiceProperty(*card, head, ctx, "vrr", "settings.displays.vrr", {"disabled", "always", "fullscreen"});
      }
      addChoiceProperty(*card, head, ctx, "hdr", "settings.displays.hdr", {"off", "on", "auto", "fullscreen"});
      if (ctx.mirrors->property(head.name, "hdr") != "off") {
        addStepperProperty(*card, head, ctx, "sdr_white", "settings.displays.sdr-white", 80, 1000, 10, 203);
      }
      addToggleProperty(
          *card, head, ctx, "tearing", "settings.displays.tearing", i18n::tr("settings.displays.tearing-subtitle")
      );
      const std::string workspaces = ctx.mirrors->property(head.name, "workspaces");
      if (workspaces == "dynamic" || workspaces.empty()) {
        addStepperProperty(*card, head, ctx, "min_workspaces", "settings.displays.min-workspaces", 1, 64, 1, 1);
      }
      addSettingsRowSeparators(*card, ctx.scale);
    }

    // Extend or mirror, for exactly two enabled displays: either can mirror the other.
    void addMultipleDisplaysRow(Flex& body, const SettingsDisplaysContext& ctx, const std::string& selectedName) {
      const auto& heads = ctx.outputs->heads();
      std::vector<std::string> enabled;
      for (std::size_t i = 0; i < heads.size() && i < ctx.edits.size(); ++i) {
        if (ctx.edits[i].enabled) {
          enabled.push_back(heads[i].name);
        }
      }
      if (enabled.size() != 2 || ctx.mirrors == nullptr || !ctx.mirrors->ready() || !ctx.setMirror) {
        return;
      }
      const bool m0 = mirrorSourceOf(ctx, enabled[0]) != nullptr;
      const bool m1 = mirrorSourceOf(ctx, enabled[1]) != nullptr;
      const bool mirrored = m0 || m1;
      const std::string mirrorTarget = m0 ? enabled[0]
          : m1                            ? enabled[1]
                                          : (selectedName == enabled[1] ? enabled[0] : enabled[1]);
      const std::string mirrorSource = mirrorTarget == enabled[0] ? enabled[1] : enabled[0];
      body.addChild(SettingsControlFactory::makeRow(
          i18n::tr("settings.displays.multiple"),
          ui::segmented({
              .options = std::vector<ui::SegmentedOption>{
                  {.label = i18n::tr("settings.displays.extend")}, {.label = i18n::tr("settings.displays.mirror")}
              },
              .selectedIndex = mirrored ? 1U : 0U,
              .scale = ctx.scale,
              .onChange = [set = ctx.setMirror, mirrorTarget, mirrorSource](std::size_t index) {
                set(mirrorTarget, index == 1 ? mirrorSource : std::string{});
              },
          }),
          ctx.scale,
          i18n::tr(mirrored ? "settings.displays.mirror-subtitle" : "settings.displays.extend-subtitle")
      ));
    }

    // Built-in panels: screen lid-hold (lid_close = disable) and logind lid-switch keep-awake block.
    void addLidGroup(Flex& content, const OutputHead& head, const SettingsDisplaysContext& ctx) {
      if (!isBuiltIn(head)) {
        return;
      }
      const bool hasScreenHold = ctx.mirrors != nullptr && ctx.mirrors->ready() && static_cast<bool>(ctx.setProperty);
      const bool hasKeepAwake = static_cast<bool>(ctx.setLidKeepAwake);
      if (!hasScreenHold && !hasKeepAwake) {
        return;
      }
      Flex* body = addSettingsGroupCard(content, i18n::tr("settings.displays.lid"), ctx.scale);
      if (hasScreenHold) {
        const bool isLocked = locked(ctx, head, "lid_close");
        body->addChild(makeDisplayRow(
            i18n::tr("settings.displays.lid-close"),
            ui::toggle({
                .checked = ctx.mirrors->property(head.name, "lid_close") == "disable",
                .enabled = !isLocked,
                .scale = ctx.scale,
                .onChange = [setProperty = ctx.setProperty, target = head.name](bool on) {
                  setProperty(target, "lid_close", on ? "disable" : "keep");
                },
            }),
            ctx, head, isLocked, i18n::tr("settings.displays.lid-close-subtitle")
        ));
      }
      if (hasKeepAwake) {
        const std::string subtitleKey = ctx.lidIgnoredByPolicy
            ? "settings.displays.lid-keep-awake-ignored-subtitle"
            : "settings.displays.lid-keep-awake-subtitle";
        body->addChild(SettingsControlFactory::makeRow(
            i18n::tr("settings.displays.lid-keep-awake"),
            ui::toggle({
                .checked = ctx.lidKeepAwake,
                .enabled = ctx.lidKeepAwakeAvailable,
                .scale = ctx.scale,
                .onChange = [setLidKeepAwake = ctx.setLidKeepAwake](bool on) { setLidKeepAwake(on); },
            }),
            ctx.scale, i18n::tr(subtitleKey)
        ));
      }
      addSettingsRowSeparators(*body, ctx.scale);
    }

    std::string headSummary(
        const OutputHead& head, const OutputHeadConfig& config, const SettingsDisplaysContext& ctx, bool held
    ) {
      if (held) {
        return i18n::tr("settings.displays.held");
      }
      if (!config.enabled) {
        return i18n::tr("settings.displays.off");
      }
      const OutputMode* mode = effectiveMode(head, config);
      const std::string modeText = mode == nullptr ? std::string()
          : mode->refreshMhz > 0
          ? std::format("{} × {} · {}", mode->width, mode->height, roundedHz(mode->refreshMhz))
          : std::format("{} × {}", mode->width, mode->height);
      if (const std::string* source = mirrorSourceOf(ctx, head.name); source != nullptr) {
        const auto& heads = ctx.outputs->heads();
        const auto it = std::ranges::find(heads, *source, &OutputHead::name);
        const std::string mirrored = it != heads.end() && isBuiltIn(*it)
            ? i18n::tr("settings.displays.mirrors-built-in")
            : i18n::tr("settings.displays.mirrors", "name", it != heads.end() ? compactDisplayName(*it) : *source);
        return modeText.empty() ? mirrored : mirrored + " · " + modeText;
      }
      const double shownScale = config.scale > 0.0 ? config.scale : 1.0;
      const std::string scaleText = i18n::tr(
          "settings.displays.scale-summary", "percent", std::to_string(static_cast<int>(std::lround(shownScale * 100.0)))
      );
      return modeText.empty() ? scaleText : modeText + " · " + scaleText;
    }

    // Icon, name and one line of state, with the On switch; the status box says why a held panel is off.
    void addDisplayHead(
        Flex& card, const OutputHead& head, const OutputHeadConfig& config, const SettingsDisplaysContext& ctx,
        bool held
    ) {
      const float scale = ctx.scale;
      const bool onlyEnabled = config.enabled && std::ranges::count_if(ctx.edits, &OutputHeadConfig::enabled) == 1;
      auto row = ui::row({.align = FlexAlign::Center, .gap = Style::spaceMd * scale, .padding = Style::spaceSm * scale,
                          .fillWidth = true});
      row->addChild(ui::column(
          {.align = FlexAlign::Center, .justify = FlexJustify::Center, .fill = colorSpecFromRole(ColorRole::Fill1),
           .radius = Style::spaceSm * scale, .width = metrics::kRowHeight * scale,
           .height = metrics::kRowHeight * scale},
          ui::glyph({.glyph = isBuiltIn(head) ? "device-laptop" : "device-desktop", .glyphSize = 22.0F * scale,
                     .color = colorSpecFromRole(ColorRole::Label1)})
      ));
      row->addChild(ui::column(
          {.align = FlexAlign::Start, .gap = Style::spaceXs * 0.5F * scale, .flexGrow = 1.0F},
          ui::label({.text = displayName(head), .fontSize = Style::fontSizeTitle * scale,
                     .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}),
          makeLabel(headSummary(head, config, ctx, held), Style::fontSizeBody * scale,
                    colorSpecFromRole(ColorRole::Label2))
      ));
      if (!held) {
        zwlr_output_mode_v1* fallbackMode = nullptr;
        if (const OutputMode* m = defaultMode(head)) {
          fallbackMode = m->handle;
        }
        row->addChild(ui::toggle({
            .checked = config.enabled,
            .enabled = !onlyEnabled && !locked(ctx, head, "enabled"),
            .scale = scale,
            .onChange =
                [edit = ctx.edit, config, fallbackMode](bool enabled) {
                  OutputHeadConfig next = config;
                  next.enabled = enabled;
                  if (enabled && next.mode == nullptr) {
                    next.mode = fallbackMode;
                  }
                  if (enabled && next.scale <= 0.0) {
                    next.scale = 1.0;
                  }
                  edit(std::move(next));
                },
        }));
      }
      card.addChild(std::move(row));
      if (held) {
        std::string other;
        const auto& heads = ctx.outputs->heads();
        for (std::size_t i = 0; i < heads.size() && i < ctx.edits.size(); ++i) {
          if (ctx.edits[i].enabled && heads[i].name != head.name) {
            other = displayName(heads[i]);
            break;
          }
        }
        auto box = ui::row({.align = FlexAlign::Start, .gap = Style::spaceSm * scale,
                            .fill = colorSpecFromRole(ColorRole::Fill1), .radius = Style::spaceSm * scale,
                            .fillWidth = true,
                            .configure = [scale](Flex& flex) {
                              flex.setPadding(Style::spaceSm * scale, Style::spaceMd * scale, Style::spaceSm * scale,
                                              Style::spaceMd * scale);
                            }});
        box->addChild(ui::glyph({.glyph = "info-circle", .glyphSize = 16.0F * scale,
                                 .color = colorSpecFromRole(ColorRole::AccentText)}));
        box->addChild(ui::label({.text = i18n::tr("settings.displays.held-status", "name", other),
                                 .fontSize = Style::fontSizeBody * scale, .color = colorSpecFromRole(ColorRole::Label1),
                                 .flexGrow = 1.0F}));
        card.addChild(ui::column({.align = FlexAlign::Stretch, .paddingH = Style::spaceSm * scale}, std::move(box)));
      } else if (onlyEnabled) {
        card.addChild(ui::column({.align = FlexAlign::Stretch, .paddingH = Style::spaceSm * scale},
                                 makeSettingSubtitleLabel(i18n::tr("settings.displays.only-display"), scale)));
      }
    }

    void addDisplayGroups(
        Flex& content, const OutputHead& head, const OutputHeadConfig& config, const SettingsDisplaysContext& ctx,
        bool held
    ) {
      // A held panel shows only its lid switch: the rest applies once the lid opens.
      if (held || !config.enabled) {
        addLidGroup(content, head, ctx);
        return;
      }
      // A mirror is scaled to fit and has no place on the desktop, so only its mode and rotation matter.
      const bool mirror = mirrorSourceOf(ctx, head.name) != nullptr;
      if (!mirror) {
        addScaleRow(*addSettingsGroupCard(content, i18n::tr("settings.displays.size"), ctx.scale), head, config, ctx);
      }
      Flex* screen = addSettingsGroupCard(content, i18n::tr("settings.displays.screen"), ctx.scale);
      addModeRows(*screen, head, config, ctx);
      addRotationRow(*screen, head, config, ctx);
      if (!mirror && (ctx.mirrors == nullptr || !ctx.mirrors->ready()) && head.adaptiveSyncReported) {
        screen->addChild(SettingsControlFactory::makeRow(
            i18n::tr("settings.displays.adaptive-sync"),
            ui::toggle({
                .checked = config.adaptiveSync,
                .scale = ctx.scale,
                .onChange =
                    [edit = ctx.edit, config](bool enabled) {
                      OutputHeadConfig next = config;
                      next.adaptiveSync = enabled;
                      edit(std::move(next));
                    },
            }),
            ctx.scale
        ));
      }
      addSettingsRowSeparators(*screen, ctx.scale);

      auto others = ui::column({.align = FlexAlign::Stretch});
      addMultipleDisplaysRow(*others, ctx, head.name);
      if (!mirror) {
        addPlacementRow(*others, head, config, ctx);
      }
      if (!others->children().empty()) {
        Flex* body = addSettingsGroupCard(content, i18n::tr("settings.displays.others"), ctx.scale);
        while (!others->children().empty()) {
          body->addChild(others->removeChild(others->children().front().get()));
        }
        addSettingsRowSeparators(*body, ctx.scale);
      }

      addLidGroup(content, head, ctx);
      if (!mirror && ctx.mirrors != nullptr && ctx.mirrors->ready()) {
        addWorkspacesGroup(content, head, ctx);
        addAdvancedGroup(content, head, ctx);
      }
    }

    std::unique_ptr<Node> makeActionButton(
        std::string text, ButtonVariant variant, bool enabled, float scale, std::function<void()> onClick
    ) {
      return ui::button({
          .text = std::move(text),
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = Style::controlHeight * scale,
          .enabled = enabled,
          .variant = variant,
          .onClick = std::move(onClick),
      });
    }

    // The action bar: pinned under the page when the window gives a footer, so it stays in view while the page scrolls.
    void addActions(Flex& content, const SettingsDisplaysContext& ctx) {
      const float scale = ctx.scale;
      auto row =
          ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * scale, .fillWidth = true, .flexGrow = 1.0F});
      if (ctx.confirmSecondsLeft > 0) {
        row->addChild(makeLabel(i18n::tr("settings.displays.confirm-title"), Style::fontSizeBody * scale,
                                colorSpecFromRole(ColorRole::Label1), FontWeight::SemiBold));
        auto countdown = makeLabel(
            i18n::tr("settings.displays.confirm-countdown", "seconds", std::to_string(ctx.confirmSecondsLeft)),
            Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::Label2)
        );
        if (ctx.confirmLabelOut != nullptr) {
          *ctx.confirmLabelOut = countdown.get();
        }
        row->addChild(std::move(countdown));
        row->addChild(ui::spacer());
        row->addChild(
            makeActionButton(i18n::tr("settings.displays.revert"), ButtonVariant::Default, true, scale, ctx.revert)
        );
        row->addChild(
            makeActionButton(i18n::tr("settings.displays.keep"), ButtonVariant::Primary, true, scale, ctx.keep)
        );
      } else {
        const std::string message = !ctx.error.empty() ? ctx.error
            : ctx.dirty                               ? i18n::tr("settings.displays.pending")
                                                      : ctx.note;
        if (!message.empty()) {
          row->addChild(ui::label({
              .text = message,
              .fontSize = Style::fontSizeBody * scale,
              .color = colorSpecFromRole(ctx.error.empty() ? ColorRole::Label2 : ColorRole::DangerText),
              .flexGrow = 1.0F,
          }));
        } else {
          row->addChild(ui::spacer());
        }
        const bool idle = !ctx.outputs->busy();
        row->addChild(makeActionButton(
            i18n::tr("settings.displays.discard"), ButtonVariant::Default, ctx.dirty && idle, scale, ctx.discard
        ));
        row->addChild(makeActionButton(
            i18n::tr("settings.displays.apply"), ButtonVariant::Primary, ctx.dirty && idle, scale, ctx.apply
        ));
      }
      if (ctx.footer == nullptr) {
        content.addChild(std::move(row));
        return;
      }
      ctx.footer->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .height = 1.0F}));
      ctx.footer->addChild(ui::row(
          {.align = FlexAlign::Center, .justify = FlexJustify::Center, .minHeight = 56.0F * scale, .fillWidth = true,
           .configure = [scale](Flex& flex) {
             flex.setPadding(Style::spaceMd * scale, metrics::kPagePadding * scale, Style::spaceMd * scale,
                             metrics::kPagePadding * scale);
           }},
          ui::row({.align = FlexAlign::Center, .maxWidth = metrics::livePageWidth() * scale, .flexGrow = 1.0F},
                  std::move(row))
      ));
    }

  } // namespace

  std::pair<int, int> displayLogicalSize(const OutputHead& head, const OutputHeadConfig& config) {
    const OutputMode* mode = findMode(head, config.mode);
    if (mode == nullptr || config.scale <= 0.0) {
      return {0, 0};
    }
    const int w = static_cast<int>(std::lround(mode->width / config.scale));
    const int h = static_cast<int>(std::lround(mode->height / config.scale));
    // Odd wl_output_transform values rotate by 90 or 270 degrees.
    return config.transform % 2 == 1 ? std::pair{h, w} : std::pair{w, h};
  }

  std::pair<int, int> effectiveDisplayLogicalSize(const OutputHead& head, const OutputHeadConfig& config) {
    const OutputMode* mode = effectiveMode(head, config);
    if (mode == nullptr) {
      return {0, 0};
    }
    const double s = config.scale > 0.0 ? config.scale : 1.0;
    const int w = static_cast<int>(std::lround(mode->width / s));
    const int h = static_cast<int>(std::lround(mode->height / s));
    return config.transform % 2 == 1 ? std::pair{h, w} : std::pair{w, h};
  }

  std::pair<int, int> displayPlacementPosition(
      const OutputHeadConfig& anchor, std::pair<int, int> anchorSize, std::pair<int, int> size,
      DisplayPlacement placement
  ) {
    switch (placement) {
    case DisplayPlacement::RightOf:
      return {anchor.x + anchorSize.first, anchor.y};
    case DisplayPlacement::LeftOf:
      return {anchor.x - size.first, anchor.y};
    case DisplayPlacement::Above:
      return {anchor.x, anchor.y - size.second};
    case DisplayPlacement::Below:
      return {anchor.x, anchor.y + anchorSize.second};
    }
    return {anchor.x, anchor.y};
  }

  namespace {

    std::string_view trimAscii(std::string_view text) {
      while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) {
        text.remove_prefix(1);
      }
      while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
        text.remove_suffix(1);
      }
      return text;
    }

    bool startsWithIgnoreCase(std::string_view text, std::string_view prefix) {
      if (text.size() < prefix.size()) {
        return false;
      }
      for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(text[i])) != std::tolower(static_cast<unsigned char>(prefix[i]))) {
          return false;
        }
      }
      return true;
    }

    bool endsWithIgnoreCase(std::string_view text, std::string_view suffix) {
      if (text.size() < suffix.size()) {
        return false;
      }
      const std::size_t off = text.size() - suffix.size();
      for (std::size_t i = 0; i < suffix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(text[off + i]))
            != std::tolower(static_cast<unsigned char>(suffix[i]))) {
          return false;
        }
      }
      return true;
    }

  } // namespace

  std::string shortDisplayName(std::string_view make, std::string_view model, std::string_view fallback) {
    make = trimAscii(make);
    model = trimAscii(model);
    if (make.empty()) {
      return std::string(model.empty() ? fallback : model);
    }
    if (model.empty()) {
      return std::string(make);
    }
    if (startsWithIgnoreCase(model, make)) {
      return std::string(model);
    }
    constexpr std::array<std::string_view, 17> kSuffixes = {
        " OVERSEAS LIMITED", " ELECTRIC COMPANY", " CO., LTD.",   " CO., LTD",   " CO. LTD.",
        " CORPORATION",      " TECHNOLOGIES",     " TECHNOLOGY",  " ELECTRONICS", " LIMITED",
        " DISPLAY",          " INC.",             " INC",         " CORP.",       " CORP",
        " LTD.",             " LTD",
    };
    bool stripped = true;
    while (stripped) {
      stripped = false;
      for (const std::string_view suffix : kSuffixes) {
        if (endsWithIgnoreCase(make, suffix)) {
          make = trimAscii(make.substr(0, make.size() - suffix.size()));
          stripped = true;
          break;
        }
      }
    }
    if (make.empty() || startsWithIgnoreCase(model, make)) {
      return std::string(model);
    }
    if (make.size() + 1 + model.size() > 18) {
      if (const std::size_t space = make.find(' '); space != std::string_view::npos && space > 0) {
        make = make.substr(0, space);
      }
    }
    return std::string(make) + " " + std::string(model);
  }

  namespace {

    bool overlapsAny(std::span<const DisplayLayoutRect> rects, const DisplayLayoutRect& moved, int x, int y) {
      return std::ranges::any_of(rects, [&](const DisplayLayoutRect& o) {
        return o.active && o.index != moved.index && x < o.x + o.w && o.x < x + moved.w && y < o.y + o.h
            && o.y < y + moved.h;
      });
    }

    int snapAxis(int value, std::initializer_list<int> targets, int threshold) {
      int best = threshold + 1;
      int out = value;
      for (const int target : targets) {
        if (const int dist = std::abs(value - target); dist < best) {
          best = dist;
          out = target;
        }
      }
      return best <= threshold ? out : value;
    }

  } // namespace

  std::pair<int, int> snapDisplayPosition(
      std::span<const DisplayLayoutRect> rects, const DisplayLayoutRect& moved, int dx, int dy, int snapThreshold
  ) {
    const int rawX = moved.x + dx;
    const int rawY = moved.y + dy;
    int bestX = snapThreshold + 1;
    int bestY = snapThreshold + 1;
    int snapX = rawX;
    int snapY = rawY;
    const auto consider = [](int value, int target, int& best, int& out) {
      if (std::abs(value - target) < best) {
        best = std::abs(value - target);
        out = target;
      }
    };
    for (const DisplayLayoutRect& o : rects) {
      if (o.index == moved.index || !o.active) {
        continue;
      }
      consider(rawX, o.x + o.w, bestX, snapX);
      consider(rawX, o.x - moved.w, bestX, snapX);
      consider(rawX, o.x, bestX, snapX);
      consider(rawX, o.x + o.w - moved.w, bestX, snapX);
      consider(rawY, o.y + o.h, bestY, snapY);
      consider(rawY, o.y - moved.h, bestY, snapY);
      consider(rawY, o.y, bestY, snapY);
      consider(rawY, o.y + o.h - moved.h, bestY, snapY);
    }
    const int sx = bestX <= snapThreshold ? snapX : rawX;
    const int sy = bestY <= snapThreshold ? snapY : rawY;
    if (!overlapsAny(rects, moved, sx, sy)) {
      return {sx, sy};
    }

    // Over a neighbour, the moved centre picks the side: left or right while it is level with the neighbour, above or
    // below otherwise. A drag across a screen then lands beside it instead of jumping over it.
    for (const DisplayLayoutRect& o : rects) {
      if (o.index == moved.index || !o.active || !overlapsAny(std::span(&o, 1), moved, sx, sy)) {
        continue;
      }
      const int centreX = rawX + moved.w / 2;
      const int centreY = rawY + moved.h / 2;
      int px = 0;
      int py = 0;
      if (centreY >= o.y && centreY <= o.y + o.h) {
        px = centreX < o.x + o.w / 2 ? o.x - moved.w : o.x + o.w;
        py = snapAxis(
            std::clamp(rawY, o.y - moved.h, o.y + o.h), {o.y, o.y + o.h - moved.h, o.y + (o.h - moved.h) / 2},
            snapThreshold
        );
      } else {
        py = centreY < o.y ? o.y - moved.h : o.y + o.h;
        px = snapAxis(
            std::clamp(rawX, o.x - moved.w, o.x + o.w), {o.x, o.x + o.w - moved.w, o.x + (o.w - moved.w) / 2},
            snapThreshold
        );
      }
      if (!overlapsAny(rects, moved, px, py)) {
        return {px, py};
      }
      break;
    }

    // A third display blocks that side: take the nearest free edge of any active neighbour.
    bool found = false;
    long long bestDist2 = 0;
    std::pair<int, int> bestPos{moved.x, moved.y};
    const auto tryCandidate = [&](int cx, int cy) {
      if (overlapsAny(rects, moved, cx, cy)) {
        return;
      }
      const long long ddx = static_cast<long long>(cx) - rawX;
      const long long ddy = static_cast<long long>(cy) - rawY;
      const long long d2 = ddx * ddx + ddy * ddy;
      if (!found || d2 < bestDist2) {
        found = true;
        bestDist2 = d2;
        bestPos = {cx, cy};
      }
    };
    for (const DisplayLayoutRect& o : rects) {
      if (o.index == moved.index || !o.active) {
        continue;
      }
      const int clampedY = std::clamp(rawY, o.y - moved.h, o.y + o.h);
      const int alignedY = snapAxis(clampedY, {o.y, o.y + o.h - moved.h, o.y + (o.h - moved.h) / 2}, snapThreshold);
      tryCandidate(o.x - moved.w, alignedY);
      tryCandidate(o.x + o.w, alignedY);

      const int clampedX = std::clamp(rawX, o.x - moved.w, o.x + o.w);
      const int alignedX = snapAxis(clampedX, {o.x, o.x + o.w - moved.w, o.x + (o.w - moved.w) / 2}, snapThreshold);
      tryCandidate(alignedX, o.y - moved.h);
      tryCandidate(alignedX, o.y + o.h);

      // Corners as fallback when a third display blocks the flush side.
      for (const int cx : {o.x - moved.w, o.x + o.w}) {
        for (const int cy : {o.y - moved.h, o.y + o.h}) {
          tryCandidate(cx, cy);
        }
      }
    }
    return bestPos;
  }

  namespace {

    std::string selectedHeadName(const SettingsDisplaysContext& ctx) {
      const auto& heads = ctx.outputs->heads();
      for (const OutputHead& head : heads) {
        if (head.name == ctx.selected) {
          return head.name;
        }
      }
      return heads.empty() ? std::string{} : heads.front().name;
    }

    std::string tileName(const OutputHead& head) { return compactDisplayName(head); }

    // Layout rectangles scaled into a canvas; a drag moves the tile live and snaps cleanly against neighbours.
    void addArrangementCanvas(Flex& card, const SettingsDisplaysContext& ctx) {
      constexpr float kCanvasHeight = 200.0F;
      constexpr float kCanvasInset = 16.0F;
      // Room above for a model's top slab and below for a monitor's stand or a laptop's deck.
      const float kCanvasInsetY = Tokens::spaceP24;
      constexpr float kStandRoom = 28.0F;
      // About half the canvas: the size a display has beside another, so one alone does not fill it.
      constexpr float kMaxFaceHeight = kCanvasHeight * 0.48F;
      const float scale = ctx.scale;
      const float canvasWidth =
          std::max(metrics::kPickerTileWidth * 3.0F, metrics::livePageWidth() - Style::spaceLg * 2.0F);
      const auto& heads = ctx.outputs->heads();
      std::vector<DisplayLayoutRect> rects;
      std::vector<std::string> tags(heads.size());
      for (std::size_t i = 0; i < heads.size() && i < ctx.edits.size(); ++i) {
        if (mirrorSourceOf(ctx, heads[i].name) != nullptr || lidHeld(ctx, heads[i]) || !ctx.edits[i].enabled) {
          continue;
        }
        const auto [w, h] = effectiveDisplayLogicalSize(heads[i], ctx.edits[i]);
        if (w > 0 && h > 0) {
          rects.push_back({i, ctx.edits[i].x, ctx.edits[i].y, w, h, true});
        }
      }
      // A held panel keeps its place on the canvas, so the user sees where it comes back. A head that was off since
      // Settings bound has no position (0,0): when that place covers a display on the desktop, it joins the off row.
      std::vector<bool> heldPlaced(heads.size(), false);
      for (std::size_t i = 0; i < heads.size() && i < ctx.edits.size(); ++i) {
        if (mirrorSourceOf(ctx, heads[i].name) != nullptr || !lidHeld(ctx, heads[i])) {
          continue;
        }
        tags[i] = i18n::tr("settings.displays.tag-lid");
        const auto [w, h] = effectiveDisplayLogicalSize(heads[i], ctx.edits[i]);
        const DisplayLayoutRect held{i, ctx.edits[i].x, ctx.edits[i].y, w, h, false};
        if (w > 0 && h > 0 && !overlapsAny(rects, held, held.x, held.y)) {
          rects.push_back(held);
          heldPlaced[i] = true;
        }
      }
      if (rects.empty()) {
        return;
      }
      int minX = rects[0].x;
      int minY = rects[0].y;
      int maxX = rects[0].x + rects[0].w;
      int maxY = rects[0].y + rects[0].h;
      for (const DisplayLayoutRect& r : rects) {
        minX = std::min(minX, r.x);
        minY = std::min(minY, r.y);
        maxX = std::max(maxX, r.x + r.w);
        maxY = std::max(maxY, r.y + r.h);
      }
      // Off and mirroring heads sit in a row to the right of the layout so they stay selectable.
      const int gap = (maxX - minX) / 16 + 1;
      int nextX = maxX + gap;
      for (std::size_t i = 0; i < heads.size() && i < ctx.edits.size(); ++i) {
        const std::string* source = mirrorSourceOf(ctx, heads[i].name);
        if ((ctx.edits[i].enabled && source == nullptr) || heldPlaced[i]) {
          continue;
        }
        const auto [w, h] = effectiveDisplayLogicalSize(heads[i], ctx.edits[i]);
        if (w <= 0 || h <= 0) {
          continue;
        }
        rects.push_back({i, nextX, minY, w, h, false});
        if (lidHeld(ctx, heads[i])) {
          // Keeps its lid tag.
        } else if (source == nullptr) {
          tags[i] = i18n::tr("settings.displays.off");
        } else {
          const auto it = std::ranges::find(heads, *source, &OutputHead::name);
          tags[i] = it != heads.end() && isBuiltIn(*it)
              ? i18n::tr("settings.displays.tag-mirrors-built-in")
              : i18n::tr("settings.displays.tag-mirrors", "name", it != heads.end() ? tileName(*it) : *source);
        }
        nextX += w + gap;
        maxX = std::max(maxX, nextX - gap);
        maxY = std::max(maxY, minY + h);
      }
      // The width keeps room for the widest tile on each side, so a tile dragged past the end of the row stays seen.
      int widestActive = 0;
      int tallest = 0;
      int activeCount = 0;
      for (const DisplayLayoutRect& r : rects) {
        widestActive = r.active ? std::max(widestActive, r.w) : widestActive;
        tallest = std::max(tallest, r.h);
        activeCount += r.active ? 1 : 0;
      }
      // One display on its own would fill the canvas; it stays the size a display has beside another.
      const float fit = std::min({
          (canvasWidth - 2.0F * kCanvasInset) / static_cast<float>(std::max(1, maxX - minX + 2 * widestActive)),
          (kCanvasHeight - 2.0F * kCanvasInsetY - kStandRoom) / static_cast<float>(std::max(1, maxY - minY)),
          kMaxFaceHeight / static_cast<float>(std::max(1, tallest)),
      });
      // With one display on the desktop there is nothing to arrange it against: it can be picked, not dragged.
      const bool canArrange = activeCount >= 2;
      // The layout sits centred in the canvas; a dragged tile may use the canvas margin around it but not leave it.
      const float marginX = std::max(0.0F, canvasWidth - static_cast<float>(maxX - minX) * fit) * 0.5F * scale;
      const float marginY =
          std::max(0.0F, kCanvasHeight - kStandRoom - static_cast<float>(maxY - minY) * fit) * 0.5F * scale;
      const int snapThreshold = std::max(48, static_cast<int>(std::lround(kCanvasSnapScreenPx / std::max(0.01F, fit))));
      const std::string selectedName = selectedHeadName(ctx);
      const float layoutW = static_cast<float>(maxX - minX) * fit;
      const float layoutH = static_cast<float>(maxY - minY) * fit;

      auto layout = std::make_unique<PositionedLayout>();
      PositionedLayout* layoutPtr = layout.get();
      layout->setDirection(FlexDirection::Vertical);
      layout->setSize(layoutW * scale, (layoutH + kStandRoom) * scale);
      layout->setMinWidth(layoutW * scale);
      layout->setMinHeight((layoutH + kStandRoom) * scale);
      // The floor's vanishing point sits above the canvas centre; models and floor share it. The layout is centred
      // in the row, so the centre of a wider row is still the centre of this canvas.
      const float vpX = canvasWidth * 0.5F;
      const float vpY = -kCanvasHeight * 0.4F;
      // A lower screen paints after a higher one, so it covers the stand that hangs into it; a right one covers the
      // side slab of its left neighbour.
      std::vector<DisplayLayoutRect> paintOrder = rects;
      std::ranges::stable_sort(paintOrder, [](const DisplayLayoutRect& a, const DisplayLayoutRect& b) {
        return a.y != b.y ? a.y < b.y : a.x < b.x;
      });
      for (const DisplayLayoutRect& r : paintOrder) {
        const bool selected = heads[r.index].name == selectedName;
        const ColorSpec none = clearColorSpec();
        const Button::ButtonStateColors state{.bg = none, .border = none, .label = none};
        struct DragState {
          bool pressed = false;
          bool dragging = false;
          float pressLayoutX = 0.0F;
          float pressLayoutY = 0.0F;
          int lastNx = 0;
          int lastNy = 0;
          bool hovered = false;
          Button* button = nullptr;
          SvgArt* model = nullptr; // drawn lifted while hovered or dragged
        };
        auto drag = std::make_shared<DragState>();
        const bool positionLocked = locked(ctx, heads[r.index], "position");
        const bool draggable = r.active && !positionLocked && canArrange;
        const bool builtIn = isBuiltIn(heads[r.index]);
        const bool held = lidHeld(ctx, heads[r.index]);
        // A held built-in panel is a laptop with its lid shut; a held or mirroring display shows stripes.
        DisplayModelScreen screen = DisplayModelScreen::Off;
        if (r.active) {
          screen = DisplayModelScreen::Lit;
        } else if (held && builtIn) {
          screen = DisplayModelScreen::Closed;
        } else if (held || mirrorSourceOf(ctx, heads[r.index].name) != nullptr) {
          screen = DisplayModelScreen::Striped;
        } else {
          screen = DisplayModelScreen::Off;
        }
        const float tileW = static_cast<float>(r.w) * fit * scale;
        const float tileH = static_cast<float>(r.h) * fit * scale;
        // The model carries no text; the name and state are in the switcher, the head and this tooltip.
        std::string tooltip = tileName(heads[r.index]);
        if (!tags[r.index].empty()) {
          tooltip += " · " + tags[r.index];
        } else if (const OutputMode* m = effectiveMode(heads[r.index], ctx.edits[r.index])) {
          tooltip += std::format(" · {} × {}", m->width, m->height);
        }
        const char* stateGlyph = r.active ? nullptr
            : lidHeld(ctx, heads[r.index])  ? "device-laptop-off"
            : mirrorSourceOf(ctx, heads[r.index].name) != nullptr ? "copy"
                                                                   : "power";
        const float unit = fit * scale;
        const float restX = static_cast<float>(r.x - minX) * unit;
        const float restY = static_cast<float>(r.y - minY) * unit;

        layout->addChild(ui::button({
            .variant = ButtonVariant::Ghost,
            .customPalette = Button::ButtonPalette{
                .borderWidth = Style::focusRingWidth * scale, .normal = state, .hover = state, .pressed = state,
                .disabled = state
            },
            .tooltip = std::move(tooltip),
            .minWidth = tileW,
            .minHeight = tileH,
            .padding = (Style::focusRingWidth + Style::focusRingGap) * scale,
            .radius = Style::spaceSm * scale,
            .width = tileW,
            .height = tileH,
            .onPress = [drag, rects, r, unit, scale, restX, restY, snapThreshold, draggable, edit = ctx.edit,
                        select = ctx.select, name = heads[r.index].name,
                        config = ctx.edits[r.index]](float lx, float ly, bool pressed) {
              if (pressed) {
                drag->pressed = true;
                drag->dragging = false;
                drag->lastNx = r.x;
                drag->lastNy = r.y;
                if (drag->button != nullptr) {
                  drag->pressLayoutX = drag->button->x() + lx;
                  drag->pressLayoutY = drag->button->y() + ly;
                }
                return;
              }
              if (!std::exchange(drag->pressed, false)) {
                return;
              }
              if (drag->button != nullptr) {
                drag->button->setZIndex(0);
                drag->button->setCursorShape(draggable ? CursorShape::Grab : CursorShape::Pointer);
              }
              const bool wasDragging = std::exchange(drag->dragging, false);
              if (drag->model != nullptr) {
                drag->model->redraw();
              }
              if (!wasDragging || !draggable) {
                if (select) {
                  select(name);
                }
                return;
              }
              const int nx = drag->lastNx;
              const int ny = drag->lastNy;
              if (nx != r.x || ny != r.y) {
                OutputHeadConfig next = config;
                next.x = nx;
                next.y = ny;
                edit(std::move(next));
                if (select) {
                  select(name);
                }
              } else if (drag->button != nullptr) {
                drag->button->setPosition(restX, restY);
                drag->button->markPaintDirty();
              }
            },
            .configure = [drag, layoutPtr, rects, r, fit, unit, scale, minX, minY, restX, restY, snapThreshold,
                          marginX, marginY, draggable, screen, selected, stateGlyph, tileW, tileH, vpX, vpY,
                          builtIn](Button& button) {
              drag->button = &button;
              button.setTabStop(false);
              button.setDirection(FlexDirection::Vertical);
              button.setAlign(FlexAlign::Stretch);
              button.setCursorShape(draggable ? CursorShape::Grab : CursorShape::Pointer);
              button.setOnPointerMotion([drag, layoutPtr, rects, r, unit, scale, minX, minY, snapThreshold, draggable,
                                         marginX, marginY](float lx, float ly) {
                if (!drag->pressed || !draggable || drag->button == nullptr) {
                  return;
                }
                const float curLayoutX = drag->button->x() + lx;
                const float curLayoutY = drag->button->y() + ly;
                if (!drag->dragging) {
                  if (std::hypot(curLayoutX - drag->pressLayoutX, curLayoutY - drag->pressLayoutY)
                      < kDragStartPx * scale) {
                    return;
                  }
                  drag->dragging = true;
                  drag->button->setZIndex(10);
                  drag->button->setCursorShape(CursorShape::Grabbing);
                  if (drag->model != nullptr) {
                    drag->model->redraw();
                  }
                }
                const int dx = static_cast<int>(std::lround((curLayoutX - drag->pressLayoutX) / unit));
                const int dy = static_cast<int>(std::lround((curLayoutY - drag->pressLayoutY) / unit));
                const auto [nx, ny] = snapDisplayPosition(rects, r, dx, dy, snapThreshold);
                if (nx != drag->lastNx || ny != drag->lastNy) {
                  drag->lastNx = nx;
                  drag->lastNy = ny;
                  const float maxPreviewX = (layoutPtr != nullptr ? layoutPtr->width() : 0.0F) + marginX
                      - drag->button->width();
                  const float maxPreviewY = (layoutPtr != nullptr ? layoutPtr->height() : 0.0F) - kStandRoom * scale
                      + marginY - drag->button->height();
                  drag->button->setPosition(
                      std::clamp(static_cast<float>(nx - minX) * unit, -marginX, std::max(-marginX, maxPreviewX)),
                      std::clamp(static_cast<float>(ny - minY) * unit, -marginY, std::max(-marginY, maxPreviewY))
                  );
                  drag->button->markPaintDirty();
                  if (layoutPtr != nullptr) {
                    layoutPtr->markPaintDirty();
                  }
                }
              });
              if (InputArea* area = button.inputArea()) {
                area->setOnCancel([drag, draggable, restX, restY] {
                  drag->pressed = false;
                  drag->dragging = false;
                  if (drag->button != nullptr) {
                    drag->button->setZIndex(0);
                    drag->button->setCursorShape(draggable ? CursorShape::Grab : CursorShape::Pointer);
                    drag->button->setPosition(restX, restY);
                    drag->button->markPaintDirty();
                  }
                  if (drag->model != nullptr) {
                    drag->model->redraw();
                  }
                });
              }
              // Under the pointer the model rises a little and shows a faint ring; picked up, it rises further.
              const auto hover = [drag](bool on) {
                drag->hovered = on;
                if (drag->model != nullptr) {
                  drag->model->redraw();
                }
              };
              button.setOnEnter([hover] { hover(true); });
              button.setOnLeave([hover] { hover(false); });

              // The model in canvas units; its face is the tile inside the selection ring.
              const float tileX = (marginX + restX) / scale;
              const float tileY = (marginY + restY) / scale;
              const DisplayModelSpec spec{
                  .laptop = builtIn,
                  .x = tileX + kRingInset,
                  .y = tileY + kRingInset,
                  .w = tileW / scale - 2.0F * kRingInset,
                  .h = tileH / scale - 2.0F * kRingInset,
                  .vpX = vpX,
                  .vpY = vpY,
                  .screen = screen,
                  .selected = selected,
                  .ringOffset = kRingInset - Style::focusRingWidth * 0.5F,
                  .ringWidth = Style::focusRingWidth,
                  .accent = colorForRole(ColorRole::Accent),
              };
              const DisplayModelArt art = displayModelArt(spec);
              auto model = std::make_unique<SvgArt>(
                  [spec, drag](float /*width*/, float /*height*/) {
                    DisplayModelSpec now = spec;
                    now.accent = colorForRole(ColorRole::Accent);
                    now.hovered = drag->hovered;
                    now.lift = drag->dragging ? kDisplayModelMaxLift : drag->hovered ? 1.5F : 0.0F;
                    return displayModelArt(now).svg;
                  },
                  art.w * scale, art.h * scale
              );
              model->setPosition((art.x - tileX) * scale, (art.y - tileY) * scale);
              drag->model = model.get();
              button.addChild(std::move(model));
              if (stateGlyph != nullptr && tileH >= 28.0F * scale) {
                button.addChild(ui::column(
                    {.align = FlexAlign::Center, .justify = FlexJustify::Center, .flexGrow = 1.0F},
                    // A shut lid leaves the floor showing where the screen was, so there the glyph takes the label colour.
                    ui::glyph({.glyph = stateGlyph, .glyphSize = 16.0F * scale,
                               .color = screen == DisplayModelScreen::Closed ? colorSpecFromRole(ColorRole::Label2)
                                                                             : fixedColorSpec(rgbaHex(0xFFFFFF99))})
                ));
              }
              button.setParticipatesInLayout(false);
              button.setPosition(restX, restY);
            },
        }));
      }
      auto canvas = std::make_unique<ArrangementCanvas>(std::make_unique<SvgArt>(
          [scale](float width, float height) {
            const float w = width / scale;
            const float h = height / scale;
            return displayFloorSvg(w, h, w * 0.5F, -kCanvasHeight * 0.4F, isResolvedLightTheme());
          },
          canvasWidth * scale, kCanvasHeight * scale
      ));
      canvas->setDirection(FlexDirection::Horizontal);
      canvas->setAlign(FlexAlign::Center);
      canvas->setJustify(FlexJustify::Center);
      canvas->setRadius(Style::spaceSm * scale);
      canvas->setMinHeight(kCanvasHeight * scale);
      canvas->setFillWidth(true);
      canvas->setClipRadii(Radii(Style::spaceSm * scale));
      canvas->addChild(std::move(layout));
      card.addChild(std::move(canvas));
    }

    // A named switcher under the canvas, so a small tile is not the only way to pick a display.
    void addDisplaySwitcher(Flex& card, const SettingsDisplaysContext& ctx, const std::string& selectedName) {
      const auto& heads = ctx.outputs->heads();
      std::vector<ui::SegmentedOption> options;
      std::vector<std::string> names;
      std::size_t selected = 0;
      for (const OutputHead& head : heads) {
        if (head.name == selectedName) {
          selected = names.size();
        }
        options.push_back({.label = compactDisplayName(head)});
        names.push_back(head.name);
      }
      const float scale = ctx.scale;
      auto row = ui::row(
          {.align = FlexAlign::Center, .gap = Style::spaceSm * scale, .paddingV = Style::spaceXs * scale,
           .fillWidth = true},
          ui::segmented({
              .options = std::move(options),
              .selectedIndex = selected,
              .scale = scale,
              .onChange = [select = ctx.select, names = std::move(names)](std::size_t index) {
                if (select && index < names.size()) {
                  select(names[index]);
                }
              },
          })
      );
      if (metrics::livePageWidth() >= Tokens::componentPageColumnPairMin) {
        row->addChild(ui::spacer());
        row->addChild(makeLabel(i18n::tr("settings.displays.drag-hint"), Style::fontSizeCaption * scale,
                                colorSpecFromRole(ColorRole::Label2)));
      }
      card.addChild(std::move(row));
      card.addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .height = 1.0F}));
    }

  } // namespace

  void addSettingsDisplays(Flex& content, const SettingsDisplaysContext& ctx) {
    if (ctx.outputs == nullptr || !ctx.outputs->ready()) {
      content.addChild(makeSettingSubtitleLabel(i18n::tr("settings.displays.unavailable"), ctx.scale));
      return;
    }
    const auto& heads = ctx.outputs->heads();
    const std::string selectedName = selectedHeadName(ctx);
    for (std::size_t i = 0; i < heads.size() && i < ctx.edits.size(); ++i) {
      if (heads[i].name != selectedName) {
        continue;
      }
      const bool held = lidHeld(ctx, heads[i]);
      Flex* card = addSettingsGroupCard(content, {}, ctx.scale);
      spanPageColumns(content);
      card->setGap(Style::spaceSm * ctx.scale);
      // The canvas shows the setup as it is, one display included; the switcher only helps with two or more.
      addArrangementCanvas(*card, ctx);
      if (heads.size() >= 2) {
        addDisplaySwitcher(*card, ctx, selectedName);
      }
      addDisplayHead(*card, heads[i], ctx.edits[i], ctx, held);
      addDisplayGroups(content, heads[i], ctx.edits[i], ctx, held);
    }
    addActions(content, ctx);
  }

} // namespace settings
