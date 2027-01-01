#include "protocols/file_text.h"

#include "check.h"

// /proc/self/mem opens and then fails its first read, as the files of a process that ends after the open do.
ANDROMEDA_TEST(aFileThatFailsAfterTheOpenReadsAsEmpty) { CHECK_EQ(file_text::readFile("/proc/self/mem"), ""); }

ANDROMEDA_TEST(aFileOfUnknownLengthReadsWhole) { CHECK(file_text::readFile("/proc/self/status").contains("\nPid:\t")); }

int main() { return RUN_TESTS(); }
