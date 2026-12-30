#include "shell/profile/people_tile.h"

#include "i18n/i18n.h"
#include "render/scene/input_area.h"
#include "tokens/menu.h"
#include "tokens/person.h"
#include "tokens/tile.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

  constexpr float kTile = 56.0F;
  constexpr float kAvatar = 40.0F;
  constexpr float kMore = 36.0F;
  // Over the tiles and the line below the person.
  constexpr int kOutsideZ = 20;
  constexpr int kListZ = 21;

  FontWeight headlineWeight() { return static_cast<FontWeight>(Style::glassWeight(Tokens::typeHeadline.weight)); }

  // A button without a fill of its own: the tile or the list is its ground.
  std::unique_ptr<Button> bareButton(float height, float radius) {
    auto button = std::make_unique<Button>();
    Button::ButtonPalette colors;
    colors.normal = {.bg = clearColorSpec(), .border = clearColorSpec(), .label = colorSpecFromRole(ColorRole::Label1)};
    colors.hover = colors.normal;
    colors.hover.bg = colorSpecFromRole(ColorRole::Fill2);
    colors.pressed = colors.normal;
    colors.pressed.bg = colorSpecFromRole(ColorRole::Fill3);
    colors.disabled = colors.normal;
    button->setCustomPalette(colors);
    button->setRadius(radius);
    button->setControlHeight(height);
    button->setContentAlign(ButtonContentAlign::Start);
    button->setDirection(FlexDirection::Horizontal);
    button->setAlign(FlexAlign::Center);
    return button;
  }

} // namespace

PeopleTile::PeopleTile(
    std::vector<AuthPerson> people, Look look, std::function<void(const AuthPerson&)> pick, std::function<void()> changed
)
    : m_people(std::move(people)), m_look(look), m_pick(std::move(pick)), m_changed(std::move(changed)) {}

std::unique_ptr<Node> PeopleTile::makeAvatar(std::size_t person, float size) {
  auto slot = ui::row({.width = size, .height = size});
  slot->setHitTestVisible(false);
  Shown& shown = m_avatars.emplace_back();
  shown.slot = slot->addChild(std::make_unique<Node>());
  shown.slot->setParticipatesInLayout(false);
  shown.slot->setSize(size, size);
  shown.avatar.build(*shown.slot);
  shown.person = person;
  return slot;
}

std::unique_ptr<Flex> PeopleTile::createTile() {
  const float s = m_look.scale;
  const AuthPerson& person = m_people.front();
  m_avatars.reserve(m_people.size());

  auto first = bareButton(kTile * s, kTile * 0.5F * s);
  first->setPadding(0.0F, Tokens::componentTilePadding * s, 0.0F, Tokens::spaceP8 * s);
  first->setGap(Tokens::spaceP12 * s);
  first->setFlexGrow(1.0F);
  first->addChild(makeAvatar(0, kAvatar * s));
  auto text = ui::column(
      {.align = FlexAlign::Start, .flexGrow = 1.0F},
      ui::label({.text = person.name, .fontSize = Tokens::typeHeadline.size * s, .fontWeight = headlineWeight(),
                 .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1})
  );
  if (person.loggedIn) {
    text->addChild(ui::label({.text = i18n::tr("lockscreen.people.logged-in"),
                              .fontSize = Tokens::typeFootnote.size * s,
                              .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
  }
  text->setHitTestVisible(false);
  first->addChild(std::move(text));
  first->setOnClick([this] { m_pick(m_people.front()); });

  // The look of the menu's own tiles, as a capsule: a person is not one more action.
  auto tile = ui::row(
      {.out = &m_tile, .align = FlexAlign::Center, .fill = colorSpecFromRole(ColorRole::GlassCard, m_look.cardOpacity),
       .radius = kTile * 0.5F * s, .border = colorSpecFromRole(ColorRole::GlassCardEdge), .borderWidth = 0.5F * s,
       .height = kTile * s}
  );
  tile->addChild(std::move(first));
  if (m_people.size() > 1) {
    auto more = bareButton(kMore * s, kMore * 0.5F * s);
    Button::ButtonPalette colors;
    colors.normal = {.bg = colorSpecFromRole(ColorRole::Fill2), .border = clearColorSpec(),
                     .label = colorSpecFromRole(ColorRole::Label1)};
    colors.hover = colors.normal;
    colors.hover.bg = colorSpecFromRole(ColorRole::Fill3);
    colors.pressed = colors.hover;
    colors.disabled = colors.normal;
    more->setCustomPalette(colors);
    more->setPadding(0.0F, Tokens::spaceP8 * s, 0.0F, Tokens::spaceP12 * s);
    more->setGap(Tokens::spaceP4 * s);
    auto label = ui::label({.text = i18n::tr("lockscreen.people.more", "count", m_people.size() - 1),
                            .fontSize = Tokens::typeFootnote.size * s, .fontWeight = headlineWeight(),
                            .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1});
    label->setHitTestVisible(false);
    more->addChild(std::move(label));
    auto chevron = ui::glyph({.out = &m_chevron, .glyph = "chevron-down", .glyphSize = 14.0F * s,
                              .color = colorSpecFromRole(ColorRole::Label1)});
    chevron->setHitTestVisible(false);
    more->addChild(std::move(chevron));
    more->setOnClick([this] { setOpen(!m_open); });
    // As far from the end as from the top and the bottom.
    tile->addChild(ui::row({.paddingH = (kTile - kMore) * 0.5F * s}, std::move(more)));
  }

  return ui::column(
      {.out = &m_column, .align = FlexAlign::Stretch, .gap = Tokens::componentTileGap * s},
      ui::row({.paddingH = Tokens::spaceP4 * s},
              ui::label({.text = i18n::tr("control-center.power-menu.switch-to"),
                         .fontSize = Tokens::typeFootnote.size * s, .fontWeight = headlineWeight(),
                         .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1})),
      std::move(tile),
      ui::column({.align = FlexAlign::Stretch, .paddingV = Tokens::spaceP4 * s, .paddingH = Tokens::spaceP4 * s},
                 ui::separator({.color = colorSpecFromRole(ColorRole::Separator)}))
  );
}

std::unique_ptr<Flex> PeopleTile::makeRow(std::size_t index) {
  const float s = m_look.scale;
  const AuthPerson& person = m_people[index];
  auto button = bareButton(
      Tokens::componentPersonRow * s, Style::scaledRadius(Tokens::radiusR20 - Tokens::componentMenuPadding, s)
  );
  button->setPadding(0.0F, Tokens::spaceP12 * s, 0.0F, Tokens::spaceP8 * s);
  button->setGap(Tokens::spaceP12 * s);
  button->addChild(makeAvatar(index, Tokens::componentPersonAvatar * s));
  auto name = ui::label({.text = person.name, .fontSize = Tokens::typeHeadline.size * s,
                         .fontWeight = headlineWeight(), .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1,
                         .flexGrow = 1.0F});
  name->setHitTestVisible(false);
  button->addChild(std::move(name));
  if (person.loggedIn) {
    auto state = ui::label({.text = i18n::tr("lockscreen.people.logged-in"),
                            .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2),
                            .maxLines = 1});
    state->setHitTestVisible(false);
    button->addChild(std::move(state));
  }
  button->setOnClick([this, index] { m_pick(m_people[index]); });
  button->setFlexGrow(1.0F);
  auto row = ui::row({.align = FlexAlign::Stretch});
  row->addChild(std::move(button));
  return row;
}

void PeopleTile::createList(Flex& host) {
  if (m_people.size() < 2) {
    return;
  }
  const float s = m_look.scale;
  host.addChild(ui::inputArea({.out = &m_outside, .zIndex = kOutsideZ, .visible = false, .participatesInLayout = false,
                               .onClick = [this](const InputArea::PointerData&) { setOpen(false); }}));
  const bool scrolls = m_people.size() - 1 > static_cast<std::size_t>(Tokens::componentPersonRows);
  auto scroll = ui::scrollView({.contentScale = s, .scrollbarVisible = scrolls, .viewportPaddingH = 0.0F,
                                .viewportPaddingV = 0.0F, .flexGrow = 1.0F});
  scroll->content()->setAlign(FlexAlign::Stretch);
  for (std::size_t i = 1; i < m_people.size(); ++i) {
    scroll->content()->addChild(makeRow(i));
  }
  auto list = ui::column(
      {.out = &m_list, .align = FlexAlign::Stretch, .padding = Tokens::componentMenuPadding * s,
       .fill = colorSpecFromRole(ColorRole::Popover), .radius = Style::scaledRadius(Tokens::radiusR20, s),
       .border = colorSpecFromRole(ColorRole::GlassCardEdge), .borderWidth = 0.5F * s, .visible = false,
       .participatesInLayout = false}
  );
  list->setZIndex(kListZ);
  list->setElevation(&Tokens::elevationE3, s);
  list->addChild(std::move(scroll));
  host.addChild(std::move(list));
}

void PeopleTile::setOpen(bool open) {
  open = open && m_list != nullptr;
  if (open == m_open) {
    return;
  }
  m_open = open;
  m_outside->setVisible(open);
  m_list->setVisible(open);
  m_chevron->setGlyph(open ? "chevron-up" : "chevron-down");
  m_changed();
}

float PeopleTile::listHeight() const {
  const auto rows = std::min(m_people.size() - 1, static_cast<std::size_t>(Tokens::componentPersonRows));
  return (static_cast<float>(rows) * Tokens::componentPersonRow + 2.0F * Tokens::componentMenuPadding) * m_look.scale;
}

float PeopleTile::listTop(const Flex& slot) const {
  return slot.y() + m_column->y() + m_tile->y() + m_tile->height() + Tokens::componentTileGap * m_look.scale;
}

float PeopleTile::listBottom(const Flex& slot) const { return m_open ? listTop(slot) + listHeight() : 0.0F; }

void PeopleTile::removeFrom(Flex& host, Flex& slot) {
  if (m_list != nullptr) {
    (void)host.removeChild(m_list);
    (void)host.removeChild(m_outside);
  }
  (void)slot.removeChild(m_column);
}

void PeopleTile::layout(Renderer& renderer, const Flex& slot, const Flex& host) {
  if (m_open) {
    m_outside->setPosition(0.0F, 0.0F);
    m_outside->setFrameSize(host.width(), host.height());
    m_list->setPosition(0.0F, listTop(slot));
    m_list->setSize(host.width(), listHeight());
    m_list->layout(renderer);
  }
  const Color rim = colorForRole(ColorRole::Popover);
  const Color dot = colorForRole(ColorRole::Success);
  for (Shown& shown : m_avatars) {
    shown.avatar.layout(renderer, m_people[shown.person], 0.0F, 0.0F, shown.slot->width(), rim, dot);
  }
}
