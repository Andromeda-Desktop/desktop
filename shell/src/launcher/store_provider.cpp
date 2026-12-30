#include "launcher/store_provider.h"

#include "core/log.h"
#include "dbus/andromeda/store_reach.h"
#include "i18n/i18n.h"
#include "ui/files/file_format.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cmath>
#include <array>
#include <cctype>
#include <chrono>
#include <utility>

namespace {

  constexpr Logger kLog("store-provider");
  constexpr std::string_view kInstall = "open";
  constexpr std::string_view kCancel = "cancel";
  constexpr std::string_view kShow = "show";
  // The question before anything asks Flathub, its two answers, and the wait for the first list of apps.
  constexpr std::string_view kQuestion = "?flathub";
  constexpr std::string_view kYes = "yes";
  constexpr std::string_view kNever = "never";
  constexpr std::string_view kLoading = "?loading";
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

  std::string clipped(std::string_view text, std::size_t limit) {
    std::size_t chars = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
      if ((static_cast<unsigned char>(text[i]) & 0xC0U) != 0x80U && ++chars > limit) {
        return std::string(StringUtils::trimRightView(text.substr(0, i))) + "…";
      }
    }
    return std::string(text);
  }

  // What an app reaches of the user's without asking, in one sentence.
  std::string accessText(const std::vector<std::string>& permissions) {
    using store_reach::Kind;
    std::vector<Kind> kinds;
    kinds.reserve(permissions.size());
    for (const std::string& permission : permissions) {
      kinds.push_back(store_reach::classify(permission).kind);
    }
    const auto has = [&](Kind kind) { return std::ranges::contains(kinds, kind); };
    if (has(Kind::Full) || has(Kind::Outside) || has(Kind::Session)) {
      return i18n::tr("launcher.store.access.outside");
    }
    std::vector<std::string_view> reach;
    if (has(Kind::AllFiles)) {
      reach.emplace_back("files");
    } else if (has(Kind::HomeFiles)) {
      reach.emplace_back("home");
    } else if (has(Kind::Folder)) {
      reach.emplace_back("folders");
    }
    if (has(Kind::Passwords)) {
      reach.emplace_back("passwords");
    }
    // Every device means the camera and the sound card; the way to play sound is also the way to record it.
    if (has(Kind::Devices)) {
      reach.emplace_back("camera");
    } else if (has(Kind::Microphone)) {
      reach.emplace_back("microphone");
    }
    const auto named = [](Kind kind) {
      switch (kind) {
      case Kind::AllFiles:
      case Kind::HomeFiles:
      case Kind::Folder:
      case Kind::Passwords:
      case Kind::Devices:
      case Kind::Microphone:
      // These three give nothing of the user's away.
      case Kind::Internet:
      case Kind::Windows:
      case Kind::Printers:
        return true;
      default:
        return false;
      }
    };
    if (!std::ranges::all_of(kinds, named)) {
      reach.emplace_back("other");
    }
    if (reach.empty()) {
      return i18n::tr("launcher.store.access.none");
    }
    std::string list;
    for (const std::string_view part : reach) {
      list += (list.empty() ? "" : ", ") + i18n::tr("launcher.store.access." + std::string(part));
    }
    return i18n::tr("launcher.store.access.reaches", "list", list);
  }

} // namespace

bool StoreProvider::startsWord(std::string_view name, std::string_view text) {
  for (std::size_t at = name.find(text); at != std::string_view::npos; at = name.find(text, at + 1)) {
    const auto before = at == 0 ? ' ' : name[at - 1];
    if (before == ' ' || before == '-' || before == '.' || before == '_') {
      return true;
    }
  }
  return false;
}

const DesktopEntry* StoreProvider::entryOf(const std::vector<DesktopEntry>& entries, std::string_view id) {
  // An id can end in ".desktop" itself ("org.telegram.desktop"), so nothing is cut off either.
  const auto it = std::ranges::find(entries, id, &DesktopEntry::id);
  return it == entries.end() ? nullptr : &*it;
}

StoreProvider::StoreProvider(std::unique_ptr<StoreService> store, Hooks hooks)
    : m_store(std::move(store)), m_hooks(std::move(hooks)) {
  m_store->setJobsCallback([this] { onJobs(); });
  m_store->setCatalogueCallback([this](const StoreCatalogue& catalogue) { setCatalogue(catalogue); });
}

bool StoreProvider::allowed() const { return m_hooks.allowed() == true; }

void StoreProvider::setCatalogue(const StoreCatalogue& catalogue) const {
  std::optional<std::string> missing;
  if (catalogue.apps == 0 && catalogue.state != "ready") {
    missing = i18n::tr("launcher.store.loading.note");
    if (catalogue.state == "failed") {
      missing = failureText(catalogue.reason);
    }
  }
  if (missing == m_missing) {
    return;
  }
  if (!missing.has_value()) {
    // What was answered came from an empty list.
    m_requested.reset();
    m_answered.reset();
  }
  m_missing = std::move(missing);
  changed();
}

void StoreProvider::begin() const {
  if (!allowed()) {
    return;
  }
  m_store->catalogue([this](const std::optional<StoreCatalogue>& catalogue) {
    setCatalogue(catalogue.value_or(StoreCatalogue{.state = "failed", .reason = "other"}));
  });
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
  begin();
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
  if (!allowed()) {
    m_answered = std::string(text);
    // Only for the name of something that is not here: a letter first, so no sum and no path.
    const std::string typed = plainText(text);
    const auto first = static_cast<unsigned char>(typed.front());
    const bool name = first >= 0x80U || std::isalpha(first) != 0;
    return name && !m_hooks.allowed().has_value() && !m_hooks.starts(typed) ? question(true) : std::vector<LauncherResult>{};
  }
  ask(text);
  return rows(text, true);
}

std::vector<LauncherResult> StoreProvider::question(bool plain) {
  LauncherResult result{.id = std::string(kQuestion), .title = i18n::tr("launcher.store.question.title"),
                        .subtitle = i18n::tr("launcher.store.question.note"), .glyphName = "download"};
  result.score = plain ? kStartScore : 1'000.0;
  // Enter lists the answers. It must not be one: where nothing else matches, this row is the first.
  result.control = LauncherControl{.kind = LauncherControl::Kind::Choice};
  return {result};
}

std::vector<LauncherResult> StoreProvider::queryPrefixed(std::string_view text) const {
  if (!allowed()) {
    m_answered = std::string(text);
    return question(false);
  }
  ask(text);
  return rows(text, false);
}

std::vector<LauncherResult> StoreProvider::rows(std::string_view text, bool plain) const {
  if (m_answered != text) {
    return {};
  }
  if (m_missing.has_value()) {
    LauncherResult wait{.id = std::string(kLoading), .title = i18n::tr("launcher.store.loading.title"),
                        .subtitle = *m_missing, .glyphName = std::string(defaultGlyphName())};
    wait.score = plain ? kStartScore : 1'000.0;
    return {wait};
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
  if (result.id == kQuestion) {
    return LauncherControl{.kind = LauncherControl::Kind::Choice};
  }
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
  if (result.providerId != kId || find(result.id) == nullptr || m_offers.contains(result.id) || m_hooks.installed(result.id)) {
    return;
  }
  m_offerDelay.start(kOfferDelay, [this, id = result.id] { askOffer(id); });
}

void StoreProvider::askOffer(const std::string& id) const {
  m_offers.insert_or_assign(id, std::nullopt);
  m_store->offer(id, [this, id](std::optional<StoreOffer> offer) {
    const auto it = m_offers.find(id);
    if (it == m_offers.end() || !offer.has_value()) {
      return;
    }
    it->second = std::move(offer);
    changed();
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
  if (result.id == kQuestion) {
    return {{.id = std::string(kYes), .title = i18n::tr("launcher.store.question.yes"), .glyph = "download"},
            {.id = std::string(kNever), .title = i18n::tr("launcher.store.question.no"), .glyph = "x"}};
  }
  if (result.id == kLoading) {
    return {};
  }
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
  if (result.id == kQuestion) {
    if (actionId != kYes && actionId != kNever) {
      return LauncherActionOutcome::Ignored;
    }
    m_hooks.allow(actionId == kYes);
    if (allowed()) {
      m_missing = i18n::tr("launcher.store.loading.note"); // until the store says how its list stands
      m_answered.reset();
      begin();
    }
    return LauncherActionOutcome::Refresh; // the apps take the question's place
  }
  if (actionId != kCancel || job(result.id) == nullptr) {
    return LauncherActionOutcome::Ignored;
  }
  cancel(result.id);
  return LauncherActionOutcome::Refresh;
}

void StoreProvider::cancel(const std::string& id) {
  if (const StoreJob* running = job(id); running != nullptr) {
    m_store->cancel(running->number);
  }
}

std::optional<StoreProvider::Installing> StoreProvider::installing() const {
  Installing now;
  float done = 0.0F;
  bool begun = false;
  for (const StoreJob& j : m_store->jobs()) {
    if (j.kind != "install" || j.ended()) {
      continue;
    }
    const bool runs = j.state == "running";
    if (now.count++ == 0 || (runs && !begun)) {
      now.id = j.app;
      now.stops = !runs || j.source != "system";
    }
    begun = begun || runs;
    if (runs && j.bytesTotal > 0) {
      done += std::clamp(static_cast<float>(j.bytesDone) / static_cast<float>(j.bytesTotal), 0.0F, 1.0F);
    }
  }
  if (now.count == 0) {
    return std::nullopt;
  }
  if (begun) {
    now.progress = std::floor(done / static_cast<float>(now.count) * 100.0F) / 100.0F;
  }
  if (const auto started = m_started.find(now.id); started != m_started.end()) {
    now.name = started->second.app.name;
  } else if (const StoreApp* app = find(now.id); app != nullptr) {
    now.name = app->name;
  }
  return now;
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
  // The store reports ten times a second while it loads, and every bar draws again for the hook.
  if (std::optional<Installing> now = installing(); now != m_told) {
    m_told = std::move(now);
    if (m_hooks.progress) {
      m_hooks.progress();
    }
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
        if (reason == "permissions") {
          askOffer(id); // the row shows what it wants now, before a second try
        }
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
  static constexpr std::array<std::string_view, 8> kKnown{"network", "timeout", "space", "signature",
                                                         "denied",  "gone",    "old",   "permissions"};
  return i18n::tr("launcher.store.failed." + std::string(std::ranges::contains(kKnown, reason) ? reason : "other"));
}
