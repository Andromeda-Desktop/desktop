#include "viewer_window.h"

#include "annotations.h"
#include "app/app_loop.h"
#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "ui/controls/alert.h"
#include "ui/controls/button.h"

#include <algorithm>
#include <cstring>
#include <set>
#include <utility>

// The document goes on after its helper ended: a page it cannot draw, or a drive that stops answering.
namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    // More than these with no calm minute between them, and the person is asked.
    constexpr int kMostLosses = 5;
    constexpr std::chrono::minutes kCalm{1};
    // The first time can be the drive or a busy machine.
    constexpr int kTries = 2;
  } // namespace

  void ViewerWindow::watchHelper() {
    using preview::HelperClient;
    m_helper->keepChanges();
    std::set<HelperClient::About> refused;
    for (const auto& [about, times] : m_losses.over) {
      if (times >= kTries) {
        refused.insert(about);
      }
    }
    m_helper->refuse(std::move(refused));
    m_helper->setLost([this, generation = m_generation](const preview::HelperMsg& during) {
      if (generation != m_generation || (!m_lost && m_pages.empty() && !m_sheetView)) {
        return; // it never opened the document: the answer to Info says so
      }
      if (during.op == preview::op::Save) {
        ++m_losses.saves;
      }
      if (m_lost) {
        if (m_repeated < m_again.size() && HelperClient::isChange(during)) {
          kLog.warn("change {} ends the document reader and is left out", during.op);
          m_again.erase(m_again.begin() + static_cast<std::ptrdiff_t>(m_repeated));
          m_leftOut = true;
        }
      } else {
        m_lost = true;
        m_again = m_helper->takeChanges();
        if (m_changing > 0) {
          m_savedDepth.reset();
          m_copiedDepth.reset();
        }
      }
      if (during.op == preview::op::Render || during.op == preview::op::RenderTile || during.op == preview::op::Find || during.op == preview::op::Select ||
          during.op == preview::op::Links || during.op == preview::op::Marks || during.op == preview::op::Flow || during.op == preview::op::Flowing ||
          during.op == preview::op::Places || during.op == preview::op::HideFind || during.op == preview::op::Blocks || during.op == preview::op::Headings ||
          during.op == preview::op::Remarks || during.op == preview::op::Fields || during.op == preview::op::Outline || during.op == preview::op::Seals) {
        if (const auto about = HelperClient::about(during); ++m_losses.over[about] == kTries) {
          m_losses.count = 0; // the next one is not asked for it
          if (during.op == preview::op::Render && m_toast) {
            m_toast(i18n::tr("viewer.repair.page", "page", about.second + 1), {}, {});
          }
        }
      }
      // Whatever still waits for this helper, or holds an id of a page that is drawn again, is out of date.
      ++m_generation;
      DeferredCall::callLaterIfAlive(m_alive, [this, generation = m_generation] {
        if (generation == m_generation) {
          repair();
        }
      });
    });
  }

  void ViewerWindow::changeLater(const Change& change) {
    preview::HelperClient::Sent sent{.msg = change.msg, .payload = {change.payload.begin(), change.payload.end()}, .fd = change.fd};
    if (change.box) {
      sent.payload.resize(sizeof(RectF));
      std::memcpy(sent.payload.data(), &*change.box, sizeof(RectF));
    } else if (sent.fd == nullptr && !change.body.empty()) {
      sent.fd = std::make_shared<preview::SharedFd>(annot::sealedMemfd(change.body));
    }
    m_again.push_back(std::move(sent));
    m_savedDepth.reset();
    m_copiedDepth.reset();
    updateTitle();
  }

  void ViewerWindow::repair() {
    if (m_mode == Mode::Pdf) {
      // What is being written goes along, and the pages come back where they were.
      endNote();
      finishTyping();
      if (m_edit) {
        m_edit->finish();
      }
      saveViewState();
    }
    dropHelper();
    const auto now = std::chrono::steady_clock::now();
    m_losses.count = now - m_losses.last > kCalm ? 1 : m_losses.count + 1;
    m_losses.last = now;
    if (const bool changed = !m_file || !m_file->same(); changed || m_losses.count > kMostLosses) {
      tellNotRepaired(changed);
      return;
    }
    clearDocument();
    openPdf();
    rebuild();
  }

  // One after the other: a long history does not fit into the socket.
  void ViewerWindow::changeAgain(std::size_t done) {
    m_repeated = done;
    if (done == m_again.size()) {
      m_helper->request({.op = preview::op::Info}, [this, generation = m_generation](const preview::HelperReply& reply) {
        if (generation == m_generation && reply.msg.op == preview::op::InfoReply) {
          opened(reply.msg);
        }
      });
      return;
    }
    m_helper->request(m_again[done], [this, done, generation = m_generation](const preview::HelperReply& reply) {
      if (generation != m_generation) {
        return;
      }
      if (reply.msg.op == preview::op::EditReply) {
        m_depth = m_lastDepth = reply.msg.c;
      } else if (!reply.ok()) {
        kLog.warn("change {} refused again: {}", m_again[done].msg.op, reply.msg.a);
        m_leftOut = true;
      }
      changeAgain(done + 1);
    });
  }

  void ViewerWindow::repaired() {
    const bool back = std::exchange(m_bringingBack, false);
    if (back) {
      kLog.info("{} unsaved changes are back", m_repeated);
    } else {
      kLog.info("the document reader started again with {} changes", m_repeated);
    }
    m_lost = false;
    m_changing = 0;
    m_keptCount = 0; // some may be left out
    std::vector<preview::HelperClient::Sent> late(std::make_move_iterator(m_again.begin() + static_cast<std::ptrdiff_t>(m_repeated)),
                                                  std::make_move_iterator(m_again.end()));
    m_again.clear();
    for (preview::HelperClient::Sent& sent : late) {
      change({.msg = sent.msg, .body = {}, .fd = std::move(sent.fd), .payload = {sent.payload.begin(), sent.payload.end()}});
    }
    if (std::exchange(m_leftOut, false)) {
      m_savedDepth.reset();
      m_copiedDepth.reset();
      if (m_toast) {
        m_toast(i18n::tr("viewer.repair.left-out"), {}, {});
      }
    } else if (back && m_toast) {
      m_toast(i18n::tr("viewer.unsaved.back"), {}, {});
    }
    if (back) {
      m_keeps = true;
    }
    if (m_wordEdit) {
      m_wordEdit->goOn();
    }
    if (m_sheetView) {
      m_sheetView->start();
    }
    keepUnsaved();
    updateTitle();
    saveWaiting();
  }

  void ViewerWindow::tellNotRepaired(bool changed) {
    kLog.warn("{} has no document reader any more{}", m_path.string(), changed ? ": the file changed" : "");
    if (!unsaved() && changed) {
      const std::filesystem::path path = m_path;
      open(path, FileId::read(path), {});
      return;
    }
    fail(i18n::tr("viewer.errors.helper"));
    if (!unsaved()) {
      return;
    }
    const auto leave = [this] {
      m_waitingSave.reset();
      m_window.dismissSheet();
    };
    std::vector<ui::AlertButtonProps> buttons;
    if (!changed) {
      buttons.push_back({.text = i18n::tr("viewer.repair.retry"), .variant = ButtonVariant::Primary, .onClick = [this] {
                           m_window.dismissSheet();
                           m_losses.count = 0;
                           repair();
                         }});
    }
    buttons.push_back({.text = i18n::tr("viewer.tabs.close"), .onClick = leave});
    m_window.presentAlert({.title = i18n::tr("viewer.repair.title", "name", title()),
                           .titleEllipsize = TextEllipsize::Middle,
                           .body = i18n::tr(changed ? "viewer.repair.changed-body" : "viewer.repair.body"),
                           .buttons = std::move(buttons)},
                          leave);
  }

  void ViewerWindow::saveLater(const SaveTo& to, std::function<void()> then) {
    if (!m_waitingSave || then) {
      m_waitingSave = WaitingSave{.to = to, .own = !to.copy && to.over == m_identity, .then = std::move(then)};
    }
    // The person asks for it: past the tries it stopped at.
    if (m_lost && !m_helper && m_mode == Mode::Error) {
      m_losses.count = 0;
      repair();
    }
  }

  void ViewerWindow::saveWaiting() {
    if (auto waiting = std::exchange(m_waitingSave, std::nullopt)) {
      saveTo(waiting->own ? SaveTo{.over = m_identity} : waiting->to, std::move(waiting->then));
    }
  }

} // namespace viewer
