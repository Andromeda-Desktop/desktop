#include "printing/print_settings.h"
#include "tests/test_main.h"

#include <algorithm>
#include <print>
#include <random>
#include <string>

namespace {
  int g_failures = 0;

  void expect(bool ok, const std::string& what) {
    if (!ok) {
      std::println(stderr, "print_settings_test: {}", what);
      ++g_failures;
    }
  }

  std::string option(const PrintOptions& o, const std::string& key) {
    const auto opts = cupsJobOptions(o);
    const auto it = std::find_if(opts.begin(), opts.end(), [&](const auto& kv) { return kv.first == key; });
    return it == opts.end() ? "" : it->second;
  }
} // namespace

TEST_MAIN(print_settings) {
  {
    const auto [ranges, error] = parsePageRanges(" 1-2, 4 ,", 4);
    expect(!error && ranges.size() == 2 && ranges[0].first == 1 && ranges[0].last == 2 && ranges[1].first == 4 &&
               ranges[1].last == 4,
           "\"1-2, 4\" parses to two ranges");
  }
  {
    const auto [ranges, error] = parsePageRanges("1-3, 7", 4);
    expect(ranges.empty() && error && error->reason == RangeError::Reason::PastEnd && error->page == 7,
           "a page past the end names the page");
  }
  {
    const auto [ranges, error] = parsePageRanges("6, 1-2, 2-3", 6);
    expect(!error && ranges.size() == 2 && ranges[0].first == 1 && ranges[0].last == 3 && ranges[1].first == 6 &&
               ranges[1].last == 6,
           "ranges out of order or overlapping come back ascending and merged, as CUPS needs");
  }
  expect(parsePageRanges("3-1", 4).second.has_value(), "a reversed range is rejected");
  expect(parsePageRanges("0", 4).second.has_value(), "page 0 is rejected");
  expect(parsePageRanges("a-b", 4).second.has_value(), "words are rejected");
  expect(parsePageRanges(" ", 4).second.has_value(), "an empty range is rejected");

  PrintOptions o;
  o.copies = 2;
  o.collate = false;
  o.ranges = std::vector<PageRange>{{1, 2}, {4, 4}};
  o.duplex = Duplex::ShortEdge;
  o.colour = false;
  o.numberUp = 2;
  o.orientation = Orientation::Landscape;
  expect(option(o, "copies") == "2", "copies");
  expect(option(o, "multiple-document-handling") == "separate-documents-uncollated-copies", "collate off");
  expect(option(o, "page-ranges") == "1-2,4-4", "page-ranges");
  expect(option(o, "sides") == "two-sided-short-edge", "short edge");
  expect(option(o, "print-color-mode") == "monochrome", "black and white");
  expect(option(o, "number-up") == "2", "number-up");
  expect(option(o, "orientation-requested") == "4", "landscape");

  const auto retry = printTransition(PrintStage::Submitting, PrintEvent::PdfRetry);
  expect(retry && retry->next == PrintStage::SheetOpen && !retry->reply,
         "a destination conflict restores the sheet without answering the portal");
  const auto cancelPdf = printTransition(PrintStage::Submitting, PrintEvent::PdfCancelled);
  expect(cancelPdf && cancelPdf->next == PrintStage::Ended && cancelPdf->reply == 1U,
         "a cancelled PDF worker can acknowledge user cancellation before commit");
  expect(!printTransition(PrintStage::CallerGone, PrintEvent::PdfRetry) &&
             !printTransition(PrintStage::CallerGone, PrintEvent::PdfCancelled) &&
             !printTransition(PrintStage::Ended, PrintEvent::PdfRetry),
         "a conflict or cancellation cannot reopen a retired request");
  const auto preSubmitClose = printTransition(PrintStage::SheetOpen, PrintEvent::CallerClose);
  expect(preSubmitClose && preSubmitClose->closeSheet && preSubmitClose->reply == 2U,
         "caller close abandons an unsubmitted sheet");
  const auto pdfCallerClose = printTransition(PrintStage::Submitting, PrintEvent::PdfCallerClose);
  expect(pdfCallerClose && pdfCallerClose->next == PrintStage::CallerGone &&
             pdfCallerClose->closeSheet && pdfCallerClose->reply == 2U,
         "caller close during PDF staging retires the saving sheet immediately");
  const auto cupsCallerClose = printTransition(PrintStage::Submitting, PrintEvent::CallerClose);
  expect(cupsCallerClose && cupsCallerClose->next == PrintStage::CallerGone && !cupsCallerClose->closeSheet &&
             cupsCallerClose->reply == 2U,
         "already accepted CUPS jobs keep their existing caller-close behavior");
  const auto settled = printTransition(PrintStage::CallerGone, PrintEvent::JobSent);
  expect(settled && settled->next == PrintStage::Ended && !settled->reply && !settled->closeSheet,
         "an already published file settles internally without reopening or replying");
  // Random event sequences: one reply per request, nothing after Ended, a sent job never answers "cancelled".
  std::mt19937 rng(7);
  for (int run = 0; run < 2000; ++run) {
    PrintStage stage = PrintStage::SheetOpen;
    int replies = 0;
    bool sending = false;
    for (int step = 0; step < 12; ++step) {
      const auto event = static_cast<PrintEvent>(rng() % 5);
      const auto t = printTransition(stage, event);
      if (!t)
        continue;
      expect(stage != PrintStage::Ended, "no transition leaves Ended");
      if (t->reply) {
        ++replies;
        expect(!(sending && *t->reply == 1), "a job being sent is never answered as cancelled");
      }
      sending = sending || t->next == PrintStage::Submitting;
      stage = t->next;
    }
    expect(replies <= 1, "at most one reply per request");
    expect(stage != PrintStage::Ended || replies == 1, "an ended request was answered exactly once");
  }
  return g_failures == 0 ? 0 : 1;
}
