#pragma once

#include "util/secure_wipe.h"

#include <string>
#include <utility>

namespace settings {

  // The password row under one "Other networks" entry: closed, or open for one SSID with what was typed and the
  // last validation error. Closing wipes the typed password, and every way out closes: Cancel, Join, leaving the
  // page, closing the window, and a rebuild that no longer draws the row.
  class WifiJoinForm {
  public:
    WifiJoinForm() = default;
    WifiJoinForm(const WifiJoinForm&) = delete;
    WifiJoinForm& operator=(const WifiJoinForm&) = delete;
    ~WifiJoinForm() { close(); }

    [[nodiscard]] bool isOpen() const noexcept { return !m_ssid.empty(); }
    [[nodiscard]] const std::string& ssid() const noexcept { return m_ssid; }
    [[nodiscard]] const std::string& password() const noexcept { return m_password; }
    [[nodiscard]] const std::string& identity() const noexcept { return m_identity; }
    [[nodiscard]] const std::string& error() const noexcept { return m_error; }

    // An empty SSID closes the form.
    void open(std::string ssid) {
      close();
      m_ssid = std::move(ssid);
    }

    void close() {
      m_ssid.clear();
      util::secureWipe(m_password);
      m_identity.clear();
      m_error.clear();
    }

    // Typing applies only to an open form.
    void setPassword(const std::string& text) {
      if (!isOpen()) {
        return;
      }
      util::secureWipe(m_password);
      m_password = text;
    }

    void setIdentity(const std::string& text) {
      if (isOpen()) {
        m_identity = text;
      }
    }

    void fail(std::string error) {
      if (isOpen()) {
        m_error = std::move(error);
      }
    }

  private:
    std::string m_ssid;
    std::string m_password;
    std::string m_identity;
    std::string m_error;
  };

} // namespace settings
