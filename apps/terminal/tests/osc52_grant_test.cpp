#include "osc52_grant.h"

using term::nextOsc52Grant;
using term::Osc52Grant;
using term::Osc52GrantEvent;

// The first read asks; later reads while asking do not ask again.
static_assert(nextOsc52Grant(Osc52Grant::Undecided, Osc52GrantEvent::Read) == Osc52Grant::Asking);
static_assert(nextOsc52Grant(Osc52Grant::Asking, Osc52GrantEvent::Read) == Osc52Grant::Asking);

// The answer decides only a question that is open.
static_assert(nextOsc52Grant(Osc52Grant::Asking, Osc52GrantEvent::Allow) == Osc52Grant::Allowed);
static_assert(nextOsc52Grant(Osc52Grant::Asking, Osc52GrantEvent::Deny) == Osc52Grant::Denied);
static_assert(nextOsc52Grant(Osc52Grant::Undecided, Osc52GrantEvent::Allow) == Osc52Grant::Undecided);

// A host that cannot ask (the Files pane's terminal) denies instead of leaving the session asking forever.
static_assert(nextOsc52Grant(Osc52Grant::Asking, Osc52GrantEvent::NoAsker) == Osc52Grant::Denied);
static_assert(nextOsc52Grant(Osc52Grant::Undecided, Osc52GrantEvent::NoAsker) == Osc52Grant::Undecided);

// A decision holds for the session.
static_assert(nextOsc52Grant(Osc52Grant::Allowed, Osc52GrantEvent::Read) == Osc52Grant::Allowed);
static_assert(nextOsc52Grant(Osc52Grant::Allowed, Osc52GrantEvent::Deny) == Osc52Grant::Allowed);
static_assert(nextOsc52Grant(Osc52Grant::Denied, Osc52GrantEvent::Read) == Osc52Grant::Denied);
static_assert(nextOsc52Grant(Osc52Grant::Denied, Osc52GrantEvent::Allow) == Osc52Grant::Denied);

int main() { return 0; }
