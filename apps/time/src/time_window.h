#pragma once

#include "app/desk_app.h"
#include "core/files/directory_watcher.h"
#include "core/shown_timer.h"
#include "quick_event.h"
#include "time_data.h"
#include "time_pages.h"
#include "ui/signal.h"

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class Input;
class TimeSidebar;

// The Time app: one window over the shell's calendars and the user's cities.
class TimeWindow final : public DeskApp {
public:
  static constexpr const char* kAppId = "dev.andromeda.Time";

  TimeWindow();
  ~TimeWindow() override;

private:
  enum class Page : std::uint8_t { Today, World };

  void startup() override;
  AppWindow& createWindow() override;
  void windowClosed(AppWindow& window) override;
  void action(
      const std::string& name, const std::vector<std::string>& parameter, const std::string& activationToken
  ) override;

  void rebuild();
  void go(Page page);
  void showDay(std::chrono::local_days day);
  // Follows the clock while the window shows: the next build is at the next
  // minute.
  void followClock();
  [[nodiscard]] std::unique_ptr<Node> buildSidebar(float width, float height);

  void typed(const std::string& text);
  void addTyped();
  void undo();
  void focusField();
  void openLink(const std::string& address);
  void openCalendarMenu(const std::string& calendar, float x, float y);

  // An event in an hour that was found on the ruler.
  void planEvent(time_rules::Span hour);
  void chooseCity();
  // 0: where the user is; past the last one: `city` is new.
  void editCity(std::size_t index, time_rules::City city);
  void failed(const std::string& why);

  DirectoryWatcher m_watcher;
  std::unique_ptr<TimeData> m_data;
  std::unique_ptr<TimePages> m_pages;
  Signal<>::ScopedConnection m_paletteChanged;
  AppWindow* m_window = nullptr;
  TimeSidebar* m_sidebar = nullptr;
  Input* m_field = nullptr;
  Page m_page = Page::Today;
  std::chrono::local_days m_today{};
  std::chrono::local_days m_day{};
  std::chrono::year_month m_month{};
  TimePages::Field m_says;
  bool m_wantsFieldFocus = false;
  std::optional<std::pair<std::size_t, std::size_t>> m_selected; // in the field, over a rebuild
  std::unique_ptr<ShownTimer> m_clock;
  std::vector<time_rules::Place> m_places; // read at the first use
};
