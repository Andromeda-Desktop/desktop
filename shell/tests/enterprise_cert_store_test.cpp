#include "dbus/network/enterprise_cert_store.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

  namespace fs = std::filesystem;

  std::string contentOf(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  }

  unsigned modeOf(const std::string& path) {
    struct stat info{};
    return ::stat(path.c_str(), &info) == 0 ? (info.st_mode & 07777U) : 0U;
  }

} // namespace

TEST_MAIN(enterprise_cert_store) {
  const fs::path root = fs::temp_directory_path() / ("cert-store-test-" + std::to_string(::getpid()));
  fs::remove_all(root);
  fs::create_directories(root);
  ::setenv("XDG_DATA_HOME", (root / "data").c_str(), 1);

  const fs::path store = network_enterprise::certStoreDirectory();
  TEST_CHECK(store == root / "data" / "andromeda" / "wifi-certs");

  // Trusted server bytes land in the store as a private file with the same bytes.
  const std::vector<std::uint8_t> der{0x30, 0x82, 0x00, 0x04, 0x00, 0xff, 0x10, 0x00};
  const auto stored = network_enterprise::storeCertificateBytes(der);
  TEST_CHECK(stored.has_value());
  if (stored.has_value()) {
    TEST_CHECK(fs::path(*stored).parent_path() == store);
    TEST_CHECK(fs::path(*stored).extension() == ".der");
    TEST_CHECK(modeOf(*stored) == 0600U);
    TEST_CHECK(contentOf(*stored) == std::string(der.begin(), der.end()));
    TEST_CHECK(modeOf(store.string()) == 0700U);

    // Every copy gets its own name.
    const auto second = network_enterprise::storeCertificateBytes(der);
    TEST_CHECK(second.has_value() && *second != *stored);

    // Only a file inside the store is removed.
    network_enterprise::removeStoredCertificate(*stored);
    TEST_CHECK(!fs::exists(*stored));
    if (second.has_value()) {
      network_enterprise::removeStoredCertificate(*second);
    }
  }

  // Nothing to store, or too much to be a certificate.
  TEST_CHECK(!network_enterprise::storeCertificateBytes({}).has_value());
  const std::vector<std::uint8_t> huge((1U << 20U) + 1U, 0x41);
  TEST_CHECK(!network_enterprise::storeCertificateBytes(huge).has_value());

  // A picked file is copied the same way, keeping its type hint.
  const fs::path source = root / "ca.crt";
  {
    std::ofstream out(source, std::ios::binary);
    out << "-----BEGIN CERTIFICATE-----\n";
  }
  const auto copy = network_enterprise::storeCertificateCopy(source.string());
  TEST_CHECK(copy.has_value());
  if (copy.has_value()) {
    TEST_CHECK(fs::path(*copy).extension() == ".crt");
    TEST_CHECK(modeOf(*copy) == 0600U);
    TEST_CHECK(contentOf(*copy) == "-----BEGIN CERTIFICATE-----\n");
  }

  fs::remove_all(root);
  return 0;
}
