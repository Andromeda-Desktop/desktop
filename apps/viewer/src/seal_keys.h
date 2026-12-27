#pragma once

#include "seals.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

// The certificates a person seals with: files they added or made here, and those on a card or USB token. The key of a
// file lies in a folder of its own that nobody else can read, under the password it came with; one on a token never
// leaves it. Every call here may take a second (a token, a new key), so they belong on a thread of their own.
namespace viewer::keys {

  struct Key {
    std::string id; // the file, or the certificate's address on the token
    std::string name;
    std::string issuer; // empty when it vouches for itself
    std::int64_t until = 0;
    bool token = false;
    bool asks = false; // for its password or PIN
    bool operator==(const Key&) const = default;
  };

  enum class Fault : std::uint8_t { None, Password, Locked, Unreadable, NoKey, Failed };

  struct Added {
    Fault fault = Fault::None;
    std::string id;
  };

  // Those that can seal, the one used last first; the ones that ran out are left out.
  [[nodiscard]] std::vector<Key> list();
  // A certificate that vouches for itself. Without a password anyone who can use this account can seal with it.
  [[nodiscard]] Added make(const std::string& name, const std::string& password);
  // The name of whoever uses this computer, for a certificate of their own.
  [[nodiscard]] std::string ownName();
  // A .p12 or .pfx file, kept here under the same password.
  [[nodiscard]] Added add(const std::filesystem::path& file, const std::string& password);
  // Takes a kept file away and gives back what was in it, for `restore`; empty for one it does not keep.
  std::string remove(const std::string& id);
  bool restore(const std::string& id, std::string bytes);
  void use(const std::string& id); // the one used last

  struct Signature {
    Fault fault = Fault::None;
    std::vector<std::uint8_t> der;
  };
  // A CMS signature of the parts one after the other, as PAdES wants it.
  [[nodiscard]] Signature sign(const std::string& id, const std::string& password, std::span<const std::span<const std::uint8_t>> parts);

  // People whose certificate someone looked at and took as theirs.
  [[nodiscard]] bool known(const Seal::Print& print);
  void know(const Seal::Print& print, bool on);

  // The certificates, PEM, that this computer trusts to vouch for others; empty when there are none.
  [[nodiscard]] std::filesystem::path roots();

} // namespace viewer::keys
