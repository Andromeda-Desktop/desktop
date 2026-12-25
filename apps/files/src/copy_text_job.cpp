#include "copy_text_job.h"

#include "dbus/picture_text/picture_text.h"

#include <algorithm>
#include <utility>

CopyTextJob::CopyTextJob(picture_text::Client& client, std::vector<std::filesystem::path> pictures, Hooks hooks)
    : m_client(client), m_pictures(std::move(pictures)), m_hooks(std::move(hooks)) {}

CopyTextJob::~CopyTextJob() {
  if (m_read) {
    m_client.stop(*m_read);
  }
}

void CopyTextJob::next() {
  if (m_at == m_pictures.size()) {
    // Joined at the end: the setting is known by then.
    const bool keepBreaks = m_hooks.keepLineBreaks();
    std::string text;
    for (const auto& page : m_pages) {
      const std::string one = picture_text::joined(page, keepBreaks);
      if (!one.empty()) {
        text += text.empty() ? "" : "\n\n";
        text += one;
      }
    }
    const auto kind = !text.empty()                                  ? Result::Kind::Text
                      : m_unread != 0 && m_unread == m_pictures.size() ? Result::Kind::Failed
                                                                       : Result::Kind::Nothing;
    finish({.kind = kind, .text = std::move(text), .unread = m_unread, .firstUnread = std::move(m_firstUnread),
            .missing = std::move(m_missing)});
    return;
  }
  m_hooks.progress(m_at, m_pictures.size());
  m_hooks.decode(m_pictures[m_at], [this, alive = std::weak_ptr<bool>(m_alive)](std::optional<Raster> raster) {
    if (alive.expired()) {
      return;
    }
    if (raster) {
      read(*raster);
    } else {
      skip();
    }
  });
}

void CopyTextJob::skip() {
  if (m_unread++ == 0) {
    m_firstUnread = m_pictures[m_at];
  }
  ++m_at;
  next();
}

void CopyTextJob::read(const Raster& raster) {
  m_lines.clear();
  m_read = m_client.read(
      raster.picture, {},
      {.lines = [this](const std::vector<picture_text::Line>& lines) { m_lines = lines; },
       .ended = [this](picture_text::End how, const std::vector<std::string>& missing) {
         m_read.reset();
         if (how != picture_text::End::Done) {
           skip();
           return;
         }
         for (const std::string& name : missing) {
           if (!std::ranges::contains(m_missing, name)) {
             m_missing.push_back(name);
           }
         }
         m_pages.push_back(std::exchange(m_lines, {}));
         ++m_at;
         next();
       }}
  );
}

void CopyTextJob::finish(Result result) {
  const auto done = std::move(m_hooks.done);
  done(std::move(result));
}
