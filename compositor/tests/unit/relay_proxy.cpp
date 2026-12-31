#include "check.h"
#include "core/relay_env.h"

#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <unistd.h>

namespace {

  const std::string kRelay = "http://127.0.0.1:4000";

  void clearProxyVariables() {
    for (const char* name :
         {"http_proxy", "HTTP_PROXY", "https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY", "no_proxy", "NO_PROXY"}) {
      unsetenv(name);
    }
  }

  std::string said(const relay_proxy::Environment& environment) {
    std::string out;
    for (const auto& [name, value] : environment) {
      out += std::format("{}={};", name, value);
    }
    return out;
  }

  const std::string kAll =
      std::format("http_proxy={0};HTTP_PROXY={0};https_proxy={0};HTTPS_PROXY={0};all_proxy={0};ALL_PROXY={0};", kRelay);
  const std::string kDirect = "no_proxy=localhost,127.0.0.1,::1;NO_PROXY=localhost,127.0.0.1,::1;";

} // namespace

ANDROMEDA_TEST(onlyTheRelaysOwnAddressIsRead) {
  CHECK_EQ(relay_proxy::fileAddress(kRelay + "\n"), kRelay);
  CHECK_EQ(relay_proxy::fileAddress(kRelay), kRelay);
  for (const char* other :
       {"", "\n", "http://127.0.0.1:", "http://127.0.0.1:0", "http://127.0.0.1:080", "http://127.0.0.1:65536",
        "http://127.0.0.1:4000/", "http://127.0.0.1:4000\n\n", " http://127.0.0.1:4000", "http://localhost:4000",
        "https://127.0.0.1:4000", "http://10.0.0.1:4000", "http://127.0.0.1:4000@other:1"}) {
    CHECK_EQ(relay_proxy::fileAddress(other), std::string{});
  }
}

ANDROMEDA_TEST(anotherProxyIsLeftAlone) {
  clearProxyVariables();
  CHECK_EQ(said(relay_proxy::environment("")), std::string{});
  CHECK_EQ(said(relay_proxy::environment(kRelay)), kAll + kDirect);
  setenv("http_proxy", kRelay.c_str(), 1);
  CHECK_EQ(said(relay_proxy::environment(kRelay)), kAll + kDirect);
  setenv("no_proxy", "intranet", 1);
  CHECK_EQ(said(relay_proxy::environment(kRelay)), kAll + "NO_PROXY=localhost,127.0.0.1,::1;");
  setenv("HTTPS_PROXY", "http://other:1", 1);
  CHECK_EQ(said(relay_proxy::environment(kRelay)), std::string{});
  clearProxyVariables();
}

ANDROMEDA_TEST(theAddressFileIsReadAtEachCall) {
  clearProxyVariables();
  const auto runtime = std::filesystem::temp_directory_path() / std::format("relay-proxy-{}", getpid());
  const auto file = runtime / "andromeda-proxy" / "address";
  std::filesystem::create_directories(file.parent_path());
  setenv("XDG_RUNTIME_DIR", runtime.c_str(), 1);

  CHECK_EQ(said(andromeda::relayProxyEnvironment()), std::string{});
  std::ofstream(file) << kRelay << '\n';
  CHECK_EQ(said(andromeda::relayProxyEnvironment()), kAll + kDirect);
  std::ofstream(file) << "http://other:1\n";
  CHECK_EQ(said(andromeda::relayProxyEnvironment()), std::string{});

  // A link is not the relay's file.
  std::ofstream(runtime / "elsewhere") << kRelay << '\n';
  std::filesystem::remove(file);
  std::filesystem::create_symlink(runtime / "elsewhere", file);
  CHECK_EQ(said(andromeda::relayProxyEnvironment()), std::string{});

  std::filesystem::remove_all(runtime);
}

int main() { return RUN_TESTS(); }
