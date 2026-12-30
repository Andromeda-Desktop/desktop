#include "markup_window.h"

#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/input/input_codes.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/core/image_file_loader.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/scene/accessible.h"
#include "tokens/markup.h"
#include "ui/builders.h"
#include "ui/controls/alert.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/controls/segmented.h"
#include "ui/controls/slider.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace markup_app {

  using markup::AnnotationColor;
  using markup::AnnotationTool;

  namespace {

    constexpr std::size_t kEarlier = 12;
    constexpr double kLeastSize = 0.5;
    constexpr double kMostSize = 3.0;

    std::string tr(std::string_view key) { return i18n::tr("markup." + std::string(key)); }

    struct Tool {
      AnnotationTool tool;
      const char* glyph;
      const char* name;
    };
    // The shape's own symbol follows its kind.
    constexpr std::array kTools{
        Tool{AnnotationTool::Arrow, "arrow-up-right", "arrow"},
        Tool{AnnotationTool::Rectangle, "rectangle", "shape"},
        Tool{AnnotationTool::Text, "typography", "text"},
        Tool{AnnotationTool::Numbering, "circle-number-1", "number"},
        Tool{AnnotationTool::Highlighter, "highlight", "highlighter"},
        Tool{AnnotationTool::Brush, "pencil", "pen"},
        Tool{AnnotationTool::Blur, "grid-dots", "blur"},
        Tool{AnnotationTool::Crop, "crop", "crop"},
    };
    constexpr std::array kShapes{
        Tool{AnnotationTool::Rectangle, "rectangle", "rectangle"},
        Tool{AnnotationTool::Circle, "circle", "circle"},
        Tool{AnnotationTool::Line, "line", "line"},
    };
    bool isShape(AnnotationTool tool) { return std::ranges::contains(kShapes, tool, &Tool::tool); }

    // Red first: it is seen on almost any picture.
    constexpr std::array<std::uint32_t, 8> kInks{0xFF5A50, 0xFF9F2E, 0xFFCC38, 0x3CC46B,
                                                 0x2E90FF, 0x7A5CFF, 0x1C1C1E, 0xFFFFFF};
    constexpr AnnotationColor ink(std::uint32_t rgb) {
      return {
          .r = static_cast<float>((rgb >> 16) & 0xFFU) / 255.0F,
          .g = static_cast<float>((rgb >> 8) & 0xFFU) / 255.0F,
          .b = static_cast<float>(rgb & 0xFFU) / 255.0F,
      };
    }
    Color toColor(const AnnotationColor& c) { return rgba(c.r, c.g, c.b, 1.0F); }

    std::unique_ptr<Label> heading(std::string text, float s) {
      return ui::label({
          .text = std::move(text),
          .fontSize = Tokens::typeBody.size * s,
          .fontWeight = FontWeight::SemiBold,
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 1,
      });
    }

    void name(Button& button, std::string text) {
      button.setTooltip(text);
      auto info = *button.accessible();
      info.name = std::move(text);
      button.setAccessible(info);
    }

  } // namespace

  MarkupWindow::MarkupWindow(
      AppWindow& window, Request request, std::function<bool()> hour24, Answer answer, HandOver handOver
  )
      : m_window(window), m_folder(std::move(request.folder)), m_hour24(std::move(hour24)), m_answer(std::move(answer)),
        m_handOver(std::move(handOver)), m_canvas(window, m_painter, {.changed = [this] { sync(); }}) {
    auto shot = std::make_unique<Shot>();
    m_onDisk = request.onDisk;
    shot->unit = unitFor(request.picture.width, request.picture.height);
    shot->picture = std::make_shared<const markup::Picture>(std::move(request.picture));
    shot->title = request.title.empty() ? tr("untitled") : std::move(request.title);
    m_shot = shot.get();
    m_shots.emplace(std::filesystem::path{}, std::move(shot));
    m_window.setTitle(m_shot->title);
    m_window.setContentBuilder([this](Renderer& renderer, float width, float height) {
      return build(renderer, width, height);
    });
    m_window.setKeyHandler([this](const KeyboardEvent& event) {
      return event.pressed && m_canvas.key(event.sym, event.modifiers);
    });
    m_window.setFirstKeyHandler([this](const KeyboardEvent& event) {
      if (event.sym == XKB_KEY_Shift_L || event.sym == XKB_KEY_Shift_R) {
        m_canvas.setShift(event.pressed);
      }
      return false;
    });
    m_window.setCloseGuard([this] { return askBeforeClose(); });
    m_canvas.setShot(m_shot);
    readEarlier();
  }

  MarkupWindow::~MarkupWindow() { closed(); }

  void MarkupWindow::closed() {
    if (const Answer answer = std::exchange(m_answer, nullptr)) {
      answer(markup_wire::How::Cancelled, {});
    }
  }

  bool MarkupWindow::changed() const {
    return std::ranges::any_of(m_shots, [](const auto& entry) { return entry.second->changed(); });
  }

  bool MarkupWindow::askBeforeClose() {
    if (m_leaves || !changed()) {
      return true;
    }
    m_window.presentAlert(
        {.title = tr("discard.title"),
         .body = tr("discard.body"),
         .buttons =
             {{.text = tr("discard.keep"),
               .variant = ButtonVariant::Default,
               .onClick = [this] { m_window.dismissSheet(); }},
              {.text = tr("discard.discard"),
               .variant = ButtonVariant::Destructive,
               .onClick =
                   [this] {
                     m_leaves = true;
                     m_window.dismissSheet();
                     m_window.deferClose([this] { m_window.finishClose(); });
                   }}}},
        {}
    );
    return false;
  }

  void MarkupWindow::deliver(markup_wire::How how) {
    if (!m_answer || m_shot == nullptr) {
      return;
    }
    m_canvas.settle();
    const Lost lost = lostBeside(m_shots, m_shot, m_onDisk);
    if (lost == Lost::Nothing) {
      handOver(how);
      return;
    }
    m_window.presentAlert(
        {.title = tr(lost == Lost::Picture ? "leave.picture.title" : "leave.marks.title"),
         .body = tr(lost == Lost::Picture ? "leave.picture.body" : "leave.marks.body"),
         .buttons =
             {{.text = tr("discard.keep"),
               .variant = ButtonVariant::Default,
               .onClick = [this] { m_window.dismissSheet(); }},
              {.text = tr("leave.leave"),
               .variant = ButtonVariant::Destructive,
               .onClick =
                   [this, how] {
                     m_window.dismissSheet();
                     m_window.deferClose([this, how] { handOver(how); });
                   }}}},
        {}
    );
  }

  void MarkupWindow::handOver(markup_wire::How how) {
    if (!m_answer) {
      return;
    }
    m_leaves = true;
    // The export job and its answer belong to the app, so the window can leave at once without losing the marks.
    m_handOver({
        .picture = m_shot->picture,
        .document = m_shot->document,
        .unit = m_shot->unit,
        .frame = frameFor(m_shot->look, m_shot->unit),
        .how = how,
        .answer = std::exchange(m_answer, nullptr),
    });
    m_window.finishClose();
  }

  // ---- building ----------------------------------------------------------------------------------------------------

  std::unique_ptr<Node> MarkupWindow::build(Renderer& renderer, float width, float height) {
    const float s = m_window.uiScale();
    const float side = Tokens::componentMarkupSidebar * s;
    const float inset = Tokens::componentMarkupInset * s;
    const float header = Tokens::componentMarkupHeader * s;
    const float main = std::max(1.0F, width - side - s);
    m_tools.clear();
    m_rings.clear();
    m_nowImage = nullptr;
    m_window.setMainFill(colorSpecFromRole(ColorRole::View));

    auto root = ui::node({});
    root->setFlexGrow(1.0F);
    root->addChild(buildHeader(main));

    const float canvasWidth = std::max(1.0F, main - (2.0F * inset));
    const float canvasHeight = std::max(1.0F, height - header - inset);
    const float toolsHeight = Tokens::componentMarkupToolsHeight * s;
    const float toolsBottom = Tokens::componentMarkupToolsBottom * s;
    auto stage = ui::node({.x = inset, .y = header, .width = canvasWidth, .height = canvasHeight});
    stage->addChild(m_canvas.build(canvasWidth, canvasHeight, toolsHeight + (2.0F * toolsBottom)));
    auto tools = buildTools();
    tools->layout(renderer);
    tools->setPosition(std::round((canvasWidth - tools->width()) / 2.0F), canvasHeight - toolsHeight - toolsBottom);
    stage->addChild(std::move(tools));
    root->addChild(std::move(stage));

    auto line = ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .width = s, .height = height});
    line->setPosition(main, 0.0F);
    root->addChild(std::move(line));
    auto sidebar = buildSidebar(renderer, side, height);
    sidebar->setPosition(main + s, 0.0F);
    root->addChild(std::move(sidebar));
    sync();
    return root;
  }

  std::unique_ptr<Flex> MarkupWindow::buildHeader(float width) {
    const float s = m_window.uiScale();
    const float control = Tokens::sizeControlM * s;
    auto header = ui::row(
        {.align = FlexAlign::Center,
         .gap = Tokens::spaceP8 * s,
         .width = width,
         .height = Tokens::componentMarkupHeader * s}
    );
    header->setPadding(0.0F, Tokens::componentMarkupInset * s, 0.0F, Tokens::componentMarkupInset * s);
    header->addChild(
        ui::label({
            .out = &m_title,
            .fontSize = Tokens::typeBody.size * s,
            .fontWeight = FontWeight::SemiBold,
            .color = colorSpecFromRole(ColorRole::Label1),
            .maxLines = 1,
            .ellipsize = TextEllipsize::End,
        })
    );
    header->addChild(
        ui::label({
            .out = &m_size,
            .fontSize = Tokens::typeBody.size * s,
            .fontFeatures = std::string("tnum"),
            .color = colorSpecFromRole(ColorRole::Label2),
            .maxLines = 1,
            .flexGrow = 1.0F,
        })
    );
    header->addChild(
        ui::button({
            .out = &m_undo,
            .glyph = "arrow-back-up",
            .glyphSize = Tokens::sizeSymbol * s,
            .variant = ButtonVariant::Ghost,
            .padding = 0.0F,
            .radius = control / 2.0F,
            .width = control,
            .height = control,
            .onClick = [this] { m_canvas.undo(); },
            .configure = [](Button& button) { name(button, tr("undo")); },
        })
    );
    const auto action = [&](const char* key, ButtonVariant variant, markup_wire::How how) {
      return ui::button({
          .text = tr(key),
          .fontSize = Tokens::typeBody.size * s,
          .controlHeight = control,
          .variant = variant,
          .paddingH = Tokens::spaceP16 * s,
          .radius = control / 2.0F,
          .onClick = [this, how] { deliver(how); },
      });
    };
    header->addChild(action("copy", ButtonVariant::Tonal, markup_wire::How::Copy));
    header->addChild(action("done", ButtonVariant::Primary, markup_wire::How::Done));
    header->setPosition(0.0F, 0.0F);
    return header;
  }

  std::unique_ptr<Flex> MarkupWindow::buildTools() {
    const float s = m_window.uiScale();
    const float button = Tokens::spaceP40 * s;
    auto tools = ui::row({
        .align = FlexAlign::Center,
        .fill = colorSpecFromRole(ColorRole::Popover),
        .radius = Style::scaledRadius(Tokens::componentMarkupToolsHeight * 0.5F, s),
        .border = colorSpecFromRole(ColorRole::Separator),
        .borderWidth = s,
        .height = Tokens::componentMarkupToolsHeight * s,
    });
    tools->setPadding(0.0F, Tokens::componentMarkupToolsPadding * s);
    for (const Tool& tool : kTools) {
      Button* made = nullptr;
      tools->addChild(
          ui::button({
              .out = &made,
              .glyph = tool.glyph,
              .glyphSize = Tokens::sizeSymbol * 1.25F * s,
              .variant = ButtonVariant::Ghost,
              .padding = 0.0F,
              .radius = button / 2.0F,
              .width = button,
              .height = button,
              .onClick =
                  [this, which = tool.tool] {
                    if (which == AnnotationTool::Rectangle && isShape(m_canvas.tool())) {
                      openShapes();
                    } else {
                      pickTool(which == AnnotationTool::Rectangle ? m_shape : which);
                    }
                  },
              .configure = [&](Button& b) { name(b, tr(std::string("tool.") + tool.name)); },
          })
      );
      m_tools.emplace(tool.tool, made);
    }
    tools->addChild(ui::spacer());
    auto divider = ui::box({
        .fill = colorSpecFromRole(ColorRole::Separator),
        .width = s,
        .height = Tokens::spaceP24 * s,
    });
    auto held = ui::row({.align = FlexAlign::Center});
    held->setPadding(0.0F, Tokens::spaceP8 * s);
    held->addChild(std::move(divider));
    tools->addChild(std::move(held));

    const float dot = Tokens::spaceP24 * s;
    InputArea* area = nullptr;
    auto color = ui::inputArea({
        .out = &area,
        .cursorShape = CursorShape::Pointer,
        .focusable = true,
        .tabStop = true,
        .tooltip = tr("color"),
        .width = button,
        .height = button,
        .onClick = [this](const InputArea::PointerData&) { openColors(); },
    });
    auto circle = ui::box({
        .out = &m_ink,
        .border = fixedColorSpec(rgba(1.0F, 1.0F, 1.0F, 0.9F)),
        .borderWidth = 2.0F * s,
        .radius = dot / 2.0F,
        .width = dot,
        .height = dot,
    });
    circle->setPosition((button - dot) / 2.0F, (button - dot) / 2.0F);
    color->addChild(std::move(circle));
    m_color = area;
    tools->addChild(std::move(color));
    return tools;
  }

  std::unique_ptr<Node> MarkupWindow::buildSidebar(Renderer& renderer, float width, float height) {
    const float s = m_window.uiScale();
    const float header = Tokens::componentMarkupHeader * s;
    const float inset = Tokens::componentMarkupInset * s;
    auto sidebar = ui::node({.width = width, .height = height, .clipChildren = true});
    auto plane = ui::box({.fill = colorSpecFromRole(ColorRole::SolidThin), .width = width, .height = height});
    plane->setHitTestVisible(false);
    sidebar->addChild(std::move(plane));

    auto top = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .width = width, .height = header});
    top->setPadding(0.0F, Tokens::spaceP12 * s, 0.0F, 0.0F);
    if (auto buttons = m_window.buildWindowButtons()) {
      top->addChild(std::move(buttons));
    }
    sidebar->addChild(std::move(top));

    auto scroll = ui::scrollView({
        .state = &m_scroll,
        .contentScale = s,
        .viewportPaddingH = 0.0F,
        .viewportPaddingV = 0.0F,
        .width = width,
        .height = std::max(1.0F, height - header),
    });
    scroll->setPosition(0.0F, header);
    auto rows = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP32 * s});
    rows->setPadding(0.0F, inset, inset, inset);

    auto behind = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s});
    behind->addChild(heading(tr("behind"), s));
    behind->addChild(buildBackgrounds(renderer));
    rows->addChild(std::move(behind));

    auto sliders = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s});
    sliders->addChild(buildSlider("space", &Look::space));
    sliders->addChild(buildSlider("corners", &Look::corners));
    sliders->addChild(buildSlider("shadow", &Look::shadow));
    rows->addChild(std::move(sliders));

    auto shape = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s});
    shape->addChild(heading(tr("shape.title"), s));
    shape->addChild(
        ui::segmented({
            .out = &m_shapes,
            .options =
                std::vector<ui::SegmentedOption>{
                    {.label = tr("shape.as-is")}, {.label = "1:1"}, {.label = "4:3"}, {.label = "16:9"}
                },
            .scale = s,
            .equalSegmentWidths = true,
            .onChange = [this](std::size_t index) {
              Look look = m_shot->look;
              look.shape = static_cast<markup::FrameShape>(index);
              setLook(look);
            },
        })
    );
    rows->addChild(std::move(shape));

    if (!m_earlier.empty()) {
      auto earlier = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s});
      earlier->addChild(heading(tr("earlier"), s));
      earlier->addChild(buildEarlier(renderer));
      rows->addChild(std::move(earlier));
    }
    scroll->content()->setAlign(FlexAlign::Stretch);
    scroll->content()->addChild(std::move(rows));
    sidebar->addChild(std::move(scroll));
    return sidebar;
  }

  std::unique_ptr<Flex> MarkupWindow::buildBackgrounds(Renderer& renderer) {
    const float s = m_window.uiScale();
    const float side = Tokens::componentMarkupSwatch * s;
    const float ring = 3.0F * s;
    constexpr std::array kNames{"none", "dusk", "forest", "sand", "paper"};
    auto row = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::SpaceBetween});
    const auto all = backgrounds();
    for (std::size_t i = 0; i < all.size(); ++i) {
      auto swatch = ui::inputArea({
          .cursorShape = CursorShape::Pointer,
          .focusable = true,
          .tabStop = true,
          .tooltip = tr(std::string("background.") + kNames[i]),
          .width = side,
          .height = side,
          .onClick = [this, i](const InputArea::PointerData&) {
            Look look = m_shot->look;
            const bool bare = look.background == 0 && look.space == 0.0 && look.corners == 0.0 && look.shadow == 0.0;
            if (i != 0 && bare) {
              look.space = kFirstLook.space;
              look.corners = kFirstLook.corners;
              look.shadow = kFirstLook.shadow;
            } else if (i == 0) {
              // Back to the picture alone, in one press.
              look = Look{.shape = look.shape};
            }
            look.background = i;
            setLook(look);
          },
      });
      Box* outline = nullptr;
      auto around = ui::box({
          .out = &outline,
          .border = colorSpecFromRole(ColorRole::Accent),
          .borderWidth = 2.0F * s,
          .radius = Style::scaledRadius(Tokens::radiusR12, s) + ring,
          .width = side + (2.0F * ring),
          .height = side + (2.0F * ring),
          .visible = false,
      });
      around->setPosition(-ring, -ring);
      m_rings.push_back(outline);
      swatch->addChild(std::move(around));
      if (i == 0) {
        swatch->addChild(
            ui::box({
                .border = colorSpecFromRole(ColorRole::Stroke),
                .borderWidth = s,
                .radius = Style::scaledRadius(Tokens::radiusR12, s),
                .width = side,
                .height = side,
            })
        );
        const float size = Tokens::sizeSymbol * s;
        auto none = ui::glyph(
            {.glyph = "x",
             .glyphSize = size,
             .color = colorSpecFromRole(ColorRole::Label2),
             .width = size,
             .height = size}
        );
        none->setPosition((side - size) / 2.0F, (side - size) / 2.0F);
        swatch->addChild(std::move(none));
      } else {
        const int texels = std::max(1, static_cast<int>(std::ceil(side * renderer.renderScale())));
        const markup::Picture picture = markup::paintBackground(texels, texels, all[i]);
        auto image = ui::image(
            {.fit = ImageFit::Stretch,
             .radius = Style::scaledRadius(Tokens::radiusR12, s),
             .width = side,
             .height = side}
        );
        image->setBorder(colorSpecFromRole(ColorRole::Stroke), s);
        image->setSourceRaw(
            renderer, picture.rgba.data(), picture.rgba.size(), texels, texels, texels * 4, PixmapFormat::RGBA
        );
        swatch->addChild(std::move(image));
      }
      row->addChild(std::move(swatch));
    }
    return row;
  }

  std::unique_ptr<Flex> MarkupWindow::buildSlider(const char* key, double Look::* value) {
    const float s = m_window.uiScale();
    auto column = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s});
    column->addChild(
        ui::label({
            .text = tr(key),
            .fontSize = Tokens::typeBody.size * s,
            .color = colorSpecFromRole(ColorRole::Label2),
            .maxLines = 1,
        })
    );
    Slider** out = value == &Look::space ? &m_space : value == &Look::corners ? &m_corners : &m_shadow;
    column->addChild(
        ui::slider({
            .out = out,
            .minValue = 0.0,
            .maxValue = 1.0,
            .step = 0.01,
            .value = m_shot->look.*value,
            .trackHeight = 4.0F * s,
            .thumbSize = Tokens::spaceP16 * s,
            .controlHeight = Tokens::spaceP24 * s,
            .onValueChanged = [this, value](double share) {
              if (!m_syncing) {
                Look look = m_shot->look;
                look.*value = share;
                setLook(look);
              }
            },
        })
    );
    return column;
  }

  std::unique_ptr<Flex> MarkupWindow::buildEarlier(Renderer& renderer) {
    const float s = m_window.uiScale();
    const float gap = Tokens::spaceP8 * s;
    const float width =
        std::floor(((Tokens::componentMarkupSidebar - (2.0F * Tokens::componentMarkupInset)) * s - gap) / 2.0F);
    const float height = Tokens::componentMarkupEarlierHeight * s;
    const float ring = 3.0F * s;
    auto column = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s});
    std::unique_ptr<Flex> row;
    const auto add = [&](std::unique_ptr<Node> node) {
      if (row == nullptr) {
        row = ui::row({.align = FlexAlign::Start, .gap = gap});
        row->addChild(std::move(node));
      } else {
        row->addChild(std::move(node));
        column->addChild(std::exchange(row, nullptr));
      }
    };
    const auto cell = [&](const std::filesystem::path& path, std::string text) {
      auto card = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s, .width = width});
      auto area = ui::inputArea({
          .cursorShape = CursorShape::Pointer,
          .focusable = true,
          .tabStop = true,
          .tooltip = path.empty() ? m_shots.at(path)->title : path.stem().string(),
          .width = width,
          .height = height,
          .onClick = [this, path](const InputArea::PointerData&) { openShot(path); },
      });
      const bool shown = path == m_shot->path;
      auto image = ui::image(
          {.fit = ImageFit::Cover, .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = width, .height = height}
      );
      image->setBorder(colorSpecFromRole(ColorRole::Stroke), s);
      if (path.empty()) {
        m_nowImage = image.get();
        m_nowThumbWidth = width;
        m_nowThumbHeight = height;
        if (m_nowThumb != nullptr) {
          image->setSourceRaw(
              renderer, m_nowThumb->rgba.data(), m_nowThumb->rgba.size(), m_nowThumb->width, m_nowThumb->height,
              m_nowThumb->width * 4, PixmapFormat::RGBA
          );
          image->setVisible(true);
        } else {
          image->setVisible(false);
        }
      } else {
        image->load(
            renderer, path.string(),
            {.targetSize = static_cast<int>(std::ceil(width * renderer.renderScale() * 1.5F)), .mipmap = true}
        );
      }
      area->addChild(std::move(image));
      if (shown) {
        auto around = ui::box({
            .border = colorSpecFromRole(ColorRole::Accent),
            .borderWidth = 2.0F * s,
            .radius = Style::scaledRadius(Tokens::radiusR8, s) + ring,
            .width = width + (2.0F * ring),
            .height = height + (2.0F * ring),
        });
        around->setPosition(-ring, -ring);
        area->addChild(std::move(around));
      }
      card->addChild(std::move(area));
      card->addChild(
          ui::label({
              .text = std::move(text),
              .fontSize = Tokens::typeFootnote.size * s,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxLines = 1,
          })
      );
      return card;
    };
    add(cell({}, tr("when.now")));
    for (const EarlierPicture& picture : m_earlier) {
      add(cell(picture.path, takenText(picture)));
    }
    if (row != nullptr) {
      column->addChild(std::move(row));
    }
    return column;
  }

  std::string MarkupWindow::takenText(const EarlierPicture& picture) const {
    const std::time_t taken = std::chrono::system_clock::to_time_t(picture.taken);
    std::tm local{};
    localtime_r(&taken, &local);
    const auto format = [&local](const char* how) {
      char text[64]{};
      std::strftime(text, sizeof(text), how, &local);
      return std::string(text);
    };
    switch (whenTaken(taken, std::time(nullptr))) {
    case When::Now:
      return tr("when.now");
    case When::Today:
      return format(m_hour24() ? "%H:%M" : "%-I:%M %p");
    case When::Yesterday:
      return tr("when.yesterday");
    case When::ThisWeek:
      return format("%A");
    case When::Before:
      break;
    }
    return format("%-d %b");
  }

  // ---- what the controls do ----------------------------------------------------------------------------------------

  void MarkupWindow::pickTool(AnnotationTool tool) {
    if (isShape(tool)) {
      m_shape = tool;
    }
    m_canvas.setTool(tool);
  }

  void MarkupWindow::openShapes() {
    if (m_window.popoverOpen()) {
      m_window.closePopover();
      return;
    }
    const float count = static_cast<float>(kShapes.size());
    m_window.openPopover(
        m_tools.at(AnnotationTool::Rectangle),
        (count * Tokens::spaceP40) + ((count - 1.0F) * Tokens::spaceP4) + (2.0F * Tokens::spaceP8),
        Tokens::spaceP40 + (2.0F * Tokens::spaceP8), [this](float scale) { return buildShapes(scale); },
        AppPopover::Side::Above
    );
  }

  std::unique_ptr<Node> MarkupWindow::buildShapes(float s) {
    const float side = Tokens::spaceP40 * s;
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .padding = Tokens::spaceP8 * s});
    for (const Tool& shape : kShapes) {
      row->addChild(
          ui::button({
              .glyph = shape.glyph,
              .glyphSize = Tokens::sizeSymbol * 1.25F * s,
              .variant = shape.tool == m_shape ? ButtonVariant::Tonal : ButtonVariant::Ghost,
              .padding = 0.0F,
              .radius = side / 2.0F,
              .width = side,
              .height = side,
              .onClick =
                  [this, tool = shape.tool] {
                    DeferredCall::callLaterIfAlive(m_alive, [this, tool] {
                      pickTool(tool);
                      m_window.closePopover();
                    });
                  },
              .configure = [&](Button& b) { name(b, tr(std::string("tool.") + shape.name)); },
          })
      );
    }
    return row;
  }

  void MarkupWindow::openColors() {
    if (m_window.popoverOpen()) {
      m_window.closePopover();
      return;
    }
    const float width = (4.0F * Tokens::spaceP32) + (3.0F * Tokens::spaceP12) + (2.0F * Tokens::spaceP16);
    const float height = (2.0F * Tokens::spaceP32)
        + Tokens::spaceP12
        + Tokens::spaceP16
        + Tokens::spaceP20
        + Tokens::spaceP4
        + Tokens::spaceP24
        + (2.0F * Tokens::spaceP16);
    m_window.openPopover(
        m_color, width, height, [this](float scale) { return buildColors(scale); }, AppPopover::Side::Above
    );
  }

  std::unique_ptr<Node> MarkupWindow::buildColors(float s) {
    auto card = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * s, .padding = Tokens::spaceP16 * s});
    auto inks = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s});
    const float side = Tokens::spaceP32 * s;
    std::unique_ptr<Flex> row;
    const AnnotationColor now = m_canvas.color();
    for (std::size_t i = 0; i < kInks.size(); ++i) {
      const AnnotationColor color = ink(kInks[i]);
      const bool chosen = color == now;
      auto swatch = ui::inputArea({
          .cursorShape = CursorShape::Pointer,
          .focusable = true,
          .tabStop = true,
          .width = side,
          .height = side,
          .onClick = [this, color](const InputArea::PointerData&) {
            DeferredCall::callLaterIfAlive(m_alive, [this, color] {
              m_canvas.setColor(color);
              m_window.closePopover();
            });
          },
      });
      swatch->addChild(
          ui::box({
              .fill = fixedColorSpec(toColor(color)),
              .border = chosen ? colorSpecFromRole(ColorRole::Accent) : colorSpecFromRole(ColorRole::Separator),
              .borderWidth = (chosen ? 3.0F : 1.0F) * s,
              .radius = side / 2.0F,
              .width = side,
              .height = side,
          })
      );
      if (row == nullptr) {
        row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s});
      }
      row->addChild(std::move(swatch));
      if ((i + 1) % 4 == 0) {
        inks->addChild(std::exchange(row, nullptr));
      }
    }
    card->addChild(std::move(inks));
    auto size = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s});
    size->addChild(
        ui::label({
            .text = tr("size"),
            .fontSize = Tokens::typeBody.size * s,
            .color = colorSpecFromRole(ColorRole::Label2),
            .maxLines = 1,
        })
    );
    size->addChild(
        ui::slider({
            .minValue = kLeastSize,
            .maxValue = kMostSize,
            .step = 0.05,
            .value = m_canvas.size(),
            .trackHeight = 4.0F * s,
            .thumbSize = Tokens::spaceP16 * s,
            .controlHeight = Tokens::spaceP24 * s,
            .onValueChanged = [this](double value) { m_canvas.setSize(value, false); },
            .onDragEnd = [this] { m_canvas.setSize(m_canvas.size(), true); },
        })
    );
    card->addChild(std::move(size));
    return card;
  }

  void MarkupWindow::setLook(const Look& look) {
    if (m_shot->look == look) {
      return;
    }
    m_shot->look = look;
    m_canvas.refresh();
    sync();
  }

  void MarkupWindow::sync() {
    if (m_title == nullptr || m_shot == nullptr) {
      return;
    }
    m_syncing = true;
    m_title->setText(m_shot->title);
    const markup::FrameLayout size = m_canvas.resultSize();
    m_size->setText(std::format("{} × {}", size.width, size.height));
    m_undo->setEnabled(m_canvas.canUndo());
    for (const auto& [tool, button] : m_tools) {
      const bool on = tool == m_canvas.tool() || (tool == AnnotationTool::Rectangle && isShape(m_canvas.tool()));
      button->setVariant(on ? ButtonVariant::Tonal : ButtonVariant::Ghost);
      if (tool == AnnotationTool::Rectangle) {
        button->setGlyph(std::ranges::find(kShapes, m_shape, &Tool::tool)->glyph);
      }
    }
    m_ink->setFill(toColor(m_canvas.color()));
    for (std::size_t i = 0; i < m_rings.size(); ++i) {
      m_rings[i]->setVisible(i == m_shot->look.background);
    }
    m_space->setValue(m_shot->look.space);
    m_corners->setValue(m_shot->look.corners);
    m_shadow->setValue(m_shot->look.shadow);
    m_shapes->setSelectedIndex(static_cast<std::size_t>(m_shot->look.shape));
    m_syncing = false;
    refreshNowThumb();
    m_window.invalidate();
  }

  void MarkupWindow::refreshNowThumb() {
    if (m_nowImage == nullptr) {
      return;
    }
    const auto it = m_shots.find({});
    if (it == m_shots.end()) {
      return;
    }
    const Shot& fresh = *it->second;
    if (fresh.document.interactionOpen()) {
      return;
    }
    const markup::AnnotationRect part = fresh.document.crop().value_or(fresh.whole());
    const float density =
        m_window.surface() != nullptr ? m_window.surface()->renderTarget().renderer().renderScale() : 1.0F;
    const double partWidth = std::max(part.width * fresh.unit, 1.0);
    const double partHeight = std::max(part.height * fresh.unit, 1.0);
    const double scale = std::min(
        1.0,
        density
            * std::max(
                static_cast<double>(m_nowThumbWidth) / partWidth, static_cast<double>(m_nowThumbHeight) / partHeight
            )
    );
    const ThumbKey key{
        .generation = fresh.document.generation(),
        .width = static_cast<int>(std::lround(m_nowThumbWidth * density)),
        .height = static_cast<int>(std::lround(m_nowThumbHeight * density)),
        .scale = scale,
    };
    if (m_nowThumbWant == key || m_nowThumbDone == key) {
      return;
    }
    m_nowThumbWant = key;
    Painter::View view{
        .picture = fresh.picture,
        .marks = fresh.document.annotations(),
        .part = part,
        .unit = fresh.unit,
        .scale = scale,
    };
    m_painter.run([this, key, view = std::move(view), alive = std::weak_ptr<int>(m_alive)]() -> std::function<void()> {
      auto small = std::make_shared<markup::Picture>(paintPart(view));
      return [this, alive, key, small] {
        if (alive.expired() || m_nowThumbWant != key || small->width == 0) {
          return;
        }
        m_nowThumb = std::move(small);
        m_nowThumbDone = key;
        if (m_nowImage == nullptr) {
          return;
        }
        m_window.updateInPlace([this](Renderer& renderer) {
          m_nowImage->setSourceRaw(
              renderer, m_nowThumb->rgba.data(), m_nowThumb->rgba.size(), m_nowThumb->width, m_nowThumb->height,
              m_nowThumb->width * 4, PixmapFormat::RGBA
          );
          m_nowImage->setVisible(true);
        });
      };
    });
  }

  // ---- earlier pictures
  // ----------------------------------------------------------------------------------------------

  void MarkupWindow::readEarlier() {
    if (m_folder.empty()) {
      return;
    }
    m_painter.run([this, folder = m_folder]() -> std::function<void()> {
      return [this, found = earlierPictures(folder, kEarlier)] {
        if (found != m_earlier) {
          m_earlier = found;
          m_window.requestRebuild();
        }
      };
    });
  }

  void MarkupWindow::openShot(const std::filesystem::path& path) {
    m_opening = path;
    if (const auto known = m_shots.find(path); known != m_shots.end()) {
      showShot(*known->second);
      return;
    }
    if (!m_loading.insert(path).second) {
      return;
    }
    m_painter.run([this, path, alive = std::weak_ptr<int>(m_alive)]() -> std::function<void()> {
      auto loaded = loadImageFile(path.string());
      return [this, alive, path,
              picture = std::make_shared<std::expected<LoadedImageFile, std::string>>(std::move(loaded))] {
        if (alive.expired()) {
          return;
        }
        m_loading.erase(path);
        if (!picture->has_value()) {
          std::erase_if(m_earlier, [&path](const EarlierPicture& entry) { return entry.path == path; });
          m_window.requestRebuild();
          return;
        }
        auto known = m_shots.find(path);
        if (known == m_shots.end()) {
          auto shot = std::make_unique<Shot>();
          shot->picture = std::make_shared<const markup::Picture>(markup::Picture{
              .width = (*picture)->width, .height = (*picture)->height, .rgba = std::move((*picture)->rgba)
          });
          shot->unit = unitFor(shot->picture->width, shot->picture->height);
          shot->title = path.stem().string();
          shot->path = path;
          known = m_shots.emplace(path, std::move(shot)).first;
        }
        if (m_opening == path) {
          showShot(*known->second);
        }
      };
    });
  }

  void MarkupWindow::showShot(Shot& shot) {
    if (m_shot == &shot) {
      return;
    }
    m_canvas.settle();
    m_shot = &shot;
    m_window.setTitle(shot.title);
    m_canvas.setShot(&shot);
    // The ring moves to it.
    m_window.requestRebuild();
  }

} // namespace markup_app
