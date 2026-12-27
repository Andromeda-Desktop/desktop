#pragma once

#include "app/app_popover.h"
#include "mpv_player.h"
#include "subtitle_timing.h"
#include "ui/controls/context_menu.h"

#include <optional>

class Flex;
class Label;
class ScrollView;
class Segmented;
class Stepper;

// The Tracks menu (mockup player-tracks.html): Audio and Subtitles side by side, or one of them, and the subtitle
// Appearance page in the same popover.
class TrackPanel final : public Node, public AppPopover::KeyHandler {
public:
  using Caption = MpvPlayer::SubtitleStyle;
  enum class Layout : std::uint8_t { Columns, SubtitlesOnly, Switched };
  enum class Page : std::uint8_t { Tracks, Appearance };
  enum class Tab : std::uint8_t { Subtitles, Audio };
  static constexpr std::int32_t kAdd = -2;
  static constexpr std::int32_t kAppearance = -3;
  static constexpr std::int32_t kBack = -4;

  struct Lists {
    Layout layout = Layout::SubtitlesOnly;
    std::vector<ContextMenuControlEntry> audio;     // one row per track
    std::vector<ContextMenuControlEntry> subtitles; // Off, then one row per track
    std::size_t audioRows = 0;                      // rows shown before a list scrolls
    std::size_t subtitleRows = 0;
    bool timing = false; // subtitles are on: when they show can be set
  };
  // The layout for a track count and window width, its rows fitted to `available` height (all logical px).
  static Layout layoutFor(std::size_t audioTracks, float windowWidth);
  static void fit(Lists& lists, float available);
  static float panelWidth(Layout layout, Page page);
  static float panelHeight(const Lists& lists, Page page);

  using Pick = std::function<void(std::int32_t)>;
  using Apply = std::function<bool(Caption)>;
  TrackPanel(float scale, Page page, int direction, const Lists& lists, Caption style, bool boxSupported, Pick pick,
             Apply apply, SubtitleTiming::Host timing);
  bool handlePopoverKey(const KeyboardEvent& event) override;

private:
  struct List {
    ContextMenuControl* menu = nullptr;
    ScrollView* scroll = nullptr; // null when the list never scrolls
    std::optional<std::size_t> checked; // the row the list opens scrolled to
  };
  void doLayout(Renderer& renderer) override;
  void buildTracks(const Lists& lists);
  void buildAppearance();
  [[nodiscard]] std::unique_ptr<ContextMenuControl> menu(std::vector<ContextMenuControlEntry> entries);
  [[nodiscard]] std::unique_ptr<Node> list(List& out, std::vector<ContextMenuControlEntry> entries, std::size_t rows);
  void showTab(Tab tab);
  // Keyboard focus walks the lists of one column top to bottom; Left and Right change column.
  [[nodiscard]] std::vector<List*> column(Tab tab);
  [[nodiscard]] List* focused();
  [[nodiscard]] bool moveFocus(int delta);
  void focus(Tab tab, int delta);
  void reveal(const List& list);
  void revealChecked(List& list);
  void edit(Caption next);
  void sync();

  float m_scale;
  int m_direction;
  Page m_pageKind;
  Layout m_layout = Layout::SubtitlesOnly;
  Tab m_tab = Tab::Subtitles;
  Caption m_style;
  bool m_boxSupported;
  Pick m_pick;
  Apply m_apply;
  SubtitleTiming::Host m_timingHost;
  SubtitleTiming* m_timing = nullptr;
  Node* m_page = nullptr;
  List m_audio;
  List m_subtitles;
  List m_actions; // Add Subtitle File, Appearance
  Node* m_audioPane = nullptr;
  Node* m_subtitlePane = nullptr;
  Segmented* m_switch = nullptr;
  Flex* m_sample = nullptr;
  Label* m_text = nullptr;
  Label* m_outline = nullptr;
  Label* m_hint = nullptr;
  Segmented* m_font = nullptr;
  Segmented* m_edge = nullptr;
  Stepper* m_size = nullptr;
  Stepper* m_lift = nullptr;
  bool m_syncing = false;
};
