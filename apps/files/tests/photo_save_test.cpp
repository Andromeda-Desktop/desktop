// Photo edits on disk: the untouched file is kept and comes back to the byte, an edit goes on from it, copies never
// replace a file, and every save can be taken back.
#include "photo_save.h"

#include "tests/test_main.h"
#include "ui/files/photo_parts.h"

#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

namespace fs = std::filesystem;
using photo_edit::Picture;
using photo_edit::Recipe;
using photo_meta::Format;
using photo_save::Place;
using photo_save::Problem;

namespace {
  int failures = 0;

#define CHECK(condition)                                                                                               \
  do {                                                                                                                 \
    if (!(condition)) {                                                                                                \
      std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                                             \
      ++failures;                                                                                                      \
    }                                                                                                                  \
  } while (false)

  // A JPEG in its outer form only, with the pixels as they are: photo_meta reads the segments, this test the pixels.
  std::string jpeg(const Picture& p) {
    std::string out("\xFF\xD8\xFF\xC0\x00\x11\x08", 7);
    for (const int v : {p.height, p.width}) {
      out += static_cast<char>(v >> 8);
      out += static_cast<char>(v & 255);
    }
    out += std::string("\x03\x01\x11\x00\x02\x11\x01\x03\x11\x01\xFF\xDA\x00\x0C\x03\x01\x00\x02\x11\x03\x11\x00\x3F\x00", 24);
    for (const std::uint8_t v : p.rgba) {
      out += static_cast<char>(v == 255 ? 254 : v); // no markers inside the scan
    }
    return out + "\xFF\xD9";
  }

  Picture picture(int w, int h) {
    Picture p{.rgba = {}, .width = w, .height = h};
    for (int i = 0; i < w * h; ++i) {
      p.rgba.insert(p.rgba.end(), {static_cast<std::uint8_t>(i % 200), static_cast<std::uint8_t>(i / w), 40, 254});
    }
    return p;
  }

  std::optional<Picture> decode(const fs::path&, std::string_view bytes) {
    if (bytes.starts_with("HEIF")) {
      return picture(8, 6);
    }
    const auto size = bytes.find("\xFF\xC0");
    const auto scan = bytes.find("\xFF\xDA");
    if (size == std::string_view::npos || scan == std::string_view::npos || scan + 14 > bytes.size()) {
      return std::nullopt;
    }
    const auto at = [&](std::size_t i) { return static_cast<int>(static_cast<unsigned char>(bytes[size + i])); };
    const int h = (at(5) << 8) + at(6);
    const int w = (at(7) << 8) + at(8);
    const auto pixels = bytes.substr(scan + 14, static_cast<std::size_t>(w * h * 4));
    const Picture stored{.rgba = {pixels.begin(), pixels.end()}, .width = w, .height = h};
    const auto turn = photo_meta::orientationOf(bytes); // upright, as the real decoders give them
    return photo_edit::render(stored.rgba.data(), {.width = w, .height = h}, Recipe{.turns = turn.turns, .mirror = turn.mirror});
  }

  const photo_save::Codec kCodec{.decode = decode, .encode = [](const Picture& p, Format, bool) { return jpeg(p); }};

  // As the app's decoder with a slightly damaged file: the bytes are no use to it, so the file itself is read.
  std::string read(const fs::path& file);
  const photo_save::Codec kFromFile{.decode = [](const fs::path& file, std::string_view) { return decode(file, read(file)); },
                                    .encode = kCodec.encode};

  std::string read(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
  }
  void write(const fs::path& file, const std::string& bytes) { std::ofstream(file, std::ios::binary) << bytes; }
  std::int64_t seconds(const fs::path& file) {
    struct stat st{};
    return ::stat(file.c_str(), &st) == 0 ? st.st_mtim.tv_sec : -1;
  }
  void date(const fs::path& file, time_t when) {
    const timespec times[2]{{.tv_sec = when, .tv_nsec = 0}, {.tv_sec = when, .tv_nsec = 0}};
    (void)::utimensat(AT_FDCWD, file.c_str(), times, 0);
  }
  std::string attribute(const fs::path& file, const char* name) {
    char value[256];
    const ssize_t n = ::getxattr(file.c_str(), name, value, sizeof(value));
    return n > 0 ? std::string(value, static_cast<std::size_t>(n)) : std::string();
  }
  unsigned rights(const fs::path& file) {
    struct stat st{};
    return ::stat(file.c_str(), &st) == 0 ? st.st_mode & 07777U : 0U;
  }
  std::size_t filesIn(const fs::path& folder) {
    return static_cast<std::size_t>(std::distance(fs::directory_iterator(folder), fs::directory_iterator{}));
  }
  std::vector<std::uint8_t> pixels(const fs::path& file) {
    const auto p = decode(file, read(file));
    return p ? p->rgba : std::vector<std::uint8_t>{};
  }
} // namespace

TEST_MAIN(photo_save) {
  std::string base = fs::temp_directory_path() / "photo-save-XXXXXX";
  if (::mkdtemp(base.data()) == nullptr) {
    return 1;
  }
  const fs::path home(base);
  ::setenv("XDG_DATA_HOME", (home / "data").c_str(), 1);
  const fs::path photos = home / "photos";
  const fs::path pictures = home / "Pictures";
  fs::create_directories(photos);
  const Recipe crop{.cx = 0.1F, .cy = 0.0F, .cw = 0.5F, .ch = 0.5F, .grade = {.brightness = 0.3F, .shadows = 0.4F, .look = 4, .strength = 0.6F}};
  constexpr time_t kTaken = 1'600'000'000;

  {
    // A raw file is never written to: its edit is a new photo, and the next edit goes on from the last one. The small picture
    // that this camera kept is not what is edited.
    const fs::path aurora = photos / "Aurora.NEF";
    const std::string raw = "II*" + std::string(200, '\0') + "raw data";
    write(aurora, raw);
    date(aurora, kTaken);
    int seen = 0;
    photo_save::Codec codec{.decode = [](const fs::path&, std::string_view) { return std::optional(picture(16, 12)); }, .encode = kCodec.encode,
                            .develop = [&seen](std::string_view bytes, const Picture& camera) -> std::optional<photo_raw::Photo> {
                              ++seen;
                              CHECK(bytes.ends_with("raw data") && camera.width == 16);
                              return photo_raw::Photo{.shown = picture(40, 32), .beyond = Picture{.rgba = std::vector<std::uint8_t>(40 * 32 * 4, 200), .width = 40, .height = 32}};
                            }};
    auto first = photo_save::open(aurora, codec);
    CHECK(first && first->raw && !first->developing && first->size().width == 40 && first->place == Place::Beside && first->top > 1.0F && seen == 1);
    auto saved = first ? photo_save::save(*first, crop, false, pictures, codec) : std::unexpected(Problem::Failed);
    CHECK(saved && saved->path == photos / "Aurora.jpg" && saved->place == Place::Beside && !saved->original);
    CHECK(read(aurora) == raw && seconds(aurora) == kTaken && seconds(photos / "Aurora.jpg") == kTaken + 1);
    CHECK(filesIn(photos) == 2 && !photo_save::keptOf(aurora) && !photo_save::backToOriginal(aurora));
    auto again = photo_save::open(aurora, codec);
    CHECK(again && again->recipe == photo_edit::cleaned(crop, again->size()));
    saved = again ? photo_save::save(*again, {}, false, pictures, codec) : std::unexpected(Problem::Failed);
    CHECK(saved && saved->path == photos / "Aurora (edited).jpg"); // unchanged it is a photo too
    // A large picture of the camera's is there at once, and the one from the raw data takes its place.
    codec.decode = [](const fs::path&, std::string_view) { return std::optional(picture(2600, 2)); };
    codec.develop = [](std::string_view, const Picture& camera) { return std::optional(photo_raw::Photo{.shown = camera, .beyond = camera}); };
    first = photo_save::open(aurora, codec);
    CHECK(first && first->developing && first->beyond.rgba.empty());
    const auto developed = first ? photo_save::developed(*first, codec) : std::nullopt;
    CHECK(developed && !developed->developing && !developed->beyond.rgba.empty() && developed->check == first->check);
    // One of another size cannot: the edit counts in its pixels.
    codec.develop = [](std::string_view, const Picture&) { return std::optional(photo_raw::Photo{.shown = picture(8, 6), .beyond = picture(8, 6)}); };
    CHECK(first && !photo_save::developed(*first, codec));
    // Without LibRaw the camera's picture is what there is; with neither there is no photo.
    codec.develop = [](std::string_view, const Picture&) { return std::optional<photo_raw::Photo>(); };
    codec.decode = [](const fs::path&, std::string_view) { return std::optional(picture(16, 12)); };
    first = photo_save::open(aurora, codec);
    CHECK(first && first->size().width == 16 && first->top == 1.0F);
    codec.decode = [](const fs::path&, std::string_view) { return std::optional<Picture>(); };
    CHECK(photo_save::open(aurora, codec).error_or(Problem::Failed) == Problem::Unreadable);
    fs::remove_all(photos);
    fs::create_directories(photos);
  }

  // An edit takes the photo's place; its original, tags and place in the order stay.
  const fs::path lake = photos / "Lake.jpg";
  const std::string untouched = jpeg(picture(40, 32));
  write(lake, untouched);
  (void)::setxattr(lake.c_str(), "user.xdg.tags", "Trips", 5, 0);
  const bool attributes = attribute(lake, "user.xdg.tags") == "Trips"; // tmpfs of an old kernel has none
  date(lake, kTaken);
  ::chmod(lake.c_str(), 0640);
  auto opened = photo_save::open(lake, kCodec);
  CHECK(opened.has_value());
  if (!opened) {
    return 1;
  }
  CHECK(!opened->kept && opened->recipe.untouched() && opened->place == Place::Here);
  const auto first = photo_save::save(*opened, crop, false, pictures, kCodec);
  CHECK(first && first->original && first->path == lake);
  CHECK(read(lake) != untouched);
  CHECK(filesIn(photos) == 1); // nothing left lying about
  CHECK(seconds(lake) == kTaken + 1);
  CHECK((fs::status(lake).permissions() & fs::perms::all) == static_cast<fs::perms>(0640));
  CHECK(!attributes || attribute(lake, "user.xdg.tags") == "Trips");
  const auto kept = photo_save::originalOf(lake);
  CHECK(kept && read(*kept) == untouched);

  // The next edit starts from the original, with the former one's settings.
  opened = photo_save::open(lake, kCodec);
  CHECK(opened && opened->kept && opened->photo.width == 40 && opened->photo.height == 32);
  CHECK(opened && std::abs(opened->recipe.cw - 0.5F) < 1e-4F && std::abs(opened->recipe.grade.brightness - 0.3F) < 1e-4F && std::abs(opened->recipe.grade.shadows - 0.4F) < 1e-4F &&
        opened->recipe.grade.look == 4 && std::abs(opened->recipe.grade.strength - 0.6F) < 1e-4F);
  Recipe more = crop;
  more.grade.contrast = 0.4F;
  const std::string once = read(lake);
  const auto second = photo_save::save(*opened, more, false, pictures, kCodec);
  CHECK(second && second->original);
  CHECK(photo_save::originalOf(lake) == kept);
  // Taking that back gives the first edit again.
  CHECK(second && photo_save::undo(lake, second->undo, kCodec).has_value());
  CHECK(pixels(lake) == *std::optional(decode(lake, once)->rgba));

  // What is drawn comes back too, also when it is too long for the photo's own attribute.
  using photo_edit::Mark;
  Recipe drawn = crop;
  drawn.marks = {{.kind = Mark::Kind::Text, .ink = 0xE5372C, .size = 0.05F, .degrees = 3.0F, .points = {{.x = 0.1F, .y = -0.2F}}, .text = "नमस्ते \"boat\""},
                 {.kind = Mark::Kind::Solid, .points = {{.x = 0.0F, .y = 0.1F}, {.x = 0.2F, .y = 0.05F}}, .text = {}}};
  for (const int length : {2, 2000}) {
    Mark line{.kind = Mark::Kind::Pen, .points = {}, .text = {}};
    for (int i = 0; i < length; ++i) {
      line.points.push_back({.x = static_cast<float>(i % 100) / 200.0F, .y = static_cast<float>(i % 70) / -300.0F});
    }
    drawn.marks.resize(2);
    drawn.marks.push_back(line);
    const std::string before = read(lake);
    const auto third = opened ? photo_save::save(*opened, drawn, false, pictures, kCodec) : std::unexpected(photo_save::Problem::Failed);
    CHECK(third.has_value());
    const auto again = photo_save::open(lake, kCodec);
    CHECK(again && again->kept && again->recipe.marks.size() == 3);
    if (again && again->recipe.marks.size() == 3) {
      const auto& marks = again->recipe.marks;
      CHECK(marks[0].kind == Mark::Kind::Text && marks[0].text == drawn.marks[0].text && marks[0].ink == 0xE5372C && std::abs(marks[0].degrees - 3.0F) < 1e-3F);
      CHECK(marks[1].kind == Mark::Kind::Solid && marks[1].points.size() == 2 && std::abs(marks[1].points[1].x - 0.2F) < 1e-4F);
      CHECK(marks[2].points.size() == static_cast<std::size_t>(length) && std::abs(marks[2].points.back().x - line.points.back().x) < 1e-4F);
    }
    CHECK(third && photo_save::undo(lake, third->undo, kCodec).has_value());
    CHECK(read(lake) == before);
  }

  // Parts with a light of their own come back with their masks to the byte, and a broken note loses them, not the photo.
  {
    const auto mask = [](int width, int height, auto cover) {
      photo_edit::Mask m{.width = width, .height = height, .cover = {}};
      for (int i = 0; i < width * height; ++i) {
        m.cover.push_back(static_cast<std::uint8_t>(cover(i)));
      }
      return std::make_shared<const photo_edit::Mask>(std::move(m));
    };
    const auto size = photo_parts::maskSize({.width = 40, .height = 32});
    Recipe lit = crop;
    lit.parts = {{.mask = mask(size.width, size.height, [](int i) { return i % 7 == 0 ? 255 : i % 251; }), .grade = {.brightness = -0.5F}},
                 {.mask = mask(size.width, size.height, [](int i) { return i < 300 ? 255 : 0; }), .grade = {.warmth = 0.25F, .look = 2, .strength = 0.5F}}};
    const std::string before = read(lake);
    const auto saved = opened ? photo_save::save(*opened, lit, false, pictures, kCodec) : std::unexpected(photo_save::Problem::Failed);
    CHECK(saved.has_value());
    CHECK(pixels(lake) != *std::optional(decode(lake, before)->rgba));
    auto again = photo_save::open(lake, kCodec);
    CHECK(again && again->kept && again->recipe.parts == lit.parts);
    CHECK(again && again->recipe.grade.look == 4);
    for (const auto& note : fs::directory_iterator(photo_save::originalsFolder() / "edits")) {
      const std::string text = read(note.path());
      const auto at = text.find("\"mask\":\"");
      if (at != std::string::npos) {
        std::string bent = text;
        bent[at + 20] = bent[at + 20] == 'A' ? 'B' : 'A';
        write(note.path(), bent);
        again = photo_save::open(lake, kCodec);
        CHECK(again && again->kept && again->recipe.parts.size() < 2);
        write(note.path(), text);
      }
    }
    lit.parts[0].mask = mask(3, 3, [](int) { return 255; }); // of another photo
    CHECK(opened && !photo_save::save(*opened, lit, false, pictures, kCodec));
    CHECK(saved && photo_save::undo(lake, saved->undo, kCodec).has_value());
    CHECK(read(lake) == before);
  }

  // It knows its original after a rename and a move, and without its attribute.
  const fs::path moved = home / "Boat.jpg";
  fs::rename(lake, moved);
  CHECK(photo_save::originalOf(moved) == kept);
  (void)::removexattr(moved.c_str(), "user.andromeda.edit");
  CHECK(photo_save::originalOf(moved) == kept);
  // The Gallery's own turn changes the Orientation tag alone: still the same photo, and the edit turns with it.
  if (const auto turned = photo_meta::turnedJpeg(read(moved), 1, false)) {
    write(moved, *turned);
    opened = photo_save::open(moved, kCodec);
    CHECK(opened && opened->kept && opened->recipe.turns == 1 && std::abs(opened->recipe.cy - 0.1F) < 1e-3F);
  } else {
    CHECK(false);
  }

  // Back to the original: every byte and the date. Taking that back gives the turned edit again.
  const auto edited = pixels(moved);
  const auto back = photo_save::backToOriginal(moved);
  CHECK(back && read(moved) == untouched && seconds(moved) == kTaken);
  CHECK(!photo_save::originalOf(moved));
  CHECK(back && photo_save::undo(moved, *back, kCodec).has_value());
  CHECK(pixels(moved) == edited);
  // An edit with every setting back at rest is the original too.
  opened = photo_save::open(moved, kCodec);
  CHECK(opened && photo_save::save(*opened, Recipe{}, false, pictures, kCodec).has_value());
  CHECK(read(moved) == untouched);

  // A first save taken back leaves the untouched file.
  opened = photo_save::open(moved, kCodec);
  const auto again = photo_save::save(*opened, crop, false, pictures, kCodec);
  CHECK(again && photo_save::undo(moved, again->undo, kCodec).has_value());
  CHECK(read(moved) == untouched && seconds(moved) == kTaken);

  // Only turned: the pixels are not stored again, nothing needs keeping, and it can be taken back.
  opened = photo_save::open(moved, kCodec);
  const auto upright = pixels(moved);
  const auto turned = photo_save::save(*opened, Recipe{.turns = 1}, false, pictures, kCodec);
  CHECK(turned && !turned->original && !photo_save::originalOf(moved));
  const auto now = decode(moved, read(moved));
  CHECK(now && now->width == 32 && now->height == 40);
  CHECK(turned && photo_save::undo(moved, turned->undo, kCodec).has_value());
  CHECK(pixels(moved) == upright && seconds(moved) == kTaken);

  // Another app wrote over the photo while it was open: it is not replaced.
  opened = photo_save::open(moved, kCodec);
  const std::string other = jpeg(picture(20, 20));
  write(moved, other);
  const auto clash = photo_save::save(*opened, crop, false, pictures, kCodec);
  CHECK(!clash && clash.error() == Problem::Changed && read(moved) == other);

  // Another app wrote over an edited photo, its attribute still there: the way back keeps that version as well.
  opened = photo_save::open(moved, kCodec);
  const auto mine = photo_save::save(*opened, crop, false, pictures, kCodec);
  CHECK(mine.has_value());
  const std::string theirs = jpeg(picture(24, 24));
  { std::ofstream(moved, std::ios::binary | std::ios::in) << theirs; }
  CHECK(::truncate(moved.c_str(), static_cast<off_t>(theirs.size())) == 0);
  if (attributes) {
    const auto theirsKept = photo_save::originalOf(moved);
    CHECK(theirsKept && read(*theirsKept) == other);
    const auto way = photo_save::backToOriginal(moved);
    CHECK(way && read(moved) == other);
    CHECK(way && photo_save::undo(moved, *way, kCodec).has_value());
    CHECK(pixels(moved) == decode(moved, theirs)->rgba);
  }

  // A copy: a new name each time, the photo untouched.
  const fs::path tree = photos / "Tree.jpg";
  write(tree, untouched);
  opened = photo_save::open(tree, kCodec);
  const auto copy1 = photo_save::save(*opened, crop, true, pictures, kCodec);
  const auto copy2 = photo_save::save(*opened, crop, true, pictures, kCodec);
  CHECK(copy1 && copy1->place == Place::Beside && copy1->path == photos / "Tree (edited).jpg");
  CHECK(copy2 && copy2->path == photos / "Tree (edited 2).jpg");
  CHECK(read(tree) == untouched && !photo_save::originalOf(tree));

  // The next edit starts from the original's pixels, also when the decoder reads the file itself.
  const fs::path hurt = photos / "Hurt.jpg";
  write(hurt, untouched);
  opened = photo_save::open(hurt, kFromFile);
  CHECK(opened && photo_save::save(*opened, crop, false, pictures, kFromFile).has_value());
  opened = photo_save::open(hurt, kFromFile);
  CHECK(opened && opened->kept && opened->photo.width == 40 && opened->photo.height == 32 && opened->photo.rgba == decode(hurt, untouched)->rgba);
  const std::string firstEdit = read(hurt);
  Recipe same = opened->recipe;
  CHECK(photo_save::save(*opened, same, false, pictures, kFromFile).has_value());
  CHECK(read(hurt) == firstEdit);

  // A copy is no easier to read than its photo, and always ours to change.
  const ::mode_t mask = ::umask(0);
  for (const auto& [photo, copy] : {std::pair{0600U, 0600U}, {0640U, 0640U}, {0644U, 0644U}, {0444U, 0644U}, {0666U, 0644U}, {0755U, 0644U}}) {
    ::chmod(tree.c_str(), photo);
    opened = photo_save::open(tree, kCodec);
    const auto made = opened ? photo_save::save(*opened, crop, true, pictures, kCodec) : std::unexpected(Problem::Failed);
    CHECK(made && rights(made->path) == copy);
  }
  ::umask(mask);
  ::chmod(tree.c_str(), 0644);

  // A format that cannot be written back becomes a new JPEG beside it.
  const fs::path phone = photos / "IMG_1.heic";
  write(phone, "HEIF and so on");
  opened = photo_save::open(phone, kCodec);
  CHECK(opened && opened->place == Place::Beside);
  const auto converted = photo_save::save(*opened, crop, false, pictures, kCodec);
  CHECK(converted && converted->path == photos / "IMG_1.jpg" && read(phone) == "HEIF and so on");

  // A link's edit goes to the photo it points at.
  const fs::path link = photos / "Link.jpg";
  fs::create_symlink(tree, link);
  opened = photo_save::open(link, kCodec);
  CHECK(opened && photo_save::save(*opened, crop, false, pictures, kCodec).has_value());
  CHECK(fs::is_symlink(link) && read(tree) != untouched && photo_save::originalOf(tree).has_value());

  // Hard links stay one file.
  const fs::path one = photos / "One.jpg";
  const fs::path two = photos / "Two.jpg";
  write(one, untouched);
  fs::create_hard_link(one, two);
  opened = photo_save::open(one, kCodec);
  CHECK(opened && photo_save::save(*opened, crop, false, pictures, kCodec).has_value());
  CHECK(fs::hard_link_count(one) == 2 && read(one) == read(two) && read(one) != untouched);

  // One of several names, only turned: written in place, so its original is kept first, and the way back gives it again.
  const fs::path three = photos / "Three.jpg";
  const fs::path four = photos / "Four.jpg";
  write(three, untouched);
  fs::create_hard_link(three, four);
  opened = photo_save::open(three, kCodec);
  const auto turnedLink = opened ? photo_save::save(*opened, Recipe{.turns = 1}, false, pictures, kCodec) : std::unexpected(Problem::Failed);
  CHECK(turnedLink && turnedLink->original && photo_save::originalOf(four).has_value());
  CHECK(decode(four, read(four))->width == 32 && fs::hard_link_count(three) == 2);
  const std::string turnedNow = read(four);
  // Edited again, the turn counts once.
  auto turnedAgain = photo_save::open(three, kCodec);
  CHECK(turnedAgain && turnedAgain->recipe == Recipe{.turns = 1});
  const auto twice = turnedAgain ? photo_save::save(*turnedAgain, Recipe{.turns = 1, .grade = {.brightness = 0.2F}}, false, pictures, kCodec) : std::unexpected(Problem::Failed);
  CHECK(twice && decode(four, read(four))->width == 32 && decode(four, read(four))->height == 40);
  CHECK(twice && photo_save::undo(three, twice->undo, kCodec).has_value() && decode(four, read(four))->width == 32);
  CHECK(turnedLink && turnedAgain && read(four) == turnedNow && photo_save::undo(three, turnedLink->undo, kCodec).has_value());
  CHECK(read(four) == untouched && fs::hard_link_count(three) == 2);

  // A mark that cannot be kept: no file without it.
  Recipe many;
  many.marks.assign(photo_edit::kMostMarks + 1, {.kind = photo_edit::Mark::Kind::Solid, .points = {{}, {.x = 0.1F, .y = 0.1F}}, .text = {}});
  const std::string before = read(four);
  opened = photo_save::open(three, kCodec);
  CHECK(opened && photo_save::save(*opened, many, false, pictures, kCodec) == std::unexpected(Problem::Failed) && read(four) == before);

  // A folder that takes no files: the edit goes to Pictures, and the folder is as it was.
  if (::geteuid() != 0) {
    const fs::path card = home / "card";
    fs::create_directories(card);
    write(card / "Sea.jpg", untouched);
    fs::permissions(card, fs::perms::owner_read | fs::perms::owner_exec);
    opened = photo_save::open(card / "Sea.jpg", kCodec);
    CHECK(opened && opened->place == Place::Pictures);
    const auto away = photo_save::save(*opened, crop, false, pictures, kCodec);
    CHECK(away && away->path == pictures / "Sea.jpg" && read(card / "Sea.jpg") == untouched);
    fs::permissions(card, fs::perms::owner_all);
  }

  // The light of one photo on others: each keeps its own crop and turns, and all of it can be taken back.
  {
    const fs::path many = home / "many";
    fs::create_directories(many);
    const photo_edit::Grade light{.brightness = 0.4F, .contrast = -0.2F, .look = 2, .strength = 0.5F};
    const std::string plain = jpeg(picture(40, 32));
    write(many / "plain.jpg", plain);
    date(many / "plain.jpg", kTaken);
    auto put = photo_save::paste(many / "plain.jpg", light, pictures, kCodec);
    CHECK(put && *put && (*put)->path == many / "plain.jpg" && photo_save::edited(many / "plain.jpg") && read(many / "plain.jpg") != plain);
    CHECK(photo_save::keptOf(many / "plain.jpg")->recipe == Recipe{.grade = light});
    const auto same = photo_save::paste(many / "plain.jpg", light, pictures, kCodec);
    CHECK(same && !*same); // it has it already
    CHECK(put && photo_save::takeBack(**put, kCodec) && read(many / "plain.jpg") == plain && !photo_save::edited(many / "plain.jpg"));
    CHECK(seconds(many / "plain.jpg") == kTaken && filesIn(many) == 1);

    write(many / "cropped.jpg", plain);
    opened = photo_save::open(many / "cropped.jpg", kCodec);
    const auto own = opened ? photo_save::save(*opened, crop, false, pictures, kCodec) : std::unexpected(Problem::Failed);
    const std::string edited = read(many / "cropped.jpg");
    put = photo_save::paste(many / "cropped.jpg", light, pictures, kCodec);
    Recipe both = photo_edit::cleaned(crop, {.width = 40, .height = 32});
    both.grade = light;
    CHECK(own && put && *put && photo_save::keptOf(many / "cropped.jpg")->recipe == both);
    CHECK(put && photo_save::takeBack(**put, kCodec) && read(many / "cropped.jpg") == edited);

    // A raw file gets a photo beside it, which goes with Undo, unless it was changed since.
    photo_save::Codec raws = kCodec;
    raws.decode = [](const fs::path&, std::string_view) { return std::optional(picture(16, 12)); };
    write(many / "Night.NEF", "II*" + std::string(200, '\0') + "raw data");
    for (const bool changed : {false, true}) {
      put = photo_save::paste(many / "Night.NEF", light, pictures, raws);
      CHECK(put && *put && (*put)->path == many / "Night.jpg" && fs::exists(many / "Night.jpg"));
      if (changed) {
        write(many / "Night.jpg", "something else");
      }
      CHECK(put && photo_save::takeBack(**put, raws).has_value() == !changed && fs::exists(many / "Night.jpg") == changed);
    }
    write(many / "Broken.jpg", "hello");
    CHECK(!photo_save::paste(many / "Broken.jpg", light, pictures, kCodec) && read(many / "Broken.jpg") == "hello");
  }

  // Not a photo, and a photo that is gone.
  write(photos / "Text.jpg", "hello");
  CHECK(!photo_save::open(photos / "Text.jpg", kCodec));
  CHECK(!photo_save::open(photos / "Nothing.jpg", kCodec));
  CHECK(photo_save::editable("a/B.JPG") && photo_save::editable("x.heic") && !photo_save::editable("x.gif") && !photo_save::editable("x.mp4") &&
        !photo_save::editable("x.svg"));

  fs::remove_all(home);
  if (failures == 0) {
    std::puts("photo_save: ok");
  }
  return failures == 0 ? 0 : 1;
}
