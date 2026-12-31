// What the shell makes of the agent service's lines.
#include "agents/agent_list.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>

using namespace std::chrono_literals;

TEST_MAIN(agent_list) {
  const auto now = std::chrono::steady_clock::now();
  const auto list = agents::parseList(
      R"({"agents":[
        {"id":"g1","name":"One","state":"refused"},
        {"id":"g2","name":"Two","state":"running","scope":"windows","since_ms":5000,"app":"firefox"},
        {"id":"g3","name":"Three","state":"asking","reason":"why","cwd":"/tmp","program":"fish"},
        {"id":"g4","name":"Four","state":"paused","scope":"separate"},
        {"id":"g5","name":"Five","state":"asking"},
        {"id":"g6","name":"No scope","state":"running"},
        {"id":"g7","name":"New scope","state":"running","scope":"galaxy"},
        {"id":"g8","name":"New state","state":"dreaming"},
        {"name":"No id","state":"none"}, 7],
       "windows":[{"id":"w1","app_id":"foot","title":"Terminal"},{"title":"no id"}]})",
      now
  );
  TEST_CHECK(list.has_value() && list->agents.size() == 5);
  TEST_CHECK(list->asking()->id == "g3" && list->asking()->reason == "why");
  const auto active = list->active();
  TEST_CHECK(active.size() == 2 && active[0]->id == "g2" && active[1]->id == "g4");
  TEST_CHECK(active[0]->since == now - 5s && active[0]->scope == agents::Scope::Windows);
  TEST_CHECK((list->windows == std::vector{agents::Window{.id = "w1", .app = "foot", .title = "Terminal"}}));
  TEST_CHECK(list->find("g9") == nullptr);

  const auto taken = agents::parseList(
      R"({"agents":[{"id":"g1","name":"One","state":"taken","scope":"separate","since_ms":2000,"display":"wayland-agent-1"}]})",
      now
  );
  TEST_CHECK(taken.has_value() && taken->active().size() == 1);
  TEST_CHECK(taken->agents[0].state == agents::State::Taken && taken->agents[0].display == "wayland-agent-1");
  TEST_CHECK(taken->agents[0].since == now - 2s);

  TEST_CHECK(agents::parseList(R"({"agents":[]})", now)->agents.empty());
  for (const char* other : {"", "{", "[]", R"({"ok":true})", R"({"agents":7})", R"({"picture":"/x"})"}) {
    TEST_CHECK(!agents::parseList(other, now).has_value());
  }
  return 0;
}
