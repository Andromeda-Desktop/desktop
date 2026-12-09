#include "app/floating_sidebar.h"

using floating_sidebar::Hover;
using floating_sidebar::decide;
using floating_sidebar::reservedWidth;

// Nothing is reserved for the overlay at any spring position; a dock still reserves exactly its visible width.
static_assert(reservedWidth(true, 200.0F, 0.0F) == 0.0F);
static_assert(reservedWidth(true, 200.0F, 0.5F) == 0.0F);
static_assert(reservedWidth(true, 200.0F, 1.0F) == 0.0F);
static_assert(reservedWidth(false, 200.0F, 0.5F) == 100.0F);
static_assert(reservedWidth(false, 200.0F, 1.0F) == 200.0F);

static_assert(decide(false, false, false, false, false) == Hover::Hold);
static_assert(decide(false, false, false, false, true) == Hover::Reveal);
static_assert(decide(true, false, false, false, true) == Hover::Hold); // remains open in the reveal strip
static_assert(decide(true, false, false, true, false) == Hover::Hold); // remains open over the panel
static_assert(decide(true, false, false, false, false) == Hover::Hide);
static_assert(decide(true, true, false, false, false) == Hover::Hold); // manually pinned
static_assert(decide(true, false, true, false, false) == Hover::Hold); // editing, popup or active drag
static_assert(decide(false, false, true, false, true) == Hover::Hold); // do not steal a terminal drag

using floating_sidebar::TimerAction;
using floating_sidebar::timerAction;

static_assert(timerAction(Hover::Hold, Hover::Reveal, true, false) == TimerAction::Cancel);
static_assert(timerAction(Hover::Hold, Hover::Hide, false, true) == TimerAction::Cancel);
static_assert(timerAction(Hover::Reveal, Hover::Reveal, true, false) == TimerAction::Wait);
static_assert(timerAction(Hover::Reveal, Hover::Reveal, false, true) == TimerAction::Commit);
static_assert(timerAction(Hover::Hide, Hover::Hide, false, true) == TimerAction::Commit);
static_assert(timerAction(Hover::Reveal, Hover::Hide, false, true) == TimerAction::Restart);
static_assert(timerAction(Hover::Hide, Hover::Reveal, false, true) == TimerAction::Restart);
static_assert(timerAction(Hover::Hide, Hover::Reveal, true, false) == TimerAction::Restart);
static_assert(timerAction(Hover::Reveal, Hover::Hide, true, false) == TimerAction::Restart);

int main() {}
