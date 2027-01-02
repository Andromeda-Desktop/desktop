// What stands in the caption whatever tool is in hand: Undo and Redo, Share, and Save with the way to a copy beside it.
#include "viewer_window.h"
#include "bar_parts.h"

#include "new_file.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "app/command_table.h"
#include "app/file_chooser.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "protocols/async_file_writer.h"
#include "share/link_share.h"
#include "share/share_menu.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <fcntl.h>
#include <glib.h>
#include <unistd.h>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");

    // Clear over the capsule, which has the colour.
    Button::ButtonPalette partPalette(bool unsaved) {
      const ColorSpec clear = clearColorSpec();
      const ColorSpec ink = colorSpecFromRole(unsaved ? ColorRole::OnAccent : ColorRole::Label1);
      const Button::ButtonStateColors rest{.bg = clear, .border = clear, .label = ink};
      Button::ButtonPalette p{.normal = rest, .hover = rest, .pressed = rest, .disabled = rest, .selected = rest};
      p.hover.bg = unsaved ? colorSpecFromRole(ColorRole::OnAccent, 0.14F) : colorSpecFromRole(ColorRole::Fill1);
      p.pressed.bg = unsaved ? colorSpecFromRole(ColorRole::OnAccent, 0.22F) : colorSpecFromRole(ColorRole::Fill2);
      p.disabled.label = colorSpecFromRole(ColorRole::Label2);
      return p;
    }
  } // namespace

  std::unique_ptr<Node> ViewerWindow::buildHistory() {
    m_undoButton = m_redoButton = nullptr;
    if (m_mode != Mode::Pdf || captionFit(m_window.contentSize().first) == CaptionFit::SaveAlone) {
      return nullptr;
    }
    const float s = m_window.uiScale();
    auto both = ui::row({.align = FlexAlign::Center});
    const auto step = [&](Button** out, const char* glyph, const char* tip, const char* command) {
      both->addChild(ui::button({.out = out, .glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s, .variant = ButtonVariant::Ghost,
                                 .tooltip = i18n::tr(tip), .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = Tokens::sizeControlM * s,
                                 .height = Tokens::sizeControlM * s, .onClick = [this, command] { m_window.commands().run(command); }}));
    };
    step(&m_undoButton, "arrow-back-up", "viewer.commands.undo", "edit.undo");
    // In the least room the name of the file needs its place; the key and the menu of the zoom have it.
    if (!office() || m_window.contentSize().first >= kRedoFrom * s) {
      step(&m_redoButton, "arrow-forward-up", "viewer.commands.redo", "edit.redo");
    }
    syncHistory();
    return both;
  }

  bool ViewerWindow::canUndo() const { return m_depth > 0 || (m_edit && m_edit->canUndo()); }

  // While words are open, the key goes to them alone.
  bool ViewerWindow::canRedo() const { return m_edit && m_edit->writing() ? m_edit->canRedo() : m_lastDepth > m_depth; }

  void ViewerWindow::syncHistory() {
    if (m_undoButton != nullptr) {
      m_undoButton->setEnabled(canUndo());
    }
    if (m_redoButton != nullptr) {
      m_redoButton->setEnabled(canRedo());
    }
  }

  std::unique_ptr<Node> ViewerWindow::buildSave() {
    const float s = m_window.uiScale();
    const float h = Tokens::sizeControlM * s;
    auto both = ui::row({.out = &m_saveBar, .align = FlexAlign::Center, .radius = h / 2.0F, .height = h});
    // As wide as the longer of its words: nothing beside it moves when the file is saved.
    auto word = ui::column({.align = FlexAlign::Stretch});
    word->addChild(ui::button({.out = &m_saveNow, .text = i18n::tr("viewer.commands.save"), .fontSize = Style::fontSizeBody * s,
                               .tooltip = i18n::tr("viewer.save.tip"), .paddingV = 0.0F, .paddingH = Tokens::spaceP12 * s, .radius = h / 2.0F,
                               .height = h, .onClick = [this] { m_window.commands().run("file.save"); }}));
    m_saveNow->label()->setFontWeight(FontWeight::SemiBold);
    for (const char* text : {"viewer.commands.save", "viewer.save.saved"}) {
      auto line = ui::row({.height = 0.0F});
      line->setPadding(0.0F, Tokens::spaceP12 * s);
      line->setHitTestVisible(false);
      line->setOpacity(0.0F);
      line->addChild(ui::label({.text = i18n::tr(text), .fontSize = Style::fontSizeBody * s, .fontWeight = FontWeight::SemiBold, .maxLines = 1}));
      word->addChild(std::move(line));
    }
    both->addChild(std::move(word));
    if (m_captionFit != CaptionFit::SaveAlone && !(office() && m_captionFit >= CaptionFit::NoShare)) {
      both->addChild(ui::box({.out = &m_saveLine, .width = std::max(1.0F, std::round(s)), .height = Tokens::spaceP16 * s}));
      both->addChild(ui::button({.out = &m_saveMore, .glyph = std::string("chevron-down"), .glyphSize = Tokens::sizeSymbolInline * s,
                                 .tooltip = i18n::tr("viewer.commands.save-copy"), .radius = h / 2.0F, .width = (Tokens::spaceP24 + Tokens::spaceP4) * s, .height = h,
                                 .onClick = [this] { m_window.commands().run("file.save-copy"); }}));
    }
    m_saveLook.reset();
    syncSave();
    return both;
  }

  void ViewerWindow::syncSave() {
    if (m_saveNow == nullptr) {
      return;
    }
    const SaveLook look = unsaved() || m_fresh ? SaveLook::Unsaved : m_savedHere ? SaveLook::Saved : SaveLook::Unchanged;
    if (std::exchange(m_saveLook, look) == look) {
      return;
    }
    const bool due = look == SaveLook::Unsaved;
    m_saveBar->setFill(colorSpecFromRole(due ? ColorRole::Accent : ColorRole::Fill2));
    if (m_saveMore != nullptr) {
      m_saveLine->setFill(due ? colorSpecFromRole(ColorRole::OnAccent, 0.35F) : colorSpecFromRole(ColorRole::Separator));
      m_saveMore->setCustomPalette(partPalette(due));
    }
    m_saveNow->setText(i18n::tr(look == SaveLook::Saved ? "viewer.save.saved" : "viewer.commands.save"));
    m_saveNow->setCustomPalette(partPalette(due));
    m_saveNow->setEnabled(due);
    m_window.invalidate();
  }

  // The file as Save would write it now, for another app: the one on the disk, or a copy of it with the changes.
  void ViewerWindow::fileToShare(std::function<void(const std::filesystem::path&)> ready) {
    endNote();
    finishTyping();
    if (m_edit) {
      m_edit->finish();
    }
    if (m_mode != Mode::Pdf || !unsaved() || !m_helper) {
      ready(m_path);
      return;
    }
    const auto failed = [this] {
      if (m_toast) {
        m_toast(i18n::tr("viewer.copy.not-saved"), {}, {});
      }
    };
    const std::filesystem::path path = placeToSend(m_path.filename().string());
    writeTo(path, [path, failed, ready = std::move(ready)](bool ok) { ok ? ready(path) : failed(); });
  }

  void ViewerWindow::writeTo(const std::filesystem::path& path, std::function<void(bool ok)> done) {
    auto file = m_helper ? NewFile::at(path) : nullptr;
    if (!file) {
      done(false);
      return;
    }
    // Locked as the file is: a password does not go because something was changed.
    m_stepEnds = true;
    m_helper->request({.op = preview::op::Save}, file->fd(),
                      [this, file, done = std::move(done), generation = m_generation](const preview::HelperReply& reply) {
                        NewFile::finish(file, reply.msg.op == preview::op::Saved && generation == m_generation,
                                        [alive = std::weak_ptr<bool>(m_alive), done](bool ok) {
                                          if (!alive.expired()) {
                                            done(ok);
                                          }
                                        });
                      });
  }

  // A Word file is copied as what it is.
  void ViewerWindow::saveWordCopy(desk::FileChooser* chooser) {
    if (chooser == nullptr) {
      return;
    }
    m_window.exportHandle([this, chooser, alive = std::weak_ptr<bool>(m_alive), generation = m_generation](const std::string& parent) {
      if (alive.expired()) {
        return;
      }
      const auto chosen = [this, alive, generation](std::optional<std::filesystem::path> path) {
        if (alive.expired() || !path || generation != m_generation) {
          return;
        }
        if (path->extension().empty()) {
          *path += m_path.extension();
        }
        writeTo(*path, [this, path = *path, depth = holdDepth()](bool ok) {
          kLog.info("copy {}", ok ? "saved" : "not saved");
          if (ok) {
            m_copiedDepth = *depth; // what the person typed is safe in the copy
          }
          if (m_toast && ok) {
            m_toast(i18n::tr("viewer.copy.saved", "name", path.filename().string()), i18n::tr("viewer.copy.show"), [path] { showInFiles(path); });
          } else if (m_toast) {
            m_toast(i18n::tr("viewer.copy.not-saved"), {}, {});
          }
        });
      };
      chooser->saveFile(parent, i18n::tr("viewer.copy.where"), freeName(m_path).filename().string(), chosen);
    });
  }

  void ViewerWindow::choosePlace(std::function<void()> then) {
    desk::FileChooser* chooser = m_chooser ? m_chooser() : nullptr;
    if (chooser == nullptr) {
      sayNotSaved("no file dialog");
      return;
    }
    m_window.exportHandle([this, chooser, then = std::move(then), alive = std::weak_ptr<bool>(m_alive), document = m_document](const std::string& parent) {
      if (alive.expired()) {
        return;
      }
      chooser->saveFile(parent, i18n::tr("viewer.new.where"), m_path.filename().string(),
                        [this, then, alive, document](std::optional<std::filesystem::path> path) {
                          if (alive.expired() || !path || document != m_document) {
                            return;
                          }
                          if (path->extension() != m_path.extension()) {
                            *path += m_path.extension(); // "Letter 2.1" too
                          }
                          saveTo({.at = std::move(path)}, then);
                        });
    });
  }

  void ViewerWindow::showShareMenu(LinkShare* link) {
    if (m_path.empty()) {
      return;
    }
    std::vector<std::string> ids;
    ContextMenuControlEntry share = share::menuEntry(link, ids);
    ids.push_back("file.copy-path");
    share.children.push_back({.id = static_cast<std::int32_t>(ids.size()), .label = i18n::tr("viewer.commands.copy-path"), .glyph = "link"});
    float x = 0.0F;
    float y = 0.0F;
    if (Button* anchor = m_shareButton && m_shareButton->visible() ? m_shareButton : m_zoomLabel) {
      Node::mapToScene(anchor, 0.0F, anchor->height(), x, y);
    }
    m_window.openContextMenu(std::move(share.children), x, y, [this, alive = std::weak_ptr<bool>(m_alive), ids, link](std::int32_t id) {
      if (alive.expired() || id <= 0 || static_cast<std::size_t>(id) > ids.size()) {
        return;
      }
      const std::string& command = ids[static_cast<std::size_t>(id) - 1];
      kLog.info("share {}", command);
      constexpr std::string_view kDevice = "share.device:";
      if (command.starts_with(kDevice) && link != nullptr) {
        fileToShare([this, link, device = command.substr(kDevice.size())](const std::filesystem::path& file) {
          const LinkShare::Device* phone = link->device(device);
          link->send(device, {file}, [this, alive = std::weak_ptr<bool>(m_alive), name = phone != nullptr ? phone->name : std::string{}](
                                         const std::string&, const std::string& error) {
            kLog.info("share result {}", error.empty() ? "sent" : error);
            if (!alive.expired() && m_toast) {
              m_toast(error.empty() ? i18n::tr("viewer.copy.sent", "name", name) : error, {}, {});
            }
          });
        });
      } else if (command == "share.email") {
        fileToShare([this](const std::filesystem::path& file) {
          if (const std::string error = share::sendByEmail({file}); !error.empty() && m_toast) {
            m_toast(error, {}, {});
          }
        });
      } else {
        m_window.commands().run(command);
      }
    }, AppWindow::ContextMenuOrigin::Button);
  }

} // namespace viewer
