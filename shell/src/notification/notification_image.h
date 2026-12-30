#pragma once

struct NotificationImageData;

// A picture (a screenshot, a photo) and not an icon, an avatar or a cover: large enough and not square.
[[nodiscard]] bool isNotificationPicture(const NotificationImageData& image);

// The image no larger than a notification can show it, on the sharpest screen and at the largest interface size.
[[nodiscard]] NotificationImageData fittedNotificationImage(NotificationImageData image);
