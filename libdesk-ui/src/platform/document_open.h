#pragma once

#include "protocols/uri.h"

#include <algorithm>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class DocumentOpen {
public:
  using Handler = std::function<bool(const std::vector<std::string>&)>;
  using Reply = std::function<void(bool)>;
  enum class Source { External, LaunchArgument };

  void setHandler(Handler handler) {
    if (!m_stopped) {
      m_handler = std::move(handler);
    }
  }

  // Only an explicit launch argument can name AppKit's pending open. Give that request the entire argv
  // playlist (including deliberate repeats) so the callback can't later replace it with just one file.
  [[nodiscard]] bool bindLaunchSelection(const std::vector<std::string>& uris, std::optional<std::size_t> argument) {
    if (m_started || !m_pending || m_pending->source != Source::LaunchArgument || !argument
        || *argument >= uris.size() || m_pending->uris.size() != 1 || m_pending->uris.front() != uris[*argument]) {
      return false;
    }
    m_pending->uris = uris;
    return true;
  }

  // AppKit's replyToOpenOrPrint: takes no request ID. Only defer one reply; a second or reentrant
  // delegate call must fail inline, not leave an ambiguous pair of replies to send after startup.
  // Each item is an absolute path (handed over as a file URI) or an http(s) URL (handed over as it is).
  void submit(std::vector<std::string> paths, Reply reply, Source source = Source::External) {
    if (m_stopped || !m_handler || m_pending || m_dispatching || paths.empty()) {
      reply(false);
      return;
    }
    for (auto& path : paths) {
      if (path.find('\0') != std::string::npos) {
        reply(false);
        return;
      }
      if (isWebUrl(path)) {
        continue;
      }
      if (!path.starts_with('/')) {
        reply(false);
        return;
      }
      path = uri::fileUri(path);
    }
    m_pending.emplace(Request{std::move(paths), std::move(reply), source});
    dispatch();
  }

  void started() {
    m_started = true;
    dispatch();
  }

  void stop() {
    m_stopped = true;
    // Logout can terminate inside the open callback, before dispatch() gets control back.
    if (m_pending) {
      complete(false);
    }
    if (!m_dispatching) {
      m_handler = {};
    }
  }

private:
  static bool isWebUrl(const std::string& item) {
    const auto host = item.starts_with("https://") ? 8U : item.starts_with("http://") ? 7U : 0U;
    return host != 0 && item.size() > host
        && std::ranges::none_of(item, [](unsigned char c) { return c <= ' ' || c == 0x7F; });
  }

  struct Request {
    std::vector<std::string> uris;
    Reply reply;
    Source source;
  };

  void complete(bool accepted) {
    auto reply = std::move(m_pending->reply);
    m_pending.reset();
    reply(accepted);
  }

  void dispatch() {
    if (!m_started || !m_pending || m_dispatching) {
      return;
    }
    m_dispatching = true;
    auto uris = std::move(m_pending->uris);
    bool accepted = false;
    try {
      accepted = m_handler(uris);
    } catch (...) {
      accepted = false;
    }
    if (m_pending) { // A reentrant quit may already have replied.
      complete(accepted);
    }
    m_dispatching = false;
    if (m_stopped) {
      m_handler = {};
    }
  }

  Handler m_handler;
  std::optional<Request> m_pending;
  bool m_started = false;
  bool m_stopped = false;
  bool m_dispatching = false;
};
