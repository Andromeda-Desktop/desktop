#pragma once

#include "core/requested.h"
#include "core/timer_manager.h"
#include "shell/settings/android_info.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class LinkService;

// Settings › Android apps data: the apps the runner (`droiduin`) has here with their choices, and those of the phone
// Link is connected to. The runner's commands run on the blocking pool; results arrive on the main loop.
class AndroidModel {
public:
  enum class State : std::uint8_t { Loading, Ready, Failed };

  // `visible` tells the refresh timer whether a page still shows it. `link` may give null.
  AndroidModel(std::function<void()> changed, std::function<bool()> visible, std::function<LinkService*()> link);
  ~AndroidModel();

  // Whether the runner is on this computer: without it the page does not exist.
  [[nodiscard]] static bool available();

  // A page calls this on each build.
  void show();

  [[nodiscard]] State state() const noexcept { return m_state; }
  // What the runner has, with the choices still on their way to it.
  [[nodiscard]] const android::Runner& runner() const noexcept { return m_shown; }
  // Why the last thing asked of an app, a part, or (empty) the page itself was not done.
  [[nodiscard]] const std::string* error(const std::string& about) const;
  [[nodiscard]] bool busy(const std::string& about) const { return m_busy.contains(about); }

  // Changes one choice of an app, or (empty package) for every app.
  void set(const std::string& package, const std::string& key, const std::string& value);
  void reset(const std::string& package);
  static void open(const std::string& package);
  void stop(const std::string& package);
  // What a running app takes; unset until two looks at it.
  struct Use {
    std::optional<double> processor; // percent of the whole processor
    std::uint64_t memory = 0;        // bytes
  };
  // Looks at what runs every two seconds from now until the page that shows it is gone.
  void watchUse(bool on);
  [[nodiscard]] const Use* use(const std::string& package) const;

  // The Google accounts apps here can use; unset until they are read, which each refresh does while `on`.
  struct Account {
    std::string type;
    std::string name;

    bool operator==(const Account&) const = default;
  };
  void watchAccounts(bool on);
  [[nodiscard]] const std::optional<std::vector<Account>>& accounts() const noexcept { return m_accounts; }
  // Opens Google's own sign-in.
  static void addAccount();
  void removeAccount(const Account& account);
  // One of the Google part's switches: "push" or "device-check".
  void setGoogle(const std::string& key, bool on);
  void remove(const std::string& package, bool keepFiles, std::function<void()> done);
  void clearCache(const std::string& package);
  void clearFiles(const std::string& package);

  // An extra part; the step it is at is shown while it is added ("" once done).
  void addPart(const std::string& key);
  void dropPart(const std::string& key);
  // 0 to 1 while it downloads; unset while it does anything else.
  [[nodiscard]] std::optional<float> partProgress(const std::string& key) const;

  // Reads an app file, then `done` gets what it is, or nothing where it can't be read (error("") says why).
  void inspect(std::filesystem::path file, std::function<void(std::optional<android::Inspected>)> done);
  void install(std::vector<std::filesystem::path> files, const android::Inspected& app);

  // What the runner finds wrong; unset while it looks.
  [[nodiscard]] const std::optional<std::vector<android::Problem>>& problems() const noexcept { return m_problems; }
  void findProblems(bool fix);

  // The connected phone and its apps.
  enum class Access : std::uint8_t {
    Loading,
    Off,    // the phone keeps its apps to itself
    Asked,  // the question stands on the phone
    Denied, // its user said no
    TooOld, // its Link does not know apps yet
    Failed,
    Ready,
  };
  struct Phone {
    std::string id;
    std::string name;
    Access access = Access::Loading;
    std::vector<android::PhoneApp> apps;
  };
  [[nodiscard]] const std::optional<Phone>& phone() const noexcept { return m_phone; }
  // Link's state changed: a phone came, went, or let us see more.
  void onPhonesChanged();
  void askPhone();
  // Copies an app from the phone and installs it.
  struct Bringing {
    std::uint64_t bytes = 0;
    std::uint64_t total = 0;
    bool installing = false;
  };
  void bring(const std::string& package);
  void stopBringing(const std::string& package);
  [[nodiscard]] const Bringing* bringing(const std::string& package) const;
  // Shows the phone in a window here.
  void showPhone();

private:
  struct Copy;
  // {exit code 0, what it printed or why not}
  struct Answer {
    bool ok = false;
    std::string text;
  };
  void run(std::vector<std::string> args, std::function<void(Answer)> done);
  using Choice = std::pair<std::string, std::string>; // package (empty: every app), key
  struct Wish {
    Choice choice;
    Requested<std::string>::Ticket ticket;
  };
  // Runs it as the thing being done `about`, notes a failure there, then reads everything again.
  void act(
      const std::string& about, std::vector<std::string> args, std::function<void()> done = {},
      std::optional<Wish> wish = std::nullopt
  );
  void actNext();
  void showChoices();
  void refresh();
  void readUse();
  void readAccounts();
  void readPhone();
  void readIndex(std::uint64_t offset, std::string text);
  void copyNext(const std::shared_ptr<Copy>& copy);
  void endCopy(const std::shared_ptr<Copy>& copy, std::string error);

  std::function<void()> m_changed;
  std::function<bool()> m_visible;
  std::function<LinkService*()> m_link;
  Timer m_timer;
  Timer m_useTimer;
  bool m_readingUse = false;
  struct Looked {
    std::string cgroup;
    std::uint64_t processorUsec = 0;
    std::chrono::steady_clock::time_point at;
    Use use;
  };
  std::map<std::string, Looked> m_use; // by package
  bool m_watchAccounts = false;
  bool m_readingAccounts = false;
  std::optional<std::vector<Account>> m_accounts;
  enum class Refresh : std::uint8_t { Idle, Running, Stale } m_refresh = Refresh::Idle;
  State m_state = State::Loading;
  bool m_updated = false; // looked for a newer web engine this session
  android::Runner m_runner;
  android::Runner m_shown; // m_runner with the open choices
  std::map<Choice, Requested<std::string>> m_choices;
  std::vector<Wish> m_toRead; // set; the next read shows what came of them
  std::uint64_t m_entries = 0; // the desktop entries at the last refresh
  std::map<std::string, std::string> m_errors;
  std::map<std::string, int> m_busy;
  struct Action {
    std::string about;
    std::vector<std::string> args;
    std::function<void()> done;
    std::optional<Wish> wish;
  };
  std::deque<Action> m_actions; // the first one runs
  std::map<std::string, float> m_partProgress;
  std::optional<std::vector<android::Problem>> m_problems;
  std::optional<Phone> m_phone;
  std::uint64_t m_phoneAsk = 0; // a reply to an earlier look at a phone is dropped
  std::map<std::string, std::shared_ptr<Copy>> m_copies;
  // Last member: expires first.
  std::shared_ptr<void> m_alive = std::make_shared<char>();
};
