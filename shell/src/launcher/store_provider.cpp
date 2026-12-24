#include "launcher/store_provider.h"

#include "core/log.h"
#include "i18n/i18n.h"
#include "ui/files/file_format.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <utility>

namespace {

  constexpr Logger kLog("store-provider");
  constexpr std::string_view kInstall = "open";
  constexpr std::string_view kCancel = "cancel";
  constexpr std::string_view kShow = "show";
  // The very name beats a file, but no app of this computer, setting or command with that name.
  constexpr double kNameScore = 1'650.0;
  constexpr double kInsteadScore = 1'600.0;
  // The start of a name comes after everything this computer has for the text.
  constexpr double kStartScore = -100.0;
  // Moving through the rows asks Flathub only about the one the user stops at.
  constexpr auto kOfferDelay = std::chrono::milliseconds(250);
  constexpr auto kMenuInterval = std::chrono::milliseconds(300);
  constexpr int kMenuTries = 20;
  // A maker's name keeps to one line of the preview.
  constexpr std::size_t kMakerChars = 30;

  std::string plainText(std::string_view text) {
    return StringUtils::foldForSearch(StringUtils::trimRightView(StringUtils::trimLeftView(text)));
  }

  // `text` starts the name or one of its words.
  bool startsWord(std::string_view name, std::string_view text) {
    for (std::size_t at = name.find(text); at != std::string_view::npos; at = name.find(text, at + 1)) {
      const auto before = at == 0 ? ' ' : name[at - 1];
      if (before == ' ' || before == '-' || before == '.' || before == '_') {
        return true;
      }
    }
    return false;
  }

  std::string clipped(std::string_view text, std::size_t limit) {
    std::size_t chars = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
      if ((static_cast<unsigned char>(text[i]) & 0xC0U) != 0x80U && ++chars > limit) {
        return std::string(StringUtils::trimRightView(text.substr(0, i))) + "…";
      }
    }
    return std::string(text);
  }

  // The widest thing an app may touch without asking, in a few words.
  std::string accessText(const std::vector<std::string>& permissions) {
    const auto has = [&](std::string_view word) { return std::ranges::contains(permissions, word); };
    const bool files = std::ranges::any_of(permissions, [](const std::string& p) { return p.starts_with("files:"); });
    if (has("talk:org.freedesktop.Flatpak") || has("bus:session")) {
      return i18n::tr("launcher.store.access.outside");
    }
    if (has("files:host") || has("files:host:ro")) {
      return i18n::tr("launcher.store.access.files");
    }
    if (has("files:home") || has("files:home:ro")) {
      return i18n::tr("launcher.store.access.home");
    }
    return i18n::tr(files ? "launcher.store.access.folders" : "launcher.store.access.none");
  }

} // namespace

StoreProvider::StoreProvider(std::unique_ptr<StoreService> store, Hooks hooks)
    : m_store(std::move(store)), m_hooks(std::move(hooks)) {
  m_store->setJobsCallback([this] { onJobs(); });
}

std::string StoreProvider::displayName() const { return i18n::tr("launcher.providers.store.title"); }

void StoreProvider::changed() const {
  if (m_open && m_onResultsChanged) {
    m_onResultsChanged();
  }
}

void StoreProvider::onLauncherOpened() {
  m_open = true;
  // Starts the store now, so the first typed name finds it ready.
  m_store->search({}, 1, [](const std::vector<StoreApp>&) {});
}

void StoreProvider::reset() {
  m_open = false;
  m_requested.reset();
  m_answered.reset();
  m_apps.clear();
  m_failed.clear();
  m_offers.clear();
  m_offerDelay.stop();
}

void StoreProvider::ask(std::string_view text) const {
  if (m_answered == text) {
    m_requested.reset(); // back to a text whose answer is still here
    return;
  }
  if (m_requested == text) {
    return;
  }
  m_requested = std::string(text);
  m_asking = true;
  m_store->search(*m_requested, kStoreLimit, [this, asked = *m_requested](std::vector<StoreApp> apps) {
    if (m_requested != asked) {
      return; // the user typed on
    }
    m_requested.reset();
    m_answered = asked;
    m_apps = std::move(apps);
    if (!m_asking) { // an answer given at once goes out with the query that asked
      changed();
    }
  });
  m_asking = false;
}

std::vector<LauncherResult> StoreProvider::query(std::string_view text) const {
  if (plainText(text).size() < kMinQuery) {
    m_requested.reset();
    m_answered = std::string(text); // nothing to wait for
    m_apps.clear();
    return {};
  }
  ask(text);
  return rows(text, true);
}

std::vector<LauncherResult> StoreProvider::queryPrefixed(std::string_view text) const {
  ask(text);
  return rows(text, false);
}

std::vector<LauncherResult> StoreProvider::rows(std::string_view text, bool plain) const {
  if (m_answered != text) {
    return {};
  }
  const std::string typed = plainText(text);
  std::vector<LauncherResult> out;
  for (const StoreApp& app : m_apps) {
    if (plain && out.size() == kPlainLimit) {
      break;
    }
    const std::string name = StringUtils::foldForSearch(app.name);
    const bool starts = startsWord(name, typed);
    // The menu's own row stands for an app that is here already.
    if (plain && (m_hooks.installed(app.id) || m_hooks.named(app.name) || (app.insteadOf.empty() && !starts))) {
      continue;
    }
    LauncherResult result = row(app);
    const double order = static_cast<double>(out.size());
    // The store's own order stands in its list.
    result.score = !plain ? 1'000.0 - order
        : name == typed ? kNameScore
        : !app.insteadOf.empty() ? kInsteadScore - order : kStartScore - order;
    out.push_back(std::move(result));
  }
  return out;
}

LauncherResult StoreProvider::row(const StoreApp& app) const {
  LauncherResult result{.id = app.id, .title = app.name, .glyphName = std::string(defaultGlyphName()), .iconPath = app.icon};
  result.preview = true;
  result.control = control(result);
  const auto failure = m_failed.find(app.id);
  if (result.control.has_value()) {
    result.subtitle = i18n::tr("launcher.store.installing");
  } else if (m_hooks.installed(app.id) || m_fresh.contains(app.id)) {
    result.subtitle = i18n::tr("launcher.store.installed");
  } else if (failure != m_failed.end()) {
    result.subtitle = failureText(failure->second);
  } else if (!app.insteadOf.empty()) {
    result.subtitle = i18n::tr("launcher.store.instead-of", "name", app.insteadOf);
  } else {
    result.subtitle = i18n::tr("launcher.store.install");
  }
  return result;
}

const StoreJob* StoreProvider::job(const std::string& id) const {
  const auto& jobs = m_store->jobs();
  const auto it = std::ranges::find_if(jobs, [&](const StoreJob& j) {
    return j.app == id && j.kind == "install" && !j.ended();
  });
  return it == jobs.end() ? nullptr : &*it;
}

const StoreApp* StoreProvider::find(const std::string& id) const {
  const auto it = std::ranges::find(m_apps, id, &StoreApp::id);
  return it == m_apps.end() ? nullptr : &*it;
}

std::optional<LauncherControl> StoreProvider::control(const LauncherResult& result) const {
  const StoreJob* running = job(result.id);
  if (running == nullptr && !m_started.contains(result.id)) {
    return std::nullopt;
  }
  LauncherControl control{.kind = LauncherControl::Kind::Progress};
  if (running == nullptr || running->state == "waiting") {
    control.text = i18n::tr("launcher.store.waiting");
  } else if (running->bytesTotal > 0) {
    control.value = std::clamp(static_cast<double>(running->bytesDone) / static_cast<double>(running->bytesTotal), 0.0, 1.0);
    // The last bytes come before the app is in place.
    control.text = i18n::tr("launcher.store.percent", "percent", std::to_string(static_cast<int>(control.value * 100.0)));
  }
  return control;
}

void StoreProvider::selected(const LauncherResult& result) const {
  m_offerDelay.stop();
  if (result.providerId != kId || m_offers.contains(result.id) || m_hooks.installed(result.id)) {
    return;
  }
  m_offerDelay.start(kOfferDelay, [this, id = result.id] {
    m_offers.emplace(id, std::nullopt);
    m_store->offer(id, [this, id](std::optional<StoreOffer> offer) {
      const auto it = m_offers.find(id);
      if (it == m_offers.end() || !offer.has_value()) {
        return;
      }
      it->second = std::move(offer);
      changed();
    });
  });
}

std::string StoreProvider::previewText(const LauncherResult& result) const {
  const StoreApp* app = find(result.id);
  if (app == nullptr) {
    return {};
  }
  std::string text;
  if (!app->developer.empty()) {
    text = i18n::tr(
        app->verified ? "launcher.store.by-verified" : "launcher.store.by", "name", clipped(app->developer, kMakerChars)
    );
  }
  if (const auto offer = m_offers.find(result.id); offer != m_offers.end() && offer->second.has_value()) {
    text += text.empty() ? "" : "\n";
    text += i18n::tr("launcher.store.download", "size", formatFileSize(offer->second->downloadBytes));
    text += "\n" + accessText(offer->second->permissions);
  }
  return text;
}

bool StoreProvider::activate(const LauncherResult& result) {
  const std::string id = result.id;
  if (m_hooks.installed(id)) {
    m_hooks.open(id);
    return true;
  }
  const StoreApp* app = find(id);
  if (app == nullptr || m_started.contains(id) || m_fresh.contains(id) || job(id) != nullptr) {
    return false;
  }
  kLog.info("install {}", id);
  m_failed.erase(id);
  std::uint32_t newest = 0;
  for (const StoreJob& j : m_store->jobs()) {
    newest = std::max(newest, j.number);
  }
  m_started.emplace(id, Started{.app = *app, .after = newest});
  m_store->install(id, [this, id](const std::string& reason) { ended(id, reason); });
  changed();
  return false; // the row shows how far it is
}

std::vector<LauncherAction> StoreProvider::actions(const LauncherResult& result) const {
  std::vector<LauncherAction> show;
  if (m_hooks.hasWindow()) {
    show.push_back({.id = std::string(kShow), .title = i18n::tr("launcher.store.show"), .glyph = "info-circle"});
  }
  const auto withShow = [&show](LauncherAction first) {
    show.insert(show.begin(), std::move(first));
    return std::move(show);
  };
  if (job(result.id) != nullptr) {
    return withShow({.id = std::string(kCancel), .title = i18n::tr("launcher.store.cancel"), .glyph = "x"});
  }
  if (m_started.contains(result.id) || m_fresh.contains(result.id)) {
    return show;
  }
  if (m_hooks.installed(result.id)) {
    return withShow({.id = std::string(kInstall), .title = i18n::tr("launcher.context-menu.open"), .glyph = "app-window"});
  }
  return withShow({.id = std::string(kInstall),
                   .title = i18n::tr(m_failed.contains(result.id) ? "launcher.store.try-again" : "launcher.store.install"),
                   .glyph = "download"});
}

LauncherActionOutcome StoreProvider::runAction(const LauncherResult& result, std::string_view actionId) {
  if (actionId == kShow) {
    m_hooks.show(result.id);
    return LauncherActionOutcome::Close;
  }
  const StoreJob* running = job(result.id);
  if (actionId != kCancel || running == nullptr) {
    return LauncherActionOutcome::Ignored;
  }
  m_store->cancel(running->number);
  return LauncherActionOutcome::Refresh;
}

void StoreProvider::onJobs() {
  std::vector<std::pair<std::string, std::string>> done;
  const auto& jobs = m_store->jobs();
  for (const auto& [id, started] : m_started) {
    const auto it = std::ranges::find_if(jobs, [&](const StoreJob& j) {
      return j.app == id && j.kind == "install" && j.number > started.after;
    });
    if (it == jobs.end()) {
      // The answer to Install is still on its way, or the store left in the middle.
      if (jobs.empty()) {
        done.emplace_back(id, "other");
      }
    } else if (it->ended()) {
      done.emplace_back(id, it->state == "failed" ? (it->reason.empty() ? "other" : it->reason) : it->state);
    }
  }
  for (const auto& [id, state] : done) {
    ended(id, state);
  }
  if (!m_open || !m_onControlChanged) {
    return;
  }
  for (const StoreApp& app : m_apps) {
    if (job(app.id) != nullptr) {
      m_onControlChanged(app.id);
    }
  }
}

void StoreProvider::ended(const std::string& id, const std::string& reason) {
  const auto started = m_started.find(id);
  if (started == m_started.end()) {
    return;
  }
  const StoreApp app = std::move(started->second.app);
  m_started.erase(started);
  if (reason == "done") {
    m_fresh.insert(id);
    waitForMenu();
  }
  if (reason != "cancelled") {
    if (m_open) {
      if (reason != "done") {
        m_failed.insert_or_assign(id, reason);
      }
    } else if (m_hooks.ended) {
      m_hooks.ended(app, reason == "done" ? std::string() : reason);
    }
  }
  changed();
}

void StoreProvider::waitForMenu() {
  m_menuTries = 0;
  m_menuTimer.startRepeating(kMenuInterval, [this] {
    const std::size_t arrived = std::erase_if(m_fresh, [this](const std::string& id) { return m_hooks.installed(id); });
    if (++m_menuTries == kMenuTries) {
      m_fresh.clear();
    }
    if (m_fresh.empty()) {
      m_menuTimer.stop();
    }
    if (arrived > 0) {
      changed();
    }
  });
}

std::string StoreProvider::failureText(std::string_view reason) {
  static constexpr std::array<std::string_view, 7> kKnown{"network", "timeout", "space", "signature", "denied", "gone", "old"};
  return i18n::tr("launcher.store.failed." + std::string(std::ranges::contains(kKnown, reason) ? reason : "other"));
}
