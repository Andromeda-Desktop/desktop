#include "auth/pam_fingerprint.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace fs = std::filesystem;

namespace {

  struct PamDirs {
    fs::path root;
    fs::path etc;
    fs::path vendor;

    PamDirs() {
      char name[] = "/tmp/pam-fingerprint-XXXXXX";
      TEST_CHECK(::mkdtemp(name) != nullptr);
      root = name;
      etc = root / "etc";
      vendor = root / "vendor";
      fs::create_directories(etc);
      fs::create_directories(vendor);
    }
    ~PamDirs() { fs::remove_all(root); }

    void write(const fs::path& dir, const char* service, std::string_view text) const {
      std::ofstream(dir / service) << text;
    }
    [[nodiscard]] bool found(const std::string& service) const {
      return pam_fingerprint::optionalIn({etc, vendor}, service);
    }
  };

} // namespace

TEST_MAIN(pam_fingerprint) {
  const PamDirs pam;
  pam.write(pam.etc, "andromeda-lock", "auth requisite pam_faillock.so preauth\n@include common-auth\n");
  TEST_CHECK(!pam.found("andromeda-lock"));

  pam.write(
      pam.etc, "common-auth", "# auth sufficient pam_fprintd.so\nauth [success=1 default=ignore] pam_unix.so nullok\n"
  );
  TEST_CHECK(!pam.found("andromeda-lock"));

  // What pam-auth-update writes for the fprintd profile.
  pam.write(
      pam.etc, "common-auth",
      "auth\t[success=2 default=ignore]\tpam_fprintd.so max-tries=1 timeout=10\n"
      "auth\t[success=1 default=ignore]\tpam_unix.so nullok try_first_pass\n"
  );
  TEST_CHECK(pam.found("andromeda-lock"));

  // A finger the administrator demands stays a demand.
  pam.write(pam.etc, "common-auth", "auth required pam_fprintd.so\n");
  TEST_CHECK(!pam.found("andromeda-lock"));

  // Only the auth part of the stack runs at an unlock.
  pam.write(pam.etc, "common-auth", "session optional pam_fprintd.so\n");
  TEST_CHECK(!pam.found("andromeda-lock"));

  // Arch's form, with the stack in the vendor directory until /etc has its own.
  pam.write(pam.etc, "arch-lock", "auth include system-auth\n");
  pam.write(pam.vendor, "system-auth", "auth sufficient pam_fprintd.so\n");
  TEST_CHECK(pam.found("arch-lock"));
  pam.write(pam.etc, "system-auth", "auth required pam_unix.so\n");
  TEST_CHECK(!pam.found("arch-lock"));

  // A stack that includes itself ends.
  pam.write(pam.etc, "loop", "auth include loop\n");
  TEST_CHECK(!pam.found("loop"));
  return 0;
}
