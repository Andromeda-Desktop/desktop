#pragma once

#include "photo_save.h"

// The image libraries behind photo_save: PNG, JPEG, WebP and BMP decode here with the decoders thumbnails use; every
// other format (HEIC, AVIF, JPEG XL, TIFF) goes through glycin, whose loaders run in a sandbox of their own.
[[nodiscard]] const photo_save::Codec& photoCodec();
