#include "shell/settings/settings_content_input.h"

#include "compositors/settings_writes.h"
#include "i18n/i18n.h"
#include "protocols/xdg_dirs.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/input.h"
#include "ui/controls/reorder_controller.h"
#include "ui/controls/flex.h"
#include "ui/controls/select.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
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
      explicit Keys(const SettingsInputContext& ctx) : m_ctx(ctx), m_scale(ctx.scale), m_rows(*ctx.factory, {}) {}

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
      // A slider in its row, with what its two ends mean.
      void amount(
          Flex& card, std::string_view key, std::string name, pieces::Amount range, std::string_view low,
          std::string_view high
      ) const {
        range.value = toDouble(value(key), range.value);
        // A value beyond the range from the config still stands at its place.
        range.min = std::min(range.min, range.value);
        range.max = std::max(range.max, range.value);
        range.name = name;
        range.low = pieces::amountWord(i18n::tr("settings.sliders." + std::string(low)), m_scale);
        range.high = pieces::amountWord(i18n::tr("settings.sliders." + std::string(high)), m_scale);
        range.commit = [set = m_ctx.set, key = std::string(key)](double v) {
          set(key, std::format("{:g}", std::round(v * 100.0) / 100.0));
        };
        card.addChild(m_rows.sliderRow(std::move(name), std::move(range)));
      }

      void line(Flex& card, std::string title, std::unique_ptr<Node> control, std::string subtitle = {}) const {
        card.addChild(group::row(std::move(title), std::move(control), m_scale, std::move(subtitle)));
      }
      void toggleLine(Flex& card, std::string_view title, std::string_view key) const {
        line(card, text(title), toggle(key));
      }
      void speed(Flex& card, std::string_view title, std::string_view key, pieces::Amount range) const {
        amount(card, key, text(title), std::move(range), "slow", "fast");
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
      RowPieces m_rows;
    };

    void addCard(
        Flex& content, std::string title, std::unique_ptr<Flex> card, float scale,
        std::unique_ptr<Node> trailing = nullptr
    ) {
      content.addChild(pieces::heading(std::move(title), scale, std::move(trailing)));
      if (group::hasRows(*card)) {
        group::rule(*card, scale);
        content.addChild(std::move(card));
      }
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
      content.addChild(
          pieces::titled(
              text("pointer.size"),
              pieces::pictures(
                  std::move(choices), scale,
                  [set = ctx.set](const std::string& value) { set("input.cursor.size", value); }
              ),
              scale
          )
      );

      auto card = group::card(scale);
      keys.toggleLine(*card, "pointer.hide-while-typing", "input.cursor.hide_when_typing");
      // 0 = never hide.
      keys.line(
          *card, text("pointer.hide-after"),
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

      constexpr std::string_view kTheme = "input.cursor.theme";
      std::vector<SelectOption> themes;
      if (const std::string current = keys.value(kTheme);
          !current.empty() && !std::ranges::contains(cursorThemes(), current)) {
        themes.push_back({.value = current, .label = current});
      }
      for (const std::string& theme : cursorThemes()) {
        themes.push_back({.value = theme, .label = theme});
      }
      keys.line(*card, text("pointer.theme"), keys.choice(kTheme, std::move(themes)));
      keys.toggleLine(*card, "pointer.middle-click-paste", "input.middle_click_paste");
      keys.toggleLine(*card, "pointer.shake", "input.cursor.shake_to_find");
      addCard(content, text("pointer"), std::move(card), scale);
    }

    void addMouse(Flex& content, const SettingsInputContext& ctx, const Keys& keys) {
      auto card = group::card(ctx.scale);
      keys.toggleLine(*card, "touchpad.natural-scroll", "input.mouse.natural_scroll");
      keys.speed(*card, "speed", "input.mouse.sensitivity", {.value = 0.0, .min = -1.0, .max = 1.0, .step = 0.05});
      keys.acceleration(*card, "input.mouse.accel_profile");
      keys.toggleLine(*card, "touchpad.left-handed", "input.mouse.left_handed");
      addCard(content, text("mouse"), std::move(card), ctx.scale);
    }

    void addTouchpad(Flex& content, const SettingsInputContext& ctx, const Keys& keys) {
      const float scale = ctx.scale;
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
      auto how = pieces::titled(
              text("touchpad.click-method"),
              pieces::pictures(
                  std::move(clicks), scale,
                  [set = ctx.set](const std::string& value) { set("input.touchpad.click_method", value); }
              ),
              scale
          );

      constexpr std::string_view kTap = "input.touchpad.tap";
      constexpr std::string_view kTapDrag = "input.touchpad.tap_and_drag";
      auto card = group::card(scale);
      keys.toggleLine(*card, "touchpad.natural-scroll", "input.touchpad.natural_scroll");
      keys.toggleLine(*card, "touchpad.tap", kTap);
      if (keys.on(kTap)) {
        keys.toggleLine(*card, "touchpad.tap-and-drag", kTapDrag);
        if (keys.value(kTapDrag) != "false") {
          keys.line(
              *card, text("touchpad.drag-lock"),
              keys.choice(
                  "input.touchpad.drag_lock",
                  {{.value = "off", .label = text("touchpad.drag-lock.off")},
                   {.value = "timeout", .label = text("touchpad.drag-lock.timeout")},
                   {.value = "sticky", .label = text("touchpad.drag-lock.sticky")}}
              )
          );
        }
        keys.line(
            *card, text("touchpad.tap-map"),
            keys.choice(
                "input.touchpad.tap_button_map",
                {{.value = "left_right_middle", .label = text("touchpad.tap-map.lrm")},
                 {.value = "left_middle_right", .label = text("touchpad.tap-map.lmr")}}
            )
        );
      }
      keys.speed(*card, "speed", "input.touchpad.sensitivity", {.value = 0.0, .min = -1.0, .max = 1.0, .step = 0.05});
      keys.speed(
          *card, "touchpad.scroll-speed", "input.touchpad.scroll_factor",
          {.value = 1.0, .min = 0.1, .max = 3.0, .step = 0.05}
      );
      keys.toggleLine(*card, "touchpad.disable-while-typing", "input.touchpad.disable_while_typing");
      keys.toggleLine(*card, "touchpad.disable-on-external-mouse", "input.touchpad.disable_on_external_mouse");
      keys.acceleration(*card, "input.touchpad.accel_profile");
      keys.line(
          *card, text("touchpad.left-handed"), keys.toggle("input.touchpad.left_handed"),
          text("touchpad.left-handed-subtitle")
      );
      addCard(content, text("touchpad"), std::move(card), scale, keys.toggle("input.touchpad.enabled"));
      content.addChild(std::move(how));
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
      auto card = group::card(ctx.scale);
      keys.toggleLine(*card, "tablet.enabled", "input.tablet.enabled");
      keys.toggleLine(*card, "touchpad.left-handed", "input.tablet.left_handed");
      addCard(content, text("tablet"), std::move(card), ctx.scale);
    }

    // The layout typed with while none is chosen: the one the compositor names, else xkb's own default.
    const xkb::Layout* unchosenLayout(const SettingsInputContext& ctx) {
      for (const xkb::Layout& layout : ctx.catalog->layouts) {
        if (layout.description == ctx.layoutInUse
            || std::ranges::contains(layout.variants, ctx.layoutInUse, &xkb::LayoutVariant::description)) {
          return &layout;
        }
      }
      const char* env = std::getenv("XKB_DEFAULT_LAYOUT");
      const std::string codes = env != nullptr && env[0] != '\0' ? env : "us";
      return xkb::findLayout(*ctx.catalog, codes.substr(0, codes.find(',')));
    }

    // The layouts in their order, dragged to move (the first is the default), then the row that adds one.
    void addLayouts(Flex& card, const SettingsInputContext& ctx, const std::vector<std::string>& sources) {
      const float scale = ctx.scale;
      const auto write = [set = ctx.set](const std::vector<std::string>& next, bool newFirst) {
        set("input.keyboard.layout", joinOptions(next));
        // The variant belongs to the first layout.
        if (newFirst) {
          set("input.keyboard.variant", "");
        }
      };
      auto list = std::make_unique<ReorderList>(scale, [write, sources](ReorderDrag::Move move) {
        std::vector<std::string> next = sources;
        if (applyReorder(next, move)) {
          write(next, next.front() != sources.front());
        }
      });
      list->setAlign(FlexAlign::Stretch);
      std::vector<Node*> rows;
      for (std::size_t i = 0; i < sources.size(); ++i) {
        const xkb::Layout* known = xkb::findLayout(*ctx.catalog, sources[i]);
        const std::string name = known != nullptr ? known->description : sources[i];
        auto end = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale});
        if (sources.size() > 1) {
          if (i == 0) {
            end->addChild(page_rows::valueText(text("keyboard.default-source"), scale));
          }
          end->addChild(
              page_rows::iconButton("close", text("keyboard.remove-source"), scale, [write, sources, i] {
                std::vector<std::string> rest = sources;
                rest.erase(rest.begin() + static_cast<std::ptrdiff_t>(i));
                write(rest, i == 0);
              })
          );
        }
        auto line = group::row(name, std::move(end), scale);
        if (sources.size() > 1) {
          auto handle = list->reorder().makeHandle(i, text("keyboard.move-source"));
          line->setGap(Tokens::spaceP12 * scale);
          line->insertChildAt(0, std::move(handle));
        } else {
          lead(*line, "keyboard", scale);
        }
        rows.push_back(list->addChild(std::move(line)));
      }
      group::rule(*list, scale);
      std::vector<Node*> lines;
      for (const auto& child : list->children()) {
        if (!std::ranges::contains(rows, child.get())) {
          lines.push_back(child.get());
        }
      }
      list->reorder().attach(*list, std::move(rows), std::move(lines));
      // What a new layout is added after: with none chosen, the one in use stays first.
      std::vector<std::string> kept = sources;
      if (!sources.empty()) {
        card.addChild(std::move(list));
      } else if (const xkb::Layout* used = unchosenLayout(ctx); used != nullptr) {
        kept = {used->name};
        auto line = group::row(
            ctx.layoutInUse.empty() ? used->description : ctx.layoutInUse,
            page_rows::valueText(text("keyboard.default-source"), scale), scale
        );
        lead(*line, "keyboard", scale);
        card.addChild(std::move(line));
      }

      SearchPickerOpenRequest request{
          .title = text("keyboard.add-source"),
          .options = {},
          .selectedValue = {},
          .placeholder = text("keyboard.find-source"),
          .emptyText = text("keyboard.no-source"),
          .settingPath = {},
          .onSelect = [write, kept](const std::string& layout) {
            std::vector<std::string> next = kept;
            next.push_back(layout);
            write(next, false);
          },
      };
      for (const xkb::Layout& layout : ctx.catalog->layouts) {
        if (!std::ranges::contains(kept, layout.name)) {
          request.options.push_back({.value = layout.name, .label = layout.description, .description = {}});
        }
      }
      std::ranges::sort(request.options, {}, &SelectOption::label);
      card.addChild(group::row(
          text("keyboard.add-source"),
          page_rows::chevronButton(
              text("keyboard.add-source"), scale,
              [open = ctx.factory->context().openSearchPickerPopup, request = std::move(request)] {
                if (open) {
                  open(request);
                }
              },
              "plus"
          ),
          scale
      ));
    }

    // The keys that switch layouts today: a compositor shortcut, else an XKB "grp:" option; no row without either.
    void addSwitchWith(Flex& card, const SettingsInputContext& ctx, const Keys& keys) {
      const float scale = ctx.scale;
      std::string chord;
      for (const CompositorKeybind& bind : ctx.input->keybinds()) {
        if (bind.action.starts_with("keyboard-layout-next")) {
          chord = bind.chord;
          break;
        }
      }
      if (!chord.empty()) {
        for (std::size_t mod = chord.find("Mod+"); mod != std::string::npos; mod = chord.find("Mod+")) {
          chord.replace(mod, 3, "Super");
        }
        auto row = group::link(text("keyboard.switch-with"), chord, scale, [open = ctx.openPage] {
          if (open) {
            open("shortcuts");
          }
        });
        card.addChild(std::move(row));
        return;
      }
      const std::string option = groupOptionValue(keys.value("input.keyboard.options"), "grp");
      const xkb::OptionGroup* group = option.empty() ? nullptr : xkb::findOptionGroup(*ctx.catalog, "grp");
      if (group == nullptr) {
        return;
      }
      const auto known = std::ranges::find(group->options, option, &xkb::OptionEntry::name);
      if (known != group->options.end()) {
        card.addChild(group::row(text("keyboard.switch-with"), page_rows::valueText(known->description, scale), scale));
      }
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

      auto layouts = group::card(scale);
      addLayouts(*layouts, ctx, sources);
      if (sources.size() > 1) {
        addSwitchWith(*layouts, ctx, keys);
        keys.line(
            *layouts, text("keyboard.track-layout"),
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
            *layouts, text("keyboard.variant"),
            makeSelect(
                std::move(labels), selected, scale, [set = ctx.set, names = std::move(names)](std::size_t index) {
                  set("input.keyboard.variant", names[index]);
                }
            )
        );
      }
      addCard(content, text("keyboard.layout"), std::move(layouts), scale);

      // The ranges cover what people use (keys per second, ms); the config allows wider values.
      auto held = group::card(scale);
      keys.amount(
          *held, "input.keyboard.repeat_delay", text("keyboard.repeat-delay"),
          {.value = 600.0, .min = 150.0, .max = 2000.0, .step = 50.0}, "short", "long"
      );
      keys.amount(
          *held, "input.keyboard.repeat_rate", text("keyboard.repeat-rate"),
          {.value = 25.0, .min = 2.0, .max = 60.0, .step = 1.0}, "slow", "fast"
      );
      Input* tryBox = nullptr;
      auto box = ui::input({
          .out = &tryBox,
          .value = ctx.tryText != nullptr ? *ctx.tryText : std::string{},
          .placeholder = text("keyboard.try-here"),
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = Tokens::sizeControlM * scale,
          .width = metrics::kSelectWidth * scale,
          .onChange = [kept = ctx.tryText](const std::string& value) {
            if (kept != nullptr) {
              *kept = value;
            }
          },
      });
      // A rebuild gives the focus and the caret back to the box with this key.
      tryBox->inputArea()->setTabFocusKey("settings.keyboard.try");
      keys.line(*held, text("keyboard.try"), std::move(box));
      addCard(content, text("keyboard.held"), std::move(held), scale);

      auto special = group::card(scale);
      addSpecialKey(*special, ctx, keys, "caps");
      addSpecialKey(*special, ctx, keys, "compose");
      keys.toggleLine(*special, "keyboard.numlock", "input.keyboard.numlock_toggle");
      keys.line(
          *special, text("keyboard.mac-edit-shortcuts"), keys.toggle("input.mac_edit_shortcuts"),
          text("keyboard.mac-edit-shortcuts-subtitle")
      );
      addCard(content, text("keyboard.special"), std::move(special), scale);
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
