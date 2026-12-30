#include "shell/polkit/auth_dialog_state.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdint>
#include <random>

namespace {

  enum class Step : std::uint8_t {
    // A request while another one is shown waits in the agent's queue.
    PolkitBegin,
    PolkitPrompt,
    PolkitEnd,
    PolkitAgentRemoved,
    AskpassBegin,
    AskpassAnswer,
    AskpassHangup,
    UserCancel,
    IdleTimer,
    ExternalOpen,
    ExternalClose,
    RunDeferred,
    TypePassword,
    Count,
  };

  // The agent, the askpass client, the panel and the deferred queue around the state, wired like Application.
  struct World {
    AuthDialogState state;
    PolkitPhase polkit = PolkitPhase::None;
    int polkitWaiting = 0;
    // Every request has its own number, so text can be tied to the one it was typed for.
    int requests = 0;
    int polkitRequest = 0;
    int askpassRequest = 0;
    bool askpass = false;
    bool panelOpen = false;
    bool idleArmed = false;
    int deferredSyncs = 0;
    // Text in the password input, and the request it was typed for.
    bool typed = false;
    int typedFor = 0;

    [[nodiscard]] int shownRequest() const {
      return state.mode() == AuthDialogMode::Askpass ? askpassRequest : polkitRequest;
    }

    void beginPolkit() {
      polkit = PolkitPhase::Waiting;
      polkitRequest = ++requests;
      send(AuthDialogEvent::PolkitWaiting);
    }

    // The agent reports the end of one request, then starts the next one.
    void endPolkit() {
      polkit = PolkitPhase::None;
      send(AuthDialogEvent::PolkitEnded);
      if (polkitWaiting > 0) {
        --polkitWaiting;
        beginPolkit();
      }
    }

    void send(AuthDialogEvent event) {
      const AuthDialogActions actions = state.handle(event);
      typed = typed && !actions.clearInput;
      if ((actions.cancelAskpass || actions.refuseAskpass) && askpass) {
        askpass = false;
        send(AuthDialogEvent::AskpassEnded);
      }
      if (actions.cancelPolkit && polkit != PolkitPhase::None) {
        endPolkit();
      }
      idleArmed = idleArmed || actions.armIdleTimer;
      deferredSyncs += actions.syncPanel ? 1 : 0;
      // onOpen clears the input; onClose drops it.
      typed = typed && event != AuthDialogEvent::PanelOpened && event != AuthDialogEvent::PanelClosed;
    }

    void syncPanel() {
      if (state.mode() == AuthDialogMode::Closed) {
        if (panelOpen) {
          panelOpen = false;
          send(AuthDialogEvent::PanelClosed);
        }
      } else if (!panelOpen) {
        panelOpen = true;
        send(AuthDialogEvent::PanelOpened);
      }
    }

    void run(Step step) {
      switch (step) {
      case Step::PolkitBegin:
        if (polkit == PolkitPhase::None) {
          beginPolkit();
        } else {
          ++polkitWaiting;
        }
        break;
      case Step::PolkitPrompt:
        if (polkit != PolkitPhase::None) {
          polkit = PolkitPhase::Ready;
          send(AuthDialogEvent::PolkitReady);
        }
        break;
      case Step::PolkitEnd:
        if (polkit != PolkitPhase::None) {
          endPolkit();
        }
        break;
      case Step::PolkitAgentRemoved:
        polkit = PolkitPhase::None;
        polkitWaiting = 0;
        send(AuthDialogEvent::PolkitAgentRemoved);
        break;
      case Step::AskpassBegin:
        if (!askpass && state.canBeginAskpass() && polkit == PolkitPhase::None) {
          askpass = true;
          askpassRequest = ++requests;
          send(AuthDialogEvent::AskpassBegin);
        }
        break;
      case Step::AskpassAnswer:
      case Step::AskpassHangup:
        if (askpass) {
          askpass = false;
          send(AuthDialogEvent::AskpassEnded);
        }
        break;
      case Step::UserCancel:
        if (panelOpen) {
          send(AuthDialogEvent::UserCancel);
        }
        break;
      case Step::IdleTimer:
        if (idleArmed) {
          idleArmed = false;
          send(AuthDialogEvent::IdleTimer);
        }
        break;
      case Step::ExternalOpen:
        if (!panelOpen) {
          panelOpen = true;
          send(AuthDialogEvent::PanelOpened);
        }
        break;
      case Step::ExternalClose:
        if (panelOpen) {
          panelOpen = false;
          send(AuthDialogEvent::PanelClosed);
        }
        break;
      case Step::RunDeferred:
        if (deferredSyncs > 0) {
          --deferredSyncs;
          syncPanel();
        }
        break;
      case Step::TypePassword:
        if (panelOpen && state.mode() != AuthDialogMode::Closed) {
          typed = true;
          typedFor = shownRequest();
        }
        break;
      case Step::Count:
        break;
      }
    }

    void drain() {
      for (int guard = 0; deferredSyncs > 0; ++guard) {
        TEST_CHECK(guard < 64);
        run(Step::RunDeferred);
      }
    }
  };

  void checkInvariants(const World& world) {
    const AuthDialogMode mode = world.state.mode();
    TEST_CHECK(world.askpass == (mode == AuthDialogMode::Askpass));
    TEST_CHECK(world.state.polkitPhase() == world.polkit);
    // A polkit prompt is shown unless askpass holds the dialog.
    TEST_CHECK(world.polkit != PolkitPhase::Ready || mode != AuthDialogMode::Closed);
    // Text typed for one request never goes to another.
    TEST_CHECK(!world.typed || world.typedFor == world.shownRequest());
  }

} // namespace

TEST_MAIN(auth_dialog_state) {
  std::mt19937 rng(20261112);
  std::uniform_int_distribution<int> pick(0, static_cast<int>(Step::Count) - 1);
  for (int run = 0; run < 2000; ++run) {
    World world;
    for (int i = 0; i < 60; ++i) {
      const auto step = static_cast<Step>(pick(rng));
      const bool askpassBefore = world.askpass;
      world.run(step);
      if (askpassBefore && !world.askpass) {
        TEST_CHECK(step == Step::AskpassAnswer || step == Step::AskpassHangup || step == Step::UserCancel);
      }
      checkInvariants(world);
      if (pick(rng) == 0) {
        world.drain();
        checkInvariants(world);
        TEST_CHECK(world.panelOpen == (world.state.mode() != AuthDialogMode::Closed));
      }
    }
  }
  return 0;
}
