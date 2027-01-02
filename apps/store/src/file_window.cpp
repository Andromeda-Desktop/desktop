#include "file_window.h"

#include "app/app_window.h"
#include "app/desk_app.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "dbus/caller.h"
#include "dbus/session_bus.h"
#include "dbus/systemd/systemd_unit_name.h"
#include "desktop_file.h"
#include "files/file_ops_client.h"
#include "i18n/i18n.h"
#include "store_parts.h"
#include "store_words.h"
#include "system/launch_context.h"
#include "ui/builders.h"
#include "ui/files/file_format.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <unistd.h>

namespace {

  constexpr Logger kLog("app-file");
  constexpr float kWidth = 544.0F;
  const float& kEdge = Tokens::spaceP32;
  constexpr float kIcon = 80.0F;
  constexpr float kShowRoom = 72.0F; // the Show link beside a row
  // Until the whole file is read the window shows what its start tells, but not for a blink.
  constexpr auto kPatience = std::chrono::milliseconds(250);

  std::string tr(std::string_view key) { return i18n::tr("store.file." + std::string(key)); }

  std::string named(std::string_view key, const std::string& name) {
    return i18n::tr("store.file." + std::string(key), "name", name);
  }

  std::string joined(const std::vector<std::string>& names) {
    std::string all;
    for (const std::string& name : names) {
      all += (all.empty() ? "" : ", ") + name;
    }
    return all;
  }

  // "1:1.4.0-2ubuntu1" of a package and "1.19.1+66" are 1.4.0 and 1.19.1 to people.
  std::string plainVersion(std::string version) {
    if (const std::size_t epoch = version.find(':'); epoch != std::string::npos) {
      version.erase(0, epoch + 1);
    }
    version.erase(std::min(version.find('+'), version.size()));
    return version.substr(0, version.rfind('-'));
  }

} // namespace

std::string senderAppName(SessionBus& bus, const std::string& sender) {
  if (sender.empty()) {
    return {};
  }
  const std::optional<BusCaller> caller = busCaller(bus.connection(), sender);
  if (!caller.has_value() || caller->pid == static_cast<std::uint32_t>(::getpid())) {
    return {};
  }
  std::vector<std::string> ids;
  if (caller->kind == BusCaller::Kind::Sandboxed) {
    ids.push_back(caller->appId);
  } else {
    const std::string process = "/proc/" + std::to_string(caller->pid);
    std::string group;
    std::getline(std::ifstream(process + "/cgroup"), group);
    ids.push_back(appIdFromUnit(group.substr(group.rfind('/') + 1)));
    std::error_code ignored;
    ids.push_back(std::filesystem::read_symlink(process + "/exe", ignored).filename().string());
  }
  for (const std::string& id : ids) {
    if (id.empty() || id == "dev.andromeda.AppStore" || id == "andromeda-app-store") {
      continue;
    }
    if (GDesktopAppInfo* app = desktopFile(id)) {
      const std::string name = g_app_info_get_display_name(G_APP_INFO(app));
      const bool shown = g_app_info_should_show(G_APP_INFO(app)) != FALSE;
      g_object_unref(app);
      if (shown) {
        return name;
      }
    }
  }
  return {};
}

FileWindow::FileWindow(DeskApp& app, std::string path, std::string opener, Actions actions)
    : m_app(app), m_lease(app.lease()), m_path(std::move(path)), m_opener(std::move(opener)), m_actions(std::move(actions)), m_store(*app.bus()) {
  m_store.setJobsCallback([this] { jobsMoved(); });
  again();
}

FileWindow::~FileWindow() = default;

std::string FileWindow::shown(const std::string& version) const { return isAndroid() ? version : plainVersion(version); }

std::string FileWindow::fileName() const { return std::filesystem::path(m_path).filename().string(); }

void FileWindow::again() {
  if (m_step == Step::Working) {
    return;
  }
  m_step = Step::Looking;
  m_whole = false;
  m_unreadable = false;
  m_reason.clear();
  m_job = 0;
  m_store.lookAt(m_path, [this](std::optional<StoreFile> file, const std::string& /*reason*/) {
    if (!m_whole && file.has_value()) {
      m_file = std::move(*file);
      if (m_window != nullptr) {
        rebuild();
      } else {
        m_patience.start(kPatience, [this] { openWindow(); });
      }
    }
  });
  m_store.lookInside(m_path, [this](std::optional<StoreFile> file, const std::string& reason) {
    known(std::move(file), reason);
  });
}

void FileWindow::known(std::optional<StoreFile> file, const std::string& reason) {
  m_whole = true;
  m_patience.stop();
  if (file.has_value()) {
    m_file = std::move(*file);
  } else {
    m_unreadable = true;
    m_reason = reason;
    if (m_file.name.empty()) {
      m_file.name = fileName();
    }
  }
  m_step = Step::Choice;
  if (m_window != nullptr) {
    rebuild();
  } else {
    openWindow();
  }
}

void FileWindow::raise(const std::string& activationToken) {
  m_token = activationToken;
  if (m_window != nullptr) {
    m_window->activate(activationToken);
  }
}

void FileWindow::openWindow() {
  if (m_window != nullptr) {
    return;
  }
  // The heights of the usual choices, so that the window opens with the size it keeps.
  m_height = m_file.store.empty() || !m_file.fits.empty() ? 420 : m_file.kind == "appimage" ? 416 : 400;
  AppWindow& window = m_app.addWindow({
      .appId = m_app.info().id,
      .title = m_file.name.empty() ? fileName() : m_file.name,
      .stateKey = "file",
      .width = static_cast<std::uint32_t>(kWidth),
      .height = m_height,
      .fixedSize = true,
      .header = false,
      .contentFollowsSize = true,
  });
  m_window = &window;
  m_lease = {};
  window.setContentBuilder([this](Renderer& renderer, float width, float height) { return build(renderer, width, height); });
  if (!window.open()) {
    m_window = nullptr;
    m_app.closeWindow(window);
    return;
  }
  window.activate(m_token);
}

void FileWindow::rebuild() {
  if (m_window != nullptr) {
    m_window->requestRebuild();
  }
}

const StoreJob* FileWindow::job() const {
  const auto& jobs = m_store.jobs();
  const auto found = std::ranges::find_if(jobs, [this](const StoreJob& job) {
    return m_job != 0 ? job.number == m_job : m_fromStore && job.number > m_before && job.app == m_file.store && job.kind == "install";
  });
  return found != jobs.end() ? &*found : nullptr;
}

void FileWindow::jobsMoved() {
  if (m_step != Step::Working) {
    return;
  }
  const StoreJob* now = job();
  if (now == nullptr) {
    return;
  }
  m_job = now->number;
  if (!now->ended()) {
    if (m_stoppable != stoppable()) {
      rebuild();
    }
    showProgress();
    return;
  }
  if (now->state == "failed") {
    failed(now->reason, now->message);
    return;
  }
  if (now->state == "cancelled") {
    m_step = Step::Choice;
    m_job = 0;
    rebuild();
    return;
  }
  m_step = Step::Done;
  m_id = now->app;
  rebuild();
  m_store.installed([this](std::optional<std::vector<StoreInstalled>> apps) {
    if (!apps.has_value()) {
      return;
    }
    const auto here = std::ranges::find(*apps, m_id, [](const StoreInstalled& app) { return app.app.id; });
    if (here != apps->end()) {
      m_launch = here->launch;
      if (!here->app.name.empty()) {
        m_file.name = here->app.name;
      }
      if (m_file.icon.empty()) {
        m_file.icon = here->app.icon;
      }
      rebuild();
    }
  });
}

bool FileWindow::stoppable() const {
  const StoreJob* now = job();
  return !isAndroid() || m_fromStore || now == nullptr || now->state != "running";
}

void FileWindow::failed(const std::string& reason, const std::string& words) {
  m_step = Step::Failed;
  m_reason = reason;
  m_said = words;
  m_job = 0;
  rebuild();
}

void FileWindow::install() {
  m_fromStore = false;
  m_job = 0;
  m_step = Step::Working;
  rebuild();
  // The button that was pressed names all of this.
  m_store.installFile(m_path, m_file, m_file.accept, [this](std::uint32_t job, const std::string& reason) {
    if (!reason.empty()) {
      failed(reason);
      return;
    }
    m_job = job;
    jobsMoved();
  });
}

void FileWindow::installFromStore() {
  m_fromStore = true;
  m_job = 0;
  m_before = m_store.jobs().empty() ? 0 : std::ranges::max(m_store.jobs(), {}, &StoreJob::number).number;
  m_step = Step::Working;
  rebuild();
  m_store.install(m_file.store, [this](const std::string& reason) { failed(reason); });
}

void FileWindow::openOnce() {
  if (m_opening || m_window == nullptr) {
    return;
  }
  m_opening = true;
  rebuild();
  m_store.openOnce(m_path, m_file, m_window->activationToken({}), [this](const std::string& reason) {
    m_opening = false;
    if (!reason.empty()) {
      failed(reason);
    } else if (m_window != nullptr) {
      m_app.closeWindow(*m_window);
    }
  });
}

void FileWindow::openApp() {
  const std::string launch = m_step == Step::Done ? m_launch : m_file.storeHere ? m_file.store : m_file.hereLaunch;
  if (m_window != nullptr && m_actions.launch(launch, *m_window)) {
    m_app.closeWindow(*m_window);
  }
}

void FileWindow::trash() {
  if (m_files == nullptr) {
    m_files = std::make_unique<FileOpsClient>(*m_app.bus());
  }
  m_files->trash({m_path}, [this](const std::string& /*job*/, const std::string& error) {
    if (!error.empty()) {
      kLog.warn("trash {}: {}", m_path, error);
      return;
    }
    if (m_step == Step::Done) {
      m_trashed = true;
      rebuild();
    } else if (m_window != nullptr) {
      m_app.closeWindow(*m_window);
    }
  });
}

std::unique_ptr<Label> FileWindow::text(std::string value, float size, int lines, bool quiet) const {
  return ui::label({.text = std::move(value), .fontSize = size * m_scale,
                    .color = colorSpecFromRole(quiet ? ColorRole::Label2 : ColorRole::Label1), .maxLines = lines,
                    .ellipsize = TextEllipsize::End});
}

std::unique_ptr<Node> FileWindow::button(const std::string& name, bool primary, std::function<void()> press) const {
  const float height = 36.0F * m_scale;
  // On a box of its own the plain button has to stand out from it.
  auto plain = Button::defaultPalette(ButtonVariant::Default);
  if (isResolvedLightTheme()) {
    plain.normal.bg = colorSpecFromRole(ColorRole::Card);
  }
  auto made = ui::button({.text = name, .fontSize = Tokens::typeBody.size * m_scale, .variant = primary ? ButtonVariant::Primary : ButtonVariant::Default,
                          .paddingH = Tokens::spaceP20 * m_scale, .radius = height / 2.0F, .onClick = std::move(press),
                          .configure = [](Button& b) { b.setTabStop(true); }});
  if (!primary) {
    made->setCustomPalette(plain);
  }
  made->setControlHeight(height); // a variant brings its own
  return made;
}

std::unique_ptr<Node> FileWindow::link(const std::string& name, std::function<void()> press, const char* key) const {
  auto look = Button::defaultPalette(ButtonVariant::Ghost);
  look.normal.label = look.hover.label = look.pressed.label = colorSpecFromRole(ColorRole::AccentText);
  look.hover.bg = look.pressed.bg = clearColorSpec();
  return ui::button({.text = name, .fontSize = Tokens::typeBody.size * m_scale, .controlHeight = Tokens::sizeControlS * m_scale,
                     .customPalette = look, .paddingH = 0.0F, .onClick = std::move(press),
                     .configure = [key](Button& b) {
                       b.setTabStop(true);
                       if (key != nullptr) {
                         b.inputArea()->setTabFocusKey(key); // keeps the focus when the page is built again
                       }
                     }});
}

std::unique_ptr<Flex> FileWindow::actions(std::vector<std::unique_ptr<Node>> buttons) const {
  auto row = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::spaceP8 * m_scale});
  for (auto& button : buttons) {
    row->addChild(std::move(button));
  }
  auto held = ui::column({.align = FlexAlign::Stretch});
  held->setPadding(Tokens::spaceP20 * m_scale, 0.0F, 0.0F, 0.0F);
  held->addChild(std::move(row));
  return held;
}

std::unique_ptr<Node> FileWindow::build(Renderer& renderer, float width, float height) {
  m_renderer = &renderer;
  m_scale = m_window->uiScale();
  m_bar = nullptr;
  m_what = m_howFar = nullptr;
  const float s = m_scale;
  auto page = ui::column({.align = FlexAlign::Stretch, .minWidth = width, .maxWidth = width});
  page->addChild(header());
  auto body = m_step == Step::Working ? working()
      : m_step == Step::Done          ? done()
      : m_step == Step::Failed        ? stopped()
                                      : choice();
  body->setPadding(Tokens::spaceP24 * s, kEdge * s, Tokens::spaceP24 * s, kEdge * s);
  page->addChild(std::move(body));
  page->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .height = std::max(1.0F, s)}));
  page->addChild(footer());
  page->layout(renderer);

  // The window is as high as what it says.
  const auto wanted = static_cast<std::uint32_t>(std::ceil(page->height() / s));
  if (wanted != m_height) {
    m_height = wanted;
    DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this] {
      if (m_window != nullptr) {
        m_window->requestSize(static_cast<std::uint32_t>(kWidth), m_height);
      }
    });
  }

  auto whole = ui::node({.width = width, .height = height});
  whole->addChild(std::move(page));
  auto buttons = m_window->buildWindowButtons();
  buttons->layout(renderer);
  const float inset = Tokens::spaceP12 * s;
  buttons->setPosition(Style::windowButtonsLeft() ? inset : width - buttons->width() - inset, inset);
  buttons->setZIndex(4);
  whole->addChild(std::move(buttons));
  return whole;
}

std::unique_ptr<Flex> FileWindow::header() {
  const float s = m_scale;
  // Known up front, so that a line that wraps counts with its real height.
  const float room = (kWidth - 2.0F * kEdge - kIcon - Tokens::spaceP20) * s;
  auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP20 * s});
  head->setPadding(Style::windowButtonsLeft() ? Tokens::spaceP48 * s : kEdge * s, kEdge * s, 0.0F, kEdge * s);
  head->addChild(StoreParts::picture(*m_renderer, m_file.icon, kIcon * s, isApp() ? "package" : "file"));
  auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
  const bool stops = m_step == Step::Choice && (m_unreadable || !isApp() || m_file.cut);
  std::string title = m_file.name;
  std::string summary = m_file.summary;
  std::string about;
  if (stops) {
    title = tr(m_unreadable ? "broken.title" : m_file.cut ? "cut.title" : m_file.kind + ".title");
    summary = fileName();
  } else {
    if (m_step == Step::Working) {
      summary = tr("installing");
    } else if (m_step == Step::Done) {
      summary = tr(m_launch.empty() ? "installed-plain" : "installed");
    }
    const auto add = [&about](const std::string& part) { about += (about.empty() || part.empty() ? "" : " · ") + part; };
    add(m_file.maker.empty() ? std::string() : named("by", m_file.maker));
    const std::string version = m_fromStore && m_step >= Step::Working ? m_file.storeVersion : shown(m_file.version);
    add(version.empty() ? std::string() : i18n::tr("store.file.version", "version", version));
    if (m_step != Step::Done && !(m_fromStore && m_step == Step::Working)) {
      add(isAndroid() ? tr("android.kind") : isDeb() ? "deb" : "AppImage");
      add(m_file.maker.empty() || m_file.maker.size() < 20 ? formatFileSize(m_file.size) : std::string());
    }
  }
  auto name = text(title, Tokens::typeLarge.size, 2);
  name->setFontWeight(FontWeight::SemiBold);
  name->setLineHeight(Tokens::typeLarge.line * s);
  name->setMaxWidth(room);
  if (title.size() > 24) {
    name->setFontSize(Tokens::typeTitle1.size * s);
    name->setLineHeight(Tokens::typeTitle1.line * s);
  }
  words->addChild(std::move(name));
  if (!summary.empty()) {
    auto line = text(summary, Tokens::typeTitle3.size, 2);
    line->setLineHeight(Tokens::typeTitle3.line * s);
    line->setMaxWidth(room);
    words->addChild(std::move(line));
  }
  if (!about.empty()) {
    words->addChild(text(about, Tokens::typeBody.size, 1, true));
  }
  head->addChild(std::move(words));
  return head;
}

std::vector<FileWindow::Fact> FileWindow::storeFacts() const {
  std::vector<Fact> facts{{.symbol = "refresh", .text = tr("fact.updates")}};
  if (!m_file.removes.empty()) {
    facts.push_back({.symbol = "check", .text = tr("fact.removes-nothing")});
  } else if (isDeb()) {
    facts.push_back({.symbol = "user", .text = tr("fact.only-you")});
  }
  if (m_file.storeHere) {
    facts.push_back({.symbol = "check", .text = tr("fact.here")});
  } else if (!m_file.storeVersion.empty() && !m_file.storeRelation.empty()) {
    facts.push_back({.symbol = m_file.storeRelation == "newer" ? "sparkles" : m_file.storeRelation == "same" ? "check" : "clock",
                     .text = i18n::tr("store.file.fact.store-" + m_file.storeRelation, "version", m_file.storeVersion)});
  }
  return facts;
}

std::vector<FileWindow::Fact> FileWindow::fileFacts(bool brief) const {
  std::vector<Fact> facts;
  const std::string version = shown(m_file.version);
  const auto warn = [&facts](std::string text) { facts.push_back({.symbol = "alert-triangle", .text = std::move(text), .warning = true}); };
  if (!m_file.signature.empty()) {
    warn(tr("android.signature-" + m_file.signature));
  }
  if (m_file.otherMaker) {
    warn(tr("android.other-maker"));
  }
  if (m_file.guarded) {
    warn(tr("android.guarded"));
  }
  // The name on top is the maker's to choose; apt goes by this one.
  if (isDeb() && !m_file.package.empty()) {
    if (!m_file.here.empty() && m_file.hereId.empty()) {
      warn(named("fact.package-replaces", m_file.package));
    } else {
      facts.push_back({.symbol = "package", .text = named("fact.package", m_file.package)});
    }
  }
  if (!m_file.renews.empty()) {
    facts.push_back({.symbol = "refresh", .text = named("fact.renews", joined(m_file.renews))});
  }
  if (!m_file.removes.empty()) {
    facts.push_back({.symbol = "trash", .text = named("fact.removes", joined(m_file.removes)), .warning = true});
  }
  if (!m_file.here.empty()) {
    const std::string here = shown(m_file.here);
    const std::string how = m_file.relation.empty() ? "newer" : m_file.relation;
    facts.push_back({.symbol = how == "same" ? "check" : how == "older" ? "alert-triangle" : "refresh",
                     .text = i18n::tr("store.file.fact.here-" + how, "version", here), .warning = how == "older"});
  }
  if (m_file.noApp) {
    facts.push_back({.symbol = "package", .text = tr(isAndroid() ? "android.no-app" : "fact.no-app")});
  }
  // In a narrow box the removal says more than the version.
  if (m_file.updates) {
    facts.push_back({.symbol = "refresh", .text = tr(brief ? "fact.updates" : "fact.maker-updates")});
  } else if ((!brief || m_file.removes.empty()) && m_file.here.empty()) {
    facts.push_back({.symbol = "clock", .text = version.empty() ? tr("fact.stays-plain")
                                                                 : i18n::tr(brief ? "store.file.fact.stays" : "store.file.fact.stays-until", "version", version)});
  }
  if (isDeb()) {
    facts.push_back({.symbol = "users", .text = tr(brief ? "fact.everyone" : "fact.everyone-here")});
    if (const long parts = static_cast<long>(m_file.adds.size()); parts > 0) {
      facts.push_back({.symbol = "box", .text = i18n::trp(brief ? "store.file.fact.brings" : "store.file.fact.brings-needed", parts,
                                                          "size", formatFileSize(m_file.download))});
    }
  } else if (isAndroid()) {
    facts.push_back({.symbol = "shield-check", .text = i18n::tr("store.source.box")});
  } else {
    facts.push_back({.symbol = "files", .text = tr(brief ? "fact.reach" : "fact.reach-all")});
  }
  return facts;
}

std::unique_ptr<Flex> FileWindow::choice() {
  if (m_unreadable) {
    return noWay(tr("broken.why"));
  }
  if (!isApp()) {
    return noWay(tr(m_file.kind + ".why"));
  }
  if (m_file.cut) {
    return noWay(tr("cut.why"));
  }
  if (!m_whole) {
    auto body = ui::column({.align = FlexAlign::Stretch, .minHeight = 176.0F * m_scale});
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * m_scale, .minHeight = Tokens::sizeRow * m_scale});
    row->addChild(ui::spinner({.color = colorSpecFromRole(ColorRole::Label2), .spinnerSize = Tokens::sizeSymbol * m_scale}));
    row->addChild(text(tr("looking"), Tokens::typeBody.size, 1, true));
    body->addChild(std::move(row));
    return body;
  }
  if (isAndroid() && !m_file.fits.empty()) {
    return noWay(tr("android." + m_file.fits));
  }
  if (!m_file.fits.empty()) {
    return noWay(m_file.fits == "distribution"
                     ? i18n::tr("store.file.other-system", "system", m_file.system.empty() ? tr("this-system") : m_file.system)
                     : tr("other-processor"));
  }
  if (!m_file.missing.empty()) {
    return noWay(i18n::tr("store.file.missing", "names", joined(m_file.missing), "system", m_file.system));
  }
  const bool both = !m_file.store.empty() && m_file.here.empty();
  return both ? twoWays() : oneWay();
}

std::unique_ptr<Flex> FileWindow::ways(Way first, Way second) const {
  const float s = m_scale;
  const float gap = Tokens::spaceP12 * s;
  const float width = std::floor((kWidth * s - 2.0F * kEdge * s - gap) / 2.0F);
  const float inner = width - 2.0F * Tokens::spaceP16 * s;
  const auto row = [&](const Fact* fact) {
    auto line = ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP8 * s, .minHeight = Tokens::typeBody.line * s});
    if (fact != nullptr) {
      const ColorSpec ink = colorSpecFromRole(fact->warning ? ColorRole::Warning : ColorRole::Label2);
      line->addChild(ui::glyph({.glyph = fact->symbol, .glyphSize = Tokens::sizeSymbol * s, .color = ink}));
      auto words = text(fact->text, Tokens::typeBody.size, 3, true);
      words->setLineHeight(Tokens::typeBody.line * s);
      words->setMaxWidth(inner - (Tokens::sizeSymbol + Tokens::spaceP8) * s);
      line->addChild(std::move(words));
    }
    line->layout(*m_renderer);
    return line;
  };
  std::array<std::unique_ptr<Flex>, 2> boxes;
  std::array<Way*, 2> both{&first, &second};
  for (std::size_t i = 0; i < boxes.size(); ++i) {
    Way& way = *both[i];
    boxes[i] = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s, .padding = Tokens::spaceP16 * s,
                           .fill = way.suggested ? colorSpecFromRole(ColorRole::Accent, 0.12F) : colorSpecFromRole(ColorRole::Fill1),
                           .radius = Style::scaledRadius(Tokens::radiusR16, s), .minWidth = width, .maxWidth = width});
    auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .minHeight = Tokens::sizeControlS * s});
    auto mark = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .width = Tokens::sizeControlS * s,
                         .height = Tokens::sizeControlS * s});
    mark->addChild(std::move(way.icon));
    head->addChild(std::move(mark));
    auto title = text(way.title, Tokens::typeTitle3.size);
    title->setFontWeight(FontWeight::SemiBold);
    head->addChild(std::move(title));
    boxes[i]->addChild(std::move(head));
  }
  for (std::size_t at = 0; at < std::max(first.facts.size(), second.facts.size()); ++at) {
    std::array<std::unique_ptr<Flex>, 2> pair;
    for (std::size_t i = 0; i < pair.size(); ++i) {
      pair[i] = row(at < both[i]->facts.size() ? &both[i]->facts[at] : nullptr);
    }
    const float height = std::max(pair[0]->height(), pair[1]->height());
    for (std::size_t i = 0; i < pair.size(); ++i) {
      pair[i]->setMinHeight(height);
      boxes[i]->addChild(std::move(pair[i]));
    }
  }
  auto sides = ui::row({.align = FlexAlign::Stretch, .gap = gap});
  for (std::size_t i = 0; i < boxes.size(); ++i) {
    auto held = ui::column({.align = FlexAlign::Stretch});
    held->setPadding(Tokens::spaceP8 * s, 0.0F, 0.0F, 0.0F);
    held->addChild(button(both[i]->button, both[i]->suggested, std::move(both[i]->press)));
    boxes[i]->addChild(std::move(held));
    sides->addChild(std::move(boxes[i]));
  }
  return sides;
}

std::unique_ptr<Flex> FileWindow::twoWays() {
  const float s = m_scale;
  auto body = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * s});
  body->addChild(ways(
      {.icon = StoreParts::ownIcon(*m_renderer, Tokens::sizeControlS * s), .title = tr("way.store"), .facts = storeFacts(),
       .button = m_file.storeHere ? i18n::tr("store.open") : tr("get"), .suggested = true,
       .press = [this] { m_file.storeHere ? openApp() : installFromStore(); }},
      {.icon = ui::glyph({.glyph = std::string("file"), .glyphSize = Tokens::sizeSymbolL * s, .color = colorSpecFromRole(ColorRole::Label2)}),
       .title = tr("way.file"), .facts = fileFacts(true),
       .button = tr(risky() ? "install-anyway" : m_file.removes.empty() ? "install-this" : "remove-and-install"), .press = [this] { install(); }}
  ));
  if (isImage()) {
    auto once = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center});
    once->addChild(link(tr(m_opening ? "opening" : "once-long"), [this] { openOnce(); }));
    body->addChild(std::move(once));
  }
  return body;
}

std::unique_ptr<Flex> FileWindow::oneWay() {
  const float s = m_scale;
  auto body = ui::column({.align = FlexAlign::Stretch});
  bool first = true;
  for (const Fact& fact : fileFacts(false)) {
    if (!std::exchange(first, false)) {
      auto rule = ui::column({.align = FlexAlign::Stretch});
      rule->setPadding(0.0F, 0.0F, 0.0F, (Tokens::sizeSymbol + Tokens::spaceP12) * s);
      rule->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .height = std::max(1.0F, s)}));
      body->addChild(std::move(rule));
    }
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s, .paddingV = Tokens::spaceP8 * s,
                        .minHeight = Tokens::sizeRow * s});
    const ColorSpec ink = colorSpecFromRole(fact.warning ? ColorRole::Warning : ColorRole::Label2);
    row->addChild(ui::glyph({.glyph = fact.symbol, .glyphSize = Tokens::sizeSymbol * s, .color = ink}));
    auto words = text(fact.text, Tokens::typeBody.size, 3);
    words->setLineHeight(Tokens::typeBody.line * s);
    if (fact.warning) {
      words->setColor(ink);
    }
    words->setFlexGrow(1.0F);
    words->setMaxWidth((kWidth - 2.0F * kEdge - Tokens::sizeSymbol - Tokens::spaceP12 - (fact.symbol == "box" ? kShowRoom : 0.0F)) * s);
    row->addChild(std::move(words));
    if (fact.symbol == "box") {
      row->addChild(link(tr(m_partsShown ? "hide" : "show"), [this] {
        m_partsShown = !m_partsShown;
        rebuild();
      }, "parts"));
    }
    body->addChild(std::move(row));
    if (fact.symbol == "box" && m_partsShown) {
      auto held = ui::column({.align = FlexAlign::Stretch});
      held->setPadding(0.0F, 0.0F, Tokens::spaceP12 * s, (Tokens::sizeSymbol + Tokens::spaceP12) * s);
      auto names = text(joined(m_file.adds), Tokens::typeFootnote.size, 6, true);
      names->setLineHeight(Tokens::typeFootnote.line * s);
      names->setMaxWidth((kWidth - 2.0F * kEdge - Tokens::sizeSymbol - Tokens::spaceP12) * s);
      held->addChild(std::move(names));
      body->addChild(std::move(held));
    }
  }
  std::vector<std::unique_ptr<Node>> buttons;
  const bool same = !m_file.here.empty() && m_file.relation == "same";
  if (same && !risky() && !m_file.hereLaunch.empty()) {
    buttons.push_back(button(tr("install-again"), false, [this] { install(); }));
    buttons.push_back(button(i18n::tr("store.open"), true, [this] { openApp(); }));
  } else {
    if (isImage()) {
      buttons.push_back(button(tr(m_opening ? "opening" : "once"), false, [this] { openOnce(); }));
    }
    if (risky()) {
      buttons.push_back(button(tr("trash"), false, [this] { trash(); }));
    }
    const std::string word = risky()                                             ? "install-anyway"
        : !m_file.removes.empty()                                                ? "remove-and-install"
        : same                                                                   ? "install-again"
        : !m_file.here.empty() && m_file.relation == "older"                     ? "go-back"
        : !m_file.here.empty()                                                   ? "update"
                                                                                 : "install";
    buttons.push_back(button(tr(word), !risky(), [this] { install(); }));
  }
  body->addChild(actions(std::move(buttons)));
  return body;
}

// The file can't be installed here: why, and what the person can do now.
std::unique_ptr<Flex> FileWindow::noWay(const std::string& why) {
  const float s = m_scale;
  auto body = ui::column({.align = FlexAlign::Stretch});
  const bool broken = m_unreadable || !isApp() || m_file.cut;
  if (!m_unreadable && m_file.cut && m_file.whole > 0) {
    const double part = static_cast<double>(m_file.size) / static_cast<double>(m_file.whole);
    body->addChild(ui::progressBar({.radius = Tokens::spaceP2 * s, .progress = static_cast<float>(std::min(part, 1.0)),
                                    .width = (kWidth - 2.0F * kEdge) * s, .height = Tokens::spaceP4 * s}));
    auto held = ui::column({.align = FlexAlign::Stretch});
    held->setPadding(Tokens::spaceP8 * s, 0.0F, Tokens::spaceP16 * s, 0.0F);
    held->addChild(text(i18n::tr("store.file.cut.arrived", "done", formatFileSize(m_file.size), "total", formatFileSize(m_file.whole)),
                        Tokens::typeBody.size, 1, true));
    body->addChild(std::move(held));
  }
  std::string words = why;
  const bool inStore = !broken && !m_file.store.empty();
  if (inStore) {
    words += " " + named("store-has", m_file.name);
  }
  auto lead = text(words, Tokens::typeTitle3.size, 6);
  lead->setLineHeight(Tokens::spaceP24 * s);
  lead->setMaxWidth((kWidth - 2.0F * kEdge) * s);
  body->addChild(std::move(lead));
  if (m_file.fits == "refused" && !m_file.why.empty()) {
    body->addChild(said(m_file.why));
  }
  std::vector<std::unique_ptr<Node>> buttons;
  const std::string page = !m_file.page.empty() ? m_file.page : m_file.homepage;
  // What stands in the way of an Android app can change here.
  const bool noRunner = m_file.fits == "runner";
  const bool forPhones = m_file.fits == "phone";
  const bool link = !noRunner && !forPhones && (page.starts_with("https://") || page.starts_with("http://"));
  std::error_code ignored;
  if (m_unreadable && !std::filesystem::exists(m_path, ignored)) {
    buttons.push_back(button(tr("close"), true, [this] { m_app.closeWindow(*m_window); }));
  } else {
    buttons.push_back(button(tr("trash"), !inStore && !link && !noRunner && !forPhones, [this] { trash(); }));
  }
  if (inStore) {
    buttons.push_back(button(m_file.storeHere ? i18n::tr("store.open") : tr("get"), true, [this] {
      m_file.storeHere ? openApp() : installFromStore();
    }));
  } else if (noRunner) {
    buttons.push_back(button(tr("android.look-again"), true, [this] {
      again();
      rebuild();
    }));
  } else if (forPhones) {
    buttons.push_back(button(tr("android.settings"), true, [this] { m_actions.settings("android"); }));
  } else if (link) {
    buttons.push_back(button(tr(m_file.page.empty() ? "website" : "download-page"), true, [this, page] {
      GError* error = nullptr;
      if (!app_launch::openUri(page, [this](const std::string& id) { return m_window->activationToken(id); }, &error)) {
        kLog.warn("open the page: {}", error != nullptr ? error->message : "?");
        g_clear_error(&error);
      }
    }));
  }
  body->addChild(actions(std::move(buttons)));
  return body;
}

// The installer's own words, under ours.
std::unique_ptr<Flex> FileWindow::said(const std::string& words) const {
  auto held = ui::column({.align = FlexAlign::Stretch});
  held->setPadding(Tokens::spaceP8 * m_scale, 0.0F, 0.0F, 0.0F);
  auto line = text(words, Tokens::typeBody.size, 4, true);
  line->setLineHeight(Tokens::typeBody.line * m_scale);
  line->setMaxWidth((kWidth - 2.0F * kEdge) * m_scale);
  held->addChild(std::move(line));
  return held;
}

std::unique_ptr<Flex> FileWindow::stopped() {
  const float s = m_scale;
  auto body = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s});
  const std::string about = m_fromStore ? store_words::failure(m_reason) : store_words::failure(m_reason, "file");
  auto title = text(tr("failed.title"), Tokens::typeTitle3.size);
  title->setFontWeight(FontWeight::SemiBold);
  title->setColor(colorSpecFromRole(ColorRole::DangerText));
  body->addChild(std::move(title));
  // droiduin puts a new version in the place of the old one, so nobody can say what an update that failed left.
  const bool asBefore = m_reason != "half" && (!isAndroid() || m_fromStore || m_file.here.empty());
  auto why = text(asBefore ? about + " " + tr("failed.as-before") : about, Tokens::typeBody.size, 5);
  why->setLineHeight(Tokens::typeTitle3.line * s);
  why->setMaxWidth((kWidth - 2.0F * kEdge) * s);
  body->addChild(std::move(why));
  if (m_reason == "android" && !m_said.empty()) {
    body->addChild(said(m_said));
  }
  std::vector<std::unique_ptr<Node>> buttons;
  buttons.push_back(button(i18n::tr("store.again"), true, [this] {
    again();
    rebuild();
  }));
  body->addChild(actions(std::move(buttons)));
  return body;
}

std::unique_ptr<Flex> FileWindow::working() {
  const float s = m_scale;
  auto body = ui::column({.align = FlexAlign::Stretch});
  m_stoppable = stoppable();
  if (isAndroid() && !m_fromStore) {
    // droiduin does not tell how far it is.
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s, .minHeight = Tokens::sizeRow * s});
    row->addChild(ui::spinner({.color = colorSpecFromRole(ColorRole::Label2), .spinnerSize = Tokens::sizeSymbol * s}));
    row->addChild(text(m_stoppable ? i18n::tr("store.waiting-turn") : tr("android.preparing"), Tokens::typeBody.size, 1, true));
    body->addChild(std::move(row));
    if (m_stoppable) {
      body->addChild(cancelButton());
    }
    return body;
  }
  body->addChild(ui::progressBar({.out = &m_bar, .radius = Tokens::spaceP2 * s, .width = (kWidth - 2.0F * kEdge) * s,
                                  .height = Tokens::spaceP4 * s}));
  auto row = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::SpaceBetween});
  row->setPadding(Tokens::spaceP8 * s, 0.0F, 0.0F, 0.0F);
  m_what = static_cast<Label*>(row->addChild(text({}, Tokens::typeBody.size, 1, true)));
  m_what->setFlexGrow(1.0F);
  m_howFar = static_cast<Label*>(row->addChild(text({}, Tokens::typeBody.size, 1, true)));
  body->addChild(std::move(row));
  body->addChild(cancelButton());
  showProgress();
  return body;
}

std::unique_ptr<Flex> FileWindow::cancelButton() {
  std::vector<std::unique_ptr<Node>> buttons;
  buttons.push_back(button(i18n::tr("store.cancel"), false, [this] {
    if (m_job != 0) {
      m_store.cancel(m_job);
    }
  }));
  return actions(std::move(buttons));
}

void FileWindow::showProgress() {
  if (m_bar == nullptr || m_window == nullptr) {
    return;
  }
  const StoreJob* now = job();
  const std::uint64_t done = now != nullptr ? now->bytesDone : 0;
  const std::uint64_t total = now != nullptr ? now->bytesTotal : 0;
  const bool runs = now != nullptr && now->state == "running";
  const bool deb = !m_fromStore && isDeb();
  // A package's own bytes are here; the first ones are of what it needs.
  const std::uint64_t download = m_fromStore ? total : deb && total > m_file.size ? total - m_file.size : 0;
  std::string what = i18n::tr("store.waiting-turn");
  std::string far;
  if (runs && total == 0) {
    what = deb ? i18n::tr("store.waiting-password") : tr("starting");
  } else if (runs && deb && done == 0 && download == 0) {
    what = tr("starting");
  } else if (runs && done < download) {
    what = tr(m_fromStore ? "downloading" : "downloading-parts");
    far = i18n::tr("store.done-of", "done", formatFileSize(done), "total", formatFileSize(download));
  } else if (runs) {
    what = i18n::tr("store.putting-in-place");
  }
  m_bar->setProgress(total == 0 ? 0.0F : static_cast<float>(static_cast<double>(done) / static_cast<double>(total)));
  m_what->setText(what);
  m_howFar->setText(far);
  m_window->invalidate();
}

std::unique_ptr<Flex> FileWindow::done() {
  auto body = ui::column({.align = FlexAlign::Stretch});
  auto row = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::spaceP8 * m_scale});
  if (m_trashed) {
    auto gone = text(tr("trashed"), Tokens::typeBody.size, 1, true);
    gone->setFlexGrow(1.0F);
    row->addChild(std::move(gone));
  } else {
    row->addChild(button(tr("trash-file"), false, [this] { trash(); }));
  }
  if (!m_launch.empty()) {
    row->addChild(button(i18n::tr("store.open"), true, [this] { openApp(); }));
  } else {
    row->addChild(button(tr("close"), true, [this] { m_app.closeWindow(*m_window); }));
  }
  body->addChild(std::move(row));
  return body;
}

std::unique_ptr<Flex> FileWindow::footer() {
  const float s = m_scale;
  auto foot = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .paddingH = kEdge * s, .minHeight = 44.0F * s});
  std::string symbol = "download";
  std::string words;
  if (m_step == Step::Working) {
    symbol = m_stoppable ? "restore" : "clock";
    words = tr(m_stoppable ? "foot.cancel" : "android.goes-on");
  } else if (m_step == Step::Done) {
    symbol = "apps";
    words = tr("foot.remove");
  } else if (!m_file.host.empty()) {
    words = m_opener.empty() ? i18n::tr("store.file.foot.from", "host", m_file.host)
                             : i18n::tr("store.file.foot.from-by", "host", m_file.host, "name", m_opener);
  } else {
    symbol = "file";
    words = m_opener.empty() ? fileName() : i18n::tr("store.file.foot.by", "file", fileName(), "name", m_opener);
  }
  foot->addChild(ui::glyph({.glyph = symbol, .glyphSize = Tokens::sizeSymbol * s, .color = colorSpecFromRole(ColorRole::Label2)}));
  auto line = text(words, Tokens::typeFootnote.size, 1, true);
  line->setFlexGrow(1.0F);
  foot->addChild(std::move(line));
  if (m_step == Step::Done) {
    foot->addChild(link(i18n::tr("store.yours.title"), [this] { m_actions.yours(); }));
  }
  return foot;
}
