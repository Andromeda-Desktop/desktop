#include "shell/setup/setup_folder_model.h"

#include <algorithm>

namespace setup {

  FolderStep folderStep(FolderState state, FolderEvent event, int retried) {
    using enum FolderState;
    const auto stay = [state](FolderEffect effect = FolderEffect::None) { return FolderStep{state, effect}; };
    if (event == FolderEvent::Dropped) {
      return state == Off ? stay() : FolderStep{Off, FolderEffect::Stop};
    }
    const bool notKnown = state == Off || state == Asking || state == Retrying || state == Parked;
    if (notKnown) {
      // A new question takes the place of one still on its way: its answer could be from before a change of ours.
      if (event == FolderEvent::Kept) {
        return {Writing, FolderEffect::Run};
      }
      if (event == FolderEvent::Ask) {
        return {Asking, FolderEffect::Ask};
      }
    }
    switch (state) {
    case Off:
      return stay();
    case Asking:
      if (event != FolderEvent::Unanswered) {
        return stay();
      }
      return retried < kFolderRetries ? FolderStep{Retrying, FolderEffect::Retry}
                                      : FolderStep{Parked, FolderEffect::None};
    case Retrying:
      return event == FolderEvent::Due ? FolderStep{Asking, FolderEffect::Ask} : stay();
    case Parked:
      return event == FolderEvent::Settings ? FolderStep{Asking, FolderEffect::Ask} : stay();
    case Idle:
      return event == FolderEvent::Changed ? FolderStep{Settling, FolderEffect::Wait} : stay();
    case Settling:
      switch (event) {
      case FolderEvent::Changed:
        return stay(FolderEffect::Postpone);
      case FolderEvent::Due:
        return {Writing, FolderEffect::Run};
      case FolderEvent::Ask:
      case FolderEvent::Unanswered:
      case FolderEvent::Settings:
      case FolderEvent::Kept:
      case FolderEvent::Dropped:
      case FolderEvent::Ended:
        break;
      }
      return stay();
    case Writing:
      switch (event) {
      case FolderEvent::Changed:
        return {WritingAgain, FolderEffect::None};
      case FolderEvent::Ended:
        return {Idle, FolderEffect::None};
      case FolderEvent::Ask:
      case FolderEvent::Unanswered:
      case FolderEvent::Settings:
      case FolderEvent::Kept:
      case FolderEvent::Dropped:
      case FolderEvent::Due:
        break;
      }
      return stay();
    case WritingAgain:
      return event == FolderEvent::Ended ? FolderStep{Settling, FolderEffect::Wait} : stay();
    }
    return stay();
  }

  FolderProblem folderProblem(const Error& error, bool folderThere) {
    if (error.code == "newer-format") {
      return FolderProblem::Newer;
    }
    if (error.code == "no-space") {
      return FolderProblem::NoSpace;
    }
    return error.code == "not-found" && !folderThere ? FolderProblem::Missing : FolderProblem::Other;
  }

  FolderEffect FolderModel::step(FolderEvent event) {
    const FolderStep taken = folderStep(m_state, event, m_retried);
    m_state = taken.next;
    if (taken.effect == FolderEffect::Retry) {
      ++m_retried;
    } else if (event == FolderEvent::Kept || event == FolderEvent::Dropped) {
      m_retried = 0;
    }
    if (taken.effect == FolderEffect::Run) {
      m_ticket = m_runs.begin();
    } else if (taken.effect == FolderEffect::Stop) {
      m_runs.cancel();
      m_left.clear();
      m_watched = {};
      m_announced.reset();
    }
    return taken.effect;
  }

  FolderEffect FolderModel::watched(const WatchList& list) {
    const bool gained =
        !std::ranges::includes(m_watched.files, list.files) || !std::ranges::includes(m_watched.folders, list.folders);
    m_watched = list;
    return gained ? changed() : FolderEffect::None;
  }

  FolderEffect FolderModel::ownChanged(const FileStamps& now) {
    switch (m_state) {
    case FolderState::Idle:
    case FolderState::Settling:
      return now == m_left ? FolderEffect::None : changed();
    case FolderState::Off:
    case FolderState::Asking:
    case FolderState::Retrying:
    case FolderState::Parked:
    case FolderState::Writing:
    case FolderState::WritingAgain:
      break;
    }
    return FolderEffect::None;
  }

  void FolderModel::wrote(LatestRequest::Ticket ticket, FileStamps left) {
    if (current(ticket)) {
      m_left = std::move(left);
    }
  }

  FolderEffect FolderModel::ended(LatestRequest::Ticket ticket, const FileStamps& now) {
    if (!current(ticket)) {
      return FolderEffect::None;
    }
    m_runs.cancel();
    if (now != m_left) {
      (void)changed();
    }
    return step(FolderEvent::Ended);
  }

  bool FolderModel::announce(bool outside, const FileStamps& documents) {
    if (!outside) {
      m_announced.reset();
      return false;
    }
    if (m_announced == documents) {
      return false;
    }
    m_announced = documents;
    return true;
  }

} // namespace setup
