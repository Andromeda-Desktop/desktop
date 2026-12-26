#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What Andromeda itself needs from an OpenVPN client file. NetworkManager's own importer reads everything else; it
// gets `text`, which holds no command to run and every certificate and key the file only named.
namespace openvpn_config {

  inline constexpr auto kPkcs12File = "identity.p12";

  struct Config {
    std::string text;
    std::vector<std::string> servers; // host:port, in the file's order.
    bool userPassword = false;        // The server asks for a user name and password.
    std::string userName;             // Written in the file; usually empty.
    std::string password;
    std::string pkcs12; // The bytes of the file that "pkcs12" names; `text` then names it kPkcs12File.
    // The question of a "static-challenge": a code typed beside the password at each connect.
    std::optional<std::string> codeQuestion;
    bool codeVisible = false;
    std::vector<std::string> dns; // The importer drops "dhcp-option DNS".
    std::vector<std::string> dnsSearch;
    bool takesEverything = false; // "redirect-gateway". The server can still ask for it when connected.
    bool namesNetworks = false;   // It has routes of its own.
    // The file runs programs (up, down, plugin…). They are left out.
    bool commandsLeftOut = false;
  };

  enum class ProblemKind : std::uint8_t {
    NotOpenVpn,
    TooLong,
    NoServer,
    ServerFile,  // The settings of a server, not of a client.
    MissingFile, // It names a certificate or key file that cannot be read.
    OpenBlock,   // <ca> without </ca>
  };

  struct Problem {
    ProblemKind kind = ProblemKind::NotOpenVpn;
    int line = 0;
    std::string file; // MissingFile: the name as the VPN file writes it.

    bool operator==(const Problem&) const = default;
  };

  // The content of a file that the VPN file names; nullopt when it cannot be read.
  using ReadFile = std::function<std::optional<std::string>(const std::string& name)>;

  [[nodiscard]] bool looksLikeOpenVpn(std::string_view text);
  [[nodiscard]] std::expected<Config, Problem> parse(std::string_view text, const ReadFile& readFile);

  // The password that carries a typed code to a server with a static challenge (OpenVPN's SCRV1 form).
  [[nodiscard]] std::string passwordWithCode(std::string_view password, std::string_view code);

} // namespace openvpn_config
