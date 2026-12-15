#include "../src/text_card.h"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <unistd.h>

int main() {
  using preview::TextCard;
  using Ink = TextCard::Ink;
  const auto dir = std::filesystem::temp_directory_path() / ("text-card-" + std::to_string(getpid()));
  if (!std::filesystem::create_directory(dir)) {
    return 1;
  }
  const auto card = [&](const std::string& name, const std::string& bytes) {
    const auto path = (dir / name).string();
    std::ofstream(path, std::ios::binary) << bytes;
    auto helper = preview::HelperClient::start(preview::HelperKind::Text, path);
    assert(helper);
    std::optional<TextCard> result;
    helper->request(TextCard::request(path), [&](const preview::HelperReply& reply) {
      result = TextCard::from(reply);
    });
    helper->drain();
    std::filesystem::remove(path);
    return result;
  };
  const auto md = card("test.md", "# Title\n- **List**");
  assert(md && md->rows.size() == 2 && md->rows[0][0].ink == Ink::Heading && md->rows[1][1].ink == Ink::Emphasis);
  const auto csv = card("test.csv", "name,cost\n\"a,b\",2.5\nx,3\ny,4\nz,5\nq,6\np,7\na,8\nb,9\n");
  assert(csv && csv->table() && csv->rows.size() == 8 && csv->more == 1);
  assert(csv->rows[1][0].text == "a,b" && csv->rows[2][1].ink == Ink::Numeric);
  const auto tsv = card("test.TSV", "a\tb\nq\t-3");
  assert(tsv && tsv->rows[1][1].ink == Ink::Numeric);
  const auto code = card("test.py", "def f():\n    return 'test' # note");
  assert(code && code->code() && code->rows[0][0].ink == Ink::Keyword && code->rows[1].back().ink == Ink::Comment);
  const auto plain = card("test.txt", std::string(70000, 'x'));
  assert(plain && plain->truncated && plain->rows[0][0].text.size() == 512);
  assert(!card("binary.txt", std::string("test\0data", 9)));
  const auto huge = card("huge.json", std::string(5 * 1024 * 1024, 'z'));
  assert(huge && huge->truncated && huge->rows[0][0].text.size() == 512);
  std::filesystem::remove(dir);

  const std::vector<std::uint8_t> wire{1, 0, 1, 0, 0, 0, 0, 0, 1, 0, 1, 0, 'a'};
  assert(TextCard::decode(wire));
  for (std::size_t i = 0; i < wire.size(); ++i) {
    assert(!TextCard::decode(std::span(wire).first(i)));
  }
  for (std::size_t i = 0; i < wire.size(); ++i) {
    auto bad = wire;
    bad[i] = 255;
    assert(!TextCard::decode(bad));
  }
  auto extra = wire;
  extra.push_back(0);
  assert(!TextCard::decode(extra));
}
