#include "dock/dock_model.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

TEST_MAIN(dock_shelf) {
  using namespace shell::dock;

  DockSnapshot dock;
  auto& pinned = dock.items.emplace_back();
  pinned.entry.id = "custom-downloads.desktop";
  pinned.entry.name = "Downloads";
  dock.pinnedCount = 1;

  appendShelf(dock, false, 2);
  TEST_CHECK(dock.items.size() == 1 && !dock.hasSeparator());

  appendShelf(dock, true, 0);
  TEST_CHECK(dock.items.size() == 2 && dock.hasSeparator());
  TEST_CHECK(dock.items.front().entry.id == "custom-downloads.desktop");
  TEST_CHECK(dock.items.front().stack == Stack::None);
  TEST_CHECK(dock.items.back().stack == Stack::Held);
  TEST_CHECK(dock.items.back().entry.id == "shelf:/held" && dock.items.back().held == 0);

  DockSnapshot unpinnedDock;
  appendShelf(unpinnedDock, true, 3);
  TEST_CHECK(unpinnedDock.items.size() == 1 && !unpinnedDock.hasSeparator());
  TEST_CHECK(unpinnedDock.items.front().stack == Stack::Held && unpinnedDock.items.front().held == 3);
  return 0;
}
