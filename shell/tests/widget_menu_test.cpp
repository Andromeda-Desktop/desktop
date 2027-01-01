#include "i18n/i18n.h"
#include "shell/desktop_layer/edit/widget_menu.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <print>
#include <string>
#include <utility>
#include <vector>

namespace {

  using desktop_edit::MenuCommand;
  using desktop_widgets::WidgetLayout;
  using desktop_widgets::WidgetSize;

  WidgetLayout layoutOf(const char* type, WidgetSize size, std::int32_t version = kDesktopWidgetsSchemaVersion) {
    WidgetLayout layout;
    layout.load({}, kDesktopWidgetsSchemaVersion);
    layout.setScreens({{"A", 1440.0F, 900.0F, 0.0F, 32.0F, desktop_widgets::gridFor(1440.0F, 868.0F, 24.0F, 1.0F)}});
    GridWidgetState widget;
    widget.id = "one";
    widget.type = type;
    TEST_CHECK(layout.add(widget, "A", desktop_widgets::extentOf(size), 400.0F, 400.0F));
    if (version != kDesktopWidgetsSchemaVersion) {
      layout.load(layout.widgets(), version);
    }
    return layout;
  }

  const ContextMenuControlEntry* row(const std::vector<ContextMenuControlEntry>& entries, MenuCommand command) {
    const auto it = std::ranges::find_if(entries, [command](const ContextMenuControlEntry& entry) {
      return !entry.separator && entry.id == std::to_underlying(command);
    });
    return it != entries.end() ? &*it : nullptr;
  }

  void testSizesFollowTheCatalogue() {
    const WidgetLayout layout = layoutOf("weather", WidgetSize::Medium);
    const auto entries = desktop_edit::widgetMenu(layout, "one", std::nullopt, false);
    TEST_CHECK(row(entries, MenuCommand::Small)->toggleState == 0);
    TEST_CHECK(row(entries, MenuCommand::Medium)->toggleState == 1);
    TEST_CHECK(row(entries, MenuCommand::Large) != nullptr);
    TEST_CHECK(row(entries, MenuCommand::Settings) == nullptr);
    TEST_CHECK(row(entries, MenuCommand::Remove) != nullptr && row(entries, MenuCommand::EditWidgets) != nullptr);
    TEST_CHECK(!entries.front().separator && !entries.back().separator);

    // A size the type does not have is not offered.
    const auto month = desktop_edit::widgetMenu(layoutOf("month", WidgetSize::Small), "one", std::nullopt, false);
    TEST_CHECK(row(month, MenuCommand::Large) == nullptr && row(month, MenuCommand::Medium) != nullptr);
    // One size is no choice.
    const auto focus = desktop_edit::widgetMenu(layoutOf("focus", WidgetSize::Small), "one", std::nullopt, true);
    TEST_CHECK(row(focus, MenuCommand::Small) == nullptr && row(focus, MenuCommand::Settings) != nullptr);
    TEST_CHECK(!focus.front().separator);
  }

  void testTheWidgetsOwnRowComesFirst() {
    const auto entries =
        desktop_edit::widgetMenu(layoutOf("quick", WidgetSize::Mini), "one", std::string("Wi-Fi Options"), true);
    TEST_CHECK(entries.front().id == std::to_underlying(MenuCommand::Own) && entries.front().label == "Wi-Fi Options");
    TEST_CHECK(entries[1].separator);
  }

  void testANewerLayoutCannotBeChanged() {
    const WidgetLayout layout = layoutOf("weather", WidgetSize::Small, kDesktopWidgetsSchemaVersion + 1);
    TEST_CHECK(layout.readOnly());
    TEST_CHECK(desktop_edit::widgetMenu(layout, "one", std::nullopt, true).empty());
    TEST_CHECK(desktop_edit::widgetMenu(layout, "one", std::string("More"), true).size() == 1);
  }

  void testCommandsAndSizes() {
    TEST_CHECK(desktop_edit::sizeOf(MenuCommand::Large) == WidgetSize::Large);
    TEST_CHECK(!desktop_edit::sizeOf(MenuCommand::Remove));
    TEST_CHECK(desktop_edit::sizesOf(layoutOf("weather", WidgetSize::Small), "gone").empty());
  }

} // namespace

TEST_MAIN(widget_menu) {
  i18n::Service::instance().init("en");
  testSizesFollowTheCatalogue();
  testTheWidgetsOwnRowComesFirst();
  testANewerLayoutCannotBeChanged();
  testCommandsAndSizes();
  std::println("widget_menu_test: ok");
  return 0;
}
