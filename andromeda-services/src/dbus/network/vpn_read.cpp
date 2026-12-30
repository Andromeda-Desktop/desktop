#include "dbus/network/vpn_read.h"

#include "core/blocking_pool.h"
#include "core/sys/secure_wipe.h"
#include "dbus/network/vpn_notes.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <system_error>
#include <utility>

namespace vpn_read {

  namespace {

    constexpr std::uintmax_t kMaxFileBytes = 1UZ << 20U;
    constexpr std::size_t kMaxNameBytes = 60;

    std::optional<std::string> readSmallFile(const std::filesystem::path& path) {
      std::error_code error;
      if (!std::filesystem::is_regular_file(path, error)) {
        return std::nullopt;
      }
      std::ifstream in(path, std::ios::binary);
      if (!in) {
        return std::nullopt;
      }
      // The size on disk says nothing for a file of /proc, so the reading itself stops at the limit.
      std::string text(kMaxFileBytes + 1, '\0');
      in.read(text.data(), static_cast<std::streamsize>(text.size()));
      text.resize(static_cast<std::size_t>(in.gcount()));
      if (in.bad() || text.size() > kMaxFileBytes) {
        return std::nullopt;
      }
      return text;
    }

    // A file that a VPN file names. What it holds can go to the server, and the VPN file can come from anyone: only a
    // file that lies beside it or below counts, never a hidden one, and links do not lead out.
    std::optional<std::string> readNamedFile(const std::filesystem::path& directory, const std::string& name) {
      if (directory.empty()) {
        return std::nullopt;
      }
      std::error_code error;
      const auto folder = std::filesystem::canonical(directory, error);
      if (error) {
        return std::nullopt;
      }
      // A full path belongs to the computer the VPN file was written on; here the file lies beside it.
      const std::filesystem::path named(name);
      const auto file = std::filesystem::canonical(folder / (named.is_absolute() ? named.filename() : named), error);
      if (error) {
        return std::nullopt;
      }
      const auto inside = file.lexically_relative(folder);
      if (inside.empty() || std::ranges::any_of(inside, [](const std::filesystem::path& part) {
            return part.native().starts_with('.');
          })) {
        return std::nullopt;
      }
      return readSmallFile(file);
    }

    std::string newUuid() {
      std::ifstream in("/proc/sys/kernel/random/uuid");
      std::string uuid;
      in >> uuid;
      return uuid;
    }

    Problem::Kind kindOf(openvpn_import::Error error) {
      switch (error) {
      case openvpn_import::Error::NoPlugin:
        return Problem::Kind::NoPlugin;
      case openvpn_import::Error::Refused:
        return Problem::Kind::Refused;
      case openvpn_import::Error::Failed:
        break;
      }
      return Problem::Kind::ImportFailed;
    }

    void readOpenVpn(
        std::string_view text, const std::string& fileName, const std::filesystem::path& directory, const Done& done
    ) {
      const auto config = openvpn_config::parse(text, [&directory](const std::string& name) {
        return readNamedFile(directory, name);
      });
      if (!config.has_value()) {
        done(std::unexpected(Problem{.kind = Problem::Kind::OpenVpn, .openvpn = config.error()}));
        return;
      }
      VpnDraft draft{.uuid = newUuid(), .name = nameFrom(fileName, config->servers)};
      // Most providers only say "redirect-gateway" when the VPN connects, so a file that does not name its networks
      // sends everything: the other guess would leave traffic outside a VPN that the user counts on.
      draft.everything = config->takesEverything || !config->namesNetworks;
      draft.commandsLeftOut = config->commandsLeftOut;
      draft.config = OpenVpnDraft{
          .servers = config->servers,
          .dns = config->dns,
          .dnsSearch = config->dnsSearch,
          .asksSignIn = config->userPassword,
          .userName = config->userName,
          .password = config->password,
          .codeQuestion = config->codeQuestion,
          .codeVisible = config->codeVisible,
      };
      const std::string uuid = draft.uuid;
      openvpn_import::start(
          *config, uuid,
          [draft = std::move(draft),
           done](std::expected<openvpn_import::Profile, openvpn_import::Error> profile) mutable {
            if (!profile.has_value()) {
              done(std::unexpected(Problem{.kind = kindOf(profile.error())}));
              return;
            }
            auto& openvpn = std::get<OpenVpnDraft>(draft.config);
            openvpn.profile = std::move(*profile);
            if (!openvpn.codeQuestion.has_value()) {
              done(std::move(draft));
              return;
            }
            const std::string profileId = draft.uuid;
            const vpn_notes::Notes notes{
                .code = vpn_notes::Code{.question = *openvpn.codeQuestion, .visible = openvpn.codeVisible}
            };
            vpn_notes::write(profileId, notes, [draft = std::move(draft), done](bool written) mutable {
              if (!written) {
                openvpn_import::removeStored(draft.uuid);
                done(std::unexpected(Problem{.kind = Problem::Kind::ImportFailed}));
                return;
              }
              done(std::move(draft));
            });
          }
      );
    }

  } // namespace

  std::string nameFrom(const std::string& fileName, const std::vector<std::string>& servers) {
    std::string name = std::filesystem::path(fileName).filename().string();
    for (const std::string_view ending : {".conf", ".ovpn", ".txt"}) {
      if (name.size() > ending.size() && name.ends_with(ending)) {
        name.resize(name.size() - ending.size());
        break;
      }
    }
    if (name.empty()) {
      for (const std::string& server : servers) {
        if (const auto parts = wireguard_config::splitEndpoint(server)) {
          name = parts->host;
          break;
        }
      }
    }
    if (name.size() > kMaxNameBytes) {
      std::size_t end = kMaxNameBytes;
      while (end > 0 && (static_cast<unsigned char>(name[end]) & 0xC0U) == 0x80U) {
        --end;
      }
      name.resize(end);
    }
    return name;
  }

  VpnDraft fromWireguard(wireguard_config::Config config, const std::string& fileName) {
    std::vector<std::string> servers;
    std::ranges::transform(config.peers, std::back_inserter(servers), &wireguard_config::Peer::endpoint);
    const bool everything = config.takesEverything();
    const bool commandsLeftOut = config.commandsLeftOut;
    return {
        .uuid = newUuid(),
        .name = nameFrom(fileName, servers),
        .config = std::move(config),
        .everything = everything,
        .commandsLeftOut = commandsLeftOut,
    };
  }

  void fromText(std::string_view text, const std::string& fileName, const std::filesystem::path& directory, Done done) {
    if (wireguard_config::looksLikeWireguard(text)) {
      auto config = wireguard_config::parse(text);
      if (!config.has_value()) {
        done(std::unexpected(Problem{.kind = Problem::Kind::Wireguard, .wireguard = config.error()}));
        return;
      }
      done(fromWireguard(std::move(*config), fileName));
      return;
    }
    if (openvpn_config::looksLikeOpenVpn(text)) {
      readOpenVpn(text, fileName, directory, done);
      return;
    }
    done(std::unexpected(Problem{.kind = Problem::Kind::NotAVpn}));
  }

  void fromFile(const std::filesystem::path& path, Done done) {
    static const auto kAlways = std::make_shared<int>(0);
    BlockingPool::instance().run<std::optional<std::string>>(
        path, kAlways, [path] { return readSmallFile(path); },
        [path, done = std::move(done)](std::optional<std::string> text) {
          if (!text.has_value()) {
            done(std::unexpected(Problem{.kind = Problem::Kind::Unreadable}));
            return;
          }
          fromText(*text, path.filename().string(), path.parent_path(), done);
          util::secureWipe(*text);
        }
    );
  }

  void discard(const VpnDraft& draft) {
    if (std::holds_alternative<OpenVpnDraft>(draft.config)) {
      openvpn_import::removeStored(draft.uuid);
    }
  }

} // namespace vpn_read
