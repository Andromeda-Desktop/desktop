// What the next boot makes of a hibernate trial that still says "pending": it failed, unless the machine is known to
// have come back and only the check was left unanswered.
#include "dbus/logind/power_config_service.h"
#include "dbus/system_bus.h"
#include "protocols/async_file_writer.h"
#include "tests/test_check.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

namespace {

  std::filesystem::path trialFile() {
    return std::filesystem::path(std::getenv("ANDROMEDA_STATE_HOME")) / "andromeda/shell/hibernate-trial";
  }

  // The service writes off the loop.
  void landed() {
    while (andromeda::pendingFileText(trialFile()).has_value()) {
      std::this_thread::yield();
    }
  }

  std::string read() {
    landed();
    std::ifstream in(trialFile());
    return {std::istreambuf_iterator<char>(in), {}};
  }

  void write(const std::string& text) {
    landed();
    std::filesystem::create_directories(trialFile().parent_path());
    std::ofstream(trialFile()) << text;
  }

} // namespace

int main() {
  // Not under /tmp: a write to memory never counts as one that blocks a loop.
  char root[] = "/var/tmp/andromeda-hibernate-trial.XXXXXX";
  TEST_CHECK(::mkdtemp(root) != nullptr);
  const andromeda::LoopThreadScope loop;
  ::setenv("ANDROMEDA_STATE_HOME", root, 1);
  // No password question can open: the check ends as a cancelled one does.
  ::setenv("PATH", root, 1);
  std::string boot;
  std::ifstream("/proc/sys/kernel/random/boot_id") >> boot;
  SystemBus bus;

  write("pending another-boot 5\n");
  TEST_CHECK(PowerConfigService(bus).state().trial == "failed");

  write("pending another-boot 5 resumed\n");
  TEST_CHECK(PowerConfigService(bus).state().trial.empty());

  // In the boot of the trial the check is asked again, and a resume is noted before it.
  write("pending " + boot + " 5\n");
  {
    PowerConfigService service(bus);
    TEST_CHECK(service.state().trial == "pending" && read() == "pending " + boot + " 5\n");
    service.onResumed();
    TEST_CHECK(service.state().trial == "pending" && read() == "pending " + boot + " 5 resumed\n");
  }
  TEST_CHECK(andromeda::blockingLoopWrites() == 0);
  landed();
  std::filesystem::remove_all(root);
}
