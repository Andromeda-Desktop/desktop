#include "shell/settings/android_info.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

  constexpr std::string_view kRunner = R"({
    "format": 1, "version": "0.4.3", "new_key": [1],
    "apps": [
      {"package": "org.fossify.notes", "name": "Notes", "version": "1.6.0", "app_id": "droiduin-org.fossify.notes",
       "running": true, "app_bytes": 49283072, "data_bytes": 1024, "cache_bytes": 0,
       "may_use": [{"key": "notifications", "value": "ask", "choices": ["allow", "ask", "no"]}, {"value": "ask"}, 7],
       "window": "auto", "keep_size": false, "size": 1.15, "sharpness": 1.5, "keep_running": true, "language": null,
       "languages": [{"tag": "ne", "name": "नेपाली"}, {"name": "?"}], "look": "dark", "open_links": false,
       "finger_mouse": true, "full_rate": false, "keys": true, "keys_bound": 4, "memory": 512, "memory_choices": [256, 512, "x"],
       "trouble": {"why": "It stopped answering", "started": true, "time": 1767000000, "log": null}},
      {"package": "../../etc", "name": "Bad"},
      {"package": "org.example.plain", "internet": false, "name": ""},
      "nothing"
    ],
    "every_app": {"first_answer": "ask", "place": "Kathmandu", "places": ["Kathmandu", "Paris"], "keep_size": true, "keep_closed": false,
      "keep_running": false, "folders": {"music": true, "movies": false, "odd": 3}, "back_swipe": true,
      "password_app": null, "password_apps": [{"id": "a.b/a.b.Fill", "name": "Vault"}],
      "blocked": ["ads.example.com"], "full_logs": false},
    "parts": [{"key": "web", "added": true, "download_bytes": 1000}, {"key": "google", "added": false, "download_bytes": null}]
  })";

  void runnerIsRead() {
    const auto runner = android::parseRunner(kRunner);
    TEST_CHECK(runner.has_value());
    TEST_CHECK(runner->apps.size() == 2); // a package name that would leave its folder is no package name
    const android::App* notes = runner->find("org.fossify.notes");
    TEST_CHECK(notes != nullptr && notes->running && !notes->keepSize && notes->size == 1.15);
    TEST_CHECK(notes->mayUse.size() == 1 && notes->mayUse[0].choices.size() == 3);
    TEST_CHECK(notes->sharpness == 1.5);
    TEST_CHECK(notes->language.empty() && notes->languages.size() == 1 && notes->languages[0].first == "ne");
    TEST_CHECK(!notes->internet.has_value()); // it never asks for it
    TEST_CHECK(notes->memoryChoices.size() == 2 && notes->keysBound == 4);
    TEST_CHECK(notes->trouble.has_value() && notes->trouble->log.empty());
    const android::App* plain = runner->find("org.example.plain");
    TEST_CHECK(plain != nullptr && plain->name == "org.example.plain" && plain->internet == false);
    TEST_CHECK(notes->fullRate == false && !plain->fullRate.has_value()); // only a game has it
    TEST_CHECK(!plain->trouble.has_value() && !plain->size.has_value() && !plain->sharpness.has_value());
    TEST_CHECK(runner->every.place == "Kathmandu" && !runner->every.keepRunning && runner->every.backSwipe);
    TEST_CHECK(runner->every.keepClosed == false && !runner->every.ownRoot); // the second: an older runner
    TEST_CHECK(!runner->every.developer);
    TEST_CHECK(runner->every.folders.size() == 2 && !runner->every.folders.at("movies"));
    TEST_CHECK(runner->every.passwordApp.empty() && runner->every.passwordApps.size() == 1);
    TEST_CHECK(runner->hasPart("web") && !runner->hasPart("google") && !runner->hasPart("voices"));
    TEST_CHECK(!android::parseRunner("droiduin: no").has_value());
    TEST_CHECK(!android::parseRunner("[]").has_value());
  }

  void accessAndConnectionsAreRead() {
    auto runner = android::parseRunner(R"({
      "apps": [
        {"package": "org.example.maps", "cgroup": "/user.slice/maps", "connects_to": [
           {"name": "tiles.example.com", "time": 1767000000, "blocked": true}, {"time": 5}, "odd"],
         "install_apps": false, "full_access": true, "device": "pixel_9", "vpn": true, "powers": "ask", "paused": true},
        {"package": "org.example.offline"}],
      "helpers": [{"package": "org.example.signin", "name": "Sign-in", "cgroup": null}, {"package": "../x"}],
      "every_app": {"record_connections": true, "http_proxy": null, "socks_proxy": "127.0.0.1:1080",
        "only_proxy": false, "device": "pixel_9", "devices": [{"key": "pixel_9", "name": "Pixel 9"}, {"name": "?"}],
        "draw_with": "gl", "own_root": false, "developer": true},
      "parts": [{"key": "google", "added": true, "update": true, "push": true, "device_check": false}]})");
    TEST_CHECK(runner.has_value() && runner->helpers.size() == 1 && runner->helpers[0].cgroup.empty());
    TEST_CHECK(runner->part("google")->update && runner->part("google")->push);
    android::choose(*runner, "", "google.push", "no");
    android::choose(*runner, "", "google.device-check", "yes");
    TEST_CHECK(!runner->part("google")->push && runner->part("google")->deviceCheck);
    const android::App* maps = runner->find("org.example.maps");
    TEST_CHECK(maps->reached.has_value() && maps->reached->size() == 1 && maps->reached->front().blocked);
    TEST_CHECK(maps->installApps == false && maps->fullAccess == true && maps->device == "pixel_9" && maps->vpn);
    TEST_CHECK(maps->powers == "ask" && maps->paused && runner->every.ownRoot == false);
    TEST_CHECK(runner->every.developer == true);
    const android::App* offline = runner->find("org.example.offline");
    TEST_CHECK(!offline->reached.has_value() && !offline->fullAccess.has_value() && !offline->device.has_value());
    TEST_CHECK(runner->every.recordConnections && !runner->every.onlyProxy && runner->every.httpProxy.empty());
    TEST_CHECK(runner->every.devices.size() == 1 && runner->every.drawWith == "gl");

    android::choose(*runner, "", "socks_proxy", "default");
    android::choose(*runner, "org.example.maps", "device", "default");
    android::choose(*runner, "org.example.maps", "full_access", "no");
    TEST_CHECK(runner->every.socksProxy.empty());
    TEST_CHECK(maps->device == "" && maps->fullAccess == false);
  }

  void phoneIsRead() {
    const auto apps = android::parsePhoneApps(R"({"format": 1, "apps": [
      {"package": "org.b", "name": "beta", "version": "2", "version_code": 9, "bytes": 5,
       "code": {"arm64-v8a": ["libx.so"], "x86_64": ["libx.so"]}},
      {"package": "org.a", "name": " Alpha ", "code": {"arm64-v8a": ["libx.so"]}},
      {"package": "org.c", "name": "Gamma", "code": {"x86_64": []}},
      {"package": "/org", "name": "Bad"}, {"package": "org/evil.a", "name": "Bad"}]})");
    TEST_CHECK(apps.has_value() && apps->size() == 3);
    TEST_CHECK((*apps)[0].name == "Alpha" && (*apps)[1].name == "beta" && (*apps)[2].name == "Gamma");
    TEST_CHECK(!android::runsHere((*apps)[0], false) && android::runsHere((*apps)[0], true));
    TEST_CHECK(android::runsHere((*apps)[1], false));
    TEST_CHECK(android::runsHere((*apps)[2], false)); // no code of its own
    TEST_CHECK(!android::parsePhoneApps("").has_value());
    TEST_CHECK(android::named(*apps, "ALPHA") == &(*apps)[0] && android::named(*apps, " be ta") == &(*apps)[1]);
    TEST_CHECK(android::named(*apps, "gam") == &(*apps)[2]);
    TEST_CHECK(android::named(*apps, "al") == nullptr && android::named(*apps, "pha") == nullptr);
    TEST_CHECK(android::named(*apps, "alpha beta") == nullptr && android::named(*apps, "") == nullptr);
  }

  void namesStayInTheirFolder() {
    TEST_CHECK(android::validApkName("base.apk") && android::validApkName("split_config.x86_64.apk"));
    TEST_CHECK(!android::validApkName("../base.apk") && !android::validApkName(".apk"));
    TEST_CHECK(!android::validApkName("a/b.apk") && !android::validApkName("base.sh"));
    TEST_CHECK(android::validPackage("org.example_one.App"));
    TEST_CHECK(!android::validPackage("..") && !android::validPackage("org..a") && !android::validPackage("org"));
    TEST_CHECK(!android::validPackage("org.a b") && !android::validPackage(""));
  }

  void fileIsInspected() {
    const auto app = android::parseInspected(
        "package org.example.chat\nversion-name 2.1\nlabel Chat with spaces\npermission android.permission.CAMERA\n"
        "installed-version-name 2.0\nsignature unsigned\n"
    );
    TEST_CHECK(app.package == "org.example.chat" && app.label == "Chat with spaces" && app.version == "2.1");
    TEST_CHECK(app.installedVersion == "2.0" && app.unsignedFile && !app.otherSigner && !app.refused);
    const auto refused = android::parseInspected("package a.b\nrefused no code\nnative-code needs-arm-translation\n");
    TEST_CHECK(refused.refused && refused.phoneOnly);
    TEST_CHECK(android::parseInspected("package a.b\n").label == "a.b");
  }

  void problemsAreFound() {
    const auto problems = android::parseDoctor(R"({"checks": [
      {"id": "java", "title": "Java", "status": "ok", "detail": "fine", "fixable": false},
      {"id": "pipewire", "title": "PipeWire", "status": "warn", "detail": "no sound", "fixable": false},
      {"id": "webview", "title": "WebView", "status": "info", "detail": "not installed", "fixable": false},
      {"id": "hub", "title": "Hub", "status": "warn", "detail": "missing", "fixable": false},
      {"id": "stale-caches", "title": "Old caches", "status": "info", "detail": "1 GB", "fixable": true}]})");
    TEST_CHECK(problems.has_value() && problems->size() == 2);
    TEST_CHECK((*problems)[0].kind == "pipewire" && (*problems)[1].fixable);
    TEST_CHECK(!android::parseDoctor("x").has_value());
  }

  void sizesAndReasons() {
    TEST_CHECK(android::megabytes(383'778'816) == "366 MB");
    TEST_CHECK(android::megabytes(1'288'490'189) == "1.2 GB");
    TEST_CHECK(android::megabytes(1000).empty());
    TEST_CHECK(android::reason("Looking…\ndroiduin: no such app\n\n") == "no such app");
    TEST_CHECK(android::reason("").empty());
  }

  void showsWhatAppsUsed() {
    const auto runner = android::parseRunner(R"({"format": 1, "apps": [
      {"package": "org.talk", "name": "Talk", "may_use": [{"key": "microphone", "value": "allow", "used": 100},
                                                          {"key": "contacts", "value": "allow", "used": 300},
                                                          {"key": "camera", "value": "ask", "used": null}]},
      {"package": "org.maps", "name": "Maps", "may_use": [{"key": "location", "value": "allow", "used": 200}]}
    ]})");
    TEST_CHECK(runner.has_value());
    const auto shown = [&](const std::vector<std::pair<std::string, std::string>>& recording) {
      std::string out;
      for (const android::Used& use : android::recentlyUsed(*runner, recording)) {
        out += use.app->name + ":" + use.key + (use.now ? "! " : " ");
      }
      return out;
    };
    TEST_CHECK(shown({}) == "Talk:contacts Maps:location Talk:microphone ");
    TEST_CHECK(shown({{"Talk", "microphone"}, {"Other", "camera"}}) == "Talk:microphone! Talk:contacts Maps:location ");
  }

} // namespace

TEST_MAIN(android_info) {
  runnerIsRead();
  accessAndConnectionsAreRead();
  phoneIsRead();
  namesStayInTheirFolder();
  fileIsInspected();
  problemsAreFound();
  sizesAndReasons();
  showsWhatAppsUsed();
  return 0;
}
