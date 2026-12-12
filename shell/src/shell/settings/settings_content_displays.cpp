#include "shell/settings/settings_content_displays.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/controls/button.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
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
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

  // The arrangement canvas places each output by hand (participatesInLayout false). Flex skips such children, so their
  // own content (the wallpaper and the name) would never lay out; lay them out at the size they were given.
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
        }
      }
    }
  };

} // namespace

namespace settings {

  namespace {
    constexpr float kRingInset = Style::focusRingWidth + Style::focusRingGap;

    constexpr float kSelectWidth = 190.0F;

    const OutputMode* findMode(const OutputHead& head, const zwlr_output_mode_v1* handle) {
      const auto it = std::ranges::find(head.modes, handle, &OutputMode::handle);
      return it != head.modes.end() ? &*it : nullptr;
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

    // The name in the display head and the switcher.
    std::string displayName(const OutputHead& head) {
      return isBuiltIn(head) ? i18n::tr("settings.displays.built-in") : productName(head);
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
        std::function<void(std::size_t)> onSelect, bool enabled = true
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
          .width = kSelectWidth * scale,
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
      auto strip = ui::row({.align = FlexAlign::Start, .gap = Style::spaceSm * scale, .fillWidth = true});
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

    void addPlacementRow(
        Flex& body, const OutputHead& head, const OutputHeadConfig& config, const SettingsDisplaysContext& ctx
    ) {
      const auto& heads = ctx.outputs->heads();
      std::vector<std::pair<int, int>> positions;
      std::vector<std::string> labels;
      std::optional<std::size_t> selected;
      const auto size = displayLogicalSize(head, config);
      for (std::size_t i = 0; i < heads.size(); ++i) {
        const OutputHeadConfig& other = ctx.edits[i];
        if (heads[i].name == head.name || !other.enabled || mirrorSourceOf(ctx, heads[i].name) != nullptr) {
          continue;
        }
        const auto otherSize = displayLogicalSize(heads[i], other);
        for (const auto [placement, key] : std::array{
                 std::pair{DisplayPlacement::RightOf, "settings.displays.right-of"},
                 std::pair{DisplayPlacement::LeftOf, "settings.displays.left-of"},
                 std::pair{DisplayPlacement::Above, "settings.displays.above"},
                 std::pair{DisplayPlacement::Below, "settings.displays.below"},
             }) {
          const auto position = displayPlacementPosition(other, otherSize, size, placement);
          if (position == std::pair{config.x, config.y}) {
            selected = positions.size();
          }
          positions.push_back(position);
          labels.push_back(i18n::tr(key, "name", displayName(heads[i])));
        }
      }
      if (positions.empty()) {
        return;
      }
      const bool positionLocked = locked(ctx, head, "position");
      body.addChild(makeDisplayRow(
          i18n::tr("settings.displays.position"),
          makeDisplaySelect(
              std::move(labels), selected, ctx.scale,
              [edit = ctx.edit, config, positions = std::move(positions)](std::size_t index) {
                OutputHeadConfig next = config;
                std::tie(next.x, next.y) = positions[index];
                edit(std::move(next));
              },
              !positionLocked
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

    // Extend or mirror, for exactly two enabled displays: the second mirrors the first.
    void addMultipleDisplaysRow(Flex& body, const SettingsDisplaysContext& ctx) {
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
      const std::string source = enabled[0];
      const std::string target = enabled[1];
      const bool mirrored = mirrorSourceOf(ctx, target) != nullptr;
      body.addChild(SettingsControlFactory::makeRow(
          i18n::tr("settings.displays.multiple"),
          ui::segmented({
              .options = std::vector<ui::SegmentedOption>{
                  {.label = i18n::tr("settings.displays.extend")}, {.label = i18n::tr("settings.displays.mirror")}
              },
              .selectedIndex = mirrored ? 1U : 0U,
              .scale = ctx.scale,
              .onChange = [set = ctx.setMirror, target, source](std::size_t index) {
                set(target, index == 1 ? source : std::string{});
              },
          }),
          ctx.scale,
          i18n::tr(mirrored ? "settings.displays.mirror-subtitle" : "settings.displays.extend-subtitle")
      ));
    }

    // Built-in panels only: the opt-in lid hold (lid_close = disable). Shown while held, so it can be turned off.
    void addLidGroup(Flex& content, const OutputHead& head, const SettingsDisplaysContext& ctx) {
      if (!isBuiltIn(head) || ctx.mirrors == nullptr || !ctx.mirrors->ready() || !ctx.setProperty) {
        return;
      }
      Flex* body = addSettingsGroupCard(content, i18n::tr("settings.displays.lid"), ctx.scale);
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

    std::string headSummary(
        const OutputHead& head, const OutputHeadConfig& config, const SettingsDisplaysContext& ctx, bool held
    ) {
      if (held) {
        return i18n::tr("settings.displays.held");
      }
      if (!config.enabled) {
        return i18n::tr("settings.displays.off");
      }
      const OutputMode* mode = findMode(head, config.mode);
      const std::string modeText = mode == nullptr ? std::string()
          : mode->refreshMhz > 0
          ? std::format("{} × {} · {}", mode->width, mode->height, roundedHz(mode->refreshMhz))
          : std::format("{} × {}", mode->width, mode->height);
      if (const std::string* source = mirrorSourceOf(ctx, head.name); source != nullptr) {
        const auto& heads = ctx.outputs->heads();
        const auto it = std::ranges::find(heads, *source, &OutputHead::name);
        const std::string mirrored = it != heads.end() && isBuiltIn(*it)
            ? i18n::tr("settings.displays.mirrors-built-in")
            : i18n::tr("settings.displays.mirrors", "name", it != heads.end() ? displayName(*it) : *source);
        return modeText.empty() ? mirrored : mirrored + " · " + modeText;
      }
      const std::string scaleText = i18n::tr(
          "settings.displays.scale-summary", "percent", std::to_string(static_cast<int>(std::lround(config.scale * 100.0)))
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
           .radius = Style::spaceSm * scale, .width = 40.0F * scale, .height = 40.0F * scale},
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
        row->addChild(ui::toggle({
            .checked = config.enabled,
            .enabled = !onlyEnabled && !locked(ctx, head, "enabled"),
            .scale = scale,
            .onChange =
                [edit = ctx.edit, config](bool enabled) {
                  OutputHeadConfig next = config;
                  next.enabled = enabled;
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
      addMultipleDisplaysRow(*others, ctx);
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
          {.align = FlexAlign::Center, .justify = FlexJustify::Start, .minHeight = 56.0F * scale, .fillWidth = true,
           .configure = [scale](Flex& flex) {
             flex.setPadding(Style::spaceMd * scale, metrics::kPagePadding * scale, Style::spaceMd * scale,
                             metrics::kPagePadding * scale);
           }},
          ui::row({.align = FlexAlign::Center, .maxWidth = metrics::liveContentWidth() * scale, .flexGrow = 1.0F},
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

    std::string selectedHeadName(const SettingsDisplaysContext& ctx) {
      const auto& heads = ctx.outputs->heads();
      for (const OutputHead& head : heads) {
        if (head.name == ctx.selected) {
          return head.name;
        }
      }
      return heads.empty() ? std::string{} : heads.front().name;
    }

    struct LayoutRect {
      std::size_t index;
      int x, y, w, h;
      bool active; // enabled and draggable; a disabled head is a dimmed tile placed beside the layout
    };

    bool overlapsAny(const std::vector<LayoutRect>& rects, const LayoutRect& moved, int x, int y) {
      return std::ranges::any_of(rects, [&](const LayoutRect& o) {
        return o.active && o.index != moved.index && x < o.x + o.w && o.x < x + moved.w && y < o.y + o.h
            && o.y < y + moved.h;
      });
    }

    // Moves `moved` by (dx, dy), then pulls it against the edges and tops/lefts of the other displays within kSnap.
    std::pair<int, int> snappedPosition(const std::vector<LayoutRect>& rects, const LayoutRect& moved, int dx, int dy) {
      constexpr int kSnap = 48; // layout pixels
      int x = moved.x + dx;
      int y = moved.y + dy;
      int bestX = kSnap + 1;
      int bestY = kSnap + 1;
      int snapX = x;
      int snapY = y;
      const auto consider = [](int value, int target, int& best, int& out) {
        if (std::abs(value - target) < best) {
          best = std::abs(value - target);
          out = target;
        }
      };
      for (const LayoutRect& o : rects) {
        if (o.index == moved.index || !o.active) {
          continue;
        }
        consider(x, o.x + o.w, bestX, snapX);
        consider(x + moved.w, o.x, bestX, snapX);
        consider(x, o.x, bestX, snapX);
        consider(y, o.y + o.h, bestY, snapY);
        consider(y + moved.h, o.y, bestY, snapY);
        consider(y, o.y, bestY, snapY);
      }
      return {bestX <= kSnap ? snapX : x, bestY <= kSnap ? snapY : y};
    }

    std::string tileName(const OutputHead& head) {
      return isBuiltIn(head) ? i18n::tr("settings.displays.built-in-short") : productName(head);
    }

    // Layout rectangles scaled into a canvas; a drag snaps the display against the edges of its neighbours.
    void addArrangementCanvas(Flex& card, const SettingsDisplaysContext& ctx) {
      constexpr float kCanvasHeight = 148.0F;
      constexpr float kCanvasInset = 16.0F;
      constexpr float kCanvasWidth = 560.0F;
      const float scale = ctx.scale;
      const auto& heads = ctx.outputs->heads();
      std::vector<LayoutRect> rects;
      std::vector<std::string> tags(heads.size());
      const auto shownMode = [&](std::size_t i) -> const OutputMode* {
        if (ctx.edits[i].mode != nullptr) {
          return findMode(heads[i], ctx.edits[i].mode);
        }
        const auto preferred = std::ranges::find_if(heads[i].modes, &OutputMode::preferred);
        return preferred != heads[i].modes.end() ? &*preferred
            : heads[i].modes.empty()             ? nullptr
                                                 : &heads[i].modes.front();
      };
      const auto offSize = [&](std::size_t i) -> std::pair<int, int> {
        const OutputMode* shown = shownMode(i);
        if (shown == nullptr) {
          return {0, 0};
        }
        OutputHeadConfig sized = ctx.edits[i];
        sized.mode = shown->handle;
        return displayLogicalSize(heads[i], sized);
      };
      for (std::size_t i = 0; i < heads.size() && i < ctx.edits.size(); ++i) {
        if (mirrorSourceOf(ctx, heads[i].name) != nullptr || lidHeld(ctx, heads[i]) || !ctx.edits[i].enabled) {
          continue;
        }
        const auto [w, h] = displayLogicalSize(heads[i], ctx.edits[i]);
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
        const auto [w, h] = offSize(i);
        const LayoutRect held{i, ctx.edits[i].x, ctx.edits[i].y, w, h, false};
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
      for (const LayoutRect& r : rects) {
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
        const auto [w, h] = source != nullptr ? displayLogicalSize(heads[i], ctx.edits[i]) : offSize(i);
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
      const float fit = std::min(
          (kCanvasWidth - 2.0F * kCanvasInset) / static_cast<float>(std::max(1, maxX - minX)),
          (kCanvasHeight - 2.0F * kCanvasInset) / static_cast<float>(std::max(1, maxY - minY))
      );
      const std::string selectedName = selectedHeadName(ctx);
      const float layoutW = static_cast<float>(maxX - minX) * fit;
      const float layoutH = static_cast<float>(maxY - minY) * fit;

      auto layout = std::make_unique<PositionedLayout>();
      layout->setDirection(FlexDirection::Vertical);
      layout->setSize(layoutW * scale, layoutH * scale);
      layout->setMinWidth(layoutW * scale);
      layout->setMinHeight(layoutH * scale);
      for (const LayoutRect& r : rects) {
        const bool selected = heads[r.index].name == selectedName;
        const ColorSpec none = clearColorSpec();
        const ColorSpec text = r.active ? fixedColorSpec(rgbHex(0xFFFFFF)) : colorSpecFromRole(ColorRole::Label1);
        const Button::ButtonStateColors state{
            .bg = none, .border = selected ? colorSpecFromRole(ColorRole::Accent) : none, .label = text
        };
        struct Press {
          bool active = false;
          float x = 0.0F;
          float y = 0.0F;
        };
        auto pressAt = std::make_shared<Press>();
        const bool positionLocked = locked(ctx, heads[r.index], "position");
        const bool striped =
            !r.active && (lidHeld(ctx, heads[r.index]) || mirrorSourceOf(ctx, heads[r.index].name) != nullptr);
        layout->addChild(ui::button({
            .variant = ButtonVariant::Ghost,
            .customPalette = Button::ButtonPalette{
                .borderWidth = Style::focusRingWidth * scale, .normal = state, .hover = state, .pressed = state,
                .disabled = state
            },
            .minWidth = static_cast<float>(r.w) * fit * scale,
            .minHeight = static_cast<float>(r.h) * fit * scale,
            .padding = (Style::focusRingWidth + Style::focusRingGap) * scale,
            .radius = Style::spaceSm * scale,
            .width = static_cast<float>(r.w) * fit * scale,
            .height = static_cast<float>(r.h) * fit * scale,
            .onPress = [pressAt, rects, r, fit, scale, positionLocked, edit = ctx.edit, select = ctx.select,
                        name = heads[r.index].name, config = ctx.edits[r.index]](float x, float y, bool pressed) {
              if (pressed) {
                *pressAt = {true, x, y};
                return;
              }
              if (!std::exchange(pressAt->active, false)) {
                return;
              }
              const float unit = fit * scale;
              const int dx = static_cast<int>(std::lround((x - pressAt->x) / unit));
              const int dy = static_cast<int>(std::lround((y - pressAt->y) / unit));
              if ((dx == 0 && dy == 0) || !r.active || positionLocked) {
                if (select) {
                  select(name);
                }
                return;
              }
              const auto [nx, ny] = snappedPosition(rects, r, dx, dy);
              if (overlapsAny(rects, r, nx, ny)) {
                return;
              }
              OutputHeadConfig next = config;
              next.x = nx;
              next.y = ny;
              edit(std::move(next));
            },
            .configure = [r, fit, scale, minX, minY, text, striped, name = tileName(heads[r.index]),
                          tag = tags[r.index]](Button& button) {
              button.setTabStop(false);
              button.setDirection(FlexDirection::Vertical);
              button.setAlign(FlexAlign::Stretch);
              // An output on the desktop shows its wallpaper; an off or held one stays a plain fill.
              auto screen = ui::column({
                  .align = FlexAlign::Center,
                  .justify = FlexJustify::Center,
                  .gap = Style::spaceXs * scale,
                  .fill = colorSpecFromRole(r.active ? ColorRole::Fill2 : ColorRole::Fill1),
                  .radius = (Style::spaceSm - Style::focusRingWidth - Style::focusRingGap) * scale,
                  .flexGrow = 1.0F,
              });
              if (r.active) {
                applyWallpaperIllustration(*screen);
              }
              // A held or mirroring screen: Fill2 stripes, 6 wide every 12, at 45 degrees, clipped to the tile.
              if (striped) {
                const float inset = Style::focusRingWidth + Style::focusRingGap;
                const float w = (static_cast<float>(r.w) * fit - 2.0F * inset) * scale;
                const float h = (static_cast<float>(r.h) * fit - 2.0F * inset) * scale;
                const float length = (w + h) * 1.5F;
                screen->setClipRadii(Radii((Style::spaceSm - inset) * scale));
                for (float x = -h; x < w + h; x += 12.0F * scale) {
                  auto stripe = ui::box({.fill = colorSpecFromRole(ColorRole::Fill2), .participatesInLayout = false});
                  stripe->setSize(6.0F * scale, length);
                  stripe->setPosition(x, (h - length) * 0.5F);
                  stripe->setRotation(std::numbers::pi_v<float> / 4.0F);
                  screen->addChild(std::move(stripe));
                }
              }
              screen->addChild(ui::label({
                  .text = name,
                  .fontSize = Style::fontSizeCaption * scale,
                  .fontWeight = FontWeight::SemiBold,
                  .color = text,
                  .maxLines = 1,
              }));
              if (!tag.empty()) {
                screen->addChild(ui::label({
                    .text = tag,
                    .fontSize = Style::fontSizeCaption * scale,
                    .color = text,
                    .maxLines = 1,
                }));
              }
              button.addChild(std::move(screen));
              button.setParticipatesInLayout(false);
              button.setPosition(
                  static_cast<float>(r.x - minX) * fit * scale, static_cast<float>(r.y - minY) * fit * scale
              );
            },
        }));
      }
      card.addChild(ui::row(
          {.align = FlexAlign::Center,
           .justify = FlexJustify::Center,
           .fill = colorSpecFromRole(ColorRole::Fill1),
           .radius = Style::spaceSm * scale,
           .minHeight = kCanvasHeight * scale,
           .fillWidth = true},
          std::move(layout)
      ));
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
        options.push_back({.label = displayName(head)});
        names.push_back(head.name);
      }
      const float scale = ctx.scale;
      card.addChild(ui::row(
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
          }),
          ui::spacer(),
          makeLabel(i18n::tr("settings.displays.drag-hint"), Style::fontSizeCaption * scale,
                    colorSpecFromRole(ColorRole::Label2))
      ));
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
      card->setGap(Style::spaceSm * ctx.scale);
      if (heads.size() >= 2) {
        addArrangementCanvas(*card, ctx);
        addDisplaySwitcher(*card, ctx, selectedName);
      }
      addDisplayHead(*card, heads[i], ctx.edits[i], ctx, held);
      addDisplayGroups(content, heads[i], ctx.edits[i], ctx, held);
    }
    addActions(content, ctx);
  }

} // namespace settings
