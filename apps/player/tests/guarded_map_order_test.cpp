#include "guarded_map_order.h"

#include <cstdlib>

int main() {
  GuardedMapOrder happy;
  if (happy.accept(true, true) || !happy.submit() || happy.submit()
      || !happy.accept(true, true) || happy.accept(true, true)) return EXIT_FAILURE;

  GuardedMapOrder rejected;
  if (!rejected.submit() || rejected.accept(false, true) || rejected.accept(true, true)) return EXIT_FAILURE;

  GuardedMapOrder changedHost;
  if (!changedHost.submit() || changedHost.accept(true, false) || changedHost.accept(true, true)) return EXIT_FAILURE;

  GuardedMapOrder expired;
  if (!expired.submit()) return EXIT_FAILURE;
  expired.cancel();
  if (expired.accept(true, true) || expired.submit()) return EXIT_FAILURE;
  return EXIT_SUCCESS;
}
