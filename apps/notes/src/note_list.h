#pragma once

#include "notes/index.h"
#include "page_time.h"
#include "ui/controls/virtual_list_view.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace notes {

  // The rows of the note list: title, one line of the note, its time and its first picture.
  class NoteList final : public VirtualListAdapter {
  public:
    std::function<void(const std::filesystem::path&)> activated;
    std::function<void(const std::filesystem::path&, float sceneX, float sceneY)> menu;

    explicit NoteList(std::filesystem::path folder) : m_folder(std::move(folder)) {}

    // The rows stay owned by the caller and must live until the next set().
    void set(std::vector<const desk::notes::Row*> rows, std::filesystem::path selected, float scale,
             when::Clock clock);
    void select(std::filesystem::path selected) { m_selected = std::move(selected); }

    [[nodiscard]] const std::vector<const desk::notes::Row*>& rows() const { return m_rows; }
    // itemCount() when the path is not listed.
    [[nodiscard]] std::size_t indexOf(const std::filesystem::path& path) const;

    [[nodiscard]] std::size_t itemCount() const override { return m_rows.size(); }
    [[nodiscard]] std::uint64_t itemKey(std::size_t index) const override;
    [[nodiscard]] std::uint64_t itemRevision(std::size_t index) const override;
    [[nodiscard]] bool itemInteractive(std::size_t) const override { return true; }
    [[nodiscard]] float measureItem(Renderer& renderer, std::size_t index, float width) override;
    [[nodiscard]] std::unique_ptr<Node> createItem() override;
    void bindItem(Renderer& renderer, Node& item, std::size_t index, float width, bool hovered) override;
    void onActivate(std::size_t index) override;
    [[nodiscard]] bool itemsShareHeight() const override { return true; }
    [[nodiscard]] bool hasItemMenu() const override { return true; }
    void onItemMenu(std::size_t index, float sceneX, float sceneY) override;

  private:
    std::filesystem::path m_folder;
    std::vector<const desk::notes::Row*> m_rows;
    std::filesystem::path m_selected;
    float m_scale = 1.0F;
    when::Clock m_clock;
  };

} // namespace notes
