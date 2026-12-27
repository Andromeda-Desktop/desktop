#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

enum class Duplex { Off, LongEdge, ShortEdge };
enum class Orientation { Auto, Portrait, Landscape };
enum class Scaling { Fit, Actual, Custom };
enum class Margins { Printer, None, Narrow, Wide };

// One page range, 1-based and inclusive.
struct PageRange {
  int first = 1;
  int last = 1;
};

struct PrintOptions {
  std::string printer;
  int copies = 1;
  bool collate = true;
  std::optional<std::vector<PageRange>> ranges; // nullopt = all pages
  Duplex duplex = Duplex::Off;
  bool colour = true;
  std::string media; // PWG self-describing name, e.g. "iso_a4_210x297mm"
  int numberUp = 1;
  Orientation orientation = Orientation::Auto;
  Scaling scaling = Scaling::Fit;
  int scalePercent = 100; // used when scaling == Custom
  Margins margins = Margins::Printer;
  bool reverseOrder = false;
  bool booklet = false;
  std::vector<std::pair<std::string, std::string>> printerOptions; // the printer's own IPP options
};

// Why a page range text does not parse; the caller words it for the user.
struct RangeError {
  enum class Reason : std::uint8_t { NotNumbers, Invalid, PastEnd, Empty };
  Reason reason = Reason::Empty;
  std::string part; // Invalid: the range as typed
  int page = 0;     // PastEnd: the page past the end
};

// Parses "1-3, 5" against a document of pageCount pages. Returns the ranges or why they do not parse.
[[nodiscard]] std::pair<std::vector<PageRange>, std::optional<RangeError>> parsePageRanges(const std::string& text,
                                                                                         int pageCount);

// IPP job attributes for cupsCreateDestJob.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> cupsJobOptions(const PrintOptions& options);

// Width and height in millimetres from a PWG self-describing media name ("iso_a4_210x297mm", "na_letter_8.5x11in").
[[nodiscard]] std::optional<std::pair<double, double>> mediaSizeMm(const std::string& pwgName);

// A Print request: the sheet is open, the job is being sent (with or without the caller still waiting), or it ended.
enum class PrintStage { SheetOpen, Submitting, CallerGone, Ended };
enum class PrintEvent { UserPrint, UserCancel, CallerClose, JobSent, JobFailed, PdfRetry, PdfCancelled, PdfCallerClose };

struct PrintTransition {
  PrintStage next;
  std::optional<std::uint32_t> reply; // portal response: 0 printed, 1 cancelled, 2 other
  bool closeSheet = false; // caller abandoned a sheet still owned by this request
};

// nullopt = the event is not valid in this stage and changes nothing. Each request gets exactly one reply.
[[nodiscard]] std::optional<PrintTransition> printTransition(PrintStage stage, PrintEvent event);

// "A4", "Letter", else "210 × 297 mm" from a PWG media name.
[[nodiscard]] std::string mediaLabel(const std::string& pwgName);
