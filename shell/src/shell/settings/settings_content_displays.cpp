#include "shell/settings/settings_content_displays.h"

#include "core/input/cursor_shape.h"
#include "i18n/i18n.h"
#include "render/core/color.h"
#include "render/scene/input_area.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_places.h"
#include "shell/settings/settings_display_models.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/settings/settings_svg_art.h"
#include "system/brightness_service.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/segmented.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <filesystem>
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

  using settings::SvgArt;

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
    constexpr float kLockedOpacity = 0.55F;
    constexpr float kRefreshWidth = metrics::kSelectWidth * 0.6F;
    constexpr float kBesideWidth = metrics::kSelectWidth * 0.85F;
    constexpr float kSliderWidth = 320.0F;
    constexpr float kRingInset = Style::focusRingWidth + Style::focusRingGap;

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

    bool lidHeld(const SettingsDisplaysContext& ctx, const OutputHead& head) {
      return property(ctx, head, "lid_hold") == "1";
    }

    std::string roundedHz(std::int32_t refreshMhz) {
      return std::format("{} Hz", static_cast<int>(std::lround(static_cast<double>(refreshMhz) / 1000.0)));
    }

    // Without a `width` it takes the room its row has.
    std::unique_ptr<Node> makeDisplaySelect(
        std::vector<std::string> options, std::optional<std::size_t> selected, float scale,
        std::function<void(std::size_t)> onSelect, bool enabled = true,
        std::optional<float> width = metrics::kSelectWidth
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
          .width = width ? std::optional(*width * scale) : std::nullopt,
          .height = Style::controlHeight * scale,
          .flexGrow = width ? 0.0F : 1.0F,
          .onSelectionChanged = [onSelect = std::move(onSelect)](std::size_t index, std::string_view) {
            onSelect(index);
          },
      });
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

    std::string text(std::string_view key) { return i18n::tr("settings.displays." + std::string(key)); }

    // The selected display's settings; those config.toml owns show their value, take no input, and are told under the
    // group.
    struct Screen {
      const SettingsDisplaysContext& ctx;
      const OutputHead& head;
      const OutputHeadConfig& config;
      bool anyLocked = false;

      [[nodiscard]] bool mine(std::string_view key) {
        const bool open = !locked(ctx, head, key);
        anyLocked = anyLocked || !open;
        return open;
      }
      [[nodiscard]] bool hasProperties() const {
        return ctx.mirrors != nullptr && ctx.mirrors->ready() && static_cast<bool>(ctx.setProperty);
      }
      [[nodiscard]] std::string property(std::string_view key) const { return ctx.mirrors->property(head.name, key); }
    };

    // The text on a window in the size it would have; the larger, the fewer lines.
    std::string sizeBody(double size) {
      const std::string ink = picture::fill(ColorRole::Fill3);
      std::string out = picture::rect({8, 6, 64, 60}, 3.0F, picture::fill(picture::sheetColor()));
      const auto line = static_cast<float>(1.4 + (size - 1.0) * 3.4);
      constexpr std::array<float, 4> kLengths{52.0F, 40.0F, 48.0F, 28.0F};
      std::size_t at = 0;
      for (float y = 11.0F; y + line < 48.0F; y += line * 2.0F + 1.0F) {
        out += picture::rect({14, y, kLengths[at++ % kLengths.size()], line}, line * 0.5F, ink);
      }
      return out;
    }

    void addSize(Flex& group, Screen& screen) {
      const float scale = screen.ctx.scale;
      std::vector<double> sizes = {2.0, 1.75, 1.5, 1.25, 1.0};
      const double now = screen.config.scale > 0.0 ? screen.config.scale : 1.0;
      const auto same = [now](double size) { return std::abs(size - now) < 0.001; };
      if (std::ranges::none_of(sizes, same)) {
        sizes.push_back(now);
        std::ranges::sort(sizes, std::greater<>{});
      }
      const Miniature mini{.renderer = screen.ctx.renderer, .wallpaper = screen.ctx.wallpaper};
      std::vector<pieces::PictureChoice> choices;
      for (const double size : sizes) {
        choices.push_back({
            .value = std::format("{}", size),
            .label = size == sizes.front() ? text("scale-larger")
                : size == sizes.back()     ? text("scale-space")
                                           : std::format("{} %", std::lround(size * 100.0)),
            .selected = same(size),
            .draw = [mini, size](float width) { return mini.draw(width, [size] { return sizeBody(size); }); },
        });
      }
      const bool open = screen.mine("scale");
      auto pictures = pieces::pictures(
          std::move(choices), scale,
          [edit = screen.ctx.edit, config = screen.config, open](const std::string& value) {
            OutputHeadConfig next = config;
            if (open && std::from_chars(value.data(), value.data() + value.size(), next.scale).ec == std::errc{}) {
              edit(std::move(next));
            }
          }
      );
      pictures->setFillWidth(false);
      pictures->setPadding(Tokens::spaceP8 * scale, 0.0F);
      auto row = group::row(text("size"), std::move(pictures), scale);
      if (!open) {
        row->setOpacity(kLockedOpacity);
      }
      group.addChild(std::move(row));
    }

    void addMode(Flex& group, Screen& screen) {
      const auto& [ctx, head, config, anyLocked] = screen;
      const float scale = ctx.scale;
      const OutputMode* current = findMode(head, config.mode);
      const auto sizes = modeSizes(head);
      if (sizes.empty()) {
        return;
      }
      const bool open = screen.mine("mode");
      const std::pair<int, int> currentSize =
          current != nullptr ? std::pair{current->width, current->height} : sizes.front();
      auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});

      std::vector<std::string> sizeLabels;
      std::vector<zwlr_output_mode_v1*> bestModes;
      for (const auto& size : sizes) {
        const std::string label = std::format("{} × {}", size.first, size.second);
        sizeLabels.push_back(
            size == sizes.front() && sizes.size() > 1 ? i18n::tr("settings.displays.resolution-best", "size", label)
                                                      : label
        );
        bestModes.push_back(modesOfSize(head, size).front()->handle);
      }
      const auto pickMode = [&](std::vector<zwlr_output_mode_v1*> modes) {
        return [edit = ctx.edit, config = config, modes = std::move(modes)](std::size_t index) {
          OutputHeadConfig next = config;
          next.mode = modes[index];
          edit(std::move(next));
        };
      };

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
      if (sizes.size() == 1 && refreshModes.size() == 1) {
        // Nothing to choose.
        group.addChild(group::row(
            text("mode"),
            page_rows::valueText(
                current != nullptr && current->refreshMhz > 0 ? sizeLabels.front() + ", " + refreshLabels.front()
                                                              : sizeLabels.front(),
                scale
            ),
            scale
        ));
        return;
      }
      const auto sizeAt = static_cast<std::size_t>(std::ranges::find(sizes, currentSize) - sizes.begin());
      row->addChild(makeDisplaySelect(
          std::move(sizeLabels), sizeAt, scale, pickMode(std::move(bestModes)), open && sizes.size() > 1
      ));
      const bool several = refreshModes.size() > 1 || !refreshIndex;
      row->addChild(makeDisplaySelect(
          std::move(refreshLabels), refreshIndex, scale, pickMode(std::move(refreshModes)), open && several,
          kRefreshWidth
      ));

      // "<hz> <reason>" while the compositor's refresh cap holds this display below its fastest mode.
      const std::string cap = property(ctx, head, "refresh_cap");
      group.addChild(group::row(
          text("mode"), std::move(row), scale,
          cap.empty() ? std::string{} : i18n::tr("settings.displays.refresh-capped", "hz", cap.substr(0, cap.find(' ')))
      ));
    }

    // A slider of a fixed width at the end of its row.
    void addSliderRow(Flex& group, std::string title, pieces::Amount amount, float scale) {
      auto slider = pieces::amount(std::move(amount), scale);
      slider->setFillWidth(false);
      slider->setMinWidth(kSliderWidth * scale);
      group.addChild(group::row(std::move(title), std::move(slider), scale));
    }

    void addBrightness(Flex& group, const Screen& screen) {
      const auto& ctx = screen.ctx;
      const BrightnessDisplay* display =
          ctx.brightness != nullptr ? ctx.brightness->findDisplay(screen.head.name) : nullptr;
      if (display == nullptr || !display->controllable || !ctx.setBrightness) {
        return;
      }
      const auto set = [set = ctx.setBrightness, id = display->id](double value) { set(id, value); };
      addSliderRow(
          group, text("brightness"),
          {
              .value = display->brightness,
              .name = text("brightness"),
              .low = pieces::amountWord(text("dim"), ctx.scale),
              .high = pieces::amountWord(text("bright"), ctx.scale),
              .moved = set,
              .rest = {},
              .commit = {},
              .out = ctx.brightnessSlider,
          },
          ctx.scale
      );
    }

    // The screen turns with the computer now, over the rotation chosen here.
    bool turnsByItself(const Screen& screen) { return screen.hasProperties() && screen.property("rotation") == "on"; }

    void addRotation(Flex& group, Screen& screen) {
      const float scale = screen.ctx.scale;
      const bool open = screen.mine("transform") && !turnsByItself(screen);
      std::vector<std::string> labels = {text("rotation-normal"), "90°", "180°", "270°"};
      const auto pick = [edit = screen.ctx.edit, config = screen.config](std::size_t index) {
        OutputHeadConfig next = config;
        next.transform = static_cast<std::int32_t>(index);
        edit(std::move(next));
      };
      std::unique_ptr<Node> control;
      if (screen.config.transform <= 3) {
        std::vector<ui::SegmentedOption> options;
        for (std::string& label : labels) {
          options.push_back({.label = std::move(label)});
        }
        control = ui::segmented({
            .options = std::move(options),
            .selectedIndex = static_cast<std::size_t>(screen.config.transform),
            .scale = scale,
            .enabled = open,
            .onChange = pick,
        });
      } else {
        // Flipped, which only the config can do.
        control = makeDisplaySelect(std::move(labels), std::nullopt, scale, pick, open);
      }
      group.addChild(group::row(text("rotation"), std::move(control), scale));
    }

    // Where the display stands against another; the drawing above does the same by hand.
    void addPlacement(Flex& group, Screen& screen) {
      const auto& [ctx, head, config, anyLocked] = screen;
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
      const bool open = screen.mine("position");
      const auto move = [edit = ctx.edit, config = config](std::pair<int, int> to) {
        OutputHeadConfig next = config;
        std::tie(next.x, next.y) = to;
        edit(std::move(next));
      };
      if (targets.size() == 1) {
        const Target target = targets.front();
        const OutputHeadConfig& other = ctx.edits[target.index];
        const auto now = placementSide(config, size, other, target.size);
        std::vector<ui::SegmentedOption> options;
        std::vector<std::pair<int, int>> positions;
        std::size_t selected = 0;
        for (const auto& [placement, key] : std::array{
                 std::pair{DisplayPlacement::LeftOf, "place-left"},
                 std::pair{DisplayPlacement::RightOf, "place-right"},
                 std::pair{DisplayPlacement::Above, "place-above"},
                 std::pair{DisplayPlacement::Below, "place-below"},
             }) {
          if (now == placement) {
            selected = options.size();
          }
          options.push_back({.label = text(key)});
          positions.push_back(displayPlacementPosition(other, target.size, size, placement));
        }
        group.addChild(group::row(
            i18n::tr("settings.displays.position-relative", "name", compactDisplayName(heads[target.index])),
            ui::segmented({
                .options = std::move(options),
                .selectedIndex = selected,
                .scale = ctx.scale,
                .enabled = open,
                .onChange = [move, positions](std::size_t index) { move(positions[index]); },
            }),
            ctx.scale
        ));
        return;
      }

      std::vector<std::pair<int, int>> positions;
      std::vector<std::string> labels;
      std::optional<std::size_t> selected;
      for (const Target& target : targets) {
        const OutputHeadConfig& other = ctx.edits[target.index];
        for (const auto& [placement, key] : std::array{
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
      group.addChild(group::row(
          text("position"),
          makeDisplaySelect(
              std::move(labels), selected, ctx.scale,
              [move, positions](std::size_t index) { move(positions[index]); }, open
          ),
          ctx.scale
      ));
    }

    // Extend or mirror, for exactly two enabled displays: either can mirror the other.
    void addBoth(Flex& group, const SettingsDisplaysContext& ctx, const std::string& selectedName) {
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
      const std::string target = m0 ? enabled[0]
          : m1                      ? enabled[1]
                                    : (selectedName == enabled[1] ? enabled[0] : enabled[1]);
      const std::string source = target == enabled[0] ? enabled[1] : enabled[0];
      group.addChild(group::row(
          text("multiple"),
          ui::segmented({
              .options = std::vector<ui::SegmentedOption>{{.label = text("extend")}, {.label = text("mirror")}},
              .selectedIndex = m0 || m1 ? 1U : 0U,
              .scale = ctx.scale,
              .onChange = [set = ctx.setMirror, target, source](std::size_t index) {
                set(target, index == 1 ? source : std::string{});
              },
          }),
          ctx.scale
      ));
    }

    void addChoice(
        Flex& group, Screen& screen, std::string_view key, std::string_view labelKey,
        std::initializer_list<std::string_view> values, bool segmented = false
    ) {
      const std::string current = screen.property(key);
      std::vector<std::string> labels;
      std::vector<std::string> choices;
      std::optional<std::size_t> selected;
      for (const std::string_view value : values) {
        if (value == current) {
          selected = choices.size();
        }
        choices.emplace_back(value);
        labels.push_back(text(std::string(labelKey) + "-options." + std::string(value)));
      }
      const bool open = screen.mine(key);
      const auto pick = [set = screen.ctx.setProperty, target = screen.head.name, key = std::string(key),
                         choices](std::size_t index) { set(target, key, choices[index]); };
      std::unique_ptr<Node> control;
      if (segmented && selected) {
        std::vector<ui::SegmentedOption> options;
        for (std::string& label : labels) {
          options.push_back({.label = std::move(label)});
        }
        control = ui::segmented({
            .options = std::move(options),
            .selectedIndex = selected,
            .scale = screen.ctx.scale,
            .enabled = open,
            .onChange = pick,
        });
      } else {
        control = makeDisplaySelect(std::move(labels), selected, screen.ctx.scale, pick, open, kBesideWidth);
      }
      group.addChild(group::row(text(labelKey), std::move(control), screen.ctx.scale));
    }

    void addSwitch(
        Flex& group, Screen& screen, std::string_view key, std::string_view labelKey, std::string_view on = "true",
        std::string_view off = "false", std::string subtitle = {}
    ) {
      const bool open = screen.mine(key);
      group.addChild(group::row(
          text(labelKey),
          ui::toggle({
              .checked = screen.property(key) == on,
              .enabled = open,
              .scale = screen.ctx.scale,
              .onChange = [set = screen.ctx.setProperty, target = screen.head.name, key = std::string(key),
                           on = std::string(on),
                           off = std::string(off)](bool checked) { set(target, key, checked ? on : off); },
          }),
          screen.ctx.scale, std::move(subtitle)
      ));
    }

    void addNumber(
        Flex& group, Screen& screen, std::string_view key, std::string_view labelKey, int min, int max, int step,
        int fallback
    ) {
      const std::string current = screen.property(key);
      int value = fallback;
      std::from_chars(current.data(), current.data() + current.size(), value);
      const bool open = screen.mine(key);
      group.addChild(group::row(
          text(labelKey),
          ui::stepper({
              .minValue = min,
              .maxValue = max,
              .step = step,
              .value = value,
              .enabled = open,
              .scale = screen.ctx.scale,
              .onValueCommitted = [set = screen.ctx.setProperty, target = screen.head.name, key = std::string(key)](
                                      int committed
                                  ) { set(target, key, std::to_string(committed)); },
          }),
          screen.ctx.scale
      ));
    }

    // Built-in panels: what the lid does to the screen, and to the apps.
    void addLid(Flex& content, Screen& screen) {
      const auto& ctx = screen.ctx;
      const bool keepsAwake = static_cast<bool>(ctx.setLidKeepAwake);
      if (!isBuiltIn(screen.head) || (!screen.hasProperties() && !keepsAwake)) {
        return;
      }
      Flex& group = group::add(content, text("lid"), ctx.scale);
      if (screen.hasProperties()) {
        addSwitch(group, screen, "lid_close", "lid-close", "disable", "keep", text("lid-close-subtitle"));
      }
      if (keepsAwake) {
        group.addChild(group::row(
            text("lid-keep-awake"),
            ui::toggle({
                .checked = ctx.lidKeepAwake,
                .enabled = ctx.lidKeepAwakeAvailable,
                .scale = ctx.scale,
                .onChange = [set = ctx.setLidKeepAwake](bool on) { set(on); },
            }),
            ctx.scale, text(ctx.lidIgnoredByPolicy ? "lid-keep-awake-ignored-subtitle" : "lid-keep-awake-subtitle")
        ));
      }
      group::rule(group, ctx.scale);
    }

    // The display's workspaces: as needed or a fixed count, their axis, and wrap-around.
    void addWorkspaces(Flex& content, Screen& screen, const std::string& of) {
      const float scale = screen.ctx.scale;
      Flex& group = group::add(content, text("workspaces") + of, scale);
      const std::string workspaces = screen.property("workspaces");
      const bool named = workspaces == "named";
      if (!named) {
        const bool dynamic = workspaces == "dynamic" || workspaces.empty();
        const bool open = screen.mine("workspaces");
        group.addChild(group::row(
            text("workspace-count"),
            ui::segmented({
                .options =
                    std::vector<ui::SegmentedOption>{
                        {.label = text("workspaces-options.dynamic")}, {.label = text("workspaces-options.fixed")}
                    },
                .selectedIndex = dynamic ? 0U : 1U,
                .scale = scale,
                .enabled = open,
                .onChange =
                    [set = screen.ctx.setProperty, target = screen.head.name, dynamic](std::size_t index) {
                      if ((index == 0) != dynamic) {
                        set(target, "workspaces", index == 0 ? "dynamic" : "4");
                      }
                    },
            }),
            scale
        ));
        if (dynamic) {
          addNumber(group, screen, "min_workspaces", "min-workspaces", 1, 64, 1, 1);
        } else {
          addNumber(group, screen, "workspaces", "workspace-fixed-count", 1, 64, 1, 4);
        }
      }
      addChoice(group, screen, "workspace_axis", "workspace-axis", {"vertical", "horizontal"}, true);
      addSwitch(group, screen, "cyclic_workspaces", "cyclic-workspaces");
      group::rule(group, scale);
      if (named) {
        content.addChild(pieces::note(text("workspaces-named"), scale));
      }
    }

    // No correction, the colors the screen describes itself, a profile on this computer, or a file to add.
    void addColorProfile(Flex& group, Screen& screen) {
      const auto& ctx = screen.ctx;
      const std::string now = screen.property("color_profile");
      std::vector<std::string> values = {""};
      std::vector<std::string> labels = {text("color-none")};
      if (screen.property("native_colors") == "1" || now == "display") {
        values.emplace_back("display");
        labels.push_back(text("color-own"));
      }
      for (const ColorProfileFile& file : ctx.colorProfiles) {
        values.push_back(file.path);
        labels.push_back(file.name);
      }
      if (!std::ranges::contains(values, now)) {
        const std::string name = screen.property("color_profile_name");
        values.push_back(now);
        labels.push_back(name.empty() ? std::filesystem::path(now).filename().string() : name);
      }
      const auto selected = static_cast<std::size_t>(std::ranges::find(values, now) - values.begin());
      if (ctx.addColorProfile) {
        labels.push_back(text("color-add"));
      }
      const bool open = screen.mine("color_profile");
      const auto pick = [set = ctx.setProperty, add = ctx.addColorProfile, target = screen.head.name,
                         values](std::size_t index) {
        if (index < values.size()) {
          set(target, "color_profile", values[index]);
        } else {
          add(target);
        }
      };
      group.addChild(group::row(
          text("color-profile"), makeDisplaySelect(std::move(labels), selected, ctx.scale, pick, open, kBesideWidth),
          ctx.scale
      ));
    }

    void addGames(Flex& content, Screen& screen, const std::string& of) {
      const float scale = screen.ctx.scale;
      const bool profiles = screen.ctx.mirrors->reports(screen.head.name, "color_profile");
      Flex& group = group::add(content, text(profiles ? "color-games" : "games") + of, scale);
      if (profiles) {
        addColorProfile(group, screen);
      }
      if (screen.head.adaptiveSyncReported) {
        addChoice(group, screen, "vrr", "vrr", {"disabled", "games", "fullscreen", "always"});
      }
      addChoice(group, screen, "hdr", "hdr", {"off", "on", "auto", "fullscreen"});
      if (screen.property("hdr") != "off") {
        addNumber(group, screen, "sdr_white", "sdr-white", 80, 1000, 10, 203);
      }
      addSwitch(group, screen, "tearing", "tearing", "true", "false", text("tearing-subtitle"));
      group::rule(group, scale);
      if (const std::string state = profiles ? screen.property("color_profile_state") : std::string{};
          state == "failed" || state == "hdr") {
        const bool failed = state == "failed";
        content.addChild(
            pieces::note(
                text(failed ? "color-failed" : "color-hdr"), scale, failed ? ColorRole::DangerText : ColorRole::Label2
            )
        );
      }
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

    // The only display: a small drawing of it beside its name.
    std::unique_ptr<Flex>
    onlyDisplay(const OutputHead& head, const OutputHeadConfig& config, const SettingsDisplaysContext& ctx) {
      // In the drawing's own units: all of it, and the most the screen takes.
      constexpr picture::Place kAll{0, 0, 124, 92};
      constexpr picture::Place kFace{0, 0, 104, 72};
      const float scale = ctx.scale;
      auto [w, h] = effectiveDisplayLogicalSize(head, config);
      if (w <= 0 || h <= 0) {
        std::tie(w, h) = std::pair{16, 9};
      }
      const float fit = std::min(kFace.w / static_cast<float>(w), kFace.h / static_cast<float>(h));
      const picture::Place face{
          (kAll.w - static_cast<float>(w) * fit) * 0.5F,
          (kAll.h - kDisplayModelStand - static_cast<float>(h) * fit) * 0.5F, static_cast<float>(w) * fit,
          static_cast<float>(h) * fit
      };
      Picture drawing(kAll.w * scale, kAll.w, kAll.h, 0.0F);
      drawing.root().setFill(clearColorSpec());
      drawing.art([face, laptop = isBuiltIn(head)] {
        return displayModelArt({
                                   .laptop = laptop,
                                   .x = face.x,
                                   .y = face.y,
                                   .w = face.w,
                                   .h = face.h,
                                   .stand = colorForRole(ColorRole::Label3),
                               })
            .svg;
      });
      drawing.wallpaper(
          ctx.renderer, ctx.wallpaper,
          {face.x + kDisplayModelBezel, face.y + kDisplayModelBezel, face.w - 2.0F * kDisplayModelBezel,
           face.h - 2.0F * kDisplayModelBezel},
          kDisplayModelRound - kDisplayModelBezel
      );
      drawing.root().setHitTestVisible(false);
      auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP16 * scale, .fillWidth = true});
      row->addChild(drawing.take());
      row->addChild(
          ui::column(
              {.align = FlexAlign::Start, .gap = Tokens::spaceP4 * scale, .flexGrow = 1.0F},
              ui::label({
                  .text = displayName(head),
                  .fontSize = Style::fontSizeTitle * scale,
                  .fontWeight = FontWeight::SemiBold,
                  .color = colorSpecFromRole(ColorRole::Label1),
                  .maxLines = 2,
              }),
              pieces::amountWord(headSummary(head, config, ctx, false), scale)
          )
      );
      row->setPadding(Tokens::spaceP12 * scale, 0.0F);
      return row;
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

    // The question after a change, or what came of one: pinned under the page when the window gives a footer, so it
    // stays in view while the page scrolls.
    void addActions(Flex& content, const SettingsDisplaysContext& ctx) {
      const bool needed = ctx.confirmSecondsLeft > 0 || !ctx.error.empty() || !ctx.note.empty();
      if (!needed) {
        return;
      }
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
        row->addChild(ui::label({
            .text = !ctx.error.empty() ? ctx.error : ctx.note,
            .fontSize = Style::fontSizeBody * scale,
            .color = colorSpecFromRole(ctx.error.empty() ? ColorRole::Label2 : ColorRole::DangerText),
            .flexGrow = 1.0F,
        }));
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

  OutputHeadConfig editAfterChange(OutputHeadConfig edit, const OutputHeadConfig& before, const OutputHeadConfig& now) {
    if (edit == before) {
      return now;
    }
    if (edit.transform == before.transform) {
      edit.transform = now.transform;
    }
    return edit;
  }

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

  std::vector<OutputHeadConfig> revertedDisplays(
      std::vector<OutputHeadConfig> previous, const std::vector<OutputHeadConfig>& tried,
      const std::vector<OutputHeadConfig>& current
  ) {
    const auto turned = [&](const OutputHeadConfig& now) {
      const auto before = std::ranges::find(tried, now.name, &OutputHeadConfig::name);
      return before != tried.end() && before->enabled && now.enabled && before->transform != now.transform;
    };
    const bool anyTurned = std::ranges::any_of(current, turned);
    for (OutputHeadConfig& head : previous) {
      const auto now = std::ranges::find(current, head.name, &OutputHeadConfig::name);
      if (now == current.end()) {
        continue;
      }
      if (turned(*now)) {
        head.transform = now->transform;
      }
      const auto before = std::ranges::find(tried, head.name, &OutputHeadConfig::name);
      if (anyTurned && before != tried.end() && before->enabled && now->enabled) {
        head.x += now->x - before->x;
        head.y += now->y - before->y;
      }
    }
    return previous;
  }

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

    struct Face {
      std::string name;
      std::string mode;
    };
    // Narrower than this a screen has no room for its name.
    constexpr float kNamedFace = 84.0F;

    std::string modeName(const OutputHead& head, const OutputHeadConfig& config) {
      const OutputMode* mode = effectiveMode(head, config);
      return mode != nullptr ? std::format("{} × {}", mode->width, mode->height) : std::string{};
    }

    // The wallpaper inside the frame, a little darker so white text reads on any of them.
    void addScreenPicture(
        Button& tile, Renderer* renderer, const std::string& wallpaper, float tileW, float tileH, float scale
    ) {
      const float inset = (kRingInset + kDisplayModelBezel) * scale;
      const float radius = (kDisplayModelRound - kDisplayModelBezel) * scale;
      const float w = tileW - 2.0F * inset;
      const float h = tileH - 2.0F * inset;
      if (renderer == nullptr || wallpaper.empty() || w <= 0.0F || h <= 0.0F) {
        return;
      }
      Image* image = nullptr;
      auto node = ui::image({
          .out = &image,
          .fit = ImageFit::Cover,
          .radius = radius,
          .width = w,
          .height = h,
          .participatesInLayout = false,
      });
      if (image->load(*renderer, wallpaper, picture::wallpaperRequest(512)) == ImageLoad::Failed) {
        return;
      }
      node->setHitTestVisible(false);
      node->setPosition(inset, inset);
      tile.addChild(std::move(node));
      auto shade = ui::box({
          .fill = fixedColorSpec(rgbaHex(0x00000055)),
          .radius = radius,
          .width = w,
          .height = h,
          .participatesInLayout = false,
      });
      shade->setHitTestVisible(false);
      shade->setPosition(inset, inset);
      tile.addChild(std::move(shade));
    }

    std::unique_ptr<Flex> faceText(const Face& face, float scale) {
      const auto line = [scale](const std::string& text, FontWeight weight) {
        return ui::label({
            .text = text,
            .fontSize = Style::fontSizeCaption * scale,
            .fontWeight = weight,
            .color = fixedColorSpec(rgbHex(0xFFFFFF)),
            .maxLines = 1,
            .ellipsize = TextEllipsize::End,
        });
      };
      return ui::column(
          {.align = FlexAlign::Center,
           .justify = FlexJustify::Center,
           .paddingH = Tokens::spaceP4 * scale,
           .flexGrow = 1.0F},
          line(face.name, FontWeight::SemiBold), line(face.mode, FontWeight::Normal)
      );
    }

    std::string tileName(const OutputHead& head) { return compactDisplayName(head); }

    // Layout rectangles scaled into a canvas; a drag moves the tile live and snaps cleanly against neighbours.
    void addArrangementCanvas(Flex& card, const SettingsDisplaysContext& ctx) {
      constexpr float kCanvasHeight = 156.0F;
      constexpr float kCanvasInset = 16.0F;
      const float kCanvasInsetY = Tokens::spaceP8;
      // Room below for a monitor's stand or a laptop's deck.
      constexpr float kStandRoom = kDisplayModelStand + 3.0F;
      constexpr float kMaxFaceHeight = kCanvasHeight * 0.7F;
      const float scale = ctx.scale;
      const float canvasWidth =
          std::max(metrics::kPickerTileWidth * 3.0F, metrics::livePageWidth() - Tokens::spaceP16 * 2.0F);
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
      // A lower screen paints after a higher one, so it covers the stand that hangs into it.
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
          SvgArt* model = nullptr; // with a ring while hovered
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
        // A small face has no room for the name and state; the switcher and this tooltip have them.
        std::string tooltip = tileName(heads[r.index]);
        if (!tags[r.index].empty()) {
          tooltip += " · " + tags[r.index];
        } else if (const OutputMode* m = effectiveMode(heads[r.index], ctx.edits[r.index])) {
          tooltip += std::format(" · {} × {}", m->width, m->height);
        }
        const Face face{tileName(heads[r.index]), modeName(heads[r.index], ctx.edits[r.index])};
        const char* stateGlyph = r.active ? nullptr
            : lidHeld(ctx, heads[r.index])  ? "device-laptop-off"
            : mirrorSourceOf(ctx, heads[r.index].name) != nullptr ? "copy"
                                                                   : "power";
        const float unit = fit * scale;
        const float restX = static_cast<float>(r.x - minX) * unit;
        const float restY = static_cast<float>(r.y - minY) * unit;

        layout->addChild(
            ui::button({
                .variant = ButtonVariant::Ghost,
                .customPalette =
                    Button::ButtonPalette{
                        .borderWidth = Style::focusRingWidth * scale,
                        .normal = state,
                        .hover = state,
                        .pressed = state,
                        .disabled = state
                    },
                .tooltip = std::move(tooltip),
                .minWidth = tileW,
                .minHeight = tileH,
                .padding = (Style::focusRingWidth + Style::focusRingGap) * scale,
                .radius = Style::spaceSm * scale,
                .width = tileW,
                .height = tileH,
                .onPress =
                    [drag, rects, r, unit, scale, restX, restY, snapThreshold, draggable, edit = ctx.edit,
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
                .configure =
                    [drag, layoutPtr, rects, r, fit, unit, scale, minX, minY, restX, restY, snapThreshold, marginX,
                     marginY, draggable, screen, selected, stateGlyph, tileW, tileH, builtIn, face,
                     renderer = ctx.renderer, wallpaper = ctx.wallpaper](Button& button) {
                      drag->button = &button;
                      button.setTabStop(false);
                      button.setDirection(FlexDirection::Vertical);
                      button.setAlign(FlexAlign::Stretch);
                      button.setCursorShape(draggable ? CursorShape::Grab : CursorShape::Pointer);
                      button.setOnPointerMotion([drag, layoutPtr, rects, r, unit, scale, minX, minY, snapThreshold,
                                                 draggable, marginX, marginY](float lx, float ly) {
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
                        }
                        const int dx = static_cast<int>(std::lround((curLayoutX - drag->pressLayoutX) / unit));
                        const int dy = static_cast<int>(std::lround((curLayoutY - drag->pressLayoutY) / unit));
                        const auto [nx, ny] = snapDisplayPosition(rects, r, dx, dy, snapThreshold);
                        if (nx != drag->lastNx || ny != drag->lastNy) {
                          drag->lastNx = nx;
                          drag->lastNy = ny;
                          const float maxPreviewX =
                              (layoutPtr != nullptr ? layoutPtr->width() : 0.0F) + marginX - drag->button->width();
                          const float maxPreviewY = (layoutPtr != nullptr ? layoutPtr->height() : 0.0F)
                              - kStandRoom * scale
                              + marginY
                              - drag->button->height();
                          drag->button->setPosition(
                              std::clamp(
                                  static_cast<float>(nx - minX) * unit, -marginX, std::max(-marginX, maxPreviewX)
                              ),
                              std::clamp(
                                  static_cast<float>(ny - minY) * unit, -marginY, std::max(-marginY, maxPreviewY)
                              )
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
                        });
                      }
                      // Under the pointer the model shows a faint ring.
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
                          .screen = screen,
                          .selected = selected,
                          .ringOffset = kRingInset - Style::focusRingWidth * 0.5F,
                          .ringWidth = Style::focusRingWidth,
                          .accent = colorForRole(ColorRole::Accent),
                          .stand = colorForRole(ColorRole::Label3),
                      };
                      const DisplayModelArt art = displayModelArt(spec);
                      auto model = std::make_unique<SvgArt>(
                          [spec, drag](float /*width*/, float /*height*/) {
                            DisplayModelSpec now = spec;
                            now.accent = colorForRole(ColorRole::Accent);
                            now.stand = colorForRole(ColorRole::Label3);
                            now.hovered = drag->hovered;
                            return displayModelArt(now).svg;
                          },
                          art.w * scale, art.h * scale
                      );
                      model->setPosition((art.x - tileX) * scale, (art.y - tileY) * scale);
                      drag->model = model.get();
                      button.addChild(std::move(model));
                      if (screen == DisplayModelScreen::Lit) {
                        addScreenPicture(button, renderer, wallpaper, tileW, tileH, scale);
                        if (tileW >= kNamedFace * scale) {
                          button.addChild(faceText(face, scale));
                        }
                      } else if (stateGlyph != nullptr && tileH >= 28.0F * scale) {
                        button.addChild(
                            ui::column(
                                {.align = FlexAlign::Center, .justify = FlexJustify::Center, .flexGrow = 1.0F},
                                // A shut lid leaves the page showing where the screen was, so there the glyph takes the
                                // label colour.
                                ui::glyph(
                                    {.glyph = stateGlyph,
                                     .glyphSize = 16.0F * scale,
                                     .color = screen == DisplayModelScreen::Closed
                                         ? colorSpecFromRole(ColorRole::Label2)
                                         : fixedColorSpec(rgbaHex(0xFFFFFF99))}
                                )
                            )
                        );
                      }
                      button.setParticipatesInLayout(false);
                      button.setPosition(restX, restY);
                    },
            })
        );
      }
      auto canvas = ui::row({
          .align = FlexAlign::Center,
          .justify = FlexJustify::Center,
          .minHeight = kCanvasHeight * scale,
          .fillWidth = true,
      });
      canvas->addChild(std::move(layout));
      card.addChild(std::move(canvas));
    }

    // Two or more displays as they stand on the desk, and which of them the settings below are for.
    void addDesk(
        Flex& content, const SettingsDisplaysContext& ctx, const OutputHead& head, const OutputHeadConfig& config,
        bool held
    ) {
      const float scale = ctx.scale;
      const auto& heads = ctx.outputs->heads();
      // Two that are on and not the same picture can be moved.
      const auto standing = std::ranges::count_if(heads, [&](const OutputHead& each) {
        const auto at = static_cast<std::size_t>(&each - heads.data());
        return at < ctx.edits.size()
            && ctx.edits[at].enabled
            && !lidHeld(ctx, each)
            && mirrorSourceOf(ctx, each.name) == nullptr;
      });
      Flex& card = group::add(
          content, text("desk"), scale, standing > 1 ? pieces::amountWord(text("drag-hint"), scale) : nullptr
      );
      auto desk = ui::column({.align = FlexAlign::Stretch, .fillWidth = true});
      desk->setPadding(Tokens::spaceP12 * scale, 0.0F);
      addArrangementCanvas(*desk, ctx);
      card.addChild(std::move(desk));

      std::vector<ui::SegmentedOption> options;
      std::vector<std::string> names;
      std::size_t selected = 0;
      for (const OutputHead& each : heads) {
        if (each.name == head.name) {
          selected = names.size();
        }
        options.push_back({.label = compactDisplayName(each)});
        names.push_back(each.name);
      }
      card.addChild(group::row(
          text("screen"),
          ui::segmented({
              .options = std::move(options),
              .selectedIndex = selected,
              .scale = scale,
              .onChange = [select = ctx.select, names](std::size_t index) {
                if (select && index < names.size()) {
                  select(names[index]);
                }
              },
          }),
          scale
      ));
      addBoth(card, ctx, head.name);
      group::rule(card, scale);
      const bool onlyEnabled = config.enabled && std::ranges::count_if(ctx.edits, &OutputHeadConfig::enabled) == 1;
      if (held) {
        const auto other = std::ranges::find_if(heads, [&](const OutputHead& each) {
          const auto at = static_cast<std::size_t>(&each - heads.data());
          return each.name != head.name && at < ctx.edits.size() && ctx.edits[at].enabled;
        });
        content.addChild(
            pieces::note(
                i18n::tr(
                    "settings.displays.held-status", "name", other != heads.end() ? displayName(*other) : std::string{}
                ),
                scale
            )
        );
      } else if (onlyEnabled) {
        content.addChild(pieces::note(text("only-display"), scale));
      }
    }

    void addEntry(Flex& card, const RowPieces& page, const SettingEntry* entry, std::string title) {
      if (entry != nullptr) {
        page.add(card, group::row(std::move(title), page.factory().makeEntryControl(*entry), page.scale()), {entry});
      }
    }

    // A slider row of the registry between what its ends mean.
    void addEntrySlider(
        Flex& card, const RowPieces& page, std::string_view key, std::string title, std::string_view low,
        std::string_view high
    ) {
      const SettingEntry* entry = page.row(key);
      if (entry == nullptr) {
        return;
      }
      const float scale = page.scale();
      pieces::Amount amount = page.slider(*entry, title);
      amount.low = pieces::amountWord(text(low), scale);
      amount.high = pieces::amountWord(text(high), scale);
      auto slider = pieces::amount(std::move(amount), scale);
      slider->setFillWidth(false);
      slider->setMinWidth(kSliderWidth * scale);
      page.add(card, group::row(std::move(title), std::move(slider), scale), {entry});
    }

    // Off takes the screen out of the desk; the only one that is on stays on.
    std::unique_ptr<Node>
    inUseSwitch(const SettingsDisplaysContext& ctx, const OutputHead& head, const OutputHeadConfig& config) {
      const bool onlyEnabled = config.enabled && std::ranges::count_if(ctx.edits, &OutputHeadConfig::enabled) == 1;
      zwlr_output_mode_v1* fallbackMode = nullptr;
      if (const OutputMode* mode = defaultMode(head)) {
        fallbackMode = mode->handle;
      }
      return ui::toggle({
          .checked = config.enabled,
          .enabled = !onlyEnabled && !locked(ctx, head, "enabled"),
          .scale = ctx.scale,
          .onChange = [edit = ctx.edit, config, fallbackMode](bool enabled) {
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
      });
    }

    // Night light: on and how warm; "More" holds its hours and the brightness rules.
    void addForAll(Flex& content, const SettingsDisplaysContext& ctx, const RowPieces& page) {
      const float scale = page.scale();
      const bool more = ctx.page->moreNight;
      const auto* hours = page.row("location.custom_schedule");
      const auto* on = page.row("nightlight.enabled");
      const auto* warmth = page.row("nightlight.temperature_night");
      if (on != nullptr || warmth != nullptr) {
        Flex& night = group::add(
            content, text("night"), scale,
            group::more(
                more ? text("fewer") : text("more"), text("more-night"), scale,
                [state = ctx.page, rebuild = ctx.rebuild] {
                  state->moreNight = !state->moreNight;
                  rebuild();
                }
            )
        );
        addEntry(night, page, on, text("night-light"));
        addEntrySlider(night, page, "nightlight.temperature_night", text("night-evening"), "warm", "cool");
        if (more) {
          addEntry(night, page, hours, text("night-hours"));
          addEntry(night, page, page.row("location.sunset"), text("night-from"));
          addEntry(night, page, page.row("location.sunrise"), text("night-until"));
          addEntrySlider(night, page, "nightlight.temperature_day", text("night-day"), "warm", "cool");
          addEntry(night, page, page.row("nightlight.force"), text("night-all-day"));
          addEntry(night, page, page.row("nightlight.adaptive"), text("night-room"));
        }
        group::rule(night, scale);
        if (more && hours != nullptr) {
          content.addChild(pieces::note(text("night-hours-note"), scale));
        }
      }
      // Without night light there is no "More" to stand behind.
      if (!more && (on != nullptr || warmth != nullptr)) {
        return;
      }
      auto rules = ui::column({.align = FlexAlign::Stretch, .gap = metrics::kGroupNameGap * scale});
      Flex& levels = group::add(*rules, text("brightness-heading"), scale);
      const std::size_t empty = levels.children().size();
      addEntry(levels, page, page.row("brightness.automatic"), text("brightness-room"));
      addEntry(levels, page, page.row("brightness.sync_all_monitors"), text("brightness-same"));
      const auto* cable = page.row("brightness.enable_ddcutil");
      addEntry(levels, page, cable, text("brightness-cable"));
      addEntry(levels, page, page.row("brightness.scheduled"), text("brightness-hours"));
      addEntrySlider(levels, page, "brightness.minimum_brightness", text("brightness-least"), "dim", "bright");
      addEntrySlider(levels, page, "brightness.scheduled_day", text("night-day"), "dim", "bright");
      addEntrySlider(levels, page, "brightness.scheduled_night", text("night-evening"), "dim", "bright");
      if (levels.children().size() == empty) {
        return;
      }
      group::rule(levels, scale);
      const auto* toggle = cable != nullptr ? std::get_if<ToggleSetting>(&cable->control) : nullptr;
      rules->addChild(
          pieces::note(toggle != nullptr && !toggle->enabled ? cable->subtitle : text("brightness-note"), scale)
      );
      content.addChild(std::move(rules));
    }

    // Whether the search result being shown stands behind "More" of the screen.
    bool searchedBehindScreen(const SettingsDisplaysContext& ctx) {
      const auto* place = settingsPlaceFromId(ctx.highlight);
      if (place == nullptr || place->part != "displays") {
        return false;
      }
      constexpr std::array<std::string_view, 6> kShown{
          "", "settings.displays.size", "settings.displays.resolution", "settings.displays.refresh-rate",
          "settings.displays.brightness", "settings.displays.multiple"
      };
      return !std::ranges::contains(kShown, place->label);
    }

    bool searchedBehindNight(const SettingsDisplaysContext& ctx, const RowPieces& page) {
      for (const std::string_view key :
           {"location.custom_schedule", "location.sunset", "location.sunrise", "nightlight.temperature_day",
            "nightlight.force", "nightlight.adaptive", "brightness.automatic", "brightness.sync_all_monitors",
            "brightness.enable_ddcutil", "brightness.scheduled", "brightness.minimum_brightness",
            "brightness.scheduled_day", "brightness.scheduled_night"}) {
        if (const auto* entry = page.row(key); entry != nullptr && settingEntryKey(*entry) == ctx.highlight) {
          return true;
        }
      }
      return false;
    }

  } // namespace

  void addSettingsDisplays(Flex& content, const SettingsDisplaysContext& ctx) {
    const RowPieces page(*ctx.factory, ctx.rows);
    DisplaysPageState& state = *ctx.page;
    state.moreScreen = state.moreScreen || searchedBehindScreen(ctx);
    state.moreNight = state.moreNight || searchedBehindNight(ctx, page);
    if (ctx.outputs == nullptr || !ctx.outputs->ready()) {
      content.addChild(pieces::note(text("unavailable"), ctx.scale));
      addForAll(content, ctx, page);
      return;
    }
    const auto& heads = ctx.outputs->heads();
    const std::string selectedName = selectedHeadName(ctx);
    const auto at = static_cast<std::size_t>(std::ranges::find(heads, selectedName, &OutputHead::name) - heads.begin());
    if (at >= heads.size() || at >= ctx.edits.size()) {
      addForAll(content, ctx, page);
      addActions(content, ctx);
      return;
    }
    Screen screen{.ctx = ctx, .head = heads[at], .config = ctx.edits[at]};
    const bool several = heads.size() > 1;
    const bool held = lidHeld(ctx, screen.head);
    const auto tellLocked = [&] {
      if (std::exchange(screen.anyLocked, false)) {
        content.addChild(
            pieces::note(i18n::tr("settings.displays.locked", "name", lockTable(ctx, screen.head)), ctx.scale)
        );
      }
    };
    // A held panel shows only its lid switch: the rest applies once the lid opens.
    const bool shown = screen.config.enabled && !held;
    // A mirror is scaled to fit and has no place on the desktop, so only its mode and rotation matter.
    const bool mirror = mirrorSourceOf(ctx, screen.head.name) != nullptr;
    const bool more = state.moreScreen;
    if (several) {
      addDesk(content, ctx, screen.head, screen.config, held);
    } else {
      group::add(content, text("your-screen"), ctx.scale).addChild(onlyDisplay(screen.head, screen.config, ctx));
    }
    if (!held) {
      auto tools = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * ctx.scale});
      if (shown) {
        tools->addChild(group::more(
            more ? text("fewer") : text("more"), text("more-screen"), ctx.scale,
            [page = ctx.page, rebuild = ctx.rebuild] {
              page->moreScreen = !page->moreScreen;
              rebuild();
            }
        ));
      }
      if (several) {
        tools->addChild(pieces::amountWord(text("in-use"), ctx.scale));
        tools->addChild(inUseSwitch(ctx, screen.head, screen.config));
      }
      Flex& card = group::add(content, compactDisplayName(screen.head), ctx.scale, std::move(tools));
      if (!shown) {
        card.addChild(group::row(text("screen"), page_rows::valueText(text("off"), ctx.scale), ctx.scale));
      } else {
        if (!mirror) {
          addSize(card, screen);
        }
        addBrightness(card, screen);
        if (isBuiltIn(screen.head)) {
          addEntry(card, page, page.row("brightness.automatic"), text("brightness-room"));
        }
        addMode(card, screen);
        // Reported by a panel that can turn with the computer.
        const bool canTurn = screen.hasProperties() && !screen.property("rotation").empty();
        if (more) {
          if (!mirror) {
            addPlacement(card, screen);
          }
          addRotation(card, screen);
          if (canTurn) {
            addChoice(card, screen, "auto_rotate", "auto-rotate", {"tablet", "always", "never"}, true);
          }
          if (!mirror && !screen.hasProperties() && screen.head.adaptiveSyncReported) {
            card.addChild(group::row(
                text("adaptive-sync"),
                ui::toggle({
                    .checked = screen.config.adaptiveSync,
                    .scale = ctx.scale,
                    .onChange =
                        [edit = ctx.edit, config = screen.config](bool enabled) {
                          OutputHeadConfig next = config;
                          next.adaptiveSync = enabled;
                          edit(std::move(next));
                        },
                }),
                ctx.scale
            ));
          }
        }
        group::rule(card, ctx.scale);
        if (more && canTurn && turnsByItself(screen)) {
          content.addChild(pieces::note(text("auto-rotate-on"), ctx.scale));
        }
        tellLocked();
      }
    }
    if (held || more) {
      addLid(content, screen);
    }
    if (more && shown && !mirror && screen.hasProperties()) {
      const std::string of = several ? std::format(", {}", compactDisplayName(screen.head)) : std::string{};
      addWorkspaces(content, screen, of);
      addGames(content, screen, of);
    }
    tellLocked();
    addForAll(content, ctx, page);
    addActions(content, ctx);
  }

} // namespace settings
