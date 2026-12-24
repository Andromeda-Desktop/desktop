#include "shell/settings/settings_content_setup.h"

#include "design_tokens.h"
#include "i18n/i18n.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/controls/segmented.h"
#include "ui/controls/spinner.h"
#include "ui/controls/toggle.h"
#include "ui/style.h"

#include <algorithm>

namespace settings {
  namespace {

    // Mockup sizes, logical px.
    constexpr float kHeroPictureWidth = 256.0F;
    constexpr float kHeroPictureHeight = 160.0F;
    constexpr float kHeroTextMinWidth = kHeroPictureWidth; // beside the picture, the text is at least as wide
    constexpr float kHeadPictureWidth = 176.0F;
    constexpr float kHeadPictureHeight = 112.0F;
    constexpr float kChangeNameWidth = 136.0F;
    constexpr float kColorDot = 12.0F;
    // One label shows at most this much of a command, so that none of it falls past the label's line limit.
    constexpr std::size_t kCommandChunk = 2000;
    constexpr std::size_t kCommandLines = 200;

    std::unique_ptr<Node> line(std::string text, const Tokens::Type& type, ColorRole color, float scale,
                               FontWeight weight = FontWeight::Normal, int maxLines = 4) {
      return ui::label({
          .text = std::move(text),
          .fontSize = type.size * scale,
          .fontWeight = weight,
          .color = colorSpecFromRole(color),
          .maxLines = maxLines,
      });
    }

    // A grouped card inside a dialog: fill_1, radius 12, no border.
    Flex& dialogCard(Flex& body, float scale) {
      Flex* card = addSettingsGroupCard(body, {}, scale);
      card->setFill(colorSpecFromRole(ColorRole::Fill1));
      card->setBorder(clearColorSpec(), 0.0F);
      card->setRadius(Style::scaledRadius(Tokens::radiusR12, scale));
      return *card;
    }

    std::unique_ptr<Button> capsule(std::string text, bool primary, float height, float scale,
                                    std::function<void()> onClick, Button** out = nullptr) {
      return ui::button({
          .out = out,
          .text = std::move(text),
          .fontSize = Style::fontSizeBody * scale,
          .variant = primary ? ButtonVariant::Primary : ButtonVariant::Default,
          .minHeight = height * scale,
          .paddingV = 0.0F,
          .paddingH = Tokens::spaceP16 * scale,
          .radius = height * 0.5F * scale,
          .onClick = std::move(onClick),
      });
    }

    std::unique_ptr<Node> link(std::string text, float scale, std::function<void()> onClick) {
      const Button::ButtonStateColors state{
          .bg = clearColorSpec(), .border = clearColorSpec(), .label = colorSpecFromRole(ColorRole::AccentText)
      };
      return ui::button({
          .text = std::move(text),
          .fontSize = Tokens::typeFootnote.size * scale,
          .variant = ButtonVariant::Ghost,
          .customPalette = Button::ButtonPalette{
              .borderWidth = 0.0F, .normal = state, .hover = state, .pressed = state, .disabled = state, .selected = {}
          },
          .minHeight = Tokens::sizeControlS * scale,
          .paddingV = 0.0F,
          .paddingH = Tokens::spaceP8 * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick = std::move(onClick),
      });
    }

    std::unique_ptr<Node> picture(
        const desktop_layout::Miniature& desktop, float width, float height, const SetupDrawing& draw
    ) {
      if (draw.renderer == nullptr) {
        return ui::row({.width = width * draw.scale, .height = height * draw.scale});
      }
      return desktop_layout::miniature(
          desktop, width * draw.scale, height * draw.scale, draw.scale, *draw.renderer, draw.redraw
      );
    }

    std::unique_ptr<Node> valueNode(const setup::ValueText& value, bool now, float scale) {
      auto cell = ui::row({
          .align = FlexAlign::Center,
          .justify = now ? FlexJustify::Start : FlexJustify::End,
          .gap = Tokens::spaceP4 * scale,
          .flexGrow = 1.0F,
      });
      if (value.dot.has_value()) {
        cell->addChild(ui::box({
            .fill = *value.dot,
            .radius = kColorDot * 0.5F * scale,
            .width = kColorDot * scale,
            .height = kColorDot * scale,
        }));
      }
      cell->addChild(ui::label({
          .text = value.text,
          .fontSize = Tokens::typeFootnote.size * scale,
          .fontWeight = now ? FontWeight::SemiBold : FontWeight::Normal,
          .color = colorSpecFromRole(now ? ColorRole::Label1 : ColorRole::Label2),
          .maxLines = 3, // an action's name is a whole sentence
          .textAlign = now ? TextAlign::Start : TextAlign::End,
          .ellipsize = TextEllipsize::Middle,
          // Beside a color dot the text keeps its own width, so the two stay together.
          .flexGrow = value.dot.has_value() ? 0.0F : 1.0F,
      }));
      return cell;
    }

    void addChangeCard(Flex& body, float scale, const std::vector<setup::ChangeRow>& rows, bool known) {
      if (std::ranges::none_of(rows, [known](const auto& row) { return row.known == known; })) {
        return;
      }
      if (!known) {
        body.addChild(line(i18n::tr("settings.setup.import.other"), Tokens::typeFootnote, ColorRole::Label2, scale,
                           FontWeight::SemiBold));
      }
      Flex& card = dialogCard(body, scale);
      for (const setup::ChangeRow& change : rows) {
        if (change.known != known) {
          continue;
        }
        auto row = ui::row({
            .align = FlexAlign::Center,
            .gap = Tokens::spaceP8 * scale,
            .minHeight = Tokens::sizeRowCompact * scale,
            .fillWidth = true,
        });
        // The vertical padding keeps two names that wrap apart.
        row->setPadding(Tokens::spaceP4 * scale, Tokens::spaceP4 * scale, Tokens::spaceP4 * scale, Tokens::spaceP24 * scale);
        row->addChild(ui::label({
            .text = change.name,
            .fontSize = Tokens::typeFootnote.size * scale,
            .color = colorSpecFromRole(ColorRole::Label1),
            .minWidth = kChangeNameWidth * scale,
            .maxWidth = kChangeNameWidth * scale,
            .maxLines = 3,
        }));
        row->addChild(valueNode(change.old, false, scale));
        row->addChild(page_rows::symbol(
            Style::rtl() ? "arrow-left" : "arrow-right", Tokens::sizeSymbolInline * scale, ColorRole::Label3
        ));
        row->addChild(valueNode(change.now, true, scale));
        card.addChild(std::move(row));
      }
    }

    // The command in full, monospaced and wrapped, on its own ground.
    std::unique_ptr<Node> codeBlock(const std::string& text, float scale) {
      auto block = ui::column({
          .align = FlexAlign::Stretch,
          .fill = colorSpecFromRole(ColorRole::Fill1),
          .radius = Style::scaledRadius(Tokens::radiusR8, scale),
      });
      block->setPadding(Tokens::spaceP4 * scale, Tokens::spaceP8 * scale);
      for (std::size_t at = 0; at < text.size();) {
        std::size_t end = std::min(at + kCommandChunk, text.size());
        while (end < text.size() && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U) {
          --end;
        }
        std::size_t lines = 0;
        for (std::size_t i = at; i < end; ++i) {
          if (text[i] == '\n' && ++lines == kCommandLines) {
            end = i + 1;
          }
        }
        // The next label starts on a new line by itself, so the break between the two is not written.
        std::size_t shown = end - at;
        if (text[end - 1] == '\n') {
          --shown;
        } else if (end < text.size() && text[end] == '\n') {
          ++end;
        }
        block->addChild(ui::label({
            .text = text.substr(at, shown),
            .fontSize = Tokens::typeFootnote.size * scale,
            .fontFamily = std::string(Tokens::fontMono),
            .color = colorSpecFromRole(ColorRole::Label1),
            .maxLines = 0,
        }));
        at = end;
      }
      return block;
    }

    // The picture beside the text, or above it across the card where the text would get too narrow a column.
    class HeroRow final : public Flex {
    public:
      using Draw = std::function<std::unique_ptr<Node>(float width, float height)>; // logical px

      HeroRow(float scale, Draw draw, std::unique_ptr<Node> text) : m_scale(scale), m_draw(std::move(draw)) {
        setWidthPolicy(FlexSizePolicy::Fill);
        addChild(std::move(text));
        arrange(false, kHeroPictureWidth * scale);
      }

    private:
      LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override {
        if (constraints.hasExactWidth()) {
          fit(constraints.maxWidth);
        }
        return Flex::doMeasure(renderer, constraints);
      }

      void doLayout(Renderer& renderer) override {
        fit(width());
        Flex::doLayout(renderer);
      }

      void fit(float available) {
        available -= paddingLeft() + paddingRight();
        if (available <= 0.0F) {
          return;
        }
        const float beside = (kHeroPictureWidth + Tokens::spaceP24 + kHeroTextMinWidth) * m_scale;
        const bool stacked = available < beside;
        arrange(stacked, stacked ? std::floor(available) : kHeroPictureWidth * m_scale);
      }

      void arrange(bool stacked, float pictureWidth) {
        const auto direction = stacked ? FlexDirection::Vertical : FlexDirection::Horizontal;
        if (m_picture != nullptr && this->direction() == direction && m_pictureWidth == pictureWidth) {
          return;
        }
        m_pictureWidth = pictureWidth;
        setDirection(direction);
        setAlign(stacked ? FlexAlign::Stretch : FlexAlign::Center);
        setGap((stacked ? Tokens::spaceP12 : Tokens::spaceP24) * m_scale);
        if (m_picture != nullptr) {
          removeChild(m_picture);
        }
        const float width = pictureWidth / m_scale;
        m_picture = insertChildAt(0, m_draw(width, width * kHeroPictureHeight / kHeroPictureWidth));
      }

      float m_scale;
      Draw m_draw;
      Node* m_picture = nullptr;
      float m_pictureWidth = 0.0F;
    };

  } // namespace

  void addSetupPage(Flex& content, const SetupDrawing& draw, SetupPageView view) {
    const float scale = draw.scale;
    Flex* hero = page_rows::addCard(content, scale);
    hero->setPadding(Tokens::spaceP12 * scale);
    auto text = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP4 * scale, .flexGrow = 1.0F});
    text->addChild(line(i18n::tr("settings.setup.page.hero-title"), Tokens::typeTitle2, ColorRole::Label1, scale,
                        FontWeight::SemiBold, 2));
    text->addChild(line(i18n::tr("settings.setup.page.hero-text"), Tokens::typeParagraph, ColorRole::Label2, scale));
    text->addChild(ui::row({.height = Tokens::spaceP8 * scale}));
    auto buttons = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
    buttons->addChild(capsule(
        i18n::tr("settings.setup.page.import"), false, Tokens::sizeControlM, scale, std::move(view.onImport)
    ));
    buttons->addChild(
        capsule(i18n::tr("settings.setup.page.export"), true, Tokens::sizeControlM, scale, std::move(view.onExport))
    );
    text->addChild(std::move(buttons));
    hero->addChild(std::make_unique<HeroRow>(
        scale,
        [desktop = view.desktop, draw](float width, float height) { return picture(desktop, width, height, draw); },
        std::move(text)
    ));
    if (view.afterHero) {
      view.afterHero(content);
    }

    if (view.previous.empty() && view.previousError.empty()) {
      return;
    }
    Flex* previous = page_rows::addSection(content, i18n::tr("settings.setup.page.previous"), nullptr, scale);
    if (!view.previousError.empty()) {
      auto row = page_rows::row(scale);
      row->setGap(Tokens::spaceP8 * scale);
      row->addChild(page_rows::symbol("alert-triangle", Tokens::sizeSymbol * scale, ColorRole::Warning));
      // An error is a sentence or two, more than a row's one-line title holds.
      row->addChild(ui::label({
          .text = std::move(view.previousError),
          .fontSize = Tokens::typeBody.size * scale,
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 6,
          .flexGrow = 1.0F,
      }));
      previous->addChild(std::move(row));
      return;
    }
    for (SetupPreviousRow& entry : view.previous) {
      auto row = page_rows::labelRow("history", std::move(entry.title), scale);
      row->addChild(page_rows::valueText(std::move(entry.when), scale));
      row->addChild(capsule(
          i18n::tr("settings.setup.page.restore"), false, Tokens::sizeControlM, scale, std::move(entry.restore)
      ));
      previous->addChild(std::move(row));
    }
    addSettingsRowSeparators(*previous, scale);
  }

  std::unique_ptr<Node> setupRowButton(std::string text, float scale, std::function<void()> onClick) {
    return capsule(std::move(text), false, Tokens::sizeControlM, scale, std::move(onClick));
  }

  Flex& addSetupCard(Flex& body, float scale) { return dialogCard(body, scale); }

  void addSetupParts(Flex& body, float scale, std::vector<SetupPartRow> rows) {
    Flex& card = dialogCard(body, scale);
    for (SetupPartRow& part : rows) {
      auto row = page_rows::labelRow(setup::partGlyph(part.part), setup::partName(part.part), scale);
      row->addChild(page_rows::valueText(std::move(part.value), scale));
      if (part.onOpen) {
        row->addChild(page_rows::chevronButton(setup::partName(part.part), scale, std::move(part.onOpen)));
      }
      row->addChild(ui::toggle(
          {.checked = part.on, .enabled = part.enabled, .scale = scale, .onChange = std::move(part.onSwitch)}
      ));
      card.addChild(std::move(row));
    }
    addSettingsRowSeparators(card, scale);
  }

  void addSetupNote(Flex& body, float scale, std::string_view glyph, std::string text, ColorRole glyphRole) {
    auto row = ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
    row->setPadding(0.0F, Tokens::spaceP12 * scale);
    row->addChild(page_rows::symbol(glyph, Tokens::sizeSymbol * scale, glyphRole));
    row->addChild(ui::label({
        .text = std::move(text),
        .fontSize = Tokens::typeFootnote.size * scale,
        .color = colorSpecFromRole(ColorRole::Label1),
        .maxLines = 4,
        .flexGrow = 1.0F,
    }));
    body.addChild(std::move(row));
  }

  void addSetupNotice(Flex& body, float scale, std::string_view glyph, SetupNotice notice) {
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
    row->setPadding(0.0F, Tokens::spaceP12 * scale);
    row->addChild(page_rows::symbol(glyph, Tokens::sizeSymbol * scale, ColorRole::Label2));
    row->addChild(ui::label({
        .text = notice.text,
        .fontSize = Tokens::typeFootnote.size * scale,
        .color = colorSpecFromRole(ColorRole::Label1),
        .maxLines = 3,
        .flexGrow = 1.0F,
    }));
    if (notice.link.empty()) {
      row->addChild(page_rows::chevronButton(
          notice.text, scale, std::move(notice.onToggle), notice.open ? "chevron-down" : "chevron-right"
      ));
    } else {
      row->addChild(link(std::move(notice.link), scale, std::move(notice.onToggle)));
    }
    body.addChild(std::move(row));
    if (!notice.open) {
      return;
    }
    Flex& card = dialogCard(body, scale);
    for (std::string& text : notice.lines) {
      auto item = page_rows::row(scale);
      item->setMinHeight(Tokens::sizeRowCompact * scale);
      item->addChild(ui::label({
          .text = std::move(text),
          .fontSize = Tokens::typeFootnote.size * scale,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 3,
          .flexGrow = 1.0F,
      }));
      card.addChild(std::move(item));
    }
  }

  void addSetupOwnList(Flex& body, float scale, SetupOwnListView view) {
    if (!view.rows.empty()) {
      Flex& card = dialogCard(body, scale);
      for (SetupOwnRow& entry : view.rows) {
        Flex* row = page_rows::addTwoLineRow(
            card, entry.folder ? "folder" : "file-text", std::move(entry.path), std::move(entry.detail), scale
        );
        auto remove = page_rows::iconButton(
            "trash", i18n::tr("settings.setup.own.remove"), scale, std::move(entry.remove)
        );
        static_cast<Button&>(*remove).setEnabled(view.enabled);
        row->addChild(std::move(remove));
      }
      addSettingsRowSeparators(card, scale);
    }
    auto buttons = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
    buttons->setPadding(0.0F, Tokens::spaceP12 * scale);
    const auto add = [&](const char* key, std::function<void()> onClick) {
      auto button = capsule(i18n::tr(key), false, Tokens::sizeControlM, scale, std::move(onClick));
      button->setEnabled(view.enabled);
      buttons->addChild(std::move(button));
    };
    add("settings.setup.own.add-folder", std::move(view.addFolder));
    add("settings.setup.own.add-file", std::move(view.addFile));
    body.addChild(std::move(buttons));
  }

  void addSetupOwnEntries(Flex& body, float scale, std::vector<SetupOwnEntryRow> rows) {
    addSetupNote(body, scale, "alert-triangle", i18n::tr("settings.setup.own.warning"), ColorRole::Warning);
    Flex& card = dialogCard(body, scale);
    for (SetupOwnEntryRow& entry : rows) {
      // One child of the card per entry, so that no line comes between a row and its files.
      auto block = ui::column({.align = FlexAlign::Stretch});
      const std::string path = entry.path;
      Flex* row = page_rows::addTwoLineRow(
          *block, entry.folder ? "folder" : "file-text", std::move(entry.path), std::move(entry.detail), scale
      );
      row->addChild(page_rows::chevronButton(
          path, scale, std::move(entry.onToggle), entry.open ? "chevron-down" : "chevron-right"
      ));
      row->addChild(ui::toggle({.checked = entry.on, .scale = scale, .onChange = std::move(entry.onSwitch)}));
      if (entry.open) {
        auto files = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * scale});
        files->setPadding(Tokens::spaceP4 * scale, Tokens::spaceP8 * scale);
        for (std::string& file : entry.files) {
          files->addChild(ui::label({
              .text = std::move(file),
              .fontSize = Tokens::typeFootnote.size * scale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxLines = 0,
          }));
        }
        block->addChild(std::move(files));
      }
      card.addChild(std::move(block));
    }
    addSettingsRowSeparators(card, scale);
  }

  void addSetupBusy(Flex& body, float scale, std::string text) {
    auto row = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .gap = Tokens::spaceP8 * scale,
                        .padding = Tokens::spaceP24 * scale, .fillWidth = true});
    row->addChild(ui::spinner({.spinnerSize = Tokens::sizeSymbol * scale, .spinning = true}));
    row->addChild(line(std::move(text), Tokens::typeBody, ColorRole::Label2, scale));
    body.addChild(std::move(row));
  }

  void addSetupHead(Flex& body, const SetupDrawing& draw, const SetupHeadView& head) {
    const float scale = draw.scale;
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP16 * scale, .fillWidth = true});
    row->setPadding(0.0F, Tokens::spaceP12 * scale);
    row->addChild(picture(head.picture, kHeadPictureWidth, kHeadPictureHeight, draw));
    auto text = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP4 * scale, .flexGrow = 1.0F});
    text->addChild(line(head.name, Tokens::typeTitle2, ColorRole::Label1, scale, FontWeight::SemiBold));
    text->addChild(line(head.saved, Tokens::typeFootnote, ColorRole::Label2, scale));
    text->addChild(line(head.version, Tokens::typeFootnote, ColorRole::Label2, scale));
    row->addChild(std::move(text));
    body.addChild(std::move(row));
  }

  void addSetupModeRow(Flex& body, float scale, bool add, std::function<void(bool)> onChange) {
    Flex& card = dialogCard(body, scale);
    auto row = page_rows::labelRow({}, i18n::tr("settings.setup.import.mode"), scale);
    row->addChild(ui::segmented({
        .options = std::vector<ui::SegmentedOption>{
            {.label = i18n::tr("settings.setup.import.replace")}, {.label = i18n::tr("settings.setup.import.add")}
        },
        .selectedIndex = add ? 1U : 0U,
        .scale = scale,
        .onChange = [onChange = std::move(onChange)](std::size_t index) { onChange(index == 1); },
    }));
    card.addChild(std::move(row));
  }

  void addSetupChanges(Flex& body, float scale, const SetupChangesView& view) {
    addChangeCard(body, scale, view.rows, true);
    addChangeCard(body, scale, view.rows, false);
    if (!view.defaults.empty()) {
      addSetupNote(body, scale, "info-circle", view.defaults, ColorRole::Label2);
    }
  }

  void addSetupCommands(Flex& body, float scale, const std::vector<SetupCommandRow>& rows) {
    addSetupNote(body, scale, "alert-triangle", i18n::tr("settings.setup.commands.warning"), ColorRole::Warning);
    for (const bool plugins : {false, true}) {
      if (std::ranges::none_of(rows, [plugins](const SetupCommandRow& row) { return row.plugin == plugins; })) {
        continue;
      }
      if (plugins) {
        body.addChild(line(i18n::tr("settings.setup.commands.plugins"), Tokens::typeFootnote, ColorRole::Label2, scale,
                           FontWeight::SemiBold));
      }
      Flex& card = dialogCard(body, scale);
      for (const SetupCommandRow& command : rows) {
        if (command.plugin != plugins) {
          continue;
        }
        auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
        row->setPadding(Tokens::spaceP8 * scale, 0.0F);
        if (plugins) {
          row->addChild(page_rows::symbol("plug", Tokens::sizeSymbol * scale, ColorRole::Label2));
        }
        auto text = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * scale, .flexGrow = 1.0F});
        text->addChild(line(
            command.when, plugins ? Tokens::typeBody : Tokens::typeFootnote,
            plugins ? ColorRole::Label1 : ColorRole::Label2, scale
        ));
        if (plugins) {
          text->addChild(line(i18n::tr("settings.setup.commands.plugin-note"), Tokens::typeFootnote, ColorRole::Label2,
                              scale));
        }
        text->addChild(codeBlock(command.text, scale));
        row->addChild(std::move(text));
        row->addChild(ui::toggle({.checked = command.on, .scale = scale, .onChange = command.onSwitch}));
        card.addChild(std::move(row));
      }
      addSettingsRowSeparators(card, scale);
    }
  }

  std::unique_ptr<Node> makeSetupFooter(float scale, std::string note, std::vector<SetupFooterButton> buttons) {
    auto row = ui::row({
        .align = FlexAlign::Center,
        .justify = FlexJustify::End,
        .gap = Tokens::spaceP8 * scale,
        .minHeight = Tokens::sizeControlL * scale,
    });
    auto text = ui::row({.align = FlexAlign::Center, .flexGrow = 1.0F});
    text->setPadding(0.0F, Tokens::spaceP12 * scale);
    text->addChild(ui::label({
        .text = std::move(note),
        .fontSize = Tokens::typeFootnote.size * scale,
        .color = colorSpecFromRole(ColorRole::Label2),
        .maxLines = 2,
        .flexGrow = 1.0F,
    }));
    row->addChild(std::move(text));
    for (SetupFooterButton& spec : buttons) {
      if (spec.busy) {
        row->addChild(ui::spinner({.spinnerSize = Tokens::sizeSymbol * scale, .spinning = true}));
      }
      auto button = capsule(
          std::move(spec.text), spec.primary, Tokens::sizeControlL, scale, std::move(spec.onClick), spec.out
      );
      button->setMinWidth(Tokens::componentDialogButtonMinWidth * scale);
      button->setEnabled(spec.enabled && !spec.busy);
      row->addChild(std::move(button));
    }
    return row;
  }

} // namespace settings
