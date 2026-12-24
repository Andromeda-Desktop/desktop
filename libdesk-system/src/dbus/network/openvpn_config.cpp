#include "dbus/network/openvpn_config.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <utility>

namespace openvpn_config {

  namespace {

    constexpr std::size_t kMaxBytes = 1024UZ * 1024UZ;

    // Options whose first argument is a file that can stand inside the text as <name>…</name>.
    constexpr std::array<std::string_view, 9> kFileOptions = {
        "ca", "cert", "key", "extra-certs", "tls-auth", "tls-crypt", "tls-crypt-v2", "secret", "crl-verify",
    };

    // Options that start a program or load one. They would run as root.
    constexpr std::array<std::string_view, 16> kCommandOptions = {
        "up",       "down",       "route-up",       "route-pre-down",
        "ipchange", "tls-verify", "client-connect", "client-disconnect",
        "plugin",   "iproute",    "learn-address",  "auth-user-pass-verify",
        "engine",   "cd",         "chroot",         "tls-crypt-v2-verify",
    };
    // They only steer such programs, the log or OpenVPN's own process.
    constexpr std::array<std::string_view, 14> kDroppedOptions = {
        "script-security", "up-delay", "up-restart", "down-pre", "log",    "log-append", "status",
        "writepid",        "daemon",   "user",       "group",    "setenv", "management", "syslog",
    };

    std::string_view withoutReturn(std::string_view line) {
      return line.ends_with('\r') ? line.substr(0, line.size() - 1) : line;
    }

    // OpenVPN's words: split at spaces, "…" and '…' quote, a backslash escapes outside '…', # and ; start a comment.
    std::vector<std::string> words(std::string_view line) {
      std::vector<std::string> out;
      std::string word;
      bool inWord = false;
      char quote = 0;
      for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '\\' && quote != '\'' && i + 1 < line.size()) {
          word.push_back(line[++i]);
          inWord = true;
        } else if (quote != 0) {
          if (c == quote) {
            quote = 0;
          } else {
            word.push_back(c);
          }
        } else if (c == '"' || c == '\'') {
          quote = c;
          inWord = true;
        } else if (std::isspace(static_cast<unsigned char>(c)) != 0) {
          if (inWord) {
            out.push_back(std::exchange(word, {}));
            inWord = false;
          }
        } else if ((c == '#' || c == ';') && !inWord) {
          break;
        } else {
          word.push_back(c);
          inWord = true;
        }
      }
      if (inWord) {
        out.push_back(std::move(word));
      }
      if (!out.empty() && out.front().starts_with("--")) {
        out.front().erase(0, 2);
      }
      return out;
    }

    struct Lines {
      std::string_view rest;
      int number = 0;

      std::optional<std::string_view> next() {
        if (rest.empty()) {
          return std::nullopt;
        }
        ++number;
        const std::size_t end = rest.find('\n');
        const std::string_view line = rest.substr(0, end);
        rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1);
        return withoutReturn(line);
      }
    };

    // "<ca>" gives "ca"; empty when the line opens no block.
    std::string_view blockName(std::string_view line) {
      const std::size_t start = line.find_first_not_of(" \t");
      if (start == std::string_view::npos || line[start] != '<') {
        return {};
      }
      const std::size_t end = line.find('>', start);
      const std::string_view name =
          end == std::string_view::npos ? std::string_view{} : line.substr(start + 1, end - start - 1);
      return name.starts_with('/') ? std::string_view{} : name;
    }

    void readUserPassword(std::string_view content, Config& config) {
      Lines lines{.rest = content};
      config.userPassword = true;
      config.userName = std::string(lines.next().value_or(""));
      config.password = std::string(lines.next().value_or(""));
    }

    std::string base64(std::string_view bytes) {
      constexpr std::string_view kDigits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
      std::string out;
      for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::size_t left = std::min<std::size_t>(3, bytes.size() - i);
        unsigned value = 0;
        for (std::size_t j = 0; j < 3; ++j) {
          value = (value << 8U) | (j < left ? static_cast<unsigned char>(bytes[i + j]) : 0U);
        }
        for (std::size_t j = 0; j < 4; ++j) {
          out.push_back(j <= left ? kDigits[(value >> (18U - 6U * j)) & 0x3FU] : '=');
        }
      }
      return out;
    }

    // The bare name, port and dns lines that make a client file.
    struct Seen {
      std::string port = "1194";
      std::vector<std::vector<std::string>> remotes;
      bool client = false;
      bool server = false;
    };

    void readOption(const std::vector<std::string>& option, Config& config, Seen& seen) {
      const std::string& name = option.front();
      const auto argument = [&option](std::size_t i) { return option.size() > i ? option[i] : std::string{}; };
      if (name == "remote" && option.size() > 1) {
        seen.remotes.push_back(option);
      } else if (name == "port" || name == "rport") {
        seen.port = argument(1);
      } else if (name == "client" || name == "tls-client" || name == "pull") {
        seen.client = true;
      } else if (name == "server" || name == "mode" || name == "tls-server" || name == "server-bridge") {
        seen.server = seen.server || name != "mode" || argument(1) == "server";
      } else if (name == "auth-user-pass") {
        config.userPassword = true;
      } else if (name == "static-challenge") {
        config.codeQuestion = argument(1);
        config.codeVisible = argument(2) == "1";
      } else if (name == "redirect-gateway") {
        config.takesEverything = true;
      } else if (name == "route" || name == "route-ipv6") {
        config.namesNetworks = true;
      } else if (name == "dhcp-option" && option.size() > 2) {
        if (option[1] == "DNS" || option[1] == "DNS6") {
          config.dns.push_back(option[2]);
        } else if (option[1] == "DOMAIN" || option[1] == "DOMAIN-SEARCH") {
          config.dnsSearch.push_back(option[2]);
        }
      }
    }

  } // namespace

  bool looksLikeOpenVpn(std::string_view text) {
    int known = 0;
    for (Lines lines{.rest = text}; const auto line = lines.next();) {
      const auto option = words(*line);
      if (option.empty()) {
        continue;
      }
      const std::string& name = option.front();
      if (name == "client"
          || name == "remote"
          || name == "dev"
          || name == "proto"
          || name == "auth-user-pass"
          || name == "tls-client"
          || name == "nobind"
          || name == "ifconfig"
          || name == "remote-cert-tls") {
        ++known;
      }
      if (known >= 2) {
        return true;
      }
    }
    return false;
  }

  std::expected<Config, Problem> parse(std::string_view text, const ReadFile& readFile) {
    if (text.size() > kMaxBytes) {
      return std::unexpected(Problem{.kind = ProblemKind::TooLong});
    }
    if (text.starts_with("\xEF\xBB\xBF")) {
      text.remove_prefix(3);
    }
    if (!looksLikeOpenVpn(text)) {
      return std::unexpected(Problem{.kind = ProblemKind::NotOpenVpn});
    }
    Config config;
    Seen seen;
    Lines lines{.rest = text};
    while (const auto line = lines.next()) {
      if (const std::string_view block = blockName(*line); !block.empty()) {
        const int openedAt = lines.number;
        const std::string close = "</" + std::string(block) + ">";
        std::string content;
        bool closed = false;
        while (const auto inner = lines.next()) {
          if (inner->substr(std::min(inner->find_first_not_of(" \t"), inner->size())).starts_with(close)) {
            closed = true;
            break;
          }
          content.append(*inner).push_back('\n');
        }
        if (!closed) {
          return std::unexpected(Problem{.kind = ProblemKind::OpenBlock, .line = openedAt});
        }
        if (block == "auth-user-pass") {
          readUserPassword(content, config);
          config.text += "auth-user-pass\n";
        } else if (block == "connection") {
          // The importer knows no connection blocks: their servers stand as plain lines.
          for (Lines inner{.rest = content}; const auto innerLine = inner.next();) {
            const auto option = words(*innerLine);
            if (!option.empty() && option.front() == "remote") {
              readOption(option, config, seen);
              config.text.append(*innerLine).push_back('\n');
            }
          }
        } else {
          config.text.append("<").append(block).append(">\n").append(content).append(close).push_back('\n');
        }
        continue;
      }

      const auto option = words(*line);
      if (option.empty()) {
        continue;
      }
      const std::string& name = option.front();
      if (std::ranges::contains(kCommandOptions, name)) {
        config.commandsLeftOut = true;
        continue;
      }
      if (std::ranges::contains(kDroppedOptions, name)) {
        continue;
      }
      readOption(option, config, seen);
      const bool namesFile = option.size() > 1 && option[1] != "[inline]" && !option[1].empty();
      if (namesFile && name == "auth-user-pass") {
        // Without the file the sign-in is asked for; many files name one that never left the server.
        if (const auto content = readFile(option[1])) {
          readUserPassword(*content, config);
        }
        config.text += "auth-user-pass\n";
        continue;
      }
      if (namesFile && (name == "pkcs12" || std::ranges::contains(kFileOptions, name))) {
        auto content = readFile(option[1]);
        if (!content.has_value()) {
          return std::unexpected(Problem{.kind = ProblemKind::MissingFile, .line = lines.number, .file = option[1]});
        }
        if (name == "pkcs12") {
          config.pkcs12 = std::move(*content);
          config.text.append("pkcs12 ").append(kPkcs12File).push_back('\n');
          continue;
        }
        if (!content->ends_with('\n')) {
          content->push_back('\n');
        }
        config.text.append("<").append(name).append(">\n").append(*content).append("</").append(name).append(">\n");
        if ((name == "tls-auth" || name == "secret") && option.size() > 2) {
          config.text.append("key-direction ").append(option[2]).push_back('\n');
        }
        continue;
      }
      config.text.append(*line).push_back('\n');
    }

    if (seen.server && !seen.client) {
      return std::unexpected(Problem{.kind = ProblemKind::ServerFile});
    }
    if (seen.remotes.empty()) {
      return std::unexpected(Problem{.kind = ProblemKind::NoServer});
    }
    for (const auto& remote : seen.remotes) {
      const std::string host = remote[1].contains(':') ? "[" + remote[1] + "]" : remote[1];
      config.servers.push_back(host + ":" + (remote.size() > 2 ? remote[2] : seen.port));
    }
    return config;
  }

  std::string passwordWithCode(std::string_view password, std::string_view code) {
    return "SCRV1:" + base64(password) + ":" + base64(code);
  }

} // namespace openvpn_config
