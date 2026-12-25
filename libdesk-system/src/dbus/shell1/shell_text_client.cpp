#include "dbus/shell1/shell_text_client.h"

#include "calculator/calculation_wire.h"
#include "core/deferred_call.h"
#include "core/log.h"

#include <glib.h>
#include <sdbus-c++/sdbus-c++.h>
#include <utility>

namespace shell_text {

  namespace {
    constexpr Logger kLog("shell1");

    struct Character {
      gunichar value = 0; // 0 at the end of the text
      std::size_t length = 0;
    };

    Character characterAt(std::string_view text, std::size_t at) {
      if (at >= text.size()) {
        return {};
      }
      const gunichar value = g_utf8_get_char_validated(text.data() + at, static_cast<gssize>(text.size() - at));
      if (value == static_cast<gunichar>(-1) || value == static_cast<gunichar>(-2) || value == 0) {
        return {.value = 0xFFFD, .length = 1};
      }
      return {.value = value, .length = static_cast<std::size_t>(g_unichar_to_utf8(value, nullptr))};
    }

    bool space(gunichar c) { return g_unichar_isspace(c) != FALSE; }
    // Han and kana: a word may end at any of them.
    bool ideograph(gunichar c) { return c != 0 && g_unichar_break_type(c) == G_UNICODE_BREAK_IDEOGRAPHIC; }
    bool fullStop(gunichar c) { return c == U'.' || c == U'!' || c == U'?' || c == U'…'; }
    bool wideStop(gunichar c) { return c == U'。' || c == U'！' || c == U'？'; }

    // The furthest byte at which a start of `text` within the limits may end, by what would end there.
    struct Ends {
      std::size_t sentence = 0; // a sentence or a line
      std::size_t word = 0;
      std::size_t character = 0;
    };

    Ends ends(std::string_view text, std::size_t bytes, std::size_t characters) {
      Ends out;
      std::size_t at = 0;
      for (std::size_t count = 1; count <= characters && at < text.size(); ++count) {
        const Character c = characterAt(text, at);
        const std::size_t next = at + c.length;
        if (next > bytes) {
          break;
        }
        const gunichar after = characterAt(text, next).value;
        out.character = next;
        if (after == 0 || space(c.value) || space(after) || ideograph(c.value) || ideograph(after)) {
          out.word = next;
        }
        if (c.value == U'\n' || wideStop(c.value) || (fullStop(c.value) && (after == 0 || space(after)))) {
          out.sentence = next;
        }
        at = next;
      }
      return out;
    }

    std::string start(std::string_view text, std::size_t length) {
      while (length > 0 && g_ascii_isspace(text[length - 1]) != FALSE) {
        --length;
      }
      return std::string(text.substr(0, length));
    }
  } // namespace

  std::string forSearch(std::string_view text) {
    const Ends e = ends(text, kSearchBytes, text.size());
    if (e.character == text.size()) {
      return std::string(text);
    }
    return start(text, e.word != 0 ? e.word : e.character);
  }

  std::string forReading(std::string_view text) {
    const Ends e = ends(text, text.size(), kReadCharacters);
    if (e.character == text.size()) {
      return std::string(text);
    }
    return start(text, e.sentence != 0 ? e.sentence : e.word != 0 ? e.word : e.character);
  }

  Client::Client(sdbus::IConnection& sessionBus) : m_bus(sessionBus) {}
  Client::~Client() = default;

  void Client::searchWeb(std::string_view text, const std::string& activationToken, Done done) {
    call("SearchWeb", std::move(done), forSearch(text), activationToken);
  }

  void Client::readText(std::string_view text, Done done) { call("ReadText", std::move(done), forReading(text)); }

  template <typename... Args> void Client::call(const char* method, Done done, const Args&... arguments) {
    try {
      if (!m_proxy) {
        m_proxy = sdbus::createProxy(
            m_bus, sdbus::ServiceName{desk_calc::wire::kService}, sdbus::ObjectPath{desk_calc::wire::kPath}
        );
      }
      m_proxy->callMethodAsync(method)
          .onInterface(desk_calc::wire::kService)
          .withArguments(arguments...)
          .uponReplyInvoke([method, done](std::optional<sdbus::Error> error) {
            if (error.has_value()) {
              kLog.warn("{}: {}", method, error->what());
            }
            done(!error.has_value());
          });
    } catch (const sdbus::Error& error) {
      kLog.warn("{}: {}", method, error.what());
      DeferredCall::callLaterIfAlive(m_alive, [done = std::move(done)] { done(false); });
    }
  }

} // namespace shell_text
