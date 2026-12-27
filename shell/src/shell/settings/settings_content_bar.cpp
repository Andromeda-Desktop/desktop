#include "shell/settings/settings_content_bar.h"

#include "config/config_types.h"
#include "i18n/i18n.h"
#include "shell/settings/bar_widget_editor.h"
#include "shell/settings/settings_bar_picture.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <string_view>
#include <utility>
#include <variant>

namespace settings {
  namespace {

    std::string text(std::string_view key) { return i18n::tr("settings.bar-page." + std::string(key)); }

    void addLanes(Flex& content, const SettingsBarContext& ctx, const RowPieces& page) {
      const auto* lanes = page.row("bar.start");
      if (lanes == nullptr) {
        return;
      }
      const float scale = page.scale();
      const auto& calls = ctx.factory->context();
      content.addChild(pieces::heading(text("in-bar"), scale));
      const BarWidgetEditorContext editor = makeBarWidgetEditorContext(*ctx.factory);
      Flex* section = addBarPicture(
          content, *lanes,
          {.editor = &editor,
           .renderer = ctx.renderer,
           .wallpaper = ctx.wallpaper,
           .removed = ctx.removed}
      );
      content.addChild(pieces::note(text("drag-note"), scale));
      for (const auto* key : {"bar.start", "bar.center", "bar.end"}) {
        const auto* lane = page.row(key);
        if (lane != nullptr && calls.setScrollTarget && calls.highlightKey == settingEntryKey(*lane)) {
          calls.setScrollTarget(section);
        }
      }
    }

    void addLook(Flex& content, const SettingsBarContext& ctx, const RowPieces& page) {
      const float scale = page.scale();
      // A screen's own bar, once picked, is renamed and removed behind "More".
      const bool open = (ctx.more != nullptr && *ctx.more) || ctx.management.selectedMonitorOverride != nullptr;
      std::unique_ptr<Node> more;
      if (ctx.more != nullptr && ctx.management.selectedMonitorOverride == nullptr) {
        more = group::more(
            i18n::tr(open ? "settings.bar-page.less" : "settings.window.more"), text("more-name"), scale,
            [more = ctx.more, rebuild = ctx.rebuild] {
              *more = !*more;
              rebuild();
            }
        );
      }
      Flex& card = group::add(content, text("look"), scale, std::move(more));
      page.words(card, page.row("bar.position"), text("place"), {"top", "bottom", "left", "right"});
      page.words(card, page.row("bar.hide"), text("hide"), {"never", "covered", "always"});
      if (const auto* shape = page.row("bar.islands"); shape != nullptr) {
        SelectSetting shapes{
            {{.value = "false", .label = text("shape-whole")}, {.value = "true", .label = text("shape-parts")}},
            std::get<ToggleSetting>(shape->control).checked ? "true" : "false"
        };
        shapes.segmented = true;
        shapes.valueType = SelectValueType::Boolean;
        page.add(card, group::row(text("shape"), ctx.factory->makeSelect(shapes, shape->path), scale), {shape});
      }
      if (const auto* size = page.row("bar.thickness"); size != nullptr) {
        pieces::Amount amount = page.slider(*size, text("size"));
        amount.low = pieces::amountWord(text("small"), scale);
        amount.high = pieces::amountWord(text("large"), scale);
        page.add(card, page.sliderRow(text("size"), std::move(amount)), {size});
      }
      page.control(card, page.row("bar.show_tooltip"), text("tooltips"));
      group::rule(card, scale);
      if (!open) {
        return;
      }
      // Behind "More", the parts as lists: groups, switching an item off, resetting a part, a screen's own parts.
      if (const auto* lanes = page.row("bar.start"); lanes != nullptr) {
        content.addChild(pieces::heading(text("lists"), scale));
        addBarWidgetLaneEditor(content, *lanes, makeBarWidgetEditorContext(*ctx.factory));
      }
      auto makers = pieces::pairs(scale);
      addSettingsBarMakers(*makers, ctx.management);
      content.addChild(std::move(makers));
      addSettingsBarManagement(content, ctx.management);
    }

  } // namespace

  void addSettingsBar(Flex& content, SettingsBarContext ctx) {
    const RowPieces page(*ctx.factory, std::move(ctx.rows));
    addSettingsBarPickers(content, ctx.management);
    addLanes(content, ctx, page);
    addLook(content, ctx, page);
  }

} // namespace settings
