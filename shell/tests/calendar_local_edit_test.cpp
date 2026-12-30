#include "async_file_wait.h"
#include "calendar/calendar_commands.h"
#include "calendar/calendar_service.h"
#include "calendar/local_events.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "i18n/i18n_service.h"
#include "net/http_client.h"
#include "security/secret_store.h"
#include "security/storage_key_provider.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <poll.h>
#include <sstream>
#include <string>
#include <unistd.h>

// Events added on this computer through the service: the first one makes its calendar, every edit shows in the
// snapshot when its answer comes, and undo takes it back unless another program changed the file.

namespace {

  using namespace std::chrono;
  using calendar::EditScope;
  using calendar::EditStatus;
  using calendar::EventDraft;
  using calendar::EventEdit;
  using calendar::EventEditResult;

  class NoKeyring final : public security::SecretStoreBackend {
  public:
    security::SecretStoreBackendResult probe(security::SecretStoreCancellation&) override { return unavailable(); }
    security::SecretStoreBackendResult
    lookup(const security::SecretStoreAttributes&, security::SecretStoreCancellation&) override {
      return unavailable();
    }
    security::SecretStoreBackendResult store(
        const security::SecretStoreAttributes&, std::span<const std::uint8_t>, const std::string&,
        security::SecretStoreCancellation&
    ) override {
      return unavailable();
    }
    security::SecretStoreBackendResult
    erase(const security::SecretStoreAttributes&, security::SecretStoreCancellation&) override {
      return unavailable();
    }

  private:
    static security::SecretStoreBackendResult unavailable() {
      return {
          .status = security::SecretStoreStatus::Unavailable,
          .errorCategory = security::SecretStoreErrorCategory::ProviderUnavailable,
      };
    }
  };

  void pumpUntil(CalendarService& service, const std::function<bool()>& finished) {
    const auto deadline = steady_clock::now() + 10s;
    while (!finished()) {
      TEST_CHECK(steady_clock::now() < deadline);
      service.tick();
      for (auto& call : DeferredCall::takePending()) {
        call();
      }
      pollfd wake{.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0};
      if (!finished() && poll(&wake, 1, 10) > 0) {
        DeferredCall::drainWakeFd();
      }
    }
  }

  EventEditResult
  result(CalendarService& service, const std::function<void(CalendarService::EditCallback done)>& start) {
    std::optional<EventEditResult> out;
    start([&](const EventEditResult& r) { out = r; });
    pumpUntil(service, [&] { return out.has_value(); });
    return *out;
  }

  std::string contents(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
  }

  EventEdit editOf(const CalendarEvent& event, EventEdit::Kind kind, EditScope scope) {
    return {.kind = kind, .path = event.path, .id = event.id, .occurrence = event.occurrence, .scope = scope};
  }

} // namespace

TEST_MAIN(calendar_local_edit) {
  const auto root = std::filesystem::temp_directory_path() / ("calendar-local-edit-" + std::to_string(::getpid()));
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root / "config" / "andromeda" / "shell");
  ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("ANDROMEDA_STATE_HOME", (root / "state").c_str(), 1);
  ::setenv("XDG_CACHE_HOME", (root / "cache").c_str(), 1);
  ::setenv("XDG_DATA_HOME", (root / "data").c_str(), 1);
  i18n::Service::instance().init("en");

  {
    ConfigService config;
    HttpClient http;
    http.setOfflineMode(true);
    security::SecretStore store{std::make_unique<NoKeyring>()};
    security::StorageKeyProvider keys{store};
    DirectoryWatcher dirs;
    CalendarService service(config, http, store, keys, dirs);
    service.initialize();
    TEST_CHECK(!calendarSettings(config.config()).enabled);
    TEST_CHECK(service.localCalendars().empty());

    const local_seconds start = floor<days>(current_zone()->to_local(system_clock::now())) + days{2} + 13h;
    const EventDraft weekly{.title = "Review", .start = start, .end = start + 1h, .rule = "FREQ=WEEKLY;COUNT=5"};
    const auto added = result(service, [&](const auto& done) { service.addEvent(weekly, {}, done); });
    TEST_CHECK(added.status == EditStatus::Done);
    TEST_CHECK(!added.id.empty());
    pumpUntil(service, [&] { return service.snapshot().events.size() == 5; });
    TEST_CHECK(calendarSettings(config.config()).enabled);
    TEST_CHECK(calendarSettings(config.config()).accounts.size() == 1);
    TEST_CHECK(service.localCalendars().size() == 1);
    TEST_CHECK(service.localCalendars()[0].name == "Personal");
    const auto folder = root / "data" / "calendars" / "personal";
    TEST_CHECK(service.localCalendars()[0].path == folder);
    TEST_CHECK(
        (std::filesystem::status(folder / (added.id + ".ics")).permissions() & std::filesystem::perms::others_all)
        == std::filesystem::perms::none
    );

    // A split writes two files; undo and redo move both.
    const CalendarEvent third = service.snapshot().events[2];
    TEST_CHECK(third.id == added.id);
    TEST_CHECK(third.calendarName == "Personal");
    TEST_CHECK(third.occurrence.has_value());
    auto later = editOf(third, EventEdit::Kind::Change, EditScope::ThisAndLater);
    later.draft = weekly;
    later.draft.title = "Planning";
    later.draft.start += days{14};
    later.draft.end += days{14};
    const auto split = result(service, [&](const auto& done) { service.editEvent(later, done); });
    TEST_CHECK(split.status == EditStatus::Done);
    TEST_CHECK(split.id != added.id);
    TEST_CHECK(split.changes.size() == 2);
    const auto planned = [&] {
      return std::ranges::count(service.snapshot().events, "Planning", &CalendarEvent::title);
    };
    TEST_CHECK(planned() == 3);
    TEST_CHECK(service.snapshot().events.size() == 5);
    TEST_CHECK(service.localEvent(third.id, third.occurrence) == nullptr);
    TEST_CHECK(result(service, [&](const auto& done) { service.undoEdit(done); }).status == EditStatus::Done);
    TEST_CHECK(planned() == 0);
    TEST_CHECK(service.snapshot().events.size() == 5);
    TEST_CHECK(service.canRedoEdit());
    TEST_CHECK(!std::filesystem::exists(folder / (split.id + ".ics")));
    TEST_CHECK(result(service, [&](const auto& done) { service.redoEdit(done); }).status == EditStatus::Done);
    TEST_CHECK(planned() == 3);
    TEST_CHECK(!service.canRedoEdit());

    // The disk refuses: the step stays, and works once the file can be read again.
    const auto laterFile = folder / (split.id + ".ics");
    const auto aside = root / "aside.ics";
    std::filesystem::rename(laterFile, aside);
    std::filesystem::create_symlink(laterFile, laterFile);
    TEST_CHECK(result(service, [&](const auto& done) { service.undoEdit(done); }).status == EditStatus::FileError);
    TEST_CHECK(!service.canRedoEdit());
    std::filesystem::remove(laterFile);
    std::filesystem::rename(aside, laterFile);
    TEST_CHECK(result(service, [&](const auto& done) { service.undoEdit(done); }).status == EditStatus::Done);
    TEST_CHECK(planned() == 0);
    TEST_CHECK(result(service, [&](const auto& done) { service.redoEdit(done); }).status == EditStatus::Done);
    TEST_CHECK(planned() == 3);

    // Another program changed the file since: undo leaves its change alone.
    const auto file = folder / (added.id + ".ics");
    const std::string changed = contents(file) + "\r\n";
    std::ofstream(file, std::ios::binary) << changed;
    TEST_CHECK(result(service, [&](const auto& done) { service.undoEdit(done); }).status == EditStatus::FileChanged);
    TEST_CHECK(contents(file) == changed);
    TEST_CHECK(planned() == 3);

    // The calendar stays when its last event goes.
    for (const std::string& id : {added.id, split.id}) {
      const auto it = std::ranges::find(service.snapshot().events, id, &CalendarEvent::id);
      TEST_CHECK(it != service.snapshot().events.end());
      const auto removal = editOf(*it, EventEdit::Kind::Remove, EditScope::All);
      TEST_CHECK(
          result(service, [&](const auto& done) { service.editEvent(removal, done); }).status == EditStatus::Done
      );
    }
    TEST_CHECK(service.snapshot().events.empty());
    TEST_CHECK(service.localCalendars().size() == 1);
    TEST_CHECK(
        result(service, [&](const auto& done) { service.addEvent(weekly, {}, done); }).status == EditStatus::Done
    );
    TEST_CHECK(service.snapshot().events.size() == 5);
    TEST_CHECK(service.localCalendars().size() == 1);

    // A folder that is no calendar gets no event.
    const auto other = root / "other";
    std::filesystem::create_directories(other);
    TEST_CHECK(
        result(service, [&](const auto& done) { service.addEvent(weekly, other, done); }).status
        == EditStatus::NoCalendar
    );
    TEST_CHECK(std::filesystem::is_empty(other));

    // Another program can write a file that is not UTF-8: its events are listed with the others.
    const auto oldFile = folder / "old.ics";
    std::ofstream(oldFile, std::ios::binary) << std::format(
        "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//test//"
        "EN\r\nBEGIN:VEVENT\r\nUID:old\r\nDTSTART:{0:%Y%m%dT%H%M%S}\r\n"
        "DTEND:{1:%Y%m%dT%H%M%S}\r\nSUMMARY:caf\xE9\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n",
        start, start + 1h
    );
    TEST_CHECK(
        result(service, [&](const auto& done) { service.addEvent(weekly, folder, done); }).status == EditStatus::Done
    );
    TEST_CHECK(service.snapshot().events.size() == 11);
    const auto listed = nlohmann::json::parse(calendar_commands::events(service, "", ""));
    TEST_CHECK(std::any_of(listed.begin(), listed.end(), [](const nlohmann::json& event) {
      return event.at("title").get<std::string>().starts_with("caf");
    }));
    std::filesystem::remove(oldFile);

    // A calendar whose folder refuses the write leaves nothing half done.
    const auto work = root / "data" / "calendars" / "work";
    TEST_CHECK(calendar::makeCalendarFolder(work, "Work", "#336699"));
    TEST_CHECK(
        result(service, [&](const auto& done) { service.addEvent(weekly, folder, done); }).status == EditStatus::Done
    );
    TEST_CHECK(service.localCalendars().size() == 2);
    std::filesystem::remove_all(work);
    std::ofstream(work) << "x";
    TEST_CHECK(
        result(service, [&](const auto& done) { service.addEvent(weekly, work, done); }).status
        == EditStatus::FileError
    );
    TEST_CHECK(service.snapshot().events.size() == 15);
  }
  removeTree(root);
  return 0;
}
