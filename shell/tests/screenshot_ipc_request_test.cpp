#include "capture/screenshot_service.h"
#include "cli/schema_msg.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

  using Options = ScreenshotService::OutputOptions;
  namespace msg = noctalia::cli::msg;

  Options baseOptions() {
    Options options;
    options.annotate = false;
    options.copyToClipboard = true;
    return options;
  }

  auto parse(
      const noctalia::cli::Command& command, std::string_view args,
      std::optional<std::string_view> callerCwd = std::nullopt
  ) {
    return parseScreenshotIpcRequest(command, args, baseOptions(), callerCwd);
  }

  void checkNoArgsKeepsConfig() {
    for (const noctalia::cli::Command* command :
         {&msg::screenshotRegion, &msg::screenshotFullscreen, &msg::screenshotWindow, &msg::screenshotAnnotate,
          &msg::annotate}) {
      const auto request = parse(*command, "");
      TEST_CHECK(request.has_value());
      TEST_CHECK(request->options == baseOptions());
      TEST_CHECK(request->target.empty());
    }
  }

  void checkBooleanOverrides() {
    const auto request = parse(msg::screenshotRegion, "--annotate --no-copy-to-clipboard --show-cursor");
    TEST_CHECK(request.has_value());
    Options expected = baseOptions();
    expected.annotate = true;
    expected.copyToClipboard = false;
    expected.showCursor = true;
    TEST_CHECK(request->options == expected);

    const auto disabled = parseScreenshotIpcRequest(msg::screenshotRegion, "--no-show-cursor", expected, std::nullopt);
    TEST_CHECK(disabled.has_value());
    expected.showCursor = false;
    TEST_CHECK(disabled->options == expected);

    const auto noSuffix =
        parseScreenshotIpcRequest(msg::screenshotRegion, "--no-append-mode-suffix", expected, std::nullopt);
    TEST_CHECK(noSuffix.has_value());
    expected.appendModeSuffix = false;
    TEST_CHECK(noSuffix->options == expected);

    const auto retired = parse(msg::screenshotAnnotate, "--no-close-on-copy --close-on-save --copy-on-close");
    TEST_CHECK(retired.has_value());
    TEST_CHECK(retired->options == baseOptions());
  }

  void checkErrors() {
    const auto conflict = parse(msg::screenshotRegion, "--annotate --no-annotate");
    TEST_CHECK(!conflict.has_value());
    TEST_CHECK(conflict.error() == "error: --annotate and --no-annotate cannot be combined\n");

    const auto unknown = parse(msg::screenshotRegion, "--bogus");
    TEST_CHECK(!unknown.has_value());
    TEST_CHECK(unknown.error().starts_with("error: unknown argument: --bogus"));

    const auto extra = parse(msg::screenshotRegion, "extra");
    TEST_CHECK(!extra.has_value());
    TEST_CHECK(extra.error() == "error: unexpected argument: extra\n");

    const auto unterminated = parse(msg::screenshotRegion, "'open");
    TEST_CHECK(!unterminated.has_value());
    TEST_CHECK(unterminated.error() == "error: unterminated quote in arguments\n");
  }

  void checkValues() {
    const auto pipe = parse(msg::screenshotRegion, "--pipe-command 'satty -f -' --pipe-to-command");
    TEST_CHECK(pipe.has_value());
    TEST_CHECK(pipe->options.pipeCommand == "satty -f -");
    TEST_CHECK(pipe->options.pipeToCommand);

    const auto directory = parse(msg::screenshotRegion, "--directory shots", "/tmp/a");
    TEST_CHECK(directory.has_value());
    TEST_CHECK(directory->options.directory == "/tmp/a/shots");
  }

  void checkTargets() {
    const auto description = parse(msg::screenshotFullscreen, "--show-cursor Dell U2720Q");
    TEST_CHECK(description.has_value());
    TEST_CHECK(description->target == "Dell U2720Q");
    TEST_CHECK(description->options.showCursor);

    const auto connector = parse(msg::screenshotFullscreen, "DP-2");
    TEST_CHECK(connector.has_value());
    TEST_CHECK(connector->target == "DP-2");

    const auto path = parse(msg::annotate, "~/My Pictures/x.png");
    TEST_CHECK(path.has_value());
    TEST_CHECK(path->target == "~/My Pictures/x.png");
  }

  // The command runs as argv: quotes group words, and nothing reaches a shell.
  void checkPipeArgv() {
    using V = std::vector<std::string>;
    TEST_CHECK(screenshotPipeArgv("satty -f -") == (V{"satty", "-f", "-"}));
    TEST_CHECK(
        screenshotPipeArgv(R"(swappy -o "$HOME/a b.png"; rm -rf x)")
        == (V{"swappy", "-o", "$HOME/a b.png;", "rm", "-rf", "x"})
    );
    TEST_CHECK(screenshotPipeArgv("").empty());
    TEST_CHECK(screenshotPipeArgv("satty 'unbalanced").empty());
  }

} // namespace

TEST_MAIN(screenshot_ipc_request) {
  checkPipeArgv();
  checkNoArgsKeepsConfig();
  checkBooleanOverrides();
  checkErrors();
  checkValues();
  checkTargets();
  return EXIT_SUCCESS;
}
