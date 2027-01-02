#include "copy_sheet.h"

#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>

namespace viewer {

  Node* CopySheet::Rows::add(std::unique_ptr<Node> row, bool shown, const Node* before) {
    const auto at = std::ranges::find(m_rows, before, &Row::node);
    const auto index = static_cast<std::size_t>(at - m_rows.begin());
    auto clip = std::make_unique<Node>();
    const float part = shown ? 1.0F : 0.0F;
    Row added{.clip = clip.get(), .node = row.get(), .from = part, .to = part, .now = part};
    clip->setVisible(shown);
    clip->addChild(std::move(row));
    insertChildAt(index, std::move(clip));
    return m_rows.insert(at, added)->node;
  }

  void CopySheet::Rows::show(const Node* row, bool shown) {
    if (const auto at = std::ranges::find(m_rows, row, &Row::node); row != nullptr && at != m_rows.end()) {
      at->to = shown ? 1.0F : 0.0F;
      at->clip->setExcludeSubtreeFromTabOrder(!shown);
      if (shown) {
        at->clip->setVisible(true); // it takes the keyboard right away
      }
      markLayoutDirty();
    }
  }

  void CopySheet::Rows::doLayout(Renderer& renderer) {
    // Half of the gap on either side goes with the row: a focus ring is cut as little as a row that rests.
    const float half = m_space.gap * 0.5F;
    float y = half;
    for (const Row& row : m_rows) {
      row.clip->setVisible(row.now > 0.0F || row.to > 0.0F);
      if (!row.clip->visible()) {
        continue;
      }
      row.node->layout(renderer);
      const float h = (row.node->height() + m_space.gap) * row.now;
      row.node->setPosition(m_space.side, half);
      row.clip->setPosition(0.0F, y);
      row.clip->setFrameSize(width(), h);
      row.clip->setClipChildren(row.now < 1.0F);
      row.clip->setOpacity(row.now);
      y += h;
    }
  }

  CopySheet::CopySheet(std::unique_ptr<Node> head, std::unique_ptr<Node> foot, Space space) : m_space(space) {
    m_head = addChild(std::move(head));
    m_foot = addChild(std::move(foot));
  }

  void CopySheet::setRows(std::unique_ptr<Rows> rows) {
    dropLeaving();
    AnimationManager* animations = animationManager();
    if (m_rows != nullptr && animations != nullptr) {
      m_leaving = m_rows;
      m_leaving->setHitTestVisible(false);
      m_leaving->setExcludeSubtreeFromTabOrder(true);
      m_leavingAnim = animations->animateSpring(
          m_leaving->opacity(), 0.0F, Style::spring(Tokens::springFadeOut), [this](float v) { m_leaving->setOpacity(v); },
          [this] {
            m_leavingAnim = 0;
            dropLeaving();
          },
          this);
    } else if (m_rows != nullptr) {
      removeChild(m_rows);
    }
    // Under the foot in the order of the keyboard.
    m_rows = static_cast<Rows*>(insertChildAt(1, std::move(rows)));
    if (m_leaving != nullptr) {
      fadeIn(m_rows);
    }
    markLayoutDirty();
  }

  void CopySheet::dropLeaving() {
    if (m_leavingAnim != 0 && animationManager() != nullptr) {
      animationManager()->cancel(m_leavingAnim);
    }
    m_leavingAnim = 0;
    if (Rows* gone = std::exchange(m_leaving, nullptr)) {
      removeChild(gone);
    }
  }

  void CopySheet::cardLeaves() {
    for (Rows::Row& row : m_rows->m_rows) {
      row.from = row.now;
    }
  }

  void CopySheet::cardAt(float way) {
    for (Rows::Row& row : m_rows->m_rows) {
      row.now = way >= 1.0F ? row.to : row.from + (row.to - row.from) * way;
    }
  }

  void CopySheet::doLayout(Renderer& renderer) {
    m_head->layout(renderer);
    m_head->setPosition(m_space.side, m_space.top);
    m_foot->layout(renderer);
    const float top = m_space.top + m_head->height();
    const float foot = std::max(top, height() - m_space.bottom - m_foot->height());
    m_foot->setPosition(m_space.side, foot);
    for (Rows* rows : {m_leaving, m_rows}) {
      if (rows != nullptr) {
        rows->setPosition(0.0F, top);
        rows->setFrameSize(width(), foot - top);
        rows->layout(renderer);
      }
    }
  }

  void fadeIn(Node* node) {
    AnimationManager* animations = node->animationManager();
    if (animations == nullptr) {
      return;
    }
    node->setOpacity(0.0F);
    animations->animateSpring(0.0F, 1.0F, Style::spring(Tokens::springFade), [node](float v) { node->setOpacity(v); }, {}, node);
  }

} // namespace viewer
