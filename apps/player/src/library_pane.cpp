#include "library_pane.h"

#include "clock_text.h"
#include "library_search.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "cover_art.h"
#include "i18n/i18n.h"
#include "music_library.h"
#include "platform/input_events.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/hover_tracker.h"
#include "render/scene/input_area.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/focus_ring.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/controls/virtual_grid_view.h"
#include "ui/controls/virtual_list_view.h"
#include "ui/files/file_cells.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <glib.h>
#include <ranges>
#include <unordered_map>
#include <utility>

namespace {
  constexpr float kTileArt = 160.0F;
  constexpr float kAlbumArt = 200.0F;
  constexpr float kAlbumArtShare = 0.4F; // of a narrow page
  constexpr float kSongArt = 40.0F;      // of a found song
  constexpr float kCardArt = 48.0F;      // of a found album or artist
  constexpr float kCardWidth = 184.0F;   // at least
  constexpr std::size_t kCards = 8;      // in two lines at most; more letters find fewer
  constexpr float kMatchAlpha = 0.20F;   // the accent behind the letters that match, as in Files

  const float& kRowInset = Tokens::spaceP4;       // rulebook 9.7: the selection of a table row
  const float& kTilePadding = Tokens::spaceP8;    // two tiles side by side leave 16 between their covers
  const float& kTextGap = Tokens::spaceP4;

  bool holdsTrack(const MusicLibrary& library, const MusicAlbum& album, std::string_view path) {
    return std::ranges::any_of(album.tracks, [&](std::size_t track) { return library.tracks()[track].path.native() == path; });
  }

  // The text line of every page: rows and the heading start here, and so do the first covers.
  float textLine(float scale) { return (kRowInset + Tokens::componentListRowInset) * scale; }

  void show(Node& node, bool shown) {
    node.setVisible(shown);
    node.setParticipatesInLayout(shown);
  }

  std::unique_ptr<Label> bodyLabel(float scale, ColorRole color, FontWeight weight = FontWeight::Normal) {
    return ui::label({.fontSize = Tokens::typeBody.size * scale, .fontWeight = weight, .color = colorSpecFromRole(color),
                      .maxLines = 1, .ellipsize = TextEllipsize::End});
  }

  std::string songCount(std::size_t count) { return i18n::trp("player.library.song-count", static_cast<long>(count)); }

  std::string escaped(std::string_view text) {
    gchar* out = g_markup_escape_text(text.data(), static_cast<gssize>(text.size()));
    std::string result = out;
    g_free(out);
    return result;
  }

  TextFont tabular() {
    TextFont font;
    font.features = "tnum";
    return font;
  }

  struct CellState {
    bool hovered = false;
    bool selected = false;
    bool ring = false;
  };

  void paintCell(Flex& cell, const CellState& state, float scale) {
    cell.setFill(state.selected ? selectionTint() : state.hovered ? colorSpecFromRole(ColorRole::Fill1) : clearColorSpec());
    cell.setBorder(state.ring ? focusRingColorSpec() : clearColorSpec(), state.ring ? Style::focusRingWidth * scale : 0.0F);
    cell.accessibleState().selected = state.selected;
  }

  // One line of a list: number or playing marker, title, artist, album, and the time or a count at the end. A column of
  // width 0 is not shown.
  class LibraryRow final : public Flex, public HoverTracker {
  public:
    struct Columns {
      float number = 0.0F;
      float artist = 0.0F;
      float album = 0.0F;
      float time = 0.0F; // 0: as wide as its text
      float add = 0.0F;  // the button that puts the song in a playlist
    };
    struct Data {
      std::string number;
      const char* marker = nullptr; // a symbol in place of the number
      std::string markerName;
      std::string_view title;
      std::string_view artist;
      std::string_view album;
      std::string trailing;
      const std::filesystem::path* art = nullptr; // a cover in place of the number
      std::string_view match;                     // the words to mark
      std::function<void(const Node& button)> add;
      // Set for a song that can be dragged to another place, by the handle that takes the number's place under the pointer.
      std::function<void(float sceneY)> grab;
      std::function<void(float sceneY)> drag;
      std::function<void(bool cancelled)> drop;
    };

    explicit LibraryRow(float scale) : m_scale(scale) {
      for (Box*& mark : m_marks) {
        mark = static_cast<Box*>(addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Accent, kMatchAlpha),
                                                   .radius = Style::scaledRadius(Tokens::radiusR4, scale), .visible = false})));
        mark->setParticipatesInLayout(false);
      }
      setDirection(FlexDirection::Horizontal);
      setAlign(FlexAlign::Center);
      setGap(Tokens::spaceP12 * scale);
      setPadding(0.0F, Tokens::componentListRowInset * scale);
      setRadius(Style::scaledRadius(Tokens::componentListRowRadius, scale));
      m_lead = static_cast<Flex*>(addChild(ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End})));
      m_number = add(*m_lead, ColorRole::Label3);
      m_number->setFontFeatures("tnum");
      m_marker = static_cast<Glyph*>(m_lead->addChild(
          ui::glyph({.glyphSize = Tokens::sizeSymbol * scale, .color = colorSpecFromRole(ColorRole::AccentText)})
      ));
      m_lead->addChild(ui::button({.out = &m_grip, .glyph = std::string("grip-vertical"), .glyphSize = Tokens::sizeSymbolInline * scale,
                                   .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("player.playlist.move-hint"), .width = side(scale),
                                   .height = side(scale), .visible = false, .participatesInLayout = false}));
      m_grip->setTabStop(false); // Alt+Up and Alt+Down on the row do it for the keyboard
      m_grip->setCursorShape(::CursorShape::Grab);
      m_grip->setOnPress([this](float, float localY, bool pressed) {
        if (pressed && m_onGrab) {
          m_dragging = true;
          m_onGrab(sceneY(localY));
        } else {
          endDrag(false);
        }
      });
      m_grip->setOnPointerMotion([this](float, float localY) {
        if (m_dragging && m_onDrag) {
          m_onDrag(sceneY(localY));
        }
      });
      m_grip->inputArea()->setOnCancel([this] { endDrag(true); });
      m_title = add(*this, ColorRole::Label1);
      m_title->setFlexGrow(1.0F);
      m_artist = add(*this, ColorRole::Label2);
      m_album = add(*this, ColorRole::Label2);
      const float round = side(scale);
      m_addPlace = static_cast<Flex*>(addChild(ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center})));
      m_addPlace->addChild(ui::button({.out = &m_add, .glyph = std::string("plus"), .glyphSize = Tokens::sizeSymbolInline * scale,
                                       .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("player.playlist.add-to"),
                                       .radius = round / 2.0F, .width = round, .height = round,
                                       .onClick = [this] {
                                         if (const auto run = m_onAdd) {
                                           run(*m_add);
                                         }
                                       }}));
      m_add->setTabStop(false); // the row's menu has it for the keyboard
      m_trailing = add(*this, ColorRole::Label2);
      m_trailing->setFontFeatures("tnum");
      m_trailing->setTextAlign(TextAlign::End);
      accessibleState().role = AccessibleRole::ListItem;
    }

    void bind(Renderer& renderer, const Data& data, const Columns& columns, const CellState& state) {
      m_state = state;
      m_onAdd = data.add;
      m_onGrab = data.grab;
      m_onDrag = data.drag;
      m_onDrop = data.drop;
      m_hasNumber = data.art == nullptr && data.marker == nullptr;
      show(*m_addPlace, columns.add > 0.0F);
      m_addPlace->setMinWidth(columns.add);
      m_addPlace->setMaxWidth(columns.add);
      paint();
      accessibleState().name = data.title;
      accessibleState().description = !data.markerName.empty() ? data.markerName : std::string(data.artist);
      show(*m_lead, columns.number > 0.0F);
      m_lead->setMinWidth(columns.number);
      m_lead->setMaxWidth(columns.number);
      const bool art = data.art != nullptr;
      if (art && m_art == nullptr) {
        m_art = static_cast<CoverArt*>(m_lead->addChild(std::make_unique<CoverArt>(m_scale)));
      }
      if (m_art != nullptr) {
        show(*m_art, art);
        if (art) {
          m_art->show(renderer, *data.art, kSongArt * m_scale);
        }
      }
      show(*m_marker, !art && data.marker != nullptr);
      m_title->setColor(colorSpecFromRole(art && data.marker != nullptr ? ColorRole::AccentText : ColorRole::Label1));
      m_number->setText(data.number);
      if (data.marker != nullptr) {
        m_marker->setGlyph(data.marker);
      }
      column(*m_artist, columns.artist);
      column(*m_album, columns.album);
      const std::array<std::string_view, 3> texts{data.title, data.artist, data.album};
      for (std::size_t i = 0; i < texts.size(); ++i) {
        write(i, texts[i], data.match);
      }
      m_trailing->setText(data.trailing);
      show(*m_trailing, !data.trailing.empty() || columns.time > 0.0F);
      if (columns.time > 0.0F) {
        m_trailing->setMinWidth(columns.time);
        m_trailing->setMaxWidth(columns.time);
      }
    }

    // The list calls the row under the pointer hovered; the pointer on the button inside it leaves the list's row.
    void hoverMoved(InputArea* area) override {
      m_inside = area != nullptr;
      paint();
    }

  protected:
    void doLayout(Renderer& renderer) override {
      Flex::doLayout(renderer);
      for (std::size_t i = 0; i < m_marks.size(); ++i) {
        placeMark(renderer, i);
      }
    }

  private:
    struct Match {
      std::string before;
      std::string text; // empty: none
    };

    Label* add(Flex& parent, ColorRole color) { return static_cast<Label*>(parent.addChild(bodyLabel(m_scale, color))); }

    void paint() {
      CellState state = m_state;
      state.hovered = state.hovered || m_inside;
      paintCell(*this, state, m_scale);
      m_add->setVisible(state.hovered || state.ring);
      const bool grip = m_onGrab && m_hasNumber && (state.hovered || state.ring || m_dragging);
      show(*m_grip, grip);
      show(*m_number, m_hasNumber && !grip);
    }

    [[nodiscard]] static float side(float scale) { return Tokens::sizeControlS * scale; }

    [[nodiscard]] float sceneY(float localY) const {
      float x = 0.0F;
      float y = 0.0F;
      Node::mapToScene(m_grip, 0.0F, localY, x, y);
      return y;
    }

    void endDrag(bool cancelled) {
      if (!std::exchange(m_dragging, false)) {
        return;
      }
      if (const auto run = m_onDrop) {
        run(cancelled); // it may replace this row
      }
    }

    static void column(Label& label, float width) {
      show(label, width > 0.0F);
      if (width > 0.0F) {
        label.setMinWidth(width);
        label.setMaxWidth(width);
      }
    }

    [[nodiscard]] Label& label(std::size_t i) const { return i == 0 ? *m_title : i == 1 ? *m_artist : *m_album; }

    void write(std::size_t i, std::string_view text, std::string_view query) {
      Match& match = m_matches[i];
      match = {};
      if (!query.empty() && g_utf8_validate(text.data(), static_cast<gssize>(text.size()), nullptr)) {
        const auto [from, to] = searchMatch(text, query);
        match = {.before = std::string(text.substr(0, from)), .text = std::string(text.substr(from, to - from))};
      }
      label(i).setUseMarkup(!match.text.empty());
      if (match.text.empty()) {
        label(i).setText(text);
      } else {
        label(i).setText(std::format("{}<span weight=\"500\">{}</span>{}", escaped(match.before), escaped(match.text),
                                     escaped(text.substr(match.before.size() + match.text.size()))));
      }
    }

    void placeMark(Renderer& renderer, std::size_t i) {
      const Match& match = m_matches[i];
      const Label& text = label(i);
      Box& mark = *m_marks[i];
      mark.setVisible(!match.text.empty() && text.visible());
      if (!mark.visible()) {
        return;
      }
      TextFont font = text.font();
      const float size = text.fontSize();
      const float before = match.before.empty() ? 0.0F : renderer.measureText(match.before, size, font).width;
      font.weight = FontWeight::Medium;
      const float width = renderer.measureText(match.text, size, font).width;
      // Letters that the end of the column cuts off have no mark.
      mark.setVisible(before + width <= text.width() + 0.5F && !(text.ellipsized() && before + width + size > text.width()));
      const float height = Tokens::spaceP20 * m_scale;
      const float pad = 1.0F * m_scale;
      mark.setPosition(text.x() + text.textBaseX() + before - pad, std::round(text.y() + (text.height() - height) / 2.0F));
      mark.setSize(width + 2.0F * pad, height);
    }

    float m_scale;
    std::array<Box*, 3> m_marks{};
    std::array<Match, 3> m_matches;
    Flex* m_lead = nullptr;
    CoverArt* m_art = nullptr;
    Label* m_number = nullptr;
    Glyph* m_marker = nullptr;
    Label* m_title = nullptr;
    Label* m_artist = nullptr;
    Label* m_album = nullptr;
    Label* m_trailing = nullptr;
    Flex* m_addPlace = nullptr;
    Button* m_add = nullptr;
    std::function<void(const Node&)> m_onAdd;
    Button* m_grip = nullptr;
    std::function<void(float)> m_onGrab;
    std::function<void(float)> m_onDrag;
    std::function<void(bool)> m_onDrop;
    bool m_dragging = false;
    bool m_hasNumber = false;
    CellState m_state;
    bool m_inside = false;
  };

  class AlbumTile final : public Flex {
  public:
    explicit AlbumTile(float scale) : m_scale(scale) {
      setDirection(FlexDirection::Vertical);
      setAlign(FlexAlign::Start);
      setGap(kTextGap * scale);
      setPadding(kTilePadding * scale);
      setRadius(Style::scaledRadius(Tokens::radiusR8 + kTilePadding, scale));
      m_art = static_cast<CoverArt*>(addChild(std::make_unique<CoverArt>(scale)));
      m_title = static_cast<Label*>(addChild(bodyLabel(scale, ColorRole::Label1, FontWeight::SemiBold)));
      m_title->setLineHeight(Tokens::typeBody.line * scale);
      m_artist = static_cast<Label*>(addChild(bodyLabel(scale, ColorRole::Label2)));
      m_artist->setFontSize(Tokens::typeFootnote.size * scale);
      m_artist->setLineHeight(Tokens::typeFootnote.line * scale);
      for (Label* label : {m_title, m_artist}) {
        label->setMinWidth(kTileArt * scale);
        label->setMaxWidth(kTileArt * scale);
      }
      accessibleState().role = AccessibleRole::ListItem;
    }

    [[nodiscard]] static float cellWidth(float scale) { return (kTileArt + 2.0F * kTilePadding) * scale; }
    [[nodiscard]] static float cellHeight(const Renderer& renderer, float scale) {
      const auto line = [&](float height) { return std::round(height * scale * renderer.textScale()); };
      return std::ceil((kTileArt + 2.0F * (kTilePadding + kTextGap)) * scale + line(Tokens::typeBody.line) + line(Tokens::typeFootnote.line));
    }

    void bind(Renderer& renderer, const MusicAlbum& album, const CellState& state, float pressScale) {
      paintCell(*this, state, m_scale);
      accessibleState().name = album.title;
      accessibleState().description = album.artist;
      setTransformOrigin(width() / 2.0F, height() / 2.0F);
      setScale(pressScale);
      m_art->show(renderer, album.art, kTileArt * m_scale);
      m_title->setText(album.title);
      m_artist->setText(album.artist);
    }

  private:
    float m_scale;
    CoverArt* m_art = nullptr;
    Label* m_title = nullptr;
    Label* m_artist = nullptr;
  };
// The first cover among a playlist's first songs stands for the list.
std::filesystem::path coverOf(const MusicLibrary& library, const MusicPlaylist& playlist) {
  constexpr std::size_t kSongs = 12;
  for (const std::filesystem::path& entry : playlist.entries | std::views::take(kSongs)) {
    const auto album = std::ranges::find_if(library.albums(), [&](const MusicAlbum& a) {
      return !a.art.empty() && std::ranges::any_of(a.tracks, [&](std::size_t track) { return library.tracks()[track].path == entry; });
    });
    if (album != library.albums().end()) {
      return album->art;
    }
  }
  return {};
}

} // namespace

struct LibraryPane::Heading {
  std::string title;
  std::string detail;
  bool album = false; // with the cover, Play and Shuffle; a playlist too
  bool collect = false; // with the button that puts all of it in a playlist
  std::filesystem::path art;
  std::size_t tracks = 0;
  struct Card {
    LibraryPage page;
    std::string title;
    std::string detail;
    std::filesystem::path art;
    bool artist = false;
  };
  std::vector<Card> cards; // Search: the albums, artists and playlists found
};

class LibraryPane::HeadingNode final : public Flex {
public:
  HeadingNode(const LibraryPane& pane, float paddingH) : m_heading(*pane.m_heading), m_scale(pane.m_scale) {
    const float s = m_scale;
    setPadding(0.0F, paddingH, Tokens::spaceP12 * s, paddingH);
    auto title = ui::label({.text = m_heading.title, .fontSize = Tokens::typeTitle2.size * s,
                            .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label1),
                            .maxLines = m_heading.album ? 2 : 1, .ellipsize = TextEllipsize::End});
    auto detail = bodyLabel(s, ColorRole::Label2);
    detail->setText(m_heading.detail);
    if (!m_heading.cards.empty()) {
      setDirection(FlexDirection::Vertical);
      setAlign(FlexAlign::Stretch);
      setGap(Tokens::spaceP12 * s);
      addChild(std::move(title));
      auto cards = ui::row({.align = FlexAlign::Start, .wrap = true, .gap = Tokens::spaceP12 * s});
      for (const Heading::Card& card : m_heading.cards) {
        cards->addChild(buildCard(card, pane.m_host.open));
      }
      addChild(std::move(cards));
      if (!pane.m_rows.empty()) {
        auto songs = bodyLabel(s, ColorRole::Label2, FontWeight::SemiBold);
        songs->setFontSize(Tokens::typeFootnote.size * s);
        songs->setText(i18n::tr("player.library.songs"));
        addChild(std::move(songs));
      }
      return;
    }
    if (!m_heading.album) {
      setDirection(FlexDirection::Vertical);
      setAlign(FlexAlign::Stretch);
      setGap(kTextGap * s);
      addChild(std::move(title));
      if (!m_heading.detail.empty()) {
        addChild(std::move(detail));
      }
      return;
    }
    setDirection(FlexDirection::Horizontal);
    setAlign(FlexAlign::End);
    setGap(Tokens::spaceP16 * s);
    m_art = static_cast<CoverArt*>(addChild(std::make_unique<CoverArt>(s)));
    auto info = ui::column({.align = FlexAlign::Start, .gap = kTextGap * s, .flexGrow = 1.0F});
    info->addChild(std::move(title));
    info->addChild(std::move(detail));
    auto actions = ui::row({.align = FlexAlign::Center, .wrap = true, .gap = Tokens::spaceP8 * s});
    const auto button = [&](const char* key, const char* glyph, ButtonVariant variant, std::function<void()> onClick) {
      actions->addChild(ui::button({.text = i18n::tr(key), .glyph = std::string(glyph), .fontSize = Tokens::typeBody.size * s,
                                    .glyphSize = Tokens::sizeSymbol * s, .controlHeight = Tokens::componentButtonHeightM * s,
                                    .enabled = m_heading.tracks > 0, .variant = variant,
                                    .paddingH = Tokens::componentButtonInsetM * s, .gap = Tokens::componentButtonGap * s,
                                    .radius = Style::scaledRadius(Tokens::componentButtonRadius, s),
                                    .onClick = std::move(onClick)}));
    };
    button("player.library.play", "player-play", ButtonVariant::Primary, [play = pane.m_host.play] { play(0); });
    button("player.library.shuffle", "arrows-shuffle", ButtonVariant::Default, pane.m_host.shuffle);
    if (m_heading.collect) {
      const float side = Tokens::componentButtonHeightM * s;
      Button* plus = nullptr;
      auto node = ui::button({.out = &plus, .glyph = std::string("plus"), .glyphSize = Tokens::sizeSymbol * s, .variant = ButtonVariant::Ghost,
                              .tooltip = i18n::tr("player.playlist.add-to"),
                              .radius = Style::scaledRadius(Tokens::componentButtonRadius, s), .width = side, .height = side});
      plus->setOnClick([plus, collect = pane.m_host.collect] { collect(std::nullopt, *plus); });
      actions->addChild(std::move(node));
    }
    info->addChild(std::move(actions));
    addChild(std::move(info));
  }

  // The size of the cover follows the page's width; `renderer` null keeps the picture unloaded.
  void fitArt(Renderer* renderer, float width) {
    const float room = std::max(0.0F, width - paddingLeft() - paddingRight());
    fitCards(renderer, room);
    if (m_art == nullptr) {
      return;
    }
    const float size = std::round(std::min(kAlbumArt * m_scale, room * kAlbumArtShare));
    if (renderer != nullptr) {
      m_art->show(*renderer, m_heading.art, size);
    } else {
      m_art->setSize(size, size);
    }
  }

private:
  struct CardNodes {
    Button* root = nullptr;
    CoverArt* art = nullptr;
    std::array<Label*, 2> texts{};
  };

  std::unique_ptr<Node> buildCard(const Heading::Card& card, const std::function<void(LibraryPage)>& open) {
    const float s = m_scale;
    CardNodes nodes;
    auto root = ui::button({.out = &nodes.root, .contentAlign = ButtonContentAlign::Start, .variant = ButtonVariant::Default,
                            .padding = kTilePadding * s, .gap = Tokens::spaceP12 * s,
                            .radius = Style::scaledRadius(Tokens::radiusR8 + kTilePadding, s),
                            .onClick = [open, page = card.page] { open(page); }});
    nodes.art = static_cast<CoverArt*>(root->addChild(std::make_unique<CoverArt>(s, card.artist)));
    auto texts = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP2 * s});
    auto title = bodyLabel(s, ColorRole::Label1, FontWeight::SemiBold);
    title->setText(card.title);
    auto detail = bodyLabel(s, ColorRole::Label2);
    detail->setFontSize(Tokens::typeFootnote.size * s);
    detail->setText(card.detail);
    nodes.texts = {static_cast<Label*>(texts->addChild(std::move(title))), static_cast<Label*>(texts->addChild(std::move(detail)))};
    root->addChild(std::move(texts));
    root->accessibleState().name = card.title;
    root->accessibleState().description = card.detail;
    m_cards.push_back(nodes);
    return root;
  }

  // As many cards in a line as fit, all as wide; what does not fit in two lines is left out.
  void fitCards(Renderer* renderer, float room) {
    if (m_cards.empty() || room <= 0.0F) {
      return;
    }
    const float gap = Tokens::spaceP12 * m_scale;
    const auto columns = static_cast<std::size_t>(std::clamp((room + gap) / (kCardWidth * m_scale + gap), 1.0F, 4.0F));
    const float width = std::floor((room - gap * static_cast<float>(columns - 1)) / static_cast<float>(columns));
    const float art = kCardArt * m_scale;
    for (std::size_t i = 0; i < m_cards.size(); ++i) {
      const CardNodes& card = m_cards[i];
      show(*card.root, i < 2 * columns);
      card.root->setMinWidth(width);
      card.root->setMaxWidth(width);
      if (renderer != nullptr) {
        card.art->show(*renderer, m_heading.cards[i].art, art);
      } else {
        card.art->setSize(art, art);
      }
      for (Label* text : card.texts) {
        text->setMaxWidth(std::max(0.0F, width - art - (2.0F * kTilePadding + Tokens::spaceP12) * m_scale));
      }
    }
  }

  const Heading& m_heading;
  float m_scale;
  CoverArt* m_art = nullptr;
  std::vector<CardNodes> m_cards;
};

// A pooled item of the list: the heading for item 0, a row for the others. Each part is made at its first use.
class LibraryPane::ListItem final : public Node {
public:
  void bindHeading(Renderer& renderer, const LibraryPane& pane, float width) {
    if (m_heading == nullptr) {
      m_heading = static_cast<HeadingNode*>(addChild(std::make_unique<HeadingNode>(pane, textLine(pane.m_scale))));
    }
    swap(m_heading, m_row);
    m_heading->fitArt(&renderer, width);
    m_heading->setSize(width, height());
  }

  LibraryRow& row(float scale, float width) {
    if (m_row == nullptr) {
      m_row = static_cast<LibraryRow*>(addChild(std::make_unique<LibraryRow>(scale)));
    }
    swap(m_row, m_heading);
    const float inset = kRowInset * scale;
    m_row->setPosition(inset, 0.0F);
    m_row->setSize(std::max(0.0F, width - 2.0F * inset), height());
    return *m_row;
  }

private:
  static void swap(Node* shown, Node* hidden) {
    shown->setVisible(true);
    if (hidden != nullptr) {
      hidden->setVisible(false);
    }
  }

  HeadingNode* m_heading = nullptr;
  LibraryRow* m_row = nullptr;
};

class LibraryPane::Rows final : public VirtualListAdapter {
public:
  explicit Rows(LibraryPane& pane) : m_pane(pane) {}

  [[nodiscard]] std::size_t itemCount() const override { return m_pane.m_rows.size() + 1; }
  [[nodiscard]] std::uint64_t itemRevision(std::size_t index) const override {
    if (index == 0) {
      return 0;
    }
    const bool cursor = m_pane.m_place->cursor == index - 1;
    const bool playing = m_pane.m_rows[index - 1].playing;
    return static_cast<std::uint64_t>(playing) | static_cast<std::uint64_t>(playing && m_pane.m_paused) << 1U
        | static_cast<std::uint64_t>(cursor) << 2U | static_cast<std::uint64_t>(cursor && m_pane.m_ring) << 3U;
  }
  [[nodiscard]] bool itemInteractive(std::size_t index) const override { return index > 0; }
  [[nodiscard]] float measureItem(Renderer& renderer, std::size_t index, float width) override {
    if (index > 0) {
      return m_pane.rowHeight();
    }
    m_pane.m_headingHeight = m_pane.headingHeight(renderer, width);
    return m_pane.m_headingHeight;
  }
  [[nodiscard]] std::unique_ptr<Node> createItem() override { return std::make_unique<ListItem>(); }
  void bindItem(Renderer& renderer, Node& item, std::size_t index, float width, bool hovered) override;
  void onActivate(std::size_t index) override {
    m_pane.setCursor(index - 1, false);
    m_pane.activate(index - 1);
  }
  [[nodiscard]] bool hasItemMenu() const override {
    return m_pane.listsSongs() || m_pane.m_page.kind == LibraryPage::Kind::Playlists;
  }
  void onItemMenu(std::size_t index, float sceneX, float sceneY) override {
    if (index > 0) {
      m_pane.setCursor(index - 1, false);
      m_pane.m_host.menu(index - 1, sceneX, sceneY);
    }
  }

private:
  [[nodiscard]] LibraryRow::Columns columns(Renderer& renderer, float width) const;

  LibraryPane& m_pane;
};

LibraryRow::Columns LibraryPane::Rows::columns(Renderer& renderer, float width) const {
  using Kind = LibraryPage::Kind;
  const Kind kind = m_pane.m_page.kind;
  const bool search = kind == Kind::Search;
  if (kind != Kind::Songs && kind != Kind::Album && kind != Kind::Playlist && !search) {
    return {};
  }
  const float s = m_pane.m_scale;
  const auto textWidth = [&](const std::string& text) {
    return std::ceil(renderer.measureText(text, Tokens::typeBody.size * s, tabular()).width);
  };
  LibraryRow::Columns out{.number = search ? kSongArt * s : std::max(Tokens::spaceP24 * s, textWidth(std::to_string(m_pane.m_lastNumber))),
                          .time = textWidth(clock(m_pane.m_longest)), .add = Tokens::sizeControlS * s};
  const float gap = Tokens::spaceP12 * s;
  float room = width - 2.0F * textLine(s) - out.number - out.time - out.add - 3.0F * gap - Tokens::componentFilesNameMin * s;
  // The title keeps its least width: the artist comes back first, then the album.
  const float column = Tokens::componentFilesColumnArtist * s;
  if (m_pane.m_artists && room >= column + gap) {
    out.artist = column;
    room -= column + gap;
  }
  if (kind != Kind::Album && room >= column + gap) {
    out.album = column;
  }
  return out;
}

void LibraryPane::Rows::bindItem(Renderer& renderer, Node& item, std::size_t index, float width, bool hovered) {
  auto& node = static_cast<ListItem&>(item);
  if (index == 0) {
    node.bindHeading(renderer, m_pane, width);
    return;
  }
  const Row& row = m_pane.m_rows[index - 1];
  LibraryRow::Data data{.title = m_pane.nameOf(row)};
  if (row.number > 0) {
    data.number = std::to_string(row.number);
  }
  if (row.playing) {
    data.marker = m_pane.m_paused ? "player-pause" : "volume";
    data.markerName = i18n::tr(m_pane.m_paused ? "player.library.paused" : "player.library.playing");
  }
  if (const MusicTrack* track = m_pane.trackOf(row)) {
    data.artist = track->artist;
    data.album = track->album;
    data.trailing = clock(track->duration);
    if (m_pane.m_page.kind == LibraryPage::Kind::Search) {
      static const std::filesystem::path kNoArt;
      const auto& albums = m_pane.m_library.albums();
      data.art = row.target < albums.size() ? &albums[row.target].art : &kNoArt;
      data.match = m_pane.m_page.key;
    }
  } else if (m_pane.m_page.kind == LibraryPage::Kind::Playlists && row.target < m_pane.m_library.playlists().size()) {
    data.trailing = songCount(m_pane.m_library.playlists()[row.target].entries.size());
  }
  if (m_pane.listsSongs()) {
    data.add = [this, index](const Node& button) { m_pane.m_host.collect(index - 1, button); };
  }
  if (m_pane.m_page.kind == LibraryPage::Kind::Playlist && m_pane.m_rows.size() > 1) {
    data.grab = [this, index](float sceneY) { m_pane.grab(index - 1, sceneY); };
    data.drag = [this](float sceneY) { m_pane.drag(sceneY); };
    data.drop = [this](bool cancelled) {
      if (cancelled) {
        m_pane.endDrag();
      } else {
        m_pane.drop();
      }
    };
  }
  const bool cursor = m_pane.m_place->cursor == index - 1;
  node.row(m_pane.m_scale, width)
      .bind(renderer, data, columns(renderer, width), {.hovered = hovered, .selected = cursor, .ring = cursor && m_pane.m_ring});
}

LibraryPage albumPage(const MusicLibrary& library, const MusicAlbum& album) {
  return {.kind = LibraryPage::Kind::Album, .key = library.tracks()[album.tracks.front()].path.native()};
}

std::optional<std::size_t> pageIndex(const MusicLibrary& library, const LibraryPage& page) {
  const auto indexIn = [](const auto& items, const auto& matches) -> std::optional<std::size_t> {
    const auto it = std::ranges::find_if(items, matches);
    return it != items.end() ? std::optional(static_cast<std::size_t>(it - items.begin())) : std::nullopt;
  };
  switch (page.kind) {
  case LibraryPage::Kind::Album:
    return indexIn(library.albums(), [&](const MusicAlbum& album) { return holdsTrack(library, album, page.key); });
  case LibraryPage::Kind::Artist:
    return indexIn(library.albums(), [&](const MusicAlbum& album) { return album.artist == page.key; });
  case LibraryPage::Kind::Playlist:
    return indexIn(library.playlists(), [&](const MusicPlaylist& list) { return list.file.native() == page.key; });
  case LibraryPage::Kind::Albums:
  case LibraryPage::Kind::Artists:
  case LibraryPage::Kind::Songs:
  case LibraryPage::Kind::Playlists:
  case LibraryPage::Kind::Search: break;
  }
  return 0;
}

class LibraryPane::Tiles final : public VirtualGridAdapter {
public:
  explicit Tiles(LibraryPane& pane) : m_pane(pane) {}

  [[nodiscard]] std::size_t itemCount() const override { return m_pane.m_rows.size(); }
  [[nodiscard]] std::unique_ptr<Node> createTile() override { return std::make_unique<AlbumTile>(m_pane.m_scale); }
  void bindTile(Node& tile, std::size_t index, bool /*selected*/, bool hovered) override {
    const MusicAlbum* album = m_pane.albumOf(m_pane.m_rows[index]);
    if (album == nullptr || m_pane.m_renderer == nullptr) {
      return;
    }
    const bool cursor = m_pane.m_place->cursor == index;
    static_cast<AlbumTile&>(tile).bind(*m_pane.m_renderer, *album,
                                       {.hovered = hovered, .selected = cursor, .ring = cursor && m_pane.m_ring},
                                       m_pane.m_pressed == index ? m_pane.m_pressScale : 1.0F);
  }
  [[nodiscard]] std::string itemTooltip(std::size_t index) const override {
    const MusicAlbum* album = index < m_pane.m_rows.size() ? m_pane.albumOf(m_pane.m_rows[index]) : nullptr;
    return album != nullptr ? album->title : std::string();
  }
  bool onPointerPress(std::size_t index, float, float, float, float) override {
    m_press = index;
    m_pane.setCursor(index, false);
    m_pane.press(index);
    return true;
  }
  bool onPointerDrag(std::optional<std::size_t> index, float, float, float, float) override {
    if (index != m_press) {
      m_pane.press(std::nullopt);
    }
    return false;
  }
  PointerReleaseResult onPointerRelease(std::optional<std::size_t> index) override {
    m_pane.press(std::nullopt);
    const auto pressed = std::exchange(m_press, std::nullopt);
    return {.activateIndex = index == pressed ? pressed : std::nullopt};
  }
  void onPointerCancel() override {
    m_press.reset();
    m_pane.press(std::nullopt);
  }
  void onActivate(std::size_t index) override { m_pane.activate(index); }
  [[nodiscard]] std::unique_ptr<Node> createSectionHeader() override {
    return std::make_unique<HeadingNode>(m_pane, kTilePadding * m_pane.m_scale);
  }

private:
  LibraryPane& m_pane;
  std::optional<std::size_t> m_press;
};

LibraryPane::LibraryPane(
    const MusicLibrary& library, LibraryPage page, std::shared_ptr<LibraryPlace> place, Host host, float scale
)
    : m_library(library), m_page(std::move(page)), m_index(pageIndex(library, m_page)), m_place(std::move(place)),
      m_host(std::move(host)), m_scale(scale), m_heading(std::make_unique<Heading>()) {
  buildRows();
  restoreCursor();
  m_headingProbe = std::make_unique<HeadingNode>(
      *this, m_page.kind != LibraryPage::Kind::Albums && m_page.kind != LibraryPage::Kind::Artist ? textLine(scale) : kTilePadding * scale
  );
  const bool albums = m_page.kind == LibraryPage::Kind::Albums || m_page.kind == LibraryPage::Kind::Artist;
  if (albums && !m_rows.empty()) {
    buildGrid();
  } else {
    buildList();
  }
  // A running scan replaces the page when it ends: until then nothing is known to be missing.
  if (m_rows.empty() && m_heading->cards.empty() && !m_library.scanning()) {
    buildEmpty();
  }
}

LibraryPane::~LibraryPane() = default;

void LibraryPane::buildEmpty() {
  const char* glyph = "music";
  const char* title = "player.library.empty.music";
  const char* hint = "player.library.empty.music-hint";
  if (m_page.kind == LibraryPage::Kind::Search) {
    m_empty = addChild(ui::emptyState({.glyph = "search", .title = i18n::tr("player.search.nothing"),
                                       .body = i18n::tr("player.search.nothing-hint", "query", m_page.key), .scale = m_scale}));
    return;
  }
  if (m_page.kind == LibraryPage::Kind::Playlists) {
    glyph = "playlist";
    title = "player.library.empty.playlists";
    hint = "player.library.empty.playlists-hint";
  } else if (m_page.kind == LibraryPage::Kind::Playlist) {
    glyph = "playlist";
    title = "player.library.empty.songs";
    hint = "player.playlist.empty-hint";
  } else if (!m_library.songs().empty()) {
    const bool artists = m_page.kind == LibraryPage::Kind::Artists;
    glyph = artists ? "microphone-2" : "disc";
    title = artists ? "player.library.empty.artists" : "player.library.empty.albums";
    hint = "player.library.empty.untagged-hint";
  }
  m_empty = addChild(ui::emptyState({.glyph = glyph, .title = i18n::tr(title),
                                     .body = hint != nullptr ? i18n::tr(hint) : std::string(), .scale = m_scale}));
}

void LibraryPane::buildRows() {
  const auto& tracks = m_library.tracks();
  const auto& albums = m_library.albums();
  const auto& playlists = m_library.playlists();
  const auto addTrack = [&](std::size_t track, int number) {
    m_rows.push_back({.track = track, .number = number});
    m_lastNumber = std::max(m_lastNumber, number);
    if (track < tracks.size()) {
      m_longest = std::max(m_longest, tracks[track].duration);
    }
  };
  switch (m_page.kind) {
  case LibraryPage::Kind::Albums:
  case LibraryPage::Kind::Artist:
    m_heading->title = m_page.kind == LibraryPage::Kind::Albums ? i18n::tr("player.library.albums") : m_page.key;
    for (std::size_t a = 0; a < albums.size(); ++a) {
      if (m_page.kind == LibraryPage::Kind::Albums || albums[a].artist == m_page.key) {
        m_rows.push_back({.target = a});
      }
    }
    break;
  case LibraryPage::Kind::Artists: {
    m_heading->title = i18n::tr("player.library.artists");
    std::vector<std::string> artists;
    artists.reserve(albums.size());
    for (const MusicAlbum& album : albums) {
      artists.push_back(album.artist);
    }
    std::ranges::sort(artists);
    const auto repeated = std::ranges::unique(artists);
    artists.erase(repeated.begin(), repeated.end());
    for (std::string& artist : artists) {
      m_rows.push_back({.name = std::move(artist)});
    }
    break;
  }
  case LibraryPage::Kind::Search: {
    const LibraryHits hits = m_library.search(m_page.key);
    m_heading->title = hits.count() == 0 ? i18n::tr("player.search.title")
                                         : i18n::trp("player.search.found", static_cast<long>(hits.count()), "query", m_page.key);
    m_artists = true;
    auto& cards = m_heading->cards;
    // The artists first: there are few, and all of an artist's albums match with them.
    for (const LibraryHits::Artist& artist : hits.artists) {
      if (cards.size() < kCards / 2) {
        cards.push_back({.page = {.kind = LibraryPage::Kind::Artist, .key = artist.name}, .title = artist.name,
                         .detail = i18n::trp("player.search.artist", static_cast<long>(artist.albums)),
                         .art = albums[artist.firstAlbum].art, .artist = true});
      }
    }
    for (const std::size_t p : hits.playlists) {
      if (cards.size() < kCards - 2) {
        cards.push_back({.page = {.kind = LibraryPage::Kind::Playlist, .key = playlists[p].file.native()}, .title = playlists[p].name,
                         .detail = i18n::trp("player.search.playlist", static_cast<long>(playlists[p].entries.size())),
                         .art = coverOf(m_library, playlists[p])});
      }
    }
    for (const std::size_t a : hits.albums) {
      if (cards.size() < kCards) {
        cards.push_back({.page = albumPage(m_library, albums[a]), .title = albums[a].title, .detail = albums[a].artist, .art = albums[a].art});
      }
    }
    std::vector<std::size_t> albumOfTrack(tracks.size(), albums.size());
    for (std::size_t a = 0; a < albums.size(); ++a) {
      for (const std::size_t track : albums[a].tracks) {
        albumOfTrack[track] = a;
      }
    }
    m_rows.reserve(hits.songs.size());
    for (const std::size_t track : hits.songs) {
      addTrack(track, 0);
      m_rows.back().target = albumOfTrack[track];
    }
    break;
  }
  case LibraryPage::Kind::Songs:
    m_heading->title = i18n::tr("player.library.songs");
    m_heading->detail = songCount(m_library.songs().size());
    m_artists = true;
    m_rows.reserve(m_library.songs().size());
    for (const std::size_t track : m_library.songs()) {
      addTrack(track, static_cast<int>(m_rows.size()) + 1);
    }
    break;
  case LibraryPage::Kind::Playlists:
    m_heading->title = i18n::tr("player.library.playlists");
    for (std::size_t p = 0; p < playlists.size(); ++p) {
      m_rows.push_back({.target = p, .name = playlists[p].name});
    }
    break;
  case LibraryPage::Kind::Album: {
    if (!m_index.has_value()) {
      break;
    }
    const MusicAlbum& album = albums[*m_index];
    *m_heading = {.title = album.title,
                  .detail = std::format("{}{}{} · {}", album.artist, album.year.empty() ? "" : " · ", album.year,
                                        songCount(album.tracks.size())),
                  .album = true, .collect = true, .art = album.art, .tracks = album.tracks.size()};
    for (const std::size_t track : album.tracks) {
      const int number = track < tracks.size() ? tracks[track].track : 0;
      addTrack(track, number > 0 ? number : static_cast<int>(m_rows.size()) + 1);
      m_artists = m_artists || (track < tracks.size() && tracks[track].artist != album.artist);
    }
    break;
  }
  case LibraryPage::Kind::Playlist: {
    if (!m_index.has_value()) {
      break;
    }
    const MusicPlaylist& playlist = playlists[*m_index];
    *m_heading = {.title = playlist.name, .detail = songCount(playlist.entries.size()), .album = true,
                  .tracks = playlist.entries.size()};
    m_artists = true;
    std::unordered_map<std::string_view, std::size_t> byPath;
    byPath.reserve(tracks.size());
    for (std::size_t i = 0; i < tracks.size(); ++i) {
      byPath.emplace(tracks[i].path.native(), i);
    }
    for (const std::filesystem::path& entry : playlist.entries) {
      const auto known = byPath.find(entry.native());
      addTrack(known != byPath.end() ? known->second : kNoTrack, static_cast<int>(m_rows.size()) + 1);
      if (known == byPath.end()) {
        m_rows.back().name = entry.filename().string();
      }
    }
    m_heading->art = coverOf(m_library, playlist);
    break;
  }
  }
}

void LibraryPane::buildList() {
  const float s = m_scale;
  m_rowAdapter = std::make_unique<Rows>(*this);
  auto list = std::make_unique<VirtualListView>();
  list->setContentScale(s);
  list->scrollView().setViewportPaddingV(Tokens::spaceP12 * s);
  list->scrollView().setFill(colorSpecFromRole(ColorRole::SolidRegular));
  list->scrollView().setRadius(0.0F);
  list->bindScrollState(&m_place->scroll);
  list->setAdapter(m_rowAdapter.get());
  m_list = static_cast<VirtualListView*>(addChild(std::move(list)));
  auto focus = std::make_unique<InputArea>();
  focus->setZIndex(-1);
  m_focus = static_cast<InputArea*>(addChild(std::move(focus)));
  prepareFocus(*m_focus);
}

void LibraryPane::buildGrid() {
  const float s = m_scale;
  m_tileAdapter = std::make_unique<Tiles>(*this);
  auto grid = std::make_unique<VirtualGridView>();
  grid->setScale(s);
  grid->setMinCellWidth(AlbumTile::cellWidth(s));
  grid->setFixedCellWidth(true);
  grid->setSquareCells(false);
  grid->setColumnGap(0.0F);
  grid->setRowGap(0.0F);
  grid->scrollView().setViewportPaddingH(textLine(s) - kTilePadding * s);
  grid->scrollView().setViewportPaddingV(Tokens::spaceP12 * s);
  grid->scrollView().setFill(colorSpecFromRole(ColorRole::SolidRegular));
  grid->scrollView().setRadius(0.0F);
  grid->bindScrollState(&m_place->scroll);
  grid->setAdapter(m_tileAdapter.get());
  grid->setSelectedIndex(m_place->cursor, false);
  m_grid = static_cast<VirtualGridView*>(addChild(std::move(grid)));
  m_focus = m_grid->focusArea();
  m_focus->setRetainsFocusOnPointerRelease(true);
  prepareFocus(*m_focus);
}

void LibraryPane::prepareFocus(InputArea& area) {
  area.setFocusable(true);
  area.setTabFocusKey("player.library");
  area.setOnFocusGain([this] { syncFocus(); });
  area.setOnFocusLoss([this] { syncFocus(); });
  area.setOnFocusVisibleChange([this] { syncFocus(); });
  area.accessibleState().role = AccessibleRole::List;
  area.accessibleState().name = m_heading->title;
}

LayoutSize LibraryPane::doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) {
  return constraints.constrain(LayoutSize{.width = constraints.hasMaxWidth ? constraints.maxWidth : width(),
                                          .height = constraints.hasMaxHeight ? constraints.maxHeight : height()});
}

void LibraryPane::doLayout(Renderer& renderer) {
  if (width() <= 0.0F || height() <= 0.0F) {
    return;
  }
  const bool first = std::exchange(m_renderer, &renderer) == nullptr;
  if (m_grid != nullptr) {
    prepareGrid(renderer);
  } else {
    m_focus->setSize(width(), height());
  }
  // Read before the layout: it clamps an offset the new library is too short for.
  const bool anchored = first && m_place->anchor.has_value() && m_place->anchor->offset == m_place->scroll.offset;
  arrangeView(renderer);
  if (anchored) {
    restoreAnchor(renderer);
  }
}

void LibraryPane::arrangeView(Renderer& renderer) {
  const LayoutRect all{.x = 0.0F, .y = 0.0F, .width = width(), .height = height()};
  if (m_grid != nullptr) {
    m_grid->arrange(renderer, all);
  } else {
    m_list->arrange(renderer, all);
  }
  if (m_empty != nullptr) {
    m_empty->arrange(renderer, all);
  }
}

void LibraryPane::prepareGrid(Renderer& renderer) {
  m_tileHeight = AlbumTile::cellHeight(renderer, m_scale);
  m_grid->setCellHeight(m_tileHeight);
  const float inner = width() - 2.0F * m_grid->scrollView().viewportPaddingLeft();
  m_headingHeight = headingHeight(renderer, inner);
  m_grid->setSections({0}, m_headingHeight);
}

float LibraryPane::headingHeight(Renderer& renderer, float width) {
  m_headingProbe->fitArt(nullptr, width);
  LayoutConstraints constraints;
  constraints.setExactWidth(std::max(0.0F, width));
  return std::ceil(m_headingProbe->measure(renderer, constraints).height);
}

const MusicTrack* LibraryPane::trackOf(const Row& row) const {
  return row.track < m_library.tracks().size() ? &m_library.tracks()[row.track] : nullptr;
}

const MusicAlbum* LibraryPane::albumOf(const Row& row) const {
  const bool albums = m_page.kind == LibraryPage::Kind::Albums || m_page.kind == LibraryPage::Kind::Artist;
  return albums && row.target < m_library.albums().size() ? &m_library.albums()[row.target] : nullptr;
}

std::string_view LibraryPane::nameOf(const Row& row) const {
  if (const MusicTrack* track = trackOf(row)) {
    return track->title;
  }
  const MusicAlbum* album = albumOf(row);
  return album != nullptr ? std::string_view(album->title) : std::string_view(row.name);
}

std::string LibraryPane::keyOf(const Row& row) const {
  if (const MusicTrack* track = trackOf(row)) {
    return track->path.native();
  }
  if (const MusicAlbum* album = albumOf(row)) {
    return albumPage(m_library, *album).key;
  }
  if (m_page.kind == LibraryPage::Kind::Playlists && row.target < m_library.playlists().size()) {
    return m_library.playlists()[row.target].file.native();
  }
  return row.name;
}

bool LibraryPane::hasKey(const Row& row, std::string_view key) const {
  const MusicAlbum* album = albumOf(row);
  return album != nullptr ? holdsTrack(m_library, *album, key) : keyOf(row) == key;
}

bool LibraryPane::listsSongs() const {
  using enum LibraryPage::Kind;
  return m_page.kind == Songs || m_page.kind == Album || m_page.kind == Playlist || m_page.kind == Search;
}

const std::filesystem::path* LibraryPane::songAt(std::size_t index) const {
  return listsSongs() && index < m_rows.size() ? pathOf(index) : nullptr;
}

std::optional<std::size_t> LibraryPane::playlistAt(std::size_t index) const {
  return m_page.kind == LibraryPage::Kind::Playlists && index < m_rows.size() ? std::optional(m_rows[index].target) : std::nullopt;
}

const std::filesystem::path* LibraryPane::pathOf(std::size_t index) const {
  if (const MusicTrack* track = trackOf(m_rows[index])) {
    return &track->path;
  }
  if (m_page.kind != LibraryPage::Kind::Playlist || !m_index.has_value() || *m_index >= m_library.playlists().size()) {
    return nullptr;
  }
  const auto& entries = m_library.playlists()[*m_index].entries;
  return index < entries.size() ? &entries[index] : nullptr;
}

void LibraryPane::restoreCursor() {
  if (!m_place->cursor.has_value()) {
    return;
  }
  // The same row first: a playlist can hold one track twice.
  if (*m_place->cursor < m_rows.size() && hasKey(m_rows[*m_place->cursor], m_place->cursorKey)) {
    return;
  }
  const auto found = std::ranges::find_if(m_rows, [this](const Row& row) { return hasKey(row, m_place->cursorKey); });
  if (found != m_rows.end()) {
    m_place->cursor = static_cast<std::size_t>(found - m_rows.begin());
  } else {
    m_place->cursor.reset();
  }
}

void LibraryPane::setCursor(std::size_t index, bool revealed) {
  if (index >= m_rows.size()) {
    return;
  }
  m_place->cursor = index;
  m_place->cursorKey = keyOf(m_rows[index]);
  m_place->anchor.reset();
  if (m_grid != nullptr) {
    m_grid->setSelectedIndex(index, revealed);
    return;
  }
  m_list->markLayoutDirty();
  if (revealed) {
    reveal(index);
  }
}

void LibraryPane::reveal(std::size_t index) {
  ScrollView& scroll = m_list->scrollView();
  // The first row brings the heading along.
  const float top = index == 0 ? 0.0F : itemTop(index);
  const float bottom = itemTop(index) + itemHeight();
  const float view = scroll.contentViewportHeight();
  if (top < scroll.scrollOffset()) {
    scroll.requestScrollToOffset(top);
  } else if (bottom > scroll.scrollOffset() + view) {
    scroll.requestScrollToOffset(bottom - view);
  }
}

ScrollView& LibraryPane::scrollView() const { return m_grid != nullptr ? m_grid->scrollView() : m_list->scrollView(); }

float LibraryPane::itemHeight() const { return m_grid != nullptr ? m_tileHeight : rowHeight(); }

float LibraryPane::rowHeight() const {
  return std::ceil((m_page.kind == LibraryPage::Kind::Search ? Tokens::sizeRowTwo : Tokens::sizeRow) * m_scale);
}

float LibraryPane::itemTop(std::size_t index) const {
  const std::size_t row = m_grid != nullptr ? index / m_grid->layoutColumns() : index;
  return m_headingHeight + static_cast<float>(row) * itemHeight();
}

void LibraryPane::savePlace() {
  m_place->focused = m_focus->focused();
  if (m_renderer == nullptr) {
    return;
  }
  m_place->anchor.reset();
  if (!m_place->cursor.has_value()) {
    return;
  }
  const ScrollView& scroll = scrollView();
  const float top = itemTop(*m_place->cursor) - scroll.scrollOffset();
  if (top + itemHeight() > 0.0F && top < scroll.contentViewportHeight()) {
    m_place->anchor = {.offset = scroll.scrollOffset(), .top = top};
  }
}

void LibraryPane::restoreAnchor(Renderer& renderer) {
  const auto anchor = std::exchange(m_place->anchor, std::nullopt);
  if (!m_place->cursor.has_value()) {
    return;
  }
  ScrollView& scroll = scrollView();
  const float view = scroll.contentViewportHeight();
  const float top = anchor->top < view ? anchor->top : view - itemHeight();
  const float offset = itemTop(*m_place->cursor) - top;
  if (std::abs(offset - scroll.scrollOffset()) >= 0.5F) {
    scroll.requestScrollToOffset(offset);
    arrangeView(renderer);
  }
}

void LibraryPane::syncFocus() {
  const bool ring = FocusRing::wanted(m_focus);
  if (ring && !m_place->cursor.has_value() && !m_rows.empty()) {
    setCursor(0, true);
  }
  if (ring == m_ring) {
    return;
  }
  m_ring = ring;
  if (!m_place->cursor.has_value()) {
    return;
  }
  if (m_grid != nullptr) {
    m_grid->notifyItemChanged(*m_place->cursor);
  } else {
    m_list->markLayoutDirty();
  }
}

bool LibraryPane::setPlaying(std::string_view path, bool paused) {
  const bool moved = path != m_playingPath;
  if (!moved && paused == m_paused) {
    return false;
  }
  bool changed = false;
  for (std::size_t i = 0; i < m_rows.size(); ++i) {
    Row& row = m_rows[i];
    const bool was = row.playing;
    if (moved) {
      const std::filesystem::path* own = path.empty() ? nullptr : pathOf(i);
      row.playing = own != nullptr && own->native() == path;
    }
    changed = changed || was != row.playing || (row.playing && paused != m_paused);
  }
  m_playingPath = path;
  m_paused = paused;
  if (changed && m_list != nullptr) {
    m_list->markLayoutDirty();
  }
  return changed;
}

bool LibraryPane::onKey(const KeyboardEvent& event) {
  constexpr std::uint32_t kChord = KeyMod::Ctrl | KeyMod::Alt | KeyMod::Super;
  if (event.pressed && m_drag.has_value() && event.sym == XKB_KEY_Escape) {
    endDrag();
    return true;
  }
  if (event.pressed && (event.modifiers & kChord) == KeyMod::Alt && m_page.kind == LibraryPage::Kind::Playlist
      && (KeySymbol::isUp(event.sym) || KeySymbol::isDown(event.sym))) {
    const bool up = KeySymbol::isUp(event.sym);
    if (const auto at = m_place->cursor; at.has_value() && (up ? *at > 0 : *at + 1 < m_rows.size())) {
      moveSong(*at, up ? *at - 1 : *at + 2);
    }
    return true;
  }
  if (!event.pressed || event.preedit || (event.modifiers & kChord) != 0 || m_rows.empty()) {
    return false;
  }
  const std::optional<std::size_t> cursor = m_place->cursor;
  const std::size_t last = m_rows.size() - 1;
  const auto step = [&](std::ptrdiff_t delta) {
    const std::ptrdiff_t from = cursor.has_value() ? static_cast<std::ptrdiff_t>(*cursor) + delta : 0;
    setCursor(static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(from, 0, static_cast<std::ptrdiff_t>(last))), true);
    return true;
  };
  const auto stepRow = [&](int rows) {
    if (m_grid == nullptr || !cursor.has_value()) {
      return step(rows);
    }
    setCursor(m_grid->indexInNextRow(*cursor, rows).value_or(*cursor), true);
    return true;
  };
  const auto page = [&]() -> std::ptrdiff_t {
    if (m_grid != nullptr) {
      return static_cast<std::ptrdiff_t>(m_grid->pageItemStride());
    }
    const float rows = m_list->scrollView().contentViewportHeight() / rowHeight();
    return std::max<std::ptrdiff_t>(1, static_cast<std::ptrdiff_t>(rows));
  };
  if (KeySymbol::isUp(event.sym)) {
    return stepRow(-1);
  }
  if (KeySymbol::isDown(event.sym)) {
    return stepRow(1);
  }
  if (m_grid != nullptr && (KeySymbol::isLeft(event.sym) || KeySymbol::isRight(event.sym))) {
    return step(KeySymbol::isLeft(event.sym) == Style::rtl() ? 1 : -1);
  }
  if (KeySymbol::isHome(event.sym)) {
    setCursor(0, true);
    return true;
  }
  if (KeySymbol::isEnd(event.sym)) {
    setCursor(last, true);
    return true;
  }
  if (KeySymbol::isPageUp(event.sym)) {
    return step(-page());
  }
  if (KeySymbol::isPageDown(event.sym)) {
    return step(page());
  }
  // The keyboard's way to the row's menu.
  if (event.sym == XKB_KEY_Menu && cursor.has_value() && m_rowAdapter != nullptr && m_rowAdapter->hasItemMenu()) {
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(this, x, y);
    m_host.menu(*cursor, x + textLine(m_scale), y + itemTop(*cursor) + itemHeight() - m_list->scrollView().scrollOffset());
    return true;
  }
  if (event.sym == XKB_KEY_Delete && cursor.has_value() && m_page.kind == LibraryPage::Kind::Playlist) {
    if (!event.repeat) {
      m_host.remove(*cursor);
    }
    return true;
  }
  if (KeySymbol::isEnter(event.sym)) {
    if (!cursor.has_value()) {
      return false;
    }
    if (!event.repeat) {
      activate(*cursor);
    }
    return true;
  }
  if (event.utf32 < 0x20 || event.utf32 == 0x7F) {
    return false;
  }
  // Space inside the type-ahead time is part of a name; otherwise it plays and pauses.
  if (event.utf32 == U' ' && !m_typeAhead.active()) {
    return false;
  }
  const auto hit = m_typeAhead.feed(static_cast<char32_t>(event.utf32), m_rows.size(),
                                    [this](std::size_t i) { return nameOf(m_rows[i]); }, cursor);
  if (hit.has_value()) {
    setCursor(*hit, true);
  }
  return true;
}

void LibraryPane::press(std::optional<std::size_t> index) {
  AnimationManager* animations = animationManager();
  if (animations == nullptr || (!index.has_value() && !m_pressed.has_value())) {
    return;
  }
  if (index.has_value() && index != m_pressed) {
    animations->cancel(m_pressAnim);
    m_pressAnim = 0;
    m_pressScale = 1.0F;
    if (Node* released = m_pressed.has_value() ? m_grid->nodeForIndex(*m_pressed) : nullptr) {
      released->setScale(1.0F);
    }
    m_pressed = index;
  }
  const float to = index.has_value() ? Style::pressScale(AlbumTile::cellWidth(1.0F)) : 1.0F;
  m_pressAnim = animations->drive(
      m_pressAnim, m_pressScale, to, Style::spring(index.has_value() ? Tokens::springPress : Tokens::springRelease),
      [this](float scale) {
        m_pressScale = scale;
        if (Node* tile = m_pressed.has_value() ? m_grid->nodeForIndex(*m_pressed) : nullptr) {
          tile->setScale(scale);
        }
      },
      [this] {
        m_pressAnim = 0;
        if (m_pressScale >= 1.0F) {
          m_pressed.reset();
        }
      },
      this, 0.0F, Unit::Px
  );
}

void LibraryPane::moveSong(std::size_t from, std::size_t to) {
  // The cursor goes with the song; the page built from the place looks there first.
  m_place->cursor = to > from ? to - 1 : to;
  m_place->cursorKey = keyOf(m_rows[from]);
  m_place->anchor.reset();
  m_host.move(from, to);
}

void LibraryPane::grab(std::size_t index, float sceneY) {
  if (index < m_rows.size()) {
    m_drag = Drag{.from = index, .startY = sceneY, .to = std::nullopt};
  }
}

void LibraryPane::drag(float sceneY) {
  if (!m_drag.has_value() || m_list == nullptr) {
    return;
  }
  constexpr float kSlop = 4.0F;
  if (!m_drag->to.has_value() && std::abs(sceneY - m_drag->startY) < kSlop * m_scale) {
    return;
  }
  float x = 0.0F;
  float top = 0.0F;
  Node::mapToScene(this, 0.0F, 0.0F, x, top);
  const float y = sceneY - top;
  ScrollView& scroll = m_list->scrollView();
  const float pad = scroll.viewportPaddingV(); // the rows start below it
  const float row = rowHeight();
  // Near an end of the page it goes on, half a row for each motion.
  if (y < row && scroll.scrollOffset() > 0.0F) {
    scroll.setScrollOffset(std::max(0.0F, scroll.scrollOffset() - row / 2.0F));
  } else if (y > height() - row) {
    scroll.setScrollOffset(scroll.scrollOffset() + row / 2.0F);
  }
  const float place = std::round((y - pad + scroll.scrollOffset() - itemTop(0)) / row);
  m_drag->to = static_cast<std::size_t>(std::clamp(place, 0.0F, static_cast<float>(m_rows.size())));
  if (m_dropLine == nullptr) {
    m_dropLine = static_cast<Box*>(addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Accent), .radius = m_scale})));
    m_dropLine->setParticipatesInLayout(false);
  }
  const float inset = textLine(m_scale);
  const float thick = 2.0F * m_scale;
  m_dropLine->setSize(std::max(0.0F, width() - 2.0F * inset), thick);
  m_dropLine->setPosition(inset, std::round(pad + itemTop(*m_drag->to) - scroll.scrollOffset() - thick / 2.0F));
  m_dropLine->setVisible(true);
  markPaintDirty();
}

void LibraryPane::drop() {
  const auto drag = m_drag;
  endDrag();
  if (drag.has_value() && drag->to.has_value() && *drag->to != drag->from && *drag->to != drag->from + 1) {
    moveSong(drag->from, *drag->to);
  }
}

void LibraryPane::endDrag() {
  m_drag.reset();
  if (m_dropLine != nullptr) {
    m_dropLine->setVisible(false);
    markPaintDirty();
  }
}

void LibraryPane::activate(std::size_t index) {
  if (index >= m_rows.size()) {
    return;
  }
  const Row& row = m_rows[index];
  switch (m_page.kind) {
  case LibraryPage::Kind::Albums:
  case LibraryPage::Kind::Artist: m_host.open({.kind = LibraryPage::Kind::Album, .key = keyOf(row)}); break;
  case LibraryPage::Kind::Artists: m_host.open({.kind = LibraryPage::Kind::Artist, .key = keyOf(row)}); break;
  case LibraryPage::Kind::Playlists: m_host.open({.kind = LibraryPage::Kind::Playlist, .key = keyOf(row)}); break;
  case LibraryPage::Kind::Songs:
  case LibraryPage::Kind::Album:
  case LibraryPage::Kind::Playlist:
  case LibraryPage::Kind::Search: m_host.play(index); break;
  }
}
