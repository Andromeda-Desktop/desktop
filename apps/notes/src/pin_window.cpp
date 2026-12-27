#include "pin_window.h"

#include "app/app_window.h"
#include "core/input/key_symbols.h"
#include "i18n/i18n.h"
#include "notes/note.h"
#include "notes/store.h"
#include "platform/display.h"
#include "platform/input_events.h"
#include "window_parts.h"

#include <algorithm>

namespace notes {

  namespace {
    using Text = std::expected<std::string, desk::notes::Failure>;


    bool isDeleted(const std::filesystem::path& note) {
      return !note.empty() && *note.begin() == desk::notes::kDeletedFolder;
    }

    // Lays the three parts out at whatever size the window gives.
    class Frame final : public Node {
    public:
      explicit Frame(std::function<void(float, float)> place) : m_place(std::move(place)) {}

    protected:
      void doLayout(Renderer& renderer) override {
        m_place(width(), height());
        Node::doLayout(renderer);
      }

    private:
      std::function<void(float, float)> m_place;
    };
  } // namespace

  PinWindow::PinWindow(AppWindow& window, Display& display, NoteHub& hub, std::function<bool()> hour24,
                       std::function<bool()> reminds, std::function<void()> close)
      : m_window(window), m_display(display), m_hub(hub), m_hour24(std::move(hour24)), m_reminds(std::move(reminds)),
        m_close(std::move(close)),
        m_page(hub.library().folder(), hub.events(View::Pinned)), m_drop(display, window, m_page) {
    m_page.setSmall(true);
    m_hub.attach(View::Pinned, *this);
    m_window.setContentBuilder([this](Renderer&, float width, float height) { return build(width, height); });
    m_window.setContentSizeCallback([this](float width, float height) { arrange(width, height); });
    m_window.setKeyHandler([this](const KeyboardEvent& event) {
      if (!event.pressed || event.repeat || event.modifiers != 0 || !KeySymbol::isEscape(event.sym)) {
        return false;
      }
      if (m_window.input().focusedArea() != nullptr) {
        m_window.input().setFocus(nullptr);
      } else {
        closeSoon();
      }
      return true;
    });
    m_window.setPasteElse([this](const Input& input) {
      return m_hub.notes().shownEditable(View::Pinned) && inside(&input, m_pageNode)
          && offersPicture(m_display.clipboardTypes());
    });
    m_window.setCloseGuard([this] { return m_hub.mayClose(View::Pinned); });
    m_window.setActiveCallback([this](bool active) {
      if (active) {
        m_page.refresh();
      } else {
        m_hub.apply(m_hub.notes().flush());
      }
    });
  }

  PinWindow::~PinWindow() { m_hub.detach(View::Pinned); }

  void PinWindow::show(const std::filesystem::path& note) {
    const std::filesystem::path path = note;
    m_failure.clear();
    m_asked.clear();
    const auto open = [this, path](std::string text) {
      const bool editable = !isDeleted(path) && desk::notes::editable(text);
      m_asked.clear();
      m_note = path;
      m_hub.open(View::Pinned, path, std::move(text), editable);
      m_page.toEnd();
      m_page.focus();
    };
    const std::filesystem::path* shown = m_hub.notes().shownPath(View::Pinned);
    if (shown != nullptr && *shown == path) {
      m_load.cancel();
      m_page.focus();
      return;
    }
    if (m_hub.notes().holds(path)) {
      m_load.cancel();
      open({});
      return;
    }
    const auto ticket = m_load.begin();
    m_asked = path;
    m_hub.library().read(path, [this, alive = std::weak_ptr<int>(m_alive), ticket, open](Text text) {
      if (alive.expired() || !m_load.current(ticket)) {
        return;
      }
      if (!text) {
        closeSoon();
        return;
      }
      open(std::move(*text));
    });
  }

  std::filesystem::path PinWindow::note() const {
    const std::filesystem::path* shown = m_hub.notes().shownPath(View::Pinned);
    return !m_asked.empty() ? m_asked : shown != nullptr ? *shown : std::filesystem::path();
  }

  void PinWindow::closeSoon() { m_window.deferClose(m_close); }

  void PinWindow::setCatalogue(std::shared_ptr<const Catalogue> catalogue) {
    m_catalogue = std::move(catalogue);
    refreshFooter();
  }

  std::unique_ptr<Node> PinWindow::build(float width, float height) {
    const float s = m_window.uiScale();
    auto root = std::make_unique<Frame>([this](float w, float h) { arrange(w, h); });
    m_root = root.get();

    auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    head->setPadding(0.0F, Tokens::spaceP8 * s, 0.0F, Tokens::spaceP16 * s);
    head->addChild(ui::glyph({.glyph = "pin",
                              .glyphSize = Tokens::sizeSymbol * s,
                              .color = colorSpecFromRole(ColorRole::AccentText)}));
    head->addChild(ui::label({.text = i18n::tr("notes.pin.title"),
                              .fontSize = Tokens::typeBody.size * s,
                              .fontWeight = FontWeight::SemiBold,
                              .color = colorSpecFromRole(ColorRole::AccentText),
                              .maxLines = 1,
                              .flexGrow = 1.0F}));
    head->addChild(iconButton("x", i18n::tr("notes.pin.close"), s, [this] { closeSoon(); }));
    m_head = m_root->addChild(std::move(head));

    m_page.setScale(s);
    m_page.setClock(m_hour24());
    m_page.setReminds(m_reminds());
    m_pageNode = m_root->addChild(m_page.build(0.0F, 0.0F));

    auto footer = ui::label({.out = &m_footer,
                             .fontSize = Tokens::typeFootnote.size * s,
                             .color = colorSpecFromRole(ColorRole::Label2),
                             .maxLines = 1,
                             .ellipsize = TextEllipsize::End});
    m_root->addChild(std::move(footer));

    root->setSize(width, height);
    refreshFooter();
    m_drop.follow();
    return root;
  }

  void PinWindow::arrange(float width, float height) {
    if (m_root == nullptr) {
      return;
    }
    const float s = m_window.uiScale();
    // Mockup board 4: the top line, the line under the page, and the side inset they share.
    const float line = Tokens::spaceP48 * s;
    const float inset = (Tokens::spaceP16 + Tokens::spaceP4) * s;
    const float body = std::max(0.0F, height - 2.0F * line);
    m_head->setPosition(0.0F, 0.0F);
    m_head->setSize(width, line);
    m_pageNode->setPosition(0.0F, line);
    m_pageNode->setSize(width, body);
    m_page.resize(width, body);
    m_footer->setMaxWidth(std::max(0.0F, width - 2.0F * inset));
    m_footer->setPosition(inset, height - (Tokens::spaceP32 + Tokens::spaceP4) * s);
  }

  void PinWindow::refreshFooter() {
    if (m_footer == nullptr) {
      return;
    }
    const std::filesystem::path* shown = m_hub.notes().shownPath(View::Pinned);
    const Trouble trouble = m_hub.notes().trouble(View::Pinned);
    std::string text;
    bool warning = true;
    if (!m_failure.empty()) {
      text = m_failure;
    } else if (trouble == Trouble::NotSaved) {
      text = i18n::tr("notes.page.not-saved");
    } else if (trouble == Trouble::SavedBeside) {
      text = i18n::tr("notes.page.saved-beside");
    } else {
      warning = false;
      if (shown != nullptr) {
        const std::vector<desk::notes::Row>& rows = m_catalogue->rows;
        const auto row = std::ranges::find(rows, *shown, &desk::notes::Row::path);
        const std::string notebook = row != rows.end() ? row->notebook : shown->parent_path().string();
        text = i18n::tr("notes.pin.saved", "notebook", notebook.empty() ? i18n::tr("notes.places.all") : notebook);
        m_window.setTitle(row != rows.end() ? row->title : shown->stem().string());
      }
    }
    m_footer->setText(text);
    m_footer->setColor(colorSpecFromRole(warning ? ColorRole::WarningText : ColorRole::Label2));
    m_window.invalidate();
  }

  void PinWindow::failed(const char* key) {
    m_failure = i18n::tr(key);
    refreshFooter();
  }

  void PinWindow::settled() {
    const std::filesystem::path* shown = m_hub.notes().shownPath(View::Pinned);
    if (m_asked.empty() && !m_note.empty()) {
      // A deleted note is no longer kept on top; a new name is followed.
      const bool gone = shown == nullptr || m_hub.notes().shownGone(View::Pinned) || isDeleted(*shown);
      if (gone) {
        if (!m_hub.closing(View::Pinned)) {
          closeSoon();
        }
      } else if (*shown != m_note) {
        m_note = *shown;
        if (m_moved) {
          m_moved(m_note);
        }
      }
    }
    refreshFooter();
  }

} // namespace notes
