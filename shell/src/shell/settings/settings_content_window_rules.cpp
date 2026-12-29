#include "shell/settings/settings_content_window_rules.h"

#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "system/window_rule_choices.h"
#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/select.h"
#include "ui/controls/stepper.h"
#include "ui/controls/toggle.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <string_view>

namespace settings {
  namespace {

    using picture::rect;
    using shell::window_menu::Always;
    using shell::window_menu::Size;
    using shell::window_menu::sizeOf;
    using shell::window_menu::toggled;
    using shell::window_menu::withSize;

    // Smaller than this a window is hard to grab.
    constexpr std::int32_t kSmallest = 100;
    constexpr std::int32_t kLargest = 10000;
    constexpr std::int32_t kSizeStep = 10;
    constexpr std::pair<std::int32_t, std::int32_t> kFirstSize{800, 600};
    // Any clearer and the window is hard to find.
    constexpr double kClearest = 0.8;

    std::string text(std::string_view key) { return i18n::tr("settings.window-rules." + std::string(key)); }

    std::string screenLabel(const std::string& connector, std::span<const SelectOption> screens) {
      const auto it = std::ranges::find(screens, connector, &SelectOption::value);
      return it != screens.end() ? it->label : connector;
    }

    std::optional<DesktopEntry> entryOf(const std::string& appId, std::span<const DesktopEntry> entries) {
      return app_identity::findDesktopEntry(appId, entries);
    }

    std::string ruleTitle(const WindowRuleInfo& rule, std::span<const DesktopEntry> entries) {
      std::string title;
      for (const std::string& app : rule.apps) {
        const auto entry = entryOf(app, entries);
        title += title.empty() ? "" : ", ";
        title += entry && !entry->name.empty() ? entry->name : app;
      }
      return !title.empty() ? title : !rule.pattern.empty() ? rule.pattern : text("some-windows");
    }

    std::unique_ptr<Flex> ruleCard(const SettingsWindowRulesContext& ctx, const WindowRuleInfo& rule) {
      const float scale = ctx.scale;
      const bool own = rule.file.empty() && !rule.apps.empty();
      const std::string title = ruleTitle(rule, ctx.entries);
      std::function<void()> open;
      if (own) {
        open = [open = ctx.open, app = rule.apps.front()] { open(app); };
      }

      auto card = ui::row({
          .align = FlexAlign::Center,
          .gap = Tokens::spaceP12 * scale,
          .paddingV = Tokens::spaceP12 * scale,
          .paddingH = Tokens::spaceP16 * scale,
          .fill = frameColors().cardFill,
          .radius = Style::scaledRadius(Tokens::radiusR12, scale),
          .fillWidth = true,
          .onClick = open,
          .hoverFill = colorSpecFromRole(ColorRole::Fill2),
      });
      const float iconSize = Tokens::sizeControlM * scale;
      std::unique_ptr<Node> icon;
      if (!rule.apps.empty() && ctx.appIcon) {
        if (const auto entry = entryOf(rule.apps.front(), ctx.entries)) {
          icon = ctx.appIcon(*entry, iconSize);
        }
      }
      if (icon == nullptr) {
        icon = ui::glyph({
            .glyph = "app-window",
            .glyphSize = iconSize,
            .color = colorSpecFromRole(ColorRole::Label2),
            .width = iconSize,
            .height = iconSize,
        });
      }
      card->addChild(std::move(icon));
      auto words = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
      words->addChild(
          ui::label({
              .text = title,
              .fontSize = Style::fontSizeBody * scale,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = 1,
              .ellipsize = TextEllipsize::End,
          })
      );
      words->addChild(
          ui::label({
              .text = windowRuleSentence(rule, ctx.screens),
              .fontSize = Style::fontSizeCaption * scale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxLines = 2,
              .ellipsize = TextEllipsize::End,
          })
      );
      card->addChild(std::move(words));
      if (own) {
        card->addChild(page_rows::iconButton(Style::rtl() ? "chevron-left" : "chevron-right", title, scale, open));
      } else {
        const std::string file = std::filesystem::path(rule.file).filename().string();
        card->addChild(
            ui::button({
                .glyph = "file-code",
                .glyphSize = Tokens::sizeSymbol * scale,
                .variant = ButtonVariant::Ghost,
                .tooltip = i18n::tr("settings.window-rules.from-file", "file", file, "line", std::to_string(rule.line)),
                .minWidth = Tokens::sizeControlS * scale,
                .minHeight = Tokens::sizeControlS * scale,
                .padding = 0.0F,
                .configure = [](Button& button) { button.setGlyphColor(colorSpecFromRole(ColorRole::Label3)); },
            })
        );
      }
      return card;
    }

    std::unique_ptr<Node> sizePicture(const Miniature& mini, Size size, float width) {
      return mini.draw(width, [size] {
        const std::string paper = picture::fill(picture::sheetColor());
        switch (size) {
        case Size::AppDecides:
          return rect({18, 10, 44, 28}, 3.0F, paper);
        case Size::FillsSpace:
          return rect({4, 6, 72, 40}, 3.0F, paper);
        case Size::FullScreen:
          return rect({0, 0, 80, 50}, 0.0F, paper)
              + rect({8, 9, 30, 4}, 2.0F, picture::fill(ColorRole::Fill3))
              + rect({8, 18, 48, 4}, 2.0F, picture::fill(ColorRole::Fill2))
              + rect({8, 27, 40, 4}, 2.0F, picture::fill(ColorRole::Fill2));
        case Size::Own:
          break;
        }
        return rect({22, 8, 36, 34}, 3.0F, paper);
      });
    }

    std::unique_ptr<Select> menu(
        std::vector<std::string> options, std::size_t selected, std::string name, float scale,
        std::function<void(std::size_t)> choose
    ) {
      return ui::select({
          .options = std::move(options),
          .selectedIndex = selected,
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = Style::controlHeight * scale,
          .glyphSize = Style::fontSizeBody * scale,
          .height = Style::controlHeight * scale,
          .onSelectionChanged = [choose = std::move(choose)](std::size_t index, std::string_view) { choose(index); },
          // A menu has no role of its own yet, so a screen reader would skip it.
          .configure = [name = std::move(name)](Select& select) {
            select.setAccessible(
                {.role = AccessibleRole::Button, .name = name, .expandable = true, .actionName = "open"}
            );
          },
      });
    }

    std::unique_ptr<Flex> workspacePiece(const WindowRuleSheetContext& ctx) {
      std::vector<std::string> labels{text("workspace-any")};
      std::vector<WindowRuleSettings> values{ctx.settings};
      values.front().workspace.reset();
      values.front().workspaceName.clear();
      const std::int32_t last = std::max(ctx.workspaces, ctx.settings.workspace.value_or(1));
      for (std::int32_t i = 1; i <= last; ++i) {
        labels.push_back(i18n::tr("window-menu.workspace", "index", std::to_string(i)));
        values.push_back(values.front());
        values.back().workspace = i;
      }
      std::vector<std::string> names = ctx.workspaceNames;
      if (!ctx.settings.workspaceName.empty() && !std::ranges::contains(names, ctx.settings.workspaceName)) {
        names.push_back(ctx.settings.workspaceName);
      }
      for (const std::string& name : names) {
        labels.push_back(name);
        values.push_back(values.front());
        values.back().workspaceName = name;
      }
      const auto now = std::ranges::find(values, ctx.settings);
      const auto selected = now != values.end() ? static_cast<std::size_t>(now - values.begin()) : std::size_t{0};
      return pieces::line(
          {}, text("workspace"),
          menu(
              std::move(labels), selected, text("workspace"), ctx.scale,
              [change = ctx.change, values](std::size_t index) { change(values[index]); }
          ),
          ctx.scale
      );
    }

    std::unique_ptr<Flex> screenPiece(const WindowRuleSheetContext& ctx) {
      std::vector<std::string> labels{text("screen-any")};
      std::vector<std::string> values{{}};
      for (const SelectOption& screen : ctx.screens) {
        labels.push_back(screen.label);
        values.push_back(screen.value);
      }
      if (!std::ranges::contains(values, ctx.settings.output)) {
        labels.push_back(ctx.settings.output);
        values.push_back(ctx.settings.output);
      }
      const auto selected = static_cast<std::size_t>(std::ranges::find(values, ctx.settings.output) - values.begin());
      return pieces::line(
          {}, text("screen"),
          menu(
              std::move(labels), selected, text("screen"), ctx.scale,
              [change = ctx.change, settings = ctx.settings, values](std::size_t index) {
                WindowRuleSettings next = settings;
                next.output = values[index];
                change(next);
              }
          ),
          ctx.scale
      );
    }

    std::unique_ptr<Flex> sizePiece(const WindowRuleSheetContext& ctx) {
      const float scale = ctx.scale;
      const WindowRuleSettings& settings = ctx.settings;
      const Size now = sizeOf(settings);
      const Miniature mini{.renderer = ctx.renderer, .wallpaper = ctx.wallpaper};
      struct Choice {
        Size size;
        std::string_view id;
      };
      constexpr std::array<Choice, 4> kChoices{{
          {Size::AppDecides, "app"},
          {Size::FillsSpace, "fill"},
          {Size::FullScreen, "full"},
          {Size::Own, "own"},
      }};
      std::vector<pieces::PictureChoice> choices;
      for (const Choice& choice : kChoices) {
        choices.push_back({
            .value = std::string(choice.id),
            .label = text("sizes." + std::string(choice.id)),
            .selected = now == choice.size,
            .draw = [mini, size = choice.size](float width) { return sizePicture(mini, size, width); },
        });
      }
      const std::pair<std::int32_t, std::int32_t> first = ctx.sizeNow.value_or(kFirstSize);
      const std::int32_t width = settings.width.value_or(first.first);
      const std::int32_t height = settings.height.value_or(first.second);

      auto piece = pieces::titled(
          text("size"),
          pieces::pictures(
              std::move(choices), scale,
              [change = ctx.change, settings, kChoices, width, height](const std::string& id) {
                const auto* choice = std::ranges::find(kChoices, id, &Choice::id);
                change(withSize(settings, choice->size, width, height));
              }
          ),
          scale
      );
      if (now != Size::Own) {
        return piece;
      }
      auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
      const auto field = [&](std::string_view name, std::int32_t value, auto change) {
        return ui::stepper({
            .minValue = kSmallest,
            .maxValue = kLargest,
            .step = kSizeStep,
            .value = value,
            .scale = scale,
            .onValueCommitted = std::move(change),
            .configure = [name = text(name)](Stepper& stepper) { stepper.accessibleState().name = name; },
        });
      };
      line->addChild(field("width", width, [change = ctx.change, settings, height](int value) {
        change(withSize(settings, Size::Own, value, height));
      }));
      line->addChild(
          ui::label({
              .text = text("by"),
              .fontSize = Style::fontSizeBody * scale,
              .color = colorSpecFromRole(ColorRole::Label2),
          })
      );
      line->addChild(field("height", height, [change = ctx.change, settings, width](int value) {
        change(withSize(settings, Size::Own, width, value));
      }));
      line->addChild(ui::spacer());
      if (ctx.sizeNow && *ctx.sizeNow != std::pair{width, height}) {
        line->addChild(page_rows::plainButton(
            text("size-now"), ButtonVariant::Default, scale,
            [change = ctx.change, settings, size = *ctx.sizeNow] {
              change(withSize(settings, Size::Own, size.first, size.second));
            }
        ));
      }
      piece->addChild(std::move(line));
      return piece;
    }

    std::unique_ptr<Flex>
    switchPiece(const WindowRuleSheetContext& ctx, std::string_view label, bool on, WindowRuleSettings next) {
      return pieces::line(
          {}, text(label),
          ui::toggle({
              .checked = on,
              .scale = ctx.scale,
              .onChange = [change = ctx.change, next = std::move(next)](bool) { change(next); },
              .configure = [name = text(label)](Toggle& toggle) { toggle.accessibleState().name = name; },
          }),
          ctx.scale
      );
    }

  } // namespace

  std::string windowRuleSentence(const WindowRuleInfo& rule, std::span<const SelectOption> screens) {
    const WindowRuleSettings& settings = rule.settings;
    std::vector<std::string> parts;
    std::string workspace = settings.workspaceName;
    if (settings.workspace) {
      workspace = i18n::tr("settings.window-rules.says.workspace", "index", std::to_string(*settings.workspace));
    }
    if (!workspace.empty() && !settings.output.empty()) {
      parts.push_back(i18n::tr(
          "settings.window-rules.says.opens-on-both", "workspace", workspace, "screen",
          screenLabel(settings.output, screens)
      ));
    } else if (!workspace.empty() || !settings.output.empty()) {
      parts.push_back(i18n::tr(
          "settings.window-rules.says.opens-on", "place",
          workspace.empty() ? screenLabel(settings.output, screens) : workspace
      ));
    }
    if (settings.floating) {
      parts.push_back(text(*settings.floating ? "says.floats" : "says.tiles"));
    }
    if (settings.fullscreen == true) {
      parts.push_back(text("says.full-screen"));
    }
    if (settings.maximize == true) {
      parts.push_back(text("says.fills"));
    }
    if (settings.game) {
      parts.push_back(text(*settings.game ? "says.game" : "says.not-game"));
    }
    if (settings.tearing) {
      parts.push_back(text(*settings.tearing ? "says.tears" : "says.whole"));
    }
    if (settings.showFps == true) {
      parts.push_back(text("says.fps"));
    }
    if (settings.width && settings.height) {
      parts.push_back(i18n::tr(
          "settings.window-rules.says.size", "width", std::to_string(*settings.width), "height",
          std::to_string(*settings.height)
      ));
    } else if (settings.width) {
      parts.push_back(i18n::tr("settings.window-rules.says.wide", "width", std::to_string(*settings.width)));
    } else if (settings.height) {
      parts.push_back(i18n::tr("settings.window-rules.says.high", "height", std::to_string(*settings.height)));
    }
    if (settings.position) {
      parts.push_back(text("says.place"));
    }
    if (settings.pinned == true) {
      parts.push_back(text("says.on-top"));
    }
    if (settings.opacity && *settings.opacity < 1.0) {
      parts.push_back(text("says.see-through"));
    }
    if (rule.more) {
      parts.push_back(text(parts.empty() ? "says.only-more" : "says.more"));
    }
    if (rule.conditional) {
      parts.push_back(text("says.sometimes"));
    }
    std::string sentence;
    for (const std::string& part : parts) {
      sentence += (sentence.empty() ? "" : ", ") + part;
    }
    if (!sentence.empty()) {
      sentence[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(sentence[0])));
    }
    return sentence;
  }

  std::unique_ptr<Flex> makeSettingsWindowRules(const SettingsWindowRulesContext& ctx) {
    const float scale = ctx.scale;
    auto section = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * scale, .fillWidth = true});
    auto add = ui::button({
        .text = text("add"),
        .glyph = "plus",
        .fontSize = Style::fontSizeBody * scale,
        .glyphSize = Tokens::sizeSymbolInline * scale,
        .variant = ButtonVariant::Default,
        .minHeight = Tokens::sizeControlS * scale,
        .paddingV = 0.0F,
        .paddingH = Tokens::spaceP12 * scale,
        .gap = Tokens::spaceP8 * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = ctx.add,
    });
    section->addChild(pieces::heading(text("title"), scale, std::move(add)));
    if (ctx.rules.empty()) {
      // Where else it can be done, which is also the quicker way.
      section->addChild(pieces::line({}, text("empty"), nullptr, scale));
      return section;
    }
    auto grid = pieces::pairs(scale);
    // What can be changed here comes first.
    for (const bool own : {true, false}) {
      for (const WindowRuleInfo& rule : ctx.rules) {
        if (rule.file.empty() == own) {
          grid->addChild(ruleCard(ctx, rule));
        }
      }
    }
    section->addChild(std::move(grid));
    return section;
  }

  void addWindowRuleSheet(Flex& body, const WindowRuleSheetContext& ctx) {
    const float scale = ctx.scale;
    const WindowRuleSettings& settings = ctx.settings;
    body.setGap(Tokens::spaceP12 * scale);
    body.addChild(
        ui::label({
            .text = text("from-next"),
            .fontSize = Style::fontSizeCaption * scale,
            .color = colorSpecFromRole(ColorRole::Label2),
        })
    );

    // A sheet is narrower than a page, and these pieces are short.
    constexpr float kHalf = 220.0F;
    const auto halves = [scale] { return std::make_unique<pieces::Grid>(2, Tokens::spaceP12 * scale, kHalf * scale); };
    auto where = halves();
    where->addChild(workspacePiece(ctx));
    if (!ctx.screens.empty() || !settings.output.empty()) {
      where->addChild(screenPiece(ctx));
    }
    body.addChild(std::move(where));
    body.addChild(sizePiece(ctx));

    auto switches = halves();
    switches->addChild(switchPiece(ctx, "floats", settings.floating == true, toggled(settings, Always::Float, {})));
    switches->addChild(switchPiece(ctx, "on-top", settings.pinned == true, toggled(settings, Always::OnTop, {})));
    if (settings.position) {
      WindowRuleSettings anywhere = settings;
      anywhere.position.reset();
      switches->addChild(switchPiece(ctx, "place", true, std::move(anywhere)));
    }
    body.addChild(std::move(switches));

    body.addChild(pieces::titled(
        text("see-through"),
        pieces::amount(
            {.value = 1.0 - settings.opacity.value_or(1.0),
             .min = 0.0,
             .max = kClearest,
             .step = 0.05,
             .name = text("see-through"),
             .low = pieces::amountWord(text("see-through-off"), scale),
             .high = pieces::amountWord(text("see-through-most"), scale),
             .moved = {},
             .rest = {},
             .commit =
                 [change = ctx.change, settings](double clear) {
                   WindowRuleSettings next = settings;
                   next.opacity = clear > 0.0 ? std::optional(std::round((1.0 - clear) * 100.0) / 100.0) : std::nullopt;
                   change(next);
                 }},
            scale
        ),
        scale, pieces::Room::Tight
    ));

    auto actions = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
    if (!settings.empty()) {
      actions->addChild(page_rows::plainButton(text("remove"), ButtonVariant::Destructive, scale, ctx.remove));
    }
    actions->addChild(ui::spacer());
    actions->addChild(page_rows::plainButton(text("done"), ButtonVariant::Primary, scale, ctx.done));
    body.addChild(std::move(actions));
  }

} // namespace settings
