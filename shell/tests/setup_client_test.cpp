#include "core/deferred_call.h"
#include "core/process/async_process_manager.h"
#include "shell/setup/setup_client.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

namespace {

  process::RunResult reply(std::string out, int exitCode = 0) { return {.exitCode = exitCode, .out = std::move(out)}; }

  template <typename T> std::string code(const setup::Result<T>& result) {
    return result.has_value() ? std::string{} : result.error().code;
  }

  void listIsRead() {
    const auto list = setup::parseList(reply(
        R"({"ok":true,"data":[
          {"number":3,"name":"Studio desk","applied":1797000000,"parts":["look","files"],"state":"switched",
           "current":true,"timed":true,"because":["display","machine"],"from":{"import":null},"deadline":1797000030},
          {"number":2,"name":"Old laptop","applied":1796200860,"parts":[],"state":"kept","current":false,
           "timed":false,"from":{"restore":{"number":1,"applied":1795000000}},"deadline":null}]})"
    ));
    TEST_CHECK(list.has_value() && list->size() == 2);
    TEST_CHECK(list->at(0).state == setup::State::Switched && list->at(0).current);
    TEST_CHECK(list->at(0).deadline == 1797000030 && !list->at(0).restored.has_value());
    TEST_CHECK((list->at(0).because == std::vector<std::string>{"display", "machine"}));
    TEST_CHECK(list->at(1).state == setup::State::Kept && !list->at(1).deadline.has_value());
    TEST_CHECK(list->at(1).applied == 1796200860 && list->at(1).restored == 1795000000);
  }

  void ownFilesAreRead() {
    const auto list = setup::parseOwnList(reply(
        R"({"ok":true,"data":{"entries":[{"path":"~/.config/nvim","folder":true,"files":2,"bytes":9,"missing":false}],
          "left_out":[{"owner":"files","path":"files/home/.config/nvim/gone","reason":"link"}],
          "bytes":9,"limit":52428800}})"
    ));
    TEST_CHECK(list.has_value() && list->entries.at(0).folder && list->entries.at(0).files == 2);
    TEST_CHECK(list->leftOut.at(0).reason == "link" && list->bytes == 9 && list->limit == 52428800);

    const auto unit = [](std::string_view text) {
      return setup::parsePlan(reply(
          std::string(R"({"ok":true,"data":{"number":null,"parts":{},"changes":[],"commands":[
            {"owner":"files","path":"~/bin","text":")")
          + std::string(text)
          + R"(","taken":false,"folder":true,"files":2,"replaced":1}],"left_out":[],"not_applied":[],
            "timed":false,"edited":[],"setup":{"name":"a","created":"2026-12-20T11:00:00+01:00","andromeda":"1"},
            "pictures":{}}})"
      ));
    };
    const auto plan = unit(R"(~/bin/a, b, 12 bytes, new\n~/bin/c, 3 bytes, replaced)");
    TEST_CHECK(plan.has_value() && plan->commands.at(0).own.has_value());
    const setup::OwnBrings& brings = *plan->commands.at(0).own;
    TEST_CHECK(brings.folder && brings.files.size() == 2);
    TEST_CHECK(brings.files.at(0).path == "~/bin/a, b" && brings.files.at(0).bytes == 12);
    TEST_CHECK(!brings.files.at(0).replaced && brings.files.at(1).replaced);
    // A line this shell cannot read, and fewer lines than the files it was told of.
    TEST_CHECK(code(unit(R"(~/bin/a, many bytes, new\n~/bin/c, 3 bytes, replaced)")) == "bad-reply");
    TEST_CHECK(code(unit("~/bin/a, 12 bytes, new")) == "bad-reply");
  }

  void exportPreviewIsRead() {
    const auto preview = setup::parseExportPreview(reply(
        R"({"ok":true,"data":{"path":null,"parts":{"look":{"settings":4,"files":1,
          "paths":[{"owner":"shell","path":"theme.mode"}]}},
          "left_out":[{"owner":"shell","path":"a.b","reason":"secret"}],
          "commands":[{"owner":"shell","path":"hooks.started","text":"true"}],
          "images":1,"bytes":9000000,"edited":[]}})"
    ));
    TEST_CHECK(preview.has_value());
    TEST_CHECK(preview->parts.at(setup::Part::Look).paths.at(0).path == "theme.mode");
    TEST_CHECK(preview->leftOut.at(0).reason == "secret");
    TEST_CHECK(preview->commands.at(0).key() == "shell:hooks.started");
    TEST_CHECK(preview->images == 1 && preview->bytes == 9000000);
  }

  std::string planJson(std::string_view change) {
    return std::string(R"({"ok":true,"data":{"number":null,
      "parts":{"look":{"changes":1,"defaults":2},"command":{"changes":1,"defaults":0}},
      "changes":[)")
        + std::string(change)
        + R"(],"commands":[{"owner":"compositor","path":"keybinds.Mod+T","text":"foot","taken":false}],
      "left_out":[],"not_applied":[{"owner":"compositor","path":"output.a.scale","file":2,"here":1}],
      "timed":false,"edited":[],
      "setup":{"name":"Studio desk","created":"2026-12-20T11:00:00+01:00","andromeda":"2026.12.2"},
      "pictures":{"shell:wallpaper.default":"ab.png"}}})";
  }

  void planIsRead() {
    const auto plan = setup::parsePlan(
        reply(planJson(R"({"part":"look","owner":"shell","path":"theme.mode","old":null,"new":"dark"})"))
    );
    TEST_CHECK(plan.has_value());
    TEST_CHECK(plan->name == "Studio desk" && plan->andromeda == "2026.12.2" && plan->created == 1797760800);
    TEST_CHECK(plan->parts.at(setup::Part::Look).defaults == 2);
    TEST_CHECK(plan->changes.at(0).old.is_null() && plan->changes.at(0).now == "dark");
    TEST_CHECK(plan->commands.at(0).text == "foot" && !plan->commands.at(0).taken);
    TEST_CHECK(plan->notApplied.at(0).path == "output.a.scale");
    TEST_CHECK(plan->pictures.at("shell:wallpaper.default") == "ab.png");
  }

  void failuresAreErrors() {
    const auto refused = setup::parseDone(
        reply(R"({"ok":false,"error":{"code":"newer-format","message":"newer","hint":"update"}})", 1)
    );
    TEST_CHECK(!refused.has_value() && (refused.error() == setup::Error{"newer-format", "newer", "update"}));
    TEST_CHECK(setup::parseDone(reply(R"({"ok":true,"data":null})")).has_value());

    TEST_CHECK(code(setup::parseList(reply("Segmentation fault", 139))) == "bad-reply");
    TEST_CHECK(code(setup::parseList(reply(""))) == "bad-reply");
    TEST_CHECK(code(setup::parseList(reply("", 127))) == "missing");
    TEST_CHECK(code(setup::parseList(process::RunResult{.exitCode = 0, .out = "{}", .timedOut = true})) == "timeout");
    TEST_CHECK(code(setup::parseList(reply("{}"))) == "bad-reply");
    TEST_CHECK(code(setup::parseList(reply(R"({"ok":false})", 1))) == "bad-reply");
    TEST_CHECK(code(setup::parseList(reply(R"({"ok":true,"data":[{"number":1}]})"))) == "bad-reply");
    TEST_CHECK(code(setup::parseExportPreview(reply(R"({"ok":true,"data":{}})"))) == "bad-reply");
    // A change without its part, and a part this shell does not know.
    TEST_CHECK(
        code(setup::parsePlan(reply(planJson(R"({"owner":"shell","path":"theme.mode","old":1,"new":2})"))))
        == "bad-reply"
    );
    TEST_CHECK(
        code(setup::parsePlan(reply(planJson(R"({"part":"moon","owner":"shell","path":"a","old":1,"new":2})"))))
        == "bad-reply"
    );
  }

  void folderAnswersAreRead() {
    const auto kept = setup::parseFolderStatus(reply(
        R"({"ok":true,"data":{"path":"/home/a/setup","parts":["look","app"],"outside":["setup.toml"],
          "error":{"code":"damaged-setup","message":"damaged","hint":"choose it again"},
          "watch":{"files":["/home/a/setup/setup.toml"],"folders":["/home/a/.local/share/andromeda"]}}})"
    ));
    TEST_CHECK(kept.has_value() && kept->path == "/home/a/setup");
    TEST_CHECK((kept->parts == std::set{setup::Part::Look, setup::Part::App}));
    TEST_CHECK(kept->outside == std::vector<std::string>{"setup.toml"});
    TEST_CHECK((kept->error == setup::Error{"damaged-setup", "damaged", "choose it again"}));
    TEST_CHECK(kept->watch.files.contains("/home/a/setup/setup.toml"));
    TEST_CHECK(kept->watch.folders.contains("/home/a/.local/share/andromeda"));

    const auto off =
        setup::parseFolderStatus(reply(R"({"ok":true,"data":{"path":null,"parts":[],"outside":[],"error":null,
          "watch":{"files":[],"folders":[]}}})"));
    TEST_CHECK(off.has_value() && *off == setup::FolderStatus{});
    TEST_CHECK(code(setup::parseFolderStatus(reply(R"({"ok":true,"data":{"path":null}})"))) == "bad-reply");

    const auto wrote = [](std::string_view outcome) {
      return setup::parseFolderWrite(reply(R"({"ok":true,"data":{"wrote":")" + std::string(outcome) + R"("}})"));
    };
    TEST_CHECK(wrote("written") == setup::Wrote::Written && wrote("same") == setup::Wrote::Same);
    TEST_CHECK(wrote("off") == setup::Wrote::Off && wrote("waiting") == setup::Wrote::Waiting);
    TEST_CHECK(wrote("outside") == setup::Wrote::Outside && code(wrote("lost")) == "bad-reply");

    TEST_CHECK(setup::parseFolderSet(reply(R"({"ok":true,"data":{"outside":true}})")).value());
    TEST_CHECK(
        code(
            setup::parseFolderSet(
                reply(R"({"ok":false,"error":{"code":"waiting","message":"A setup waits.","hint":""}})", 1)
            )
        )
        == "waiting"
    );
  }

  // Stands in for the main loop (process exits, then the queued calls) until `done`.
  template <typename Predicate> void pumpUntil(Predicate done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!done()) {
      TEST_CHECK(std::chrono::steady_clock::now() < deadline);
      process::AsyncProcessManager::instance().pumpOnce(std::chrono::milliseconds(20));
      DeferredCall::drainWakeFd();
      for (auto& call : DeferredCall::takePending()) {
        call();
      }
    }
  }

  void onlyTheNewestAnswerArrives(const std::filesystem::path& folder) {
    // Answers at once for the look part, and only after it is killed for any other.
    const auto helper = folder / "helper";
    std::ofstream(helper) << "#!/bin/sh\n"
                             "case \"$*\" in\n"
                             "*'--parts look '*) echo '{\"ok\":true,\"data\":{\"parts\":{},\"left_out\":[],"
                             "\"commands\":[],\"images\":0,\"bytes\":1}}' ;;\n"
                             "keep*) echo '{\"ok\":true,\"data\":{\"number\":1,\"steps\":[]}}' ;;\n"
                             "*) exec sleep 60 ;;\n"
                             "esac\n";
    std::filesystem::permissions(helper, std::filesystem::perms::owner_all);
    setup::Client client(helper.string());

    bool older = false;
    std::optional<setup::Result<setup::ExportPreview>> newer;
    client.previewExport({setup::Part::Desktop}, [&](auto) { older = true; });
    client.previewExport({setup::Part::Look}, [&](auto answer) { newer = std::move(answer); });
    pumpUntil([&] { return newer.has_value(); });
    TEST_CHECK(newer->has_value() && newer->value().bytes == 1 && !older);

    std::optional<setup::Result<setup::StepList>> first;
    std::optional<setup::Result<setup::StepList>> second;
    client.keep([&](auto answer) { first = std::move(answer); });
    client.keep([&](auto answer) { second = std::move(answer); });
    pumpUntil([&] { return first.has_value() && second.has_value(); });
    TEST_CHECK(first->has_value() && first->value().number == 1 && code(*second) == "busy" && !older);
  }

  void aMissingHelperIsAnError(const std::filesystem::path& folder) {
    setup::Client client((folder / "no-such-helper").string());
    std::optional<setup::Result<std::vector<setup::Entry>>> answer;
    client.list([&](auto list) { answer = std::move(list); });
    pumpUntil([&] { return answer.has_value(); });
    TEST_CHECK(code(*answer) == "missing");
  }

} // namespace

TEST_MAIN(setup_client) {
  listIsRead();
  ownFilesAreRead();
  exportPreviewIsRead();
  planIsRead();
  failuresAreErrors();
  folderAnswersAreRead();

  char pattern[] = "/tmp/setup-client-XXXXXX";
  TEST_CHECK(::mkdtemp(pattern) != nullptr);
  const std::filesystem::path folder = pattern;
  onlyTheNewestAnswerArrives(folder);
  aMissingHelperIsAnError(folder);
  std::filesystem::remove_all(folder);
  return 0;
}
