#include "scan_pages.h"

#include "annotations.h"
#include "app/app_loop.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "scan_words.h"

#include <algorithm>
#include <format>
#include <span>
#include <thread>
#include <unistd.h>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr std::chrono::seconds kPatience{60}; // for one page
    constexpr unsigned kMostHelpers = 4;
  } // namespace

  ScanPages::~ScanPages() {
    if (m_read != 0 && m_host.text != nullptr) {
      m_host.text->stop(m_read);
    }
    for (const auto& worker : m_workers) {
      if (worker->helper) {
        m_host.loop->removeSource(worker->helper.get());
        // The reply that ended this may still be on its stack.
        DeferredCall::callLater([old = std::shared_ptr<preview::HelperClient>(std::move(worker->helper))] {});
      }
    }
  }

  void ScanPages::start(const std::vector<std::size_t>& pages) {
    for (const std::size_t page : pages) {
      m_pages.push_back({.copied = static_cast<std::uint32_t>(page), .now = static_cast<std::uint32_t>(page)});
    }
    m_host.copy([this, alive = std::weak_ptr<bool>(m_alive)](std::shared_ptr<preview::SharedFd> copy) {
      if (alive.expired()) {
        return;
      }
      m_copy = std::move(copy);
      const unsigned cores = std::max(2U, std::thread::hardware_concurrency());
      const std::size_t count = m_copy ? std::min<std::size_t>({m_pages.size(), cores - 1, kMostHelpers}) : 0;
      for (std::size_t i = 0; i < count; ++i) {
        auto helper = preview::HelperClient::start(preview::HelperKind::Pdf, std::format("/proc/{}/fd/{}", getpid(), m_copy->get()), kPatience);
        if (!helper) {
          break;
        }
        m_host.loop->addSource(helper.get());
        helper->request({.op = preview::op::Info}, [](const preview::HelperReply&) {});
        m_workers.push_back(std::make_unique<Worker>());
        m_workers.back()->helper = std::move(helper);
      }
      if (m_workers.empty()) {
        m_done = m_pages.size();
        commit();
        return;
      }
      for (const auto& worker : m_workers) {
        next(*worker);
      }
    });
  }

  void ScanPages::pagesMoved(const std::vector<std::uint32_t>& was) {
    for (Page& page : m_pages) {
      const auto at = page.now == kGone ? was.end() : std::ranges::find(was, page.now);
      page.now = at == was.end() ? kGone : static_cast<std::uint32_t>(at - was.begin());
    }
  }

  void ScanPages::next(Worker& worker) {
    if (m_begun >= m_pages.size()) {
      return;
    }
    worker.page = m_begun++;
    worker.did = 0;
    worker.made.clear();
    worker.lines.clear();
    worker.helper->request({.op = preview::op::ScanMake, .a = m_pages[worker.page].copied},
                           [this, &worker, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
                             if (!alive.expired()) {
                               made(worker, reply);
                             }
                           });
  }

  void ScanPages::made(Worker& worker, const preview::HelperReply& reply) {
    if (reply.msg.op != preview::op::ScanMade || reply.data == nullptr) {
      if (reply.msg.op != preview::op::ScanMade) {
        kLog.warn("page {} was not cleaned", m_pages[worker.page].copied + 1);
      }
      finished(worker); // no scan, or one that cannot be made
      return;
    }
    ++m_result.scans;
    worker.known = (reply.msg.b & preview::kScanWords) != 0;
    worker.did = reply.msg.b & ~preview::kScanWords;
    const auto bytes = reply.data->bytes();
    worker.made.assign(bytes.begin(), bytes.end());
    if (worker.known || m_host.text == nullptr) { // what read it before knew its words
      keep(worker);
      return;
    }
    worker.helper->request({.op = preview::op::ScanPixels}, [this, &worker, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& pixels) {
      if (alive.expired()) {
        return;
      }
      const auto& m = pixels.msg;
      const bool valid = m.op == preview::op::ScanPixelsReply && pixels.data != nullptr && (m.d == 1 || m.d == 3) && m.a > 0 && m.b > 0
          && m.c / m.d >= m.a && static_cast<std::uint64_t>(m.c) * m.b <= pixels.data->bytes().size();
      if (!valid) {
        keep(worker);
        return;
      }
      worker.pixels = pixels.data;
      worker.size = m;
      worker.waits = true;
      readNext();
    });
  }

  // The service reads one picture at a time.
  void ScanPages::readNext() {
    if (m_reading != nullptr) {
      return;
    }
    const auto it = std::ranges::find_if(m_workers, [](const auto& worker) { return worker->waits; });
    if (it == m_workers.end()) {
      return;
    }
    Worker& worker = **it;
    worker.waits = false;
    if (m_host.text == nullptr) { // it went away since
      worker.pixels.reset();
      keep(worker);
      readNext();
      return;
    }
    m_reading = &worker;
    const auto& m = worker.size;
    std::vector<std::uint8_t> rgb;
    std::span<const std::uint8_t> pixels = worker.pixels->bytes();
    std::uint32_t stride = m.c;
    if (m.d == 1) {
      stride = m.a * 3;
      rgb.reserve(static_cast<std::size_t>(stride) * m.b);
      for (std::uint32_t y = 0; y < m.b; ++y) {
        for (const std::uint8_t v : pixels.subspan(static_cast<std::size_t>(y) * m.c, m.a)) {
          rgb.insert(rgb.end(), 3, v);
        }
      }
      pixels = rgb;
    }
    m_read = m_host.text->read({.pixels = pixels, .width = m.a, .height = m.b, .stride = stride, .format = picture_text::PixelFormat::Rgb}, {},
                               {.lines = [&worker](const std::vector<picture_text::Line>& lines) { worker.lines = lines; },
                                .ended =
                                    [this, &worker, alive = std::weak_ptr<bool>(m_alive)](picture_text::End how, const std::vector<std::string>&) {
                                      if (alive.expired()) {
                                        return;
                                      }
                                      m_read = 0;
                                      m_reading = nullptr;
                                      if (how == picture_text::End::Unavailable || how == picture_text::End::NotAllowed) {
                                        m_result.unread = true;
                                        m_host.text = nullptr; // it would say so for each page
                                      }
                                      keep(worker);
                                      if (!alive.expired()) {
                                        readNext();
                                      }
                                    }});
    worker.pixels.reset(); // the service has its own copy
  }

  void ScanPages::keep(Worker& worker) {
    const std::uint32_t page = m_pages[worker.page].now;
    preview::HelperClient* helper = m_host.helper();
    const bool words = std::ranges::any_of(worker.lines, [](const picture_text::Line& line) { return !line.text.empty(); });
    if (page == kGone || helper == nullptr || (worker.did == 0 && !words)) {
      finished(worker);
      return;
    }
    m_result.changed += worker.did != 0 ? 1 : 0;
    m_result.words += words ? 1 : 0;
    std::vector<std::uint8_t> body = std::move(worker.made);
    if (!worker.known) {
      putWords(body, worker.lines);
    }
    const int fd = annot::sealedMemfd(body);
    helper->request({.op = preview::op::ScanKeep, .a = page}, fd, [page](const preview::HelperReply& reply) {
      if (reply.msg.op != preview::op::Saved) {
        kLog.warn("page {} does not take what was made of it", page + 1);
      }
    });
    if (fd >= 0) {
      close(fd);
    }
    finished(worker);
  }

  void ScanPages::finished(Worker& worker) {
    ++m_done;
    m_host.moved();
    if (m_done == m_pages.size()) {
      commit();
    } else {
      next(worker);
    }
  }

  void ScanPages::commit() {
    kLog.info("scans: {} of {} pages, {} changed, {} with words{}", m_result.scans, m_pages.size(), m_result.changed, m_result.words,
              m_result.unread ? ", no text service" : "");
    if (m_result.changed + m_result.words == 0) {
      m_host.ended(m_result);
      return;
    }
    const auto end = [this, alive = std::weak_ptr<bool>(m_alive)] {
      if (!alive.expired()) {
        m_host.ended(m_result);
      }
    };
    m_host.change({.op = preview::op::ScanGo}, end, [this, end] {
      m_result.changed = m_result.words = 0;
      end();
    });
  }

} // namespace viewer
