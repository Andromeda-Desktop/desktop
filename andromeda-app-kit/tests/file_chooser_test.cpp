// Actual FileChooser clients share a private bus with a minimal portal frontend. The frontend
// can delay a method reply, emit Response before replying, and observe Request.Close without a Response.
#include "app/file_chooser.h"
#include "core/deferred_call.h"
#include "dbus/session_bus.h"
#include "protocols/bus_names.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <vector>

namespace {
  using namespace std::chrono_literals;
  using Paths = std::vector<std::optional<std::filesystem::path>>;
  using Options = std::map<std::string, sdbus::Variant>;
  constexpr auto kChooser = "org.freedesktop.portal.FileChooser";
  constexpr auto kRequest = "org.freedesktop.portal.Request";
  constexpr auto kRequestRoot = "/org/freedesktop/portal/desktop/request/";
  const sdbus::ObjectPath kPortalPath{"/org/freedesktop/portal/desktop"};

  struct Request {
    sdbus::ObjectPath predicted;
    sdbus::ObjectPath actual;
    std::unique_ptr<sdbus::IObject> object;
    std::optional<sdbus::Result<sdbus::ObjectPath>> reply;
    unsigned closes = 0;
  };

  class Fixture {
  public:
    Fixture() : portal(bind(service)) {}

    std::unique_ptr<sdbus::IObject> bind(SessionBus& endpoint) {
      auto object = sdbus::createObject(endpoint.connection(), kPortalPath);
      object->addVTable(
          sdbus::registerMethod("OpenFile").implementedAs(
              [this, &endpoint](sdbus::Result<sdbus::ObjectPath>&& reply, const std::string&, const std::string& title,
                     const Options& options) {
                auto sender = std::string(endpoint.connection().getCurrentlyProcessedMessage().getSender());
                sender.erase(0, 1);
                std::ranges::replace(sender, '.', '_');
                const auto token = options.at("handle_token").get<std::string>();
                auto& req = requests.try_emplace(title).first->second;
                req.predicted = sdbus::ObjectPath{std::string(kRequestRoot) + sender + '/' + token};
                req.actual = title.starts_with("alternate")
                    ? sdbus::ObjectPath{std::string(kRequestRoot) + sender + "/legacy_" + token} : req.predicted;
                req.object = sdbus::createObject(endpoint.connection(), req.actual);
                req.object->addVTable(sdbus::registerMethod("Close").implementedAs([this, title] {
                  ++requests.at(title).closes;
                })).forInterface(kRequest);
                req.reply.emplace(std::move(reply));
                if (title == "early")
                  response(title, 0, "/early");
                if (!title.starts_with("alternate-late"))
                  sendHandle(title);
              }),
          sdbus::registerMethod("Fence").implementedAs([] { return true; })).forInterface(kChooser);
      return object;
    }

    void replaceFrontend() {
      service.connection().releaseName(sdbus::ServiceName{busname::kPortalFrontend});
      replacement = std::make_unique<SessionBus>(sdbus::ServiceName{busname::kPortalFrontend});
      replacementPortal = bind(*replacement);
    }

    void sendHandle(const std::string& title) {
      auto& req = requests.at(title);
      req.reply->returnResults(req.actual);
      req.reply.reset();
    }

    void response(const std::string& title, std::uint32_t code, const std::string& path) {
      const Options values{{"uris", sdbus::Variant(std::vector<std::string>{"file://" + path})}};
      requests.at(title).object->emitSignal("Response").onInterface(kRequest).withArguments(code, values);
    }

    void pump(bool drain = true) {
      service.processPendingEvents();
      if (replacement)
        replacement->processPendingEvents();
      app.processPendingEvents();
      if (drain) {
        for (auto& fn : DeferredCall::takePending())
          fn();
      }
    }

    template <typename Predicate> bool until(Predicate ready, bool drain = true) {
      const auto deadline = std::chrono::steady_clock::now() + 2s;
      while (!ready() && std::chrono::steady_clock::now() < deadline) {
        pump(drain);
        std::this_thread::sleep_for(1ms);
      }
      return ready();
    }

    // D-Bus orders messages from a sender to a receiver. The fence observes non-delayed method
    // replies/signals sent before it without draining our application callback queue.
    bool fence(bool drain = true) {
      bool seen = false;
      auto proxy = sdbus::createProxy(app.connection(), sdbus::ServiceName{busname::kPortalFrontend}, kPortalPath);
      proxy->callMethodAsync("Fence").onInterface(kChooser).uponReplyInvoke(
          [&seen](std::optional<sdbus::Error> error, bool ok) { seen = !error && ok; });
      return until([&seen] { return seen; }, drain);
    }

    SessionBus service{sdbus::ServiceName{busname::kPortalFrontend}};
    SessionBus app;
    std::unique_ptr<SessionBus> replacement;
    std::map<std::string, Request> requests;
    std::unique_ptr<sdbus::IObject> portal;
    std::unique_ptr<sdbus::IObject> replacementPortal;
  };

  auto collect(Paths& paths) {
    return [&paths](std::optional<std::filesystem::path> path) { paths.push_back(std::move(path)); };
  }

  Paths only(const char* path) { return {std::filesystem::path{path}}; }

  bool check(bool ok, const char* label) {
    if (!ok)
      std::cerr << "FAIL " << label << '\n';
    else
      std::cout << "PASS " << label << '\n';
    return ok;
  }
} // namespace

int main() {
  Fixture f;
  desk::FileChooser a(&f.app), b(&f.app);
  bool ok = true;

  Paths left, right;
  a.openFile("", "left", collect(left));
  b.openFile("", "right", collect(right));
  if (!f.fence() || f.requests.size() != 2)
    return 1;
  f.response("right", 0, "/right");
  if (!f.fence())
    return 1;
  ok &= check(left.empty() && right == only("/right") &&
                  f.requests.at("left").actual != f.requests.at("right").actual,
              "distinct objects on one bus receive only their own reply");
  f.response("left", 0, "/left");
  f.response("right", 0, "/duplicate");
  if (!f.fence())
    return 1;
  ok &= check(left == only("/left") && right == only("/right"),
              "reverse order completion and duplicates settle exactly once");

  Paths queued, cancel;
  a.openFile("", "queued", collect(queued));
  if (!f.fence())
    return 1;
  f.response("queued", 0, "/stale");
  if (!f.fence(false))
    return 1;
  auto deferred = DeferredCall::takePending();
  if (!check(deferred.size() == 1, "old success reached deferred queue before replacement"))
    return 1;
  a.openFile("", "cancel", collect(cancel));
  for (auto& fn : deferred)
    fn();
  if (!f.fence())
    return 1;
  f.response("cancel", 1, "/not-selected");
  f.response("cancel", 0, "/duplicate");
  if (!f.fence())
    return 1;
  ok &= check(queued == Paths{std::nullopt} && cancel == Paths{std::nullopt} && f.requests.at("queued").closes == 0,
              "queued stale result completes as cancelled and current user Cancel completes once");

  Paths known, late, newest;
  a.openFile("", "known-old", collect(known));
  if (!f.fence())
    return 1;
  a.openFile("", "alternate-late", collect(late));
  if (!f.fence())
    return 1;
  ok &= check(f.requests.at("known-old").closes == 1 && known == Paths{std::nullopt},
              "superseded live dialog receives Request.Close and its caller a cancel, without a Response");
  a.openFile("", "newest", collect(newest));
  if (!f.fence())
    return 1;
  auto& old = f.requests.at("alternate-late");
  ok &= check(old.closes == 0 && old.actual != old.predicted && old.reply.has_value() && late == Paths{std::nullopt},
              "unreplied dialog waits for actual alternate handle, its caller does not");
  f.sendHandle("alternate-late");
  if (!f.until([&old] { return old.closes > 0; }))
    ok &= check(false, "late alternate handle was closed");
  f.response("alternate-late", 0, "/stale-alternate");
  f.response("known-old", 0, "/stale-known");
  f.response("newest", 0, "/newest");
  if (!f.fence())
    return 1;
  ok &= check(old.closes == 1 && late.size() == 1 && known.size() == 1 && newest == only("/newest"),
              "late alternate path closed once and every handler completes once");

  Paths early, alternate;
  a.openFile("", "early", collect(early));
  b.openFile("", "alternate-current", collect(alternate));
  if (!f.fence())
    return 1;
  f.response("alternate-current", 0, "/alternate");
  if (!f.fence())
    return 1;
  ok &= check(early == only("/early") && alternate == only("/alternate"),
              "fast predicted response and current alternate path both complete");

  Paths destroyed;
  auto dying = std::make_unique<desk::FileChooser>(&f.app);
  dying->openFile("", "dying", collect(destroyed));
  if (!f.fence())
    return 1;
  f.response("dying", 0, "/closed-chooser");
  if (!f.fence(false))
    return 1;
  dying.reset();
  if (!f.fence())
    return 1;
  ok &= check(destroyed.empty(), "deferred result cannot call a destroyed chooser");
  Paths lost, staleOwner, replacement;
  b.openFile("", "old-owner-known", collect(lost));
  desk::FileChooser c(&f.app);
  c.openFile("", "alternate-late-owner", collect(staleOwner));
  if (!f.fence())
    return 1;
  auto& held = f.requests.at("alternate-late-owner");
  f.replaceFrontend();
  // App has not processed the queued old-owner notification, but this call reaches the new frontend.
  a.openFile("", "replacement-live", collect(replacement));
  if (!f.fence())
    return 1;
  f.sendHandle("alternate-late-owner");
  f.response("replacement-live", 0, "/replacement");
  if (!f.fence())
    return 1;
  if (!f.until([&held] { return held.closes > 0; }))
    ok &= check(false, "late old-owner handle was closed against the original unique name");
  ok &= check(lost == Paths{std::nullopt} && staleOwner == Paths{std::nullopt} &&
                  f.requests.at("old-owner-known").closes == 1 && held.closes == 1 &&
                  replacement == only("/replacement"),
              "queued old-owner event does not cancel work sent to the replacement frontend");
  return ok ? 0 : 1;
}
