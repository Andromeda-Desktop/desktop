#include "picture_text/copy_text.h"

#include "design_tokens.h"
#include "i18n/i18n.h"
#include "models/model_text.h"
#include "util/string_utils.h"

#include <algorithm>
#include <utility>

namespace {
  // More than the card's one line can show; the label ends it with an ellipsis.
  constexpr std::size_t kPreviewBytes = 200;

  std::string preview(std::string_view text) {
    std::string line;
    bool gap = false;
    for (const char c : text) {
      if (c == ' ' || c == '\n' || c == '\t' || c == '\r') {
        gap = !line.empty();
        continue;
      }
      if (std::exchange(gap, false)) {
        line += ' ';
      }
      line += c;
      if (line.size() > kPreviewBytes) {
        break;
      }
    }
    return StringUtils::truncateUtf8(line, kPreviewBytes);
  }

  LiveActivity plain(const char* titleKey, std::string subtitle) {
    return LiveActivity{
        .glyph = "text-recognition",
        .title = i18n::tr(titleKey),
        .subtitle = std::move(subtitle),
        .quiet = true,
    };
  }
} // namespace

CopyText::CopyText(PictureTextModels& models, Hooks hooks) : m_models(models), m_hooks(std::move(hooks)) {}

CopyText::~CopyText() { m_models.setWatched(false, PictureTextModels::Watcher::Notice); }

void CopyText::copyTextResult(PictureTextRead read) {
  std::deque<Notice> notices;
  switch (read.end) {
  case picture_text::End::Stopped:
    return;
  case picture_text::End::Failed:
  case picture_text::End::Unavailable:
  case picture_text::End::TooLarge:
  case picture_text::End::BadPicture:
  case picture_text::End::Busy:
  case picture_text::End::NotAllowed:
    notices.emplace_back(Unreadable{});
    break;
  case picture_text::End::Done:
    if (!StringUtils::isBlank(read.text)) {
      if (m_hooks.copy(read.text)) {
        notices.emplace_back(Copied{std::move(read.text)});
      } else {
        notices.emplace_back(NotCopied{});
      }
    } else if (read.missing.empty()) {
      notices.emplace_back(NoText{});
    }
    for (auto& model : read.missing) {
      notices.emplace_back(Script{std::move(model)});
    }
    break;
  }
  show(std::move(notices));
}

void CopyText::reportUnavailable() { show({Unavailable{}}); }

void CopyText::show(std::deque<Notice> notices) {
  // A failed download waits its turn behind the answer to a newer read; that read's own card of the script says it.
  for (const Notice& earlier : m_notices) {
    const auto* failed = std::get_if<DownloadFailed>(&earlier);
    if (failed != nullptr && std::ranges::none_of(notices, [failed](const Notice& n) {
          const auto* script = std::get_if<Script>(&n);
          return script != nullptr && script->model == failed->model;
        })) {
      notices.push_back(*failed);
    }
  }
  m_notices = std::move(notices);
  ++m_shown;
  m_held = false;
  if (std::exchange(m_timed, false)) {
    m_hooks.wake(std::nullopt);
  }
  settle();
  m_hooks.changed();
}

void CopyText::next() {
  m_notices.pop_front();
  ++m_shown;
  if (std::exchange(m_timed, false)) {
    m_hooks.wake(std::nullopt);
  }
  settle();
  m_hooks.changed();
}

bool CopyText::needsModels(const Notice& notice) {
  return std::holds_alternative<Script>(notice) || std::holds_alternative<DownloadFailed>(notice);
}

void CopyText::downloadFailed(const std::string& model, ModelFailure failure) {
  // The Settings page says it on the script's own row.
  if (m_models.watchedBy(PictureTextModels::Watcher::Page)) {
    return;
  }
  for (Notice& notice : m_notices) {
    // The card that offered the script says why it did not come.
    if (const auto* script = std::get_if<Script>(&notice); script != nullptr && script->model == model) {
      return;
    }
    if (auto* failed = std::get_if<DownloadFailed>(&notice); failed != nullptr && failed->model == model) {
      failed->failure = failure;
      m_hooks.changed();
      return;
    }
  }
  // A download that runs holds the front until it ends: the failure of another does not wait for that.
  if (downloading()) {
    m_notices.push_front(DownloadFailed{model, failure});
    ++m_shown;
  } else {
    m_notices.push_back(DownloadFailed{model, failure});
  }
  settle();
  m_hooks.changed();
}

void CopyText::settle() {
  const auto follow = [this] {
    m_models.setWatched(std::ranges::any_of(m_notices, needsModels), PictureTextModels::Watcher::Notice);
  };
  // Before the checks below: a client that answers at once runs modelsChanged() from in here.
  follow();
  while (!m_notices.empty()) {
    const picture_text::Model* model = shownModel();
    if (model == nullptr || (model->state != ModelState::Ready && model->state != ModelState::Included)) {
      break;
    }
    m_notices.pop_front();
    ++m_shown;
  }
  follow();
  if (m_notices.empty()) {
    m_held = false;
  }
  // A script waits for the list before it shows, and a download stays until it ends.
  const bool timed = !m_notices.empty() && !downloading() && (!needsModels(m_notices.front()) || m_models.current());
  if (std::exchange(m_timed, timed) != timed && !m_held) {
    m_hooks.wake(
        timed ? std::optional(std::chrono::milliseconds{Tokens::componentToastUndoTimeoutMs}) : std::nullopt
    );
  }
}

void CopyText::modelsChanged() {
  if (std::ranges::none_of(m_notices, needsModels)) {
    return;
  }
  settle();
  m_hooks.changed();
}

void CopyText::tick() {
  if (m_timed && !m_held) {
    next();
  }
}

const picture_text::Model* CopyText::shownModel() const {
  if (m_notices.empty() || !m_models.current()) {
    return nullptr;
  }
  const auto* script = std::get_if<Script>(&m_notices.front());
  return script == nullptr ? nullptr : m_models.find(script->model);
}

bool CopyText::downloading() const {
  const picture_text::Model* model = shownModel();
  return model != nullptr && model->state == ModelState::Loading;
}

std::optional<LiveActivity> CopyText::notice() { return downloading() ? std::nullopt : card(); }

std::optional<LiveActivity> CopyText::download() { return downloading() ? card() : std::nullopt; }

std::optional<LiveActivity> CopyText::card() {
  if (m_notices.empty()) {
    return std::nullopt;
  }
  struct Visitor {
    CopyText& self;
    std::optional<LiveActivity> operator()(const Copied& copied) const {
      LiveActivity activity{
          .glyph = "copy",
          .title = i18n::tr("live-activity.text-copied"),
          .subtitle = preview(copied.text),
      };
      if (self.m_hooks.readAloud) {
        activity.textAction = LiveActivity::TextAction{
            .label = i18n::tr("live-activity.read-aloud"),
            .run = [&self = self, shown = self.m_shown, text = copied.text] {
              // A second press before the card is redrawn must not end the next notice.
              if (shown == self.m_shown) {
                self.m_hooks.readAloud(text);
                self.next();
              }
            },
        };
      }
      return activity;
    }
    std::optional<LiveActivity> operator()(const NoText& /*notice*/) const {
      return plain("live-activity.no-text", i18n::tr("live-activity.clipboard-unchanged"));
    }
    std::optional<LiveActivity> operator()(const Unreadable& /*notice*/) const {
      return plain("live-activity.picture-unreadable", i18n::tr("live-activity.clipboard-unchanged"));
    }
    std::optional<LiveActivity> operator()(const NotCopied& /*notice*/) const {
      return plain("live-activity.copy-failed", i18n::tr("live-activity.clipboard-unchanged"));
    }
    std::optional<LiveActivity> operator()(const Unavailable& /*notice*/) const {
      return plain("live-activity.copy-text-unavailable", {});
    }
    std::optional<LiveActivity> operator()(const Script& script) const { return self.scriptCard(script); }
    std::optional<LiveActivity> operator()(const DownloadFailed& failed) const { return self.failureCard(failed); }
  };
  std::optional<LiveActivity> activity = std::visit(Visitor{*this}, m_notices.front());
  if (activity.has_value()) {
    // It answers what the user just did, over a fullscreen video too; what a download does or did does not.
    activity->overFullscreen = !downloading() && !std::holds_alternative<DownloadFailed>(m_notices.front());
    activity->held = [this](bool held) {
      if (std::exchange(m_held, held) != held && m_timed) {
        m_hooks.wake(
            held ? std::nullopt : std::optional(std::chrono::milliseconds{Tokens::componentToastUndoTimeoutMs})
        );
      }
    };
  }
  return activity;
}

std::function<void(wl_output*)> CopyText::opensSettings() {
  return [this, shown = m_shown](wl_output* /*output*/) {
    if (shown == m_shown) {
      m_hooks.openSettings();
      next();
    }
  };
}

std::optional<LiveActivity> CopyText::failureCard(const DownloadFailed& failed) {
  const picture_text::Model* model = m_models.current() ? m_models.find(failed.model) : nullptr;
  if (model == nullptr) {
    return std::nullopt;
  }
  LiveActivity activity = plain("live-activity.script-text", modelFailureText(failed.failure, modelSizeText(model->size)));
  activity.title = i18n::tr("live-activity.script-text", "script", model->title);
  activity.open = opensSettings();
  return activity;
}

std::optional<LiveActivity> CopyText::scriptCard(const Script& script) {
  if (!m_models.current()) {
    return std::nullopt;
  }
  const picture_text::Model* model = m_models.find(script.model);
  if (model == nullptr) {
    // The service left between the read and the list: Settings asks for it again.
    LiveActivity activity = plain("live-activity.script-unknown", i18n::tr("live-activity.download-in-settings"));
    activity.open = opensSettings();
    return activity;
  }
  LiveActivity activity = plain("live-activity.script-text", {});
  activity.title = i18n::tr("live-activity.script-text", "script", model->title);
  activity.open = opensSettings();
  const std::string size = modelSizeText(model->size);
  const auto get = [this, name = model->name](const char* labelKey) {
    return LiveActivity::TextAction{
        .label = i18n::tr(labelKey), .run = [this, name] { m_models.download(name); }, .primary = true
    };
  };
  switch (model->state) {
  case ModelState::Included:
  case ModelState::Ready:
    return std::nullopt;
  case ModelState::Absent: {
    const auto failure = m_models.failures().find(model->name);
    activity.subtitle = failure == m_models.failures().end()
        ? i18n::tr("live-activity.script-absent", "size", size)
        : modelFailureText(failure->second, size);
    activity.textAction = get("live-activity.script-download");
    break;
  }
  case ModelState::Broken:
    activity.subtitle = i18n::tr("settings.accessibility.damaged");
    activity.textAction = get("settings.accessibility.download-again");
    break;
  case ModelState::Loading: {
    const int percent = modelPercent(*model);
    activity.quiet = false;
    activity.subtitle = i18n::tr("settings.accessibility.downloading", "value", std::to_string(percent));
    activity.progress = static_cast<float>(percent) / 100.0F;
    activity.actionGlyph = "close";
    activity.action = [this, shown = m_shown, name = model->name] {
      if (shown == m_shown) {
        m_models.remove(name);
        next();
      }
    };
    break;
  }
  }
  return activity;
}
