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
#include "wallpaper/live_picture.h"
#include "wayland/layer_surface.h"

#include <cstdint>
#include <memory>
#include <string>

class Box;

enum class WallpaperTransitionDirection {
  Forward,
  Reverse,
};

// Where the shown picture's texture is. In every state but Shown the surface is held on its last frame.
enum class WallpaperSource {
  Shown,
  // Idle: the texture may leave graphics memory. The next redraw asks for it.
  Parked,
  // Asked for; the surface draws again once it is back.
  Returning,
  // It cannot come back and only the last frame is left, until the next picture replaces it without a transition.
  Lost,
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
  std::unique_ptr<LivePicture> live; // above the still, whenever one is shown for good

  // Wallpaper state
  std::string currentPath;
  std::string pendingPath;
  WallpaperSourceKind currentSourceKind = WallpaperSourceKind::Image;
  WallpaperSourceKind nextSourceKind = WallpaperSourceKind::Image;
  Color currentColor = rgba(0.0F, 0.0F, 0.0F, 1.0F);
  Color nextColor = rgba(0.0F, 0.0F, 0.0F, 1.0F);
  SharedTextureCache::Lease currentImage;
  SharedTextureCache::Lease nextImage;
  ScreenLuma screenLuma;
  // Image still decoding; it starts the change to loadingPath once its texture is uploaded.
  SharedTextureCache::Lease loadingImage;
  std::string loadingPath;
  // Releases the held first frame if the first image never arrives.
  Timer firstFrameTimeout;
  WallpaperSource source = WallpaperSource::Shown;
  // A change asked for while the texture was away: it starts from the shown picture once that is back, or replaces the
  // last frame when the wait runs out. Without a change, the last frame stays and the next redraw asks again.
  std::string resumePath;
  Timer returnDeadline;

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
