#include "many_copies.h"

#include "annotations.h"
#include "app/app_loop.h"
#include "app/app_popover.h"
#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/sys/secure_wipe.h"
#include "i18n/i18n.h"
#include "new_file.h"
#include "render/scene/input_area.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/progress_bar.h"
#include "ui/controls/slider.h"
#include "ui/controls/toggle.h"
#include "ui/files/file_format.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <numeric>
#include <set>
#include <sys/mman.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <utility>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr std::chrono::seconds kPatience{180}; // a long scan takes its time to get smaller
    constexpr std::size_t kLongest = 128;          // bytes of a password
    constexpr std::size_t kMostLanes = 4;          // files at a time
    constexpr std::size_t kNamed = 5;              // files that the last page names

    // The popover's measures, before the ui scale.
    constexpr float kInner = 360.0F;
    constexpr float kRow = 40.0F;
    const float& pad() { return Tokens::spaceP20; }
    const float& gap() { return Tokens::spaceP12; }
    const float& line() { return Tokens::typeBody.line; }
    const float& small() { return Tokens::typeFootnote.line; }
    const float& control() { return Tokens::sizeControlM; }

    std::uint64_t sizeOf(const preview::HelperMsg& msg) { return msg.a | static_cast<std::uint64_t>(msg.b) << 32; }

    std::unique_ptr<Label> words(std::string text, ColorRole role, float s, FontWeight weight = FontWeight::Normal) {
      return ui::label({.text = std::move(text), .fontSize = Tokens::typeBody.size * s, .fontWeight = weight, .color = colorSpecFromRole(role),
                        .height = line() * s, .maxLines = 1, .ellipsize = TextEllipsize::End});
    }

    std::unique_ptr<Label> footnote(std::string text, float s, float width = kInner) {
      return ui::label({.text = std::move(text), .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2),
                        .height = small() * s, .maxWidth = width * s, .maxLines = 1, .ellipsize = TextEllipsize::End});
    }
  } // namespace

  namespace {
    // "3 / 12" counts the pages of one file.
    bool counts(std::size_t pattern) { return numberExample(pattern, 1, 2, {}) != numberExample(pattern, 1, 3, {}); }
  } // namespace

  // The files in turn, a few at a time. A file goes through the helper that changes its pages, when they change, then
  // through the one that makes copies.
  class ManyCopies::Run {
  public:
    struct Made {
      std::size_t count = 0;
      std::uint64_t was = 0; // bytes
      std::uint64_t now = 0;
    };

    Run(AppLoop& loop, std::vector<Item> items, Choices choices, std::filesystem::path folder, std::function<void()> moved)
        : m_loop(loop), m_items(std::move(items)), m_choices(std::move(choices)), m_folder(std::move(folder)), m_moved(std::move(moved)) {}

    ~Run() {
      for (const auto& job : m_jobs) {
        drop(*job);
      }
      util::secureWipe(m_choices.password);
    }
    Run(const Run&) = delete;
    Run& operator=(const Run&) = delete;

    void start() {
      // Where one file's numbers go on from the last, that one has to be counted first.
      const std::size_t lanes = m_choices.number && m_choices.goOn ? 1 : std::clamp<std::size_t>(std::thread::hardware_concurrency() / 2, 1, kMostLanes);
      for (std::size_t i = 0; i < lanes; ++i) {
        next();
      }
    }
    void stop() {
      m_stopped = true;
      for (const auto& job : m_jobs) {
        drop(*job);
      }
      m_jobs.clear();
      m_moved();
    }

    [[nodiscard]] bool over() const { return m_stopped || (m_jobs.empty() && m_at == m_items.size()); }
    [[nodiscard]] bool stopped() const { return m_stopped; }
    [[nodiscard]] std::size_t done() const { return m_done; }
    [[nodiscard]] std::size_t all() const { return m_items.size(); }
    [[nodiscard]] std::string now() const { return m_jobs.empty() ? std::string{} : m_jobs.front()->item->name; }
    [[nodiscard]] const Made& made() const { return m_made; }
    [[nodiscard]] const std::vector<Left>& left() const { return m_left; }

  private:
    struct Job {
      const Item* item = nullptr;
      std::shared_ptr<preview::SharedFd> document;
      std::unique_ptr<preview::HelperClient> helper;
      std::uint64_t bytes = 0;
    };
    using Reply = preview::HelperReply;

    // A callback of a job that is over, or of a run that is gone, does nothing.
    template <typename Fn> auto of(const std::shared_ptr<Job>& job, Fn fn) {
      return [this, fn = std::move(fn), one = std::weak_ptr<Job>(job), alive = std::weak_ptr<bool>(m_alive)](auto&&... args) {
        const auto still = one.lock();
        if (!alive.expired() && still && std::ranges::contains(m_jobs, still)) {
          fn(still, std::forward<decltype(args)>(args)...);
        }
      };
    }

    void drop(Job& job) {
      if (job.helper) {
        m_loop.removeSource(job.helper.get());
        // It may be what calls this.
        DeferredCall::callLater([old = std::shared_ptr<preview::HelperClient>(std::move(job.helper))] {});
      }
    }

    bool help(Job& job, preview::HelperKind kind, const std::string& path) {
      drop(job);
      job.helper = preview::HelperClient::start(kind, path, kPatience);
      if (job.helper) {
        m_loop.addSource(job.helper.get());
      }
      return job.helper != nullptr;
    }

    void next() {
      if (m_stopped || m_at == m_items.size()) {
        return;
      }
      auto job = std::make_shared<Job>();
      job->item = &m_items[m_at++];
      m_jobs.push_back(job);
      const auto read = of(job, [this](const std::shared_ptr<Job>& job, std::shared_ptr<preview::SharedFd> document) {
        job->document = std::move(document);
        if (!job->document) {
          end(job, false, false);
        } else if (m_choices.number || m_choices.name || m_choices.mark) {
          pages(job);
        } else {
          copy(job);
        }
      });
      if (job->item->copy) {
        job->item->copy(read);
        return;
      }
      const int fd = ::open(job->item->path.c_str(), O_RDONLY | O_CLOEXEC);
      read(fd < 0 ? nullptr : std::make_shared<preview::SharedFd>(fd));
    }

    // Numbers and a watermark go on the pages.
    void pages(const std::shared_ptr<Job>& job) {
      if (!help(*job, preview::HelperKind::Pdf, std::format("/proc/{}/fd/{}", getpid(), job->document->get()))) {
        end(job, false, false);
        return;
      }
      job->helper->request({.op = preview::op::Info}, of(job, [this](const std::shared_ptr<Job>& job, const Reply& reply) {
        if (reply.msg.op != preview::op::InfoReply || reply.msg.b == 0) {
          end(job, false, reply.msg.op == preview::op::Error && reply.msg.a == preview::kPasswordRequired);
          return;
        }
        std::vector<std::size_t> pages(reply.msg.b);
        std::iota(pages.begin(), pages.end(), std::size_t{0});
        if (m_choices.number || m_choices.name) {
          PageNumbers edges = m_choices.numbers;
          const std::size_t how = edges.lines.front().how;
          if (!m_choices.number) {
            edges.lines.clear();
          } else if (m_choices.goOn) {
            edges.first = m_number;
          }
          m_number += static_cast<int>(pages.size());
          if (m_choices.name) {
            edges.lines.push_back({.kind = LineKind::Name, .place = 0});
            if (m_choices.date) {
              const std::size_t date = m_choices.number && numberIsNepali(how) ? 2 : 0; // written as the numbers are
              edges.lines.push_back({.kind = LineKind::Date, .place = 2, .how = date, .text = dateText(date, today())});
            }
          }
          change(*job, preview::op::PagesNumber, body(edges, job->item->path.stem().string(), pages));
        }
        if (m_choices.mark) {
          change(*job, preview::op::PagesWatermark, body(PageWatermark{.words = m_choices.words}, pages));
        }
        const int fd = memfd_create("andromeda-copy", MFD_CLOEXEC);
        auto changed = std::make_shared<preview::SharedFd>(fd);
        job->helper->request({.op = preview::op::Save, .a = 1}, fd, of(job, [this, changed](const std::shared_ptr<Job>& job, const Reply& reply) {
          if (reply.msg.op != preview::op::Saved || m_refused.contains(job.get())) {
            m_refused.erase(job.get());
            end(job, false, false);
            return;
          }
          lseek(changed->get(), 0, SEEK_SET);
          job->document = changed;
          copy(job);
        }));
      }));
    }

    void change(Job& job, std::uint32_t op, const std::vector<std::uint8_t>& what) {
      const int fd = annot::sealedMemfd(what);
      job.helper->request({.op = op}, fd, [this, one = &job, alive = std::weak_ptr<bool>(m_alive)](const Reply& reply) {
        if (!alive.expired() && reply.msg.op != preview::op::EditReply) {
          m_refused.insert(one);
        }
      });
      if (fd >= 0) {
        close(fd);
      }
    }

    void copy(const std::shared_ptr<Job>& job) {
      if (!help(*job, preview::HelperKind::Copy, "-")) {
        end(job, false, false);
        return;
      }
      job->helper->request({.op = preview::op::CopyOpen}, job->document->get(), of(job, [this](const std::shared_ptr<Job>& job, const Reply& reply) {
        if (reply.msg.op != preview::op::CopyInfo) {
          end(job, false, reply.msg.op == preview::op::Error && reply.msg.a == preview::kPasswordRequired);
          return;
        }
        job->bytes = sizeOf(reply.msg);
        std::vector<std::uint8_t> how{m_choices.smaller && reply.msg.d != 0 ? static_cast<std::uint8_t>(m_choices.sharp) : preview::kCopyKeep,
                                      m_choices.clean ? preview::kCopyClean : std::uint8_t{0}};
        if (m_choices.lock) {
          how.insert(how.end(), m_choices.password.begin(), m_choices.password.end());
        }
        job->helper->request({.op = preview::op::CopyMake}, how, of(job, [this](const std::shared_ptr<Job>& job, const Reply& reply) {
          if (reply.msg.op != preview::op::CopyMade) {
            end(job, false, false);
            return;
          }
          write(job, sizeOf(reply.msg));
        }));
        util::secureWipe(how.data(), how.size());
      }));
    }

    void write(const std::shared_ptr<Job>& job, std::uint64_t bytes) {
      // Two files of one name can come from two folders.
      std::filesystem::path wanted = m_folder / job->item->path.filename();
      const auto file = NewFile::at(freeName(wanted));
      if (!file) {
        kLog.warn("cannot write a copy: {}", std::strerror(errno));
        end(job, false, false);
        return;
      }
      job->helper->request({.op = preview::op::CopySave}, file->fd(), of(job, [this, file, bytes](const std::shared_ptr<Job>& job, const Reply& reply) {
        NewFile::finish(file, reply.msg.op == preview::op::Saved, of(job, [this, bytes](const std::shared_ptr<Job>& job, bool ok) {
          if (ok) {
            ++m_made.count;
            m_made.was += job->bytes;
            m_made.now += bytes;
          }
          end(job, ok, false);
        }));
      }));
    }

    void end(const std::shared_ptr<Job>& job, bool ok, bool locked) {
      if (!ok) {
        m_left.push_back({.name = job->item->name, .locked = locked});
      }
      drop(*job);
      std::erase(m_jobs, job);
      ++m_done;
      // Not inside what the helper calls, and not one file deeper for each: they may be hundreds.
      DeferredCall::callLaterIfAlive(m_alive, [this] {
        next();
        m_moved(); // this may go with it
      });
    }

    AppLoop& m_loop;
    const std::vector<Item> m_items;
    Choices m_choices;
    std::filesystem::path m_folder;
    std::function<void()> m_moved;
    std::vector<std::shared_ptr<Job>> m_jobs;
    std::set<const Job*> m_refused; // a change of their pages
    std::size_t m_at = 0;
    std::size_t m_done = 0;
    int m_number = m_choices.numbers.first;
    bool m_stopped = false;
    Made m_made;
    std::vector<Left> m_left;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

  ManyCopies::ManyCopies(Host host) : m_host(std::move(host)) { m_choices.words = i18n::tr("viewer.pages.draft"); }

  ManyCopies::~ManyCopies() { forgetPassword(); }

  void ManyCopies::forgetPassword() {
    util::secureWipe(m_choices.password);
    m_choices.password.clear();
    m_choices.lock = false;
  }

  bool ManyCopies::details(bool Choices::* what) const {
    const bool missing = (what == &Choices::mark && m_choices.words.empty()) || (what == &Choices::lock && m_choices.password.empty());
    return m_choices.*what && (m_opened == what || missing);
  }

  bool ManyCopies::ready() const {
    const Choices& c = m_choices;
    return (c.smaller || c.number || c.name || c.mark || c.lock || c.clean) && !(c.mark && c.words.empty()) && !(c.lock && c.password.empty());
  }

  void ManyCopies::open() {
    if (!m_run) {
      m_items = m_host.items();
      m_sealed = static_cast<std::size_t>(std::ranges::count_if(m_items, &Item::sealed));
      m_unlocked = static_cast<std::size_t>(std::ranges::count_if(m_items, &Item::unlocked));
      m_left.clear();
    }
    m_host.window->openPopover(m_host.anchor(), kInner + 2.0F * pad(), height(), [this](float s) { return build(s); }, AppPopover::Side::Beside,
                               [this, alive = std::weak_ptr<bool>(m_alive)](bool shown) {
                                 if (alive.expired()) {
                                   return;
                                 }
                                 m_shown = shown;
                                 if (!shown) {
                                   m_save = nullptr;
                                   m_now = nullptr;
                                   m_bar = nullptr;
                                   m_left.clear();
                                   forgetPassword();
                                 }
                               });
  }

  void ManyCopies::rebuild() {
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      if (m_shown) {
        m_host.window->resizePopover(m_host.anchor(), kInner + 2.0F * pad(), height());
      }
    });
  }

  void ManyCopies::changed() {
    if (m_save != nullptr) {
      m_save->setEnabled(ready());
      m_host.window->invalidatePopover();
    }
  }

  float ManyCopies::height() const {
    const float head = pad() + line() + gap();
    if (m_run) {
      return head + small() + gap() + Tokens::spaceP8 + gap() + Tokens::sizeControlL + pad();
    }
    if (!m_left.empty()) {
      const std::size_t named = std::min(m_left.size(), kNamed);
      return head + (small() + gap()) * static_cast<float>(1 + named + (m_left.size() > named ? 1 : 0)) + Tokens::sizeControlL + pad();
    }
    float h = head + small() + gap() + 6.0F * (kRow + gap());
    h += details(&Choices::smaller) ? Tokens::sizeControlS + gap() : 0.0F;
    h += details(&Choices::number) ? 2.0F * control() + Tokens::spaceP8 + gap() + 2.0F * (control() + gap()) : 0.0F;
    h += details(&Choices::name) ? control() + gap() : 0.0F;
    h += details(&Choices::mark) ? control() + gap() : 0.0F;
    h += details(&Choices::lock) ? control() + gap() : 0.0F;
    h += m_sealed > 0 ? small() + gap() : 0.0F;
    h += m_unlocked > 0 && !m_choices.lock ? small() + gap() : 0.0F;
    return h + Tokens::sizeControlL + pad();
  }

  std::unique_ptr<Node> ManyCopies::build(float s) {
    m_save = nullptr;
    m_now = nullptr;
    m_bar = nullptr;
    return m_run ? buildWork(s) : !m_left.empty() ? buildLeft(s) : buildChoices(s);
  }

  std::unique_ptr<Node> ManyCopies::buildChoices(float s) {
    const float width = kInner * s;
    auto panel = ui::column({.align = FlexAlign::Start, .gap = gap() * s, .padding = pad() * s, .fillWidth = true, .fillHeight = true});
    panel->addChild(words(i18n::tr("viewer.many.title", "count", m_items.size()), ColorRole::Label1, s, FontWeight::SemiBold));
    panel->addChild(footnote(i18n::tr("viewer.many.about"), s));
    const auto choice = [&](const char* glyph, const char* name, const char* about, bool Choices::* what) {
      auto r = ui::row({.align = FlexAlign::Center, .gap = gap() * s, .width = width, .height = kRow * s});
      const bool folded = what != &Choices::clean && m_choices.*what && !details(what);
      r->addChild(ui::glyph({.glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s, .color = colorSpecFromRole(ColorRole::Label2)}));
      r->addChild(ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F}, words(i18n::tr(name), ColorRole::Label1, s),
                             footnote(i18n::tr(about), s, kInner - Tokens::sizeSymbol - 2.0F * gap() - 48.0F - (folded ? gap() + Tokens::sizeControlS : 0.0F))));
      if (folded) {
        const float cell = Tokens::sizeControlS * s;
        r->addChild(ui::button({.glyph = std::string("chevron-down"), .glyphSize = Tokens::sizeSymbolInline * s, .variant = ButtonVariant::Ghost,
                                .tooltip = i18n::tr("viewer.many.details"), .radius = cell / 2.0F, .width = cell, .height = cell, .onClick = [this, what] {
                                  m_opened = what;
                                  rebuild();
                                }}));
      }
      r->addChild(ui::toggle({.checkedImmediate = m_choices.*what, .scale = s, .onChange = [this, what](bool on) {
        m_choices.*what = on;
        if (on && what != &Choices::clean) {
          m_opened = what;
        }
        rebuild();
      }}));
      panel->addChild(std::move(r));
      return details(what);
    };
    const auto field = [&](std::string value, const char* hint, std::size_t longest, std::string Choices::* what) {
      const bool secret = what == &Choices::password;
      auto input = ui::input({.value = std::move(value), .placeholder = i18n::tr(hint), .fontSize = Tokens::typeBody.size * s,
                              .controlHeight = control() * s, .passwordMode = secret, .width = width,
                              .onChange = [this, longest, what](const std::string& text) {
                                m_choices.*what = text.substr(0, longest);
                                changed();
                              },
                              .onSubmit = [this](const std::string&) { start(); }, .submitOnFocusLoss = false});
      if (secret) {
        input->setPasswordRevealed(true); // nobody can open the copies with a slip in it
      }
      if ((m_choices.*what).empty()) {
        input->inputArea()->setTabFocusKey(AppPopover::kFocusKey);
      }
      panel->addChild(std::move(input));
    };

    if (choice("arrows-minimize", "viewer.many.smaller", "viewer.many.smaller-about", &Choices::smaller)) {
      auto slide = ui::row({.align = FlexAlign::Center, .gap = gap() * s, .width = width, .height = Tokens::sizeControlS * s});
      slide->addChild(footnote(i18n::tr("viewer.copy.smaller"), s));
      slide->addChild(ui::slider({.minValue = 0.0, .maxValue = 95.0, .step = 5.0, .value = static_cast<double>(m_choices.sharp),
                                  .controlHeight = Tokens::sizeControlS * s, .flexGrow = 1.0F,
                                  .onValueChanged = [this](double v) { m_choices.sharp = static_cast<int>(std::lround(v)); }}));
      slide->addChild(footnote(i18n::tr("viewer.copy.sharper"), s));
      panel->addChild(std::move(slide));
    }
    if (choice("hash", "viewer.many.numbers", "viewer.many.numbers-about", &Choices::number)) {
      const float g = Tokens::spaceP8 * s;
      auto both = ui::column({.align = FlexAlign::Start, .gap = g, .width = width});
      for (std::size_t row = 0; row < 2; ++row) {
        auto r = ui::row({.align = FlexAlign::Center, .gap = g, .width = width});
        for (std::size_t i = row * 3; i < row * 3 + 3; ++i) {
          r->addChild(ui::button({.text = numberExample(i, 1, 12, i18n::tr("viewer.pages.word")), .fontSize = Tokens::typeFootnote.size * s, .selected = i == m_choices.numbers.lines.front().how,
                                  .variant = ButtonVariant::Tonal, .padding = 0.0F, .radius = Style::scaledRadius(Tokens::radiusR8, s),
                                  .width = (width - 2.0F * g) / 3.0F, .height = control() * s, .onClick = [this, i] {
                                    m_choices.numbers.lines.front().how = i;
                                    rebuild();
                                  }}));
        }
        both->addChild(std::move(r));
      }
      panel->addChild(std::move(both));
      auto from = ui::row({.align = FlexAlign::Center, .width = width, .height = control() * s});
      from->addChild(words(i18n::tr("viewer.pages.start-at"), ColorRole::Label1, s));
      from->addChild(ui::row({.flexGrow = 1.0F}));
      from->addChild(ui::input({.value = startText(m_choices.numbers), .placeholder = "AB-0001", .fontSize = Tokens::typeBody.size * s,
                                .controlHeight = control() * s, .minLayoutWidth = 0.0F, .textAlign = TextAlign::End, .width = 136.0F * s,
                                .onChange = [this](const std::string& text) { setStart(m_choices.numbers, text); }, .submitOnFocusLoss = false}));
      panel->addChild(std::move(from));
      auto on = ui::row({.align = FlexAlign::Center, .width = width, .height = control() * s});
      const bool can = !counts(m_choices.numbers.lines.front().how);
      on->addChild(words(i18n::tr("viewer.many.go-on"), can ? ColorRole::Label1 : ColorRole::Label3, s));
      on->addChild(ui::row({.flexGrow = 1.0F}));
      on->addChild(ui::toggle({.checkedImmediate = can && m_choices.goOn, .enabled = can, .scale = s, .onChange = [this](bool on) { m_choices.goOn = on; }}));
      panel->addChild(std::move(on));
    }
    if (choice("file-text", "viewer.many.name", "viewer.many.name-about", &Choices::name)) {
      auto date = ui::row({.align = FlexAlign::Center, .width = width, .height = control() * s});
      date->addChild(words(i18n::tr("viewer.many.name-date"), ColorRole::Label1, s));
      date->addChild(ui::row({.flexGrow = 1.0F}));
      date->addChild(ui::toggle({.checkedImmediate = m_choices.date, .scale = s, .onChange = [this](bool on) { m_choices.date = on; }}));
      panel->addChild(std::move(date));
    }
    if (choice("droplet", "viewer.many.watermark", "viewer.many.watermark-about", &Choices::mark)) {
      field(m_choices.words, "viewer.pages.words", 200, &Choices::words);
    }
    if (choice("lock", "viewer.copy.password", "viewer.many.password-about", &Choices::lock)) {
      field(m_choices.password, "viewer.copy.password-type", kLongest, &Choices::password);
    }
    choice("eraser", "viewer.copy.clean", "viewer.many.clean-about", &Choices::clean);
    if (m_sealed > 0) {
      panel->addChild(footnote(i18n::tr(m_sealed == 1 ? "viewer.many.sealed-one" : "viewer.many.sealed", "count", m_sealed), s));
    }
    if (m_unlocked > 0 && !m_choices.lock) {
      panel->addChild(footnote(i18n::tr(m_unlocked == 1 ? "viewer.many.unlocked-one" : "viewer.many.unlocked", "count", m_unlocked), s));
    }
    panel->addChild(ui::button({.out = &m_save, .text = i18n::tr("viewer.many.save", "count", m_items.size()), .enabled = ready(),
                                .variant = ButtonVariant::Primary, .radius = Tokens::sizeControlL * s / 2.0F, .width = width,
                                .height = Tokens::sizeControlL * s, .onClick = [this] { start(); }}));
    m_save->inputArea()->setTabFocusKey(AppPopover::kFocusKey);
    return panel;
  }

  std::unique_ptr<Node> ManyCopies::buildWork(float s) {
    const float width = kInner * s;
    auto panel = ui::column({.align = FlexAlign::Start, .gap = gap() * s, .padding = pad() * s, .fillWidth = true, .fillHeight = true});
    panel->addChild(words(i18n::tr("viewer.many.working", "count", m_run->all()), ColorRole::Label1, s, FontWeight::SemiBold));
    auto now = footnote({}, s);
    m_now = now.get();
    panel->addChild(std::move(now));
    auto bar = ui::row({.align = FlexAlign::Center, .width = width, .height = Tokens::spaceP8 * s});
    bar->addChild(ui::progressBar({.out = &m_bar, .radius = Tokens::spaceP4 / 2.0F * s, .width = width, .height = Tokens::spaceP4 * s}));
    panel->addChild(std::move(bar));
    panel->addChild(ui::button({.text = i18n::tr("viewer.many.stop"), .variant = ButtonVariant::Tonal, .radius = Tokens::sizeControlL * s / 2.0F,
                                .width = width, .height = Tokens::sizeControlL * s, .onClick = [this] {
                                  DeferredCall::callLaterIfAlive(m_alive, [this] {
                                    if (m_run) {
                                      m_run->stop();
                                    }
                                  });
                                }}));
    show();
    return panel;
  }

  // Not all of them went: which, and why.
  std::unique_ptr<Node> ManyCopies::buildLeft(float s) {
    const float width = kInner * s;
    auto panel = ui::column({.align = FlexAlign::Start, .gap = gap() * s, .padding = pad() * s, .fillWidth = true, .fillHeight = true});
    panel->addChild(words(i18n::tr("viewer.many.some", "made", m_made, "count", m_made + m_left.size()), ColorRole::Label1, s, FontWeight::SemiBold));
    panel->addChild(footnote(i18n::tr("viewer.many.left-out"), s));
    for (std::size_t i = 0; i < std::min(m_left.size(), kNamed); ++i) {
      auto r = ui::row({.align = FlexAlign::Center, .gap = gap() * s, .width = width, .height = small() * s});
      r->addChild(ui::label({.text = m_left[i].name, .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label1),
                             .maxLines = 1, .ellipsize = TextEllipsize::Middle, .flexGrow = 1.0F}));
      r->addChild(ui::label({.text = i18n::tr(m_left[i].locked ? "viewer.many.locked" : "viewer.many.broken"), .fontSize = Tokens::typeFootnote.size * s,
                             .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
      panel->addChild(std::move(r));
    }
    if (m_left.size() > kNamed) {
      panel->addChild(footnote(i18n::tr("viewer.tabs.more", "count", m_left.size() - kNamed), s));
    }
    panel->addChild(ui::button({.text = i18n::tr("viewer.copy.show"), .enabled = m_made > 0, .variant = ButtonVariant::Primary,
                                .radius = Tokens::sizeControlL * s / 2.0F, .width = width, .height = Tokens::sizeControlL * s, .onClick = [this] {
                                  showInFiles(m_folder);
                                  DeferredCall::callLaterIfAlive(m_alive, [this] { m_host.window->closePopover(); });
                                }}));
    return panel;
  }

  void ManyCopies::start() {
    if (m_run || !ready()) {
      return;
    }
    m_items = m_host.items(); // one may have been closed meanwhile
    if (m_items.empty()) {
      return;
    }
    const std::filesystem::path beside = m_items.front().path.parent_path();
    m_folder = freeName(writableFolder(beside) / i18n::tr("viewer.many.folder"));
    std::error_code ec;
    std::filesystem::create_directory(m_folder, ec);
    if (ec) {
      kLog.warn("cannot make a folder for the copies: {}", ec.message());
      m_host.toast(i18n::tr("viewer.many.failed"), {}, {});
      return;
    }
    kLog.info("copies of {} files", m_items.size());
    m_left.clear();
    Choices choices = m_choices;
    choices.goOn = choices.goOn && !counts(choices.numbers.lines.front().how);
    m_run = std::make_unique<Run>(*m_host.loop, m_items, std::move(choices), m_folder, [this] {
      if (m_run->over()) {
        ended();
      } else {
        show();
      }
    });
    rebuild();
    m_run->start();
  }

  void ManyCopies::show() {
    if (m_now == nullptr || m_bar == nullptr || !m_run) {
      return;
    }
    m_now->setText(i18n::tr("viewer.many.now", "number", std::min(m_run->done() + 1, m_run->all()), "name", m_run->now()));
    m_bar->setProgress(static_cast<float>(m_run->done()) / static_cast<float>(m_run->all()));
    m_host.window->invalidatePopover();
  }

  void ManyCopies::ended() {
    const Run::Made made = m_run->made();
    const bool stopped = m_run->stopped();
    m_left = m_run->left();
    m_made = made.count;
    DeferredCall::callLater([old = std::shared_ptr<Run>(std::move(m_run))] {}); // it is what called this
    kLog.info("{} copies made, {} left out", made.count, m_left.size());
    if (made.count == 0) {
      std::error_code ec;
      std::filesystem::remove(m_folder, ec); // only when it is empty
    }
    if (m_shown && !stopped && !m_left.empty()) {
      rebuild();
      return;
    }
    const std::vector<Left> left = std::exchange(m_left, {});
    if (m_shown) {
      m_host.window->closePopover();
    }
    if (made.count == 0) {
      if (!stopped) {
        m_host.toast(i18n::tr("viewer.many.failed"), {}, {});
      }
      return;
    }
    const std::string folder = m_folder.filename().string();
    std::string text = i18n::tr(made.count == 1 ? "viewer.many.saved-one" : "viewer.many.saved", "count", made.count, "folder", folder);
    if (!left.empty()) {
      text += i18n::tr("viewer.many.saved-left", "count", left.size());
    } else if (m_choices.smaller && made.now < made.was) {
      text += i18n::tr("viewer.many.saved-smaller", "now", formatFileSize(made.now), "was", formatFileSize(made.was));
    }
    m_host.toast(std::move(text), i18n::tr("viewer.copy.show"), [path = m_folder] { showInFiles(path); });
  }

} // namespace viewer
