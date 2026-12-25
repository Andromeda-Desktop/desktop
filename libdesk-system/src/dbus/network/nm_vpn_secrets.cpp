#include "dbus/network/nm_vpn_secrets.h"

#include "dbus/network/vpn_notes.h"
#include "dbus/network/openvpn_config.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <sdbus-c++/Error.h>
#include <string_view>
#include <utility>

namespace nm_vpn_secrets {

  namespace {

    using StringMap = std::map<std::string, std::string>;

    // NMSettingSecretFlags.
    constexpr unsigned long kSecretNotRequired = 0x4;

    constexpr std::string_view kMessageHint = "x-vpn-message:";
    constexpr std::string_view kCodeHint = "x-dynamic-challenge:";
    constexpr std::string_view kVisibleCodeHint = "x-dynamic-challenge-echo:";
    constexpr std::string_view kPeerHint = "peers.";
    constexpr std::string_view kPresharedKeyHint = ".preshared-key";
    constexpr std::size_t kMaxMessageBytes = 240;
    // Not a secret of the plugin: reply() folds it into the password.
    constexpr auto kStaticCodeKey = "static-code";

    StringMap vpnData(const nm_profile::Settings& connection) {
      const auto setting = connection.find(kVpnSetting);
      if (setting == connection.end()) {
        return {};
      }
      const auto data = setting->second.find("data");
      if (data == setting->second.end()) {
        return {};
      }
      try {
        return data->second.get<StringMap>();
      } catch (const sdbus::Error&) {
        return {};
      }
    }

    std::string valueOf(const StringMap& data, const std::string& key) {
      const auto it = data.find(key);
      return it != data.end() ? it->second : std::string{};
    }

    bool notRequired(const StringMap& data, const std::string& secret) {
      const std::string flags = valueOf(data, secret + "-flags");
      return !flags.empty()
          && flags.size() < 4
          && std::ranges::all_of(
              flags, [](char c) { return c >= '0' && c <= '9'; }
          )
          && (std::stoul(flags) & kSecretNotRequired) != 0;
    }

    Field namedField(const std::string& key) {
      if (key == "cert-pass") {
        return {.kind = FieldKind::KeyPassword, .key = key};
      }
      if (key == "http-proxy-password") {
        return {.kind = FieldKind::ProxyPassword, .key = key};
      }
      if (key == "challenge-response") {
        return {.kind = FieldKind::Code, .key = key};
      }
      return {.kind = key.contains("password") ? FieldKind::Password : FieldKind::Other, .key = key};
    }

    // One line of the server's own text: control characters become spaces, a long text is cut between characters.
    std::string plainMessage(std::string_view text) {
      std::string out;
      for (const char c : text) {
        const bool control = static_cast<unsigned char>(c) < 0x20 || c == 0x7F;
        if (control && (out.empty() || out.back() == ' ')) {
          continue;
        }
        out.push_back(control ? ' ' : c);
      }
      if (out.size() > kMaxMessageBytes) {
        std::size_t end = kMaxMessageBytes;
        while (end > 0 && (static_cast<unsigned char>(out[end]) & 0xC0U) == 0x80U) {
          --end;
        }
        out.resize(end);
        out += "…";
      }
      return out;
    }

    Ask askVpn(const nm_profile::Settings& connection, const std::vector<std::string>& hints) {
      Ask ask;
      std::string message;
      for (const std::string& hint : hints) {
        if (hint.starts_with(kMessageHint)) {
          message = plainMessage(std::string_view(hint).substr(kMessageHint.size()));
        } else if (hint.starts_with(kCodeHint) || hint.starts_with(kVisibleCodeHint)) {
          const bool visible = hint.starts_with(kVisibleCodeHint);
          const std::size_t prefix = visible ? kVisibleCodeHint.size() : kCodeHint.size();
          ask.fields.push_back({.kind = FieldKind::Code, .key = hint.substr(prefix), .visible = visible});
        } else if (!hint.empty() && !hint.starts_with("x-") && hint != "username") {
          // The user name is part of the profile, not a secret; the plugin refuses
          // it here.
          ask.fields.push_back(namedField(hint));
        }
      }
      if (!ask.fields.empty()) {
        // The plugin's own texts say "A password is required."; only a code or an unknown secret needs the text.
        const bool explains = std::ranges::any_of(ask.fields, [](const Field& field) {
          return field.kind == FieldKind::Code || field.kind == FieldKind::Other;
        });
        ask.message = explains ? std::move(message) : std::string{};
        // Before it connects NetworkManager asks without hints, so this password follows one that did not work.
        ask.again = std::ranges::contains(ask.fields, FieldKind::Password, &Field::kind);
        return ask;
      }

      const StringMap data = vpnData(connection);
      const std::string type = valueOf(data, "connection-type");
      if (type.starts_with("password") || type.empty()) {
        if (!notRequired(data, "password")) {
          ask.fields.push_back(namedField("password"));
        }
      }
      if (type == "tls") {
        ask.fields.push_back(namedField("cert-pass"));
      }
      if (!valueOf(data, "http-proxy-username").empty() && !notRequired(data, "http-proxy-password")) {
        ask.fields.push_back(namedField("http-proxy-password"));
      }
      return ask;
    }

    Ask askWireguard(const std::vector<std::string>& hints) {
      Ask ask;
      for (const std::string& hint : hints) {
        if (hint.starts_with(kPeerHint)
            && hint.ends_with(kPresharedKeyHint)
            && hint.size() > kPeerHint.size() + kPresharedKeyHint.size()) {
          ask.fields.push_back({
              .kind = FieldKind::PresharedKey,
              .key = "preshared-key",
              .peer = hint.substr(kPeerHint.size(), hint.size() - kPeerHint.size() - kPresharedKeyHint.size()),
          });
        }
      }
      if (ask.fields.empty() || std::ranges::contains(hints, "private-key")) {
        ask.fields.insert(ask.fields.begin(), {.kind = FieldKind::PrivateKey, .key = "private-key"});
      }
      return ask;
    }

  } // namespace

  Ask askFor(
      const nm_profile::Settings& connection, const std::string& settingName, const std::vector<std::string>& hints
  ) {
    if (settingName == kWireguardSetting) {
      return askWireguard(hints);
    }
    Ask ask = askVpn(connection, hints);
    const auto code = vpn_notes::read(nm_profile::stringOf(connection, "connection", "uuid").value_or("")).code;
    if (code.has_value() && std::ranges::contains(ask.fields, FieldKind::Password, &Field::kind)) {
      ask.fields.push_back({.kind = FieldKind::Code, .key = kStaticCodeKey, .visible = code->visible});
      ask.message = plainMessage(code->question);
      ask.codeInPassword = true;
    }
    return ask;
  }

  nm_profile::Settings reply(const std::string& settingName, const Ask& ask, const std::vector<std::string>& values) {
    const std::vector<Field>& fields = ask.fields;
    nm_profile::Settings out;
    auto& setting = out[settingName];
    if (settingName == kVpnSetting) {
      StringMap secrets;
      for (std::size_t i = 0; i < fields.size() && i < values.size(); ++i) {
        secrets.emplace(fields[i].key, values[i]);
      }
      if (ask.codeInPassword && !fields.empty()) {
        const auto code = secrets.extract(fields.back().key);
        secrets["password"] = openvpn_config::passwordWithCode(secrets["password"], code ? code.mapped() : "");
      }
      setting["secrets"] = sdbus::Variant{std::move(secrets)};
      return out;
    }
    std::vector<std::map<std::string, sdbus::Variant>> peers;
    for (std::size_t i = 0; i < fields.size() && i < values.size(); ++i) {
      if (fields[i].kind == FieldKind::PresharedKey) {
        peers.push_back({{"public-key", sdbus::Variant{fields[i].peer}}, {fields[i].key, sdbus::Variant{values[i]}}});
      } else {
        setting[fields[i].key] = sdbus::Variant{values[i]};
      }
    }
    if (!peers.empty()) {
      setting["peers"] = sdbus::Variant{std::move(peers)};
    }
    return out;
  }

} // namespace nm_vpn_secrets
