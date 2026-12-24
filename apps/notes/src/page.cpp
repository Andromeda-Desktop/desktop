// Stand-in: the text in one wrapped, read-only label until the editing page replaces this file.
#include "page.h"

#include "ui/builders.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>

namespace notes {

  Page::Page(PageEvents events) : m_events(std::move(events)) {}
  Page::~Page() = default;

  std::unique_ptr<Node> Page::build(float width, float height) {
    auto root = ui::node({});
    root->addChild(ui::label({.out = &m_label, .text = m_body, .fontSize = Tokens::typeParagraph.size, .maxLines = 200}));
    root->setSize(width, height);
    resize(width, height);
    return root;
  }

  void Page::resize(float width, float /*height*/) {
    m_label->setPosition(Tokens::spaceP48 + Tokens::spaceP8, Tokens::spaceP16);
    m_label->setMaxWidth(std::max(0.0F, width - Tokens::spaceP48 - Tokens::spaceP40));
  }

  void Page::show(std::string body, std::filesystem::path /*folder*/, bool /*editable*/) { adopt(std::move(body)); }

  void Page::adopt(std::string body) {
    m_body = std::move(body);
    if (m_label != nullptr) {
      m_label->setText(m_body);
    }
  }

  std::string Page::body() const { return m_body; }
  void Page::focus() {}

} // namespace notes
