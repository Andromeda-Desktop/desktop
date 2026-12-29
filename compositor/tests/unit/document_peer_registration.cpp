#include "check.h"
#include "surface/document_peer_registration.h"

#include <string>
#include <unordered_set>

using namespace andromeda;

ANDROMEDA_TEST(registrationsAreOpaqueAndDistinct) {
  std::unordered_set<std::string> registrations;
  for (int i = 0; i != 128; ++i) {
    const auto registration = document_peer::createRegistration();
    CHECK(document_peer::validRegistration(registration));
    CHECK(registrations.insert(registration).second);
  }
}

ANDROMEDA_TEST(rejectsPartialAndForeignTokens) {
  CHECK(!document_peer::validRegistration(""));
  CHECK(!document_peer::validRegistration("xdg-token"));
  CHECK(!document_peer::validRegistration(std::string(47, 'a')));
  CHECK(!document_peer::validRegistration(std::string(48, 'z')));
  CHECK(!document_peer::validRegistration(std::string(49, '0')));
}

int main() { return RUN_TESTS(); }
