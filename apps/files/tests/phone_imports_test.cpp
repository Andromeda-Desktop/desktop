#include "phone_imports.h"
#include "protocols/async_file_writer.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <filesystem>
#include <future>
#include <print>
#include <set>
#include <string>
#include <unistd.h>

TEST_MAIN(phone_imports) {
  int failures = 0;
  const auto expect = [&](bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "phone_imports_test: {}", what);
      ++failures;
    }
  };
  using Photos = std::set<std::string>;
  char tmpl[] = "/tmp/phone-imports-XXXXXX";
  const std::filesystem::path root = ::mkdtemp(tmpl);
  ::setenv("XDG_STATE_HOME", root.c_str(), 1);

  expect(phone_imports::load("a").photos.empty(), "a phone without imports has some");
  // Each photo counts as soon as it is here: the window can close after any of them.
  phone_imports::remember("a", "DCIM/1.jpg");
  expect(phone_imports::load("a").photos == Photos{"DCIM/1.jpg"}, "the first photo of an import is not kept");
  phone_imports::remember("a", "DCIM/2.jpg");
  phone_imports::remember("a", "DCIM/2.jpg");
  phone_imports::remember("b", "DCIM/1.jpg");
  phone_imports::setDestination("a", "/home/me/Trip");
  phone_imports::remember("a", "DCIM/3.jpg"); // from another window, which knows of no folder
  const auto a = phone_imports::load("a");
  expect(a.photos == Photos{"DCIM/1.jpg", "DCIM/2.jpg", "DCIM/3.jpg"}, "a photo of the import is lost");
  expect(a.destination == "/home/me/Trip", "the folder is lost");
  expect(phone_imports::load("b").photos == Photos{"DCIM/1.jpg"} && phone_imports::load("b").destination.empty(),
         "two phones share an import");

  // The writes run on another thread: the folder goes once they are done.
  std::promise<void> written;
  andromeda::runFileOpAsync([&written] {
    written.set_value();
    return true;
  });
  written.get_future().wait();

  std::filesystem::remove_all(root);
  if (failures == 0) {
    std::println("phone_imports_test: all passed");
  }
  return failures == 0 ? 0 : 1;
}
