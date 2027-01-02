#include "shell/settings/android_model.h"

#include "app_catalog/desktop_entry.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/process/process.h"
#include "dbus/link/link_service.h"
#include "i18n/i18n.h"
#include "protocols/xdg_dirs.h"
#include "system/cgroup_stats.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <mutex>
#include <ranges>
#include <system_error>
#include <thread>
#include <utility>

namespace fs = std::filesystem;

namespace {
  constexpr const char* kRunner = "droiduin";
  constexpr auto kRefreshInterval = std::chrono::seconds(4);
  constexpr auto kUseInterval = std::chrono::seconds(2);
  constexpr auto kAnswerTime = std::chrono::minutes(2);
  constexpr std::string_view kGoogleAccount = "com.google"; // and com.google.work

  constexpr Logger kLog("android");

  std::string words(const char* key) { return i18n::tr(std::string("settings.android.") + key); }

  // What went wrong, for a person; the runner's own words go to the log.
  std::string failure(std::string_view command) {
    return words(
        command == "install"         ? "install-failed"
            : command == "inspect"   ? "file-failed"
            : command == "component" ? "part-failed"
                                     : "failed"
    );
  }
} // namespace

AndroidModel::AndroidModel(
    std::function<void()> changed, std::function<bool()> visible, std::function<LinkService*()> link, SessionBus* bus
)
    : m_changed(std::move(changed)), m_visible(std::move(visible)), m_link(std::move(link)),
      m_phoneApps(bus, "android", [this] { m_changed(); }) {}

bool AndroidModel::available() { return process::commandExists(kRunner); }

const std::string* AndroidModel::error(const std::string& about) const {
  const auto it = m_errors.find(about);
  return it == m_errors.end() ? nullptr : &it->second;
}

void AndroidModel::run(std::vector<std::string> args, std::function<void(Answer)> done) {
  std::string failed = failure(args.front());
  args.insert(args.begin(), kRunner);
  BlockingPool::instance().run<Answer>(
      m_alive,
      [args = std::move(args), failed = std::move(failed)] {
        const auto result = process::runSync(args);
        // `doctor` leaves with 1 when it found something, and says what all the same.
        const bool found = args[1] == "doctor" && !result.out.empty();
        if (result || found) {
          return Answer{.ok = true, .text = result.out};
        }
        kLog.warn("{} failed: {}", args[1], android::reason(result.err));
        return Answer{.ok = false, .text = failed};
      },
      std::move(done)
  );
}

void AndroidModel::show() {
  if (!m_timer.active()) {
    refresh();
    m_timer.startRepeating(kRefreshInterval, [this] {
      if (!m_visible()) {
        m_timer.stop();
        return;
      }
      refresh();
    });
    onPhonesChanged();
  }
}

void AndroidModel::refresh() {
  if (m_refresh != Refresh::Idle) {
    m_refresh = Refresh::Stale;
    return;
  }
  m_refresh = Refresh::Running;
  run({"settings"}, [this, reading = std::exchange(m_toRead, {})](Answer answer) {
    const bool again = m_refresh == Refresh::Stale;
    m_refresh = Refresh::Idle;
    auto runner = answer.ok ? android::parseRunner(answer.text) : std::nullopt;
    const State state = runner ? State::Ready : State::Failed;
    const bool changed = state != m_state || (runner && *runner != m_runner);
    m_state = state;
    if (runner) {
      m_runner = std::move(*runner);
      if (!m_updated && m_runner.hasPart("web")) {
        m_updated = true;
        run({"component", "update"}, [](const Answer&) {});
      }
    } else {
      m_errors[""] = answer.text;
    }
    bool ended = false;
    for (const Wish& wish : reading) {
      ended = m_choices.at(wish.choice).end(wish.ticket) || ended;
    }
    showChoices();
    // An app's icon comes with its desktop entry, which the desktop can see a moment after the runner lists the app.
    const auto entries = desktopEntriesVersion();
    if (std::exchange(m_entries, entries) != entries || changed || ended) {
      m_changed();
    }
    if (m_watchAccounts) {
      readAccounts();
    }
    if (again) {
      refresh();
    }
  });
}

void AndroidModel::showChoices() {
  m_shown = m_runner;
  for (const auto& [choice, wish] : m_choices) {
    if (const auto value = wish.wanted()) {
      android::choose(m_shown, choice.first, choice.second, *value);
    }
  }
}

void AndroidModel::act(
    const std::string& about, std::vector<std::string> args, std::function<void()> done, std::optional<Wish> wish
) {
  ++m_busy[about];
  m_actions.push_back({.about = about, .args = std::move(args), .done = std::move(done), .wish = std::move(wish)});
  if (m_actions.size() == 1) {
    actNext();
  }
}

// One at a time, in the order they were asked for: two quick presses of a switch must not change places.
void AndroidModel::actNext() {
  run(m_actions.front().args, [this](const Answer& answer) {
    const Action action = std::move(m_actions.front());
    m_actions.pop_front();
    if (!m_actions.empty()) {
      actNext();
    }
    if (--m_busy[action.about] <= 0) {
      m_busy.erase(action.about);
    }
    if (answer.ok) {
      m_errors.erase(action.about);
      if (action.wish) {
        m_toRead.push_back(*action.wish);
      }
      if (action.done) {
        action.done();
      }
    } else {
      m_errors[action.about] = answer.text;
      if (action.wish && m_choices.at(action.wish->choice).end(action.wish->ticket)) {
        showChoices();
      }
    }
    m_changed();
    refresh();
  });
}

void AndroidModel::set(const std::string& package, const std::string& key, const std::string& value) {
  std::vector<std::string> args{"settings", "set"};
  if (!package.empty()) {
    args.insert(args.end(), {"--app", package});
  }
  args.insert(args.end(), {key, value});
  if (key == "keys_edit") { // opens the editor: there is no choice to show
    act(package, std::move(args));
    return;
  }
  const auto it = m_choices.try_emplace(Choice{package, key}).first;
  const auto ticket = it->second.request(value);
  // In place: the caller may hold the app it pressed on.
  android::choose(m_shown, package, key, value);
  act(package, std::move(args), {}, Wish{.choice = it->first, .ticket = ticket});
}

void AndroidModel::reset(const std::string& package) {
  std::vector<std::string> args{"settings", "reset"};
  if (!package.empty()) {
    args.insert(args.end(), {"--app", package});
  }
  for (auto& [choice, wish] : m_choices) {
    if (choice.first == package) {
      wish.reset();
    }
  }
  showChoices();
  act(package, std::move(args));
}

void AndroidModel::open(const std::string& package) { (void)process::runAsync({kRunner, "run", package}); }

void AndroidModel::stop(const std::string& package) { act(package, {"stop", package}); }

void AndroidModel::watchUse(bool on) {
  if (!on) {
    m_useTimer.stop();
    m_use.clear();
  } else if (!m_useTimer.active()) {
    m_useTimer.startRepeating(kUseInterval, [this] {
      if (!m_visible()) {
        watchUse(false);
        return;
      }
      readUse();
    });
    readUse();
  }
}

const AndroidModel::Use* AndroidModel::use(const std::string& package) const {
  const auto it = m_use.find(package);
  return it == m_use.end() ? nullptr : &it->second.use;
}

void AndroidModel::readUse() {
  std::map<std::string, std::string> cgroups;
  for (const auto& app : m_runner.apps) {
    if (app.running && !app.cgroup.empty()) {
      cgroups.emplace(app.package, app.cgroup);
    }
  }
  for (const auto& helper : m_runner.helpers) {
    if (!helper.cgroup.empty()) {
      cgroups.emplace(helper.package, helper.cgroup);
    }
  }
  if (m_readingUse || (cgroups.empty() && m_use.empty())) {
    return;
  }
  m_readingUse = true;
  BlockingPool::instance().run<std::map<std::string, Looked>>(
      m_alive,
      [cgroups = std::move(cgroups)] {
        std::map<std::string, Looked> now;
        for (const auto& [package, cgroup] : cgroups) {
          const CgroupSample sample = readCgroupSample("/sys/fs/cgroup", cgroup);
          if (sample.valid) {
            now[package] = {
                .cgroup = cgroup,
                .processorUsec = sample.cpuUsageUsec,
                .at = std::chrono::steady_clock::now(),
                .use = {.processor = std::nullopt, .memory = sample.memoryBytes},
            };
          }
        }
        return now;
      },
      [this](std::map<std::string, Looked> now) {
        m_readingUse = false;
        if (!m_useTimer.active()) {
          return;
        }
        const double processors = std::max(1U, std::thread::hardware_concurrency());
        for (auto& [package, looked] : now) {
          const auto before = m_use.find(package);
          if (before == m_use.end() || before->second.cgroup != looked.cgroup
              || looked.processorUsec < before->second.processorUsec) {
            continue;
          }
          const double passed = std::chrono::duration<double, std::micro>(looked.at - before->second.at).count();
          if (passed > 0.0) {
            looked.use.processor =
                static_cast<double>(looked.processorUsec - before->second.processorUsec) / passed / processors * 100.0;
          }
        }
        m_use = std::move(now);
        m_changed();
      }
  );
}

void AndroidModel::watchAccounts(bool on) {
  if (std::exchange(m_watchAccounts, on) != on && on) {
    readAccounts();
  }
}

void AndroidModel::readAccounts() {
  if (m_readingAccounts || !m_runner.hasPart("google")) {
    return;
  }
  m_readingAccounts = true;
  run({"accounts", "list"}, [this](const Answer& answer) {
    m_readingAccounts = false;
    if (!answer.ok) {
      return;
    }
    std::vector<Account> accounts;
    for (const auto part : std::views::split(answer.text, '\n')) {
      const std::string_view line(part);
      const auto tab = line.find('\t');
      if (tab != std::string_view::npos && line.starts_with(kGoogleAccount)) {
        accounts.push_back({.type = std::string(line.substr(0, tab)), .name = std::string(line.substr(tab + 1))});
      }
    }
    if (m_accounts != accounts) {
      m_accounts = std::move(accounts);
      m_changed();
    }
  });
}

void AndroidModel::addAccount() {
  (void)process::runAsync(
      {kRunner, "run", "com.google.android.gms", "--component", "org.microg.gms.auth.login.LoginActivity"}
  );
}

void AndroidModel::removeAccount(const Account& account) {
  act("google", {"accounts", "remove", account.type, account.name}, [this] { readAccounts(); });
}

void AndroidModel::setGoogle(const std::string& key, bool on) {
  const std::string choice = "google." + key;
  const std::string value = on ? "yes" : "no";
  const auto it = m_choices.try_emplace(Choice{"", choice}).first;
  const auto ticket = it->second.request(value);
  android::choose(m_shown, "", choice, value);
  act("google", {"microg", key, on ? "on" : "off"}, {}, Wish{.choice = it->first, .ticket = ticket});
}

void AndroidModel::remove(const std::string& package, bool keepFiles, std::function<void()> done) {
  std::vector<std::string> args{"uninstall"};
  if (keepFiles) {
    args.emplace_back("--keep-data");
  }
  args.push_back(package);
  act(package, std::move(args), std::move(done));
}

void AndroidModel::clearCache(const std::string& package) { act(package, {"clear-cache", package}); }

void AndroidModel::clearFiles(const std::string& package) { act(package, {"clear-data", package}); }

void AndroidModel::addPart(const std::string& key) {
  if (busy(key)) {
    return;
  }
  ++m_busy[key];
  m_errors.erase(key);
  m_changed();
  // Its steps come a line at a time; "downloading <bytes> <of>" is the long one.
  auto rest = std::make_shared<std::string>();
  const auto progress = [this, key, rest, alive = std::weak_ptr<void>(m_alive)](std::string_view chunk) {
    rest->append(chunk);
    std::optional<float> at;
    for (auto end = rest->find('\n'); end != std::string::npos; end = rest->find('\n')) {
      const std::string line = rest->substr(0, end);
      rest->erase(0, end + 1);
      unsigned long long bytes = 0;
      unsigned long long total = 0;
      at = std::sscanf(line.c_str(), "downloading %llu %llu", &bytes, &total) == 2 && total > 0
          ? static_cast<float>(static_cast<double>(bytes) / static_cast<double>(total))
          : -1.0F;
    }
    if (at) {
      DeferredCall::callLaterIfAlive(alive, [this, key, at = *at] {
        if (at < 0.0F) {
          m_partProgress.erase(key);
        } else {
          m_partProgress[key] = at;
        }
        m_changed();
      });
    }
  };
  const auto ended = [this, key, alive = std::weak_ptr<void>(m_alive)](const process::RunResult& result) {
    DeferredCall::callLaterIfAlive(alive, [this, key, ok = bool(result), why = android::reason(result.err)] {
      m_busy.erase(key);
      m_partProgress.erase(key);
      if (!ok) {
        m_errors[key] = why;
      }
      m_changed();
      refresh();
    });
  };
  if (!process::runAsync({kRunner, "component", "add", key}, {.stdOut = progress, .stdErr = {}, .onExit = ended})) {
    m_busy.erase(key);
    m_errors[key] = words("failed");
  }
}

void AndroidModel::dropPart(const std::string& key) { act(key, {"component", "drop", key}); }

std::optional<float> AndroidModel::partProgress(const std::string& key) const {
  const auto it = m_partProgress.find(key);
  return it == m_partProgress.end() ? std::nullopt : std::optional(it->second);
}

void AndroidModel::inspect(fs::path file, std::function<void(std::optional<android::Inspected>)> done) {
  run({"inspect", file.string()}, [this, done = std::move(done)](const Answer& answer) {
    if (answer.ok) {
      if (m_errors.erase("") != 0) {
        m_changed();
      }
      done(android::parseInspected(answer.text));
      return;
    }
    m_errors[""] = answer.text;
    m_changed();
    done(std::nullopt);
  });
}

void AndroidModel::install(std::vector<fs::path> files, const android::Inspected& app) {
  std::vector<std::string> args{"install"};
  if (app.unsignedFile) {
    args.emplace_back("--as-unsigned");
  }
  if (app.otherSigner) {
    args.emplace_back("--replace-signers");
  }
  std::ranges::transform(files, std::back_inserter(args), [](const fs::path& file) { return file.string(); });
  act("", std::move(args));
}

void AndroidModel::findProblems(bool fix) {
  if (busy("doctor")) {
    return;
  }
  ++m_busy["doctor"];
  std::vector<std::string> args{"doctor", "--json"};
  if (fix) {
    args.insert(args.begin() + 1, "--fix");
  }
  run(std::move(args), [this](const Answer& answer) {
    m_busy.erase("doctor");
    m_problems = android::parseDoctor(answer.text).value_or(std::vector<android::Problem>{});
    m_changed();
  });
}

// The phone.

void AndroidModel::onPhonesChanged() {
  const LinkService* link = m_link();
  m_phoneApps.setDevices(link != nullptr && link->available() ? link->devices() : std::vector<LinkDevice>{});
}

void AndroidModel::showPhone() {
  if (LinkService* link = m_link(); link != nullptr && phone()) {
    link->mirror(phone()->id);
  }
}

void AndroidModel::bring(const std::string& package) {
  m_errors.erase(package);
  m_phoneApps.bring(package, [this, package](PhoneApps::Failure failure) {
    if (failure != PhoneApps::Failure::None) {
      m_errors[package] = words(
          failure == PhoneApps::Failure::Copy       ? "copy-failed"
              : failure == PhoneApps::Failure::Room ? "no-room"
                                                    : "install-failed"
      );
    }
    refresh();
  });
}
