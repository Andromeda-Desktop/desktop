#include "calculator/calculator_service.h"
#include "launcher/math_provider.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "tests/test_deferred.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <locale.h>
#include <optional>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {
  namespace fs = std::filesystem;

  void writeVariable(const fs::path& definitions, std::string_view value) {
    std::ofstream file(definitions / "variables.xml");
    file << "<?xml version=\"1.0\"?>\n<QALCULATE version=\"5.13.1\">\n  <variable>\n"
         << "    <names>r:andromedaprobe</names>\n    <value>" << value << "</value>\n  </variable>\n</QALCULATE>\n";
  }

  desk_calc::Result calculate(CalculatorService& service, desk_calc::Request request) {
    using namespace desk_calc;
    std::optional<Result> result;
    service.submit(Consumer::App, std::move(request), [&result](Result r) { result = std::move(r); });
    TEST_CHECK(runDeferredUntil([&result] { return result.has_value(); }));
    return std::move(*result);
  }
} // namespace

TEST_MAIN(math_provider) {
  using namespace desk_calc;
  const fs::path root = fs::temp_directory_path() / ("andromeda-math-provider-" + std::to_string(getpid()));
  const fs::path definitions = root / "definitions";
  const fs::path marker = root / "command-ran";
  fs::create_directories(root);
  setenv("QALCULATE_USER_DIR", root.c_str(), 1);

  DirectoryWatcher dirs;
  CalculatorService service(nullptr, &dirs, {});
  MathProvider provider(nullptr, service);
  unsigned callbacks = 0;
  provider.setResultsChangedCallback([&callbacks] { ++callbacks; });
  auto firstTitle = [&](std::string_view expression) {
    const unsigned before = callbacks;
    auto results = provider.queryPrefixed(expression);
    if (results.empty()) {
      TEST_CHECK(runDeferredUntil([&] { return callbacks > before; }));
      results = provider.queryPrefixed(expression);
    }
    return results.empty() ? std::string() : results.front().title;
  };

  // The first request and a replacement both return without waiting for evaluation.
  TEST_CHECK(provider.queryPrefixed("2^2^30").empty());
  TEST_CHECK(provider.queryPrefixed("2+3*4").empty());
  TEST_CHECK(runDeferredUntil([&] { return callbacks > 0; }));
  TEST_CHECK(provider.queryPrefixed("2+3*4").front().title == "= 14");
  TEST_CHECK(callbacks == 1);
  TEST_CHECK(calculate(service, {.expression = "2+2", .commit = true}).value == "4");

  auto reopen = [&] {
    dirs.processEvents();
    provider.onLauncherOpened();
  };
  auto blockedCommand = [&] {
    (void)firstTitle(R"(command("touch", ")" + marker.string() + R"("))");
    return !fs::exists(marker);
  };
  TEST_CHECK(blockedCommand());

  fs::create_directories(definitions);
  writeVariable(definitions, "240");
  reopen();
  TEST_CHECK(firstTitle("andromedaprobe*2") == "= 480");
  TEST_CHECK(provider.query("andromedaprobe").empty());
  TEST_CHECK(firstTitle("andromedaprobe") == "= 240");
  TEST_CHECK(blockedCommand());

  writeVariable(definitions, "100");
  reopen();
  TEST_CHECK(firstTitle("andromedaprobe*2") == "= 200");

  fs::remove(definitions / "variables.xml");
  reopen();
  TEST_CHECK(firstTitle("andromedaprobe*2") != "= 200");
  TEST_CHECK(blockedCommand());

  // Words beside a number are a search, not units multiplied; names the calculator knows still count.
  for (const char* words : {"volume 40", "brightness 60%", "workspace 3", "report 2026", "area 51"}) {
    TEST_CHECK(firstTitle(words).empty());
  }
  TEST_CHECK(firstTitle("sqrt 16") == "= 4" && firstTitle("3(4+1)") == "= 15" && firstTitle("2 days to hours") == "= 48 h");
  TEST_CHECK(firstTitle("5 km to miles").contains("mi"));

  // The same session still handles a simple calculation after the deadline.
  const auto start = std::chrono::steady_clock::now();
  auto hard = calculate(service, {.expression = "factor(1267650600228229401496703205653*1267650600228229401496703206379)"});
  TEST_CHECK(hard.status == Status::Timeout);
  TEST_CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
  TEST_CHECK(firstTitle("2+2") == "= 4");

  const auto exact = calculate(service, {.expression = "1/0", .angle = Angle::Degrees, .commit = true});
  TEST_CHECK(exact.status == Status::Invalid);
  TEST_CHECK(calculate(service, {.expression = "sqrt(-1)", .angle = Angle::Degrees, .commit = true}).status == Status::Invalid);
  const auto bits = calculate(service, {.expression = "0xFF AND 0x0F", .angle = Angle::Degrees, .commit = true});
  TEST_CHECK(bits.status == Status::Success && bits.value == "15");
  TEST_CHECK(bits.bases == (std::vector<std::string>{"15", "F", "17", "1111"}));
  const auto wrap = calculate(service, {.expression = "255+1", .angle = Angle::Degrees, .wordSize = 8,
      .integerContext = true, .commit = true});
  TEST_CHECK(wrap.status == Status::Success && wrap.value == "0" && wrap.overflow);
  if (locale_t german = newlocale(LC_NUMERIC_MASK, "de_DE.utf8", nullptr)) {
    freelocale(german);
    const auto localized = calculate(service, {.expression = "1,5+1", .locale = "de_DE.utf8", .angle = Angle::Degrees,
        .commit = true});
    TEST_CHECK(localized.status == Status::Success && localized.value == "2.5" && localized.display == "2,5");
  }
  TEST_CHECK(calculate(service, {.expression = "1.5+1", .locale = "C", .angle = Angle::Degrees, .commit = true}).display == "2.5");

  if (locale_t english = newlocale(LC_NUMERIC_MASK, "en_US.utf8", nullptr)) {
    freelocale(english);
    const auto largest = calculate(service, {.expression = "max(3,5)", .locale = "en_US.utf8", .angle = Angle::Degrees, .commit = true});
    TEST_CHECK(largest.status == Status::Success && largest.value == "5");
    const auto divisor = calculate(service, {.expression = "gcd(12, 18)+max(1,2)", .locale = "en_US.utf8", .angle = Angle::Degrees,
        .commit = true});
    TEST_CHECK(divisor.status == Status::Success && divisor.value == "8");
    const auto grouped = calculate(service, {.expression = "1,000+1", .locale = "en_US.utf8", .angle = Angle::Degrees, .commit = true});
    TEST_CHECK(grouped.status == Status::Success && grouped.value == "1001");
  }

  // Operator words are the integer keypad's uppercase tokens; a function or a unit in lowercase stays a calculator word.
  const auto remainder = calculate(service, {.expression = "mod(10,3)", .angle = Angle::Degrees, .commit = true});
  TEST_CHECK(remainder.status == Status::Success && remainder.value == "1");
  const auto fractional = calculate(service, {.expression = "7.5 mod 2", .angle = Angle::Degrees, .commit = true});
  TEST_CHECK(fractional.status == Status::Success && fractional.value == "1.5");
  const auto integerRemainder = calculate(service, {.expression = "10 MOD 3", .angle = Angle::Degrees, .commit = true});
  TEST_CHECK(integerRemainder.status == Status::Success && integerRemainder.value == "1");

  // Unary minus binds looser than ^: -2^2 is -(2^2).
  const auto power = calculate(service, {.expression = "-2^2", .angle = Angle::Degrees, .wordSize = 8, .signedWord = true,
      .integerContext = true, .commit = true});
  TEST_CHECK(power.status == Status::Success && power.value == "-4");
  const auto notation = calculate(service, {.expression = "-2^2", .angle = Angle::Degrees, .commit = true});
  TEST_CHECK(notation.status == Status::Success && notation.value == "-4");

  // An expression that still waits for input is incomplete, not an error.
  for (const char* unfinished : {"2+", "sin(", "5 to", "3*(", "0x", "6 AND", "1<<"}) {
    for (const bool commit : {false, true}) {
      const auto pending = calculate(service, {.expression = unfinished, .angle = Angle::Degrees, .commit = commit});
      TEST_CHECK(pending.status == Status::Incomplete);
    }
  }

  // A launcher query reads as loading until its answer arrives, and then names the text it answered.
  const unsigned beforeAnswer = callbacks;
  TEST_CHECK(provider.queryPrefixed("7*6").empty());
  TEST_CHECK(provider.isLoading());
  TEST_CHECK(provider.answeredQuery() != std::optional<std::string>("7*6"));
  TEST_CHECK(runDeferredUntil([&] { return callbacks > beforeAnswer; }));
  TEST_CHECK(!provider.isLoading());
  TEST_CHECK(provider.answeredQuery() == std::optional<std::string>("7*6"));
  TEST_CHECK(provider.queryPrefixed("7*6").front().title == "= 42");

  std::error_code ec;
  fs::remove_all(root, ec);
  return 0;
}
