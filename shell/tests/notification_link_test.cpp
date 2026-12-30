#include "notification/notification.h"
#include "notification/notification_link.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string>
#include <string_view>

namespace {

  std::string siteIn(std::string_view body, std::string_view link = {}) {
    Notification n{};
    n.body = body;
    n.link = link;
    const auto found = notificationLink(n);
    return found.has_value() ? found->site : std::string();
  }

} // namespace

TEST_MAIN(notification_link) {
  // A link in the text, with the sentence around it.
  TEST_CHECK(siteIn("Join at https://meet.example.com/abc-def.") == "meet.example.com");
  TEST_CHECK(siteIn("(see http://www.Example.com:8080/x?y=1)") == "example.com");
  TEST_CHECK(siteIn("no link here, only example.com").empty());
  // Only the web: nothing that runs a program or reads a file.
  TEST_CHECK(siteIn("file:///etc/passwd").empty() && siteIn("javascript:alert(1)").empty() && siteIn("ssh://host/x").empty());
  // The button names the host the link goes to, not the one it pretends to.
  TEST_CHECK(siteIn("https://bank.example@evil.example/login") == "evil.example");
  TEST_CHECK(siteIn("https://evil.example\\@bank.example/") == "evil.example");
  TEST_CHECK(siteIn("https://accounts.bank.example.com.a-very-long-name.evil.example/").ends_with("name.evil.example"));

  // The address behind linked words.
  TEST_CHECK(linkInMarkup("New post on <a href=\"https://blog.example/?a=1&amp;b=2\">the blog</a>") == "https://blog.example/?a=1&b=2");
  TEST_CHECK(linkInMarkup("<a class='x' href='https://one.example/'>1</a>") == "https://one.example/");
  TEST_CHECK(linkInMarkup("<a href=\"file:///x\">no</a> <a href=\"https://two.example/\">yes</a>") == "https://two.example/");
  TEST_CHECK(linkInMarkup("<b>bold</b> <a>empty</a> <a href=").empty());
  TEST_CHECK(siteIn("the blog", "https://blog.example/") == "blog.example");

  Notification hidden{};
  hidden.body = "https://meet.example.com/abc";
  hidden.hideContent = true;
  TEST_CHECK(!notificationLink(hidden).has_value());
  return 0;
}
