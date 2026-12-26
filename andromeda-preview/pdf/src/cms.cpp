// Reads the signature a certificate made (CMS, RFC 5652) and who made it, with GnuTLS. It runs in the helper's sandbox:
// what it reads comes from a file somebody sent.

#include <gnutls/abstract.h>
#include <gnutls/crypto.h>
#include <gnutls/gnutls.h>
#include <gnutls/pkcs7.h>
#include <gnutls/x509.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

extern "C" {
// As in src/cms.rs.
struct AndromedaSigner {
  std::uint32_t state;    // 0 sound, 1 not of these bytes, 2 cannot be read, 3 made in a way that is no longer safe
  std::uint32_t trust;    // 0 nobody known vouches for the name, 1 someone does, 2 the certificate vouches for itself
  std::uint32_t valid;    // 1: the certificate was in force at `made` (or now)
  std::uint32_t stamped;  // 1: `made` comes from a time service somebody known vouches for
  std::int64_t made;      // seconds, 0 for unknown
  std::int64_t until;     // the certificate's last second
  std::uint8_t print[32]; // SHA-256 of the certificate
  char name[256];
  char company[256];
  char issuer[256];
};
}

namespace {
  using Bytes = std::span<const std::uint8_t>;

  constexpr const char* kSigningTime = "1.2.840.113549.1.9.5";
  constexpr const char* kTimeToken = "1.2.840.113549.1.9.16.2.14";
  constexpr const char* kTimeInfo = "1.2.840.113549.1.9.16.1.4";
  constexpr const char* kSigningCertificate = "1.2.840.113549.1.9.16.2.12"; // RFC 5035, with SHA-1
  constexpr const char* kSigningCertificate2 = "1.2.840.113549.1.9.16.2.47";
  constexpr unsigned kMostCerts = 32;
  // Whether a certificate was in force is a question of its own.
  constexpr unsigned kAnyTime = GNUTLS_VERIFY_DISABLE_TIME_CHECKS | GNUTLS_VERIFY_DISABLE_TRUSTED_TIME_CHECKS;

  template <auto Free> struct Freed {
    template <typename T> void operator()(T* p) const { Free(p); }
  };
  using Cms = std::unique_ptr<std::remove_pointer_t<gnutls_pkcs7_t>, Freed<gnutls_pkcs7_deinit>>;
  using Cert = std::unique_ptr<std::remove_pointer_t<gnutls_x509_crt_t>, Freed<gnutls_x509_crt_deinit>>;

  gnutls_datum_t datum(Bytes b) { return {const_cast<unsigned char*>(b.data()), static_cast<unsigned>(b.size())}; }
  Bytes bytes(const gnutls_datum_t& d) { return {d.data, d.size}; }

  struct Owned { // GnuTLS memory
    gnutls_datum_t d{nullptr, 0};
    Owned() = default;
    Owned(const Owned&) = delete;
    Owned& operator=(const Owned&) = delete;
    ~Owned() { gnutls_free(d.data); }
  };

  struct Info {
    gnutls_pkcs7_signature_info_st s{};
    Info() = default;
    Info(const Info&) = delete;
    Info& operator=(const Info&) = delete;
    ~Info() { gnutls_pkcs7_signature_info_deinit(&s); }
  };

  // The time GnuTLS measures certificates against.
  time_t g_at = 0;
  time_t at(time_t* out) {
    const time_t t = g_at != 0 ? g_at : std::time(nullptr);
    if (out != nullptr) {
      *out = t;
    }
    return t;
  }

  // ---- DER, as far as a time token needs it ----

  struct Der {
    std::uint8_t tag = 0;
    Bytes body;
  };

  std::optional<Der> next(Bytes& in) {
    if (in.size() < 2) {
      return std::nullopt;
    }
    const std::uint8_t tag = in[0];
    std::size_t length = in[1];
    std::size_t head = 2;
    if (length >= 0x80) {
      const std::size_t count = length & 0x7f;
      if (count == 0 || count > 4 || in.size() < 2 + count) {
        return std::nullopt;
      }
      length = 0;
      for (std::size_t i = 0; i < count; ++i) {
        length = (length << 8) | in[2 + i];
      }
      head += count;
    }
    if (length > in.size() - head) {
      return std::nullopt;
    }
    const Der out{tag, in.subspan(head, length)};
    in = in.subspan(head + length);
    return out;
  }

  std::optional<std::int64_t> timeOf(const Der& der) {
    std::string text(der.body.begin(), der.body.end());
    if (der.tag == 0x17 && text.size() >= 2) { // UTCTime: two digits of the year
      text = (text[0] >= '5' ? "19" : "20") + text;
    } else if (der.tag != 0x18) {
      return std::nullopt;
    }
    std::tm tm{};
    if (text.size() < 15 || text.back() != 'Z' || strptime(text.substr(0, 14).c_str(), "%Y%m%d%H%M%S", &tm) == nullptr) {
      return std::nullopt;
    }
    return timegm(&tm);
  }

  gnutls_digest_algorithm_t digestOf(Bytes oid) {
    static constexpr std::array<std::uint8_t, 8> kSha2{0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02};
    if (oid.size() == 9 && std::ranges::equal(oid.first(8), kSha2)) {
      switch (oid[8]) {
      case 1: return GNUTLS_DIG_SHA256;
      case 2: return GNUTLS_DIG_SHA384;
      case 3: return GNUTLS_DIG_SHA512;
      default: break;
      }
    }
    return GNUTLS_DIG_NULL;
  }

  // The time in a token's TSTInfo when it is about `of`.
  std::optional<std::int64_t> toldTime(Bytes info, Bytes of) {
    auto all = next(info);
    if (!all || all->tag != 0x30) {
      return std::nullopt;
    }
    Bytes in = all->body;
    const auto version = next(in);
    const auto policy = next(in);
    const auto imprint = next(in);
    const auto serial = next(in);
    const auto time = next(in);
    if (!version || !policy || !imprint || imprint->tag != 0x30 || !serial || !time) {
      return std::nullopt;
    }
    Bytes parts = imprint->body;
    const auto way = next(parts);
    const auto hash = next(parts);
    if (!way || !hash || hash->tag != 0x04) {
      return std::nullopt;
    }
    Bytes ways = way->body;
    const auto oid = next(ways);
    const gnutls_digest_algorithm_t digest = oid ? digestOf(oid->body) : GNUTLS_DIG_NULL;
    std::array<std::uint8_t, 64> own{};
    if (digest == GNUTLS_DIG_NULL || hash->body.size() != static_cast<std::size_t>(gnutls_hash_get_len(digest))
        || gnutls_hash_fast(digest, of.data(), of.size(), own.data()) < 0
        || !std::ranges::equal(hash->body, std::span(own).first(hash->body.size()))) {
      return std::nullopt;
    }
    return timeOf(*time);
  }

  // ---- certificates ----

  std::vector<Cert> certsOf(gnutls_pkcs7_t cms) {
    std::vector<Cert> out;
    const int count = gnutls_pkcs7_get_crt_count(cms);
    for (int i = 0; i < count && i < static_cast<int>(kMostCerts); ++i) {
      Owned raw;
      gnutls_x509_crt_t crt = nullptr;
      if (gnutls_pkcs7_get_crt_raw2(cms, static_cast<unsigned>(i), &raw.d) < 0 || gnutls_x509_crt_init(&crt) < 0) {
        continue;
      }
      Cert owned(crt);
      if (gnutls_x509_crt_import(crt, &raw.d, GNUTLS_X509_FMT_DER) >= 0) {
        out.push_back(std::move(owned));
      }
    }
    return out;
  }

  std::string part(gnutls_x509_crt_t crt, const char* oid, bool issuer) {
    std::array<char, 1024> text{};
    std::size_t size = text.size();
    const int ok = issuer ? gnutls_x509_crt_get_issuer_dn_by_oid(crt, oid, 0, 0, text.data(), &size)
                          : gnutls_x509_crt_get_dn_by_oid(crt, oid, 0, 0, text.data(), &size);
    std::string out;
    for (std::size_t i = 0; ok >= 0 && i < std::min(size, text.size()); ++i) {
      if (text[i] != '\\' || i + 1 == size) { // as RFC 4514 writes commas and the like
        out += text[i];
      } else {
        out += text[++i];
      }
    }
    return out;
  }

  std::string firstOf(std::string a, std::string b) { return a.empty() ? b : a; }

  gnutls_x509_crt_t signerOf(const std::vector<Cert>& certs, const gnutls_pkcs7_signature_info_st& info) {
    for (const Cert& c : certs) {
      std::array<std::uint8_t, 128> key{};
      std::size_t size = key.size();
      if (info.signer_serial.size > 0) {
        Owned issuer;
        if (gnutls_x509_crt_get_serial(c.get(), key.data(), &size) >= 0 && gnutls_x509_crt_get_raw_issuer_dn(c.get(), &issuer.d) >= 0
            && std::ranges::equal(std::span(key).first(size), bytes(info.signer_serial)) && std::ranges::equal(bytes(issuer.d), bytes(info.issuer_dn))) {
          return c.get();
        }
      } else if (info.issuer_keyid.size > 0) {
        if (gnutls_x509_crt_get_subject_key_id(c.get(), key.data(), &size, nullptr) >= 0
            && std::ranges::equal(std::span(key).first(size), bytes(info.issuer_keyid))) {
          return c.get();
        }
      }
    }
    return nullptr;
  }

  // For a web address only: it says nothing about a person or a company.
  bool forDocuments(gnutls_x509_crt_t crt) {
    static constexpr std::array<const char*, 5> kGood{
        "1.3.6.1.5.5.7.3.4",       // mail
        "1.3.6.1.5.5.7.3.36",      // documents, RFC 9336
        "1.2.840.113583.1.1.5",    // Adobe's
        "1.3.6.1.4.1.311.10.3.12", // Microsoft's
        "2.5.29.37.0",             // anything
    };
    bool any = false;
    for (unsigned i = 0; i < 32; ++i) {
      std::array<char, 128> oid{};
      std::size_t size = oid.size();
      if (gnutls_x509_crt_get_key_purpose_oid(crt, i, oid.data(), &size, nullptr) < 0) {
        return !any;
      }
      any = true;
      if (std::ranges::any_of(kGood, [&](const char* g) { return std::strcmp(g, oid.data()) == 0; })) {
        return true;
      }
    }
    return false;
  }

  bool vouched(gnutls_x509_crt_t signer, const std::vector<Cert>& certs, Bytes roots, std::int64_t when, const char* purpose) {
    gnutls_x509_trust_list_t list = nullptr;
    if (roots.empty() || gnutls_x509_trust_list_init(&list, 0) < 0) {
      return false;
    }
    const gnutls_datum_t pem = datum(roots);
    unsigned status = GNUTLS_CERT_INVALID;
    if (gnutls_x509_trust_list_add_trust_mem(list, &pem, nullptr, GNUTLS_X509_FMT_PEM, 0, 0) > 0) {
      // GnuTLS wants the chain in order, the signer first.
      std::vector<gnutls_x509_crt_t> chain{signer};
      while (chain.size() < 8) {
        const auto up = std::ranges::find_if(certs, [&](const Cert& c) {
          return std::ranges::find(chain, c.get()) == chain.end() && gnutls_x509_crt_check_issuer(chain.back(), c.get()) != 0;
        });
        if (up == certs.end()) {
          break;
        }
        chain.push_back(up->get());
      }
      g_at = static_cast<time_t>(when);
      gnutls_typed_vdata_st asked{.type = GNUTLS_DT_KEY_PURPOSE_OID, .data = reinterpret_cast<unsigned char*>(const_cast<char*>(purpose)), .size = 0};
      if (gnutls_x509_trust_list_verify_crt2(list, chain.data(), static_cast<unsigned>(chain.size()), purpose != nullptr ? &asked : nullptr,
                                             purpose != nullptr ? 1U : 0U, 0, &status, nullptr) < 0) {
        status = GNUTLS_CERT_INVALID;
      }
      g_at = 0;
    }
    gnutls_x509_trust_list_deinit(list, 1);
    return status == 0;
  }

  std::optional<std::vector<std::uint8_t>> attribute(gnutls_pkcs7_attrs_t attrs, const char* wanted) {
    for (unsigned i = 0;; ++i) {
      char* oid = nullptr;
      Owned value;
      if (gnutls_pkcs7_get_attr(attrs, i, &oid, &value.d, 0) < 0) {
        return std::nullopt;
      }
      const bool it = std::strcmp(oid, wanted) == 0;
      if (it) {
        const Bytes b = bytes(value.d);
        return std::vector<std::uint8_t>(b.begin(), b.end());
      }
    }
  }

  // The signature does not cover the certificate beside it, so anyone could write another name into that: whether the
  // one it was made with, which it tells by a digest, is `signer`. True when it does not tell.
  bool madeWith(gnutls_pkcs7_attrs_t attrs, gnutls_x509_crt_t signer) {
    auto digest = GNUTLS_DIG_SHA256;
    auto told = attribute(attrs, kSigningCertificate2);
    if (!told) {
      digest = GNUTLS_DIG_SHA1;
      told = attribute(attrs, kSigningCertificate);
    }
    if (!told) {
      return true;
    }
    Bytes in(*told);
    const auto all = next(in);
    Bytes list = all ? all->body : Bytes{};
    const auto ids = next(list);
    Bytes first = ids ? ids->body : Bytes{};
    const auto id = next(first);
    Bytes parts = id ? id->body : Bytes{};
    auto hash = next(parts);
    if (hash && hash->tag == 0x30) { // the way comes first when it is not the usual one
      Bytes ways = hash->body;
      const auto oid = next(ways);
      digest = oid ? digestOf(oid->body) : GNUTLS_DIG_NULL;
      hash = next(parts);
    }
    if (!hash || hash->tag != 0x04) {
      return false;
    }
    if (digest == GNUTLS_DIG_NULL) {
      return true; // one we do not know
    }
    std::array<std::uint8_t, 64> own{};
    std::size_t size = own.size();
    return gnutls_x509_crt_get_fingerprint(signer, digest, own.data(), &size) >= 0 && std::ranges::equal(hash->body, std::span(own).first(size));
  }

  // Whether a certificate that vouches for itself says something else than when it was made.
  bool rewritten(gnutls_x509_crt_t crt) {
    Owned der;
    gnutls_pubkey_t raw = nullptr;
    if (gnutls_x509_crt_export2(crt, GNUTLS_X509_FMT_DER, &der.d) < 0 || gnutls_pubkey_init(&raw) < 0) {
      return false;
    }
    const std::unique_ptr<std::remove_pointer_t<gnutls_pubkey_t>, Freed<gnutls_pubkey_deinit>> key(raw);
    Bytes in = bytes(der.d);
    const auto whole = next(in);
    Bytes rest = whole ? whole->body : Bytes{};
    const Bytes from = rest;
    std::array<unsigned char, 2048> made{};
    std::size_t size = made.size();
    if (!next(rest) || gnutls_pubkey_import_x509(raw, crt, 0) < 0 || gnutls_x509_crt_get_signature(crt, reinterpret_cast<char*>(made.data()), &size) < 0) {
      return false;
    }
    const gnutls_datum_t said = datum(from.first(from.size() - rest.size()));
    const gnutls_datum_t signature{made.data(), static_cast<unsigned>(size)};
    const auto way = static_cast<gnutls_sign_algorithm_t>(gnutls_x509_crt_get_signature_algorithm(crt));
    return gnutls_pubkey_verify_data2(raw, way, GNUTLS_VERIFY_ALLOW_BROKEN, &said, &signature) == GNUTLS_E_PK_SIG_VERIFY_FAILED;
  }

  void put(char (&to)[256], const std::string& text) {
    std::size_t length = std::min(text.size(), sizeof(to) - 1);
    while (length > 0 && length < text.size() && (static_cast<unsigned char>(text[length]) & 0xC0U) == 0x80U) {
      --length; // no half letter
    }
    std::memcpy(to, text.data(), length);
    to[length] = 0;
  }

  // When a time service somebody known vouches for says it saw `of`.
  std::optional<std::int64_t> stampTime(Bytes token, Bytes of, Bytes roots) {
    gnutls_pkcs7_t raw = nullptr;
    if (gnutls_pkcs7_init(&raw) < 0) {
      return std::nullopt;
    }
    const Cms cms(raw);
    const gnutls_datum_t der = datum(token);
    Owned info;
    Info one;
    if (gnutls_pkcs7_import(raw, &der, GNUTLS_X509_FMT_DER) < 0 || gnutls_pkcs7_get_signature_info(raw, 0, &one.s) < 0
        || gnutls_pkcs7_get_embedded_data(raw, 0, &info.d) < 0 || std::strcmp(gnutls_pkcs7_get_embedded_data_oid(raw), kTimeInfo) != 0) {
      return std::nullopt;
    }
    const auto time = toldTime(bytes(info.d), of);
    const auto certs = certsOf(raw);
    const gnutls_x509_crt_t signer = signerOf(certs, one.s);
    if (!time || signer == nullptr || gnutls_pkcs7_verify_direct(raw, signer, 0, nullptr, kAnyTime) < 0 || !madeWith(one.s.signed_attrs, signer)
        || !vouched(signer, certs, roots, *time, GNUTLS_KP_TIME_STAMPING)) {
      return std::nullopt;
    }
    return time;
  }

  void check(Bytes data, Bytes signature, Bytes roots, std::int64_t claimed, AndromedaSigner& out) {
    out.state = 2;
    gnutls_pkcs7_t raw = nullptr;
    if (gnutls_pkcs7_init(&raw) < 0) {
      return;
    }
    const Cms cms(raw);
    const gnutls_datum_t der = datum(signature);
    Info info;
    if (gnutls_pkcs7_import(raw, &der, GNUTLS_X509_FMT_DER) < 0 || gnutls_pkcs7_get_signature_info(raw, 0, &info.s) < 0) {
      return;
    }
    const auto certs = certsOf(raw);
    const gnutls_x509_crt_t signer = signerOf(certs, info.s);
    if (signer == nullptr) {
      return;
    }
    put(out.name, firstOf(part(signer, GNUTLS_OID_X520_COMMON_NAME, false), part(signer, GNUTLS_OID_X520_ORGANIZATION_NAME, false)));
    put(out.company, part(signer, GNUTLS_OID_X520_ORGANIZATION_NAME, false));
    put(out.issuer, firstOf(part(signer, GNUTLS_OID_X520_ORGANIZATION_NAME, true), part(signer, GNUTLS_OID_X520_COMMON_NAME, true)));
    std::size_t size = sizeof(out.print);
    (void)gnutls_x509_crt_get_fingerprint(signer, GNUTLS_DIG_SHA256, out.print, &size);
    const std::int64_t from = gnutls_x509_crt_get_activation_time(signer);
    out.until = gnutls_x509_crt_get_expiration_time(signer);

    // A document time stamp holds what it is about inside; every other kind is about the file's own bytes.
    const char* kind = gnutls_pkcs7_get_embedded_data_oid(raw);
    const gnutls_datum_t whole = datum(data);
    int result = 0;
    if (kind != nullptr && std::strcmp(kind, kTimeInfo) == 0) {
      Owned told;
      result = gnutls_pkcs7_verify_direct(raw, signer, 0, nullptr, kAnyTime);
      const auto time = gnutls_pkcs7_get_embedded_data(raw, 0, &told.d) < 0 ? std::nullopt : toldTime(bytes(told.d), data);
      if (result >= 0 && !time) {
        result = GNUTLS_E_PK_SIG_VERIFY_FAILED;
      }
      out.made = time.value_or(0);
    } else {
      Owned inside;
      if (gnutls_pkcs7_get_embedded_data(raw, 0, &inside.d) >= 0 && inside.d.size > 0) {
        // The old way: the signature is about a digest of the file, which it carries.
        std::array<std::uint8_t, 64> own{};
        const Bytes held = bytes(inside.d);
        const auto digest = held.size() == 32 ? GNUTLS_DIG_SHA256 : held.size() == 20 ? GNUTLS_DIG_SHA1 : GNUTLS_DIG_NULL;
        const bool same = digest != GNUTLS_DIG_NULL && gnutls_hash_fast(digest, data.data(), data.size(), own.data()) >= 0
            && std::ranges::equal(held, std::span(own).first(held.size()));
        result = !same ? GNUTLS_E_PK_SIG_VERIFY_FAILED : digest == GNUTLS_DIG_SHA1 ? GNUTLS_E_INSUFFICIENT_SECURITY
                                                                                    : gnutls_pkcs7_verify_direct(raw, signer, 0, nullptr, kAnyTime);
      } else {
        result = gnutls_pkcs7_verify_direct(raw, signer, 0, &whole, kAnyTime);
      }
      if (const auto told = attribute(info.s.signed_attrs, kSigningTime)) {
        Bytes in(*told);
        if (const auto time = next(in)) {
          out.made = timeOf(*time).value_or(0);
        }
      }
    }
    const bool ownIssuer = gnutls_x509_crt_check_issuer(signer, signer) != 0;
    switch (result) {
    case GNUTLS_E_INSUFFICIENT_SECURITY:
    case GNUTLS_E_UNKNOWN_HASH_ALGORITHM:
    case GNUTLS_E_UNSUPPORTED_SIGNATURE_ALGORITHM:
      out.state = 3;
      break;
    default:
      out.state = result >= 0 && madeWith(info.s.signed_attrs, signer) && (!ownIssuer || !rewritten(signer)) ? 0 : 1;
      break;
    }
    if (const auto token = attribute(info.s.unsigned_attrs, kTimeToken)) {
      if (const auto time = stampTime(*token, bytes(info.s.sig), roots)) {
        out.made = *time;
        out.stamped = 1;
      }
    }
    if (out.made == 0) {
      out.made = claimed;
    }
    const std::int64_t when = out.made != 0 ? out.made : std::time(nullptr);
    out.valid = when >= from && when <= out.until ? 1 : 0;
    const bool time = kind != nullptr && std::strcmp(kind, kTimeInfo) == 0;
    if ((time || forDocuments(signer)) && vouched(signer, certs, roots, when, time ? GNUTLS_KP_TIME_STAMPING : nullptr)) {
      out.trust = 1;
      out.stamped |= time ? 1U : 0U;
    } else if (ownIssuer) {
      out.trust = 2;
    }
  }
} // namespace

// Whether `signature` is one of `data`, by whom, and whether one of the PEM certificates in `roots` vouches for them.
// `claimed`: when the file says it was made, for a signature that does not say it itself.
extern "C" void andromeda_cms_check(const std::uint8_t* data, std::size_t length, const std::uint8_t* signature, std::size_t signatureLength,
                                    const std::uint8_t* roots, std::size_t rootsLength, std::int64_t claimed, AndromedaSigner* out) {
  *out = {};
  out->state = 2;
  if (length > UINT32_MAX || signatureLength > UINT32_MAX || rootsLength > UINT32_MAX || gnutls_global_init() < 0) {
    return;
  }
  gnutls_global_set_time_function(at);
  try {
    check({data, length}, {signature, signatureLength}, {roots, rootsLength}, claimed, *out);
  } catch (...) {
    *out = {};
    out->state = 2;
  }
  gnutls_global_deinit();
}
