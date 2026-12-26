#include "comparison.h"

#include "app/app_loop.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "helper_client.h"
#include "i18n/i18n.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/controls/spinner.h"
#include "ui/style.h"
#include "viewer_window.h"

#include <algorithm>
#include <chrono>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer.compare");
    constexpr std::chrono::seconds kPatience{180}; // two long documents are read in one go
    constexpr std::chrono::seconds kFirst{2};
  } // namespace

  Comparison::Comparison(AppLoop& loop, ViewerWindow& older, ViewerWindow& newer, std::function<void()> ended)
      : m_loop(loop), m_docs{&older, &newer}, m_ended(std::move(ended)) {
    older.setComparison(this, 0);
    newer.setComparison(this, 1);
    start();
  }

  Comparison::~Comparison() {
    for (ViewerWindow* doc : m_docs) {
      doc->setComparison(nullptr, 0);
    }
    dropHelper();
    kLog.info("comparison ended");
  }

  void Comparison::dropHelper() {
    if (m_helper) {
      m_loop.removeSource(m_helper.get());
      m_helper.reset();
    }
  }

  void Comparison::changed() {
    ++m_generation;
    m_stale = true;
    told();
  }

  void Comparison::again() {
    ++m_generation;
    // After the last of a row of changes: a document is written out for each.
    DeferredCall::callLaterIfAlive(m_alive, [this, generation = m_generation] {
      if (generation == m_generation) {
        start();
      }
    });
  }

  void Comparison::start() {
    const std::uint64_t generation = ++m_generation;
    m_failed = false;
    m_looking = false;
    m_stale = true;
    m_files = {};
    for (std::size_t i = 0; i < 2; ++i) {
      m_docs[i]->copyFor([this, i, generation, alive = std::weak_ptr<bool>(m_alive)](std::shared_ptr<preview::SharedFd> file) {
        if (alive.expired() || generation != m_generation) {
          return;
        }
        if (!file) {
          failed();
          return;
        }
        m_files[i] = std::move(file);
        if (m_files[0] && m_files[1]) {
          ask();
        }
      });
    }
    told();
  }

  void Comparison::ask() {
    dropHelper();
    m_helper = preview::HelperClient::start(preview::HelperKind::Compare, "-", kPatience);
    if (!m_helper) {
      failed();
      return;
    }
    m_loop.addSource(m_helper.get());
    const auto now = [this, generation = m_generation, alive = std::weak_ptr<bool>(m_alive)] { return !alive.expired() && generation == m_generation; };
    for (const auto& file : m_files) {
      m_helper->request({.op = preview::op::CompareOpen}, file->get(), [this, now, file](const preview::HelperReply& reply) {
        if (now() && reply.msg.op != preview::op::Saved) {
          kLog.warn("cannot read a document to compare: {}", reply.msg.op == preview::op::Error ? reply.msg.a : 0);
          failed();
        }
      });
    }
    m_files = {};
    m_helper->request({.op = preview::op::Compare}, [this, now](const preview::HelperReply& reply) {
      if (!now() || m_failed) {
        return;
      }
      m_list = reply.msg.op == preview::op::Compared
          ? CompareList::read(reply.msg.a, reply.msg.b, reply.msg.c, reply.data ? reply.data->bytes() : std::span<const std::uint8_t>{})
          : std::nullopt;
      if (!m_list) {
        failed();
        return;
      }
      m_stale = false;
      m_current.reset();
      kLog.info("{} changes in the words, {} pairs of pages", m_list->all().size(), m_list->pairs());
      m_looking = true;
      askLooks(0);
      m_since = std::chrono::steady_clock::now();
      told();
    });
  }

  // One page after the other, so that a long document shows its words at once.
  void Comparison::askLooks(std::size_t pair) {
    if (pair >= m_list->pairs()) {
      m_looking = false;
      begin(pair);
      m_begin = false;
      kLog.info("{} changes with those that are no words", m_list->all().size());
      told();
      return;
    }
    m_helper->request({.op = preview::op::CompareLook, .a = static_cast<std::uint32_t>(pair)},
                      [this, pair, generation = m_generation, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
                        if (alive.expired() || generation != m_generation) {
                          return;
                        }
                        if (reply.msg.op == 0) { // the helper is gone: what is known stays
                          kLog.warn("pages from {} on were not looked at", pair + 1);
                          m_looking = false;
                          told();
                          return;
                        }
                        if (reply.msg.op == preview::op::CompareLooked && reply.msg.b > 0 && reply.data) {
                          const std::size_t in = m_current.value_or(0);
                          const std::size_t now = m_list->addLooks(pair, reply.msg.b, reply.data->bytes(), in);
                          if (m_current) {
                            m_current = now;
                          }
                          told();
                        }
                        begin(pair);
                        askLooks(pair + 1);
                      });
  }

  void Comparison::failed() {
    m_failed = true;
    m_looking = false;
    m_list.reset();
    m_current.reset();
    told();
  }

  void Comparison::told() {
    for (ViewerWindow* doc : m_docs) {
      doc->comparisonChanged();
    }
  }

  // The first change is only known to be the first once the pages before it were looked at, but nobody waits long for it.
  void Comparison::begin(std::size_t pair) {
    if (m_begin && !m_list->all().empty()
        && (m_list->upTo(m_list->all().front(), pair) || std::chrono::steady_clock::now() - m_since > kFirst)) {
      m_begin = false;
      show(0);
    }
  }

  void Comparison::step(int by) {
    if (list() == nullptr || m_list->all().empty()) {
      return;
    }
    const auto count = static_cast<long>(m_list->all().size());
    const long at = m_current ? static_cast<long>(*m_current) + by : by > 0 ? 0 : count - 1;
    show(static_cast<std::size_t>((at + count) % count));
  }

  void Comparison::show(std::size_t index) {
    m_current = index;
    const Difference& d = m_list->all()[index];
    m_following = true;
    for (std::size_t i = 0; i < 2; ++i) {
      if (!d.places[i].empty()) {
        m_docs[i]->lookAt(d.places[i].front());
      } else {
        const auto& there = d.places[1 - i].front();
        const auto [page, y] = m_list->across(1 - i, there.page, there.area.y0);
        m_docs[i]->lookAt({.page = page, .area = {.x0 = 0.0F, .y0 = y, .x1 = 0.0F, .y1 = y + 12.0F}});
      }
    }
    m_following = false;
    told();
  }

  void Comparison::scrolled(std::size_t side) {
    if (list() == nullptr || m_following) {
      return;
    }
    const auto here = m_docs[side]->lookingAt();
    if (!here) {
      return;
    }
    const auto [page, y] = m_list->across(side, here->page, here->area.y0);
    m_following = true;
    m_docs[1 - side]->follow(page, y);
    m_following = false;
  }

  void Comparison::addTools(Flex& bar, bool wide, float s) {
    const float side = Tokens::sizeControlM * s;
    const auto say = [&](std::string text) {
      auto row = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * s});
      row->addChild(ui::label({.text = std::move(text), .fontSize = Style::fontSizeBody * s, .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
      bar.addChild(std::move(row));
    };
    if (m_failed) {
      say(i18n::tr("viewer.compare.failed"));
    } else if (list() == nullptr) {
      auto wait = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * s},
                          ui::spinner({.color = colorSpecFromRole(ColorRole::Label2), .spinnerSize = Tokens::sizeSymbolInline * s}));
      bar.addChild(std::move(wait));
      if (wide) {
        say(i18n::tr("viewer.compare.busy"));
      }
    } else if (m_list->all().empty()) {
      say(i18n::tr(m_looking ? "viewer.compare.busy" : "viewer.compare.none"));
    } else {
      const std::size_t count = m_list->all().size();
      say(m_current ? i18n::tr("viewer.compare.at", "at", *m_current + 1, "all", count)
              : count == 1 ? i18n::tr("viewer.compare.one") : i18n::tr("viewer.compare.many", "count", count));
      if (m_looking) { // there may be more
        bar.addChild(ui::spinner({.color = colorSpecFromRole(ColorRole::Label2), .spinnerSize = Tokens::sizeSymbolInline * s}));
      }
      for (const int by : {-1, 1}) {
        bar.addChild(ui::button({.glyph = std::string(by < 0 ? "chevron-up" : "chevron-down"), .glyphSize = Tokens::sizeSymbolInline * s,
                                 .variant = ButtonVariant::Ghost, .tooltip = i18n::tr(by < 0 ? "viewer.compare.previous" : "viewer.compare.next"),
                                 .radius = side / 2.0F, .width = side, .height = side, .onClick = [this, by] { step(by); }}));
      }
    }
    bar.addChild(ui::button({.text = i18n::tr("viewer.compare.done"), .variant = ButtonVariant::Ghost, .radius = side / 2.0F, .height = side,
                             .onClick = [this] { DeferredCall::callLaterIfAlive(m_alive, [ended = m_ended] { ended(); }); }}));
  }

} // namespace viewer
