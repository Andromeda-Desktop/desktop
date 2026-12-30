#include "seal_view.h"

#include "annotations.h"
#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/sys/secure_wipe.h"
#include "app/file_chooser.h"
#include "i18n/i18n.h"
#include "new_file.h"
#include "protocols/async_file_writer.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <ctime>
#include <glib.h>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer.seal");

    // The popover's measures, before the ui scale.
    constexpr float kInner = 380.0F;
    constexpr float kChoice = 56.0F; // a row with a line under its name
    constexpr std::size_t kMostKeys = 4;
    constexpr std::size_t kLongest = 128; // bytes of a name or a password
    const float& pad() { return Tokens::spaceP16; }
    const float& gap() { return Tokens::spaceP12; }
    const float& row() { return Tokens::sizeControlM; }
    const float& line() { return Tokens::typeBody.line; }
    const float& small() { return Tokens::typeFootnote.line; }

    std::unique_ptr<Label> words(std::string text, float s, ColorRole role, FontWeight weight = FontWeight::Normal, float width = kInner) {
      return ui::label({.text = std::move(text), .fontSize = Tokens::typeBody.size * s, .fontWeight = weight, .color = colorSpecFromRole(role),
                        .height = line() * s, .maxWidth = width * s, .maxLines = 1, .ellipsize = TextEllipsize::End});
    }
    std::unique_ptr<Label> under(std::string text, float s, ColorRole role = ColorRole::Label2, float width = kInner, int lines = 1) {
      return ui::label({.text = std::move(text), .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(role),
                        .height = small() * static_cast<float>(lines) * s, .maxWidth = width * s, .maxLines = lines, .ellipsize = TextEllipsize::End});
    }

    // Reads the file with the open place, signs all but that place and writes the signature there.
    keys::Fault fill(int fd, std::uint64_t at, std::uint32_t room, const std::string& id, const std::string& password) {
      struct stat st{};
      if (fstat(fd, &st) != 0 || st.st_size <= 0 || at == 0 || at + room + 1 > static_cast<std::uint64_t>(st.st_size)) {
        return keys::Fault::Failed;
      }
      const auto size = static_cast<std::size_t>(st.st_size);
      void* map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
      if (map == MAP_FAILED) {
        return keys::Fault::Failed;
      }
      const std::span<const std::uint8_t> all(static_cast<const std::uint8_t*>(map), size);
      // The brackets go with the place.
      const std::array<std::span<const std::uint8_t>, 2> parts{all.first(at - 1), all.subspan(at + room + 1)};
      const keys::Signature made = keys::sign(id, password, parts);
      munmap(map, size);
      if (made.fault != keys::Fault::None) {
        return made.fault;
      }
      std::string hex;
      hex.reserve(made.der.size() * 2);
      for (const std::uint8_t b : made.der) {
        hex += "0123456789ABCDEF"[b >> 4];
        hex += "0123456789ABCDEF"[b & 15];
      }
      if (hex.size() > room) {
        return keys::Fault::Failed;
      }
      for (std::size_t done = 0; done < hex.size();) {
        const ssize_t n = pwrite(fd, hex.data() + done, hex.size() - done, static_cast<off_t>(at + done));
        if (n <= 0) {
          return keys::Fault::Failed;
        }
        done += static_cast<std::size_t>(n);
      }
      return keys::Fault::None;
    }

    // Undoes a removal; `bytes` stay until the certificate is on the disk again. `shown` runs once it is.
    void putBack(const std::string& id, const std::shared_ptr<std::string>& bytes,
                 const std::function<void(std::string, std::string, std::function<void()>)>& toast,
                 const std::function<void()>& shown) {
      andromeda::runFileOpAsync(
          [id, bytes] { return keys::restore(id, *bytes); },
          [id, bytes, toast, shown](bool ok) {
            if (ok) {
              util::secureWipe(*bytes);
              shown();
              return;
            }
            toast(i18n::tr("viewer.seal.not-put-back"), i18n::tr("viewer.commands.undo"),
                  [id, bytes, toast, shown] { putBack(id, bytes, toast, shown); });
          }
      );
    }
  } // namespace

  std::string sealTime(std::int64_t seconds, bool shortly) {
    const std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> time(g_date_time_new_from_unix_local(seconds), g_date_time_unref);
    if (!time) {
      return {};
    }
    // The clock this computer shows: 12 or 24 hours.
    const std::unique_ptr<char, decltype(&g_free)> clock(g_date_time_format(time.get(), "%p"), g_free);
    const bool half = clock && *clock != 0;
    const char* format = shortly ? (half ? "%-e %b %Y, %-I:%M %p" : "%-e %b %Y, %H:%M") : (half ? "%-e %B %Y, %-I:%M %p" : "%-e %B %Y, %H:%M");
    const std::unique_ptr<char, decltype(&g_free)> text(g_date_time_format(time.get(), format), g_free);
    return text ? std::string(text.get()) : std::string{};
  }

  SealView::SealView(Host host) : m_host(std::move(host)), m_name(keys::ownName()) { load(); }

  SealView::~SealView() { forget(); }

  void SealView::forget() { util::secureWipe(m_password); }

  const keys::Key* SealView::chosen() const {
    const auto it = std::ranges::find(m_keys, m_chosen, &keys::Key::id);
    return it != m_keys.end() ? &*it : nullptr;
  }

  void SealView::load(std::string wanted) {
    auto found = std::make_shared<std::vector<keys::Key>>();
    andromeda::runFileOpAsync(
        [found] {
          *found = keys::list();
          return true;
        },
        [this, found, wanted = std::move(wanted), alive = std::weak_ptr<bool>(m_alive)](bool) {
          if (alive.expired()) {
            return;
          }
          m_keys = std::move(*found);
          m_chosen = std::ranges::contains(m_keys, wanted, &keys::Key::id) ? wanted : m_keys.empty() ? std::string{} : m_keys.front().id;
          if (m_keys.size() > kMostKeys) { // the one picked out always shows
            const auto it = std::ranges::find(m_keys, m_chosen, &keys::Key::id);
            std::rotate(m_keys.begin(), it, it + 1);
            m_keys.resize(kMostKeys);
          }
          m_busy = false;
          to(m_keys.empty() ? Page::Start : Page::Choose);
        });
  }

  void SealView::to(Page page) {
    m_page = page;
    m_host.changed();
  }

  std::pair<float, float> SealView::size() const {
    float h = pad() + line() + gap();
    const float fault = m_fault.empty() ? 0.0F : small() + gap();
    switch (m_page) {
    case Page::Loading: h += kChoice + gap(); break;
    case Page::Start: h += 2.0F * kChoice + gap() + 2.0F * small() + gap() + fault; break;
    case Page::Make: h += 2.0F * (row() + gap()) + 2.0F * small() + gap() + fault; break;
    case Page::Open: h += row() + gap() + fault; break;
    case Page::Choose:
      h += kChoice * static_cast<float>(m_keys.size()) + gap() + (chosen() != nullptr && chosen()->asks ? row() + gap() : 0.0F) + fault;
      break;
    }
    return {kInner + 2.0F * pad(), h + row() + pad()};
  }

  std::unique_ptr<Node> SealView::build(float s) {
    m_go = nullptr;
    auto panel = ui::column({.align = FlexAlign::Start, .gap = gap() * s, .padding = pad() * s, .fillWidth = true, .fillHeight = true});
    const float width = kInner * s;
    const auto heading = [&](std::string text) { panel->addChild(words(std::move(text), s, ColorRole::Label1, FontWeight::SemiBold)); };
    const auto fault = [&] {
      if (!m_fault.empty()) {
        panel->addChild(under(m_fault, s, ColorRole::DangerText));
      }
    };
    // Buttons at the end of the panel: the way back, then the step.
    auto buttons = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .width = width});
    const auto quiet = [&](const char* name, std::function<void()> run) {
      buttons->addChild(ui::button({.text = i18n::tr(name), .enabled = !m_busy, .variant = ButtonVariant::Ghost, .height = row() * s, .onClick = std::move(run)}));
    };
    const auto step = [&](const char* name, bool ready, std::function<void()> run) {
      buttons->addChild(ui::button({.out = &m_go, .text = i18n::tr(name), .enabled = ready && !m_busy, .variant = ButtonVariant::Primary,
                                    .height = row() * s, .onClick = std::move(run)}));
    };
    const auto field = [&](std::string& value, const char* hint, bool secret, bool first, std::function<bool()> ready, std::function<void()> run) {
      auto input = ui::input({.value = value, .placeholder = i18n::tr(hint), .fontSize = Tokens::typeBody.size * s, .controlHeight = row() * s,
                              .passwordMode = secret, .invalid = secret && !m_fault.empty(), .width = width,
                              .onChange =
                                  [this, &value, ready](const std::string& text) {
                                    value = text.substr(0, kLongest);
                                    if (m_go != nullptr) {
                                      m_go->setEnabled(!m_busy && ready());
                                    }
                                  },
                              .onSubmit =
                                  [this, ready, run = std::move(run)](const std::string&) {
                                    if (!m_busy && ready()) {
                                      run();
                                    }
                                  },
                              .submitOnFocusLoss = false});
      if (first) {
        input->inputArea()->setTabFocusKey(AppPopover::kFocusKey);
      }
      panel->addChild(std::move(input));
    };
    const auto later = [this](auto run) { // out of the button's own event: the content goes
      return [this, run] { DeferredCall::callLaterIfAlive(m_alive, run); };
    };
    // One of several: a sign, a name and a line under it.
    const auto choice = [&](Flex& to, const char* glyph, std::string name, std::string about, bool first, std::function<void()> run) {
      auto button = ui::button({.variant = ButtonVariant::Ghost, .padding = 0.0F, .radius = Style::scaledRadius(Tokens::radiusR8, s),
                                .width = width, .height = kChoice * s, .onClick = std::move(run)});
      auto inner = ui::row({.align = FlexAlign::Center, .gap = gap() * s, .paddingH = gap() * s, .width = width, .height = kChoice * s});
      inner->addChild(ui::glyph({.glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s, .color = colorSpecFromRole(ColorRole::Label2)}));
      const float room = kInner - Tokens::sizeSymbol - 3.0F * gap() - Tokens::sizeControlS;
      inner->addChild(ui::column({.align = FlexAlign::Start}, words(std::move(name), s, ColorRole::Label1, FontWeight::Normal, room),
                                 under(std::move(about), s, ColorRole::Label2, room)));
      inner->setHitTestVisible(false);
      button->addChild(std::move(inner));
      if (first) {
        button->inputArea()->setTabFocusKey(AppPopover::kFocusKey);
      }
      to.addChild(std::move(button));
    };

    switch (m_page) {
    case Page::Loading:
      heading(i18n::tr("viewer.seal.title"));
      panel->addChild(ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .width = width, .height = kChoice * s},
                              ui::spinner({.color = colorSpecFromRole(ColorRole::Label2), .spinnerSize = Tokens::sizeSymbol * s})));
      quiet("common.actions.cancel", later([this] { m_host.back(); }));
      break;

    case Page::Start: {
      heading(i18n::tr("viewer.seal.title"));
      auto rows = ui::column({.align = FlexAlign::Start});
      choice(*rows, "pencil", i18n::tr("viewer.seal.make"), i18n::tr("viewer.seal.make-about"), true, later([this] {
               m_fault.clear();
               to(Page::Make);
             }));
      choice(*rows, "certificate", i18n::tr("viewer.seal.bring"), i18n::tr("viewer.seal.bring-about"), false, later([this] { bring(); }));
      panel->addChild(std::move(rows));
      panel->addChild(under(i18n::tr("viewer.seal.token-hint"), s, ColorRole::Label2, kInner, 2));
      fault();
      quiet("common.actions.cancel", later([this] {
              m_fault.clear();
              if (m_keys.empty()) {
                m_host.back();
              } else {
                to(Page::Choose);
              }
            }));
      break;
    }

    case Page::Make: {
      heading(i18n::tr("viewer.seal.make-title"));
      const auto ready = [this] { return m_name.find_first_not_of(' ') != std::string::npos; };
      field(m_name, "viewer.seal.name", false, true, ready, [this] { make(); });
      field(m_password, "viewer.seal.new-password", true, false, ready, [this] { make(); });
      panel->addChild(under(i18n::tr("viewer.seal.make-honest"), s, ColorRole::Label2, kInner, 2));
      fault();
      quiet("common.actions.cancel", later([this] {
              forget();
              m_fault.clear();
              to(Page::Start);
            }));
      buttons->addChild(ui::row({.flexGrow = 1.0F}));
      step("viewer.seal.make-it", ready(), [this] { make(); });
      break;
    }

    case Page::Open: {
      heading(i18n::tr("viewer.seal.open-title", "name", m_file.filename().string()));
      const auto ready = [this] { return !m_password.empty(); };
      field(m_password, "viewer.seal.password", true, true, ready, [this] { add(true); });
      fault();
      quiet("common.actions.cancel", later([this] {
              forget();
              m_fault.clear();
              to(Page::Start);
            }));
      buttons->addChild(ui::row({.flexGrow = 1.0F}));
      step("viewer.seal.add", ready(), [this] { add(true); });
      break;
    }

    case Page::Choose: {
      heading(i18n::tr("viewer.seal.title"));
      auto rows = ui::column({.align = FlexAlign::Start});
      const keys::Key* now = chosen();
      for (const keys::Key& key : m_keys) {
        const std::string about = key.token ? i18n::tr("viewer.seal.on-token", "issuer", key.issuer.empty() ? i18n::tr("viewer.seal.own") : key.issuer)
            : key.issuer.empty()            ? i18n::tr("viewer.seal.own")
                                            : i18n::tr("viewer.seal.by", "issuer", key.issuer);
        auto both = ui::node({.width = width, .height = kChoice * s});
        auto line = ui::column({.align = FlexAlign::Start, .width = width, .height = kChoice * s});
        choice(*line, &key == now ? "circle-check-filled" : "circle", key.name, about, false, later([this, id = key.id] {
                 if (m_chosen != id) {
                   m_chosen = id;
                   forget();
                   m_fault.clear();
                   to(Page::Choose);
                 }
               }));
        line->setSize(width, kChoice * s);
        both->addChild(std::move(line));
        if (!key.token) {
          const float side = Tokens::sizeControlS * s;
          auto away = ui::button({.glyph = std::string("x"), .glyphSize = Tokens::sizeSymbolInline * s, .variant = ButtonVariant::Ghost,
                                  .tooltip = i18n::tr("viewer.seal.remove"), .radius = side / 2.0F, .width = side, .height = side,
                                  .onClick = later([this, key] { drop(key); })});
          away->setParticipatesInLayout(false);
          away->setPosition(width - side - Tokens::spaceP8 * s, (kChoice * s - side) / 2.0F);
          away->setSize(side, side);
          both->addChild(std::move(away));
        }
        rows->addChild(std::move(both));
      }
      panel->addChild(std::move(rows));
      const bool asks = now != nullptr && now->asks;
      const auto ready = [this] { return chosen() != nullptr && (!chosen()->asks || !m_password.empty()); };
      if (asks) {
        field(m_password, now->token ? "viewer.seal.pin" : "viewer.seal.password", true, true, ready, [this] { seal(); });
      }
      fault();
      quiet("viewer.seal.another", later([this] {
              forget();
              m_fault.clear();
              to(Page::Start);
            }));
      buttons->addChild(ui::row({.flexGrow = 1.0F}));
      step("viewer.seal.seal", ready(), [this] { seal(); });
      if (!asks) {
        m_go->inputArea()->setTabFocusKey(AppPopover::kFocusKey);
      }
      break;
    }
    }
    panel->addChild(std::move(buttons));
    return panel;
  }

  void SealView::wrong(keys::Fault fault) {
    const keys::Key* key = chosen();
    const char* text = "viewer.seal.fault.failed";
    switch (fault) {
    case keys::Fault::Password: text = m_page == Page::Choose && key != nullptr && key->token ? "viewer.seal.fault.pin" : "viewer.seal.fault.password"; break;
    case keys::Fault::Locked: text = "viewer.seal.fault.locked"; break;
    case keys::Fault::Unreadable: text = m_page == Page::Choose ? "viewer.seal.fault.gone" : "viewer.seal.fault.unreadable"; break;
    case keys::Fault::NoKey: text = "viewer.seal.fault.no-key"; break;
    default: break;
    }
    m_fault = i18n::tr(text);
    m_busy = false;
    m_host.changed();
  }

  void SealView::make() {
    if (std::exchange(m_busy, true)) {
      return;
    }
    m_fault.clear();
    m_go->setEnabled(false);
    auto made = std::make_shared<keys::Added>();
    andromeda::runFileOpAsync(
        [made, name = m_name, password = m_password]() mutable {
          *made = keys::make(name, password);
          util::secureWipe(password);
          return true;
        },
        [this, made, alive = std::weak_ptr<bool>(m_alive)](bool) {
          if (alive.expired()) {
            return;
          }
          if (made->fault != keys::Fault::None) {
            wrong(made->fault);
            return;
          }
          kLog.info("a certificate was made here");
          load(made->id); // its password is still there for the seal
        });
  }

  void SealView::bring() {
    desk::FileChooser* chooser = m_host.chooser();
    if (chooser == nullptr || std::exchange(m_busy, true)) {
      return;
    }
    m_host.close();
    m_host.window->exportHandle([this, chooser, alive = std::weak_ptr<bool>(m_alive)](const std::string& parent) {
      if (alive.expired()) {
        return;
      }
      chooser->openFile(parent, i18n::tr("viewer.seal.bring"), [this, alive](std::optional<std::filesystem::path> path) {
        if (alive.expired()) {
          return;
        }
        m_busy = false;
        if (!path) {
          m_host.changed();
          return;
        }
        m_file = *path;
        forget();
        m_page = Page::Open;
        add(false);
      });
    });
  }

  void SealView::add(bool asked) {
    if (std::exchange(m_busy, true)) {
      return;
    }
    m_fault.clear();
    auto made = std::make_shared<keys::Added>();
    andromeda::runFileOpAsync(
        [made, file = m_file, password = m_password]() mutable {
          *made = keys::add(file, password);
          util::secureWipe(password);
          return true;
        },
        [this, asked, made, alive = std::weak_ptr<bool>(m_alive)](bool) {
          if (alive.expired()) {
            return;
          }
          if (made->fault == keys::Fault::Password && !asked) {
            m_busy = false; // it has one, so ask for it
            to(Page::Open);
          } else if (made->fault != keys::Fault::None) {
            if (made->fault != keys::Fault::Password) {
              m_page = Page::Start; // no password helps: pick another file
            }
            wrong(made->fault);
          } else {
            kLog.info("a certificate was added");
            load(made->id);
          }
        });
  }

  void SealView::drop(const keys::Key& key) {
    auto bytes = std::make_shared<std::string>(keys::remove(key.id));
    load();
    m_host.toast(i18n::tr("viewer.seal.removed", "name", key.name), i18n::tr("viewer.commands.undo"),
                 [this, id = key.id, bytes, toast = m_host.toast, alive = std::weak_ptr<bool>(m_alive)] {
                   putBack(id, bytes, toast, [this, id, alive] {
                     if (!alive.expired()) {
                       load(id);
                     }
                   });
                 });
  }

  // First whether the password is right, on a few bytes: nobody wants to hear that after saying where the copy goes.
  void SealView::seal() {
    if (chosen() == nullptr || std::exchange(m_busy, true)) {
      return;
    }
    m_fault.clear();
    m_go->setEnabled(false);
    auto made = std::make_shared<keys::Fault>();
    andromeda::runFileOpAsync(
        [made, id = m_chosen, password = m_password]() mutable {
          constexpr std::array<std::uint8_t, 4> kFew{'t', 'e', 's', 't'};
          const std::array<std::span<const std::uint8_t>, 1> parts{kFew};
          *made = keys::sign(id, password, parts).fault;
          util::secureWipe(password);
          return true;
        },
        [this, made, alive = std::weak_ptr<bool>(m_alive)](bool) {
          if (alive.expired()) {
            return;
          }
          if (*made != keys::Fault::None) {
            wrong(*made);
            return;
          }
          andromeda::runFileOpAsync([id = m_chosen] {
            keys::use(id);
            return true;
          });
          where();
        });
  }

  void SealView::where() {
    desk::FileChooser* chooser = m_host.chooser();
    if (chooser == nullptr) {
      m_busy = false;
      return;
    }
    m_host.close();
    const std::string name = i18n::tr("viewer.seal.file-name", "name", m_host.path.stem().string()) + ".pdf";
    m_host.window->exportHandle([this, chooser, name, alive = std::weak_ptr<bool>(m_alive)](const std::string& parent) {
      if (alive.expired()) {
        return;
      }
      chooser->saveFile(parent, i18n::tr("viewer.seal.where"), name, [this, alive](std::optional<std::filesystem::path> path) {
        if (alive.expired()) {
          return;
        }
        if (!path) {
          m_busy = false;
          m_host.changed();
          return;
        }
        if (g_ascii_strcasecmp(path->extension().c_str(), ".pdf") != 0) {
          *path += ".pdf";
        }
        write(*path);
      });
    });
  }

  void SealView::write(const std::filesystem::path& target) {
    const auto failed = [this] {
      m_busy = false;
      m_host.toast(i18n::tr("viewer.seal.not-sealed"), {}, {});
      m_host.changed();
    };
    const keys::Key* key = chosen();
    preview::HelperClient* helper = m_host.helper();
    const auto file = helper != nullptr && key != nullptr ? NewFile::at(target) : nullptr;
    if (!file) {
      failed();
      return;
    }
    SealLook look = m_host.look();
    look.name = key->name;
    const std::string time = sealTime(std::time(nullptr), true);
    look.line = look.pixels.empty() && !look.alone ? i18n::tr("viewer.seal.line-time", "time", time) // under the name
                                                   : i18n::tr("viewer.seal.line", "name", key->name, "time", time);
    const int body = annot::sealedMemfd(sealBody(look));
    const auto drop = [file, failed] { NewFile::finish(file, false, [failed](bool) { failed(); }); };
    const std::weak_ptr<bool> alive = m_alive;
    helper->request({.op = preview::op::SealLook}, body, [](const preview::HelperReply&) {});
    close(body);
    helper->request({.op = preview::op::SealOut}, file->fd(), [this, file, target, drop, alive](const preview::HelperReply& reply) {
      if (alive.expired()) {
        NewFile::finish(file, false, {});
        return;
      }
      if (reply.msg.op != preview::op::SealOpen) {
        kLog.warn("no place for a seal: {}", reply.msg.op == preview::op::Error ? reply.msg.a : 0);
        if (reply.msg.op == preview::op::Error && reply.msg.a == preview::kReadOnly) {
          NewFile::finish(file, false, {});
          m_fault = i18n::tr("viewer.seal.fault.no-more");
          m_busy = false;
          m_host.changed();
          return;
        }
        drop();
        return;
      }
      auto made = std::make_shared<keys::Fault>(keys::Fault::Failed);
      andromeda::runFileOpAsync(
          [made, file, at = reply.msg.a | static_cast<std::uint64_t>(reply.msg.b) << 32, room = reply.msg.c, id = m_chosen, password = m_password]() mutable {
            *made = fill(file->fd(), at, room, id, password);
            util::secureWipe(password);
            return true;
          },
          [this, made, file, target, alive](bool) {
            if (*made != keys::Fault::None) {
              NewFile::finish(file, false, {});
              if (!alive.expired()) {
                wrong(*made);
              }
              return;
            }
            NewFile::finish(file, true, [this, target, alive](bool ok) {
              if (alive.expired()) {
                return;
              }
              m_busy = false;
              if (!ok) {
                m_host.toast(i18n::tr("viewer.seal.not-sealed"), {}, {});
                m_host.changed();
                return;
              }
              kLog.info("sealed a copy");
              forget();
              m_host.saved();
              m_host.toast(i18n::tr("viewer.seal.sealed", "name", target.filename().string()), i18n::tr("viewer.copy.show"), [target] { showInFiles(target); });
              m_host.open(target); // last: this may go
            });
          });
    });
  }

} // namespace viewer
