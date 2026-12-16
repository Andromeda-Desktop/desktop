#include "dbus/network/network_qr.h"

namespace network_qr {

  namespace {

    void appendEscaped(std::string& out, std::string_view text) {
      for (const char c : text) {
        if (c == '\\' || c == ';' || c == ',' || c == ':' || c == '"') {
          out += '\\';
        }
        out += c;
      }
    }

    std::string_view typeName(Security security) {
      switch (security) {
      case Security::Wpa:
        return "WPA";
      case Security::Sae:
        return "SAE";
      case Security::Open:
      case Security::Unsupported:
        break;
      }
      return "nopass";
    }

  } // namespace

  std::string wifiPayload(std::string_view ssid, Security security, std::string_view psk, bool hidden) {
    if (security == Security::Unsupported) {
      return {};
    }
    std::string out = "WIFI:T:";
    out += typeName(security);
    out += ";S:";
    appendEscaped(out, ssid);
    out += ';';
    if (security != Security::Open) {
      out += "P:";
      appendEscaped(out, psk);
      out += ';';
    }
    if (hidden) {
      out += "H:true;";
    }
    out += ';';
    return out;
  }

} // namespace network_qr
