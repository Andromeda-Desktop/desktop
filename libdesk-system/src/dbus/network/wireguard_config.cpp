#include "dbus/network/wireguard_config.h"

#include <algorithm>
#include <arpa/inet.h>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <iterator>
#include <netinet/in.h>
#include <ranges>
#include <sys/socket.h>
#include <utility>

namespace wireguard_config {

  namespace {

    constexpr std::size_t kMaxBytes = 256UZ * 1024UZ;

    std::string_view trim(std::string_view text) {
      constexpr std::string_view kSpace = " \t\r\n\v\f";
      const std::size_t begin = text.find_first_not_of(kSpace);
      if (begin == std::string_view::npos) {
        return {};
      }
      return text.substr(begin, text.find_last_not_of(kSpace) - begin + 1);
    }

    std::string lower(std::string_view text) {
      std::string out(text);
      std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return out;
    }

    template <typename Number> std::optional<Number> number(std::string_view text, int base = 10) {
      Number value{};
      const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, base);
      return error == std::errc{} && end == text.data() + text.size() && !text.empty() ? std::optional(value)
                                                                                       : std::nullopt;
    }

    std::optional<Cidr> cidr(std::string_view text) {
      const std::size_t slash = text.find('/');
      const std::string address(trim(text.substr(0, slash)));
      std::array<unsigned char, sizeof(in6_addr)> bytes{};
      std::array<char, INET6_ADDRSTRLEN> shown{};
      const bool v6 = address.contains(':');
      const int family = v6 ? AF_INET6 : AF_INET;
      if (::inet_pton(family, address.c_str(), bytes.data()) != 1
          || ::inet_ntop(family, bytes.data(), shown.data(), shown.size()) == nullptr) {
        return std::nullopt;
      }
      const std::uint32_t longest = v6 ? 128 : 32;
      std::uint32_t prefix = longest;
      if (slash != std::string_view::npos) {
        const auto given = number<std::uint32_t>(trim(text.substr(slash + 1)));
        if (!given.has_value() || *given > longest) {
          return std::nullopt;
        }
        prefix = *given;
      }
      return Cidr{.address = shown.data(), .prefix = prefix, .v6 = v6};
    }

    // Runs `take` for each comma-separated piece; false when one is refused.
    template <typename Take> bool eachPiece(std::string_view value, Take take) {
      return std::ranges::all_of(value | std::views::split(','), [&](auto piece) {
        const std::string_view text = trim(std::string_view(piece.begin(), piece.end()));
        return text.empty() || take(text);
      });
    }

    bool domainName(std::string_view text) {
      return !text.empty() && text.size() <= 253 && std::ranges::all_of(text, [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '-' || c == '.' || c == '_' || c == '~' || c >= 0x80;
      });
    }

    enum class Section : std::uint8_t { None, Interface, Peer };

    // AmneziaWG's own settings, lowercase.
    constexpr std::array<std::string_view, 14> kAmnezia = {
        "jc", "jmin", "jmax", "s1", "s2", "s3", "s4", "h1", "h2", "h3", "h4", "i1", "i2", "itime",
    };

    struct Parser {
      Config config;
      Section section = Section::None;

      // nullopt: the line is fine.
      std::optional<ProblemKind> interfaceLine(const std::string& key, std::string_view value) {
        if (key == "privatekey") {
          config.privateKey = value;
          return isKey(value) ? std::nullopt : std::optional(ProblemKind::BadKey);
        }
        if (key == "address") {
          const bool fine = eachPiece(value, [this](std::string_view text) {
            const auto address = cidr(text);
            if (address.has_value()) {
              config.addresses.push_back(*address);
            }
            return address.has_value();
          });
          return fine ? std::nullopt : std::optional(ProblemKind::BadAddress);
        }
        if (key == "dns") {
          const bool fine = eachPiece(value, [this](std::string_view text) {
            if (const auto server = cidr(text); server.has_value() && !text.contains('/')) {
              config.dns.push_back(server->address);
              return true;
            }
            if (!domainName(text)) {
              return false;
            }
            config.dnsSearch.emplace_back(text);
            return true;
          });
          return fine ? std::nullopt : std::optional(ProblemKind::BadAddress);
        }
        if (key == "listenport") {
          return assign(config.listenPort, number<std::uint16_t>(value));
        }
        if (key == "mtu") {
          return assign(config.mtu, number<std::uint32_t>(value));
        }
        if (key == "fwmark") {
          if (lower(value) == "off") {
            return std::nullopt;
          }
          const bool hex = value.starts_with("0x") || value.starts_with("0X");
          return assign(config.fwmark, number<std::uint32_t>(hex ? value.substr(2) : value, hex ? 16 : 10));
        }
        if (key == "preup" || key == "postup" || key == "predown" || key == "postdown") {
          config.commandsLeftOut = true;
          return std::nullopt;
        }
        // Table and SaveConfig steer wg-quick itself; NetworkManager has its own way for both.
        if (key == "table" || key == "saveconfig") {
          return std::nullopt;
        }
        return std::ranges::contains(kAmnezia, key) ? ProblemKind::Amnezia : ProblemKind::UnknownLine;
      }

      std::optional<ProblemKind> peerLine(const std::string& key, std::string_view value) {
        Peer& peer = config.peers.back();
        if (key == "publickey") {
          peer.publicKey = value;
          return isKey(value) ? std::nullopt : std::optional(ProblemKind::BadKey);
        }
        if (key == "presharedkey") {
          peer.presharedKey = value;
          return isKey(value) ? std::nullopt : std::optional(ProblemKind::BadKey);
        }
        if (key == "endpoint") {
          peer.endpoint = value;
          return splitEndpoint(value).has_value() ? std::nullopt : std::optional(ProblemKind::BadServer);
        }
        if (key == "allowedips") {
          const bool fine = eachPiece(value, [&peer](std::string_view text) {
            const auto range = cidr(text);
            if (range.has_value()) {
              peer.allowedIps.push_back(*range);
            }
            return range.has_value();
          });
          return fine ? std::nullopt : std::optional(ProblemKind::BadAddress);
        }
        if (key == "persistentkeepalive") {
          return lower(value) == "off" ? std::nullopt : assign(peer.keepalive, number<std::uint16_t>(value));
        }
        return std::ranges::contains(kAmnezia, key) ? ProblemKind::Amnezia : ProblemKind::UnknownLine;
      }

      template <typename Number> static std::optional<ProblemKind> assign(Number& to, std::optional<Number> value) {
        if (!value.has_value()) {
          return ProblemKind::BadNumber;
        }
        to = *value;
        return std::nullopt;
      }
    };

    // WireGuard's spelling of a setting, so a message does not repeat what the file holds.
    std::string settingName(const std::string& key) {
      constexpr std::array<std::string_view, 12> kNames = {
          "PrivateKey", "Address",  "DNS",        "ListenPort",          "MTU",          "FwMark",
          "PublicKey",  "Endpoint", "AllowedIPs", "PersistentKeepalive", "PresharedKey", "Table",
      };
      const auto name = std::ranges::find_if(kNames, [&key](std::string_view known) { return lower(known) == key; });
      return name != kNames.end() ? std::string(*name) : std::string{};
    }

  } // namespace

  bool isKey(std::string_view text) {
    if (text.size() != 44 || !text.ends_with('=')) {
      return false;
    }
    // 32 bytes leave two spare bits in the last digit; base64 writes them as zero.
    constexpr std::string_view kLastDigits = "AEIMQUYcgkosw048";
    return std::ranges::all_of(
               text.substr(0, 43), [](unsigned char c) { return std::isalnum(c) != 0 || c == '+' || c == '/'; }
           )
        && kLastDigits.contains(text[42]);
  }

  std::optional<HostPort> splitEndpoint(std::string_view endpoint) {
    const std::size_t colon = endpoint.rfind(':');
    if (colon == std::string_view::npos) {
      return std::nullopt;
    }
    std::string_view host = endpoint.substr(0, colon);
    const auto port = number<std::uint16_t>(endpoint.substr(colon + 1));
    if (!port.has_value() || *port == 0) {
      return std::nullopt;
    }
    if (host.starts_with('[') && host.ends_with(']')) {
      host = host.substr(1, host.size() - 2);
      const auto address = cidr(host);
      return address.has_value() && address->v6 && !host.contains('/')
          ? std::optional(HostPort{.host = std::string(host), .port = *port})
          : std::nullopt;
    }
    return domainName(host) ? std::optional(HostPort{.host = std::string(host), .port = *port}) : std::nullopt;
  }

  bool Config::takesEverything() const {
    std::vector<std::string> ranges;
    for (const Peer& peer : peers) {
      std::ranges::transform(peer.allowedIps, std::back_inserter(ranges), &Cidr::text);
    }
    return takeAll(ranges, false);
  }

  bool takeAll(const std::vector<std::string>& ranges, bool v6) {
    const auto has = [&ranges](std::string_view range) { return std::ranges::contains(ranges, range); };
    return v6 ? has("::/0") || (has("::/1") && has("8000::/1"))
              : has("0.0.0.0/0") || (has("0.0.0.0/1") && has("128.0.0.0/1"));
  }

  bool looksLikeWireguard(std::string_view text) {
    return std::ranges::any_of(text | std::views::split('\n'), [](auto line) {
      return lower(trim(std::string_view(line.begin(), line.end()))) == "[interface]";
    });
  }

  std::expected<Config, Problem> parse(std::string_view text) {
    if (text.size() > kMaxBytes) {
      return std::unexpected(Problem{.kind = ProblemKind::TooLong});
    }
    if (text.starts_with("\xEF\xBB\xBF")) {
      text.remove_prefix(3);
    }
    if (!looksLikeWireguard(text)) {
      return std::unexpected(Problem{.kind = ProblemKind::NotWireguard});
    }
    Parser parser;
    int lineNumber = 0;
    for (const auto part : text | std::views::split('\n')) {
      ++lineNumber;
      const std::string_view whole(part.begin(), part.end());
      const std::string_view line = trim(whole.substr(0, whole.find('#')));
      if (line.empty()) {
        continue;
      }
      const auto problem = [lineNumber](ProblemKind kind, std::string field = {}) {
        return std::unexpected(Problem{.kind = kind, .line = lineNumber, .field = std::move(field)});
      };
      if (line.starts_with('[')) {
        const std::string name = lower(line);
        if (name == "[interface]") {
          parser.section = Section::Interface;
        } else if (name == "[peer]") {
          parser.section = Section::Peer;
          parser.config.peers.emplace_back();
        } else {
          return problem(ProblemKind::UnknownLine);
        }
        continue;
      }
      const std::size_t equals = line.find('=');
      if (equals == std::string_view::npos || parser.section == Section::None) {
        return problem(ProblemKind::UnknownLine);
      }
      const std::string key = lower(trim(line.substr(0, equals)));
      const std::string_view value = trim(line.substr(equals + 1));
      const auto wrong =
          parser.section == Section::Interface ? parser.interfaceLine(key, value) : parser.peerLine(key, value);
      if (wrong.has_value()) {
        return problem(*wrong, settingName(key));
      }
    }

    const Config& config = parser.config;
    const auto missing = [](ProblemKind kind) { return std::unexpected(Problem{.kind = kind}); };
    if (config.privateKey.empty()) {
      return missing(ProblemKind::NoPrivateKey);
    }
    if (config.addresses.empty()) {
      return missing(ProblemKind::NoAddress);
    }
    if (config.peers.empty()) {
      return missing(ProblemKind::NoPeer);
    }
    if (std::ranges::any_of(config.peers, [](const Peer& peer) { return peer.publicKey.empty(); })) {
      return missing(ProblemKind::NoPublicKey);
    }
    if (std::ranges::all_of(config.peers, [](const Peer& peer) { return peer.endpoint.empty(); })) {
      return missing(ProblemKind::NoServer);
    }
    return std::move(parser.config);
  }

} // namespace wireguard_config
