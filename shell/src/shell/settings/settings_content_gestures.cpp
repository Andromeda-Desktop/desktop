#include "shell/settings/settings_content_gestures.h"

#include "compositors/settings_control.h"
#include "compositors/settings_writes.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_selection_style.h"
#include "compositors/shortcut_actions.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/select.h"
#include "ui/controls/toggle.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <optional>

namespace settings {
  namespace {

    using gestures::Slot;
    using gestures::Use;

    constexpr std::string_view kNaturalSwipe = "input.touchpad.natural_swipe";
    // A touchpad in the pictures' own units.
    constexpr picture::Place kPad{.w = 112.0F, .h = 72.0F};
    constexpr float kCardMin = 140.0F;

    std::string text(std::string_view key) { return i18n::tr("settings.gestures." + std::string(key)); }

    std::string settingKey(const Slot& slot, std::string_view name) {
      return std::format("gestures.{}.{}", slot.id, name);
    }

    std::string fingerDots(const Slot& slot) {
      constexpr float kTip = 10.0F;
      constexpr float kApart = 15.0F;
      const auto dot = [](float x, float y) {
        return picture::rect(
            {x - kTip * 0.5F, y - kTip * 0.5F, kTip, kTip}, kTip * 0.5F, picture::fill(ColorRole::Accent)
        );
      };
      if (slot.id == "four_pinch") {
        return dot(38.0F, 22.0F) + dot(74.0F, 22.0F) + dot(38.0F, 50.0F) + dot(74.0F, 50.0F);
      }
      std::string out;
      for (std::size_t i = 0; i < slot.fingers; ++i) {
        // The middle fingers reach a little further, as on a hand.
        const bool outer = i == 0 || i + 1 == slot.fingers;
        const float x = kPad.w * 0.5F + (static_cast<float>(i) - static_cast<float>(slot.fingers - 1) * 0.5F) * kApart;
        out += dot(x, kPad.h * 0.5F + (outer ? 2.0F : -2.0F));
      }
      return out;
    }

    std::unique_ptr<Flex> gesturePicture(const Slot& slot, float scale) {
      Picture pad(kPad.w * scale, kPad.w, kPad.h, Tokens::radiusR8);
      pad.art([slot] { return fingerDots(slot); });
      constexpr float kArrow = 14.0F;
      if (slot.id == "four_pinch") {
        pad.symbol(slot.glyphs[0], kPad.w * 0.5F, kPad.h * 0.5F, kArrow, ColorRole::Label2);
      } else if (slot.ways[0] == "left") {
        pad.symbol(slot.glyphs[0], kArrow, kPad.h * 0.5F, kArrow, ColorRole::Label2);
        pad.symbol(slot.glyphs[1], kPad.w - kArrow, kPad.h * 0.5F, kArrow, ColorRole::Label2);
      } else {
        pad.symbol(slot.glyphs[0], kPad.w * 0.5F, kArrow, kArrow, ColorRole::Label2);
        pad.symbol(slot.glyphs[1], kPad.w * 0.5F, kPad.h - kArrow, kArrow, ColorRole::Label2);
      }
      pad.root().setHitTestVisible(false);
      return pad.take();
    }

    struct Menu {
      std::vector<std::string> options;
      std::size_t selected = 0;
      std::vector<std::string> actions; // rows after the options
      std::string name;                 // for a screen reader
      std::function<void(std::size_t)> choose;
      std::function<void(std::size_t)> act;
    };

    std::unique_ptr<Select> menu(Menu content, float scale) {
      return ui::select({
          .options = std::move(content.options),
          .selectedIndex = content.selected,
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = Style::controlHeight * scale,
          .horizontalPadding = Tokens::spaceP8 * scale,
          .glyphSize = Style::fontSizeBody * scale,
          .actions = std::move(content.actions),
          .onAction = std::move(content.act),
          .height = Style::controlHeight * scale,
          .flexGrow = 1.0F,
          .onSelectionChanged = [choose = std::move(content.choose)](std::size_t index, std::string_view) {
            choose(index);
          },
          // A menu has no role of its own yet, so a screen reader would skip it.
          .configure = [name = std::move(content.name)](Select& select) {
            select.setAccessible(
                {.role = AccessibleRole::Button, .name = name, .expandable = true, .actionName = "open"}
            );
          },
      });
    }

    // Everything a gesture can run that needs no argument, for "Something else…".
    SearchPickerOpenRequest
    everyAction(const SettingsControl& input, std::string current, std::function<void(const std::string&)> pick) {
      SearchPickerOpenRequest request{
          .title = text("pick-title"),
          .options = {},
          .selectedValue = std::move(current),
          .placeholder = text("pick-placeholder"),
          .emptyText = text("pick-empty"),
          .settingPath = {},
          .onSelect = std::move(pick),
      };
      for (const std::string_view command : shellActions()) {
        const std::string action = "shell:" + std::string(command);
        request.options.push_back({.value = action, .label = gestureActionName(action)});
      }
      for (const CompositorAction& action : input.actions()) {
        if (action.param.empty()) {
          request.options.push_back(
              {.value = action.name, .label = gestureActionName(action.name), .description = action.summary}
          );
        }
      }
      std::ranges::sort(request.options, {}, &SelectOption::label);
      return request;
    }

  } // namespace

  std::string gestureName(const Slot& slot) { return text("names." + std::string(slot.id)); }

  std::string gestureUseName(Use use) {
    constexpr std::array<std::string_view, 7> kNames{"workspaces", "windows", "overview", "volume",
                                                     "brightness", "nothing", "own"};
    return text("uses." + std::string(kNames[static_cast<std::size_t>(use)]));
  }

  std::string gestureActionName(std::string_view action) {
    struct Named {
      std::string_view action;
      std::string_view name;
    };
    // The rest go by their names on Settings > Keyboard, which are not translated yet.
    static constexpr auto kNamed = std::to_array<Named>({
        {"none", "uses.nothing"},
        {"overview-toggle", "uses.overview"},
        {"shell:panel-toggle launcher", "actions.launcher"},
        {"shell:window-switcher", "actions.window-switcher"},
        {"workspace-toggle-show-desktop", "actions.show-desktop"},
        {"shell:panel-toggle control-center", "actions.control-center"},
        {"workspace-previous", "actions.workspace-previous"},
        {"workspace-next", "actions.workspace-next"},
        {"window-focus-previous", "actions.window-previous"},
        {"window-focus-next", "actions.window-next"},
        {"shell:volume-up", "actions.volume-up"},
        {"shell:volume-down", "actions.volume-down"},
        {"shell:brightness-up", "actions.brightness-up"},
        {"shell:brightness-down", "actions.brightness-down"},
        {"shell:media toggle", "actions.media-toggle"},
        {"shell:media next", "actions.media-next"},
        {"shell:media previous", "actions.media-previous"},
    });
    if (action.empty()) {
      action = "none";
    }
    if (const auto it = std::ranges::find(kNamed, action, &Named::action); it != kNamed.end()) {
      return text(it->name);
    }
    if (const auto command = shellCommand(action)) {
      return shellTitle(*command);
    }
    const std::string name = humanize(actionName(action));
    const std::string_view argument = actionArgument(action);
    return argument.empty() ? name : name + " " + std::string(argument);
  }

  std::unique_ptr<Flex> makeSettingsGestures(const SettingsGesturesContext& ctx) {
    if (!ctx.touchpad
        || ctx.input == nullptr
        || !ctx.input->ready()
        || !ctx.input->settings().contains(settingKey(gestures::kSlots.front(), "use"))) {
      return nullptr;
    }
    const float scale = ctx.factory->scale();
    const SettingsControl& input = *ctx.input;

    auto section = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * scale, .fillWidth = true});
    auto natural = ctx.factory->makeValueToggle(
        input.value(kNaturalSwipe) == "true", compositorSettingPath(kNaturalSwipe), "true", "false"
    );
    natural->accessibleState().name = i18n::tr("settings.input.touchpad.natural-swipe");
    auto swipes = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
    swipes->addChild(
        ui::label({
            .text = i18n::tr("settings.input.touchpad.natural-swipe"),
            .fontSize = Style::fontSizeBody * scale,
            .color = colorSpecFromRole(ColorRole::Label2),
        })
    );
    swipes->addChild(std::move(natural));
    section->addChild(pieces::heading(text("title"), scale, std::move(swipes)));

    auto grid = std::make_unique<pieces::Grid>(gestures::kSlots.size(), Tokens::spaceP12 * scale, kCardMin * scale);
    for (const Slot& slot : gestures::kSlots) {
      const gestures::State state{
          .use = input.value(settingKey(slot, "use")),
          .actions = {input.value(settingKey(slot, slot.ways[0])), input.value(settingKey(slot, slot.ways[1]))},
          .repeat = input.value(settingKey(slot, "repeat")) == "true",
      };
      const auto write = [set = ctx.set, &slot, &input](const gestures::Writes& writes) {
        std::vector<std::pair<std::string, std::string>> all;
        for (const auto& [name, value] : writes) {
          std::string key = settingKey(slot, name);
          // Nothing to take back where Settings never set it.
          if (!value.empty() || input.customized(key)) {
            all.emplace_back(std::move(key), value);
          }
        }
        set(all);
      };

      const std::string name = gestureName(slot);
      auto card = ui::column({
          .align = FlexAlign::Stretch,
          .gap = Tokens::spaceP8 * scale,
          .padding = Tokens::spaceP12 * scale,
          .fill = frameColors().cardFill,
          .radius = Style::scaledRadius(Tokens::radiusR12, scale),
          .fillWidth = true,
      });
      card->addChild(ui::row({.justify = FlexJustify::Center, .fillWidth = true}, gesturePicture(slot, scale)));
      card->addChild(
          ui::label({
              .text = name,
              .fontSize = Style::fontSizeBody * scale,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = 1,
              .textAlign = TextAlign::Center,
              .ellipsize = TextEllipsize::End,
          })
      );

      const Use now = gestures::shown(slot, state, ctx.workspacesHorizontal);
      const std::string wayPair = std::string(slot.ways[0]) + "-" + std::string(slot.ways[1]);
      if (now != Use::Own && (ctx.split == nullptr || !ctx.split->contains(slot.id))) {
        const auto uses = gestures::uses(slot);
        Menu choices{.name = name};
        for (const Use use : uses) {
          choices.options.push_back(gestureUseName(use));
        }
        choices.selected = static_cast<std::size_t>(std::ranges::find(uses, now) - uses.begin());
        choices.actions = {text("split." + wayPair)};
        choices.choose = [write, &slot, uses](std::size_t index) { write(gestures::choose(slot, uses[index])); };
        choices.act = [write, setSplit = ctx.setSplit, &slot, state,
                       horizontal = ctx.workspacesHorizontal](std::size_t) {
          setSplit(std::string(slot.id), true);
          write(gestures::split(slot, state, horizontal));
        };
        card->addChild(ui::row({.fillWidth = true}, menu(std::move(choices), scale)));
      } else {
        for (std::size_t way = 0; way < slot.ways.size(); ++way) {
          const std::string current = state.actions[way].empty() ? "none" : state.actions[way];
          std::vector<std::string> values;
          for (const std::string_view action : gestures::commonActions()) {
            values.emplace_back(action);
          }
          if (!std::ranges::contains(values, current)) {
            values.push_back(current);
          }
          Menu choices{.name = name + ", " + text("ways." + std::string(slot.ways[way]))};
          for (const std::string& value : values) {
            choices.options.push_back(gestureActionName(value));
          }
          choices.selected = static_cast<std::size_t>(std::ranges::find(values, current) - values.begin());
          choices.actions = {text("something-else"), text("together")};
          const auto pick = [write, setSplit = ctx.setSplit, &slot, state, way](const std::string& action) {
            // Both ways may come to be what one choice covers, but they were picked apart and stay so.
            setSplit(std::string(slot.id), true);
            write(gestures::chooseAction(slot, state, way, action));
          };
          choices.choose = [pick, values](std::size_t index) { pick(values[index]); };
          choices.act = [pick, write, setSplit = ctx.setSplit, open = ctx.factory->context().openSearchPickerPopup,
                         &slot, &input, current](std::size_t index) {
            if (index == 0) {
              open(everyAction(input, current, pick));
              return;
            }
            setSplit(std::string(slot.id), false);
            write(gestures::reset(slot));
          };
          auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * scale, .fillWidth = true});
          line->addChild(
              ui::glyph({
                  .glyph = std::string(slot.glyphs[way]),
                  .glyphSize = Tokens::sizeSymbolInline * scale,
                  .color = colorSpecFromRole(ColorRole::Label2),
              })
          );
          line->addChild(menu(std::move(choices), scale));
          card->addChild(std::move(line));
        }
      }
      grid->addChild(std::move(card));
    }
    section->addChild(std::move(grid));
    return section;
  }

} // namespace settings
