#pragma once

#include "app/desk_app.h"
#include "app/file_chooser.h"
#include "session.h"
#include "ui/text/document_input.h"

class MarkdownView;
class Button;

namespace editor {
  class Editor final : public DeskApp {
  public:
    static constexpr const char* id = "dev.andromeda.TextEditor";
    explicit Editor(WaitRequest* wait=nullptr);

  private:
    using Tab = Session::Tab;
    enum class Panel { None, Find, Replace, Quick, Commands, Keys };
    void startup() override;
    void open(const std::vector<std::string>& uris, const std::string& token) override;
    AppWindow& createWindow() override;
    void windowClosed(AppWindow&) override;
    void choose(bool save, Tab target = {}, Done done = {});
    void askClose(Tab page, std::function<void(Session::Answer)> respond);
    void saveActive();
    void conflict(Tab page, Path path, std::optional<Version> latest);
    void redraw();
    void update();
    void remember();
    void rememberPane(const Tab& page,desk::text::DocumentInput* input,bool second);
    void show(Panel panel, std::string query = {});
    std::optional<std::size_t> lineTarget(const Tab& t) const;
    void jump();
    void find(bool reverse, bool replace = false, bool all = false);
    void changeLine(int direction);
    void layoutChip();
    void refreshChip();
    void metadata(std::size_t slot, float x, float y);
    void setupCommands();
    std::unique_ptr<Node> sidebar(float width, float height);
    std::unique_ptr<Node> content(float width, float height);
    std::unique_ptr<Node> tools(float scale);
    std::unique_ptr<Node> pane(Tab page, bool secondary, float width, float height);
    std::unique_ptr<Node> chip(Tab page, float width);
    std::unique_ptr<Node> search(float width);
    std::unique_ptr<Node> quick(float width);
    std::unique_ptr<Node> empty(float width, float height);
    std::unique_ptr<Node> actionButton(std::string text, std::string glyph, std::string command);
    std::vector<std::pair<std::string, std::function<void()>>> choices();

    WaitRequest* m_wait;
    std::shared_ptr<Session> m_session;
    std::unique_ptr<desk::FileChooser> m_chooser;
    AppWindow* m_window = nullptr;
    Input* m_prompt = nullptr;
    desk::text::DocumentInput* m_primary = nullptr;
    desk::text::DocumentInput* m_second = nullptr;
    MarkdownView* m_preview = nullptr;
    Node* m_chip = nullptr;
    bool m_compactChip = false, m_terseChip = false, m_focusMetadata = false;
    Path m_lastFile;
    Tab m_built;
    std::shared_ptr<int> m_search;
    std::optional<std::size_t> m_linePreview;
    Panel m_panel = Panel::None;
    std::string m_query, m_replacement, m_filter, m_lastStatus;
    Button* m_position = nullptr;
    Timer m_chipDelay;
    std::size_t m_sidebar = 0;
    std::string m_substitute;
    bool m_folder=false;
    bool m_case = false, m_word = false, m_regex = false, m_focus = false, m_secondary = false;
    Timer m_previewDelay;
  };
}
