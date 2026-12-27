#include "photo_codec.h"

#include "core/log.h"
#include "render/core/color_profile.h"
#include "render/core/image_decoder.h"
#include "render/core/image_encoder.h"
#include "render/core/raw_preview.h"

#include <cstring>
#include <dlfcn.h>
#include <glycin-2/glycin.h>
#include <memory>

namespace fs = std::filesystem;

namespace {
  constexpr Logger kLog("photo-codec");
  constexpr int kJpegQuality = 95; // above it files grow a lot and look the same
  constexpr int kSmallQuality = 85;
  constexpr int kWebpQuality = 95;

  // Loaded when the first such photo is edited; the package that Files depends on brings it.
  struct Glycin {
    decltype(&::gly_loader_new) loaderNew = nullptr;
    decltype(&::gly_loader_set_accepted_memory_formats) setFormats = nullptr;
    decltype(&::gly_loader_load) load = nullptr;
    decltype(&::gly_image_next_frame) nextFrame = nullptr;
    decltype(&::gly_frame_get_memory_format) format = nullptr;
    decltype(&::gly_frame_get_buf_bytes) bytes = nullptr;
    decltype(&::gly_frame_get_width) width = nullptr;
    decltype(&::gly_frame_get_height) height = nullptr;
    decltype(&::gly_frame_get_stride) stride = nullptr;
    bool ready = false;
  };

  template <typename Fn> bool resolve(void* library, const char* name, Fn& out) {
    void* symbol = ::dlsym(library, name);
    std::memcpy(&out, &symbol, sizeof(out));
    return symbol != nullptr;
  }

  const Glycin& glycin() {
    static const Glycin api = [] {
      Glycin g;
      void* library = ::dlopen("libglycin-2.so.0", RTLD_NOW | RTLD_LOCAL);
      if (library == nullptr) {
        kLog.warn("glycin is missing: {}", ::dlerror());
        return g;
      }
      g.ready = resolve(library, "gly_loader_new", g.loaderNew) &&
                resolve(library, "gly_loader_set_accepted_memory_formats", g.setFormats) && resolve(library, "gly_loader_load", g.load) &&
                resolve(library, "gly_image_next_frame", g.nextFrame) && resolve(library, "gly_frame_get_memory_format", g.format) &&
                resolve(library, "gly_frame_get_buf_bytes", g.bytes) && resolve(library, "gly_frame_get_width", g.width) &&
                resolve(library, "gly_frame_get_height", g.height) && resolve(library, "gly_frame_get_stride", g.stride);
      if (!g.ready) {
        kLog.warn("glycin has other functions than expected");
      }
      return g;
    }();
    return api;
  }

  struct Unref {
    void operator()(void* p) const noexcept { g_object_unref(p); }
  };
  template <typename T> using GPtr = std::unique_ptr<T, Unref>;

  std::optional<photo_edit::Picture> decodeSandboxed(const fs::path& file) {
    const Glycin& api = glycin();
    if (!api.ready) {
      return std::nullopt;
    }
    const GPtr<GFile> at(g_file_new_for_path(file.c_str()));
    const GPtr<GlyLoader> loader(api.loaderNew(at.get()));
    api.setFormats(loader.get(), GLY_MEMORY_SELECTION_R8G8B8A8);
    GError* error = nullptr;
    const auto failed = [&](const char* what) {
      kLog.info("cannot {} a photo: {}", what, error != nullptr ? error->message : "unknown");
      g_clear_error(&error);
      return std::nullopt;
    };
    const GPtr<GlyImage> image(api.load(loader.get(), &error));
    if (!image) {
      return failed("open");
    }
    const GPtr<GlyFrame> frame(api.nextFrame(image.get(), &error));
    if (!frame) {
      return failed("decode");
    }
    const std::uint64_t width = api.width(frame.get());
    const std::uint64_t height = api.height(frame.get());
    const std::uint64_t stride = api.stride(frame.get());
    gsize size = 0;
    const auto* data = static_cast<const std::uint8_t*>(g_bytes_get_data(api.bytes(frame.get()), &size));
    if (api.format(frame.get()) != GLY_MEMORY_R8G8B8A8 || width == 0 || height == 0 || width * height > kMaxDecodePixels ||
        stride < width * 4 || stride * height > size) {
      return failed("use");
    }
    photo_edit::Picture out{.rgba = std::vector<std::uint8_t>(width * height * 4), .width = static_cast<int>(width), .height = static_cast<int>(height)};
    for (std::uint64_t y = 0; y < height; ++y) {
      std::memcpy(out.rgba.data() + (y * width * 4), data + (y * stride), width * 4);
    }
    return out;
  }

  std::optional<photo_edit::Picture> decode(const fs::path& file, std::string_view bytes) {
    const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.data());
    if (raw_preview::isRaw(file.native())) {
      const auto found = raw_preview::find({data, bytes.size()});
      auto camera = found ? decodeWuffsImage(found->jpeg.data(), found->jpeg.size()) : std::unexpected(std::string());
      if (!camera) {
        return std::nullopt;
      }
      applyImageOrientation(camera->pixels, camera->width, camera->height, found->orientation);
      convertToSrgb(found->jpeg.data(), found->jpeg.size(), camera->pixels, 4);
      return photo_edit::Picture{.rgba = std::move(camera->pixels), .width = camera->width, .height = camera->height};
    }
    auto image = photo_meta::formatOf(bytes) == photo_meta::Format::Webp ? decodeWebPImage(data, bytes.size()) : decodeWuffsImage(data, bytes.size());
    if (image) {
      return photo_edit::Picture{.rgba = std::move(image->pixels), .width = image->width, .height = image->height};
    }
    return decodeSandboxed(file);
  }

  std::string encode(const photo_edit::Picture& picture, photo_meta::Format format, bool lossless) {
    std::string error;
    std::vector<std::uint8_t> out;
    switch (format) {
    case photo_meta::Format::Png: out = encodePng(picture.rgba.data(), picture.width, picture.height, &error); break;
    case photo_meta::Format::Webp:
      out = encodeWebp(picture.rgba.data(), picture.width, picture.height, lossless ? 100 : kWebpQuality, &error);
      break;
    default: out = encodeJpeg(picture.rgba.data(), picture.width, picture.height, kJpegQuality, &error); break;
    }
    if (out.empty()) {
      kLog.warn("cannot encode an edited photo: {}", error);
    }
    return {out.begin(), out.end()};
  }
} // namespace

const photo_save::Codec& photoCodec() {
  static const photo_save::Codec codec{.decode = decode, .encode = encode,
                                       .encodeSmall = [](const photo_edit::Picture& p) {
                                         std::string error;
                                         const auto out = encodeJpeg(p.rgba.data(), p.width, p.height, kSmallQuality, &error);
                                         return std::string(out.begin(), out.end());
                                       },
                                       .toSrgb = [](std::string_view file, photo_edit::Picture& p) {
                                         convertToSrgb(reinterpret_cast<const std::uint8_t*>(file.data()), file.size(), p.rgba, 4);
                                       },
                                       .develop = photo_raw::developed};
  return codec;
}
