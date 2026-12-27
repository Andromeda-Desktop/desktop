#include "shell/settings/settings_content_input.h"

#include "compositors/settings_writes.h"
#include "i18n/i18n.h"
#include "protocols/xdg_dirs.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/select.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace settings {

  namespace {

    using picture::rect;

    std::string text(std::string_view key) { return i18n::tr("settings.input." + std::string(key)); }

    std::vector<std::string> splitOptions(std::string_view options) {
      std::vector<std::string> tokens;
      for (std::size_t start = 0; start <= options.size();) {
        const std::size_t comma = options.find(',', start);
        std::string_view token = options.substr(start, comma - start);
        if (!token.empty()) {
          tokens.emplace_back(token);
        }
        if (comma == std::string_view::npos) {
          break;
        }
        start = comma + 1;
      }
      return tokens;
    }

    std::string joinOptions(const std::vector<std::string>& tokens) {
      std::string out;
      for (const std::string& token : tokens) {
        if (!out.empty()) {
          out += ',';
        }
        out += token;
      }
      return out;
    }

    // Replaces whichever token belongs to `group` (a "group:option" prefix) with `chosen`, or drops it when empty.
    std::string withGroupOption(std::string_view current, std::string_view group, std::string_view chosen) {
      std::vector<std::string> tokens = splitOptions(current);
      const std::string prefix = std::format("{}:", group);
      std::erase_if(tokens, [&](const std::string& t) { return t.starts_with(prefix); });
      if (!chosen.empty()) {
        tokens.emplace_back(chosen);
      }
      return joinOptions(tokens);
    }

    std::string groupOptionValue(std::string_view current, std::string_view group) {
      const std::string prefix = std::format("{}:", group);
      for (const std::string& token : splitOptions(current)) {
        if (token.starts_with(prefix)) {
          return token;
        }
      }
      return {};
    }

    double toDouble(std::string_view text, double fallback) {
      double value = fallback;
      std::from_chars(text.data(), text.data() + text.size(), value);
      return value;
    }

    std::unique_ptr<Node> makeSelect(
        std::vector<std::string> options, std::size_t selected, float scale, std::function<void(std::size_t)> onSelect
    ) {
      return ui::select({
          .options = std::move(options),
          .selectedIndex = selected,
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = Style::controlHeight * scale,
          .glyphSize = Style::fontSizeBody * scale,
          .width = metrics::kSelectWidth * scale,
          .height = Style::controlHeight * scale,
          .onSelectionChanged = [onSelect = std::move(onSelect)](std::size_t index, std::string_view) {
            onSelect(index);
          },
      });
    }

    // The page's settings as the shapes of its pieces: what a key holds and what a press writes.
    class Keys {
    public:
      explicit Keys(const SettingsInputContext& ctx) : m_ctx(ctx), m_scale(ctx.scale) {}

      [[nodiscard]] std::string value(std::string_view key) const { return m_ctx.input->value(key); }
      [[nodiscard]] bool on(std::string_view key) const { return value(key) == "true"; }
      [[nodiscard]] bool has(InputDeviceKind kind) const {
        return m_ctx.input->has(kind);
      }

      [[nodiscard]] std::unique_ptr<Node> toggle(std::string_view key) const {
        return m_ctx.factory->makeValueToggle(on(key), compositorSettingPath(key), "true", "false");
      }
      [[nodiscard]] std::unique_ptr<Node>
      choice(std::string_view key, std::vector<SelectOption> options, bool segmented = false) const {
        const SelectSetting setting{
            .options = std::move(options),
            .selectedValue = value(key),
            .allowEmptySelection = true,
            .segmented = segmented,
        };
        return m_ctx.factory->makeSelect(setting, compositorSettingPath(key));
      }
      [[nodiscard]] std::unique_ptr<Flex> amount(
          std::string_view key, std::string name, pieces::Amount range, std::string_view low, std::string_view high
      ) const {
        range.value = toDouble(value(key), range.value);
        // A value beyond the range from the config still stands at its place.
        range.min = std::min(range.min, range.value);
        range.max = std::max(range.max, range.value);
        range.name = std::move(name);
        range.low = pieces::amountWord(i18n::tr("settings.sliders." + std::string(low)), m_scale);
        range.high = pieces::amountWord(i18n::tr("settings.sliders." + std::string(high)), m_scale);
        range.commit = [set = m_ctx.set, key = std::string(key)](double v) {
          set(key, std::format("{:g}", std::round(v * 100.0) / 100.0));
        };
        return pieces::amount(std::move(range), m_scale);
      }

      void line(Flex& group, std::string title, std::unique_ptr<Node> control) const {
        group.addChild(pieces::line({}, std::move(title), std::move(control), m_scale));
      }
      void toggleLine(Flex& group, std::string_view title, std::string_view key) const {
        line(group, text(title), toggle(key));
      }
      void speed(Flex& group, std::string_view title, std::string_view key, pieces::Amount range) const {
        auto slider = amount(key, text(title), std::move(range), "slow", "fast");
        group.addChild(pieces::titled(text(title), std::move(slider), m_scale, pieces::Room::Tight));
      }
      void acceleration(Flex& group, std::string_view key) const {
        line(
            group, text("accel-profile"),
            choice(
                key,
                {{.value = "flat", .label = text("accel.flat")},
                 {.value = "adaptive", .label = text("accel.adaptive")}},
                true
            )
        );
      }

    private:
      const SettingsInputContext& m_ctx;
      float m_scale;
    };

    // A few names with their controls under one title, for settings that belong together.
    class Together {
    public:
      explicit Together(float scale) : m_scale(scale) {
        m_rows = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
      }

      void add(std::string title, std::unique_ptr<Node> control) {
        auto row = ui::row({
            .align = FlexAlign::Center,
            .gap = Tokens::spaceP8 * m_scale,
            .minHeight = Tokens::sizeControlS * m_scale,
            .fillWidth = true,
        });
        row->addChild(page_rows::title(std::move(title), m_scale));
        row->addChild(std::move(control));
        m_rows->addChild(std::move(row));
      }
      // The names as wide as each other, so their sliders start under one another.
      void addAmount(std::string title, std::unique_ptr<Flex> slider) {
        auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * m_scale, .fillWidth = true});
        auto name = ui::row({.align = FlexAlign::Center, .width = kAmountName * m_scale});
        name->addChild(page_rows::title(std::move(title), m_scale));
        row->addChild(std::move(name));
        slider->setFlexGrow(1.0F);
        row->addChild(std::move(slider));
        m_rows->addChild(std::move(row));
      }
      [[nodiscard]] std::unique_ptr<Flex> piece(std::string title, std::unique_ptr<Node> trailing = nullptr) {
        return pieces::titled(std::move(title), std::move(m_rows), m_scale, pieces::Room::Full, std::move(trailing));
      }

    private:
      static constexpr float kAmountName = 88.0F;
      float m_scale;
      std::unique_ptr<Flex> m_rows;
    };

    void addGroup(
        Flex& content, std::string title, std::unique_ptr<Flex> group, float scale,
        std::unique_ptr<Node> trailing = nullptr
    ) {
      content.addChild(pieces::heading(std::move(title), scale, std::move(trailing)));
      content.addChild(std::move(group));
    }

    // Icon themes with a cursors directory, in the XCursor search order (user dirs first, first name wins).
    std::vector<std::string> scanCursorThemes();

    // Each page build asked for the scan (a stat per icon theme); a short cache covers rebuilds while the page is open.
    const std::vector<std::string>& cursorThemes() {
      static std::vector<std::string> cached;
      static std::chrono::steady_clock::time_point scannedAt;
      const auto now = std::chrono::steady_clock::now();
      if (cached.empty() || now - scannedAt > std::chrono::seconds(30)) {
        cached = scanCursorThemes();
        scannedAt = now;
      }
      return cached;
    }

    std::vector<std::string> scanCursorThemes() {
      namespace fs = std::filesystem;
      std::vector<fs::path> roots;
      if (const std::string dataHome = xdg::dataHome(); !dataHome.empty()) {
        roots.emplace_back(fs::path(dataHome) / "icons");
      }
      if (const std::string home = xdg::home(); !home.empty()) {
        roots.emplace_back(fs::path(home) / ".icons");
      }
      for (const std::string& dir : xdg::dataDirs()) {
        roots.emplace_back(fs::path(dir) / "icons");
      }
      std::vector<std::string> themes;
      std::error_code ec;
      for (const fs::path& root : roots) {
        for (const fs::directory_entry& entry : fs::directory_iterator(root, ec)) {
          std::string name = entry.path().filename().string();
          if (fs::is_directory(entry.path() / "cursors", ec) && !std::ranges::contains(themes, name)) {
            themes.push_back(std::move(name));
          }
        }
      }
      std::ranges::sort(themes);
      return themes;
    }

    // The pointer on the desktop, `size` px high on a real screen.
    std::string pointerBody(double size) {
      const double drawn = std::min(6.0 + size * 0.34, 38.0) / 19.0;
      return std::format(
          R"svg(<g transform="translate({:.2f} {:.2f}) scale({:.3f})"><path d="M0 0V16L3.9 12.3L6.5 18.4L9.3 17.2L6.7 11.3H12Z" stroke="#1c1c1e" stroke-width="1.2" stroke-linejoin="round" {}/></g>)svg",
          40.0 - 6.0 * drawn, 25.0 - 9.2 * drawn, drawn, picture::fill(Color{1.0F, 1.0F, 1.0F, 1.0F})
      );
    }

    // A touchpad with the place or the fingers that make a right click.
    std::string rightClickBody(const std::string& method) {
      const std::string accent = picture::fill(ColorRole::Accent);
      const std::string pad = rect({10, 6, 60, 38}, 4.0F, picture::fill(ColorRole::Label1, 0.16F));
      if (method == "clickfinger") {
        return pad + rect({29, 17, 9, 14}, 4.5F, accent) + rect({42, 14, 9, 14}, 4.5F, accent);
      }
      const std::string split = picture::fill(ColorRole::Label1, 0.24F);
      return pad
          + rect({10, 31.5F, 60, 1}, 0.0F, split)
          + rect({39.5F, 32.5F, 1, 11.5F}, 0.0F, split)
          + rect({43, 35, 24, 6.5F}, 2.0F, accent);
    }

    std::string pointerSizeName(const std::string& size) {
      const auto named =
          std::ranges::contains(std::initializer_list<std::string_view>{"24", "32", "48", "64", "96"}, size);
      return named ? text("pointer.size-" + size) : std::format("{} px", size);
    }

    void addPointer(Flex& content, const SettingsInputContext& ctx, const Keys& keys) {
      const float scale = ctx.scale;
      const Miniature desktop{.renderer = ctx.renderer, .wallpaper = ctx.wallpaper};
      auto group = pieces::pairs(scale);

      constexpr std::string_view kSize = "input.cursor.size";
      std::vector<std::string> sizes = {"24", "32", "48", "64", "96"};
      const std::string size = keys.value(kSize);
      if (!size.empty() && !std::ranges::contains(sizes, size)) {
        sizes.insert(
            std::ranges::upper_bound(
                sizes, toDouble(size, 0.0), {}, [](const std::string& known) { return toDouble(known, 0.0); }
            ),
            size
        );
      }
      std::vector<pieces::PictureChoice> choices;
      for (const std::string& each : sizes) {
        choices.push_back({
            .value = each,
            .label = pointerSizeName(each),
            .selected = each == size,
            .draw = [desktop, each](float width) {
              return desktop.draw(width, [px = toDouble(each, 24.0)] { return pointerBody(px); });
            },
        });
      }
      group->addChild(
          pieces::titled(
              text("pointer.size"),
              pieces::pictures(
                  std::move(choices), scale,
                  [set = ctx.set](const std::string& value) { set("input.cursor.size", value); }
              ),
              scale
          )
      );

      Together hide(scale);
      hide.add(text("pointer.typing"), keys.toggle("input.cursor.hide_when_typing"));
      // 0 = never hide.
      hide.add(
          text("pointer.idle"),
          keys.choice(
              "input.cursor.hide_timeout_ms",
              {{.value = "0", .label = text("pointer.hide-never")},
               {.value = "3000", .label = "3 s"},
               {.value = "5000", .label = "5 s"},
               {.value = "10000", .label = "10 s"},
               {.value = "30000", .label = "30 s"},
               {.value = "60000", .label = "1 min"}}
          )
      );
      group->addChild(hide.piece(text("pointer.hide")));

      constexpr std::string_view kTheme = "input.cursor.theme";
      std::vector<SelectOption> themes;
      if (const std::string current = keys.value(kTheme);
          !current.empty() && !std::ranges::contains(cursorThemes(), current)) {
        themes.push_back({.value = current, .label = current});
      }
      for (const std::string& theme : cursorThemes()) {
        themes.push_back({.value = theme, .label = theme});
      }
      keys.line(*group, text("pointer.theme"), keys.choice(kTheme, std::move(themes)));
      keys.toggleLine(*group, "pointer.middle-click-paste", "input.middle_click_paste");
      keys.toggleLine(*group, "pointer.shake", "input.cursor.shake_to_find");
      addGroup(content, text("pointer"), std::move(group), scale);
    }

    void addMouse(Flex& content, const SettingsInputContext& ctx, const Keys& keys) {
      auto group = pieces::pairs(ctx.scale);
      keys.speed(*group, "speed", "input.mouse.sensitivity", {.value = 0.0, .min = -1.0, .max = 1.0, .step = 0.05});
      keys.toggleLine(*group, "touchpad.natural-scroll", "input.mouse.natural_scroll");
      keys.acceleration(*group, "input.mouse.accel_profile");
      keys.toggleLine(*group, "touchpad.left-handed", "input.mouse.left_handed");
      addGroup(content, text("mouse"), std::move(group), ctx.scale);
    }

    void addTouchpad(Flex& content, const SettingsInputContext& ctx, const Keys& keys) {
      const float scale = ctx.scale;
      auto group = pieces::pairs(scale);
      keys.speed(*group, "speed", "input.touchpad.sensitivity", {.value = 0.0, .min = -1.0, .max = 1.0, .step = 0.05});
      keys.speed(
          *group, "touchpad.scroll-speed", "input.touchpad.scroll_factor",
          {.value = 1.0, .min = 0.1, .max = 3.0, .step = 0.05}
      );

      constexpr std::string_view kClick = "input.touchpad.click_method";
      const Miniature pad{.renderer = ctx.renderer, .wallpaper = {}};
      std::vector<pieces::PictureChoice> clicks;
      for (const auto& [value, label] :
           {std::pair{"button_areas", "touchpad.click-method.button-areas"},
            std::pair{"clickfinger", "touchpad.click-method.clickfinger"}}) {
        clicks.push_back({
            .value = value,
            .label = text(label),
            .selected = keys.value(kClick) == value,
            .draw = [pad, method = std::string(value)](float width) {
              return pad.draw(width, [method] { return rightClickBody(method); });
            },
        });
      }
      group->addChild(
          pieces::titled(
              text("touchpad.click-method"),
              pieces::pictures(
                  std::move(clicks), scale,
                  [set = ctx.set](const std::string& value) { set("input.touchpad.click_method", value); }
              ),
              scale
          )
      );

      constexpr std::string_view kTap = "input.touchpad.tap";
      constexpr std::string_view kTapDrag = "input.touchpad.tap_and_drag";
      Together taps(scale);
      if (keys.on(kTap)) {
        taps.add(text("touchpad.tap-and-drag"), keys.toggle(kTapDrag));
        if (keys.value(kTapDrag) != "false") {
          taps.add(
              text("touchpad.drag-lock"),
              keys.choice(
                  "input.touchpad.drag_lock",
                  {{.value = "off", .label = text("touchpad.drag-lock.off")},
                   {.value = "timeout", .label = text("touchpad.drag-lock.timeout")},
                   {.value = "sticky", .label = text("touchpad.drag-lock.sticky")}}
              )
          );
        }
        taps.add(
            text("touchpad.tap-map"),
            keys.choice(
                "input.touchpad.tap_button_map",
                {{.value = "left_right_middle", .label = text("touchpad.tap-map.lrm")},
                 {.value = "left_middle_right", .label = text("touchpad.tap-map.lmr")}}
            )
        );
      }
      group->addChild(taps.piece(text("touchpad.tap"), keys.toggle(kTap)));

      keys.toggleLine(*group, "touchpad.natural-scroll", "input.touchpad.natural_scroll");
      keys.toggleLine(*group, "touchpad.disable-while-typing", "input.touchpad.disable_while_typing");
      keys.toggleLine(*group, "touchpad.disable-on-external-mouse", "input.touchpad.disable_on_external_mouse");
      keys.acceleration(*group, "input.touchpad.accel_profile");
      keys.toggleLine(*group, "touchpad.left-handed", "input.touchpad.left_handed");
      addGroup(content, text("touchpad"), std::move(group), scale, keys.toggle("input.touchpad.enabled"));
      content.addChild(pieces::note(text("touchpad.left-handed-subtitle"), scale));
    }

    void addTouchscreen(Flex& content, const SettingsInputContext& ctx, const Keys& keys) {
      if (!ctx.input->canTurnTouchOff()) {
        // Touch is the only way in: nothing to switch, and the note says what it takes.
        content.addChild(pieces::heading(text("touchscreen"), ctx.scale));
        content.addChild(pieces::note(text("touchscreen-stays-on"), ctx.scale));
        return;
      }
      content.addChild(pieces::heading(text("touchscreen"), ctx.scale, keys.toggle("input.touch.enabled")));
      content.addChild(
          pieces::note(i18n::tr("settings.schema.andromeda.input-touch-enabled.description"), ctx.scale)
      );
    }

    void addTablet(Flex& content, const SettingsInputContext& ctx, const Keys& keys) {
      auto group = pieces::pairs(ctx.scale);
      keys.toggleLine(*group, "tablet.enabled", "input.tablet.enabled");
      keys.toggleLine(*group, "touchpad.left-handed", "input.tablet.left_handed");
      addGroup(content, text("tablet"), std::move(group), ctx.scale);
    }

    std::unique_ptr<Flex> layoutsPiece(const SettingsInputContext& ctx, const std::vector<std::string>& sources) {
      const float scale = ctx.scale;
      Together layouts(scale);
      for (std::size_t i = 0; i < sources.size(); ++i) {
        const xkb::Layout* known = xkb::findLayout(*ctx.catalog, sources[i]);
        auto end = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
        if (sources.size() > 1) {
          if (i == 0) {
            end->addChild(page_rows::valueText(text("keyboard.default-source"), scale));
          }
          end->addChild(
              page_rows::iconButton("minus", text("keyboard.remove-source"), scale, [set = ctx.set, sources, i] {
                std::vector<std::string> rest = sources;
                rest.erase(rest.begin() + static_cast<std::ptrdiff_t>(i));
                set("input.keyboard.layout", joinOptions(rest));
                if (i == 0) {
                  set("input.keyboard.variant", "");
                }
              })
          );
        }
        layouts.add(known != nullptr ? known->description : sources[i], std::move(end));
      }

      std::vector<const xkb::Layout*> addable;
      for (const xkb::Layout& layout : ctx.catalog->layouts) {
        if (!std::ranges::contains(sources, layout.name)) {
          addable.push_back(&layout);
        }
      }
      std::ranges::sort(addable, {}, &xkb::Layout::description);
      std::vector<std::string> labels;
      std::vector<std::string> names;
      for (const xkb::Layout* layout : addable) {
        names.push_back(layout->name);
        labels.push_back(layout->description);
      }
      Select* picker = nullptr;
      auto add = ui::select({
          .out = &picker,
          .options = std::move(labels),
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = Style::controlHeight * scale,
          .glyphSize = Style::fontSizeBody * scale,
          .width = metrics::kSelectWidth * 0.8F * scale,
          .onSelectionChanged = [set = ctx.set, sources,
                                 names = std::move(names)](std::size_t index, std::string_view) {
            std::vector<std::string> next = sources;
            next.push_back(names[index]);
            set("input.keyboard.layout", joinOptions(next));
          },
      });
      // An add picker has no current value: with an item preselected, picking that item would add nothing.
      picker->clearSelection();
      picker->setPlaceholder(text("keyboard.add-source"));
      return layouts.piece(text("keyboard.layout"), std::move(add));
    }

    // What the Caps Lock and Compose keys do, from the two matching XKB option groups.
    void addSpecialKey(Flex& group, const SettingsInputContext& ctx, const Keys& keys, std::string_view id) {
      const xkb::OptionGroup* options = xkb::findOptionGroup(*ctx.catalog, id);
      if (options == nullptr || options->options.empty()) {
        return;
      }
      const std::string all = keys.value("input.keyboard.options");
      const std::string current = groupOptionValue(all, id);
      std::vector<std::string> labels = {text("keyboard.option-none")};
      std::vector<std::string> values = {""};
      std::size_t selected = 0;
      for (const xkb::OptionEntry& option : options->options) {
        if (option.name == current) {
          selected = values.size();
        }
        values.push_back(option.name);
        labels.push_back(option.description);
      }
      keys.line(
          group, text(id == "caps" ? "keyboard.caps-lock" : "keyboard.compose"),
          makeSelect(
              std::move(labels), selected, ctx.scale,
              [set = ctx.set, id = std::string(id), values = std::move(values), all](std::size_t index) {
                set("input.keyboard.options", withGroupOption(all, id, values[index]));
              }
          )
      );
    }

    void addKeyboard(Flex& content, const SettingsInputContext& ctx, const Keys& keys) {
      const float scale = ctx.scale;
      const std::vector<std::string> sources = splitOptions(keys.value("input.keyboard.layout"));
      auto group = pieces::pairs(scale);
      group->addChild(layoutsPiece(ctx, sources));

      // The ranges cover what people use (keys per second, ms); the config allows wider values.
      Together held(scale);
      held.addAmount(
          text("keyboard.repeat-rate"),
          keys.amount(
              "input.keyboard.repeat_rate", text("keyboard.repeat-rate"),
              {.value = 25.0, .min = 2.0, .max = 60.0, .step = 1.0}, "slow", "fast"
          )
      );
      held.addAmount(
          text("keyboard.repeat-delay"),
          keys.amount(
              "input.keyboard.repeat_delay", text("keyboard.repeat-delay"),
              {.value = 600.0, .min = 150.0, .max = 2000.0, .step = 50.0}, "short", "long"
          )
      );
      group->addChild(held.piece(text("keyboard.held")));

      if (sources.size() > 1) {
        keys.line(
            *group, text("keyboard.track-layout"),
            keys.choice(
                "input.keyboard.track_layout",
                {{.value = "global", .label = text("keyboard.track-layout.global")},
                 {.value = "window", .label = text("keyboard.track-layout.window")}},
                true
            )
        );
      } else if (
          const xkb::Layout* layout = sources.empty() ? nullptr : xkb::findLayout(*ctx.catalog, sources.front());
          layout != nullptr && !layout->variants.empty()
      ) {
        std::vector<std::string> labels = {text("keyboard.variant-default")};
        std::vector<std::string> names = {""};
        std::size_t selected = 0;
        const std::string current = keys.value("input.keyboard.variant");
        for (const xkb::LayoutVariant& variant : layout->variants) {
          if (variant.name == current) {
            selected = names.size();
          }
          names.push_back(variant.name);
          labels.push_back(variant.description);
        }
        keys.line(
            *group, text("keyboard.variant"),
            makeSelect(
                std::move(labels), selected, scale, [set = ctx.set, names = std::move(names)](std::size_t index) {
                  set("input.keyboard.variant", names[index]);
                }
            )
        );
      }
      addSpecialKey(*group, ctx, keys, "caps");
      addSpecialKey(*group, ctx, keys, "compose");
      keys.toggleLine(*group, "keyboard.numlock", "input.keyboard.numlock_toggle");
      keys.toggleLine(*group, "keyboard.mac-edit-shortcuts", "input.mac_edit_shortcuts");
      content.addChild(std::move(group));
      content.addChild(pieces::note(text("keyboard.mac-edit-shortcuts-subtitle"), scale));
    }

  } // namespace

  void addSettingsInput(Flex& content, const SettingsInputContext& ctx) {
    if (ctx.input == nullptr || !ctx.input->ready() || ctx.catalog == nullptr) {
      content.addChild(pieces::note(text("unavailable"), ctx.scale));
      return;
    }
    const Keys keys(ctx);
    if (!ctx.pointer) {
      addKeyboard(content, ctx, keys);
      return;
    }
    // One line, and the touchpad's settings below it fill the page.
    if (keys.has(InputDeviceKind::Touch)) {
      addTouchscreen(content, ctx, keys);
    }
    if (keys.has(InputDeviceKind::Mouse)) {
      addMouse(content, ctx, keys);
    }
    if (keys.has(InputDeviceKind::Touchpad)) {
      addTouchpad(content, ctx, keys);
    }
    addPointer(content, ctx, keys);
    if (keys.has(InputDeviceKind::Tablet)) {
      addTablet(content, ctx, keys);
    }
  }

} // namespace settings
