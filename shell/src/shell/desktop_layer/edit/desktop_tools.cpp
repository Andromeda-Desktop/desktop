#include "shell/desktop_layer/edit/desktop_tools.h"

#include "config/config_service.h"
#include "config/theme_settings.h"
#include "design_tokens.h"
#include "i18n/i18n.h"
#include "lockscreen/lock_wallpaper.h"
#include "lockscreen/lockscreen_settings.h"
#include "render/core/color.h"
#include "shell/desktop_layer/desktop_widgets_host.h"
#include "shell/desktop_layer/edit/widget_style.h"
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

  constexpr std::array<const char*, 3> kMaterials{"glass", "tint", "solid"};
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

  Color accentInk() { return rgbaHex(Tokens::schemeDark.accentText); }

  double sizeOf(std::string_view type, const desktop_clock::SettingsMap& settings) {
    return static_cast<double>(desktop_clock::settingsFrom(type, settings).size);
  }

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

// The ready-made ones, then those the user kept, here or on the lock screen.
std::vector<editor::ClockLook> DesktopTools::shownLooks() const {
  std::vector<editor::ClockLook> shown;
  for (const editor::Look& look : editor::looks()) {
    shown.push_back(editor::lookFor(look, m_shelf.colours()));
  }
  for (const std::string& text : m_host.config->config().features.get<LockscreenConfig>().looks) {
    if (std::optional<editor::ClockLook> kept = editor::keptLook(text)) {
      shown.push_back(std::move(*kept));
    }
  }
  return shown;
}

editor::LookTools DesktopTools::lookTools(const std::string& screen) const {
  editor::LookTools tools{.picture = pictureOf(screen)};
  if (tools.picture.starts_with("color:")) {
    (void)tryParseHexColor(std::string_view(tools.picture).substr(6), tools.plain);
    tools.picture.clear();
  }
  const editor::PictureColours& inks = m_shelf.colours();
  const GridWidgetState* clock = subject(screen);
  const Settings now = clock != nullptr ? clock->settings : Settings{};
  const std::vector<editor::ClockLook> shown = shownLooks();
  const std::span<const editor::Look> ready = editor::looks();
  for (std::size_t i = 0; i < shown.size(); ++i) {
    std::string name = i < ready.size()
        ? i18n::tr("editor.looks." + std::string(ready[i].name))
        : i18n::tr("editor.looks.yours", "number", std::to_string(i - ready.size() + 1));
    tools.tiles.push_back(editor::lookTile(std::move(name), shown[i], accentInk(), inks[1], inks[2]));
    if (clock != nullptr
        && desktop_clock::settingsFrom(editor::settingsOf(shown[i], now)) == desktop_clock::settingsFrom(now)) {
      tools.picked = static_cast<int>(i);
    }
  }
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
  set(editor::ClockSlider::Weight, std::max(static_cast<float>(face.weightMin), kThinnestWeight),
      static_cast<float>(face.weightMax), static_cast<float>(clock.weight > 0 ? clock.weight : face.weight));
  if (face.widthMax > face.widthMin) {
    set(editor::ClockSlider::Width, static_cast<float>(face.widthMin), static_cast<float>(face.widthMax),
        static_cast<float>(clock.width > 0 ? clock.width : face.width));
  }
  set(editor::ClockSlider::Size, Tokens::componentDesktopClockSizeMin, Tokens::componentDesktopClockSizeMax, clock.size);
  for (const ClockSwitch& toggle : kToggles) {
    tools.toggles.push_back({.name = i18n::tr(toggle.name), .on = clock.*toggle.value});
  }
  fillInk(tools, widget, clock);
  return tools;
}

std::vector<const desktop_clock::Face*> DesktopTools::textFonts(std::string_view text) {
  std::vector<const desktop_clock::Face*> fonts;
  for (const desktop_clock::Face& face : desktop_clock::wordFaces()) {
    if (desktop_clock::writes(face, text)) {
      fonts.push_back(&face);
    }
  }
  return fonts;
}

editor::ClockTools DesktopTools::textTools(const std::string& screen) const {
  const GridWidgetState* widget = subject(screen);
  const desktop_clock::Settings text = desktop_clock::settingsFrom(
      desktop_clock::kWordsType, widget != nullptr ? widget->settings : Settings{{"face", std::string("brush")}}
  );
  const desktop_clock::Face& face = desktop_clock::faceOf(text);
  editor::ClockTools tools{.words = text.text};
  for (const desktop_clock::Face* each : textFonts(text.text)) {
    if (each == &face) {
      tools.font = static_cast<int>(tools.fonts.size());
    }
    tools.fonts.push_back({
        .name = i18n::tr("editor.text.fonts." + std::string(each->id)),
        .sample = editor::sampleOf(*each, text.text),
    });
  }
  const auto set = [&tools](editor::ClockSlider slider, float min, float max, float value) {
    tools.sliders[std::to_underlying(slider)] = {.min = min, .max = max, .value = std::clamp(value, min, max)};
  };
  if (face.weightMax > face.weightMin) {
    set(editor::ClockSlider::Weight, static_cast<float>(face.weightMin), static_cast<float>(face.weightMax),
        static_cast<float>(text.weight > 0 ? text.weight : face.weight));
  }
  if (face.widthMax > face.widthMin) {
    set(editor::ClockSlider::Width, static_cast<float>(face.widthMin), static_cast<float>(face.widthMax),
        static_cast<float>(text.width > 0 ? text.width : face.width));
  }
  set(editor::ClockSlider::Size, Tokens::componentDesktopClockWordsMin, Tokens::componentDesktopClockSizeMax, text.size);
  // The line over Devanagari letters joins them; space between them would break it.
  if (!desktop_clock::hasDevanagari(text.text)) {
    set(editor::ClockSlider::Spacing, static_cast<float>(desktop_clock::kSpacingMin),
        static_cast<float>(desktop_clock::kSpacingMax), static_cast<float>(text.spacing));
  }
  set(editor::ClockSlider::Tilt, -static_cast<float>(desktop_clock::kTiltMax), static_cast<float>(desktop_clock::kTiltMax),
      static_cast<float>(text.tilt));
  tools.toggles.push_back({.name = i18n::tr(kToggles.front().name), .on = text.behind});
  fillInk(tools, widget, text);
  return tools;
}

void DesktopTools::fillInk(
    editor::ClockTools& tools, const GridWidgetState* widget, const desktop_clock::Settings& clock
) const {
  if (clock.material == desktop_clock::Material::Glass) {
    tools.sliders[std::to_underlying(editor::ClockSlider::Frost)] = {
        .min = 0.0F, .max = 100.0F, .value = static_cast<float>(clock.frost)
    };
  }
  if (widget != nullptr && clock.behind) {
    if (const std::string_view note = m_host.widgets.depthNote(widget->id); !note.empty()) {
      tools.note = i18n::tr(note);
    }
  }
  for (const char* material : kMaterials) {
    tools.materials.push_back(i18n::tr(std::string("editor.clock.") + material));
  }
  tools.material = clock.material == desktop_clock::Material::Solid ? 2
      : clock.material == desktop_clock::Material::Tint             ? 1
                                                                    : 0;
  const editor::PictureColours& inks = m_shelf.colours();
  for (std::size_t i = 0; i < inks.size(); ++i) {
    tools.colours.push_back({
        .name = i == 0 ? i18n::tr("editor.clock.white")
                       : i18n::tr("editor.clock.picture-colour", "number", std::to_string(i)),
        .from = inks[i],
        .to = inks[i],
    });
    if (i == 0 ? clock.colour.empty() : editor::colourText(inks[i]) == clock.colour) {
      tools.colour = static_cast<int>(i);
    }
  }
  if (tools.colour < 0) {
    const Color ink = editor::inkOf(clock.colour, accentInk(), inks[1]);
    tools.colour = static_cast<int>(tools.colours.size());
    tools.colours.push_back({.name = i18n::tr("editor.clock.own-colour"), .from = ink, .to = ink});
  }
  tools.anyColour = true;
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

void DesktopTools::hangOn(const std::string& picture) {
  desktop_edit::Pictures pictures = m_host.state().pictures;
  const std::string here = connector(m_host.screen());
  for (auto& [connector, shown] : pictures) {
    if (m_allDisplays || connector == here) {
      shown = picture;
    }
  }
  m_host.closePanels();
  m_host.dispatch(desktop_edit::Hang{std::move(pictures)});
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
  const std::string type = widget->type;
  const Settings before = widget->settings;
  Settings next = before;
  change(next);
  const auto sized = [&next](double size) {
    Settings tried = next;
    tried.insert_or_assign("size", size);
    return tried;
  };
  const auto hasRoom = [&](const Settings& tried) { return m_host.layout.previewSettings(id, tried).has_value(); };
  if (!hasRoom(next)) {
    // As near to the wanted size as there is room, down to the smallest.
    const double least = onText() ? Tokens::componentDesktopClockWordsMin : Tokens::componentDesktopClockSizeMin;
    const double from = hasRoom(sized(sizeOf(type, before))) ? sizeOf(type, before) : least;
    if (!hasRoom(sized(from))) {
      m_host.announce(i18n::tr(
          "desktop-widgets.edit.no-room", "name", i18n::tr(onText() ? "editor.tabs.text" : "editor.tabs.clock")
      ));
      m_host.refresh();
      return;
    }
    next = sized(desktop_edit::nearestWithRoom(from, sizeOf(type, next), 4.0, [&](double size) { return hasRoom(sized(size)); }));
  }
  m_host.dispatch(desktop_edit::Dress{.id = id, .settings = std::move(next), .run = run, .joins = joins});
  m_fresh.clear();
}

void DesktopTools::pickLook(std::size_t index) {
  const std::vector<editor::ClockLook> shown = shownLooks();
  if (index < shown.size()) {
    dress([&](Settings& settings) { settings = editor::settingsOf(shown[index], std::move(settings)); });
  }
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
    const GridWidgetState* widget = subject(m_host.screen());
    const std::string text =
        widget != nullptr ? desktop_clock::settingsFrom(widget->type, widget->settings).text : std::string{};
    if (const auto fonts = textFonts(text); index < fonts.size()) {
      dress([&](Settings& settings) {
        settings = desktop_edit::withSetting(
            desktop_clock::kWordsType, std::move(settings), "face", std::string(fonts[index]->id)
        );
      });
    }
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
  dress(
      [&](Settings& settings) {
        settings.insert_or_assign("weight", std::int64_t{std::lround(weight)});
        const desktop_clock::Face& face = desktop_clock::faceOf(desktop_clock::settingsFrom(subjectType(), settings));
        if (face.widthMax > face.widthMin) {
          settings.insert_or_assign("width", std::int64_t{std::lround(width)});
        }
      },
      "shape"
  );
}

void DesktopTools::setClockSlider(editor::ClockSlider slider, float value) {
  dress(
      [&](Settings& settings) {
        switch (slider) {
        case editor::ClockSlider::Weight:
          settings.insert_or_assign("weight", std::int64_t{std::lround(value)});
          break;
        case editor::ClockSlider::Width:
          settings.insert_or_assign("width", std::int64_t{std::lround(value)});
          break;
        case editor::ClockSlider::Size:
          settings.insert_or_assign("size", static_cast<double>(std::round(value)));
          break;
        case editor::ClockSlider::Frost:
          settings.insert_or_assign("frost", std::int64_t{std::lround(value)});
          break;
        case editor::ClockSlider::Spacing:
          settings.insert_or_assign("spacing", std::int64_t{std::lround(value)});
          break;
        case editor::ClockSlider::Tilt:
          settings.insert_or_assign("tilt", std::int64_t{std::lround(value)});
          break;
        case editor::ClockSlider::Round:
        case editor::ClockSlider::Slant:
          break;
        }
      },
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
  if (index < kMaterials.size()) {
    dress([&](Settings& settings) { settings.insert_or_assign("material", std::string(kMaterials[index])); });
  }
}

void DesktopTools::pickColour(std::size_t index) {
  const editor::PictureColours& inks = m_shelf.colours();
  if (index >= inks.size()) {
    return;
  }
  dress([&](Settings& settings) {
    if (index == 0) {
      settings.erase("colour");
      return;
    }
    settings.insert_or_assign("colour", editor::colourText(inks[index]));
    // Glass has the colours of the picture behind it; a colour of its own shows as a tint.
    if (desktop_clock::settingsFrom(settings).material == desktop_clock::Material::Glass) {
      settings.insert_or_assign("material", std::string("tint"));
    }
  });
}

void DesktopTools::chooseColour() {
  const GridWidgetState* widget = subject(m_host.screen());
  const std::string now = widget != nullptr ? desktop_clock::settingsFrom(widget->settings).colour : std::string{};
  ColorPickerDialogOptions options{
      .initialColor = editor::inkOf(now, accentInk(), m_shelf.colours()[1]),
      .title = i18n::tr("editor.clock.any-colour"),
  };
  (void)ColorPickerDialog::open(
      std::move(options), [this, alive = std::weak_ptr<char>(m_alive)](std::optional<Color> colour) {
        if (alive.expired() || !colour.has_value()) {
          return;
        }
        dress([&](Settings& settings) {
          settings.insert_or_assign("colour", editor::colourText(*colour));
          if (desktop_clock::settingsFrom(settings).material == desktop_clock::Material::Glass) {
            settings.insert_or_assign("material", std::string("tint"));
          }
        });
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
