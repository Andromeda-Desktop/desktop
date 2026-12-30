#include "log.h"
#include "os.h"
#include "xdg_dirs.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <format>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <functional>
#include <mutex>
#include <random>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

  LogLevel gMinLevel = LogLevel::Info;
  FILE* gLogFile = nullptr;
  // gLogMutex: the level, console switch and repeat state (callers). gFileMutex: the log file (writer thread, init).
  // Callers never take gFileMutex, so a writer blocked in I/O cannot block them.
  std::mutex gLogMutex;
  std::mutex gFileMutex;
  std::atomic<bool> gFileEnabled{false};
  std::atomic<LogSink> gLogSink{nullptr};
  std::string gLogPath;
  std::string gBackupLogPath;
  std::uintmax_t gLogSizeBytes = 0;
  std::size_t gBufferedFileLogLines = 0;
  std::chrono::steady_clock::time_point gLastFileFlushAt = std::chrono::steady_clock::now();
  // When the lines not yet forced to disk must be; unset when there are none. Under gFileMutex.
  std::optional<std::chrono::steady_clock::time_point> gSyncAt;
  bool gRegisteredExitFlush = false;
  bool gConsoleEnabled = true;

  constexpr std::size_t kMaxLogBytes = 1 * 1024 * 1024; // 1 MB
  constexpr std::size_t kMaxLogLineBytes = 8 * 1024;    // 8 KiB
  constexpr std::size_t kBufferedFileLogFlushLines = 64;
  constexpr auto kBufferedFileLogFlushInterval = std::chrono::milliseconds(500);
  // Flushed lines alone survive the process, not the machine: the kernel writes them back up to 30 s later. The writer
  // forces them to disk this long after the first one that is not there yet, and sooner after a warning or an error,
  // so a freeze that ends with the power button keeps what led to it. An idle process writes nothing.
  constexpr auto kSyncInterval = std::chrono::seconds(10);
  constexpr auto kUrgentSyncInterval = std::chrono::seconds(1);
  constexpr const char* kLogLevelEnv = "ANDROMEDA_LOG_LEVEL";

  // A run of one message collapses into a count, reported when the run ends; one copy passes per window, so a
  // persistent fault stays visible. A per-frame failure can log thousands of lines a second.
  constexpr auto kRepeatWindow = std::chrono::seconds(1);
  std::string gLastMessage;
  const char* gLastSection = nullptr;
  LogLevel gLastLevel = LogLevel::Debug;
  std::size_t gSuppressedRepeats = 0;
  std::chrono::steady_clock::time_point gRepeatWindowStart{};

  // Every write runs on one writer thread: a write to the journal or the log file can block for seconds under disk
  // writeback throttling or a busy journald, and on the main thread that froze the UI. Callers only queue lines;
  // past this budget they drop them and the writer reports the count.
  constexpr std::size_t kMaxQueuedBytes = 4 * 1024 * 1024;

  struct QueuedLine {
    std::string console;
    std::string file;
    bool flush = false;
    // Forced to disk within kUrgentSyncInterval.
    bool urgent = false;
    // Only on a request without a line: flush, then force the file to disk.
    bool sync = false;
  };

  std::mutex gQueueMutex;
  std::condition_variable gQueueReady;
  std::condition_variable gQueueDrained;
  bool gWriterBusy = false;
  // Until this time every file line is flushed as it is written (flushLogFileEachLineFor).
  std::atomic<std::chrono::steady_clock::rep> gFlushEachLineUntil{0};
  std::deque<QueuedLine> gQueue;
  std::size_t gQueuedBytes = 0;
  std::size_t gDroppedLines = 0;
  std::size_t gSkippedConsoleLines = 0;
  bool gWriterStop = false;
  bool gWriterRunning = false;
  // Set by the exit join: later lines (static destructors, other threads) are written in place.
  bool gWriterShutDown = false;
  // A forked child has no writer thread; it writes in place.
  bool gInForkedChild = false;
  std::thread gWriter;

  struct CappedLogMessage {
    std::string storage;
    std::string_view original;
    bool capped = false;

    [[nodiscard]] std::string_view text() const noexcept { return capped ? std::string_view(storage) : original; }
  };

  const char* levelTagAnsi(LogLevel level) {
    switch (level) {
    case LogLevel::Debug:
      return "\033[36mDBG\033[0m";
    case LogLevel::Info:
      return "\033[32mINF\033[0m";
    case LogLevel::Warn:
      return "\033[33mWRN\033[0m";
    case LogLevel::Error:
      return "\033[31mERR\033[0m";
    }
    return "???";
  }

  const char* levelTagPlain(LogLevel level) {
    switch (level) {
    case LogLevel::Debug:
      return "DBG";
    case LogLevel::Info:
      return "INF";
    case LogLevel::Warn:
      return "WRN";
    case LogLevel::Error:
      return "ERR";
    }
    return "???";
  }

  std::size_t utf8PrefixBoundary(std::string_view text, std::size_t maxBytes) {
    if (maxBytes >= text.size()) {
      return text.size();
    }

    std::size_t end = maxBytes;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U) {
      --end;
    }
    return end;
  }

  std::string truncationSuffix(std::size_t originalBytes) {
    return std::string(" ... [truncated, original=") + std::to_string(originalBytes) + " bytes]";
  }

  CappedLogMessage capMessageForLine(std::string_view msg, std::size_t prefixBytes) {
    CappedLogMessage result;
    result.original = msg;

    if (prefixBytes + 1 >= kMaxLogLineBytes) {
      result.capped = true;
      return result;
    }

    const std::size_t maxMessageBytes = kMaxLogLineBytes - prefixBytes - 1;
    if (msg.size() <= maxMessageBytes) {
      return result;
    }

    result.capped = true;

    std::string suffix = truncationSuffix(msg.size());
    if (suffix.size() > maxMessageBytes) {
      constexpr std::string_view kShortSuffix = " ... [truncated]";
      result.storage = std::string(kShortSuffix.substr(0, std::min(kShortSuffix.size(), maxMessageBytes)));
      return result;
    }

    const std::size_t bodyBytes = utf8PrefixBoundary(msg, maxMessageBytes - suffix.size());
    result.storage.reserve(bodyBytes + suffix.size());
    result.storage.append(msg.substr(0, bodyBytes));
    result.storage.append(suffix);
    return result;
  }

  std::size_t formattedPrefixLength(int length, std::size_t bufferSize) {
    if (length <= 0 || bufferSize == 0) {
      return 0;
    }
    return std::min(static_cast<std::size_t>(length), bufferSize - 1);
  }

  // The sd-daemon level prefix when stderr is the journal stream ($JOURNAL_STREAM is its "dev:inode"), so journald
  // stores the line's real priority instead of 6.
  const char* journalLevelPrefix(LogLevel level) {
    static const bool toJournal = andromeda::os::stderrIsJournal();
    if (!toJournal) {
      return "";
    }
    switch (level) {
    case LogLevel::Debug:
      return "<7>";
    case LogLevel::Info:
      return "<6>";
    case LogLevel::Warn:
      return "<4>";
    case LogLevel::Error:
      return "<3>";
    }
    return "";
  }

  std::string consolePrefix(const std::tm& tm, const std::timespec& ts, LogLevel level, const char* section) {
    char buffer[96];
    const int length = std::snprintf(
        buffer, sizeof(buffer), "%02d:%02d:%02d.%03ld [%s]", tm.tm_hour, tm.tm_min, tm.tm_sec, ts.tv_nsec / 1'000'000,
        levelTagAnsi(level)
    );

    std::string prefix(buffer, formattedPrefixLength(length, sizeof(buffer)));
    if (section != nullptr && section[0] != '\0') {
      prefix += " [\033[34m";
      prefix += section;
      prefix += "\033[0m]";
    }
    prefix += ' ';
    return prefix;
  }

  std::string filePrefix(const std::tm& tm, const std::timespec& ts, LogLevel level, const char* section) {
    char buffer[128];
    const int length = std::snprintf(
        buffer, sizeof(buffer), "%04d-%02d-%02d %02d:%02d:%02d.%03ld [%s]", tm.tm_year + 1900, tm.tm_mon + 1,
        tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, ts.tv_nsec / 1'000'000, levelTagPlain(level)
    );

    std::string prefix(buffer, formattedPrefixLength(length, sizeof(buffer)));
    if (section != nullptr && section[0] != '\0') {
      prefix += " [";
      prefix += section;
      prefix += ']';
    }
    prefix += ' ';
    return prefix;
  }

  void writeRaw(FILE* stream, const std::string& line) {
    if (stream != nullptr && !line.empty()) {
      std::fwrite(line.data(), 1, line.size(), stream);
    }
  }

  void flushLogFileUnlocked() {
    if (gLogFile == nullptr) {
      return;
    }
    std::fflush(gLogFile);
    gBufferedFileLogLines = 0;
    gLastFileFlushAt = std::chrono::steady_clock::now();
  }

  void syncLogFileUnlocked() {
    gSyncAt.reset();
    if (gLogFile != nullptr) {
      andromeda::os::syncToDisk(gLogFile);
    }
  }

  void closeLogFileUnlocked() {
    if (gLogFile == nullptr) {
      return;
    }

    std::fflush(gLogFile);
    std::fclose(gLogFile);
    gLogFile = nullptr;
    gSyncAt.reset();
  }

  std::uintmax_t currentLogFileSizeUnlocked() {
    if (gLogPath.empty()) {
      return 0;
    }

    std::error_code ec;
    const auto size = std::filesystem::file_size(gLogPath, ec);
    return ec ? 0 : size;
  }

  void openLogFileUnlocked() {
    if (gLogPath.empty()) {
      return;
    }

    gLogFile = andromeda::os::openAppend(gLogPath);
    gLogSizeBytes = gLogFile == nullptr ? 0 : currentLogFileSizeUnlocked();
    gBufferedFileLogLines = 0;
    gLastFileFlushAt = std::chrono::steady_clock::now();
  }

  void rotateLogFileUnlocked() {
    if (gSyncAt) {
      flushLogFileUnlocked();
      syncLogFileUnlocked();
    }
    closeLogFileUnlocked();

    if (gLogPath.empty() || gBackupLogPath.empty()) {
      return;
    }

    std::error_code ec;
    std::filesystem::remove(gBackupLogPath, ec);
    ec.clear();
    std::filesystem::rename(gLogPath, gBackupLogPath, ec);
    openLogFileUnlocked();
  }

  // The console is the journal stream or a pipe: when it is full, skip the line rather than wait, so the log file
  // (written first) keeps going. A child shares stderr's file description, so it cannot be set O_NONBLOCK.
  void writeConsole(const std::string& line) {
    if (line.empty()) {
      return;
    }
    if (!andromeda::os::stderrWritable()) {
      ++gSkippedConsoleLines;
      return;
    }
    if (gSkippedConsoleLines > 0) {
      const std::string note = std::format("[log] {} console lines skipped: stderr was full\n", gSkippedConsoleLines);
      gSkippedConsoleLines = 0;
      andromeda::os::writeStderr(note);
    }
    andromeda::os::writeStderr(line);
  }

  // Runs on the writer thread, or in place in a forked child.
  void writeQueuedLine(const QueuedLine& line) {
    // A request without a line (requestLogFlush, requestLogSync): the lines queued before it are written by now.
    if (line.file.empty() && line.console.empty()) {
      if (line.flush || line.sync) {
        std::scoped_lock lock(gFileMutex);
        flushLogFileUnlocked();
        if (line.sync) {
          syncLogFileUnlocked();
        }
      }
      return;
    }
    if (!line.file.empty()) {
      std::scoped_lock lock(gFileMutex);
      if (gLogFile != nullptr) {
        if (gLogSizeBytes > 0 && gLogSizeBytes + line.file.size() > kMaxLogBytes) {
          rotateLogFileUnlocked();
        }
        writeRaw(gLogFile, line.file);
        const auto syncAt = std::chrono::steady_clock::now() + (line.urgent ? kUrgentSyncInterval : kSyncInterval);
        gSyncAt = gSyncAt ? std::min(*gSyncAt, syncAt) : syncAt;
        gLogSizeBytes += line.file.size();
        if (line.flush) {
          flushLogFileUnlocked();
        } else {
          ++gBufferedFileLogLines;
          if (gBufferedFileLogLines >= kBufferedFileLogFlushLines
              || std::chrono::steady_clock::now() - gLastFileFlushAt >= kBufferedFileLogFlushInterval) {
            flushLogFileUnlocked();
          }
        }
      }
    }
    writeConsole(line.console);
  }

  // Writes what is due to the kernel and to the disk. Returns when the next part is due; unset when nothing waits.
  std::optional<std::chrono::steady_clock::time_point> settleLogFile() {
    std::scoped_lock lock(gFileMutex);
    if (gLogFile == nullptr) {
      return std::nullopt;
    }
    const auto now = std::chrono::steady_clock::now();
    if (gBufferedFileLogLines > 0) {
      if (now < gLastFileFlushAt + kBufferedFileLogFlushInterval) {
        return gLastFileFlushAt + kBufferedFileLogFlushInterval;
      }
      flushLogFileUnlocked();
    }
    if (gSyncAt && now >= *gSyncAt) {
      syncLogFileUnlocked();
    }
    return gSyncAt;
  }

  void writerMain() {
    log_platform::writerThreadStarted();
    std::unique_lock lock(gQueueMutex);
    while (true) {
      const auto ready = [] { return gWriterStop || !gQueue.empty(); };
      while (!ready()) {
        lock.unlock();
        const auto due = settleLogFile();
        lock.lock();
        if (due) {
          gQueueReady.wait_until(lock, *due, ready);
        } else {
          gQueueReady.wait(lock, ready);
        }
      }
      if (gQueue.empty()) {
        return;
      }
      QueuedLine line = std::move(gQueue.front());
      gQueue.pop_front();
      gQueuedBytes -= line.console.size() + line.file.size();
      const std::size_t dropped = std::exchange(gDroppedLines, 0);
      gWriterBusy = true;
      lock.unlock();
      if (dropped > 0) {
        const std::string note = std::format("[log] {} lines dropped: the log writer fell behind\n", dropped);
        writeQueuedLine({.console = note, .file = note, .flush = true});
      }
      writeQueuedLine(line);
      // Also here: a queue that never empties must not put the disk off.
      settleLogFile();
      lock.lock();
      gWriterBusy = false;
      if (gQueue.empty()) {
        gQueueDrained.notify_all();
      }
    }
  }

  void stopWriter() {
    {
      std::scoped_lock lock(gQueueMutex);
      if (!gWriterRunning) {
        return;
      }
      gWriterStop = true;
    }
    gQueueReady.notify_one();
    gWriter.join();
    std::scoped_lock lock(gQueueMutex);
    gWriterRunning = false;
    gWriterStop = false;
    gWriterShutDown = true;
  }

  void queueLine(QueuedLine line) {
    if (gInForkedChild) {
      writeQueuedLine(line);
      return;
    }
    std::unique_lock lock(gQueueMutex);
    if (gWriterShutDown) {
      lock.unlock();
      writeQueuedLine(line);
      return;
    }
    if (!gWriterRunning) {
      // The first line can come before main blocks SIGINT/SIGTERM for its signalfd; a writer that inherits them
      // unblocked would take the signal's default action and kill the process.
      gWriter = andromeda::os::startThreadSignalsBlocked(writerMain);
      gWriterRunning = true;
      // Joins before static destruction: a joinable std::thread destructor terminates the process.
      static const bool registered = std::atexit(stopWriter) == 0;
      (void)registered;
    }
    const std::size_t bytes = line.console.size() + line.file.size();
    if (gQueuedBytes + bytes > kMaxQueuedBytes) {
      ++gDroppedLines;
      return;
    }
    gQueuedBytes += bytes;
    gQueue.push_back(std::move(line));
    gQueueReady.notify_one();
  }

  void flushLogFileAtExit() {
    stopWriter();
    std::scoped_lock lock(gFileMutex);
    flushLogFileUnlocked();
  }

  // gFileMutex is not taken: the writer holds it during disk I/O, and fork() must not wait for that. The child may
  // inherit it locked, so it never touches the file: it logs to the console only.
  void prepareFork() {
    gLogMutex.lock();
    gQueueMutex.lock();
  }

  void afterForkParent() {
    gQueueMutex.unlock();
    gLogMutex.unlock();
  }

  void afterForkChild() {
    gQueueMutex.unlock();
    gLogMutex.unlock();
    gInForkedChild = true;
    gFileEnabled.store(false, std::memory_order_relaxed);
  }

  [[maybe_unused]] const bool gForkHandlers = (andromeda::os::atFork(prepareFork, afterForkParent, afterForkChild), true);

  void emit(LogLevel level, const char* section, std::string_view msg, const std::tm& tm, const std::timespec& ts,
            LogLevel minLevel, bool console) {
    log_platform::breadcrumb("DIWE"[static_cast<int>(level)], section, msg);
    if (LogSink sink = gLogSink.load(std::memory_order_acquire); sink != nullptr) {
      if (level >= minLevel) {
        sink(level, section, msg);
      }
      return;
    }
    QueuedLine line;
    // Console: respects the level, ANSI colours, time only
    if (console && level >= minLevel) {
      const std::string prefix = consolePrefix(tm, ts, level, section);
      const CappedLogMessage capped = capMessageForLine(msg, prefix.size());
      line.console = journalLevelPrefix(level);
      line.console += prefix;
      line.console += capped.text();
      line.console += '\n';
    }
    // File: every level, no ANSI, full date
    if (gFileEnabled.load(std::memory_order_acquire)) {
      const std::string prefix = filePrefix(tm, ts, level, section);
      const CappedLogMessage capped = capMessageForLine(msg, prefix.size());
      line.file = prefix;
      line.file += capped.text();
      line.file += '\n';
      line.urgent = level >= LogLevel::Warn;
      line.flush = line.urgent
          || std::chrono::steady_clock::now().time_since_epoch().count()
              < gFlushEachLineUntil.load(std::memory_order_relaxed);
    }
    if (!line.console.empty() || !line.file.empty()) {
      queueLine(std::move(line));
    }
  }

} // namespace

std::string_view logLevelName(LogLevel level) {
  switch (level) {
  case LogLevel::Debug:
    return "debug";
  case LogLevel::Info:
    return "info";
  case LogLevel::Warn:
    return "warn";
  case LogLevel::Error:
    return "error";
  }
  return "unknown";
}

std::optional<LogLevel> parseLogLevel(std::string_view value) {
  if (value == "debug") {
    return LogLevel::Debug;
  }
  if (value == "info") {
    return LogLevel::Info;
  }
  if (value == "warn") {
    return LogLevel::Warn;
  }
  if (value == "error") {
    return LogLevel::Error;
  }
  return std::nullopt;
}

void initLogFile(std::string_view name, TtyStdio stdio) {
  const std::string cacheHome = xdg::cacheHome();
  std::filesystem::path logPath;
  if (!cacheHome.empty()) {
    logPath = std::filesystem::path(cacheHome) / "andromeda" / name;
  }
  std::error_code ec;
  if (!logPath.empty()) {
    std::filesystem::create_directories(logPath.parent_path(), ec);
  }
  const bool haveDir = !logPath.empty() && !ec;
  if (stdio == TtyStdio::Redirect) {
    andromeda::os::redirectStdioIfTty(haveDir ? logPath.parent_path() : std::filesystem::path());
  }
  if (!haveDir) {
    return;
  }
  const std::string backupPath = logPath.string() + ".1";

  std::scoped_lock lock(gFileMutex);
  closeLogFileUnlocked();
  gLogPath = logPath.string();
  gBackupLogPath = backupPath;

  const auto size = std::filesystem::file_size(gLogPath, ec);
  if (!ec && size > kMaxLogBytes) {
    rotateLogFileUnlocked();
  } else {
    openLogFileUnlocked();
  }

  if (gLogFile != nullptr && !gRegisteredExitFlush) {
    (void)std::atexit(flushLogFileAtExit);
    gRegisteredExitFlush = true;
  }
  gFileEnabled.store(gLogFile != nullptr, std::memory_order_release);
}

void stopLogWriter() { stopWriter(); }

void requestLogFlush() {
  // A forked child never touches the file (afterForkChild); without a file there is nothing to flush.
  if (gInForkedChild || !gFileEnabled.load(std::memory_order_acquire)) {
    return;
  }
  QueuedLine request;
  request.flush = true;
  queueLine(std::move(request));
}

void requestLogSync() {
  if (gInForkedChild || !gFileEnabled.load(std::memory_order_acquire)) {
    return;
  }
  QueuedLine request;
  request.sync = true;
  queueLine(std::move(request));
}

void flushLogFileEachLineFor(std::chrono::steady_clock::duration window) {
  gFlushEachLineUntil.store(
      (std::chrono::steady_clock::now() + window).time_since_epoch().count(), std::memory_order_relaxed
  );
}

void flushLogs() {
  {
    std::unique_lock lock(gQueueMutex);
    gQueueDrained.wait(lock, [] { return !gWriterRunning || (gQueue.empty() && !gWriterBusy); });
  }
  std::scoped_lock lock(gFileMutex);
  flushLogFileUnlocked();
}

namespace {

  bool showsPrivate() {
    static const bool shown = [] {
      const char* value = std::getenv("ANDROMEDA_LOG_PRIVATE");
      return value != nullptr && std::string_view(value) == "1";
    }();
    return shown;
  }

  // The first folder of an absolute path: "/usr/lib/x" -> "usr".
  std::string_view topFolder(std::string_view path) { return path.substr(1, path.find('/', 1) - 1); }

  // Whether the root folder holds `name`. A D-Bus path ("/org/bluez/hci0") starts with one that it does not.
  bool isRootFolder(std::string_view name) {
    static const std::vector<std::string> folders = [] {
      std::vector<std::string> found{"home", "media", "mnt", "root", "srv", "tmp"};
      std::error_code error;
      for (std::filesystem::directory_iterator it("/", error), end; !error && it != end; it.increment(error)) {
        found.push_back(it->path().filename().string());
      }
      return found;
    }();
    return std::ranges::find(folders, name) != folders.end();
  }

  const std::string& homeFolder() {
    static const std::string home = [] {
      const char* value = std::getenv("HOME");
      std::string folder = value != nullptr ? value : "";
      while (folder.ends_with('/')) {
        folder.pop_back();
      }
      return folder;
    }();
    return home;
  }

  // Where a path can hold a user's own words: `shown` is what its start may read as.
  struct PathKind {
    bool isPrivate = false;
    std::string_view shown;
    std::size_t length = 0; // of the start that `shown` replaces
  };

  PathKind pathKind(std::string_view path) {
    const auto under = [path](std::string_view folder) {
      return path.starts_with(folder) && (path.size() == folder.size() || path[folder.size()] == '/');
    };
    const std::string& home = homeFolder();
    const bool tilde = under("~");
    if (tilde || (!home.empty() && under(home))) {
      const std::size_t length = tilde ? 1 : home.size();
      const std::string_view rest = path.substr(std::min(path.size(), length + 1));
      // The settings, state and cache folders start with a dot. The trash holds the user's own files.
      const bool own = !rest.empty() && (rest[0] != '.' || rest.starts_with(".local/share/Trash/"));
      return {own, "~", length};
    }
    for (const std::string_view folder : {"/run/media", "/media", "/mnt", "/tmp"}) {
      if (under(folder)) {
        return {path.size() > folder.size() + 1, folder, folder.size()};
      }
    }
    if (under("/run/user")) {
      const std::size_t inside = path.find('/', 10);
      const std::string_view rest = inside == std::string_view::npos ? "" : path.substr(inside + 1);
      return {rest.starts_with("gvfs/") || rest.starts_with("doc/"), "", 0};
    }
    constexpr std::array<std::string_view, 19> kSystem{"bin",  "boot", "dev", "efi", "etc", "gnu", "lib",
                                                       "lib32", "lib64", "nix", "opt", "ostree", "proc", "run",
                                                       "sbin", "snap", "sys", "usr", "var"};
    const std::string_view top = topFolder(path);
    const bool userVar = under("/var/home") || under("/var/mnt") || under("/var/tmp") || under("/var/roothome");
    return {userVar || (std::ranges::find(kSystem, top) == kSystem.end() && isRootFolder(top)), "", 0};
  }

  // ".pdf" of a path, or nothing when what follows its last dot is no extension.
  std::string_view extensionOf(std::string_view path) {
    const std::size_t dot = path.find_last_of("./");
    if (dot == std::string_view::npos || path[dot] == '/' || dot == 0 || path[dot - 1] == '/') {
      return {};
    }
    const std::string_view extension = path.substr(dot);
    const bool plain = std::ranges::all_of(extension.substr(1), [](unsigned char c) { return std::isalnum(c) != 0; });
    return plain && extension.size() >= 2 && extension.size() <= 6 ? extension : std::string_view{};
  }

  // The system's own error text at the end of `text`, ": No such file or directory", or nothing.
  std::string_view errorTail(std::string_view text) {
    static const std::vector<std::string> messages = [] {
      std::vector<std::string> found;
      for (int error = 1; error < 134; ++error) {
        found.push_back(std::generic_category().message(error));
      }
      return found;
    }();
    const std::size_t colon = text.rfind(": ");
    if (colon == std::string_view::npos || std::ranges::find(messages, text.substr(colon + 2)) == messages.end()) {
      return {};
    }
    return text.substr(colon);
  }

  struct Quote {
    std::string_view open;
    std::string_view close;
  };
  constexpr std::array<Quote, 9> kQuotes{{
      {"\"", "\""}, {"'", "'"}, {"`", "'"}, {"[", "]"}, {"(", ")"}, {"<", ">"}, {"\u201c", "\u201d"}, {"\u2018", "\u2019"}, {"\u00ab", "\u00bb"},
  }};

  // Where the path that starts at `at` ends. A file name can hold spaces, quotes and colons, so an unquoted path takes
  // the rest of its line but the system's error, and a quoted one goes to the line's last closing quote.
  std::size_t pathEnd(std::string_view text, std::size_t at) {
    text = text.substr(0, text.find('\n', at));
    for (const Quote& quote : kQuotes) {
      if (at >= quote.open.size() && text.substr(at - quote.open.size(), quote.open.size()) == quote.open) {
        if (const std::size_t close = text.rfind(quote.close); close != std::string_view::npos && close > at) {
          return close;
        }
      }
    }
    return text.size() - errorTail(text.substr(at)).size();
  }

  // The length of a scheme with its colon at `at` ("https:", "mailto:"), or 0.
  std::size_t schemeLength(std::string_view text, std::size_t at) {
    std::size_t end = at;
    while (end < text.size() && (std::isalnum(static_cast<unsigned char>(text[end])) != 0 || text[end] == '+' || text[end] == '-' || text[end] == '.')) {
      ++end;
    }
    if (end == at || end >= text.size() || text[end] != ':' || std::isalpha(static_cast<unsigned char>(text[at])) == 0) {
      return 0;
    }
    const std::string_view scheme = text.substr(at, end - at);
    const bool plain = scheme == "mailto" || scheme == "tel" || scheme == "sms" || scheme == "data";
    const std::string_view rest = text.substr(end + 1);
    return rest.starts_with("//") || (plain && !rest.empty() && rest[0] != ' ') ? end + 1 - at : 0;
  }

  // The length of the tag at the start of `text` that stands for hidden words, "<3f9a, 14 bytes>", or 0. A line that
  // another process or an earlier call cleaned keeps its tags, so the same name still reads the same.
  std::size_t tagLength(std::string_view text) {
    constexpr std::string_view kEnd = " bytes>";
    // Asked at each byte of a line, so it reads no further than the longest tag.
    text = text.substr(0, 7 + 20 + kEnd.size());
    if (!text.starts_with('<')) {
      return 0;
    }
    const std::size_t end = text.find(kEnd);
    if (end == std::string_view::npos || end < 8 || text.substr(5, 2) != ", "
        || text.substr(1, 4).find_first_not_of("0123456789abcdef") != std::string_view::npos
        || text.substr(7, end - 7).find_first_not_of("0123456789") != std::string_view::npos) {
      return 0;
    }
    return end + kEnd.size();
  }

} // namespace

std::string withoutPrivatePaths(std::string_view text) {
  std::string out;
  if (showsPrivate()) {
    out = text;
    return out;
  }
  // The JSON parser's error ends with what it read of the file: "last read: '{\"summary\":\"Tax'".
  constexpr std::string_view kLastRead = "last read: '";
  if (const std::size_t read = text.find(kLastRead); read != std::string_view::npos) {
    const std::size_t from = read + kLastRead.size();
    const std::size_t to = std::max(text.rfind('\''), from);
    const std::string_view quoted = text.substr(from, to - from);
    const bool hidden = !quoted.empty() && tagLength(quoted) == quoted.size();
    return withoutPrivatePaths(text.substr(0, read)) + std::string(kLastRead)
        + (hidden ? std::string(quoted) : detail::privateText(quoted)) + std::string(text.substr(to));
  }
  out.reserve(text.size());
  const auto startsWord = [text](std::size_t at) {
    return at == 0
        || (std::isalnum(static_cast<unsigned char>(text[at - 1])) == 0
            && !std::string_view("/.~_-%").contains(text[at - 1])
            && !(text[at - 1] == ':' && text.substr(at).starts_with("//")));
  };
  for (std::size_t at = 0; at < text.size();) {
    if (const std::size_t tag = tagLength(text.substr(at)); tag > 0) {
      out += text.substr(at, tag);
      at += tag;
      continue;
    }
    if (!startsWord(at)) {
      out += text[at++];
      continue;
    }
    if (const std::size_t scheme = schemeLength(text, at); scheme > 0) {
      // An address holds no space.
      std::size_t end = std::min(text.find_first_of(" \t\n\"<>", at), text.size());
      const std::string_view address = text.substr(at, end - at);
      const std::string_view name = address.substr(0, scheme);
      const std::string_view rest = address.substr(scheme);
      if (tagLength(text.substr(end)) > 0) {
        out += address;
        at = end;
        continue;
      }
      if (name == "file:" && rest.starts_with("///")) {
        const PathKind kind = pathKind(rest.substr(2));
        out += "file://";
        out += kind.shown;
        const std::string_view path = rest.substr(2 + kind.length);
        out += kind.isPrivate ? "/" + detail::privateText(path) + std::string(extensionOf(path)) : std::string(path);
      } else {
        out += name;
        out += detail::privateText(rest);
      }
      at = end;
      continue;
    }
    const bool tilde = text.substr(at).starts_with("~/");
    if (!tilde && (text[at] != '/' || at + 1 >= text.size() || std::string_view("/ \t\n").contains(text[at + 1]))) {
      out += text[at++];
      continue;
    }
    const std::string_view rest = text.substr(at);
    // The kind depends on the start alone, so it does not matter where the path ends.
    const PathKind kind = pathKind(rest);
    out += kind.shown;
    const std::size_t inside = std::min(rest.size(), kind.length + 1);
    if (!kind.isPrivate || tagLength(rest.substr(inside)) > 0) {
      at += std::max<std::size_t>(kind.length, 1);
      if (kind.length == 0) {
        out += '/';
      }
      continue;
    }
    const std::size_t end = pathEnd(text, at);
    const std::string_view path = text.substr(at + kind.length, end - at - kind.length);
    out += "/" + detail::privateText(path) + std::string(extensionOf(path));
    at = end;
  }
  return out;
}

namespace detail {

  std::string privateText(std::string_view text) {
    // One or two digits say nothing about a user: the number of a workspace, which can also have a name.
    const bool number = text.size() <= 2 && text.find_first_not_of("0123456789") == std::string_view::npos;
    if (showsPrivate() || number) {
      return std::string(text);
    }
    // Its own for each process, so a tag cannot be looked up in a list of common words.
    static const std::size_t salt = std::random_device{}();
    const std::size_t hash = std::hash<std::string>{}(std::format("{}/{}", salt, text));
    return std::format("<{:04x}, {} bytes>", (hash ^ (hash >> 16)) & 0xFFFF, text.size());
  }

  std::string privateQuotes(std::string_view text) {
    std::string clean = withoutPrivatePaths(text);
    for (const std::string_view quote : {"'", "\""}) {
      const std::size_t first = clean.find(quote);
      const std::size_t last = clean.rfind(quote);
      if (first != std::string::npos && last > first + 1) {
        clean.replace(first + 1, last - first - 1, privateText(std::string_view(clean).substr(first + 1, last - first - 1)));
      }
    }
    return clean;
  }

  std::string formatLine(std::string_view format, std::format_args args) { return std::vformat(format, args); }

  void logMessage(LogLevel level, const char* section, std::string_view msg) {
    std::timespec ts{};
    std::timespec_get(&ts, TIME_UTC);
    const std::tm tm = andromeda::os::localTime(ts.tv_sec);

    struct Repeats {
      LogLevel level;
      const char* section;
      std::size_t count;
    };
    std::optional<Repeats> repeats;
    LogLevel minLevel = LogLevel::Info;
    bool console = true;
    {
      std::scoped_lock lock(gLogMutex);
      minLevel = gMinLevel;
      console = gConsoleEnabled;
      const auto now = std::chrono::steady_clock::now();
      const bool same = msg == gLastMessage && section == gLastSection && level == gLastLevel;
      if (same && now - gRepeatWindowStart < kRepeatWindow) {
        ++gSuppressedRepeats;
        return;
      }
      if (gSuppressedRepeats > 0) {
        repeats = Repeats{gLastLevel, gLastSection, std::exchange(gSuppressedRepeats, 0)};
      }
      if (!same) {
        gLastMessage.assign(msg);
        gLastSection = section;
        gLastLevel = level;
      }
      gRepeatWindowStart = now;
    }
    if (repeats) {
      emit(repeats->level, repeats->section, std::format("last message repeated {} times", repeats->count), tm, ts,
           minLevel, console);
    }
    emit(level, section, msg, tm, ts, minLevel, console);
  }

} // namespace detail

void setLogSink(LogSink sink) { gLogSink.store(sink, std::memory_order_release); }

void setConsoleLogging(bool enabled) {
  std::scoped_lock lock(gLogMutex);
  gConsoleEnabled = enabled;
}

LogLevel currentLogLevel() {
  std::scoped_lock lock(gLogMutex);
  return gMinLevel;
}

void setLogLevel(LogLevel level) {
  std::scoped_lock lock(gLogMutex);
  gMinLevel = level;
}

void initLogLevelFromEnvironment() {
  const char* value = std::getenv(kLogLevelEnv);
  if (value == nullptr) {
    return;
  }

  const auto level = parseLogLevel(value);
  if (!level.has_value()) {
    logWarn("invalid {} '{}'; expected debug, info, warn, or error", kLogLevelEnv, value);
    return;
  }

  setLogLevel(*level);
  logInfo("log level set to {}", logLevelName(*level));
}
