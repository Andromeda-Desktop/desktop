#pragma once

#include "config/config_types.h"
#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "render/core/color.h"
#include "render/core/shared_texture_cache.h"
#include "render/core/wallpaper_types.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "render/scene/wallpaper_node.h"
#include "wayland/layer_surface.h"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>

class Box;

enum class WallpaperTransitionDirection {
  Forward,
  Reverse,
};

struct WallpaperInstance {
  std::uint32_t outputName = 0;
  struct wl_output* output = nullptr;
  std::int32_t scale = 1;
  std::string connectorName;
  std::string description;

  std::unique_ptr<LayerSurface> surface;
  AnimationManager animations;
  std::unique_ptr<Node> sceneRoot;
  Box* fillNode = nullptr;
  WallpaperNode* wallpaperNode = nullptr;

  // Wallpaper state
  std::string currentPath;
  std::string pendingPath;
  WallpaperSourceKind currentSourceKind = WallpaperSourceKind::Image;
  WallpaperSourceKind nextSourceKind = WallpaperSourceKind::Image;
  Color currentColor = rgba(0.0F, 0.0F, 0.0F, 1.0F);
  Color nextColor = rgba(0.0F, 0.0F, 0.0F, 1.0F);
  SharedTextureCache::Lease currentImage;
  SharedTextureCache::Lease nextImage;
  // Image still decoding; it starts the change to loadingPath once its texture is uploaded.
  SharedTextureCache::Lease loadingImage;
  std::string loadingPath;
  // Releases the held first frame if the first image never arrives.
  Timer firstFrameTimeout;
  // The shown image's texture is released and the surface held: the compositor shows its last frame.
  bool sourceReleased = false;
  bool releasedLandscape = false;
  // Device, inode, mtime and size of each image file when it was leased: only an unchanged file is released.
  std::map<std::string, std::array<std::int64_t, 4>> leasedFiles;
  // The surface draws nothing until the released image is back.
  bool sourceReturning = false;
  // A change asked for while the image was released; it starts from the image once that is back.
  std::string resumePath;

  // Transition state
  float transitionTime = 0.0F;
  bool transitioning = false;
  WallpaperTransitionDirection transitionDirection = WallpaperTransitionDirection::Forward;
  AnimationManager::Id transitionAnimId = 0;
  WallpaperTransition activeTransition = WallpaperTransition::Fade;
  TransitionParams transitionParams;
  // What a transition showed when a new pick took over: the running transition starts from it instead of from the
  // current wallpaper, which stays leased for a pick back to it.
  std::unique_ptr<RenderTarget> frozenFrame;
  TextureId frozenTexture;
  bool frozenOpaque = false;
  bool shownOpaque = false;
};
