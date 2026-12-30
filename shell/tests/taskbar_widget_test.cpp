#include "compositors/wayland_toplevels.h"
#include "shell/bar/widgets/taskbar_widget.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class TaskbarWidgetTestAccess {
public:
  static std::pair<bool, bool>
  compare(std::uintptr_t previousHandle, std::uintptr_t nextHandle, std::string previousTitle, std::string nextTitle) {
    const TaskbarWidget::TaskModel previous{
        .handleKey = previousHandle,
        .title = std::move(previousTitle),
    };
    const TaskbarWidget::TaskModel next{
        .handleKey = nextHandle,
        .title = std::move(nextTitle),
    };
    const auto comparison = TaskbarWidget::compareModels(false, {previous}, {}, {next}, {});
    return {comparison.layoutEqual, comparison.titlesChanged};
  }
  static std::pair<bool, bool> activeFlip(bool groupByWorkspace) {
    const TaskbarWidget::TaskModel previous{
        .handleKey = 11,
        .active = false,
    };
    const TaskbarWidget::TaskModel next{
        .handleKey = 11,
        .active = true,
    };
    const auto comparison = TaskbarWidget::compareModels(groupByWorkspace, {previous}, {}, {next}, {});
    return {comparison.layoutEqual, comparison.activesChanged};
  }

  // Resolves a retained tile's task reference the way the live tile callbacks do.
  static std::optional<std::string> resolvedTitle(
      const std::vector<TaskbarWidget::TaskModel>& tasks, std::size_t index, std::uint64_t referenceGeneration,
      std::uint64_t currentGeneration
  ) {
    const auto* current =
        TaskbarWidget::resolveTask(tasks, {.index = index, .generation = referenceGeneration}, currentGeneration);
    return current != nullptr ? std::optional<std::string>(current->title) : std::nullopt;
  }

  static TaskbarWidget::TaskModel task(std::uintptr_t handleKey, std::string title) {
    return {
        .handleKey = handleKey,
        .title = std::move(title),
    };
  }

  static TaskbarWidget::TaskModel inWorkspace(const std::string& id, std::string key, bool active = false) {
    const auto handle = static_cast<std::uintptr_t>(std::hash<std::string>{}(id));
    return {
        .handleKey = handle != 0 ? handle : 1,
        .appId = "dev.andromeda.Files",
        .idLower = "dev.andromeda.files",
        .workspaceKey = std::move(key),
        .workspaceWindowId = id,
        .exactWindowId = id,
        .active = active,
    };
  }

  static void checkScopedWindows() {
    const std::vector<TaskbarWidget::WorkspaceModel> workspaces{
        {.workspace = {.id = "A:1", .name = "1", .active = false}, .key = "A/1"},
        {.workspace = {.id = "A:2", .name = "2", .active = true}, .key = "A/2"},
        {.workspace = {.id = "B:1", .name = "1", .active = true}, .key = "B/1"},
    };
    const auto remote = inWorkspace("remote", "A/1", true);
    const auto local = inWorkspace("local", "A/2");
    const auto otherOutput = inWorkspace("other-output", "B/1");
    const std::vector<ToplevelInfo> candidates{
        {.identifier = "remote", .exactIdentity = true},
        {.identifier = "local", .exactIdentity = true},
        {.identifier = "other-output", .exactIdentity = true},
    };

    // The globally focused representative is hidden here. The local window still gets a tile.
    auto singleOutput = std::vector{remote, local};
    auto singleWorkspaces = workspaces;
    singleWorkspaces.pop_back();
    TaskbarWidget::filterActiveWorkspaceTasks(singleOutput, singleWorkspaces);
    auto pinnedAndPreview = candidates;
    TaskbarWidget::filterTaskWindows(pinnedAndPreview, TaskbarWidget::visibleTaskWindows(singleOutput), {});
    TEST_CHECK(pinnedAndPreview.size() == 1 && pinnedAndPreview.front().identifier == "local");
    TaskbarWidget::combineAppTasks(singleOutput);
    TEST_CHECK(singleOutput.size() == 1 && singleOutput.front().instanceCount == 1);
    TEST_CHECK(singleOutput.front().exactWindowId == "local");

    // All-output scope admits the active workspace on B, not inactive A/1 with the same label.
    auto allOutputs = std::vector{remote, local, otherOutput};
    TaskbarWidget::filterActiveWorkspaceTasks(allOutputs, workspaces);
    auto preview = candidates;
    const auto visible = TaskbarWidget::visibleTaskWindows(allOutputs);
    TaskbarWidget::filterTaskWindows(preview, visible, {});
    TEST_CHECK(preview.size() == 2 && preview.front().identifier == "local" && preview.back().identifier == "other-output");
    preview = candidates;
    TaskbarWidget::filterTaskWindows(preview, visible, "B/1");
    TEST_CHECK(preview.size() == 1 && preview.front().identifier == "other-output");
    TaskbarWidget::combineAppTasks(allOutputs);
    TEST_CHECK(allOutputs.size() == 1 && allOutputs.front().instanceCount == 2);

    // Focusing another member retargets activation without moving its combined slot around other apps.
    auto first = inWorkspace("first", "A/2");
    first.order = first.workspaceOrder = 1;
    auto different = inWorkspace("different", "A/2");
    different.idLower = "dev.andromeda.viewer";
    different.order = different.workspaceOrder = 2;
    auto focused = inWorkspace("focused", "A/2", true);
    focused.order = focused.workspaceOrder = 3;
    auto interleaved = std::vector{first, different, focused};
    TaskbarWidget::combineAppTasks(interleaved);
    TEST_CHECK(interleaved.size() == 2);
    TEST_CHECK(interleaved.front().handleKey == first.handleKey && interleaved.front().order == 1);
    TEST_CHECK(interleaved.front().workspaceOrder == 1 && interleaved.back().order == 2);
    TEST_CHECK(TaskbarWidget::toplevelInfoForTask(interleaved.front()).identifier == "focused");

    // No window in scope: a pinned tile takes the launch path, never the hidden-window cycle.
    auto remoteOnly = std::vector{remote};
    TaskbarWidget::filterActiveWorkspaceTasks(remoteOnly, singleWorkspaces);
    auto none = candidates;
    TaskbarWidget::filterTaskWindows(none, TaskbarWidget::visibleTaskWindows(remoteOnly), {});
    TEST_CHECK(none.empty());
    // Exact-window targets keep the explicitly selected identity, outside the app-icon candidate filter.
    TEST_CHECK(TaskbarWidget::toplevelInfoForTask(remote).identifier == "remote");

    // Unresolved window membership remains visible, as documented for unsupported backends.
    auto unknown = std::vector{inWorkspace("unknown", "")};
    TaskbarWidget::filterActiveWorkspaceTasks(unknown, singleWorkspaces);
    TEST_CHECK(unknown.size() == 1);
  }

  static void dropUnpinned(std::vector<TaskbarWidget::TaskModel>& tasks, bool showRunning) {
    TaskbarWidget::dropUnpinnedTasks(tasks, showRunning);
  }
  static std::string displayTitle(std::string title, std::string displayName, std::string appId) {
    const TaskbarWidget::TaskModel task{
        .appId = std::move(appId),
        .title = std::move(title),
        .displayName = std::move(displayName),
    };
    return TaskbarWidget::displayTitle(task);
  }

  static std::pair<bool, bool> compareDisplayNames(std::string previousName, std::string nextName) {
    const TaskbarWidget::TaskModel previous{
        .handleKey = 11,
        .displayName = std::move(previousName),
    };
    const TaskbarWidget::TaskModel next{
        .handleKey = 11,
        .displayName = std::move(nextName),
    };
    const auto comparison = TaskbarWidget::compareModels(false, {previous}, {}, {next}, {});
    return {comparison.layoutEqual, comparison.titlesChanged};
  }

  // In the dock's pill only a place that comes, goes, moves or changes its icon builds the icons anew.
  static void checkDockModels() {
    const auto app = [](std::string id, bool running, bool active) {
      return TaskbarWidget::TaskModel{
          .handleKey = running ? 11U : 0U, .appId = id, .idLower = id, .active = active, .pinned = true,
          .running = running,
      };
    };
    const auto keeps = [](const std::vector<TaskbarWidget::TaskModel>& a, const std::vector<TaskbarWidget::TaskModel>& b) {
      return TaskbarWidget::compareDockModels(a, b).layoutEqual;
    };
    const std::vector before{app("files", true, true), app("terminal", true, false), app("photos", false, false)};
    TEST_CHECK(keeps(before, {app("files", true, false), app("terminal", true, true), app("photos", false, false)}));
    TEST_CHECK(keeps(before, {app("files", true, false), app("terminal", false, false), app("photos", true, true)}));
    TEST_CHECK(TaskbarWidget::compareDockModels(before, {app("files", true, false), before[1], before[2]}).activesChanged);
    TEST_CHECK(TaskbarWidget::compareDockModels(before, {before[0], before[1], app("photos", true, false)}).activesChanged);
    TEST_CHECK(!TaskbarWidget::compareDockModels(before, before).activesChanged);
    TEST_CHECK(!keeps(before, {before[0], before[1]}));
    TEST_CHECK(!keeps(before, {before[1], before[0], before[2]}));
    TEST_CHECK(!keeps(before, {before[0], before[1], before[2], app("notes", true, true)}));
    auto unpinned = before;
    unpinned[1].pinned = false;
    TEST_CHECK(!keeps(before, unpinned));
  }

  static std::string bindingWindowId(std::string workspaceWindowId, std::string exactId) {
    return std::string(
        TaskbarWidget::workspaceBindingWindowId(
            TaskbarWidget::TaskModel{
                .workspaceWindowId = std::move(workspaceWindowId),
                .exactWindowId = std::move(exactId),
            }
        )
    );
  }

  static std::pair<std::string, std::string> rebindWorkspaceWindow(std::string exactId, std::string assignedWindowId) {
    TaskbarWidget::TaskModel task{
        .workspaceWindowId = exactId,
        .exactWindowId = std::move(exactId),
    };
    // Simulate reconciliation overwriting workspaceWindowId.
    task.workspaceWindowId = std::move(assignedWindowId);
    return {task.workspaceWindowId, task.exactWindowId};
  }

  static bool exactWindowIdChangeKeepsLayout(bool groupByWorkspace, std::string previousExact, std::string nextExact) {
    const TaskbarWidget::TaskModel previous{
        .handleKey = 11,
        .workspaceWindowId = "41",
        .exactWindowId = std::move(previousExact),
    };
    const TaskbarWidget::TaskModel next{
        .handleKey = 11,
        .workspaceWindowId = "41",
        .exactWindowId = std::move(nextExact),
    };
    return TaskbarWidget::compareModels(groupByWorkspace, {previous}, {}, {next}, {}).layoutEqual;
  }

  static std::pair<bool, bool> compareMinimizeStates(
      bool groupByWorkspace, std::optional<WindowMinimizeState> previousState,
      std::optional<WindowMinimizeState> nextState, std::size_t previousCount, std::size_t nextCount
  ) {
    const TaskbarWidget::TaskModel previous{
        .handleKey = 11,
        .instanceCount = 2,
        .minimizeState = previousState,
        .minimizedCount = previousCount,
    };
    const TaskbarWidget::TaskModel next{
        .handleKey = 11,
        .instanceCount = 2,
        .minimizeState = nextState,
        .minimizedCount = nextCount,
    };
    const auto comparison = TaskbarWidget::compareModels(groupByWorkspace, {previous}, {}, {next}, {});
    return {comparison.layoutEqual, comparison.minimizeStatesChanged};
  }
};

TEST_MAIN(taskbar_widget) {
  TaskbarWidgetTestAccess::checkScopedWindows();
  TaskbarWidgetTestAccess::checkDockModels();
  // Title changes are patched into retained labels and tooltips, never treated as structural.
  TEST_CHECK(TaskbarWidgetTestAccess::compare(11, 11, "old", "new") == std::pair(true, true));
  TEST_CHECK(TaskbarWidgetTestAccess::compare(11, 11, "same", "same") == std::pair(true, false));
  // Task identity changes rebuild regardless of the title.
  TEST_CHECK(!TaskbarWidgetTestAccess::compare(11, 12, "old", "new").first);
  // Flat tiles patch active visuals in place; grouped summaries still rebuild.
  TEST_CHECK(TaskbarWidgetTestAccess::activeFlip(false) == std::pair(true, true));
  TEST_CHECK(!TaskbarWidgetTestAccess::activeFlip(true).first);

  const WindowMinimizeState restored{.minimized = false, .minimizable = true};
  const WindowMinimizeState minimized{.minimized = true, .minimizable = true};
  TEST_CHECK(TaskbarWidgetTestAccess::compareMinimizeStates(false, restored, minimized, 0, 1) == std::pair(true, true));
  // A different member can change a pinned app's status without changing its representative.
  TEST_CHECK(TaskbarWidgetTestAccess::compareMinimizeStates(false, restored, restored, 0, 1) == std::pair(true, true));
  TEST_CHECK(TaskbarWidgetTestAccess::compareMinimizeStates(false, restored, restored, 1, 1) == std::pair(true, false));
  TEST_CHECK(
      TaskbarWidgetTestAccess::compareMinimizeStates(false, std::nullopt, restored, 0, 0) == std::pair(true, true)
  );
  TEST_CHECK(!TaskbarWidgetTestAccess::compareMinimizeStates(true, restored, minimized, 0, 1).first);
  TEST_CHECK(
      TaskbarWidgetTestAccess::compareMinimizeStates(
          false, restored, WindowMinimizeState{.minimized = false, .minimizable = false}, 0, 0
      )
      == std::pair(true, true)
  );

  auto tasks = std::vector{
      TaskbarWidgetTestAccess::task(11, "first"),
      TaskbarWidgetTestAccess::task(12, "second"),
  };
  TEST_CHECK(TaskbarWidgetTestAccess::resolvedTitle(tasks, 0, 7, 7) == std::optional<std::string>("first"));
  // Retained references read the current model, not the model they were built from.
  tasks[0].title = "retitled";
  TEST_CHECK(TaskbarWidgetTestAccess::resolvedTitle(tasks, 0, 7, 7) == std::optional<std::string>("retitled"));
  TEST_CHECK(!TaskbarWidgetTestAccess::resolvedTitle(tasks, 2, 7, 7).has_value());
  TEST_CHECK(!TaskbarWidgetTestAccess::resolvedTitle(tasks, 0, 7, 8).has_value());

  // A window with a blank title shows its desktop entry name, or the app id when no entry matches.
  TEST_CHECK(TaskbarWidgetTestAccess::displayTitle("Document", "Editor", "org.example.editor") == "Document");
  TEST_CHECK(TaskbarWidgetTestAccess::displayTitle("", "Editor", "org.example.editor") == "Editor");
  TEST_CHECK(TaskbarWidgetTestAccess::displayTitle(" ", "Editor", "org.example.editor") == "Editor");
  TEST_CHECK(TaskbarWidgetTestAccess::displayTitle("", "", "org.example.editor") == "org.example.editor");
  TEST_CHECK(TaskbarWidgetTestAccess::displayTitle("", "", "").empty());
  // A display name change patches the retained label like a title change.
  TEST_CHECK(TaskbarWidgetTestAccess::compareDisplayNames("Editor", "Editor (Beta)") == std::pair(true, true));
  TEST_CHECK(TaskbarWidgetTestAccess::compareDisplayNames("Editor", "Editor") == std::pair(true, false));

  // Workspace placement can be rebound while the authoritative exact identity
  // remains intact for focus/close actions.
  TEST_CHECK(
      TaskbarWidgetTestAccess::rebindWorkspaceWindow("41", "42") == std::pair(std::string("42"), std::string("41"))
  );
  // workspaceBindingWindowId prefers the authoritative exact identity when set.
  TEST_CHECK(TaskbarWidgetTestAccess::bindingWindowId("42", "41") == "41");
  TEST_CHECK(TaskbarWidgetTestAccess::bindingWindowId("42", "") == "42");
  // Binding changes are event-time data in flat mode and structure in grouped mode.
  TEST_CHECK(TaskbarWidgetTestAccess::exactWindowIdChangeKeepsLayout(false, "", "41"));
  TEST_CHECK(!TaskbarWidgetTestAccess::exactWindowIdChangeKeepsLayout(true, "", "41"));
  TEST_CHECK(TaskbarWidgetTestAccess::exactWindowIdChangeKeepsLayout(true, "41", "41"));

  // show_running = false keeps only pinned tiles; the default keeps the whole strip.
  auto strip = std::vector{
      TaskbarWidgetTestAccess::task(11, "pinned-app"),
      TaskbarWidgetTestAccess::task(12, "running-window"),
  };
  strip[0].pinned = true;
  auto defaultStrip = strip;
  TaskbarWidgetTestAccess::dropUnpinned(strip, false);
  TEST_CHECK(strip.size() == 1);
  TEST_CHECK(strip[0].title == "pinned-app");

  TaskbarWidgetTestAccess::dropUnpinned(defaultStrip, true);
  TEST_CHECK(defaultStrip.size() == 2);

  // No pins with show_running = false leaves an empty strip.
  auto noPins = std::vector{TaskbarWidgetTestAccess::task(11, "running-window")};
  TaskbarWidgetTestAccess::dropUnpinned(noPins, false);
  TEST_CHECK(noPins.empty());

  // The fold keeps the strip inside its room at any window count and scale, and never hides the active task.
  for (const float scale : {1.0F, 1.5F}) {
    const float gap = 4.0F * scale;
    const float tile = 44.0F * scale;
    const float pitch = tile + gap;
    for (const std::size_t count : {std::size_t{1}, std::size_t{12}, std::size_t{40}}) {
      for (float room = 0.0F; room <= 1366.0F; room += 7.0F) {
        for (std::size_t active = 0; active < count; ++active) {
          const TaskbarFit fit = fitTaskbarTiles(count, room, pitch, gap, active);
          const std::size_t slots = fit.visible.size() + (fit.overflow ? 1U : 0U);
          TEST_CHECK(fit.overflow == (static_cast<float>(count) * pitch - gap > room));
          if (room >= tile) {
            TEST_CHECK(static_cast<float>(slots) * pitch - gap <= room);
          }
          if (room >= 2.0F * pitch - gap) {
            TEST_CHECK(!fit.visible.empty());
            TEST_CHECK(std::ranges::contains(fit.visible, active));
          }
          TEST_CHECK(std::ranges::is_sorted(fit.visible));
          TEST_CHECK(std::ranges::adjacent_find(fit.visible) == fit.visible.end());
          TEST_CHECK(fit.visible.empty() || fit.visible.back() < count);
        }
      }
    }
  }
  // A dock's fold names no active app: what shows is the first ones, whichever is in use, so no icon ever moves.
  for (float room = 32.0F; room <= 700.0F; room += 9.0F) {
    const TaskbarFit fit = fitTaskbarTiles(16, room, 32.0F, 0.0F, std::nullopt);
    for (std::size_t i = 0; i < fit.visible.size(); ++i) {
      TEST_CHECK(fit.visible[i] == i);
    }
  }
  for (const float scale : {1.0F, 1.25F, 1.5F, 2.0F}) {
    const float pitch = 48.0F * scale;
    const float gap = 4.0F * scale;
    const float menu = 28.0F * scale;
    const auto room = 3 * pitch - gap;
    const auto plain = fitTaskbarTiles(3, room, pitch, gap, 2);
    TEST_CHECK(!plain.menuSlot && !plain.overflow);
    const auto other = fitTaskbarTiles(3, room, pitch, gap, std::nullopt, menu);
    TEST_CHECK(!other.menuSlot && !other.overflow);
    const auto folded = fitTaskbarTiles(3, room, pitch, gap, 2, menu);
    TEST_CHECK(folded.overflow && folded.visible == std::vector<std::size_t>{2} && folded.menuSlot == 0);
    const auto full = fitTaskbarTiles(3, room + menu, pitch, gap, 1, menu);
    TEST_CHECK(!full.overflow && full.menuSlot == 1);
    const auto onlyDots = fitTaskbarTiles(200, pitch - gap + menu, pitch, gap, 15, menu);
    TEST_CHECK(onlyDots.overflow && onlyDots.visible.empty() && onlyDots.menuSlot == 0);
    for (std::size_t active = 0; active < 200; ++active) {
      for (float width = pitch - gap + menu; width < 1366.0F; width += 13.0F) {
        const auto fit = fitTaskbarTiles(200, width, pitch, gap, active, menu);
        TEST_CHECK(fit.overflow && fit.menuSlot.has_value());
        TEST_CHECK(fit.visible.empty() ? *fit.menuSlot == 0 : fit.visible.at(*fit.menuSlot) == active);
        TEST_CHECK((fit.visible.size() + 1) * pitch - gap + menu <= width);
      }
    }
  }
  return 0;
}
