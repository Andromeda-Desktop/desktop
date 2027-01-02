#include "shell/desktop_layer/edit/desktop_tools.h"

#include "config/config_service.h"
#include "config/theme_settings.h"
#include "design_tokens.h"
#include "i18n/i18n.h"
#include "lockscreen/lock_wallpaper.h"
#include "lockscreen/lockscreen_settings.h"
#include "render/core/color.h"
#include "shell/desktop_layer/desktop_widgets_host.h"
#include "shell/editor/text_tools.h"
#include "shell/editor/widget_style.h"
#include "tokens/desktop_clock.h"
#include "ui/dialogs/color_picker_dialog.h"
#include "wallpaper/wallpaper_choices.h"
#include "wallpaper/wallpaper_paths.h"
#include "wallpaper/wallpaper_settings.h"
#include "wayland/wayland_connection.h"
#include "widgets/desktop_widget_layout.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <utility>

namespace {

  // Lighter digits are hard to see on a wallpaper.
  constexpr float kThinnestWeight = 100.0F;
  // The value of the tile that takes the lock screen's picture.
  constexpr std::string_view kLockPicture = "lock-screen";

  struct ClockSwitch {
    const char* key;
    const char* name;
    bool desktop_clock::Settings::* value;
  };
  constexpr std::array kToggles{
      ClockSwitch{"behind", "editor.clock.depth", &desktop_clock::Settings::behind},
      ClockSwitch{"date", "editor.clock.date", &desktop_clock::Settings::date},
      ClockSwitch{"stacked", "editor.clock.stacked", &desktop_clock::Settings::stacked},
  };

} // namespace

DesktopTools::DesktopTools(Host host)
    : m_host(std::move(host)), m_shelf([this] { m_host.refresh(); }) {}

DesktopTools::~DesktopTools() = default;

void DesktopTools::begin(std::optional<editor::Tab> tab) {
  m_tab = tab;
  const desktop_edit::Pictures shown = shownPictures();
  m_allDisplays = std::ranges::all_of(shown, [&](const auto& each) { return each.second == shown.front().second; });
  if (tab == editor::Tab::Pictures) {
    m_shelf.load(pictureFolder());
  }
}

std::optional<editor::Tab> DesktopTools::tabOf(const GridWidgetState& widget) {
  if (!desktop_clock::drawn(widget.type, widget.settings)) {
    return std::nullopt;
  }
  return widget.type == desktop_clock::kWordsType ? editor::Tab::Text : editor::Tab::Clock;
}

std::string_view DesktopTools::subjectType() const noexcept {
  return onText() ? desktop_clock::kWordsType : desktop_clock::kClockType;
}

const GridWidgetState* DesktopTools::subject(const std::string& screen) const {
  const auto& widgets = m_host.layout.widgets();
  const auto saved = [&](std::string_view id) -> const GridWidgetState* {
    const auto it = std::ranges::find(widgets, id, &GridWidgetState::id);
    return it != widgets.end() && tabOf(*it) == (onText() ? editor::Tab::Text : editor::Tab::Clock) ? &*it : nullptr;
  };
  if (const auto* resting = std::get_if<desktop_edit::Resting>(&m_host.state().mode);
      resting != nullptr && resting->selected) {
    if (const GridWidgetState* selected = saved(*resting->selected)) {
      return selected;
    }
  }
  const GridWidgetState* any = nullptr;
  for (const auto& placed : m_host.layout.shown()) {
    const GridWidgetState* found = placed.widget.enabled ? saved(placed.widget.id) : nullptr;
    if (found != nullptr && placed.screen == screen) {
      return found;
    }
    any = any == nullptr ? found : any;
  }
  return any;
}

// --- What the tools show ---------------------------------------------------------------------------------------------

editor::EditorTools DesktopTools::tools(const std::string& screen) {
  if (screen == m_host.screen()) {
    m_shelf.showColoursOf(pictureOf(screen));
  }
  const desktop_edit::State& state = m_host.state();
  editor::EditorTools tools{
      .side = editor::Side::Desktop,
      .canUndo = !state.undo.empty(),
      .canRedo = !state.redo.empty(),
      .tab = m_tab,
  };
  if (m_tab == editor::Tab::Pictures) {
    tools.pictures = pictureTools(screen);
  } else if (m_tab == editor::Tab::Looks) {
    tools.looks = lookTools(screen);
  } else if (m_tab == editor::Tab::Clock) {
    tools.clock = clockTools(screen);
  } else if (onText()) {
    tools.clock = textTools(screen);
  }
  return tools;
}

editor::PictureTools DesktopTools::pictureTools(const std::string& screen) const {
  editor::PictureTools tools;
  if (m_host.wayland.outputs().size() > 1) {
    tools.scope = i18n::tr(m_allDisplays ? "editor.pictures.all-displays" : "editor.pictures.this-display");
  }
  if (const std::string lock = lockPicture(); m_shelf.filter() == 0 && !lock.empty()) {
    tools.tiles.push_back({
        .kind = editor::PictureTile::Kind::OtherSide,
        .value = std::string(kLockPicture),
        .name = i18n::tr("editor.pictures.same-as-lock"),
        .image = lock,
    });
  }
  m_shelf.fill(tools, pictureOf(screen));
  return tools;
}

const editor::LookShelf& DesktopTools::looksOf(const std::string& screen) {
  const LockscreenConfig& lock = m_host.config->config().features.get<LockscreenConfig>();
  editor::LookScreen size;
  if (const WaylandOutput* output = desktop_widgets::findOutputByKey(m_host.wayland, screen); output != nullptr) {
    const float scale = std::max(m_host.uiScale(), 0.1F);
    size = {
        desktop_widgets::outputLogicalWidth(*output) / scale, desktop_widgets::outputLogicalHeight(*output) / scale
    };
  }
  editor::LookShelf& shelf = m_looks[screen];
  shelf.show({
      .side = editor::Side::Desktop,
      .kept = lock.looks,
      .before = lock.desktopLookBefore,
      .colours = m_shelf.colours(),
      .screen = size,
  });
  return shelf;
}

editor::ScreenLook DesktopTools::shownOn(const std::string& screen) const {
  std::vector<GridWidgetState> widgets;
  for (const auto& placed : m_host.layout.shown()) {
    if (placed.screen == screen) {
      widgets.push_back(placed.widget);
    }
  }
  return editor::desktopLook(pictureOf(screen), std::move(widgets));
}

editor::LookTools DesktopTools::lookTools(const std::string& screen) {
  editor::LookTools tools{.picture = pictureOf(screen)};
  if (const WaylandOutput* output = desktop_widgets::findOutputByKey(m_host.wayland, screen); output != nullptr) {
    tools.backdrop = m_host.widgets.pictureUnder(*output);
  }
  if (tools.picture.starts_with("color:")) {
    (void)tryParseHexColor(std::string_view(tools.picture).substr(6), tools.plain);
    tools.picture.clear();
  }
  const editor::PictureColours& inks = m_shelf.colours();
  const editor::LookShelf& shelf = looksOf(screen);
  shelf.fill(tools, m_host.gallery(), editor::accentInk(), inks[1], inks[2]);
  tools.picked = shelf.worn(shownOn(screen), pictureOf(screen));
  tools.keeps = true;
  tools.canKeep = tools.picked < 0
      || shelf.looks()[static_cast<std::size_t>(tools.picked)].kind == editor::LookShelf::Kind::Before;
  tools.chips = {{.glyph = "copy", .name = i18n::tr("editor.looks.same-as-lock")}};
  return tools;
}

editor::ClockTools DesktopTools::clockTools(const std::string& screen) const {
  const GridWidgetState* widget = subject(screen);
  const desktop_clock::Settings clock =
      widget != nullptr ? desktop_clock::settingsFrom(widget->settings) : desktop_clock::Settings{};
  const desktop_clock::Face& face = desktop_clock::faceById(clock.face);
  editor::ClockTools tools;
  for (const desktop_clock::Face& each : desktop_clock::faces()) {
    if (&each == &face) {
      tools.font = static_cast<int>(tools.fonts.size());
    }
    tools.fonts.push_back({
        .name = i18n::tr("desktop-widgets.style.faces." + std::string(each.id)),
        .sample = editor::sampleOf(each),
    });
  }
  const auto set = [&tools](editor::ClockSlider slider, float min, float max, float value) {
    tools.sliders[std::to_underlying(slider)] = {.min = min, .max = max, .value = std::clamp(value, min, max)};
  };
  if (face.weightMax > face.weightMin) {
    set(editor::ClockSlider::Weight, std::max(static_cast<float>(face.weightMin), kThinnestWeight),
        static_cast<float>(face.weightMax), static_cast<float>(clock.weight > 0 ? clock.weight : face.weight));
  }
  if (face.widthMax > face.widthMin) {
    set(editor::ClockSlider::Width, static_cast<float>(face.widthMin), static_cast<float>(face.widthMax),
        static_cast<float>(clock.width > 0 ? clock.width : face.width));
  }
  set(editor::ClockSlider::Size, Tokens::componentDesktopClockSizeMin, Tokens::componentDesktopClockSizeMax, clock.size);
  for (const ClockSwitch& toggle : kToggles) {
    tools.toggles.push_back({.name = i18n::tr(toggle.name), .on = clock.*toggle.value});
  }
  tools.note = depthNote(widget, clock);
  editor::fillInk(tools, clock, m_shelf.colours());
  return tools;
}

editor::ClockTools DesktopTools::textTools(const std::string& screen) const {
  const GridWidgetState* widget = subject(screen);
  const desktop_clock::Settings text =
      desktop_clock::settingsFrom(desktop_clock::kWordsType, widget != nullptr ? widget->settings : editor::newText());
  return editor::textTools(text, m_shelf.colours(), depthNote(widget, text));
}

std::string DesktopTools::depthNote(const GridWidgetState* widget, const desktop_clock::Settings& settings) const {
  const std::string_view note =
      widget != nullptr && settings.behind ? m_host.widgets.depthNote(widget->id) : std::string_view{};
  return note.empty() ? std::string{} : i18n::tr(note);
}

// --- Pictures --------------------------------------------------------------------------------------------------------

std::string DesktopTools::connector(const std::string& screen) const {
  const WaylandOutput* output = desktop_widgets::findOutputByKey(m_host.wayland, screen);
  return output != nullptr ? output->connectorName : std::string{};
}

std::string DesktopTools::pictureOf(const std::string& screen) const {
  return wallpaperChoices(*m_host.config).getWallpaperPath(connector(screen));
}

desktop_edit::Pictures DesktopTools::shownPictures() const {
  desktop_edit::Pictures pictures;
  if (m_host.config == nullptr) {
    return pictures;
  }
  for (const auto& output : m_host.wayland.outputs()) {
    if (!output.connectorName.empty()) {
      pictures.emplace_back(output.connectorName, wallpaperChoices(*m_host.config).getWallpaperPath(output.connectorName));
    }
  }
  return pictures;
}

std::string DesktopTools::pictureFolder() const {
  const ThemeMode configured = shellThemeMode(themeSettings(m_host.config->config()));
  return wallpaper::resolveGlobalWallpaperDirectory(
      wallpaperSettings(m_host.config->config()),
      wallpaper::effectiveThemeMode(configured, configured == ThemeMode::Light)
  );
}

std::string DesktopTools::lockPicture() const {
  const std::string& own = m_host.config->config().features.get<LockscreenConfig>().wallpaper;
  return own.starts_with("color:") || !lock_wallpaper::liveType(own).empty() ? std::string{} : own;
}

void DesktopTools::hang(const desktop_edit::Pictures& pictures) {
  if (m_host.config == nullptr || pictures.empty()) {
    return;
  }
  WallpaperChoices& choices = wallpaperChoices(*m_host.config);
  const WallpaperChoices::Batch batch(choices);
  const std::string& first = pictures.front().second;
  if (std::ranges::all_of(pictures, [&](const auto& each) { return each.second == first; })) {
    std::vector<std::string> all;
    for (const auto& [connector, picture] : pictures) {
      all.push_back(connector);
    }
    choices.applyWallpaperSelection(std::nullopt, first, choices.wallpaperFavorite(first), all);
    return;
  }
  for (const auto& [connector, picture] : pictures) {
    if (choices.getWallpaperPath(connector) != picture) {
      choices.applyWallpaperSelection(connector, picture, choices.wallpaperFavorite(picture), {});
    }
  }
}

desktop_edit::Pictures DesktopTools::picturesWith(const std::string& picture) const {
  desktop_edit::Pictures pictures = m_host.state().pictures;
  const std::string here = connector(m_host.screen());
  for (auto& [connector, shown] : pictures) {
    if (m_allDisplays || connector == here) {
      shown = picture;
    }
  }
  return pictures;
}

void DesktopTools::hangOn(const std::string& picture) {
  m_host.closePanels();
  m_host.dispatch(desktop_edit::Hang{picturesWith(picture)});
}

void DesktopTools::pickPicture(std::size_t index) {
  const editor::PictureTools shown = pictureTools(m_host.screen());
  if (index < shown.tiles.size()) {
    const std::string& value = shown.tiles[index].value;
    hangOn(value == kLockPicture ? lockPicture() : value);
  }
}

void DesktopTools::addPicture() {
  m_shelf.add(pictureFolder(), [this](const std::string& file) { hangOn(file); });
}

void DesktopTools::choosePictureFolder() {
  m_shelf.chooseFolder(pictureFolder(), [this](const std::filesystem::path& folder) {
    // Of the folders of the light and the dark look, the one in use.
    const auto& settings = wallpaperSettings(m_host.config->config());
    const ThemeMode mode = wallpaper::effectiveThemeMode(
        shellThemeMode(themeSettings(m_host.config->config())),
        shellThemeMode(themeSettings(m_host.config->config())) == ThemeMode::Light
    );
    const std::string& own = mode == ThemeMode::Light ? settings.directoryLight : settings.directoryDark;
    const char* key = own.empty() ? "directory" : mode == ThemeMode::Light ? "directory_light" : "directory_dark";
    (void)m_host.config->setOverride({"wallpaper", key}, folder.string());
    m_shelf.load(folder.string());
  });
}

void DesktopTools::filterPictures(std::size_t filter) {
  m_shelf.setFilter(filter);
  m_host.refresh();
}

void DesktopTools::switchPictureScope() {
  m_allDisplays = !m_allDisplays;
  m_host.refresh();
}

// --- The clock -------------------------------------------------------------------------------------------------------

void DesktopTools::dress(const std::function<void(Settings&)>& change, const std::string& run, bool joins) {
  const GridWidgetState* widget = subject(m_host.screen());
  if (widget == nullptr) {
    if (!m_host.add(subjectType())) {
      return;
    }
    widget = subject(m_host.screen());
    if (widget == nullptr) {
      return;
    }
  }
  m_host.closePanels();
  const std::string id = widget->id;
  Settings next = widget->settings;
  change(next);
  m_host.dispatch(desktop_edit::Dress{.id = id, .settings = std::move(next), .run = run, .joins = joins});
  m_fresh.clear();
}

void DesktopTools::pickLook(std::size_t index) {
  const std::string screen = m_host.screen();
  const editor::LookShelf& shelf = looksOf(screen);
  if (index >= shelf.looks().size() || m_host.layout.readOnly()) {
    return;
  }
  const editor::ScreenLook look = shelf.looks()[index].look;
  const std::string before = shelf.beforeWith(shownOn(screen), pictureOf(screen));
  if (look.holds == editor::ScreenLook::Holds::Clock) {
    dress([&](Settings& settings) { settings = editor::settingsOf(look.clock, std::move(settings)); });
  } else {
    std::vector<GridWidgetState> widgets = m_host.layout.widgets();
    for (const auto& placed : m_host.layout.shown()) {
      if (placed.screen == screen) {
        std::erase_if(widgets, [&](const GridWidgetState& widget) { return widget.id == placed.widget.id; });
      }
    }
    std::ranges::move(editor::widgetsOf(look, screen), std::back_inserter(widgets));
    const bool hangs = look.picture && lock_wallpaper::liveType(*look.picture).empty() && editor::pictureIsThere(*look.picture);
    m_host.closePanels();
    m_host.dispatch(desktop_edit::Wear{
        .widgets = std::move(widgets), .pictures = hangs ? picturesWith(*look.picture) : m_host.state().pictures
    });
  }
  if (before != m_host.config->config().features.get<LockscreenConfig>().desktopLookBefore) {
    (void)m_host.config->setOverride({"lockscreen", "desktop_look_before"}, before);
  }
  m_host.refresh();
}

void DesktopTools::keepLook() {
  std::vector<std::string> looks = m_host.config->config().features.get<LockscreenConfig>().looks;
  looks.push_back(editor::textOf(shownOn(m_host.screen())));
  (void)m_host.config->setOverride({"lockscreen", "looks"}, std::move(looks));
  m_host.refresh();
}

void DesktopTools::removeLook(std::size_t index) {
  const std::vector<editor::LookShelf::Shown>& shown = looksOf(m_host.screen()).looks();
  std::vector<std::string> looks = m_host.config->config().features.get<LockscreenConfig>().looks;
  if (index >= shown.size() || shown[index].kind != editor::LookShelf::Kind::Kept || shown[index].index >= looks.size()) {
    return;
  }
  looks.erase(looks.begin() + static_cast<std::ptrdiff_t>(shown[index].index));
  (void)m_host.config->setOverride({"lockscreen", "looks"}, std::move(looks));
  m_host.refresh();
}

void DesktopTools::pressLookChip(std::size_t index) {
  if (index != 0) {
    return;
  }
  const editor::ClockLook lock =
      editor::lookOf(m_host.config->config().features.get<LockscreenConfig>());
  dress([&](Settings& settings) { settings = editor::settingsOf(lock, std::move(settings)); });
  if (const std::string picture = lockPicture(); !picture.empty()) {
    hangOn(picture);
  }
}

void DesktopTools::pickFont(std::size_t index, bool) {
  if (onText()) {
    dress([&](Settings& settings) { editor::pickTextFont(settings, index); });
    return;
  }
  const std::span<const desktop_clock::Face> faces = desktop_clock::faces();
  if (index < faces.size()) {
    dress([&](Settings& settings) {
      settings = desktop_edit::withSetting("clock", std::move(settings), "face", std::string(faces[index].id));
    });
  }
}

void DesktopTools::setClockShape(float weight, float width) {
  dress([&](Settings& settings) { editor::setShape(subjectType(), settings, weight, width); }, "shape");
}

void DesktopTools::setClockSlider(editor::ClockSlider slider, float value) {
  dress(
      [&](Settings& settings) { editor::setSlider(settings, slider, value); },
      std::format("slider-{}", std::to_underlying(slider))
  );
}

void DesktopTools::pressClockToggle(std::size_t index) {
  if (index < kToggles.size()) {
    dress([&](Settings& settings) {
      settings.insert_or_assign(kToggles[index].key, !(desktop_clock::settingsFrom(settings).*kToggles[index].value));
    });
  }
}

void DesktopTools::pickMaterial(std::size_t index) {
  dress([&](Settings& settings) { editor::pickMaterial(settings, index); });
}

void DesktopTools::pickColour(std::size_t index) {
  if (index < m_shelf.colours().size()) {
    dress([&](Settings& settings) { editor::pickColour(settings, m_shelf.colours(), index); });
  }
}

void DesktopTools::chooseColour() {
  const GridWidgetState* widget = subject(m_host.screen());
  const std::string now = widget != nullptr ? desktop_clock::settingsFrom(widget->settings).colour : std::string{};
  ColorPickerDialogOptions options{
      .initialColor = editor::inkOf(now, editor::accentInk(), m_shelf.colours()[1]),
      .title = i18n::tr("editor.clock.any-colour"),
  };
  (void)ColorPickerDialog::open(
      std::move(options), [this, alive = std::weak_ptr<char>(m_alive)](std::optional<Color> colour) {
        if (alive.expired() || !colour.has_value()) {
          return;
        }
        dress([&](Settings& settings) { editor::setColour(settings, *colour); });
      }
  );
}

// --- The user's own text ------------------------------------------------------------------------------------------------

void DesktopTools::setWords(const std::string& words) {
  const std::string kept = desktop_clock::wordText(words);
  if (subject(m_host.screen()) == nullptr) {
    // What is typed first makes the text.
    if (kept.empty()) {
      if (!words.empty()) {
        m_host.refresh();
      }
      return;
    }
    if (!makeText()) {
      return;
    }
  }
  const GridWidgetState* text = subject(m_host.screen());
  dress(
      [&](Settings& settings) { settings.insert_or_assign("text", kept); }, "words",
      text != nullptr && text->id == m_fresh
  );
}

void DesktopTools::addText() {
  if (makeText()) {
    m_host.typeWords();
  }
}

bool DesktopTools::makeText() {
  if (!m_host.add(desktop_clock::kWordsType)) {
    return false;
  }
  const GridWidgetState* made = subject(m_host.screen());
  m_fresh = made != nullptr ? made->id : std::string{};
  return true;
}

// --- The rest --------------------------------------------------------------------------------------------------------

void DesktopTools::showSide(editor::Side side) {
  if (side == editor::Side::LockScreen) {
    m_host.showLockScreen(m_tab);
    // This side stays as it is under the other one, and alone where there is no other.
    m_host.refresh();
  }
}

void DesktopTools::undoStep() { m_host.dispatch(desktop_edit::Undo{}); }

void DesktopTools::redoStep() { m_host.dispatch(desktop_edit::Redo{}); }

void DesktopTools::finishEditing() { m_host.done(); }

void DesktopTools::showTab(std::optional<editor::Tab> tab) {
  m_tab = tab;
  if (tab == editor::Tab::Pictures) {
    m_shelf.load(pictureFolder());
  }
  m_host.tabShown(tab);
}

void DesktopTools::settled() { m_host.dispatch(desktop_edit::Settled{}); }
