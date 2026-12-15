#pragma once

#include "app/app_popover.h"
#include "mpv_player.h"
#include "ui/controls/context_menu.h"

class Flex;
class Label;
class ScrollView;
class Segmented;
class Stepper;

class TrackPanel final : public Node, public AppPopover::KeyHandler {
public:
  using Caption = MpvPlayer::SubtitleStyle;
  static constexpr std::int32_t kAppearance = -3;
  static constexpr std::int32_t kBack = -4;
  static float pageHeight();
  using Pick = std::function<void(std::int32_t)>;
  using Apply = std::function<bool(Caption)>;

  TrackPanel(float scale, int direction, const std::vector<ContextMenuControlEntry>& entries,
             Caption style, bool boxSupported, Pick pick, Apply apply);
  bool handlePopoverKey(const KeyboardEvent& event) override;

private:
  void doLayout(Renderer& renderer) override;
  void buildAppearance();
  void edit(Caption next);
  void sync();
  float m_scale;
  int m_direction;
  Caption m_style;
  bool m_boxSupported;
  Pick m_pick;
  Apply m_apply;
  ScrollView* m_scroll = nullptr;
  ContextMenuControl* m_menu = nullptr;
  std::size_t m_appearanceIndex = ContextMenuControl::kNoHighlight;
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
