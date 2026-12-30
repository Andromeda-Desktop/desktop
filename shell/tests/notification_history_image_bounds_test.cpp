#include "notification/notification_history_store.h"
#include "notification/notification_manager.h"
#include "notification_history_test_utils.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "test_deferred.h"
#include "util/base64.h"

#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

  bool savesImageAsset(const std::filesystem::path& dir, const NotificationImageData& image) {
    std::deque<NotificationHistoryEntry> entries;
    entries.push_back({.notification = {.origin = NotificationOrigin::External, .imageData = image}});
    const auto key = notificationHistoryTestKey();
    const auto path = dir / "history.enc";
    TEST_CHECK(saveNotificationHistoryToFile(path, entries, 2, 1, key));
    const auto json = readNotificationHistoryJson(path, key);
    const auto& savedImage = json.at("entries").at(0).at("notification").at("image_data");
    if (savedImage.contains("image_file")) {
      const auto asset = dir / "notification_history_assets" / savedImage.at("image_file").get<std::string>();
      TEST_CHECK(std::filesystem::is_regular_file(asset));
      TEST_CHECK(std::filesystem::file_size(asset) > 0);
      return true;
    }
    TEST_CHECK(savedImage.at("data_b64").get<std::string>() == Base64::encode(image.data));
    TEST_CHECK(savedImage.at("width") == image.width);
    TEST_CHECK(savedImage.at("height") == image.height);
    TEST_CHECK(savedImage.at("row_stride") == image.rowStride);
    TEST_CHECK(savedImage.at("channels") == image.channels);
    TEST_CHECK(savedImage.at("bits_per_sample") == image.bitsPerSample);
    TEST_CHECK(savedImage.at("has_alpha") == image.hasAlpha);
    return false;
  }

} // namespace

TEST_MAIN(notification_history_image_bounds) {
  const auto dir =
      std::filesystem::temp_directory_path() / ("noctalia-test-" + std::to_string(getpid()) + "-image-bounds");
  std::filesystem::create_directories(dir);

  // image-data comes from any D-Bus client, so its geometry must not be trusted over the buffer size.
  TEST_CHECK(!savesImageAsset(
      dir, {.width = 4096, .height = 4096, .rowStride = 4096 * 4, .data = std::vector<std::uint8_t>(16)}
  ));
  TEST_CHECK(!savesImageAsset(
      dir, {.width = 2, .height = 2, .rowStride = 4, .channels = 3, .data = std::vector<std::uint8_t>(64)}
  ));
  // Padded rows are valid as long as the last row is complete.
  TEST_CHECK(savesImageAsset(
      dir, {.width = 2, .height = 2, .rowStride = 12, .channels = 3, .data = std::vector<std::uint8_t>(12 + 6)}
  ));
  TEST_CHECK(!savesImageAsset(
      dir, {.width = 2, .height = 2, .rowStride = 12, .channels = 3, .data = std::vector<std::uint8_t>(12 + 5)}
  ));
  TEST_CHECK(savesImageAsset(dir, {.width = 2, .height = 2, .rowStride = 0, .data = std::vector<std::uint8_t>(16)}));
  {
    // An image is kept no larger than it can be shown, in its own shape, and equal ones are kept once.
    NotificationManager manager;
    int messages = 0;
    const auto keep = [&](std::int32_t w, std::int32_t h, std::uint8_t value, std::int32_t channels = 4) {
      const auto bytes = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * static_cast<std::size_t>(channels);
      const auto id = manager.addOrReplace(NotificationRequest{.appName = "Chat", .summary = "Asha", .body = std::to_string(++messages),
          .imageData = NotificationImageData{.width = w, .height = h, .rowStride = w * channels, .channels = channels,
                                             .data = std::vector<std::uint8_t>(bytes, value)}});
      // A large one is shrunk on the worker.
      TEST_CHECK(runDeferredUntil([&] { return manager.findHistoryEntry(id)->notification.imageData.has_value(); }));
      return manager.findHistoryEntry(id)->notification.imageData;
    };
    const auto avatar = keep(512, 512, 200);
    TEST_CHECK(avatar->width == 144 && avatar->height == 144 && avatar->data.size() == 144U * 144U * 4U);
    TEST_CHECK(avatar->data.front() == 200 && avatar->data.back() == 200);
    TEST_CHECK(keep(512, 512, 200).shared() == avatar.shared() && keep(512, 512, 90).shared() != avatar.shared());
    TEST_CHECK(keep(96, 96, 200)->width == 96);
    const auto shot = keep(2628, 1642, 255, 3);
    TEST_CHECK(shot->width == 1314 && shot->height == 821 && shot->rowStride == 1314 * 3 && shot->channels == 3);
    // A replaced large picture stays until the new one is ready.
    const auto large = [&](std::uint32_t replaces, std::uint8_t value) {
      return manager.addOrReplace(NotificationRequest{.replacesId = replaces, .appName = "Camera", .summary = "Photo", .body = "New",
          .imageData = NotificationImageData{.width = 1920, .height = 1080, .rowStride = 1920 * 4,
                                             .data = std::vector<std::uint8_t>(1920UL * 1080UL * 4UL, value)}});
    };
    const auto photo = large(0, 10);
    const auto shown = [&] { return manager.findHistoryEntry(photo)->notification.imageData; };
    TEST_CHECK(!shown().has_value() && runDeferredUntil([&] { return shown().has_value(); }));
    TEST_CHECK(shown()->width == 1314 && shown()->data.front() == 10);
    TEST_CHECK(large(photo, 20) == photo && shown().has_value() && shown()->data.front() == 10);
    TEST_CHECK(runDeferredUntil([&] { return shown()->data.front() == 20; }));
    // A size its buffer does not hold stays as it came: nothing reads past the end.
    const auto id = manager.addOrReplace(NotificationRequest{.appName = "Chat", .summary = "Asha", .body = "Hi",
        .imageData = NotificationImageData{.width = 4096, .height = 4096, .rowStride = 4096 * 4,
                                           .data = std::vector<std::uint8_t>(16)}});
    TEST_CHECK(manager.findHistoryEntry(id)->notification.imageData->data.size() == 16);
  }
  constexpr auto kNotOwner = std::filesystem::perms::group_all | std::filesystem::perms::others_all;
  std::filesystem::permissions(dir / "notification_history_assets", static_cast<std::filesystem::perms>(0755));
  TEST_CHECK(savesImageAsset(dir, {.width = 2, .height = 2, .rowStride = 0, .data = std::vector<std::uint8_t>(16)}));
  TEST_CHECK(
      (std::filesystem::status(dir / "notification_history_assets").permissions() & kNotOwner)
      == std::filesystem::perms::none
  );

  std::filesystem::permissions(dir / "history.enc", static_cast<std::filesystem::perms>(0644));
  std::filesystem::permissions(dir / "notification_history_assets", static_cast<std::filesystem::perms>(0755));
  std::deque<NotificationHistoryEntry> loaded;
  std::uint32_t nextId;
  std::uint64_t serial;
  const auto key = notificationHistoryTestKey();
  TEST_CHECK(loadNotificationHistoryFromFile(dir / "history.enc", loaded, nextId, serial, key));

  // History holds message bodies, so neither the file nor its image assets may be readable by others.
  TEST_CHECK((std::filesystem::status(dir / "history.enc").permissions() & kNotOwner) == std::filesystem::perms::none);
  TEST_CHECK(
      (std::filesystem::status(dir / "notification_history_assets").permissions() & kNotOwner)
      == std::filesystem::perms::none
  );

  std::filesystem::remove_all(dir);
  return 0;
}
