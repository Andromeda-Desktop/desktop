#include "capture/capture_session_owner.h"

#include <algorithm>
#include <concepts>
#include <utility>

namespace capture {

  using capture_session::SessionId;

  namespace {

    template <class... F> struct Overload : F... {
      using F::operator()...;
    };

    template <class T, class... Ts>
    concept AnyOf = (std::same_as<T, Ts> || ...);

    // A callback that does nothing once the owner is gone.
    template <class F> auto whileAlive(const std::shared_ptr<int>& alive, F callback) {
      return [alive = std::weak_ptr<int>(alive), callback = std::move(callback)](auto... args) mutable {
        if (!alive.expired()) {
          callback(std::move(args)...);
        }
      };
    }

    bool goesOn(const capture_session::State& state, SessionId session) {
      const bool inPhase = std::visit(
          Overload{
              [&](const AnyOf<
                  capture_session::Stilling, capture_session::Selecting, capture_session::Counting,
                  capture_session::Reading, capture_session::Growing> auto& picture) {
                return picture.session == session;
              },
              [&](const capture_session::Delivering& delivering) { return delivering.delivery.session == session; },
              [](const capture_session::Idle&) { return false; },
          },
          state.phase
      );
      return inPhase
          || std::ranges::find(state.earlier, session, &capture_session::Delivery::session) != state.earlier.end();
    }

    // More than a script asks for at once; a key that repeats stops here.
    constexpr std::size_t kMaxWaiting = 8;

    bool hasTarget(const capture_session::Event& event) {
      const auto* print = std::get_if<capture_session::Print>(&event);
      return print != nullptr && std::holds_alternative<capture_session::Target>(print->kind);
    }

    bool takesPrint(const capture_session::Phase& phase) {
      return std::holds_alternative<capture_session::Idle>(phase)
          || std::holds_alternative<capture_session::Delivering>(phase);
    }

  } // namespace

  CaptureSession::CaptureSession(CapturePorts ports) : m_ports(ports) {}

  CaptureSession::~CaptureSession() { shutdown(); }

  void CaptureSession::shutdown() {
    if (const auto* stilling = std::get_if<capture_session::Stilling>(&m_state.phase);
        stilling != nullptr && std::holds_alternative<capture_session::PickMode>(stilling->kind)) {
      m_ports.overlay.close(stilling->session);
    }
    if (const auto* selecting = std::get_if<capture_session::Selecting>(&m_state.phase)) {
      m_ports.overlay.close(selecting->session);
    }
    if (const auto* counting = std::get_if<capture_session::Counting>(&m_state.phase)) {
      m_ports.overlay.stopCountdown(counting->session);
    }
    // A reply that is still on its way finds nobody.
    m_alive = std::make_shared<int>(0);
    m_stills.clear();
    m_pages.clear();
    m_work.clear();
    m_waiting.clear();
    m_state = {};
  }

  void CaptureSession::print(capture_session::PrintKind kind, CaptureJob job) {
    const capture_session::Outputs outputs = job.outputs;
    feed(capture_session::Print{.kind = std::move(kind), .outputs = outputs}, Work{.job = std::move(job)});
  }

  void CaptureSession::deliver(ScreencopyImage image, CaptureJob job) {
    const capture_session::Outputs outputs = job.outputs;
    Work work{.job = std::move(job)};
    work.pictures.push_back({.output = {}, .image = {.image = std::move(image), .alternative = {}}});
    feed(capture_session::Deliver{.outputs = outputs}, std::move(work));
  }

  void CaptureSession::selected(
      SessionId session, capture_session::Target target, std::optional<capture_session::Outputs> outputs,
      std::uint8_t delay
  ) {
    feed(
        capture_session::SelectionMade{
            .session = session, .target = std::move(target), .outputs = outputs, .delay = delay
        }
    );
  }

  void CaptureSession::adjust(SessionId session, bool pointer, std::shared_ptr<const CaptureSettings> settings) {
    if (const auto it = m_work.find(session); it != m_work.end()) {
      it->second.job.pointer = pointer;
      it->second.job.settings = std::move(settings);
    }
  }

  void CaptureSession::countedDown(SessionId session) { feed(capture_session::CountdownDone{session}); }

  void CaptureSession::cancelled(SessionId session) { feed(capture_session::Cancelled{session}); }

  void CaptureSession::screenLocked() { feed(capture_session::ScreenLocked{}); }

  const CaptureJob* CaptureSession::job(SessionId session) const {
    const auto it = m_work.find(session);
    return it != m_work.end() ? &it->second.job : nullptr;
  }

  bool CaptureSession::reserves(const std::filesystem::path& path) const {
    return std::ranges::any_of(m_work, [&](const auto& entry) { return entry.second.job.path == path; });
  }

  void CaptureSession::feed(capture_session::Event event, std::optional<Work> work) {
    m_queue.push_back(Queued{.event = std::move(event), .work = std::move(work)});
    // The call that carries out the first event of the queue takes the others after it.
    if (m_queue.size() > 1) {
      return;
    }
    while (!m_queue.empty()) {
      Queued next = std::move(m_queue.front());
      if (hasTarget(next.event) && !takesPrint(m_state.phase) && m_waiting.size() < kMaxWaiting) {
        m_waiting.push_back(std::move(next));
        m_queue.pop_front();
        continue;
      }
      std::deque<Queued> locked;
      if (std::holds_alternative<capture_session::ScreenLocked>(next.event)) {
        locked.swap(m_waiting);
      }
      const SessionId last = m_state.lastSession;
      capture_session::Transition step = capture_session::transition(std::move(m_state), next.event);
      m_state = std::move(step.state);
      // The picture after a timer is a new session with the same job.
      if (const auto* counted = std::get_if<capture_session::CountdownDone>(&next.event);
          counted != nullptr && m_state.lastSession != last) {
        auto entry = m_work.extract(counted->session);
        entry.key() = m_state.lastSession;
        m_work.insert(std::move(entry));
      }
      // A job that started no session is over too.
      std::function<void(bool)> dropped;
      if (next.work) {
        if (m_state.lastSession != last) {
          m_work.emplace(m_state.lastSession, std::move(*next.work));
        } else {
          dropped = std::move(next.work->job.done);
        }
      }
      for (const capture_session::Effect& effect : step.effects) {
        run(effect);
      }
      forgetFinished();
      if (dropped) {
        dropped(false);
      }
      for (const Queued& print : locked) {
        if (print.work->job.done) {
          print.work->job.done(false);
        }
      }
      m_queue.pop_front();
      if (m_queue.empty() && !m_waiting.empty() && takesPrint(m_state.phase)) {
        m_queue.push_back(std::move(m_waiting.front()));
        m_waiting.pop_front();
      }
    }
  }

  void CaptureSession::run(const capture_session::Effect& effect) {
    std::visit(
        Overload{
            [this](const capture_session::AskStill& ask) {
              const CaptureJob& job = m_work.at(ask.session).job;
              m_ports.shell.stillAhead();
              m_stills[ask.session] = m_ports.still.take(
                  job.pointer, job.outputs.editor || job.adjustable,
                  whileAlive(m_alive, [this, session = ask.session](std::optional<StillFailure> failure) {
                    if (!failure) {
                      feed(capture_session::StillReady{session});
                    } else if (failure->locked) {
                      feed(capture_session::ScreenLocked{});
                    } else if (failure->screenRemoved) {
                      feed(capture_session::ScreenRemoved{});
                    } else {
                      feed(capture_session::StillFailed{session, std::move(failure->reason)});
                    }
                  })
              );
            },
            [this](const capture_session::ReleaseStill& release) {
              if (m_stills.erase(release.session) > 0 && m_stills.empty() && m_pages.empty()) {
                m_ports.shell.stillOver();
              }
            },
            [this](const capture_session::StartPage& start) {
              m_work.at(start.session).job.outputs = start.outputs;
              m_ports.shell.stillAhead();
              m_pages[start.session] = m_ports.page.grow(
                  start.target,
                  whileAlive(m_alive, [this, session = start.session, target = start.target](PageResult page) {
                    if (!page) {
                      if (page.error().cancelled) {
                        feed(capture_session::Cancelled{session});
                      } else if (page.error().screenRemoved) {
                        feed(capture_session::ScreenRemoved{});
                      } else {
                        feed(capture_session::PageFailed{session, std::move(page.error().reason)});
                      }
                      return;
                    }
                    if (const auto it = m_work.find(session); it != m_work.end()) {
                      CaptureJob& job = it->second.job;
                      it->second.pictures = {std::move(*page)};
                      job.path = m_ports.shell.filePath(job, target);
                      m_ports.shell.shutter(target);
                    }
                    feed(capture_session::PageDone{session});
                  })
              );
            },
            [this](const capture_session::FinishPage& finish) { m_pages.at(finish.session)->finish(); },
            [this](const capture_session::StopPage& stop) {
              if (m_pages.erase(stop.session) > 0 && m_stills.empty() && m_pages.empty()) {
                m_ports.shell.stillOver();
              }
            },
            [this](const capture_session::PrepareOverlay& prepare) {
              m_ports.overlay.prepare(prepare.session, prepare.mode);
            },
            [this](const capture_session::ShowOverlay& show) {
              m_ports.overlay.show(show.session, *m_stills.at(show.session));
            },
            [this](const capture_session::CloseOverlay& close) { m_ports.overlay.close(close.session); },
            [this](const capture_session::FocusOverlay& focus) { m_ports.overlay.focus(focus.session); },
            [this](const capture_session::StartCountdown& start) {
              m_ports.overlay.countDown(start.session, start.seconds);
            },
            [this](const capture_session::StopCountdown& stop) { m_ports.overlay.stopCountdown(stop.session); },
            [this](const capture_session::ReadBack& readBack) {
              CaptureJob& job = m_work.at(readBack.session).job;
              job.outputs = readBack.outputs;
              job.path = m_ports.shell.filePath(job, readBack.target);
              m_ports.shell.shutter(readBack.target);
              m_stills.at(readBack.session)
                  ->read(
                      readBack.target, job.pointer, job.outputs.editor,
                      whileAlive(m_alive, [this, session = readBack.session](HeldStill::Pictures pictures) {
                        if (!pictures || pictures->empty()) {
                          feed(
                              capture_session::ReadBackFailed{
                                  session, pictures ? "the screens gave no picture" : std::move(pictures.error())
                              }
                          );
                          return;
                        }
                        if (const auto it = m_work.find(session); it != m_work.end()) {
                          it->second.pictures = std::move(*pictures);
                        }
                        feed(capture_session::ReadBackDone{session});
                      })
                  );
            },
            [this](const capture_session::OfferClipboard& offer) {
              if (auto offered = m_ports.clipboard.offer(offer.session); offered) {
                if (const auto it = m_work.find(offer.session); it != m_work.end()) {
                  it->second.copyOffered = true;
                }
                feed(capture_session::ClipboardOffered{offer.session});
              } else {
                if (const auto it = m_work.find(offer.session); it != m_work.end()) {
                  it->second.copyError = offered.error();
                }
                feed(capture_session::ClipboardFailed{offer.session, std::move(offered.error())});
              }
            },
            [this](const capture_session::EndOffer& end) { m_ports.clipboard.end(end.session); },
            [this](const capture_session::StartEncode& start) {
              Work& work = m_work.at(start.session);
              const double scale = work.pictures.front().image.scale;
              auto image = std::make_shared<const ScreencopyImage>(std::move(work.pictures.front().image.image));
              // The encode is queued first: the preview's own work never holds back the clipboard or the file.
              m_ports.encoder.encode(
                  image, work.job,
                  whileAlive(m_alive, [this, session = start.session](EncodedPicture encoded) {
                    if (!encoded.error.empty()) {
                      feed(capture_session::EncodeFailed{session, std::move(encoded.error)});
                      return;
                    }
                    if (const auto it = m_work.find(session); it != m_work.end()) {
                      it->second.encoded = std::move(encoded);
                    }
                    feed(capture_session::EncodeDone{session});
                  })
              );
              m_ports.shell.previewReady(start.session, work.job, image, scale, work.copyOffered, work.copyError);
            },
            [this](const capture_session::OpenEditor& open) {
              Work& work = m_work.at(open.session);
              // The editor has the job from here; its `done` runs when the editor delivers.
              m_ports.shell.edit(std::move(work.pictures), std::exchange(work.job, {}));
            },
            [this](const capture_session::Publish& publish) {
              Work& work = m_work.at(publish.session);
              work.published = true;
              if (work.encoded.png) {
                m_ports.clipboard.fill(publish.session, work.encoded.png);
                m_ports.shell.pipe(work.job, work.encoded.png);
              }
              m_ports.shell.previewEncoded(
                  publish.session, work.copyOffered && work.encoded.png != nullptr, work.encoded.png
              );
            },
            [this](const capture_session::WriteFile& write) {
              Work& work = m_work.at(write.session);
              const std::filesystem::path path = work.job.path.value();
              m_ports.files.write(
                  path, std::move(work.encoded.file),
                  whileAlive(m_alive, [this, session = write.session, path](bool ok) {
                    if (ok) {
                      feed(capture_session::FileWritten{session});
                    } else {
                      feed(capture_session::FileFailed{session, "Failed to save screenshot to " + path.string()});
                    }
                  })
              );
            },
            [this](const capture_session::Saved& saved) {
              const CaptureJob& job = m_work.at(saved.session).job;
              m_ports.shell.saved(saved.session, job, job.path.value());
            },
            [this](const capture_session::TellUser& tell) {
              if (const auto it = m_work.find(tell.session); it != m_work.end()) {
                it->second.failure = tell.failure;
              }
              m_ports.shell.failed(tell.session, tell.failure, tell.reason);
            },
        },
        effect
    );
  }

  void CaptureSession::forgetFinished() {
    std::vector<std::function<void()>> done;
    std::erase_if(m_work, [&](auto& entry) {
      auto& [session, work] = entry;
      if (goesOn(m_state, session)) {
        return false;
      }
      if (work.job.done) {
        const bool delivered = work.published
            && (!work.failure
                || *work.failure == capture_session::Failure::NotSaved
                || (*work.failure == capture_session::Failure::NotCopied && work.job.outputs.file));
        done.emplace_back([callback = std::move(work.job.done), delivered] { callback(delivered); });
      }
      return true;
    });
    for (const auto& report : done) {
      report();
    }
  }

} // namespace capture
