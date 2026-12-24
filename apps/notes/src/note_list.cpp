#include "note_list.h"

#include "places.h"
#include "render/scene/accessible.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>

namespace notes {

  namespace {

    // The picture a row shows: a local file, relative to the note's folder.
    std::string pictureFile(const std::filesystem::path& folder, const desk::notes::Row& row) {
      std::string target = row.picture;
      if (target.starts_with('<') && target.ends_with('>')) {
        target = target.substr(1, target.size() - 2);
      }
      if (target.empty() || target.contains("://")) {
        return {};
      }
      const std::filesystem::path file(target);
      return file.is_absolute() ? target : (folder / row.path.parent_path() / file).string();
    }

    class NoteItem final : public Node {
    public:
      Box* fill = nullptr;
      Label* title = nullptr;
      Label* preview = nullptr;
      Label* time = nullptr;
      Image* thumb = nullptr;
      float scale = 1.0F;
      std::string picture;

    protected:
      void doLayout(Renderer& renderer) override {
        const float s = scale;
        const float pad = Tokens::spaceP12 * s;
        const float side = (Tokens::sizeControlL + Tokens::spaceP4) * s;
        fill->setPosition(0.0F, 0.0F);
        fill->setSize(width(), height());
        float end = width() - pad;
        thumb->setVisible(!picture.empty());
        if (!picture.empty()) {
          thumb->setPosition(end - side, pad);
          thumb->setSize(side, side);
          end -= side + pad;
        }
        // The title and the time share a middle, on a line taller than their own.
        const float head = (Tokens::typeHeadline.line + Tokens::spaceP4) * s;
        time->measure(renderer);
        time->setPosition(end - time->width(), pad + (head - time->height()) / 2.0F);
        title->setMaxWidth(std::max(0.0F, end - time->width() - Tokens::spaceP8 * s - pad));
        title->measure(renderer);
        title->setPosition(pad, pad + (head - title->height()) / 2.0F);
        preview->setMaxWidth(std::max(0.0F, end - pad));
        preview->measure(renderer);
        preview->setPosition(pad, pad + head + Tokens::spaceP4 * s);
        Node::doLayout(renderer);
      }
    };

  } // namespace

  void NoteList::set(std::vector<const desk::notes::Row*> rows, std::filesystem::path selected, float scale,
                     when::Clock clock) {
    m_rows = std::move(rows);
    m_selected = std::move(selected);
    m_scale = scale;
    m_clock = std::move(clock);
  }

  std::size_t NoteList::indexOf(const std::filesystem::path& path) const {
    const auto at = std::ranges::find_if(m_rows, [&](const desk::notes::Row* row) { return row->path == path; });
    return static_cast<std::size_t>(at - m_rows.begin());
  }

  std::uint64_t NoteList::itemKey(std::size_t index) const {
    return std::hash<std::string>{}(m_rows[index]->path.string());
  }

  std::uint64_t NoteList::itemRevision(std::size_t index) const {
    const desk::notes::Row& row = *m_rows[index];
    const std::string shown = row.title + '\n' + row.preview + '\n' + row.picture + '\n'
        + timeLabel(std::chrono::time_point_cast<std::chrono::system_clock::duration>(row.modified),
                    std::chrono::system_clock::now(), m_clock);
    return std::hash<std::string>{}(shown) * 2U + (row.path == m_selected ? 1U : 0U);
  }

  float NoteList::measureItem(Renderer&, std::size_t, float) {
    return (Tokens::sizeRowTwo + Tokens::spaceP12) * m_scale;
  }

  std::unique_ptr<Node> NoteList::createItem() {
    const float s = m_scale;
    auto item = std::make_unique<NoteItem>();
    item->scale = s;
    item->addChild(ui::box({.out = &item->fill, .radius = Style::scaledRadius(Tokens::radiusR12, s)}));
    const auto line = [&](Label*& out, const Tokens::Type& type, ColorRole ink, FontWeight weight) {
      item->addChild(ui::label({.out = &out,
                                .fontSize = type.size * s,
                                .fontWeight = weight,
                                .color = colorSpecFromRole(ink),
                                .maxLines = 1,
                                .ellipsize = TextEllipsize::End}));
      out->setLineHeight(type.line * s);
    };
    line(item->title, Tokens::typeHeadline, ColorRole::Label1, FontWeight::SemiBold);
    line(item->preview, Tokens::typeFootnote, ColorRole::Label2, FontWeight::Normal);
    line(item->time, Tokens::typeFootnote, ColorRole::Label2, FontWeight::Normal);
    item->time->setFontFeatures("tnum");
    item->addChild(ui::image({.out = &item->thumb,
                              .fit = ImageFit::Cover,
                              .radius = Style::scaledRadius(Tokens::radiusR8, s)}));
    return item;
  }

  void NoteList::bindItem(Renderer& renderer, Node& node, std::size_t index, float, bool hovered) {
    auto& item = static_cast<NoteItem&>(node);
    const desk::notes::Row& row = *m_rows[index];
    const float selected =
        isResolvedLightTheme() ? Tokens::componentNoteListSelectedLight : Tokens::componentNoteListSelectedDark;
    item.fill->setFill(row.path == m_selected ? colorSpecFromRole(ColorRole::Accent, selected)
                       : hovered              ? colorSpecFromRole(ColorRole::Fill1)
                                              : clearColorSpec());
    item.title->setText(row.title);
    item.preview->setText(row.preview);
    item.time->setText(timeLabel(std::chrono::time_point_cast<std::chrono::system_clock::duration>(row.modified),
                                 std::chrono::system_clock::now(), m_clock));
    std::string picture = pictureFile(m_folder, row);
    if (picture != item.picture) {
      item.picture = std::move(picture);
      if (item.picture.empty()) {
        item.thumb->clear(renderer);
      } else {
        const auto pixels = static_cast<int>((Tokens::sizeControlL + Tokens::spaceP4) * m_scale * 2.0F);
        (void)item.thumb->load(renderer, item.picture, {.targetSize = pixels, .mipmap = false, .decode = {}});
      }
    }
    item.setAccessible({.role = AccessibleRole::ListItem, .name = row.title});
    item.markLayoutDirty();
  }

  void NoteList::onActivate(std::size_t index) {
    if (index < m_rows.size() && activated) {
      // A copy: the handler may replace the rows.
      const std::filesystem::path path = m_rows[index]->path;
      activated(path);
    }
  }

  void NoteList::onItemMenu(std::size_t index, float sceneX, float sceneY) {
    if (index < m_rows.size() && menu) {
      const std::filesystem::path path = m_rows[index]->path;
      menu(path, sceneX, sceneY);
    }
  }

} // namespace notes
