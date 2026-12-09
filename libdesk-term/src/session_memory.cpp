#include "session_memory.h"

#ifdef __APPLE__
#include <libproc.h>
#include <sys/resource.h>
#include <unistd.h>

#include <vector>
#else
#include <dirent.h>
#include <unistd.h>

#include <charconv>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#endif

namespace term {

#ifdef __APPLE__

std::optional<std::uint64_t> sessionMemory(pid_t session) {
  const int count = proc_listallpids(nullptr, 0);
  if (count <= 0) {
    return std::nullopt;
  }
  // Room for processes that start between the two calls.
  std::vector<pid_t> pids(static_cast<std::size_t>(count) + 64);
  const int listed = proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
  if (listed <= 0) {
    return std::nullopt;
  }
  std::uint64_t total = 0;
  bool found = false;
  for (int i = 0; i < listed && static_cast<std::size_t>(i) < pids.size(); ++i) {
    const pid_t pid = pids[static_cast<std::size_t>(i)];
    if (pid <= 0 || ::getsid(pid) != session) {
      continue;
    }
    rusage_info_v2 usage{};
    if (proc_pid_rusage(pid, RUSAGE_INFO_V2, reinterpret_cast<rusage_info_t*>(&usage)) == 0) {
      total += usage.ri_phys_footprint;
      found = true;
    }
  }
  return found ? std::optional<std::uint64_t>(total) : std::nullopt;
}

#else

namespace {

  // The session field of /proc/<pid>/stat; the name in parentheses may hold spaces and ')', so parse after the last.
  std::optional<pid_t> statSession(const std::string& dir) {
    std::ifstream file(dir + "/stat");
    std::string line;
    if (!std::getline(file, line)) {
      return std::nullopt;
    }
    const auto close = line.rfind(')');
    if (close == std::string::npos) {
      return std::nullopt;
    }
    // After the name: state ppid pgrp session.
    std::istringstream rest(line.substr(close + 1));
    std::string state;
    long ppid = 0;
    long pgrp = 0;
    long sid = 0;
    if (!(rest >> state >> ppid >> pgrp >> sid)) {
      return std::nullopt;
    }
    return static_cast<pid_t>(sid);
  }

  std::optional<std::uint64_t> kilobytesAfter(std::string_view line, std::string_view key) {
    if (!line.starts_with(key)) {
      return std::nullopt;
    }
    line.remove_prefix(key.size());
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
      line.remove_prefix(1);
    }
    std::uint64_t kb = 0;
    const auto [end, error] = std::from_chars(line.data(), line.data() + line.size(), kb);
    if (error != std::errc{} || end == line.data()) {
      return std::nullopt;
    }
    return kb * 1024U;
  }

  // PSS from smaps_rollup (Linux 4.14); else the resident set from statm.
  std::optional<std::uint64_t> processMemory(const std::string& dir) {
    if (std::ifstream rollup(dir + "/smaps_rollup"); rollup) {
      std::string line;
      while (std::getline(rollup, line)) {
        if (const auto bytes = kilobytesAfter(line, "Pss:")) {
          return bytes;
        }
      }
    }
    std::ifstream statm(dir + "/statm");
    std::uint64_t size = 0;
    std::uint64_t resident = 0;
    if (!(statm >> size >> resident)) {
      return std::nullopt;
    }
    const long page = ::sysconf(_SC_PAGESIZE);
    return resident * static_cast<std::uint64_t>(page > 0 ? page : 4096);
  }

} // namespace

std::optional<std::uint64_t> sessionMemory(pid_t session) {
  DIR* proc = ::opendir("/proc");
  if (proc == nullptr) {
    return std::nullopt;
  }
  std::uint64_t total = 0;
  bool found = false;
  while (const dirent* entry = ::readdir(proc)) {
    const std::string_view name(entry->d_name);
    if (name.empty() || name.find_first_not_of("0123456789") != std::string_view::npos) {
      continue;
    }
    const std::string dir = "/proc/" + std::string(name);
    if (statSession(dir) != session) {
      continue;
    }
    // A process that exits between the two reads drops out.
    if (const auto bytes = processMemory(dir)) {
      total += *bytes;
      found = true;
    }
  }
  ::closedir(proc);
  return found ? std::optional<std::uint64_t>(total) : std::nullopt;
}

#endif

} // namespace term
