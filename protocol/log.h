#pragma once

#include <chrono>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

enum class LogLevel { Debug, Info, Warn, Error };

// A user's own words in a log line: typed text, titles, network names. Logs go into reports, so the line shows a tag and
// a length in their place, "<3f9a, 11 bytes>": the same words have the same tag for as long as the process runs.
// ANDROMEDA_LOG_PRIVATE=1 shows the words, for tests. Paths and addresses need no Private: every text argument passes
// withoutPrivatePaths. tools/core-check.py asks for Private on the names it knows.
struct Private {
  std::string_view text;
};

// Someone else's error text that quotes such words: "Connection '<3f9a, 9 bytes>' is not available". From the first quote
// to the last, since a name can hold a quote too.
struct PrivateQuotes {
  std::string_view text;
};

// `text` with the user's own files and every address behind a tag: "~/<3f9a, 14 bytes>.pdf", "https:<51c0, 32 bytes>".
// System paths, the settings and state folders (the home folder shows as "~") and D-Bus paths stay readable, and so
// does the system's error text after a path. What a JSON error quotes from the file goes too.
[[nodiscard]] std::string withoutPrivatePaths(std::string_view text);

namespace detail {
  void logMessage(LogLevel level, const char* section, std::string_view msg);
  [[nodiscard]] std::string privateText(std::string_view text);
  [[nodiscard]] std::string privateQuotes(std::string_view text);

  // A text argument as a line shows it.
  struct LogText {
    explicit LogText(std::string_view value) : text(value) {
      if (value.find('/') != std::string_view::npos || value.find(':') != std::string_view::npos) {
        clean = withoutPrivatePaths(value);
      }
    }
    std::string_view text;
    std::optional<std::string> clean;
  };

  template <typename T> decltype(auto) logArg(T& value) {
    if constexpr (std::is_convertible_v<T&, std::string_view>) {
      return LogText(value);
    } else {
      return (value);
    }
  }

  // Not a template: std::vformat costs every file that calls it a tenth of its compile time.
  [[nodiscard]] std::string formatLine(std::string_view format, std::format_args args);

  // `format` was checked against `args` where the line is written.
  template <typename... Args> std::string logLine(std::string_view format, Args&&... args) {
    return [&](const auto&... shown) { return formatLine(format, std::make_format_args(shown...)); }(logArg(args)...);
  }
} // namespace detail

template <> struct std::formatter<detail::LogText> : std::formatter<std::string_view> {
  auto format(const detail::LogText& value, std::format_context& context) const {
    return std::formatter<std::string_view>::format(value.clean ? *value.clean : value.text, context);
  }
};

template <> struct std::formatter<Private> : std::formatter<std::string_view> {
  auto format(const Private& value, std::format_context& context) const {
    return std::formatter<std::string_view>::format(detail::privateText(value.text), context);
  }
};

template <> struct std::formatter<PrivateQuotes> : std::formatter<std::string_view> {
  auto format(const PrivateQuotes& value, std::format_context& context) const {
    return std::formatter<std::string_view>::format(detail::privateQuotes(value.text), context);
  }
};

template <typename... Args> void logDebug(std::format_string<Args...> fmt, Args&&... args) {
  detail::logMessage(LogLevel::Debug, nullptr, detail::logLine(fmt.get(), args...));
}

template <typename... Args> void logInfo(std::format_string<Args...> fmt, Args&&... args) {
  detail::logMessage(LogLevel::Info, nullptr, detail::logLine(fmt.get(), args...));
}

template <typename... Args> void logWarn(std::format_string<Args...> fmt, Args&&... args) {
  detail::logMessage(LogLevel::Warn, nullptr, detail::logLine(fmt.get(), args...));
}

template <typename... Args> void logError(std::format_string<Args...> fmt, Args&&... args) {
  detail::logMessage(LogLevel::Error, nullptr, detail::logLine(fmt.get(), args...));
}

class Logger {
public:
  explicit constexpr Logger(const char* section) : m_section(section) {}

  template <typename... Args> void debug(std::format_string<Args...> fmt, Args&&... args) const {
    detail::logMessage(LogLevel::Debug, m_section, detail::logLine(fmt.get(), args...));
  }

  template <typename... Args> void info(std::format_string<Args...> fmt, Args&&... args) const {
    detail::logMessage(LogLevel::Info, m_section, detail::logLine(fmt.get(), args...));
  }

  template <typename... Args> void warn(std::format_string<Args...> fmt, Args&&... args) const {
    detail::logMessage(LogLevel::Warn, m_section, detail::logLine(fmt.get(), args...));
  }

  template <typename... Args> void error(std::format_string<Args...> fmt, Args&&... args) const {
    detail::logMessage(LogLevel::Error, m_section, detail::logLine(fmt.get(), args...));
  }

private:
  const char* m_section;
};

[[nodiscard]] std::string_view logLevelName(LogLevel level);
[[nodiscard]] std::optional<LogLevel> parseLogLevel(std::string_view value);
// The console (journal) threshold; the log file takes every level.
[[nodiscard]] LogLevel currentLogLevel();
void setLogLevel(LogLevel level);
// Reads ANDROMEDA_LOG_LEVEL: debug, info, warn or error.
void initLogLevelFromEnvironment();

// Redirect: fd 1/2 that point at a TTY (greetd wires them to /dev/tty1) go to andromeda-stderr.log in the same
// directory (or /dev/null), since synchronous VT writes on a main thread can turn a per-frame error into a livelock.
// Libraries that write to stderr themselves (glibc asserts, mesa, dbus) and spawned children inherit them.
enum class TtyStdio { Keep, Redirect };
// Opens (or rotates) $XDG_CACHE_HOME/andromeda/<name>, e.g. "shell/noctalia.log".
// The writer flushes a line within 500 ms and forces it to disk within 10 s, 1 s after a warning or an error.
void initLogFile(std::string_view name, TtyStdio stdio = TtyStdio::Keep);
// Blocks until every queued line is written and the file flushed. Tests and shutdown only, never a frame path.
void flushLogs();
// Does not wait: the writer flushes the file once the lines queued before this call are written. For a moment after
// which the process may not run again to flush its buffer, such as a system sleep that may not resume.
void requestLogFlush();
// As requestLogFlush, and the writer then forces the file to disk: flushed lines alone are lost when the machine is
// powered off within the kernel's writeback delay (about 30 s). For the end of a sleep, where a freeze ends that way.
void requestLogSync();
// For `window` from now, every file line is flushed as it is written, so a crash in that time keeps the lines that
// came before it (a buffered line is lost with the process, or cut where the buffer filled). For startup.
void flushLogFileEachLineFor(std::chrono::steady_clock::duration window);
// Writes the queued lines, ends the writer thread and writes later lines in place on the calling thread. For a
// process that must hold no other thread, such as a zygote before it forks.
void stopLogWriter();
void setConsoleLogging(bool enabled);

// Replaces the console and log-file output when set (the greeter logs to syslog and its own file).
using LogSink = void (*)(LogLevel level, const char* section, std::string_view message);
void setLogSink(LogSink sink);

// Defined by each binary's platform layer (andromeda-ui core/sys, the compositor's core/log_wlr.cpp).
namespace log_platform {
  // Runs first on the writer thread: name it, give it the crash handler's stack.
  void writerThreadStarted();
  void breadcrumb(char level, const char* section, std::string_view message) noexcept;
} // namespace log_platform
