#include "system/launch_files.h"
#include "tests/test_main.h"

#include <cstdio>
#include <print>
#include <string>
#include <vector>

TEST_MAIN(launch_files) {
  bool ok = true;
  const auto expect = [&ok](bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "launch_files_test: {}", message);
      ok = false;
    }
  };

  constexpr std::string_view maps =
      "5581-5582 r--p 00000000 103:07 11 /opt/google/chrome/chrome\n"
      "5582-5583 r-xp 00001000 103:07 11 /opt/google/chrome/chrome\n"
      "7f00-7f01 r--p 00000000 103:07 12 /opt/google/chrome/resources.pak\n"
      "7f01-7f02 rw-p 00000000 00:00 0 \n"
      "7f02-7f03 rw-p 00000000 00:00 0 [heap]\n"
      "7f03-7f04 rw-s 00000000 00:01 13 /memfd:shared (deleted)\n"
      "7f04-7f05 rw-s 00000000 00:1a 14 /dev/shm/.com.google.Chrome\n"
      "7f05-7f06 r-xp 00000000 103:07 15 /usr/lib/libold.so (deleted)\n"
      "7f06-7f07 r--s 00000000 103:07 16 /home/ann/.config/chrome/History\n"
      "7f07-7f08 r-xp 00000000 103:07 17 /home/ann/Apps/My App/lib one.so\n"
      "7f08-7f09 r--p 00000000 103:07 18 /home/anna/data.pak\n"
      "7f09-7f0a r--p 00000000 103:07 19 /run/user/1000/x";
  const std::vector<std::string> want{
      "/home/ann/Apps/My App/lib one.so", "/home/anna/data.pak", "/opt/google/chrome/chrome",
      "/opt/google/chrome/resources.pak"
  };
  expect(launch_files::startFiles(maps, "/home/ann") == want, "the files a start reads, each once, no private data");
  expect(launch_files::startFiles("", "/home/ann").empty(), "no maps, no files");

  expect(launch_files::isServiceOf("app-google\\x2dchrome@db66.service", "google-chrome"), "an escaped id matches");
  expect(!launch_files::isServiceOf("app-google\\x2dchrome\\x2dbeta@db66.service", "google-chrome"), "a longer id differs");
  expect(!launch_files::isServiceOf("app-google\\x2dchrome-12.scope", "google-chrome"), "a scope is no launch service");
  expect(!launch_files::isServiceOf("app-@db66.service", ""), "no id matches nothing");
  return ok ? 0 : 1;
}
