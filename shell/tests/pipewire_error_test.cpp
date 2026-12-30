#include "pipewire/pipewire_error.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cerrno>
#include <pipewire/core.h>

TEST_MAIN(pipewire_error) {
  using noctalia::pipewire::classifyError;
  using noctalia::pipewire::ErrorDisposition;

  TEST_CHECK(classifyError(PW_ID_CORE, -EPIPE) == ErrorDisposition::Reconnect);
  TEST_CHECK(classifyError(PW_ID_CORE, -ENOENT) == ErrorDisposition::StaleObject);
  TEST_CHECK(classifyError(37, -ESTALE) == ErrorDisposition::StaleObject);
  TEST_CHECK(classifyError(37, -EPIPE) == ErrorDisposition::Report);
  TEST_CHECK(classifyError(PW_ID_CORE, -EACCES) == ErrorDisposition::Report);
  return 0;
}
