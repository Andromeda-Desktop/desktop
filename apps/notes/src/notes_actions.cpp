// What the user asks of a note: its menus, sheets and alerts, and sharing.
#include "notes_window.h"

#include "app/app_window.h"
#include "app/file_chooser.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "share/link_share.h"
#include "share/share_menu.h"
#include "ui/builders.h"
#include "ui/controls/alert.h"
#include "ui/style.h"

#include <algorithm>

namespace notes {

  namespace {
    constexpr Logger kLog("notes");

    using desk::notes::Failure;
    using Text = std::expected<std::string, Failure>;
    using Path = std::expected<std::filesystem::path, Failure>;
    using Made = std::expected<desk::notes::Document, Failure>;
    using Done = std::expected<void, Failure>;
  } // namespace

  void NotesWindow::newNote() {
    // An empty one is still on the page: that is the new note.
    if (!m_loading && m_notes.shownFresh()) {
      m_pageInFront = true;
      arrange();
      m_window.input().setFocus(nullptr);
      m_page.focus();
      return;
    }
    const std::string notebook = m_selection.place == Place::Notebook ? m_selection.notebook : std::string();
    m_library.create(notebook, {}, guarded<Made>([this](Made made) {
                       if (!made) {
                         actionFailed("notes.failed.create");
                         return;
                       }
                       // The other places would not list it.
                       if (m_selection.place != Place::All && m_selection.place != Place::Notebook) {
                         m_selection = {};
                         refreshSidebar();
                       }
                       search({});
                       m_load.cancel();
                       m_loading = false;
                       m_failure.clear();
                       m_shown = made->path;
                       m_pageInFront = true;
                       refreshList();
                       // The keys leave the search field for the new page.
                       m_window.input().setFocus(nullptr);
                       open(made->path, std::move(made->text), true, true);
                     }));
  }

  void NotesWindow::deleteShown() {
    if (m_notes.shownPath() == nullptr || m_loading) {
      return;
    }
    const std::filesystem::path note = m_shown;
    if (isDeleted(note)) {
      confirmDeleteForever(note);
    } else {
      deleteNote(note);
    }
  }

  void NotesWindow::showMenu(const std::filesystem::path& note, float sceneX, float sceneY) {
    std::vector<std::string> ids;
    const auto add = [&ids](std::vector<ContextMenuControlEntry>& to, ContextMenuControlEntry entry,
                            std::string command) {
      ids.push_back(std::move(command));
      entry.id = static_cast<std::int32_t>(ids.size());
      to.push_back(std::move(entry));
    };
    std::vector<ContextMenuControlEntry> entries;
    if (isDeleted(note)) {
      add(entries, {.label = i18n::tr("notes.commands.restore")}, "restore");
      add(entries, {.label = i18n::tr("notes.commands.delete-forever"), .glyph = "trash", .danger = true}, "forever");
    } else {
      const desk::notes::Row* entry = row(note);
      const std::string notebook = entry != nullptr ? entry->notebook : note.parent_path().string();
      ContextMenuControlEntry move{.label = i18n::tr("notes.commands.move"), .hasSubmenu = true};
      add(move.children, {.label = i18n::tr("notes.move.none"), .enabled = !notebook.empty()}, "move:");
      for (const std::string& name : m_catalogue->notebooks) {
        add(move.children, {.label = name, .enabled = name != notebook}, "move:" + name);
      }
      move.children.push_back({.separator = true});
      add(move.children, {.label = i18n::tr("notes.commands.new-notebook-more")}, "new-notebook");
      entries.push_back(std::move(move));
      entries.push_back(share::menuEntry(m_link, ids));
      entries.push_back({.separator = true});
      add(entries, {.label = i18n::tr("notes.commands.delete"), .glyph = "trash", .danger = true}, "delete");
    }
    m_window.openContextMenu(
        std::move(entries), sceneX, sceneY,
        [this, alive = std::weak_ptr<int>(m_alive), ids, note](std::int32_t id) {
          if (alive.expired() || id <= 0 || static_cast<std::size_t>(id) > ids.size()) {
            return;
          }
          const std::string& command = ids[static_cast<std::size_t>(id) - 1];
          if (command == "restore") {
            restoreNote(note);
          } else if (command == "forever") {
            confirmDeleteForever(note);
          } else if (command == "delete") {
            deleteNote(note);
          } else if (command == "new-notebook") {
            askNotebook([this, note](const std::string& name) { moveNote(note, name); });
          } else if (command.starts_with("move:")) {
            moveNote(note, command.substr(5));
          } else {
            runShare(command, note);
          }
        });
  }

  void NotesWindow::showShare(const std::filesystem::path& note, float sceneX, float sceneY) {
    std::vector<std::string> ids;
    ContextMenuControlEntry share = share::menuEntry(m_link, ids);
    m_window.openContextMenu(
        std::move(share.children), sceneX, sceneY,
        [this, alive = std::weak_ptr<int>(m_alive), ids, note](std::int32_t id) {
          if (!alive.expired() && id > 0 && static_cast<std::size_t>(id) <= ids.size()) {
            runShare(ids[static_cast<std::size_t>(id) - 1], note);
          }
        },
        AppWindow::ContextMenuOrigin::Button);
  }

  void NotesWindow::runShare(const std::string& command, const std::filesystem::path& note) {
    // The read is queued behind the write, so the file that goes out holds what the page shows.
    apply(m_notes.flush());
    m_library.read(note, guarded<Text>([this, command, note](Text text) {
                     if (!text) {
                       actionFailed("notes.failed.share");
                       return;
                     }
                     const std::filesystem::path file = m_library.folder() / note;
                     constexpr std::string_view kDevice = "share.device:";
                     if (command.starts_with(kDevice) && m_link != nullptr) {
                       m_link->send(command.substr(kDevice.size()), {file},
                                    [this, alive = std::weak_ptr<int>(m_alive)](const std::string&,
                                                                                const std::string& error) {
                                      if (!alive.expired() && !error.empty()) {
                                        kLog.warn("share: {}", error);
                                        actionFailed("notes.failed.share");
                                      }
                                    });
                     } else if (command == "share.email") {
                       if (const std::string error = share::sendByEmail({file}); !error.empty()) {
                         kLog.warn("share: {}", error);
                         actionFailed("notes.failed.share");
                       }
                     }
                   }));
  }

  void NotesWindow::moveNote(const std::filesystem::path& note, const std::string& notebook) {
    m_failure.clear();
    apply(m_notes.move(note, notebook));
  }

  void NotesWindow::deleteNote(const std::filesystem::path& note) {
    m_failure.clear();
    apply(m_notes.remove(note));
  }

  void NotesWindow::restoreNote(const std::filesystem::path& note) {
    m_failure.clear();
    m_library.restore(note, guarded<Path>([this, note](Path restored) {
                        if (!restored) {
                          actionFailed("notes.failed.restore");
                        } else if (m_shown == note) {
                          closeNote();
                        }
                      }));
  }

  void NotesWindow::confirmDeleteForever(const std::filesystem::path& note) {
    const desk::notes::Row* entry = row(note);
    const std::string title = entry != nullptr ? entry->title : note.stem().string();
    const auto remove = [this, note] {
      m_window.dismissSheet();
      if (m_shown == note) {
        closeNote();
      }
      m_library.deleteForever(note, guarded<Done>([this](Done done) {
                                if (!done) {
                                  actionFailed("notes.failed.delete");
                                }
                              }));
    };
    m_window.presentAlert(
        {.title = i18n::tr("notes.delete.title", "title", title),
         .body = i18n::tr("notes.delete.body"),
         .excerpt = {},
         .buttons = {{.text = i18n::tr("common.actions.cancel"),
                      .onClick = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { m_window.dismissSheet(); }); }},
                     {.text = i18n::tr("notes.commands.delete-forever"),
                      .variant = ButtonVariant::Destructive,
                      .onClick = [this, remove] { DeferredCall::callLaterIfAlive(m_alive, remove); }}}},
        [this] { m_window.dismissSheet(); });
  }

  void NotesWindow::askNotebook(std::function<void(const std::string&)> made) {
    auto name = std::make_shared<std::string>();
    const auto submit = [this, name, made = std::move(made)] {
      DeferredCall::callLaterIfAlive(m_alive, [this, name, made] {
        const auto from = name->find_first_not_of(' ');
        if (from == std::string::npos || !m_window.hasSheet()) {
          return;
        }
        m_window.dismissSheet();
        const std::string wanted = name->substr(from, name->find_last_not_of(' ') - from + 1);
        using Name = std::expected<std::string, Failure>;
        m_library.createNotebook(wanted, guarded<Name>([this, made](Name folder) {
                                   if (!folder) {
                                     actionFailed("notes.failed.notebook");
                                     return;
                                   }
                                   made(*folder);
                                 }));
      });
    };
    m_window.presentSheet(
        [this, name, submit](float s) -> std::unique_ptr<Node> {
          auto card = ui::alertFrame(s, Tokens::componentDialogAlertWidth);
          card->addChild(ui::label({.text = i18n::tr("notes.commands.new-notebook"),
                                    .fontSize = Tokens::typeHeadline.size * s,
                                    .fontWeight = FontWeight::SemiBold,
                                    .color = colorSpecFromRole(ColorRole::Label1)}));
          card->addChild(ui::input({.value = *name,
                                    .placeholder = i18n::tr("notes.notebook.name"),
                                    .fontSize = Tokens::typeBody.size * s,
                                    .onChange = [name](const std::string& value) { *name = value; },
                                    .onSubmit = [submit](const std::string&) { submit(); },
                                    .configure = [this](Input& input) {
                                      input.selectAll();
                                      m_window.input().setFocus(input.inputArea());
                                    }}));
          auto buttons = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End,
                                  .gap = Tokens::spaceP8 * s});
          buttons->setPadding(Tokens::spaceP16 * s, 0.0F, 0.0F, 0.0F);
          buttons->addChild(ui::button({.text = i18n::tr("common.actions.cancel"),
                                        .fontSize = Tokens::typeBody.size * s,
                                        .variant = ButtonVariant::Default,
                                        .onClick = [this] {
                                          DeferredCall::callLaterIfAlive(m_alive,
                                                                         [this] { m_window.dismissSheet(); });
                                        }}));
          buttons->addChild(ui::button({.text = i18n::tr("notes.notebook.create"),
                                        .fontSize = Tokens::typeBody.size * s,
                                        .variant = ButtonVariant::Primary,
                                        .onClick = submit}));
          card->addChild(std::move(buttons));
          return card;
        },
        [this] { m_window.dismissSheet(); });
  }

  void NotesWindow::actionFailed(const char* key) {
    m_failure = i18n::tr(key);
    refreshPage();
  }

  void NotesWindow::askAboutUnsaved() {
    const std::optional<Failure> why = m_copying ? std::nullopt : m_notes.stuck();
    if (why.has_value() == m_asking) {
      return;
    }
    m_asking = why.has_value();
    if (!why) {
      m_window.dismissSheet();
      return;
    }
    const auto later = [this](void (NotesWindow::*answer)()) {
      return [this, answer] { DeferredCall::callLaterIfAlive(m_alive, [this, answer] { (this->*answer)(); }); };
    };
    const auto discard = [this] {
      DeferredCall::callLaterIfAlive(m_alive, [this] {
        m_asking = false;
        m_window.dismissSheet();
        for (const Unsaved& text : m_notes.unsaved()) {
          m_notes.drop(text.id, text.revision);
        }
        settled();
      });
    };
    m_window.presentAlert(
        {.title = i18n::tr("notes.unsaved.title"),
         .body = i18n::tr(why == Failure::Refused ? "notes.unsaved.too-large" : "notes.unsaved.folder"),
         .excerpt = {},
         .buttons = {{.text = i18n::tr("notes.unsaved.keep"), .onClick = later(&NotesWindow::giveUpClose)},
                     {.text = i18n::tr("notes.unsaved.copy"),
                      .variant = ButtonVariant::Primary,
                      .onClick = later(&NotesWindow::saveCopies)},
                     {.text = i18n::tr("notes.unsaved.discard"),
                      .variant = ButtonVariant::Destructive,
                      .onClick = discard}},
         .defaultIndex = 1},
        [this] { giveUpClose(); });
  }

  void NotesWindow::giveUpClose() {
    if (std::exchange(m_asking, false)) {
      m_window.dismissSheet();
    }
    m_copying = false;
    m_closing = false;
    m_notes.keepOpen();
    settled();
  }

  void NotesWindow::saveCopies() {
    m_asking = false;
    m_window.dismissSheet();
    m_copying = true;
    copyNext(m_notes.unsaved());
  }

  void NotesWindow::copyNext(std::vector<Unsaved> texts) {
    if (texts.empty()) {
      m_copying = false;
      settled();
      return;
    }
    const Unsaved text = std::move(texts.back());
    texts.pop_back();
    m_window.exportHandle([this, alive = std::weak_ptr<int>(m_alive), text, texts](const std::string& parent) {
      if (alive.expired()) {
        return;
      }
      m_chooser->saveFile(
          parent, i18n::tr("notes.unsaved.choose"), text.path.filename().string(),
          [this, alive, text, texts](std::optional<std::filesystem::path> file) {
            if (alive.expired()) {
              return;
            }
            if (!file) {
              giveUpClose();
              return;
            }
            // As it is now: more may have been typed while the dialog was up.
            Unsaved now = text;
            for (Unsaved& current : m_notes.unsaved()) {
              if (current.id == text.id) {
                now = std::move(current);
              }
            }
            m_library.writeCopy(*file, now.text, guarded<Done>([this, now, texts](Done done) {
                                  if (!done) {
                                    giveUpClose();
                                    actionFailed("notes.failed.copy");
                                    return;
                                  }
                                  m_notes.drop(now.id, now.revision);
                                  copyNext(texts);
                                }));
          });
    });
  }

} // namespace notes
