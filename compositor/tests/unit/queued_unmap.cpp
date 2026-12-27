// wlroots queues what a client commits behind a frame that is held (its fence, its fifo barrier, its timestamp), and our
// patch folds queued commits together. One that hides the window and one that asks to show it again must stay two: the
// second gets the configure the client waits for.
#include "check.h"
#include "surface_client.h"

ANDROMEDA_TEST(aWindowHiddenBehindAHeldFrameCanShowAgain) {
  andromeda::test::Server server;
  andromeda::test::Client client(server);
  client.map(client.buffer(2));
  CHECK(server.surface->mapped);
  CHECK_EQ(client.configures, 1);

  server.hold = true;
  client.commit(client.buffer(2));
  client.commit(nullptr);
  client.commit();
  client.exchange();
  CHECK(server.surface->mapped);
  CHECK_EQ(client.configures, 1);

  server.release();
  client.exchange();
  CHECK(!server.surface->mapped);
  CHECK_EQ(client.configures, 2);
}

int main() { return RUN_TESTS(); }
