#include "core/log.h"
#include "tests/test_main.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <print>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {

  constexpr std::size_t kMaxLogBytes = 1 * 1024 * 1024;
  constexpr std::size_t kMaxLogLineBytes = 8 * 1024;

  std::filesystem::path makeTempRoot(const char* label) {
    static int counter = 0;
    auto path = std::filesystem::temp_directory_path()
        / (std::string(label) + "-" + std::to_string(getpid()) + "-" + std::to_string(counter++));
    std::filesystem::remove_all(path);
    std::filesystem::create_directories(path);
    return path;
  }

  bool useCacheHome(const std::filesystem::path& path) { return setenv("XDG_CACHE_HOME", path.c_str(), 1) == 0; }

  std::string readFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }

  bool expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "log_test: {}", message);
    }
    return condition;
  }

  bool parsesLogLevels() {
    bool ok = true;
    ok = expect(parseLogLevel("debug") == LogLevel::Debug, "debug log level did not parse") && ok;
    ok = expect(parseLogLevel("info") == LogLevel::Info, "info log level did not parse") && ok;
    ok = expect(parseLogLevel("warn") == LogLevel::Warn, "warn log level did not parse") && ok;
    ok = expect(parseLogLevel("error") == LogLevel::Error, "error log level did not parse") && ok;
    ok = expect(!parseLogLevel("WRN").has_value(), "non-canonical log level was accepted") && ok;
    ok = expect(logLevelName(LogLevel::Warn) == "warn", "warn log level name was wrong") && ok;
    return ok;
  }

  bool readsLogLevelEnvironment() {
    setLogLevel(LogLevel::Info);
    bool ok = expect(setenv("ANDROMEDA_LOG_LEVEL", "warn", 1) == 0, "failed to set ANDROMEDA_LOG_LEVEL");
    initLogLevelFromEnvironment();
    ok = expect(currentLogLevel() == LogLevel::Warn, "environment log level was not applied") && ok;

    setLogLevel(LogLevel::Error);
    ok = expect(setenv("ANDROMEDA_LOG_LEVEL", "WRN", 1) == 0, "failed to set invalid ANDROMEDA_LOG_LEVEL") && ok;
    initLogLevelFromEnvironment();
    ok = expect(currentLogLevel() == LogLevel::Error, "invalid environment log level changed current level") && ok;
    unsetenv("ANDROMEDA_LOG_LEVEL");
    return ok;
  }

  bool writesCappedLogLines() {
    const auto cacheRoot = makeTempRoot("noctalia-log-cap");
    if (!expect(useCacheHome(cacheRoot), "failed to set XDG_CACHE_HOME")) {
      return false;
    }

    initLogFile("shell/noctalia.log");
    logWarn("{}", std::string(10'000, 'x'));
    flushLogs();

    const auto logPath = cacheRoot / "andromeda" / "shell" / "noctalia.log";
    std::error_code ec;
    const auto size = std::filesystem::file_size(logPath, ec);
    bool ok = expect(!ec, "failed to stat capped log file");
    ok = expect(size <= kMaxLogLineBytes, "capped log line exceeded 8 KiB") && ok;

    const std::string log = readFile(logPath);
    ok = expect(log.contains("truncated, original=10000 bytes"), "missing truncation marker") && ok;

    std::filesystem::remove_all(cacheRoot);
    return ok;
  }

  bool rotatesWhileRunning() {
    const auto cacheRoot = makeTempRoot("noctalia-log-rotate");
    if (!expect(useCacheHome(cacheRoot), "failed to set XDG_CACHE_HOME")) {
      return false;
    }

    const auto logDir = cacheRoot / "andromeda" / "shell";
    std::filesystem::create_directories(logDir);

    const auto logPath = logDir / "noctalia.log";
    const std::size_t initialSize = kMaxLogBytes - 8;
    {
      std::ofstream out(logPath, std::ios::binary);
      const std::string chunk(4096, 'a');
      std::size_t written = 0;
      while (written + chunk.size() <= initialSize) {
        out.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        written += chunk.size();
      }
      const std::string tail(initialSize - written, 'a');
      out.write(tail.data(), static_cast<std::streamsize>(tail.size()));
    }

    initLogFile("shell/noctalia.log");
    logWarn("rotate-now");
    flushLogs();

    const auto backupPath = logDir / "noctalia.log.1";
    std::error_code ec;
    const auto backupSize = std::filesystem::file_size(backupPath, ec);
    bool ok = expect(!ec, "missing rotated backup");
    ok = expect(backupSize == initialSize, "rotated backup size did not match original log") && ok;

    const std::string currentLog = readFile(logPath);
    ok = expect(currentLog.contains("rotate-now"), "new log did not receive post-rotation line") && ok;
    ok = expect(currentLog.size() <= kMaxLogLineBytes, "post-rotation log line exceeded 8 KiB") && ok;

    std::filesystem::remove_all(cacheRoot);
    return ok;
  }

  // A run of one message writes it once, then the count when a different message ends the run.
  bool collapsesRepeats() {
    const auto cacheRoot = makeTempRoot("noctalia-log-repeat");
    if (!expect(useCacheHome(cacheRoot), "failed to set XDG_CACHE_HOME")) {
      return false;
    }

    initLogFile("shell/noctalia.log");
    for (int i = 0; i < 5; ++i) {
      logWarn("same fault");
    }
    logWarn("other fault");
    flushLogs();

    const std::string log = readFile(cacheRoot / "andromeda" / "shell" / "noctalia.log");
    std::size_t copies = 0;
    for (std::size_t at = log.find("same fault"); at != std::string::npos; at = log.find("same fault", at + 1)) {
      ++copies;
    }
    bool ok = expect(copies == 1, "a repeated message was written more than once");
    ok = expect(log.contains("last message repeated 4 times"), "missing repeat count") && ok;
    ok = expect(log.find("repeated 4 times") < log.find("other fault"), "repeat count after the next message") && ok;

    std::filesystem::remove_all(cacheRoot);
    return ok;
  }

  // Waits up to 2 s for the log file to hold `text`, without flushLogs(): only the writer's own flush can put it there.
  bool appearsWithoutWaitingFlush(const std::filesystem::path& path, std::string_view text) {
    for (int i = 0; i < 200; ++i) {
      if (readFile(path).contains(text)) {
        return true;
      }
      usleep(10'000);
    }
    return false;
  }

  // Inside the startup window an info line reaches the file at once; a request flushes the lines queued before it, and
  // the writer flushes by itself within 500 ms.
  bool flushesWithoutWaiting() {
    const auto cacheRoot = makeTempRoot("noctalia-log-flush");
    if (!expect(useCacheHome(cacheRoot), "failed to set XDG_CACHE_HOME")) {
      return false;
    }
    const auto logPath = cacheRoot / "andromeda" / "shell" / "noctalia.log";

    // Each part opens the file again: a line within 500 ms of the open is one the writer keeps buffered.
    initLogFile("shell/noctalia.log");
    logInfo("line before sleep");
    requestLogFlush();
    bool ok = expect(appearsWithoutWaitingFlush(logPath, "line before sleep"), "requestLogFlush left a line buffered");

    initLogFile("shell/noctalia.log");
    flushLogFileEachLineFor(std::chrono::hours(1));
    logInfo("startup line");
    ok = expect(appearsWithoutWaitingFlush(logPath, "startup line"), "a startup-window line stayed buffered") && ok;
    flushLogFileEachLineFor(std::chrono::seconds(0));

    // The last line before a quiet time, or before a freeze, has none after it to push it out.
    initLogFile("shell/noctalia.log");
    logInfo("last line of a quiet time");
    ok = expect(appearsWithoutWaitingFlush(logPath, "last line of a quiet time"), "the last line stayed buffered") && ok;

    flushLogs();
    std::filesystem::remove_all(cacheRoot);
    return ok;
  }

  // A tag stands for the user's own words, the same one for the same words.
  bool hidesPrivateWords() {
    const std::string line = std::format("{} files for \"{}\"", 3, Private{"tax return"});
    bool ok = expect(!line.contains("tax") && line.starts_with("3 files for \"<") && line.ends_with(", 10 bytes>\""), line.c_str());
    ok = expect(std::format("{}", Private{"tax return"}) == std::format("{}", Private{"tax return"}), "one text, two tags") && ok;
    ok = expect(std::format("{}", Private{"tax return"}) != std::format("{}", Private{"tax report"}), "two texts, one tag") && ok;
    ok = expect(std::format("{} {}", Private{"4"}, Private{"Taxes"}).starts_with("4 <"), "a workspace number has a tag") && ok;
    return expect(std::format("{}", Private{""}).empty(), "an empty text has a tag") && ok;
  }

  std::string line(auto&&... args) { return detail::logLine("{}", args...); }

  // A line needs no Private for a path or an address, in the argument itself or inside an error text.
  bool hidesFilesAndAddresses() {
    bool ok = true;
    const auto hides = [&ok](std::string_view text, std::string_view start, std::string_view end) {
      const std::string shown = line(text);
      const bool clean = !shown.contains("Tax") && !shown.contains("anna") && shown.starts_with(start) && shown.ends_with(end);
      ok = expect(clean, std::format("\"{}\" reads \"{}\"", text, shown).c_str()) && ok;
    };
    hides("/home/anna/Documents/Tax 2026.pdf", "~/<", " bytes>.pdf");
    hides("~/Tax 2026", "~/<", " bytes>");
    hides("/home/bob/Tax.txt", "/<", " bytes>.txt");
    hides("/run/media/anna/USB/Tax.ods", "/run/media/<", " bytes>.ods");
    hides("/tmp/mozilla_anna0/Tax.pdf", "/tmp/<", " bytes>.pdf");
    hides("/home/anna/.local/share/Trash/files/Tax.pdf", "~/<", " bytes>.pdf");
    hides("/var/home/anna/Tax.pdf", "/<", " bytes>.pdf");
    hides("/run/user/1000/gvfs/smb-share:server=anna/Tax.pdf", "/<", " bytes>.pdf");
    hides("file:///home/anna/Tax%202026.pdf", "file://~/<", " bytes>.pdf");
    hides("https://drive.example/anna/Tax?key=1", "https:<", " bytes>");
    hides("mailto:anna@example.com", "mailto:<", " bytes>");
    // The error after a path stays, also when the name holds a colon or a quote.
    hides("cannot open /home/anna/Tax: 2026.pdf: No such file or directory", "cannot open ~/<", ">.pdf: No such file or directory");
    hides("Error opening file \u201c/home/anna/Tax.pdf\u201d: Permission denied", "Error opening file \u201c~/<", ">.pdf\u201d: Permission denied");
    hides("filesystem error: cannot rename: Is a directory [/home/anna/Tax's] [/home/anna/b]", "filesystem error: cannot rename: Is a directory [~/<", ">]");
    hides("first /home/anna/Tax\nsecond line", "first ~/<", ">\nsecond line");
    hides("[json.exception.parse_error.101] parse error at line 1: invalid literal; last read: '\"summary\":\"Tax's'",
          "[json.exception.parse_error.101] parse error at line 1: invalid literal; last read: '<", " bytes>'");
    ok = expect(std::format("{}", PrivateQuotes{"Connection 'Tax's Wi-Fi' is not available"}).starts_with("Connection '<"), "a quoted name shows") && ok;
    const auto keeps = [&ok](std::string_view text, std::string_view expected) {
      ok = expect(line(text) == expected, std::format("\"{}\" reads \"{}\"", text, line(text)).c_str()) && ok;
    };
    keeps("/usr/share/andromeda/assets: ok", "/usr/share/andromeda/assets: ok");
    keeps("/home/anna/.config/andromeda/andromeda.toml:12: bad key", "~/.config/andromeda/andromeda.toml:12: bad key");
    keeps("/org/bluez/hci0/dev_00", "/org/bluez/hci0/dev_00");
    keeps("/run/user/1000/andromeda.sock", "/run/user/1000/andromeda.sock");
    keeps("/dev/dri/card0 3/4 a / b data: 5 C: and/or", "/dev/dri/card0 3/4 a / b data: 5 C: and/or");
    // `andromeda debug` cleans lines that are clean already.
    for (const std::string_view text : {"open '/home/anna/Tax a.pdf' (try 2)", "/run/media/anna/USB/Tax.ods", "/home/bob/Tax",
                                        "get https://drive.example/Tax now", "file:///home/anna/Tax.pdf", "mailto:anna@example.com",
                                        "bad; last read: '\"Tax'"}) {
      const std::string once = withoutPrivatePaths(text);
      ok = expect(withoutPrivatePaths(once) == once, std::format("cleaned twice, \"{}\" reads \"{}\"", once, withoutPrivatePaths(once)).c_str()) && ok;
    }
    // The output of a program can come as one long line: the time grows with its length, not with its square.
    std::string output;
    while (output.size() < 400'000) {
      output += "a /usr/x <3f9a, 14 bytes> [b] ";
    }
    const auto started = std::chrono::steady_clock::now();
    ok = expect(withoutPrivatePaths(output) == output, "a long line changed") && ok;
    ok = expect(std::chrono::steady_clock::now() - started < std::chrono::seconds(2), "a long line takes too long to clean") && ok;
    ok = expect(detail::logLine("{:>6}|{:<4}|{}", "a/b", std::string("x:"), 7) == "   a/b|x:  |7", "a text argument lost its format") && ok;
    return ok;
  }

} // namespace

TEST_MAIN(log) {
  // The tests that read titles in logs set it.
  unsetenv("ANDROMEDA_LOG_PRIVATE");
  setenv("HOME", "/home/anna", 1);
  setLogLevel(LogLevel::Error);

  bool ok = true;
  ok = parsesLogLevels() && ok;
  ok = hidesPrivateWords() && ok;
  ok = hidesFilesAndAddresses() && ok;
  ok = readsLogLevelEnvironment() && ok;
  ok = writesCappedLogLines() && ok;
  ok = rotatesWhileRunning() && ok;
  ok = collapsesRepeats() && ok;
  ok = flushesWithoutWaiting() && ok;
  return ok ? 0 : 1;
}
