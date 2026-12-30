#include "dbus/network/network_qr.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string>

namespace {

  using network_qr::Security;
  using network_qr::wifiPayload;

} // namespace

TEST_MAIN(network_qr) {
  TEST_CHECK(wifiPayload("home", Security::Wpa, "secret123", false) == "WIFI:T:WPA;S:home;P:secret123;;");
  TEST_CHECK(wifiPayload("home", Security::Sae, "secret123", false) == "WIFI:T:SAE;S:home;P:secret123;;");

  TEST_CHECK(wifiPayload("home", Security::Wpa, "secret123", true) == "WIFI:T:WPA;S:home;P:secret123;H:true;;");

  // Open networks (and OWE) carry no password, even when one is passed.
  TEST_CHECK(wifiPayload("cafe", Security::Open, "", false) == "WIFI:T:nopass;S:cafe;;");
  TEST_CHECK(wifiPayload("cafe", Security::Open, "ignored", false) == "WIFI:T:nopass;S:cafe;;");
  TEST_CHECK(wifiPayload("cafe", Security::Open, "", true) == "WIFI:T:nopass;S:cafe;H:true;;");

  // The ZXing example: the characters \ ; , : " each take a backslash.
  TEST_CHECK(wifiPayload("\"foo;bar\\baz\"", Security::Open, "", false) == "WIFI:T:nopass;S:\\\"foo\\;bar\\\\baz\\\";;");
  TEST_CHECK(wifiPayload("a:b,c", Security::Wpa, "p;w\\d\"x:y,z", false) == "WIFI:T:WPA;S:a\\:b\\,c;P:p\\;w\\\\d\\\"x\\:y\\,z;;");

  // Other characters, UTF-8 included, pass through unchanged.
  TEST_CHECK(wifiPayload("caf\xC3\xA9 WiFi", Security::Wpa, "pa ss", false) == "WIFI:T:WPA;S:caf\xC3\xA9 WiFi;P:pa ss;;");

  // An empty key on a secured network keeps its P field.
  TEST_CHECK(wifiPayload("home", Security::Wpa, "", false) == "WIFI:T:WPA;S:home;P:;;");

  // A network no code can carry gives no payload.
  TEST_CHECK(wifiPayload("corp", Security::Unsupported, "x", false).empty());

  return 0;
}
