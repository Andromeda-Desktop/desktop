#pragma once

#include "dbus/picture_text/picture_text_client.h"
#include "helper_client.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class AppLoop;

namespace viewer {

  // Cleans the pages of a document that are scans and reads their words: a few further helpers make the pages from a copy,
  // the text service reads them, and the document takes all of them as one change.
  class ScanPages {
  public:
    struct Result {
      std::size_t scans = 0;   // pages that are scans
      std::size_t changed = 0; // pages that changed
      std::size_t words = 0;   // pages with words now
      bool unread = false;     // the words could not be read on this computer
    };
    struct Host {
      AppLoop* loop = nullptr;
      std::function<preview::HelperClient*()> helper; // of the document
      std::function<void(std::function<void(std::shared_ptr<preview::SharedFd>)>)> copy;
      picture_text::Client* text = nullptr; // null: words are not read
      // The document takes what waits, or nothing of it.
      std::function<void(preview::HelperMsg msg, std::function<void()> done, std::function<void()> refused)> change;
      std::function<void()> moved; // done() or total() changed
      std::function<void(const Result&)> ended;
    };
    explicit ScanPages(Host host) : m_host(std::move(host)) {}
    ~ScanPages();
    ScanPages(const ScanPages&) = delete;
    ScanPages& operator=(const ScanPages&) = delete;

    void start(const std::vector<std::size_t>& pages);
    [[nodiscard]] std::size_t done() const noexcept { return m_done; }
    [[nodiscard]] std::size_t total() const noexcept { return m_pages.size(); }
    // Page i of the document is the one that was at was[i].
    void pagesMoved(const std::vector<std::uint32_t>& was);

  private:
    static constexpr std::uint32_t kGone = UINT32_MAX;
    struct Page {
      std::uint32_t copied = 0; // its index in the copy
      std::uint32_t now = 0;    // in the document, or kGone
    };
    struct Worker {
      std::unique_ptr<preview::HelperClient> helper;
      std::size_t page = 0;           // of m_pages
      bool known = false;             // it has words already
      std::vector<std::uint8_t> made; // what ScanMade came with
      std::uint32_t did = 0;
      std::shared_ptr<preview::MappedFd> pixels; // for the reader
      preview::HelperMsg size{};
      std::vector<picture_text::Line> lines;
      bool waits = false; // for the reader
    };
    void next(Worker& worker);
    void made(Worker& worker, const preview::HelperReply& reply);
    void readNext();
    void keep(Worker& worker);
    void finished(Worker& worker);
    void commit();

    Host m_host;
    std::shared_ptr<preview::SharedFd> m_copy;
    std::vector<Page> m_pages;
    std::size_t m_begun = 0;
    std::size_t m_done = 0;
    std::vector<std::unique_ptr<Worker>> m_workers;
    Worker* m_reading = nullptr;
    picture_text::Client::ReadId m_read = 0;
    Result m_result;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
