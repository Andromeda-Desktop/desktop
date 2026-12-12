#include "app/floating_sidebar.h"

using floating_sidebar::Hover;
using floating_sidebar::decide;
using floating_sidebar::overSlidingPanel;
using floating_sidebar::reservedWidth;
using floating_sidebar::slideOffset;

// Nothing is reserved for the overlay at any spring position; a dock still reserves exactly its visible width.
static_assert(reservedWidth(true, 200.0F, 0.0F) == 0.0F);
static_assert(reservedWidth(true, 200.0F, 0.5F) == 0.0F);
static_assert(reservedWidth(true, 200.0F, 1.0F) == 0.0F);
static_assert(reservedWidth(false, 200.0F, 0.5F) == 100.0F);
static_assert(reservedWidth(false, 200.0F, 1.0F) == 200.0F);

// During an exit only the visible slice of the card can reverse the slide.
static_assert(slideOffset(200.0F, 0.0F) == -200.0F);
static_assert(slideOffset(200.0F, 0.5F) == -100.0F);
static_assert(slideOffset(56.0F, 1.0F) == 0.0F);
static_assert(!overSlidingPanel(0.0F, 200.0F, 0.0F));
static_assert(!overSlidingPanel(-1.0F, 200.0F, 0.5F));
static_assert(overSlidingPanel(99.0F, 200.0F, 0.5F));
static_assert(!overSlidingPanel(100.0F, 200.0F, 0.5F));
static_assert(decide(false, false, false, true, false) == Hover::Reveal); // reverse an exit
static_assert(decide(false, false, false, true, false, true) == Hover::Hold); // manual close under pointer
static_assert(decide(false, false, false, false, true, true) == Hover::Hold); // manual close at edge
static_assert(decide(false, false, true, true, false) == Hover::Hold); // no re-entry during a grab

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
