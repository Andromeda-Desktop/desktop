#include "save_copy.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "app/file_chooser.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "copy_sheet.h"
#include "core/sys/secure_wipe.h"
#include "i18n/i18n.h"
#include "new_file.h"
#include "picture_node.h"
#include "protocols/async_file_writer.h"
#include "share/link_share.h"
#include "share/share_menu.h"
#include "protocols/uri.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/segmented.h"
#include "ui/controls/slider.h"
#include "ui/controls/toggle.h"
#include "ui/files/file_format.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <gio/gio.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr std::chrono::seconds kPatience{900}; // a book as a Word file takes its time; its message has a button that stops it
    constexpr std::chrono::milliseconds kRest{180}; // the slider rests before the copy is made again
    constexpr std::chrono::milliseconds kHold{220}; // the popover waits this long for what stands in it, then opens without
    constexpr std::chrono::milliseconds kTell{500}; // between two looks at how far a file is
    constexpr int kKeepFrom = 96;                   // the slider's end: pictures as they are
    constexpr float kDots = 200.0F;                 // per inch, of a page saved as a picture
    constexpr std::size_t kLongest = 128;           // bytes of a password

    // The popover's measures, before the ui scale.
    constexpr float kInner = 360.0F;
    constexpr float kTile = 84.0F;
    constexpr float kTiles = 4.0F; // in a row
    constexpr float kCropHeight = 96.0F;
    constexpr float kRow = 40.0F;
    const float& pad() { return Tokens::spaceP20; }
    const float& gap() { return Tokens::spaceP12; }
    const float& line() { return Tokens::typeBody.line; }

    // A sheet of paper with a coloured foot, as the kind of file it stands for.
    std::unique_ptr<Node> sheet(float s, std::uint32_t rgb, bool picture, bool table) {
      constexpr float w = 34.0F;
      constexpr float h = 42.0F;
      const auto put = [s](Node& on, float x, float y, float bw, float bh, ColorSpec fill, float r) {
        auto box = ui::box({.fill = fill, .radius = r * s, .width = bw * s, .height = bh * s});
        box->setParticipatesInLayout(false);
        box->setPosition(x * s, y * s);
        on.addChild(std::move(box));
      };
      auto page = ui::node({.width = w * s, .height = h * s});
      put(*page, 0, 0, w, h, fixedColorSpec(rgbHex(0xffffff)), 4);
      if (picture) {
        put(*page, 4, 4, w - 8, 22, fixedColorSpec(rgbHex(0xbfd6f2)), 2);
        put(*page, 4, 18, w - 8, 8, fixedColorSpec(rgbHex(0x6d9b6a)), 2);
        put(*page, 22, 7, 5, 5, fixedColorSpec(rgbHex(0xffffff)), 2.5F);
      } else if (table) {
        for (int i = 0; i < 12; ++i) {
          put(*page, 5.0F + 8.3F * static_cast<float>(i % 3), 6.0F + 5.5F * static_cast<float>(i / 3), 7.3F, 4.5F,
              fixedColorSpec(rgbHex(i < 3 ? 0x3f8a5c : 0xd0d0d5)), 0.7F);
        }
      } else {
        for (int i = 0; i < 4; ++i) {
          put(*page, 5, 7.0F + 5.0F * static_cast<float>(i), i == 3 ? 14.0F : 24.0F, 1.5F, fixedColorSpec(rgbHex(0xb4b4bb)), 0.7F);
        }
      }
      put(*page, 0, 30, w, 8, fixedColorSpec(rgbHex(rgb)), 0);
      put(*page, 0, 34, w, 8, fixedColorSpec(rgbHex(rgb)), 4);
      return page;
    }

    std::uint64_t sizeOf(const preview::HelperMsg& msg) { return msg.a | static_cast<std::uint64_t>(msg.b) << 32; }

    const char* officeExtension(bool excel) { return excel ? ".xlsx" : ".docx"; }

    // Clear over the tile's own fill; what is picked shows in the ring round it.
    Button::ButtonPalette tilePalette() {
      const ColorSpec clear = clearColorSpec();
      const Button::ButtonStateColors rest{.bg = clear, .border = clear, .label = colorSpecFromRole(ColorRole::Label1)};
      Button::ButtonPalette p{.normal = rest, .hover = rest, .pressed = rest, .disabled = rest, .selected = rest};
      p.hover.bg = colorSpecFromRole(ColorRole::Fill1);
      p.pressed.bg = colorSpecFromRole(ColorRole::Fill2);
      return p;
    }
  } // namespace

  SaveCopy::SaveCopy(Host host) : m_host(std::move(host)) {}

  SaveCopy::~SaveCopy() {
    if (m_stop) {
      m_host.toast = [](const std::string&, const std::string&, const std::function<void()>&) {};
      stopOffice(); // nothing half done stays behind
    }
    dropHelper();
    forgetPassword();
  }

  void SaveCopy::forgetPassword() {
    util::secureWipe(m_password);
    m_lock = false;
  }

  void SaveCopy::dropHelper() {
    ++m_generation;
    if (m_helper) {
      m_host.loop->removeSource(m_helper.get());
      m_helper.reset();
    }
  }

  bool SaveCopy::plain() const { return m_sharp >= kKeepFrom && !m_clean && !(m_lock && !m_password.empty()); }

  void SaveCopy::open(Host host) {
    if (m_writing) {
      m_host.toast(i18n::tr("viewer.copy.busy"), {}, {});
      return;
    }
    forgetPassword();
    const float scale = host.window->uiScale() * host.window->pixelScale();
    const bool known = m_helper && m_helper->alive() && m_info && !m_failed && host.version && m_host.path == host.path
        && m_host.version == host.version && m_cropScale == scale;
    if (!known) {
      dropHelper();
    }
    if (m_host.path != host.path) {
      // What one document was asked to lose is nothing to do to the next.
      m_sharp = 100;
      m_clean = false;
    }
    m_host = std::move(host);
    m_cropScale = scale;
    m_insides = {};
    m_words = Words::Yes;
    if (!known) {
      m_crops = {};
      m_info.reset();
      m_made.reset();
      m_failed = m_making = m_again = false;
    }
    // Opened at once it would stand there half empty, then grow and push its button down. The button it hangs under
    // answers the press meanwhile.
    m_waiting = true;
    m_host.shown(true);
    m_hold.start(kHold, [this] { present(); });
    if (known) { // the helper has it still
      ask();
    } else {
      load();
    }
  }

  void SaveCopy::present() {
    if (!std::exchange(m_waiting, false)) {
      return;
    }
    m_hold.stop();
    if (!m_host.window->popoverOpen()) { // one that was opened since stays
      m_host.window->openPopover(m_host.anchor(), kInner + 2.0F * pad(), height(), [this](float s) { return build(s); }, AppPopover::Side::Below,
                                [this, alive = std::weak_ptr<bool>(m_alive)](bool open) {
                                  if (alive.expired()) {
                                    return;
                                  }
                                  m_host.shown(open);
                                  if (!open) {
                                    forgetNodes();
                                  }
                                });
    }
    if (m_sheet == nullptr) {
      m_host.shown(false);
    }
  }

  void SaveCopy::arrived() {
    if (m_waiting) {
      present();
    } else {
      update();
    }
  }

  void SaveCopy::forgetNodes() {
    m_sheet = nullptr;
    m_tiles = {};
    m_ways.clear();
    m_save = nullptr;
    forgetRows();
  }

  void SaveCopy::forgetRows() {
    m_size = m_note = m_insideNote = nullptr;
    m_now = m_then = nullptr;
    m_noteRow = m_pictureRow = m_line = m_fieldRow = m_hiddenRow = m_sealedRow = m_insideRow = m_formatRow = nullptr;
  }

  void SaveCopy::openInside(Host host) {
    m_as = As::Pictures;
    m_inside = true;
    open(std::move(host));
  }

  void SaveCopy::load() {
    m_host.document([this, alive = std::weak_ptr<bool>(m_alive), generation = m_generation](std::shared_ptr<preview::SharedFd> fd) {
      if (alive.expired() || generation != m_generation) {
        return;
      }
      m_helper = fd ? preview::HelperClient::start(preview::HelperKind::Copy, "-", kPatience) : nullptr;
      if (!m_helper) {
        m_failed = true;
        arrived();
        return;
      }
      m_host.loop->addSource(m_helper.get());
      m_helper->request({.op = preview::op::CopyOpen}, fd->get(), [this, fd, generation](const preview::HelperReply& reply) {
        if (generation != m_generation) {
          return;
        }
        if (reply.msg.op != preview::op::CopyInfo) {
          kLog.warn("cannot read the document for a copy: {}", reply.msg.op == preview::op::Error ? reply.msg.a : 0);
          m_failed = true;
          arrived();
          return;
        }
        Info info{.bytes = sizeOf(reply.msg), .picture = reply.msg.d != 0, .hidden = reply.msg.e};
        if (reply.data != nullptr) {
          info.author.assign(reply.data->bytes().begin(), reply.data->bytes().end());
        }
        m_info = std::move(info);
        ask();
      });
    });
  }

  void SaveCopy::ask() {
    // First what the popover waits for, then the copy, which takes longer.
    if (m_as == As::Pdf && m_info->picture && m_crops[0].pixels.empty()) {
      requestCrop(false);
    } else if (office()) {
      askWords();
    } else {
      arrived();
    }
    askInside();
    remake();
  }

  void SaveCopy::sendMake(const std::string& password, std::function<void(std::optional<std::uint64_t>)> done) {
    std::vector<std::uint8_t> payload{m_sharp >= kKeepFrom || !m_info->picture ? preview::kCopyKeep : static_cast<std::uint8_t>(m_sharp),
                                      m_clean ? preview::kCopyClean : std::uint8_t{0}};
    payload.insert(payload.end(), password.begin(), password.end());
    m_helper->request({.op = preview::op::CopyMake}, payload, [this, done = std::move(done), generation = m_generation](const preview::HelperReply& reply) {
      if (generation == m_generation) {
        done(reply.msg.op == preview::op::CopyMade ? std::optional(sizeOf(reply.msg)) : std::nullopt);
      }
    });
    util::secureWipe(payload.data(), payload.size());
  }

  void SaveCopy::remake() {
    if (!m_helper || !m_info || m_failed) {
      return;
    }
    if (m_making) {
      m_again = true;
      return;
    }
    m_making = true;
    sendMake({}, [this](std::optional<std::uint64_t> bytes) {
      m_making = false;
      if (std::exchange(m_again, false)) {
        remake();
        return;
      }
      m_made = bytes;
      showSize();
      if (bytes && m_info->picture) {
        m_crops[1] = {};
        showThen();
      }
    });
  }

  void SaveCopy::showThen() {
    if (!m_crops[1].pixels.empty()) {
      return;
    }
    if (m_sharp < kKeepFrom) {
      requestCrop(true);
    } else if (!m_crops[0].pixels.empty()) {
      showCrop(true, m_crops[0]); // pictures that stay as they are
    }
  }

  void SaveCopy::showCrop(bool then, Crop crop) {
    PictureNode* node = then ? m_then : m_now;
    Crop& mine = m_crops[then ? 1 : 0];
    const bool first = node != nullptr && !std::exchange(m_shown[then ? 1 : 0], true);
    mine = std::move(crop);
    if (node == nullptr) {
      return;
    }
    node->show(mine.pixels, mine.width, mine.height);
    if (first) {
      fadeIn(node);
    }
    m_host.window->invalidatePopover();
  }

  void SaveCopy::requestCrop(bool then) {
    const float s = m_host.window->uiScale() * m_host.window->pixelScale();
    const auto w = static_cast<std::uint32_t>(std::lround((kInner - Tokens::spaceP8) / 2.0F * s));
    const auto h = static_cast<std::uint32_t>(std::lround(kCropHeight * s));
    m_helper->request({.op = preview::op::CopyCrop, .a = then ? 1U : 0U, .b = w, .c = h, .d = static_cast<std::uint32_t>(std::lround(s * 100.0F))},
                      [this, then, generation = m_generation](const preview::HelperReply& reply) {
                        const auto& m = reply.msg;
                        if (generation != m_generation) {
                          return;
                        }
                        if (m.op == preview::op::Page && reply.data != nullptr && m.b != 0 && m.b <= 2048 && m.c <= 2048 && m.b <= m.d / 4
                            && static_cast<std::uint64_t>(m.d) * m.c <= reply.data->bytes().size()) {
                          std::vector<std::uint8_t> pixels;
                          pixels.reserve(static_cast<std::size_t>(m.b) * m.c * 4);
                          for (std::uint32_t y = 0; y < m.c; ++y) {
                            const auto row = reply.data->bytes().subspan(static_cast<std::size_t>(y) * m.d, static_cast<std::size_t>(m.b) * 4);
                            pixels.insert(pixels.end(), row.begin(), row.end());
                          }
                          showCrop(then, {.pixels = std::move(pixels), .width = m.b, .height = m.c});
                          if (!then && m_sharp >= kKeepFrom) {
                            showThen();
                          }
                        }
                        if (!then) {
                          arrived();
                        }
                      });
  }

  void SaveCopy::showSize() {
    if (m_size == nullptr) {
      return;
    }
    if (m_failed) {
      m_size->setText(i18n::tr("viewer.copy.failed"));
      m_size->setColor(colorSpecFromRole(ColorRole::DangerText));
    } else if (m_info) {
      const std::string was = formatFileSize(m_info->bytes);
      const std::string now = m_made ? formatFileSize(*m_made) : was;
      m_size->setText(now == was ? was : i18n::tr("viewer.copy.size-was", "now", now, "was", was));
    }
    m_host.window->invalidatePopover();
  }

  void SaveCopy::update() {
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      if (m_sheet == nullptr) {
        return;
      }
      if (m_rowsAs != m_as) {
        showTiles();
        m_sheet->setRows(buildRows());
      } else {
        syncRows();
      }
      if (m_as == As::Pdf) {
        showSize();
      }
      m_save->setEnabled(canSave());
      for (Button* way : m_ways) {
        way->setEnabled(!m_failed);
      }
      m_host.window->resizePopover(m_host.anchor(), kInner + 2.0F * pad(), height(), AppPopover::Content::Kept);
    });
  }

  bool SaveCopy::canSave() const { return !m_failed && !(m_as == As::Pdf && m_lock && m_password.empty()); }

  float SaveCopy::height() const {
    float h = pad() + line() + gap() + kTile + gap();
    if (office()) {
      h += m_host.widths.size() > 1 ? Tokens::sizeControlM + gap() : 0.0F;
      h += noteShown() ? Tokens::typeFootnote.line + gap() : 0.0F;
    } else if (m_as == As::Pdf) {
      h += line() + gap();
      if (m_info && m_info->picture) {
        h += kCropHeight + gap() + Tokens::sizeControlS + gap();
      }
      h += 1.0F + gap() + kRow + gap() + (m_lock ? Tokens::sizeControlM + gap() : 0.0F);
      h += m_info && m_info->hidden != 0 ? kRow + gap() : 0.0F;
      h += m_host.sealed ? Tokens::typeFootnote.line + gap() : 0.0F;
    } else {
      h += (Tokens::sizeControlM + gap()) * (m_host.widths.size() > 1 ? 3.0F : 2.0F);
    }
    h += Tokens::sizeControlL + gap();
    const std::size_t ways = 1 + (m_host.link != nullptr ? m_host.link->devices().size() : 0);
    h += Tokens::sizeControlM * static_cast<float>((ways + 1) / 2);
    return h + pad() - Tokens::spaceP4;
  }

  std::unique_ptr<Label> SaveCopy::words(std::string text, ColorRole role, FontWeight weight) const {
    const float s = m_scale;
    return ui::label({.text = std::move(text), .fontSize = Tokens::typeBody.size * s, .fontWeight = weight, .color = colorSpecFromRole(role),
                      .height = line() * s, .maxLines = 1});
  }

  std::unique_ptr<Node> SaveCopy::build(float s) {
    forgetNodes();
    m_scale = s;
    auto head = ui::column({.align = FlexAlign::Start, .gap = gap() * s, .width = kInner * s});
    head->addChild(words(i18n::tr("viewer.copy.title"), ColorRole::Label1, FontWeight::SemiBold));
    head->addChild(buildTiles());
    auto sheet = std::make_unique<CopySheet>(std::move(head), buildFoot(), space());
    m_sheet = sheet.get();
    m_sheet->setRows(buildRows());
    if (m_as == As::Pdf) {
      showSize();
    }
    return sheet;
  }

  CopySheet::Space SaveCopy::space() const {
    return {.side = pad() * m_scale, .top = pad() * m_scale, .bottom = (pad() - Tokens::spaceP4) * m_scale, .gap = gap() * m_scale};
  }

  std::unique_ptr<Node> SaveCopy::buildTiles() {
    const float s = m_scale;
    auto tiles = ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP8 * s, .width = kInner * s});
    const auto tile = [&](As as, const char* name, std::uint32_t rgb) {
      Tile& kept = m_tiles[static_cast<std::size_t>(as)];
      const float w = (kInner - (kTiles - 1.0F) * Tokens::spaceP8) / kTiles * s;
      const float radius = Style::scaledRadius(Tokens::radiusR12, s);
      auto both = ui::node({.width = w, .height = kTile * s});
      auto back = ui::box({.out = &kept.back, .fill = colorSpecFromRole(ColorRole::Fill1), .radius = radius, .width = w, .height = kTile * s});
      back->setParticipatesInLayout(false);
      both->addChild(std::move(back));
      auto button = ui::button({.out = &kept.button, .variant = ButtonVariant::Ghost, .customPalette = tilePalette(), .padding = 0.0F, .radius = radius,
                                .width = w, .height = kTile * s, .onClick = [this, as] {
                                  m_as = as;
                                  askWords();
                                  update();
                                }});
      auto inner = ui::column({.align = FlexAlign::Center, .justify = FlexJustify::Center, .gap = Tokens::spaceP8 * s, .width = w, .height = kTile * s});
      inner->addChild(sheet(s, rgb, as == As::Pictures, as == As::Excel));
      inner->addChild(ui::label({.out = &kept.name, .text = i18n::tr(name), .fontSize = Tokens::typeFootnote.size * s, .maxLines = 1}));
      inner->setHitTestVisible(false);
      button->addChild(std::move(inner));
      button->setParticipatesInLayout(false);
      button->setSize(w, kTile * s);
      both->addChild(std::move(button));
      tiles->addChild(std::move(both));
    };
    tile(As::Pdf, "viewer.copy.pdf", 0xd4342c);
    tile(As::Word, "viewer.copy.word", 0x2b579a);
    tile(As::Excel, "viewer.copy.excel", 0x1e7145);
    tile(As::Pictures, "viewer.copy.pictures", 0x8a4bd0);
    showTiles();
    return tiles;
  }

  void SaveCopy::showTiles() {
    for (std::size_t i = 0; i < m_tiles.size(); ++i) {
      const bool on = static_cast<As>(i) == m_as;
      const Tile& tile = m_tiles[i];
      tile.back->setBorder(colorSpecFromRole(ColorRole::Accent), on ? 2.0F * m_scale : 0.0F);
      tile.button->setSelected(on);
      tile.name->setFontWeight(on ? FontWeight::SemiBold : FontWeight::Normal);
      tile.name->setColor(colorSpecFromRole(on ? ColorRole::Label1 : ColorRole::Label2));
    }
  }

  std::unique_ptr<CopySheet::Rows> SaveCopy::buildRows() {
    forgetRows();
    m_rowsAs = m_as;
    const float s = m_scale;
    const float width = kInner * s;
    auto rows = std::make_unique<CopySheet::Rows>(space());
    const auto pick = [&](std::vector<std::string> names, bool second, std::function<void(std::size_t)> picked, bool shown = true) {
      std::vector<ui::SegmentedOption> options;
      for (std::string& name : names) {
        options.push_back({.label = std::move(name)});
      }
      return rows->add(ui::segmented({.options = std::move(options), .selectedIndex = second ? 1U : 0U, .scale = s, .equalSegmentWidths = true,
                                      .width = width, .onChange = std::move(picked)}), shown);
    };
    if (m_as != As::Pdf && m_host.widths.size() > 1) {
      pick({i18n::tr("viewer.copy.all-pages", "count", m_host.widths.size()), i18n::tr("viewer.copy.this-page")}, !m_all, [this](std::size_t i) {
        m_all = i == 0;
        askWords();
      });
    }
    if (office()) {
      m_noteRow = rows->add(ui::label({.out = &m_note, .text = noteText(), .fontSize = Tokens::typeFootnote.size * s,
                                       .color = colorSpecFromRole(m_failed ? ColorRole::DangerText : ColorRole::Label2), .height = Tokens::typeFootnote.line * s,
                                       .maxWidth = width, .maxLines = 1, .ellipsize = TextEllipsize::End}), noteShown());
      return rows;
    }
    if (m_as == As::Pictures) {
      pick({i18n::tr("viewer.copy.of-pages"), i18n::tr("viewer.copy.inside")}, m_inside, [this](std::size_t i) {
        m_inside = i == 1;
        askInside();
        update();
      });
      // In the same place, one or the other.
      m_insideRow = rows->add(ui::label({.out = &m_insideNote, .text = insideText(), .fontSize = Tokens::typeBody.size * s, .color = colorSpecFromRole(ColorRole::Label2),
                                         .height = Tokens::sizeControlM * s, .maxWidth = width, .maxLines = 1, .ellipsize = TextEllipsize::End}), m_inside);
      m_formatRow = pick({"PNG", "JPEG"}, m_photo, [this](std::size_t i) { m_photo = i == 1; }, !m_inside);
      return rows;
    }

    auto size = ui::row({.align = FlexAlign::Center, .width = width, .height = line() * s});
    size->addChild(words(i18n::tr("viewer.copy.size"), ColorRole::Label1));
    size->addChild(ui::row({.flexGrow = 1.0F}));
    auto now = words("…", ColorRole::Label2);
    m_size = now.get();
    size->addChild(std::move(now));
    rows->add(std::move(size));
    m_line = rows->add(ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .width = width, .height = std::max(1.0F, 0.5F * s)}));
    rows->add(choice("lock", i18n::tr("viewer.copy.password"), i18n::tr("viewer.copy.password-about"), m_lock, [this](bool on) {
      m_lock = on;
      update();
    }));
    // Shown as it is typed: nobody can open the copy with a slip in it.
    auto field = ui::input({.value = m_password, .placeholder = i18n::tr("viewer.copy.password-type"), .fontSize = Tokens::typeBody.size * s,
                            .controlHeight = Tokens::sizeControlM * s, .passwordMode = true, .width = width,
                            .onChange = [this](const std::string& text) {
                              m_password = text.substr(0, kLongest);
                              if (m_save != nullptr) {
                                m_save->setEnabled(canSave());
                              }
                            },
                            .onSubmit = [this](const std::string&) { save(); }, .submitOnFocusLoss = false});
    field->setPasswordRevealed(true);
    field->inputArea()->setTabFocusKey(AppPopover::kFocusKey);
    m_fieldRow = rows->add(std::move(field), m_lock);
    if (m_host.sealed) {
      m_sealedRow = rows->add(ui::label({.text = i18n::tr("viewer.copy.sealed"), .fontSize = Tokens::typeFootnote.size * s,
                                         .color = colorSpecFromRole(ColorRole::Label2), .height = Tokens::typeFootnote.line * s, .maxLines = 1}));
    }
    addKnown(*rows, true);
    return rows;
  }

  void SaveCopy::addKnown(CopySheet::Rows& rows, bool shown) {
    if (!m_info) {
      return;
    }
    if (m_pictureRow == nullptr && m_info->picture) {
      m_pictureRow = rows.add(buildPictures(), shown, m_line);
      rows.show(m_pictureRow, true);
    }
    if (m_hiddenRow == nullptr && m_info->hidden != 0) {
      m_hiddenRow = rows.add(buildHidden(), shown, m_sealedRow);
      rows.show(m_hiddenRow, true);
    }
  }

  void SaveCopy::syncRows() {
    CopySheet::Rows& rows = *m_sheet->rows();
    if (office()) {
      if (noteShown()) { // one that goes keeps its words on the way
        m_note->setText(noteText());
        m_note->setColor(colorSpecFromRole(m_failed ? ColorRole::DangerText : ColorRole::Label2));
      }
      rows.show(m_noteRow, noteShown());
    } else if (m_as == As::Pictures) {
      m_insideNote->setText(insideText());
      rows.show(m_insideRow, m_inside);
      rows.show(m_formatRow, !m_inside);
    } else {
      rows.show(m_fieldRow, m_lock);
      addKnown(rows, false);
    }
  }

  std::string SaveCopy::noteText() const {
    const bool one = !m_all || m_host.widths.size() == 1;
    return i18n::tr(m_failed ? "viewer.copy.failed" : m_words == Words::Some ? "viewer.copy.scans-some" : one ? "viewer.copy.scans-one" : "viewer.copy.scans-all");
  }

  std::unique_ptr<Node> SaveCopy::buildPictures() {
    const float s = m_scale;
    const float width = kInner * s;
    const float w = (kInner - Tokens::spaceP8) / 2.0F * s;
    auto both = ui::column({.align = FlexAlign::Start, .gap = gap() * s, .width = width});
    auto crops = ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP8 * s, .width = width});
    for (const bool then : {false, true}) {
      auto holder = ui::node({.width = w, .height = kCropHeight * s});
      const float radius = Style::scaledRadius(Tokens::radiusR8, s);
      auto back = ui::box({.fill = colorSpecFromRole(ColorRole::Fill1), .radius = radius, .width = w, .height = kCropHeight * s});
      back->setParticipatesInLayout(false);
      holder->addChild(std::move(back));
      auto picture = std::make_unique<PictureNode>(w, kCropHeight * s, ImageFit::Cover, radius);
      picture->setParticipatesInLayout(false);
      const Crop& last = m_crops[then ? 1 : 0];
      m_shown[then ? 1 : 0] = !last.pixels.empty();
      if (!last.pixels.empty()) {
        picture->show(last.pixels, last.width, last.height);
      }
      (then ? m_then : m_now) = picture.get();
      holder->addChild(std::move(picture));
      auto tag = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * s, .fill = fixedColorSpec(rgbHex(0x26262b)),
                          .radius = 10.0F * s, .height = 20.0F * s, .opacity = 0.86F, .participatesInLayout = false});
      tag->addChild(ui::label({.text = i18n::tr(then ? "viewer.copy.then" : "viewer.copy.now"), .fontSize = Tokens::typeCaption.size * s,
                               .fontWeight = FontWeight::SemiBold, .color = fixedColorSpec(rgbHex(0xffffff)), .maxLines = 1}));
      tag->setPosition(Tokens::spaceP8 * s, (kCropHeight - 20.0F - Tokens::spaceP8) * s);
      holder->addChild(std::move(tag));
      crops->addChild(std::move(holder));
    }
    both->addChild(std::move(crops));
    auto slide = ui::row({.align = FlexAlign::Center, .gap = gap() * s, .width = width, .height = Tokens::sizeControlS * s});
    const auto end = [&](const char* name) {
      return ui::label({.text = i18n::tr(name), .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1});
    };
    slide->addChild(end("viewer.copy.smaller"));
    slide->addChild(ui::slider({.minValue = 0.0, .maxValue = 100.0, .step = 5.0, .value = static_cast<double>(m_sharp),
                                .controlHeight = Tokens::sizeControlS * s, .flexGrow = 1.0F, .onValueChanged = [this](double v) {
                                  m_sharp = static_cast<int>(std::lround(v));
                                  m_rest.start(kRest, [this] { remake(); });
                                }}));
    slide->addChild(end("viewer.copy.sharper"));
    both->addChild(std::move(slide));
    return both;
  }

  std::unique_ptr<Node> SaveCopy::choice(const char* glyph, std::string name, std::string about, bool on, std::function<void(bool)> changed) const {
    const float s = m_scale;
    auto r = ui::row({.align = FlexAlign::Center, .gap = gap() * s, .width = kInner * s, .height = kRow * s});
    r->addChild(ui::glyph({.glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s, .color = colorSpecFromRole(ColorRole::Label2)}));
    const float room = (kInner - Tokens::sizeSymbol - 2.0F * gap() - 48.0F) * s;
    r->addChild(ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F}, words(std::move(name), ColorRole::Label1),
                           ui::label({.text = std::move(about), .fontSize = Tokens::typeFootnote.size * s,
                                      .color = colorSpecFromRole(ColorRole::Label2), .maxWidth = room, .maxLines = 1,
                                      .ellipsize = TextEllipsize::End})));
    r->addChild(ui::toggle({.checkedImmediate = on, .scale = s, .onChange = std::move(changed)}));
    return r;
  }

  std::unique_ptr<Node> SaveCopy::buildHidden() {
    std::string about;
    const auto part = [&](std::uint32_t bit, std::string text) {
      if ((m_info->hidden & bit) != 0) {
        about += (about.empty() ? "" : ", ") + text;
      }
    };
    part(preview::kHiddenAuthor, i18n::tr("viewer.copy.hidden.author", "name", m_info->author));
    part(preview::kHiddenPlaces, i18n::tr("viewer.copy.hidden.places"));
    part(preview::kHiddenVersions, i18n::tr("viewer.copy.hidden.versions"));
    part(preview::kHiddenFiles, i18n::tr("viewer.copy.hidden.files"));
    part(preview::kHiddenScripts, i18n::tr("viewer.copy.hidden.scripts"));
    part(preview::kHiddenDetails, i18n::tr("viewer.copy.hidden.dates"));
    if (!about.empty()) {
      about.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(about.front())));
    }
    return choice("eraser", i18n::tr("viewer.copy.clean"), std::move(about), m_clean, [this](bool on) {
      m_clean = on;
      remake();
    });
  }

  std::unique_ptr<Node> SaveCopy::buildFoot() {
    const float s = m_scale;
    const float width = kInner * s;
    auto foot = ui::column({.align = FlexAlign::Start, .gap = gap() * s, .width = width});
    foot->addChild(ui::button({.out = &m_save, .text = i18n::tr("viewer.copy.save"), .enabled = canSave(), .variant = ButtonVariant::Primary,
                               .radius = Tokens::sizeControlL * s / 2.0F, .width = width, .height = Tokens::sizeControlL * s,
                               .onClick = [this] { save(); }}));
    m_save->inputArea()->setTabFocusKey(AppPopover::kFocusKey); // Return saves, unless a password is still to be typed
    auto ways = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .wrap = true, .gap = Tokens::spaceP8 * s, .width = width});
    const auto way = [&](const char* glyph, std::string name, std::string device) {
      auto button = ui::button({.text = std::move(name), .glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbolInline * s,
                                .enabled = !m_failed, .variant = ButtonVariant::Ghost, .maxWidth = kInner / 2.0F * s,
                                .radius = Style::scaledRadius(Tokens::radiusR8, s), .height = Tokens::sizeControlM * s,
                                .onClick = [this, device = std::move(device)] { send(device); }});
      m_ways.push_back(button.get());
      ways->addChild(std::move(button));
    };
    way("mail", i18n::tr("viewer.copy.email"), {});
    if (m_host.link != nullptr) {
      for (const LinkShare::Device& device : m_host.link->devices()) {
        if (device.connected) {
          way("device-mobile", device.name, device.id);
        }
      }
    }
    foot->addChild(std::move(ways));
    return foot;
  }

  void SaveCopy::save() {
    if (!canSave() || m_host.chooser == nullptr) {
      return;
    }
    const std::string stem = m_host.path.stem().string();
    if (nothingInside()) {
      return;
    }
    const bool folder = m_as == As::Pictures && manyPictures();
    const std::string name = office() ? stem + officeExtension(m_as == As::Excel) : m_as == As::Pdf ? i18n::tr("viewer.copy.name", "name", stem) + ".pdf" : folder ? stem : stem + pictureExtension();
    choose(name, folder);
  }

  bool SaveCopy::nothingInside() {
    if (m_as != As::Pictures || !m_inside) {
      return false;
    }
    const auto& found = m_insides[m_all ? 0 : 1];
    if (found && found->empty()) {
      m_host.toast(i18n::tr(m_all ? "viewer.copy.inside-none" : "viewer.copy.inside-none-here"), {}, {});
    }
    return !found || found->empty();
  }

  bool SaveCopy::manyPictures() const {
    return m_inside ? m_insides[m_all ? 0 : 1] && m_insides[m_all ? 0 : 1]->size() > 1 : m_all && m_host.widths.size() > 1;
  }

  const char* SaveCopy::pictureExtension() const {
    const auto& found = m_insides[m_all ? 0 : 1];
    return (m_inside ? found && !found->empty() && found->front().photo : m_photo) ? ".jpg" : ".png";
  }

  void SaveCopy::choose(const std::string& name, bool folder) {
    // Out of the button's own event: closing takes it away.
    DeferredCall::callLaterIfAlive(m_alive, [this, name, folder] {
      m_host.window->closePopover();
      m_host.window->exportHandle([this, name, folder, alive = std::weak_ptr<bool>(m_alive)](const std::string& parent) {
        if (alive.expired()) {
          return;
        }
        m_host.chooser->saveFile(parent, i18n::tr(folder ? "viewer.copy.where-folder" : "viewer.copy.where"), name,
                                 [this, alive](std::optional<std::filesystem::path> path) {
                                   if (alive.expired() || !path) {
                                     return;
                                   }
                                   if (m_as == As::Pictures) {
                                     const Pictured done = [this](bool ok, const std::filesystem::path& shown) { ended(ok, shown); };
                                     m_inside ? writeInside(*path, done) : writePictures(*path, done);
                                     return;
                                   }
                                   if (office()) {
                                     const char* extension = officeExtension(m_as == As::Excel);
                                     if (g_ascii_strcasecmp(path->extension().c_str(), extension) != 0) {
                                       *path += extension;
                                     }
                                     writeOffice(*path, [this, path = *path](bool ok, std::vector<OfficePlace> places) {
                                       ended(ok, path);
                                       if (ok && !places.empty()) {
                                         kLog.info("{} places to look at", places.size());
                                         m_host.look(std::move(places));
                                       }
                                     });
                                     return;
                                   }
                                   if (g_ascii_strcasecmp(path->extension().c_str(), ".pdf") != 0) {
                                     *path += ".pdf";
                                   }
                                   m_host.toast(i18n::tr("viewer.copy.saving", "name", path->filename().string()), {}, {});
                                   writePdf(*path, [this, path = *path](bool ok) {
                                     ended(ok, path);
                                     if (ok) {
                                       m_host.saved();
                                     }
                                   });
                                 });
      });
    });
  }

  void SaveCopy::writePdf(const std::filesystem::path& target, Written done) {
    if (!m_helper || !m_helper->alive() || !m_info) {
      done(false);
      return;
    }
    m_writing = true;
    sendMake(m_lock ? m_password : std::string{}, [this, target, done = std::move(done)](std::optional<std::uint64_t> made) {
      const auto file = made ? NewFile::at(target) : nullptr;
      if (!file) {
        kLog.warn("cannot write a copy: {}", made ? std::strerror(errno) : "it could not be made");
        m_writing = false;
        done(false);
        return;
      }
      m_helper->request({.op = preview::op::CopySave}, file->fd(), [this, file, done, generation = m_generation](const preview::HelperReply& reply) {
        NewFile::finish(file, generation == m_generation && reply.msg.op == preview::op::Saved,
                        [this, done, alive = std::weak_ptr<bool>(m_alive)](bool ok) {
                          if (!alive.expired()) {
                            m_writing = false;
                            done(ok);
                          }
                        });
      });
    });
    forgetPassword();
  }

  void SaveCopy::askWords() {
    if (!m_helper || !m_info || !office()) {
      return;
    }
    const auto count = static_cast<std::uint32_t>(m_host.widths.size());
    m_helper->request({.op = preview::op::CopyWords, .b = m_all ? 0U : static_cast<std::uint32_t>(m_host.page), .c = m_all ? count : 1U},
                      [this, generation = m_generation](const preview::HelperReply& reply) {
                        if (generation != m_generation || reply.msg.op != preview::op::CopyWorded) {
                          return;
                        }
                        const Words was = std::exchange(m_words, reply.msg.b == 0 ? Words::Yes : reply.msg.b < reply.msg.a ? Words::Some : Words::None);
                        if (m_waiting || was != m_words) {
                          arrived();
                        }
                      });
  }

  void SaveCopy::writeOffice(const std::filesystem::path& target, std::function<void(bool ok, std::vector<OfficePlace> places)> done) {
    const auto file = m_helper && m_helper->alive() ? NewFile::at(target) : nullptr;
    if (!file) {
      done(false, {});
      return;
    }
    m_writing = true;
    m_noTables = false;
    m_stop = [file, this] {
      dropHelper();
      m_writing = false;
      NewFile::finish(file, false, [](bool) {});
      m_host.toast({}, {}, {});
    };
    const std::string name = target.filename().string();
    const std::function<void()> stop = [this, alive = std::weak_ptr<bool>(m_alive), generation = m_generation] {
      if (!alive.expired() && generation == m_generation) {
        stopOffice();
      }
    };
    m_host.toast(i18n::tr("viewer.copy.saving", "name", name), i18n::tr("viewer.copy.stop"), stop);
    if (const auto far = std::make_shared<preview::SharedFd>(memfd_create("viewer-far", MFD_CLOEXEC)); far->get() >= 0 && ftruncate(far->get(), 4) == 0) {
      m_helper->request({.op = preview::op::CopyFar}, far->get(), [](const preview::HelperReply&) {});
      m_progress.startRepeating(kTell, [this, far, name, stop, last = 0U]() mutable {
        std::uint32_t now = 0;
        if (pread(far->get(), &now, sizeof(now), 0) == sizeof(now) && now / 10 > last && now < 1000) {
          last = now / 10;
          m_host.toast(i18n::tr("viewer.copy.saving-far", "name", name, "part", last), i18n::tr("viewer.copy.stop"), stop);
        }
      });
    }
    const std::size_t pages = m_host.widths.size();
    m_helper->request({.op = preview::op::CopyOffice, .a = m_as == As::Excel ? preview::kOfficeExcel : preview::kOfficeWord,
                       .b = m_all ? 0U : static_cast<std::uint32_t>(m_host.page), .c = m_all ? static_cast<std::uint32_t>(pages) : 1U},
                      file->fd(), [this, file, pages, done = std::move(done), generation = m_generation](const preview::HelperReply& reply) {
                        if (generation != m_generation) {
                          return; // stopped
                        }
                        m_progress.stop();
                        m_stop = nullptr;
                        std::optional<std::vector<OfficePlace>> places;
                        if (reply.msg.op == preview::op::CopyOfficed && reply.msg.b == 0) {
                          m_noTables = true;
                        } else if (reply.msg.op == preview::op::CopyOfficed) {
                          places = readOfficePlaces(reply.data != nullptr ? reply.data->bytes() : std::span<const std::uint8_t>{}, reply.msg.a, pages);
                        } else {
                          kLog.warn("no Office file: {}", reply.msg.op == preview::op::Error ? reply.msg.a : 0);
                        }
                        const bool made = places.has_value();
                        NewFile::finish(file, made, [this, done, places = std::move(places), alive = std::weak_ptr<bool>(m_alive)](bool ok) mutable {
                          if (!alive.expired()) {
                            m_writing = false;
                            done(ok, ok ? std::move(*places) : std::vector<OfficePlace>{});
                          }
                        });
                      });
  }

  void SaveCopy::stopOffice() {
    m_progress.stop();
    if (const auto stop = std::exchange(m_stop, nullptr)) {
      kLog.info("copy stopped");
      stop();
    }
  }

  void SaveCopy::writePictures(const std::filesystem::path& target, Pictured done) {
    const char* extension = m_photo ? ".jpg" : ".png";
    std::vector<std::pair<std::size_t, std::filesystem::path>> pages;
    std::filesystem::path shown;
    if (m_all && m_host.widths.size() > 1) {
      const std::filesystem::path folder = freeName(target);
      std::error_code ec;
      std::filesystem::create_directory(folder, ec);
      if (ec) {
        done(false, folder);
        return;
      }
      const std::size_t digits = std::to_string(m_host.widths.size()).size();
      // From the last to the first: the back of the list is done next.
      for (std::size_t i = m_host.widths.size(); i-- > 0;) {
        pages.emplace_back(i, folder / (i18n::tr("viewer.copy.page-name", "number", std::format("{:0{}}", i + 1, digits)) + extension));
      }
      shown = folder;
    } else {
      std::filesystem::path path = target;
      if (path.extension().empty()) {
        path += extension;
      }
      pages.emplace_back(m_all ? 0 : m_host.page, path);
      shown = path;
    }
    m_writing = true;
    if (pages.size() > 10) {
      m_host.toast(i18n::tr("viewer.copy.saving-pictures", "count", pages.size()), {}, {});
    }
    const std::size_t count = pages.size();
    writePicture(std::move(pages), count, [this, shown, done = std::move(done)](bool ok) {
      m_writing = false;
      done(ok, shown);
    });
  }

  std::string SaveCopy::insideText() const {
    const auto& [all, here] = m_insides;
    if (m_failed) {
      return i18n::tr("viewer.copy.failed");
    }
    if (!all || !here) {
      return i18n::tr("viewer.copy.inside-looking");
    }
    if (all->empty()) {
      return i18n::tr("viewer.copy.inside-none");
    }
    const std::string count = all->size() == 1 ? i18n::tr("viewer.copy.inside-one") : i18n::tr("viewer.copy.inside-many", "count", all->size());
    return m_host.widths.size() == 1 ? count : i18n::tr("viewer.copy.inside-here", "all", count, "here", here->size());
  }

  void SaveCopy::askInside() {
    if (!m_inside || m_as != As::Pictures || !m_helper || !m_info || m_insides[0]) {
      return;
    }
    const auto pages = static_cast<std::uint32_t>(m_host.widths.size());
    for (const bool here : {false, true}) {
      m_helper->request({.op = preview::op::CopyInside, .b = here ? static_cast<std::uint32_t>(m_host.page) : 0U, .c = here ? 1U : pages},
                        [this, here, generation = m_generation](const preview::HelperReply& reply) {
                          if (generation != m_generation) {
                            return;
                          }
                          std::vector<Inside> found;
                          if (reply.msg.op == preview::op::CopyInsideReply && reply.data != nullptr) {
                            const std::span<const std::uint8_t> bytes = reply.data->bytes();
                            found.resize(std::min<std::size_t>(reply.msg.a, bytes.size() / 8));
                            for (std::size_t i = 0; i < found.size(); ++i) {
                              std::array<std::uint32_t, 2> row{};
                              std::memcpy(row.data(), bytes.data() + i * 8, 8);
                              found[i] = {.page = row[0], .photo = row[1] == 1};
                            }
                          }
                          m_insides[here ? 1 : 0] = std::move(found);
                          if (here) {
                            kLog.debug("{} pictures inside, {} on this page", m_insides[0]->size(), m_insides[1]->size());
                            update();
                          }
                        });
    }
  }

  void SaveCopy::writeInside(const std::filesystem::path& target, Pictured done) {
    const auto& found = m_insides[m_all ? 0 : 1];
    if (!found || found->empty() || !m_helper || !m_helper->alive()) {
      done(false, target);
      return;
    }
    std::vector<std::pair<std::size_t, std::filesystem::path>> files;
    const auto extension = [&](std::size_t i) { return (*found)[i].photo ? ".jpg" : ".png"; };
    std::filesystem::path shown = target;
    if (found->size() == 1) {
      if (g_ascii_strcasecmp(shown.extension().c_str(), extension(0)) != 0) {
        shown += extension(0);
      }
      files.emplace_back(0, shown);
    } else {
      shown = freeName(target);
      std::error_code ec;
      std::filesystem::create_directory(shown, ec);
      if (ec) {
        done(false, shown);
        return;
      }
      const std::size_t digits = std::to_string(m_host.widths.size()).size();
      std::size_t most = 0; // on one page
      for (const Inside& one : *found) {
        most = std::max(most, static_cast<std::size_t>(std::ranges::count(*found, one.page, &Inside::page)));
        if (most > 9) {
          break;
        }
      }
      std::size_t number = 0;
      for (std::size_t i = 0; i < found->size(); ++i) {
        const std::uint32_t page = (*found)[i].page;
        number = i > 0 && (*found)[i - 1].page == page ? number + 1 : 1;
        const std::string name = i18n::tr("viewer.copy.inside-name", "page", std::format("{:0{}}", page + 1, digits), "number", std::format("{:0{}}", number, most > 9 ? 2 : 1));
        files.emplace_back(i, shown / (name + extension(i)));
      }
      std::ranges::reverse(files); // the back of the list is done next
    }
    m_writing = m_lifting = true;
    if (files.size() > 10) {
      m_host.toast(i18n::tr("viewer.copy.saving-pictures", "count", files.size()), {}, {});
    }
    // The helper writes the pictures it looked for last.
    m_helper->request({.op = preview::op::CopyInside, .b = m_all ? 0U : static_cast<std::uint32_t>(m_host.page),
                       .c = m_all ? static_cast<std::uint32_t>(m_host.widths.size()) : 1U}, [](const preview::HelperReply&) {});
    const std::size_t count = files.size();
    writePicture(std::move(files), count, [this, shown, done = std::move(done)](bool ok) {
      m_writing = m_lifting = false;
      done(ok, shown);
    });
  }

  void SaveCopy::writePicture(std::vector<std::pair<std::size_t, std::filesystem::path>> left, std::size_t count, Written done) {
    if (left.empty()) {
      done(true);
      return;
    }
    const auto [page, path] = left.back();
    left.pop_back();
    const auto file = m_helper && m_helper->alive() ? NewFile::at(path) : nullptr;
    if (!file) {
      done(false);
      return;
    }
    preview::HelperMsg lift{.op = preview::op::CopyLift, .a = static_cast<std::uint32_t>(page)};
    const float inches = m_host.widths[std::min(page, m_host.widths.size() - 1)] / 72.0F;
    m_helper->request(m_lifting ? lift
                                : preview::HelperMsg{.op = preview::op::CopyPicture, .a = static_cast<std::uint32_t>(page),
                                                     .b = static_cast<std::uint32_t>(std::clamp(inches * kDots, 64.0F, 8000.0F)), .c = m_photo ? 1U : 0U}, file->fd(),
                      [this, file, left = std::move(left), count, done, generation = m_generation](const preview::HelperReply& reply) mutable {
                        NewFile::finish(file, generation == m_generation && reply.msg.op == preview::op::Saved,
                                        [this, left = std::move(left), count, done = std::move(done), generation,
                                         alive = std::weak_ptr<bool>(m_alive)](bool ok) mutable {
                                          if (alive.expired()) {
                                            return;
                                          }
                                          if (!ok || generation != m_generation) {
                                            done(false);
                                            return;
                                          }
                                          writePicture(std::move(left), count, std::move(done));
                                        });
                      });
  }

  void SaveCopy::ended(bool ok, const std::filesystem::path& shown) {
    kLog.info("copy {}", ok ? "saved" : "not saved");
    if (!ok) {
      m_host.toast(i18n::tr(std::exchange(m_noTables, false) ? "viewer.copy.no-tables" : "viewer.copy.not-saved"), {}, {});
      return;
    }
    m_host.toast(i18n::tr("viewer.copy.saved", "name", shown.filename().string()), i18n::tr("viewer.copy.show"), [shown] { showInFiles(shown); });
  }

  void SaveCopy::send(const std::string& device) {
    if (nothingInside()) {
      return;
    }
    // The mail app or the phone reads the file later: it stays in the cache until the next one.
    std::error_code ec;
    const std::filesystem::path folder = std::filesystem::path(g_get_user_cache_dir()) / "andromeda" / "viewer" / "sent";
    std::filesystem::create_directories(folder, ec);
    std::filesystem::permissions(folder, std::filesystem::perms::owner_all, ec);
    for (const auto& old : std::filesystem::directory_iterator(folder, ec)) {
      if (std::filesystem::file_time_type::clock::now() - old.last_write_time(ec) > std::chrono::hours(24)) {
        std::filesystem::remove_all(old.path(), ec);
      }
    }
    const char* extension = office() ? officeExtension(m_as == As::Excel) : m_as == As::Pdf ? ".pdf" : manyPictures() ? "" : pictureExtension();
    const std::filesystem::path path = freeName(folder / (m_host.path.stem().string() + extension));
    DeferredCall::callLaterIfAlive(m_alive, [this, path, device] {
      m_host.window->closePopover();
      if (m_as == As::Pictures) {
        const Pictured made = [this, device](bool ok, const std::filesystem::path& shown) {
          std::vector<std::filesystem::path> files;
          std::error_code failed;
          if (ok && std::filesystem::is_directory(shown, failed)) {
            for (const auto& one : std::filesystem::directory_iterator(shown, failed)) {
              files.push_back(one.path());
            }
            std::ranges::sort(files);
          } else if (ok) {
            files.push_back(shown);
          }
          if (files.empty()) {
            m_host.toast(i18n::tr("viewer.copy.not-saved"), {}, {});
          } else {
            hand(device, files);
          }
        };
        m_inside ? writeInside(path, made) : writePictures(path, made);
        return;
      }
      const auto write = [this, &path](Written done) {
        if (office()) {
          writeOffice(path, [done = std::move(done)](bool ok, const std::vector<OfficePlace>&) { done(ok); });
        } else {
          writePdf(path, std::move(done));
        }
      };
      write([this, path, device](bool ok) {
        if (!ok) {
          m_host.toast(i18n::tr(std::exchange(m_noTables, false) ? "viewer.copy.no-tables" : "viewer.copy.not-saved"), {}, {});
          return;
        }
        hand(device, {path});
      });
    });
  }

  void SaveCopy::hand(const std::string& device, const std::vector<std::filesystem::path>& files) {
    if (device.empty()) {
      if (const std::string error = share::sendByEmail(files); !error.empty()) {
        m_host.toast(error, {}, {});
      }
      return;
    }
    const LinkShare::Device* phone = m_host.link->device(device);
    const std::string name = phone != nullptr ? phone->name : std::string{};
    m_host.link->send(device, files, [this, name, alive = std::weak_ptr<bool>(m_alive)](const std::string&, const std::string& error) {
      if (!alive.expired()) {
        m_host.toast(error.empty() ? i18n::tr("viewer.copy.sent", "name", name) : error, {}, {});
      }
    });
  }

} // namespace viewer
