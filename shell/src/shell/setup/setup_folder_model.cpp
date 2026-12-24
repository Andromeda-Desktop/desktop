#include "shell/setup/setup_folder_model.h"

#include <algorithm>

namespace setup {

  FolderStep folderStep(FolderState state, FolderEvent event) {
    using enum FolderState;
    const auto stay = [state](FolderEffect effect = FolderEffect::None) { return FolderStep{state, effect}; };
    if (event == FolderEvent::Dropped) {
      return state == Off ? stay() : FolderStep{Off, FolderEffect::Stop};
    }
    switch (state) {
    case Off:
      return event == FolderEvent::Kept ? FolderStep{Writing, FolderEffect::Run} : stay();
    case Idle:
      return event == FolderEvent::Changed ? FolderStep{Settling, FolderEffect::Wait} : stay();
    case Settling:
      switch (event) {
      case FolderEvent::Changed:
        return stay(FolderEffect::Postpone);
      case FolderEvent::Due:
        return {Writing, FolderEffect::Run};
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

  FolderEffect FolderModel::step(FolderEvent event) {
    const FolderStep taken = folderStep(m_state, event);
    m_state = taken.next;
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
