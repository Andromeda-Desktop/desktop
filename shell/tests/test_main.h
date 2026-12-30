#pragma once

namespace noctalia::test {

  struct Registration {
    using Run = int (*)(int, char**);

    Registration(const char* testName, Run entryPoint);

    const char* name;
    Run run;
    const Registration* next;
  };

} // namespace noctalia::test

#define TEST_MAIN(name)                                                                                                \
  static int test_main_##name(int, char**);                                                                            \
  static const ::noctalia::test::Registration test_registration_##name(#name, test_main_##name);                       \
  static int test_main_##name([[maybe_unused]] int argc, [[maybe_unused]] char** argv)
