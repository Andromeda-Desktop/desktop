#include "drop_job_handoff.h"

#include <functional>
#include <optional>
#include <string>

int main() {
  using Path = std::filesystem::path;
  const std::vector<Path> sources{"/a", "/b"};
  using Moves = std::vector<std::pair<Path, Path>>;
  if (dropMoveProven(sources, Moves{}) ||
      dropMoveProven(sources, Moves{{"/a", "/out/a"}}) ||
      dropMoveProven(sources, Moves{{"/a", "/out/a"}, {"/b", "/./b"}}) ||
      dropMoveProven(sources, Moves{{"/a", "/out/a"}, {"/b/child", "/out/b/child"}}) ||
      !dropMoveProven(sources, Moves{{"/a", "/out/a"}, {"/b", "/out/b"}})) return 1;
  for (bool finished : {false, true}) {
    for (bool eligible : {false, true}) {
      std::string calls;
      std::optional<bool> receipt;
      std::function<void(bool)> terminal;
      handoffLateDrop([&] { calls += 'o'; terminal = [&](bool done) { receipt = done; }; }, [&] { calls += 'f'; return finished; },
                      [&] { calls += 'a'; return eligible; }, [&] { calls += 'c'; });
      if (calls != (finished ? "of" : eligible ? "ofa" : "ofac") || receipt) return 1;
      terminal(finished || eligible);
      if (receipt != (finished || eligible)) return 1;
    }
  }
}
