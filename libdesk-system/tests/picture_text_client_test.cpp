// The picture text client against a fake service on a private bus (dbus-run-session).
#include "core/deferred_call.h"
#include "dbus/picture_text/dbus_picture_text_client.h"
#include "dbus/picture_text/picture_text_settings.h"

#include <chrono>
#include <cstdio>
#include <deque>
#include <fcntl.h>
#include <functional>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

using namespace picture_text;

namespace {
  int gFailed = 0;

#define CHECK(condition)                                                                                               \
  do {                                                                                                                 \
    if (!(condition)) {                                                                                                \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                        \
      ++gFailed;                                                                                                       \
    }                                                                                                                  \
  } while (false)

  const sdbus::ServiceName kName{"org.andromeda.PictureText1"};
  constexpr auto kInterface = "org.andromeda.PictureText1";

  using WireQuad = sdbus::Struct<
      std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t>;
  using WirePlace = sdbus::Struct<std::uint32_t, std::uint32_t, WireQuad>;
  using WireLine = sdbus::Struct<std::uint32_t, std::string, double, std::vector<WirePlace>>;
  using WireModel = sdbus::Struct<
      std::string, std::string, std::string, std::string, std::string, std::uint64_t, std::string, std::uint64_t>;

  const WireQuad kQuad{0, 0, 30, 0, 30, 10, 0, 10};

  struct FakeService {
    struct Call {
      sdbus::Result<std::uint32_t> result;
      std::string bytes;
      bool sealed = false;
      std::string format;
      std::vector<std::string> scripts;
    };

    std::unique_ptr<sdbus::IConnection> bus = sdbus::createSessionBusConnection();
    std::unique_ptr<sdbus::IObject> object;
    std::deque<Call> reads;
    std::vector<std::uint32_t> stops;
    std::vector<std::pair<std::uint32_t, std::int32_t>> focuses;

    FakeService() {
      object = sdbus::createObject(*bus, sdbus::ObjectPath{"/org/andromeda/PictureText1"});
      object
          ->addVTable(
              sdbus::registerMethod("Read").implementedAs(
                  [this](sdbus::Result<std::uint32_t>&& result, const sdbus::UnixFd& pixels, std::uint32_t /*width*/,
                         std::uint32_t height, std::uint32_t stride, const std::string& format,
                         const std::vector<std::string>& scripts) {
                    std::string bytes(std::size_t{stride} * height, '\0');
                    if (::pread(pixels.get(), bytes.data(), bytes.size(), 0) != static_cast<ssize_t>(bytes.size())) {
                      bytes.clear();
                    }
                    const int seals = ::fcntl(pixels.get(), F_GET_SEALS);
                    const bool sealed = (seals & (F_SEAL_WRITE | F_SEAL_SHRINK)) == (F_SEAL_WRITE | F_SEAL_SHRINK);
                    reads.push_back({std::move(result), std::move(bytes), sealed, format, scripts});
                  }
              ),
              sdbus::registerMethod("Focus").implementedAs(
                  [this](std::uint32_t id, std::int32_t x, std::int32_t, std::uint32_t, std::uint32_t) {
                    focuses.emplace_back(id, x);
                  }
              ),
              sdbus::registerMethod("Stop").implementedAs([this](std::uint32_t id) { stops.push_back(id); }),
              sdbus::registerMethod("Models").implementedAs([] {
                return std::vector<WireModel>{
                    {"cyrillic", "ru uk", "Cyrillic", "Apache-2.0", "PaddleOCR", 8'000'000, "absent", 0}};
              }),
              sdbus::registerMethod("Remove").implementedAs([](const std::string&) {
                throw sdbus::Error(sdbus::Error::Name{"org.andromeda.PictureText1.Error.Included"}, "in the package");
              })
          )
          .forInterface(sdbus::InterfaceName{kInterface});
      bus->requestName(kName);
    }

    template <typename... Args> void emit(const char* signal, Args&&... args) {
      object->emitSignal(signal).onInterface(kInterface).withArguments(std::forward<Args>(args)...);
    }
    void reply(std::uint32_t id) {
      reads.front().result.returnResults(id);
      reads.pop_front();
    }
    void found(std::uint32_t id) { emit("Found", id, std::vector<WirePlace>{{1, 0, kQuad}, {0, 0, kQuad}}); }
    void line(std::uint32_t id, std::uint32_t number, const std::string& text) {
      // The second word lies past the end of the text.
      emit("Lines", id, std::vector<WireLine>{{number, text, 0.9, {{0, 2, kQuad}, {2, 99, kQuad}}}});
    }
    void ended(std::uint32_t id, const std::string& reason) {
      emit("Ended", id, reason, std::vector<std::string>{"cyrillic"});
    }
  };

  struct Heard {
    int updates = 0;
    std::vector<Line> lines;
    std::vector<End> ends;
    std::vector<std::string> missing;
    Reading reading() {
      return {.lines = [this](const std::vector<Line>& now) {
                ++updates;
                lines = now;
              },
              .ended = [this](End how, const std::vector<std::string>& absent) {
                ends.push_back(how);
                missing = absent;
              }};
    }
  };

  struct Bus {
    FakeService service;
    std::unique_ptr<sdbus::IConnection> connection = sdbus::createSessionBusConnection();

    void pump(const std::function<bool()>& done) {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (!done()) {
        bool busy = connection->processPendingEvent();
        busy = service.bus->processPendingEvent() || busy;
        for (auto& call : DeferredCall::takePending()) {
          call();
          busy = true;
        }
        if (std::chrono::steady_clock::now() > deadline) {
          CHECK(!"the bus stayed quiet");
          return;
        }
        if (!busy) {
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
      }
    }
    // Everything sent so far has arrived: a call made now is answered after it.
    void settle(DbusClient& client) {
      bool answered = false;
      client.models([&answered](auto) { answered = true; });
      pump([&] { return answered; });
    }
  };

  const std::vector<std::uint8_t> kPixels{1, 2, 3, 4, 5, 6, 7, 8};
  const Picture kPicture{.pixels = kPixels, .width = 1, .height = 2, .stride = 4, .format = PixelFormat::Rgba};

  void readsAPicture() {
    Bus bus;
    DbusClient client(*bus.connection);
    Heard heard;
    const auto id = client.read(kPicture, {"latin"}, heard.reading());
    CHECK(id != 0);
    client.focus(id, {.x = 7, .y = 0, .width = 1, .height = 1});
    bus.pump([&] { return !bus.service.reads.empty(); });
    const auto& call = bus.service.reads.front();
    CHECK(call.sealed && call.format == "rgba" && call.scripts == std::vector<std::string>{"latin"});
    CHECK(call.bytes == std::string("\1\2\3\4\5\6\7\10", 8));
    // Signals that overtake the reply are kept.
    bus.service.found(41);
    bus.service.line(41, 0, "Hi there");
    bus.service.reply(41);
    bus.pump([&] { return heard.updates == 2 && !bus.service.focuses.empty(); });
    CHECK(bus.service.focuses.front() == std::make_pair(std::uint32_t{41}, std::int32_t{7}));
    CHECK(heard.lines.size() == 2 && heard.lines[0].number == 0 && heard.lines[0].text == "Hi there");
    CHECK(!heard.lines.empty() && heard.lines[0].words.size() == 1 && heard.lines[1].text.empty());
    CHECK(heard.lines.size() == 2 && heard.lines[0].read && !heard.lines[1].read);
    bus.service.ended(41, "done");
    bus.service.line(41, 1, "late");
    bus.service.ended(41, "failed");
    bus.settle(client);
    CHECK(heard.ends == std::vector<End>{End::Done} && heard.updates == 2);
    CHECK(heard.missing == std::vector<std::string>{"cyrillic"});
  }

  void stopsAReadBeforeAndAfterItsReply() {
    Bus bus;
    DbusClient client(*bus.connection);
    Heard early;
    Heard late;
    client.stop(client.read(kPicture, {}, early.reading()));
    const auto second = client.read(kPicture, {}, late.reading());
    bus.pump([&] { return bus.service.reads.size() == 2; });
    bus.service.reply(1);
    bus.service.reply(2);
    bus.pump([&] { return !bus.service.stops.empty(); });
    bus.settle(client);
    client.stop(second);
    bus.pump([&] { return bus.service.stops.size() == 2; });
    CHECK((bus.service.stops == std::vector<std::uint32_t>{1, 2}));
    bus.service.found(1);
    bus.service.found(2);
    bus.service.ended(2, "stopped");
    bus.settle(client);
    CHECK(early.updates == 0 && early.ends.empty() && late.updates == 0 && late.ends.empty());
  }

  void finishesAReadBeforeAndAfterItsReply() {
    Bus bus;
    DbusClient client(*bus.connection);
    Heard early;
    Heard late;
    client.finish(client.read(kPicture, {}, early.reading()));
    const auto second = client.read(kPicture, {}, late.reading());
    bus.pump([&] { return bus.service.reads.size() == 2; });
    bus.service.reply(1);
    bus.service.reply(2);
    bus.settle(client);
    client.finish(second);
    bus.pump([&] { return bus.service.stops.size() == 2; });
    CHECK((bus.service.stops == std::vector<std::uint32_t>{1, 2}));
    CHECK(early.ends.empty() && late.ends.empty());
    bus.service.ended(1, "stopped");
    bus.service.ended(2, "stopped");
    bus.pump([&] { return !early.ends.empty() && !late.ends.empty(); });
    CHECK(early.ends == std::vector<End>{End::Stopped} && late.ends == std::vector<End>{End::Stopped});
    CHECK(late.missing == std::vector<std::string>{"cyrillic"});
  }

  void reportsARefusalOnceAndNotInsideRead() {
    Bus bus;
    DbusClient client(*bus.connection);
    Heard large;
    Heard broken;
    client.read(kPicture, {}, large.reading());
    Picture short_ = kPicture;
    short_.height = 3;
    client.read(short_, {}, broken.reading());
    CHECK(broken.ends.empty());
    bus.pump([&] { return !bus.service.reads.empty() && !broken.ends.empty(); });
    bus.service.reads.front().result.returnError(
        sdbus::Error{sdbus::Error::Name{"org.andromeda.PictureText1.Error.TooLarge"}, "too large"});
    bus.service.reads.pop_front();
    bus.pump([&] { return !large.ends.empty(); });
    CHECK(large.ends == std::vector<End>{End::TooLarge} && broken.ends == std::vector<End>{End::BadPicture});
    CHECK(bus.service.reads.empty());
  }

  void endsItsReadsWhenTheServiceLeaves() {
    Bus bus;
    DbusClient client(*bus.connection);
    Heard heard;
    client.read(kPicture, {}, heard.reading());
    bus.pump([&] { return !bus.service.reads.empty(); });
    bus.service.reply(5);
    bus.settle(client);
    bus.service.bus->releaseName(kName);
    bus.pump([&] { return !heard.ends.empty(); });
    bus.service.ended(5, "done");
    bus.service.bus->requestName(kName);
    bus.settle(client);
    CHECK(heard.ends == std::vector<End>{End::Unavailable});
  }

  void leavesNoCallbackBehind() {
    Bus bus;
    auto client = std::make_unique<DbusClient>(*bus.connection);
    Heard known;
    Heard waiting;
    bool models = false;
    client->read(kPicture, {}, known.reading());
    bus.pump([&] { return !bus.service.reads.empty(); });
    bus.service.reply(9);
    bus.settle(*client);
    client->read(kPicture, {}, waiting.reading());
    client->models([&models](auto) { models = true; });
    bus.pump([&] { return !bus.service.reads.empty(); });
    client.reset();
    bus.service.reply(10);
    bus.service.found(9);
    bus.service.ended(9, "done");
    DbusClient next(*bus.connection);
    bus.settle(next);
    CHECK(known.updates == 0 && known.ends.empty() && waiting.ends.empty() && !models);
    CHECK(bus.service.stops == std::vector<std::uint32_t>{9});
  }

  // The shell's choices reach an app through the Settings portal; keys it has not published stay on.
  void followsTheSettings() {
    Bus bus;
    auto portal = sdbus::createObject(*bus.service.bus, sdbus::ObjectPath{"/org/freedesktop/portal/desktop"});
    portal
        ->addVTable(sdbus::registerMethod("Read").implementedAs([](const std::string& ns, const std::string& key) {
          if (ns == kSettingsNamespace && key == kKeepLineBreaks) {
            return sdbus::Variant{sdbus::Variant{std::uint32_t{0}}};
          }
          throw sdbus::Error(sdbus::Error::Name{"org.freedesktop.portal.Error.NotFound"}, "not found");
        }))
        .forInterface(sdbus::InterfaceName{"org.freedesktop.portal.Settings"});
    bus.service.bus->requestName(sdbus::ServiceName{"org.freedesktop.portal.Desktop"});
    int changes = 0;
    SettingsFollower follower(*bus.connection, [&] { ++changes; });
    CHECK(follower.values() == Settings{});
    bus.pump([&] { return changes == 1; });
    CHECK(!follower.values().keepLineBreaks && follower.values().selectInViewer);
    portal->emitSignal("SettingChanged")
        .onInterface("org.freedesktop.portal.Settings")
        .withArguments(std::string(kSettingsNamespace), std::string(kSelectInViewer),
                       sdbus::Variant{std::uint32_t{0}});
    bus.pump([&] { return changes == 2; });
    CHECK(!follower.values().selectInViewer);
  }

  void listsModelsAndReportsRefusals() {
    Bus bus;
    DbusClient client(*bus.connection);
    std::vector<Model> models;
    std::optional<Error> refused;
    client.models([&](auto result) { models = result.value_or(std::vector<Model>{}); });
    client.remove("latin", [&](std::optional<Error> error) { refused = error; });
    bus.pump([&] { return refused.has_value() && !models.empty(); });
    CHECK(models.size() == 1 && models[0].name == "cyrillic" && models[0].size == 8'000'000);
    CHECK(models.size() == 1 && models[0].scripts == (std::vector<std::string>{"ru", "uk"}));
    CHECK(models.size() == 1 && models[0].state == ModelState::Absent);
    CHECK(refused == Error::Included);

    std::vector<std::pair<ModelState, std::optional<ModelFailure>>> heard;
    client.setModelListener([&](const std::string&, ModelState state, std::uint64_t, std::optional<ModelFailure> why) {
      heard.emplace_back(state, why);
    });
    bus.settle(client);
    const auto changed = [&](const char* state, const char* reason) {
      bus.service.emit("ModelChanged", std::string("cyrillic"), std::string(state), std::uint64_t{5},
                       std::string(reason));
    };
    changed("loading", "");
    changed("absent", "no-space");
    bus.pump([&] { return heard.size() == 2; });
    CHECK((heard == std::vector<std::pair<ModelState, std::optional<ModelFailure>>>{
                        {ModelState::Loading, std::nullopt}, {ModelState::Absent, ModelFailure::NoSpace}
                    }));
  }
} // namespace

int main() {
  readsAPicture();
  stopsAReadBeforeAndAfterItsReply();
  finishesAReadBeforeAndAfterItsReply();
  reportsARefusalOnceAndNotInsideRead();
  endsItsReadsWhenTheServiceLeaves();
  leavesNoCallbackBehind();
  listsModelsAndReportsRefusals();
  followsTheSettings();
  if (gFailed != 0) {
    return 1;
  }
  std::puts("picture_text_client_test: ok");
  return 0;
}
