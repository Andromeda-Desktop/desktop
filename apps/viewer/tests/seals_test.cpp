#include "seal_keys.h"
#include "seals.h"

#include <gnutls/pkcs12.h>
#include <gnutls/pkcs7.h>
#include <gnutls/x509.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

using namespace viewer;
namespace fs = std::filesystem;

namespace {
  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "failed: %s\n", what);
      std::exit(1);
    }
  }

  template <typename T> void put(std::vector<std::uint8_t>& to, const T& v) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
    to.insert(to.end(), p, p + sizeof(v));
  }
  void put(std::vector<std::uint8_t>& to, const char* text) {
    put(to, static_cast<std::uint32_t>(std::strlen(text)));
    to.insert(to.end(), text, text + std::strlen(text));
  }

  void reply() {
    std::vector<std::uint8_t> bytes;
    for (const std::uint32_t v : {0U, 2U, 1U, 3U}) {
      put(bytes, v);
    }
    put(bytes, RectF{10.0F, 20.0F, 110.0F, 60.0F});
    put(bytes, std::int64_t{1'798'273'200});
    put(bytes, std::int64_t{1'900'000'000});
    put(bytes, Seal::Print{7});
    put(bytes, 2U);
    for (const char* text : {"आशा राई", "", "", "I agree"}) {
      put(bytes, text);
    }
    put(bytes, 5U);
    put(bytes, 0xffffffffU);
    put(bytes, "Tenant");
    put(bytes, 6U);
    put(bytes, 1U);
    put(bytes, "");
    const auto seals = readSeals(bytes, 1);
    check(seals.size() == 1, "one seal");
    const Seal& s = seals.front();
    check(s.name == "आशा राई" && s.reason == "I agree" && s.valid && !s.altered && s.page == 3U && s.trust == Seal::Trust::Own, "what it says");
    check(s.changes == std::vector<SealChange>{{SealChange::Kind::Filled, std::nullopt, "Tenant"}, {SealChange::Kind::Marked, 1U, ""}}, "its changes");
    check(standing(seals) == Sealed::Added, "added to");
    check(readSeals(std::span(bytes).first(bytes.size() - 1), 1).empty(), "a cut reply is none");
    check(readSeals(bytes, 2).empty(), "one that is not there");
  }

  void worst() {
    Seal holds;
    holds.state = Seal::State::Sound;
    Seal altered = holds;
    altered.altered = true;
    Seal broken;
    broken.state = Seal::State::Broken;
    Seal old;
    old.state = Seal::State::Outdated;
    check(standing({}) == Sealed::None, "none");
    check(standing({holds}) == Sealed::Holds, "holds");
    check(standing({holds, old}) == Sealed::Unclear, "unclear");
    check(standing({altered, holds}) == Sealed::Altered, "altered");
    check(standing({altered, broken, holds}) == Sealed::Broken, "broken");
  }

  bool good(const std::vector<std::uint8_t>& der, std::string_view of, std::string_view name) {
    gnutls_pkcs7_t cms = nullptr;
    gnutls_pkcs7_init(&cms);
    const gnutls_datum_t d{const_cast<unsigned char*>(der.data()), static_cast<unsigned>(der.size())};
    gnutls_datum_t raw{};
    gnutls_x509_crt_t crt = nullptr;
    gnutls_x509_crt_init(&crt);
    const gnutls_datum_t data{reinterpret_cast<unsigned char*>(const_cast<char*>(of.data())), static_cast<unsigned>(of.size())};
    const bool ok = gnutls_pkcs7_import(cms, &d, GNUTLS_X509_FMT_DER) >= 0 && gnutls_pkcs7_get_crt_raw2(cms, 0, &raw) >= 0
        && gnutls_x509_crt_import(crt, &raw, GNUTLS_X509_FMT_DER) >= 0 && gnutls_pkcs7_verify_direct(cms, crt, 0, &data, 0) >= 0
        && std::string_view(reinterpret_cast<char*>(raw.data), raw.size).contains(name);
    gnutls_free(raw.data);
    gnutls_x509_crt_deinit(crt);
    gnutls_pkcs7_deinit(cms);
    return ok;
  }

  std::vector<std::uint8_t> bytesOf(std::string_view text) { return {text.begin(), text.end()}; }

  // The key of a kept file as another program would hand it over.
  void write12(const std::string& from, const fs::path& to, const char* password) {
    std::ifstream in(from);
    const std::string pem((std::istreambuf_iterator<char>(in)), {});
    const gnutls_datum_t d{reinterpret_cast<unsigned char*>(const_cast<char*>(pem.data())), static_cast<unsigned>(pem.size())};
    gnutls_x509_crt_t crt = nullptr;
    gnutls_x509_privkey_t key = nullptr;
    gnutls_x509_crt_init(&crt);
    gnutls_x509_privkey_init(&key);
    check(gnutls_x509_crt_import(crt, &d, GNUTLS_X509_FMT_PEM) >= 0 && gnutls_x509_privkey_import2(key, &d, GNUTLS_X509_FMT_PEM, nullptr, 0) >= 0, "the kept file opens");
    std::array<unsigned char, 20> id{};
    std::size_t size = id.size();
    gnutls_x509_crt_get_key_id(crt, 0, id.data(), &size);
    const gnutls_datum_t both{id.data(), static_cast<unsigned>(size)};
    gnutls_datum_t shut{};
    gnutls_x509_privkey_export2_pkcs8(key, GNUTLS_X509_FMT_DER, password, GNUTLS_PKCS_PBES2_AES_256, &shut);
    gnutls_pkcs12_t p12 = nullptr;
    gnutls_pkcs12_init(&p12);
    gnutls_pkcs12_bag_t certs = nullptr;
    gnutls_pkcs12_bag_t keys = nullptr;
    gnutls_pkcs12_bag_init(&certs);
    gnutls_pkcs12_bag_init(&keys);
    gnutls_pkcs12_bag_set_key_id(certs, static_cast<unsigned>(gnutls_pkcs12_bag_set_crt(certs, crt)), &both);
    gnutls_pkcs12_bag_set_key_id(keys, static_cast<unsigned>(gnutls_pkcs12_bag_set_data(keys, GNUTLS_BAG_PKCS8_ENCRYPTED_KEY, &shut)), &both);
    gnutls_pkcs12_bag_encrypt(certs, password, GNUTLS_PKCS_PBES2_AES_256);
    gnutls_pkcs12_set_bag(p12, certs);
    gnutls_pkcs12_set_bag(p12, keys);
    gnutls_pkcs12_generate_mac(p12, password);
    gnutls_datum_t out{};
    check(gnutls_pkcs12_export2(p12, GNUTLS_X509_FMT_DER, &out) >= 0, "a file to add");
    std::ofstream(to, std::ios::binary).write(reinterpret_cast<char*>(out.data), out.size);
    gnutls_free(out.data);
    gnutls_free(shut.data);
    gnutls_pkcs12_bag_deinit(certs);
    gnutls_pkcs12_bag_deinit(keys);
    gnutls_pkcs12_deinit(p12);
    gnutls_x509_privkey_deinit(key);
    gnutls_x509_crt_deinit(crt);
  }

  void keep(const fs::path& home) {
    const auto files = [] {
      auto all = keys::list();
      std::erase_if(all, [](const keys::Key& k) { return k.token; });
      return all;
    };
    check(files().empty(), "nothing yet");
    const auto open = keys::make("Mohan Thapa", "");
    check(open.fault == keys::Fault::None, "made");
    write12(open.id, home / "one.p12", "from outside");
    const auto shut = keys::make("आशा राई", "secret");
    auto all = files();
    check(all.size() == 2 && !std::ranges::contains(all, std::string{}, &keys::Key::name), "both are there");
    const auto asha = std::ranges::find(all, "आशा राई", &keys::Key::name);
    check(asha != all.end() && asha->asks && asha->issuer.empty() && asha->id == shut.id, "the one with a password");
    struct stat st{};
    check(stat(shut.id.c_str(), &st) == 0 && (st.st_mode & 077) == 0, "nobody else can read it");
    keys::use(shut.id);
    check(files().front().id == shut.id, "the one used last is first");

    const auto one = bytesOf("the file up to there, ");
    const auto two = bytesOf("and after it");
    const std::array<std::span<const std::uint8_t>, 2> parts{one, two};
    check(keys::sign(shut.id, "wrong", parts).fault == keys::Fault::Password, "a wrong password");
    const auto signature = keys::sign(shut.id, "secret", parts);
    check(signature.fault == keys::Fault::None && good(signature.der, "the file up to there, and after it", "आशा राई"), "signed");
    check(!good(signature.der, "the file up to there, and after it.", "आशा राई"), "of these bytes only");
    check(good(keys::sign(open.id, "", parts).der, "the file up to there, and after it", "Mohan"), "signed without a password");

    std::string bytes = keys::remove(open.id);
    check(files().size() == 1 && !bytes.empty(), "taken away");
    check(keys::restore(open.id, bytes) && files().size() == 2, "and put back");
    keys::remove(open.id);
    check(keys::add(home / "one.p12", "no").fault == keys::Fault::Password, "a file with another password");
    check(keys::add(home / "none.p12", "").fault == keys::Fault::Unreadable, "no file");
    const auto added = keys::add(home / "one.p12", "from outside");
    check(added.fault == keys::Fault::None && added.id == open.id, "the same one is back");
    check(keys::sign(added.id, "from outside", parts).fault == keys::Fault::None, "and signs");
    keys::remove((home / "one.p12").string());
    check(fs::exists(home / "one.p12"), "it takes away only what it keeps");

    const Seal::Print print{1, 2, 3};
    check(!keys::known(print), "nobody known");
    keys::know(print, true);
    keys::know(print, true);
    check(keys::known(print), "known");
    keys::know(print, false);
    check(!keys::known(print), "not any more");
  }
} // namespace

int main() {
  const fs::path home = fs::temp_directory_path() / ("viewer-seals-" + std::to_string(getpid()));
  fs::create_directories(home);
  setenv("XDG_DATA_HOME", home.c_str(), 1);
  reply();
  worst();
  keep(home);
  fs::remove_all(home);
  return 0;
}
