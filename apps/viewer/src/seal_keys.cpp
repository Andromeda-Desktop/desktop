#include "seal_keys.h"

#include "protocols/async_file_writer.h"

#include <glib.h>
#include <gnutls/abstract.h>
#include <gnutls/crypto.h>
#include <gnutls/gnutls.h>
#include <gnutls/pkcs11.h>
#include <gnutls/pkcs12.h>
#include <gnutls/pkcs7.h>
#include <gnutls/x509.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <ctime>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

namespace viewer::keys {

  namespace {
    namespace fs = std::filesystem;

    constexpr const char* kSigningCertificate = "1.2.840.113549.1.9.16.2.47"; // RFC 5035
    constexpr const char* kForDocuments = "1.3.6.1.5.5.7.3.36";              // RFC 9336
    constexpr std::size_t kLargest = 1U << 20;                              // of a file with a key
    constexpr int kYears = 10;

    template <auto Free> struct Freed {
      template <typename T> void operator()(T* p) const { Free(p); }
    };
    template <typename T, auto Free> using Held = std::unique_ptr<std::remove_pointer_t<T>, Freed<Free>>;
    using Cert = Held<gnutls_x509_crt_t, gnutls_x509_crt_deinit>;
    using Private = Held<gnutls_x509_privkey_t, gnutls_x509_privkey_deinit>;
    using Signing = Held<gnutls_privkey_t, gnutls_privkey_deinit>;

    struct Owned { // GnuTLS memory, wiped: it may hold a key
      gnutls_datum_t d{nullptr, 0};
      Owned() = default;
      Owned(const Owned&) = delete;
      Owned& operator=(const Owned&) = delete;
      ~Owned() {
        if (d.data != nullptr) {
          gnutls_memset(d.data, 0, d.size);
          gnutls_free(d.data);
        }
      }
    };

    gnutls_datum_t datum(std::string_view text) {
      return {reinterpret_cast<unsigned char*>(const_cast<char*>(text.data())), static_cast<unsigned>(text.size())};
    }

    fs::path folder() { return fs::path(g_get_user_data_dir()) / "andromeda" / "seals"; }
    bool onToken(const std::string& id) { return id.starts_with("pkcs11:"); }

    std::optional<std::string> readFile(const fs::path& path) {
      std::error_code ec;
      if (!fs::is_regular_file(path, ec) || fs::file_size(path, ec) > kLargest || ec) {
        return std::nullopt;
      }
      std::ifstream in(path, std::ios::binary);
      std::string out((std::istreambuf_iterator<char>(in)), {});
      return in.bad() ? std::nullopt : std::optional(std::move(out));
    }

    // Never readable for others.
    bool writeFile(const fs::path& path, std::string_view bytes, bool synced = true) {
      return andromeda::writeFileReplacing(path, bytes, {.fileMode = 0600, .dirMode = 0700, .synced = synced});
    }

    std::string part(gnutls_x509_crt_t crt, const char* oid, bool issuer) {
      std::array<char, 1024> text{};
      std::size_t size = text.size();
      const int ok = issuer ? gnutls_x509_crt_get_issuer_dn_by_oid(crt, oid, 0, 0, text.data(), &size)
                            : gnutls_x509_crt_get_dn_by_oid(crt, oid, 0, 0, text.data(), &size);
      std::string out;
      for (std::size_t i = 0; ok >= 0 && i < std::min(size, text.size()); ++i) {
        out += text[i] == '\\' && i + 1 < size ? text[++i] : text[i];
      }
      return out;
    }

    std::string firstOf(std::string a, std::string b) { return a.empty() ? std::move(b) : std::move(a); }

    std::string printOf(gnutls_x509_crt_t crt) {
      Seal::Print print{};
      std::size_t size = print.size();
      std::string out;
      if (gnutls_x509_crt_get_fingerprint(crt, GNUTLS_DIG_SHA256, print.data(), &size) >= 0) {
        for (const std::uint8_t b : print) {
          out += std::format("{:02x}", b);
        }
      }
      return out;
    }

    // Whether it may sign, going by itself.
    bool canSeal(gnutls_x509_crt_t crt) {
      unsigned usage = 0;
      const std::time_t now = std::time(nullptr);
      // One that vouches for itself often says that it could for others too.
      return gnutls_x509_crt_get_expiration_time(crt) > now
          && (gnutls_x509_crt_get_ca_status(crt, nullptr) <= 0 || gnutls_x509_crt_check_issuer(crt, crt) != 0)
          && (gnutls_x509_crt_get_key_usage(crt, &usage, nullptr) < 0 || (usage & (GNUTLS_KEY_DIGITAL_SIGNATURE | GNUTLS_KEY_NON_REPUDIATION)) != 0);
    }

    Key described(gnutls_x509_crt_t crt) {
      Key key;
      key.name = firstOf(part(crt, GNUTLS_OID_X520_COMMON_NAME, false), part(crt, GNUTLS_OID_X520_ORGANIZATION_NAME, false));
      if (gnutls_x509_crt_check_issuer(crt, crt) == 0) {
        key.issuer = firstOf(part(crt, GNUTLS_OID_X520_ORGANIZATION_NAME, true), part(crt, GNUTLS_OID_X520_COMMON_NAME, true));
      }
      key.until = gnutls_x509_crt_get_expiration_time(crt);
      return key;
    }

    // The certificates of a file, the signer's first.
    std::vector<Cert> certsIn(const std::string& pem) {
      gnutls_x509_crt_t* all = nullptr;
      unsigned count = 0;
      std::vector<Cert> out;
      const gnutls_datum_t d = datum(pem);
      if (gnutls_x509_crt_list_import2(&all, &count, &d, GNUTLS_X509_FMT_PEM, 0) >= 0) {
        for (unsigned i = 0; i < count; ++i) {
          out.emplace_back(all[i]);
        }
        gnutls_free(all);
      }
      return out;
    }

    // The certificates and the key as one file under the certificate's own print.
    Added keep(const std::vector<gnutls_x509_crt_t>& certs, gnutls_x509_privkey_t key, const std::string& password) {
      std::string file;
      for (const gnutls_x509_crt_t crt : certs) {
        Owned pem;
        if (gnutls_x509_crt_export2(crt, GNUTLS_X509_FMT_PEM, &pem.d) < 0) {
          return {.fault = Fault::Failed};
        }
        file.append(reinterpret_cast<const char*>(pem.d.data), pem.d.size);
      }
      Owned pem;
      if (gnutls_x509_privkey_export2_pkcs8(key, GNUTLS_X509_FMT_PEM, password.empty() ? nullptr : password.c_str(),
                                            password.empty() ? static_cast<unsigned>(GNUTLS_PKCS_PLAIN) : static_cast<unsigned>(GNUTLS_PKCS_PBES2_AES_256),
                                            &pem.d) < 0) {
        return {.fault = Fault::Failed};
      }
      file.append(reinterpret_cast<const char*>(pem.d.data), pem.d.size);
      const fs::path path = folder() / (printOf(certs.front()).substr(0, 32) + ".pem");
      const bool good = writeFile(path, file);
      gnutls_memset(file.data(), 0, file.size());
      return good ? Added{.id = path.string()} : Added{.fault = Fault::Failed};
    }

    struct Pin {
      const std::string* text = nullptr;
      bool refused = false;
      bool last = false;
    };

    // Tried once: a token counts wrong PINs and locks itself.
    int pin(void* user, int attempt, const char* /*url*/, const char* /*label*/, unsigned flags, char* to, std::size_t room) {
      auto& p = *static_cast<Pin*>(user);
      p.last = (flags & (GNUTLS_PIN_FINAL_TRY | GNUTLS_PIN_COUNT_LOW)) != 0;
      if (attempt > 0 || (flags & GNUTLS_PIN_WRONG) != 0 || p.text->empty() || p.text->size() >= room) {
        p.refused = true;
        return GNUTLS_E_PKCS11_PIN_ERROR;
      }
      std::memcpy(to, p.text->c_str(), p.text->size() + 1);
      return 0;
    }

    void tokenKeys(std::vector<Key>& out) {
      for (unsigned i = 0;; ++i) {
        char* url = nullptr;
        if (gnutls_pkcs11_token_get_url(i, GNUTLS_PKCS11_URL_GENERIC, &url) < 0) {
          return;
        }
        const std::string token = url;
        gnutls_free(url);
        unsigned flags = 0;
        if (gnutls_pkcs11_token_get_flags(token.c_str(), &flags) < 0 || (flags & GNUTLS_PKCS11_TOKEN_TRUSTED) != 0) {
          continue; // the certificates this computer trusts look like a token too
        }
        gnutls_pkcs11_obj_t* objects = nullptr;
        unsigned count = 0;
        if (gnutls_pkcs11_obj_list_import_url4(&objects, &count, token.c_str(), GNUTLS_PKCS11_OBJ_FLAG_CRT) < 0) {
          continue;
        }
        for (unsigned k = 0; k < count; ++k) {
          gnutls_x509_crt_t raw = nullptr;
          char* address = nullptr;
          if (gnutls_x509_crt_init(&raw) >= 0) {
            const Cert crt(raw);
            if (gnutls_x509_crt_import_pkcs11(raw, objects[k]) >= 0 && canSeal(raw)
                && gnutls_pkcs11_obj_export_url(objects[k], GNUTLS_PKCS11_URL_GENERIC, &address) >= 0) {
              Key key = described(raw);
              key.id = address;
              key.token = true;
              key.asks = true;
              gnutls_free(address);
              if (!std::ranges::contains(out, key.id, &Key::id)) {
                out.push_back(std::move(key));
              }
            }
          }
          gnutls_pkcs11_obj_deinit(objects[k]);
        }
        gnutls_free(objects);
      }
    }

    // The key beside a certificate on a token: the same address, but for what it is and its label, which may differ.
    std::string privateUrl(const std::string& url) {
      std::string out = "pkcs11:";
      std::string_view left = std::string_view(url).substr(out.size());
      while (!left.empty()) {
        const std::size_t end = std::min(left.find(';'), left.size());
        const std::string_view one = left.substr(0, end);
        if (!one.starts_with("type=") && !one.starts_with("object=") && !one.starts_with("object-type=")) {
          out += std::string(one) + ';';
        }
        left.remove_prefix(std::min(end + 1, left.size()));
      }
      return out + "type=private";
    }

    fs::path lastUsed() { return folder() / "last"; }
    fs::path knownFile() { return folder() / "known"; }

    std::string hex(const Seal::Print& print) {
      std::string out;
      for (const std::uint8_t b : print) {
        out += std::format("{:02x}", b);
      }
      return out;
    }

    // RFC 5035: the signature says which certificate it was made with, so that no other can take its place.
    std::vector<std::uint8_t> ownCertificate(gnutls_x509_crt_t crt) {
      Seal::Print print{};
      std::size_t size = print.size();
      if (gnutls_x509_crt_get_fingerprint(crt, GNUTLS_DIG_SHA256, print.data(), &size) < 0) {
        return {};
      }
      std::vector<std::uint8_t> out{0x30, 0x26, 0x30, 0x24, 0x30, 0x22, 0x04, 0x20};
      out.insert(out.end(), print.begin(), print.end());
      return out;
    }
  } // namespace

  std::vector<Key> list() {
    std::vector<Key> out;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(folder(), ec)) {
      if (entry.path().extension() != ".pem") {
        continue;
      }
      auto file = readFile(entry.path());
      if (!file) {
        continue;
      }
      if (const auto certs = certsIn(*file); !certs.empty() && canSeal(certs.front().get())) {
        Key key = described(certs.front().get());
        key.id = entry.path().string();
        key.asks = file->contains("ENCRYPTED PRIVATE KEY");
        out.push_back(std::move(key));
      }
      gnutls_memset(file->data(), 0, file->size());
    }
    std::ranges::sort(out, {}, &Key::name);
    tokenKeys(out); // after the files: one comes and goes
    const std::string last = readFile(lastUsed()).value_or(std::string{});
    std::ranges::stable_partition(out, [&](const Key& k) { return k.id == last; });
    return out;
  }

  Added make(const std::string& name, const std::string& password) {
    gnutls_x509_crt_t rawCrt = nullptr;
    gnutls_x509_privkey_t rawKey = nullptr;
    if (gnutls_x509_privkey_init(&rawKey) < 0) {
      return {.fault = Fault::Failed};
    }
    const Private key(rawKey);
    if (gnutls_x509_crt_init(&rawCrt) < 0) {
      return {.fault = Fault::Failed};
    }
    const Cert crt(rawCrt);
    std::array<std::uint8_t, 16> serial{};
    std::array<std::uint8_t, 20> id{};
    std::size_t idSize = id.size();
    const std::time_t now = std::time(nullptr);
    // RSA: every program that checks seals reads it, old ones too.
    if (gnutls_rnd(GNUTLS_RND_RANDOM, serial.data(), serial.size()) < 0) {
      return {.fault = Fault::Failed};
    }
    serial[0] = static_cast<std::uint8_t>((serial[0] & 0x7fU) | 0x40U);
    const bool good = gnutls_x509_privkey_generate(rawKey, GNUTLS_PK_RSA, 3072, 0) >= 0 && gnutls_x509_crt_set_version(rawCrt, 3) >= 0
        && gnutls_x509_crt_set_serial(rawCrt, serial.data(), serial.size()) >= 0
        && gnutls_x509_crt_set_dn_by_oid(rawCrt, GNUTLS_OID_X520_COMMON_NAME, 0, name.data(), static_cast<unsigned>(name.size())) >= 0
        && gnutls_x509_crt_set_activation_time(rawCrt, now - 24 * 3600) >= 0
        && gnutls_x509_crt_set_expiration_time(rawCrt, now + static_cast<std::time_t>(kYears) * 366 * 24 * 3600) >= 0
        && gnutls_x509_crt_set_key(rawCrt, rawKey) >= 0 && gnutls_x509_crt_set_basic_constraints(rawCrt, 0, -1) >= 0
        && gnutls_x509_crt_set_key_usage(rawCrt, GNUTLS_KEY_DIGITAL_SIGNATURE | GNUTLS_KEY_NON_REPUDIATION) >= 0
        && gnutls_x509_crt_set_key_purpose_oid(rawCrt, kForDocuments, 0) >= 0
        && gnutls_x509_crt_set_key_purpose_oid(rawCrt, GNUTLS_KP_EMAIL_PROTECTION, 0) >= 0
        && gnutls_x509_crt_get_key_id(rawCrt, 0, id.data(), &idSize) >= 0 && gnutls_x509_crt_set_subject_key_id(rawCrt, id.data(), idSize) >= 0
        && gnutls_x509_crt_sign2(rawCrt, rawCrt, rawKey, GNUTLS_DIG_SHA256, 0) >= 0;
    return good ? keep({rawCrt}, rawKey, password) : Added{.fault = Fault::Failed};
  }

  Added add(const fs::path& file, const std::string& password) {
    auto bytes = readFile(file);
    gnutls_pkcs12_t raw = nullptr;
    if (!bytes || gnutls_pkcs12_init(&raw) < 0) {
      return {.fault = Fault::Unreadable};
    }
    const Held<gnutls_pkcs12_t, gnutls_pkcs12_deinit> p12(raw);
    const gnutls_datum_t d = datum(*bytes);
    if (gnutls_pkcs12_import(raw, &d, GNUTLS_X509_FMT_DER, 0) < 0 && gnutls_pkcs12_import(raw, &d, GNUTLS_X509_FMT_PEM, 0) < 0) {
      return {.fault = Fault::Unreadable};
    }
    if (gnutls_pkcs12_verify_mac(raw, password.c_str()) == GNUTLS_E_MAC_VERIFY_FAILED) {
      return {.fault = Fault::Password};
    }
    gnutls_x509_privkey_t rawKey = nullptr;
    gnutls_x509_crt_t* chain = nullptr;
    unsigned count = 0;
    const int parsed = gnutls_pkcs12_simple_parse(raw, password.c_str(), &rawKey, &chain, &count, nullptr, nullptr, nullptr, 0);
    const Private key(rawKey);
    std::vector<Cert> certs;
    std::vector<gnutls_x509_crt_t> list;
    for (unsigned i = 0; parsed >= 0 && i < count; ++i) {
      certs.emplace_back(chain[i]);
      list.push_back(chain[i]);
    }
    gnutls_free(chain);
    if (parsed < 0) {
      return {.fault = parsed == GNUTLS_E_DECRYPTION_FAILED ? Fault::Password : Fault::Unreadable};
    }
    if (!key || list.empty()) {
      return {.fault = Fault::NoKey};
    }
    return keep(list, rawKey, password);
  }

  std::string remove(const std::string& id) {
    if (onToken(id) || fs::path(id).parent_path() != folder()) {
      return {};
    }
    std::error_code ec;
    std::string bytes = readFile(id).value_or(std::string{});
    fs::remove(id, ec);
    return bytes;
  }

  bool restore(const std::string& id, std::string bytes) {
    const bool good = !onToken(id) && fs::path(id).parent_path() == folder() && writeFile(id, bytes);
    gnutls_memset(bytes.data(), 0, bytes.size());
    return good;
  }

  std::string ownName() {
    const char* name = g_get_real_name();
    return name == nullptr || std::strcmp(name, "Unknown") == 0 ? std::string{} : std::string(name);
  }

  void use(const std::string& id) { (void)writeFile(lastUsed(), id, false); }

  Signature sign(const std::string& id, const std::string& password, std::span<const std::span<const std::uint8_t>> parts) {
    std::vector<Cert> certs;
    gnutls_privkey_t rawKey = nullptr;
    if (gnutls_privkey_init(&rawKey) < 0) {
      return {.fault = Fault::Failed};
    }
    const Signing key(rawKey);
    Pin asked{.text = &password};
    if (onToken(id)) {
      gnutls_x509_crt_t raw = nullptr;
      if (gnutls_x509_crt_init(&raw) < 0) {
        return {.fault = Fault::Failed};
      }
      certs.emplace_back(raw);
      gnutls_privkey_set_pin_function(rawKey, pin, &asked);
      if (gnutls_x509_crt_import_url(raw, id.c_str(), 0) < 0) {
        return {.fault = Fault::Unreadable}; // it was pulled out
      }
      if (const int got = gnutls_privkey_import_url(rawKey, privateUrl(id).c_str(), GNUTLS_PKCS11_OBJ_FLAG_LOGIN); got < 0) {
        return {.fault = got == GNUTLS_E_PKCS11_PIN_LOCKED                        ? Fault::Locked
                    : asked.refused || got == GNUTLS_E_PKCS11_PIN_ERROR           ? Fault::Password
                    : got == GNUTLS_E_REQUESTED_DATA_NOT_AVAILABLE                ? Fault::NoKey
                                                                                  : Fault::Failed};
      }
    } else {
      auto file = readFile(id);
      if (!file) {
        return {.fault = Fault::Unreadable};
      }
      certs = certsIn(*file);
      const gnutls_datum_t d = datum(*file);
      const bool open = !file->contains("ENCRYPTED PRIVATE KEY");
      const int got = certs.empty() ? GNUTLS_E_NO_CERTIFICATE_FOUND
                                    : gnutls_privkey_import_x509_raw(rawKey, &d, GNUTLS_X509_FMT_PEM, open ? nullptr : password.c_str(), 0);
      gnutls_memset(file->data(), 0, file->size());
      if (got < 0) {
        return {.fault = certs.empty() ? Fault::Unreadable : Fault::Password};
      }
    }

    std::vector<std::uint8_t> all;
    std::size_t length = 0;
    for (const auto& p : parts) {
      length += p.size();
    }
    all.reserve(length);
    for (const auto& p : parts) {
      all.insert(all.end(), p.begin(), p.end());
    }
    const gnutls_datum_t data{all.data(), static_cast<unsigned>(all.size())};
    gnutls_pkcs7_t rawCms = nullptr;
    if (all.size() > UINT32_MAX || gnutls_pkcs7_init(&rawCms) < 0) {
      return {.fault = Fault::Failed};
    }
    const Held<gnutls_pkcs7_t, gnutls_pkcs7_deinit> cms(rawCms);
    std::vector<std::uint8_t> own = ownCertificate(certs.front().get());
    const gnutls_datum_t ownDer{own.data(), static_cast<unsigned>(own.size())};
    gnutls_pkcs7_attrs_t attrs = nullptr;
    int made = gnutls_pkcs7_add_attr(&attrs, kSigningCertificate, const_cast<gnutls_datum_t*>(&ownDer), 0);
    if (made >= 0) {
      made = gnutls_pkcs7_sign(rawCms, certs.front().get(), rawKey, &data, attrs, nullptr, GNUTLS_DIG_SHA256, GNUTLS_PKCS7_INCLUDE_CERT);
    }
    gnutls_pkcs7_attrs_deinit(attrs);
    for (std::size_t i = 1; made >= 0 && i < certs.size(); ++i) {
      made = gnutls_pkcs7_set_crt(rawCms, certs[i].get());
    }
    Owned der;
    if (made >= 0) {
      made = gnutls_pkcs7_export2(rawCms, GNUTLS_X509_FMT_DER, &der.d);
    }
    if (made < 0) {
      return {.fault = made == GNUTLS_E_PKCS11_PIN_LOCKED ? Fault::Locked : asked.refused ? Fault::Password : Fault::Failed};
    }
    return {.der = {der.d.data, der.d.data + der.d.size}};
  }

  bool known(const Seal::Print& print) {
    const auto file = readFile(knownFile());
    return file && file->contains(hex(print));
  }

  bool know(const Seal::Print& print, bool on) {
    std::string file = readFile(knownFile()).value_or(std::string{});
    const std::string line = hex(print) + "\n";
    if (const std::size_t at = file.find(line); at != std::string::npos) {
      file.erase(at, line.size());
    }
    return writeFile(knownFile(), on ? file + line : file);
  }

  fs::path roots() {
    std::error_code ec;
    for (const char* path : {"/etc/ssl/certs/ca-certificates.crt", "/etc/ca-certificates/extracted/tls-ca-bundle.pem", "/etc/pki/tls/certs/ca-bundle.crt"}) {
      if (fs::exists(path, ec)) {
        return path;
      }
    }
    return {};
  }

} // namespace viewer::keys
