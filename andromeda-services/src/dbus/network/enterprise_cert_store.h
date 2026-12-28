#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

// Private copies of the certificate files a user picked for an 802.1X profile. NetworkManager keeps only the path,
// so a profile that pointed at the original would stop working, silently, once that file moves or is deleted.
namespace network_enterprise {

  // $XDG_DATA_HOME/andromeda/wifi-certs; empty when no data home is known.
  [[nodiscard]] std::filesystem::path certStoreDirectory();

  // Copies `sourcePath` to a new random name in the store (directory 0700, file 0600) and returns the copy's path.
  // Empty when the source cannot be read as a file of reasonable size or the copy cannot be written.
  [[nodiscard]] std::optional<std::string> storeCertificateCopy(std::string_view sourcePath);

  // The same for certificate bytes the user trusted on the sign-in sheet (DER); the copy is named *.der.
  [[nodiscard]] std::optional<std::string> storeCertificateBytes(std::span<const std::uint8_t> bytes);

  // Deletes `path` when it lies inside the store; any other path is left alone.
  void removeStoredCertificate(std::string_view path);

} // namespace network_enterprise
