#include "shell/lockscreen/lock_helper.h"

#include "config/widget_config.h"
#include "core/poll_loop.h"
#include "core/log.h"
#include "protocols/toml.h"
#include "ipc/pixel_stream_server.h"
#include "render/animation/animation_manager.h"
#include "render/backend/render_backend.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "scripting/plugin_registry.h"
#include "scripting/script_api_context.h"
#include "shell/desktop/desktop_widget_factory.h"
#include "shell/lockscreen/lock_shader.h"
#include "shell/lockscreen/lock_thumbnail.h"
#include "shell/lockscreen/lock_video.h"
#include "util/file_utils.h"
#include "ui/builders.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <iterator>
#include <memory>
#include <optional>
#include <poll.h>
#include <string>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace {

  constexpr Logger kLog("lock-helper");
  constexpr std::chrono::milliseconds kFrameInterval{16};
  // An animated shader redraws its whole slot every frame (a wallpaper: the whole output); 30 fps halves that GPU work.
  constexpr std::chrono::milliseconds kShaderAnimationInterval{33};

  using SettingsMap = std::unordered_map<std::string, WidgetSettingValue>;


  struct Slot {
    explicit Slot(int fd) : server(fd) {}

    PixelStreamServer server;
    RenderTarget target;
    // Before root: node destructors cancel their animations here.
    AnimationManager animations;
    Node root;
    std::unique_ptr<DesktopWidget> widget;
    // Set instead of widget for a `shader` slot.
    std::unique_ptr<LockShader> shader;
    // Set with shader for a `video` slot: the shader draws its frames.
    std::unique_ptr<LockVideo> video;
    bool videoStarted = false; // the shader holds a video frame
    // A widget slot sending dmabufs: copies each renderer frame into the buffer the shell does not show.
    std::unique_ptr<LockShader> copy;
    std::chrono::steady_clock::time_point lastShaderFrame;
    bool dmabufsAttached = false;
    // Index of the shader buffer the shell shows; the next frame goes into the other one.
    std::size_t shownBuffer = 1;
    Timer secondTimer;
    bool needsUpdate = true;
    bool needsLayout = true;
    bool dirty = true;
  };

  std::string readAll(int fd) {
    std::string text;
    char buffer[4096];
    for (ssize_t count = 0; (count = ::read(fd, buffer, sizeof(buffer))) > 0;) {
      text.append(buffer, static_cast<std::size_t>(count));
    }
    return text;
  }

  std::string readFileText(const std::filesystem::path& path) {
    std::ifstream file(path);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  }

  SettingsMap readSettings(const toml::table* table) {
    SettingsMap settings;
    if (table != nullptr) {
      for (const auto& [key, node] : *table) {
        if (auto value = andromeda::config::readWidgetSettingValue(node); value.has_value()) {
          settings.emplace(std::string(key.str()), std::move(*value));
        }
      }
    }
    return settings;
  }

  [[nodiscard]] bool usesDmabufs(const Slot& slot, const LockShader& shader) {
    return slot.server.dmabufAllowed() && shader.dmabufs().size() == 2;
  }

  // Draws `shader` into the buffer the shell does not show and sends it. Needs usesDmabufs.
  bool sendDmabuf(Slot& slot, LockShader& shader, std::string_view kind) {
    const auto& dmabufs = shader.dmabufs();
    if (!slot.dmabufsAttached) {
      // Buffer ids 1 and 2 are the shader's two dmabufs; id 0 stays the memfd buffer.
      slot.dmabufsAttached = slot.server.attachDmabuf(1, dmabufs[0]) && slot.server.attachDmabuf(2, dmabufs[1]);
      if (!slot.dmabufsAttached) {
        return false;
      }
      kLog.info("{} slot sends dmabufs", kind);
    }
    const std::size_t next = 1 - slot.shownBuffer;
    if (!shader.draw(next) || !slot.server.sendDmabufFrame(static_cast<std::uint32_t>(next) + 1)) {
      return false;
    }
    slot.shownBuffer = next;
    return true;
  }

  // Sends the renderer frame of a widget slot as a dmabuf (a GPU copy, no readback); false to send it by memfd.
  bool sendWidgetDmabuf(RenderContext& context, Slot& slot, LockGlContext* gl) {
    if (gl == nullptr || !slot.server.dmabufAllowed()) {
      slot.copy.reset();
      return false;
    }
    const TextureId frame = context.finishedOffscreenTexture(slot.target);
    if (!frame) {
      return false;
    }
    const std::uint32_t width = slot.target.bufferWidth();
    const std::uint32_t height = slot.target.bufferHeight();
    if (slot.copy == nullptr || slot.copy->width() != width || slot.copy->height() != height) {
      slot.copy.reset();
      slot.dmabufsAttached = false;
      slot.shownBuffer = 1;
      try {
        slot.copy = LockShader::copy(*gl, width, height);
      } catch (const std::exception& e) {
        kLog.warn("widget dmabuf copy: {}", e.what());
      }
    }
    bool sent = false;
    if (slot.copy != nullptr && usesDmabufs(slot, *slot.copy)) {
      slot.copy->setChannel0Texture(static_cast<GLuint>(frame.value()));
      sent = sendDmabuf(slot, *slot.copy, "widget");
    }
    (void)context.backend().makeCurrentNoSurface();
    return sent;
  }

  void render(RenderContext& context, Slot& slot, float deltaMs, LockGlContext* gl) {
    if (slot.shader != nullptr) {
      LockShader& shader = *slot.shader;
      if (slot.video != nullptr) {
        if (const auto frame = slot.video->takeFrame(); frame.has_value()) {
          const bool shown = frame->dmabuf.has_value() ? shader.setChannel0Dmabuf(*frame->dmabuf)
                                                       : shader.setChannel0Pixels(frame->pixels, frame->width, frame->height);
          if (!shown) {
            kLog.warn("video frame import failed; decoding in software");
            (void)slot.video->fallBack();
            slot.dirty = false;
            return;
          }
          slot.videoStarted = true;
        }
        // The player also wakes the slot for its own messages, before the first frame.
        if (!slot.videoStarted) {
          slot.dirty = false;
          return;
        }
      }
      slot.dirty = false;
      bool sent = false;
      if (usesDmabufs(slot, shader)) {
        sent = sendDmabuf(slot, shader, "shader");
      } else {
        const auto pixels = slot.server.frameBuffer(shader.width(), shader.height());
        sent = !pixels.empty() && shader.draw(0) && shader.read(0, pixels) && slot.server.sendFrame();
      }
      if (sent) {
        slot.lastShaderFrame = std::chrono::steady_clock::now();
      }
      // The shader leaves its own context current; widget code expects the renderer's.
      (void)context.backend().makeCurrentNoSurface();
      return;
    }
    if (slot.widget == nullptr) {
      return;
    }
    if (!context.makeCurrent(slot.target)) {
      return;
    }
    Renderer& renderer = slot.target.renderer();
    if (slot.widget->needsFrameTick()) {
      slot.widget->onFrameTick(deltaMs, renderer);
    }
    slot.animations.tick(deltaMs);
    if (std::exchange(slot.needsUpdate, false)) {
      slot.widget->update(renderer);
    }
    if (std::exchange(slot.needsLayout, false)) {
      slot.widget->layout(renderer);
    }
    (void)context.renderScene(slot.target, &slot.root);
    if (sendWidgetDmabuf(context, slot, gl)) {
      slot.dirty = false;
      return;
    }
    const auto pixels = slot.server.frameBuffer(slot.target.bufferWidth(), slot.target.bufferHeight());
    if (!pixels.empty() && context.readPixels(slot.target, pixels)) {
      slot.server.sendFrame();
      slot.dirty = false;
    }
  }

  [[nodiscard]] bool animating(const Slot& slot) {
    // A video slot draws when a frame arrives (dirty), not on every tick.
    if (slot.shader != nullptr && slot.video == nullptr) {
      return true;
    }
    return slot.widget != nullptr && (slot.widget->needsFrameTick() || slot.animations.hasActive());
  }

  // A video slot paces by its decoded frames, so only its upper bound applies.
  [[nodiscard]] std::chrono::milliseconds frameInterval(const Slot& slot) {
    return slot.shader != nullptr && slot.video == nullptr ? kShaderAnimationInterval : kFrameInterval;
  }

} // namespace

int runLockHelper(int argc, char* argv[]) {
  if (argc == 5 && std::strcmp(argv[2], "--thumbnail") == 0) {
    return lock_thumbnail::render(argv[3], argv[4]);
  }
  if (argc == 4 && std::strcmp(argv[2], "--decoder") == 0) {
    return lock_thumbnail::decoder(argv[3]);
  }
  int startFd = -1;
  for (int i = 2; i + 1 < argc; ++i) {
    if (std::strcmp(argv[i], "--start-fd") == 0) {
      startFd = std::atoi(argv[i + 1]);
    }
  }
  if (startFd < 0) {
    kLog.error("missing --start-fd");
    return 2;
  }

  toml::table start;
  try {
    start = toml::parse(readAll(startFd));
  } catch (const toml::parse_error& e) {
    kLog.error("bad start document: {}", e.description());
    return 2;
  }
  ::close(startFd);

  GlSharedContext shared;
  RenderContext context;
  try {
    shared.initializeSurfaceless();
    context.initialize(shared);
  } catch (const std::exception& e) {
    kLog.error("no GPU context: {}", e.what());
    return 1;
  }
  // Empty when the driver gives no second context: shader slots stay blank, widget slots send memfd frames.
  std::unique_ptr<LockGlContext> gl;
  try {
    gl = std::make_unique<LockGlContext>(shared);
  } catch (const std::exception& e) {
    kLog.warn("{}", e.what());
  }
  (void)context.backend().makeCurrentNoSurface();

  // Lock screen data only: clipboard, calendar and every action hook stay unset (DESIGN.md L5b detail).
  scripting::ScriptApiContext scriptApi;
  scriptApi.setDarkMode(start["dark"].value_or(true));
  scriptApi.setTimeFormat(start["time_format"].value_or(std::string{}));
  scriptApi.setDateFormat(start["date_format"].value_or(std::string{}));

  std::vector<std::filesystem::path> sources;
  if (const auto* array = start["plugin_sources"].as_array()) {
    for (const auto& node : *array) {
      if (const auto* path = node.as_string()) {
        sources.emplace_back(path->get());
      }
    }
  }
  scripting::PluginRegistry::instance().setSources(std::move(sources));
  scripting::PluginRegistry::instance().scan();

  std::unordered_map<std::string, SettingsMap> pluginSettings;
  if (const auto* table = start["plugin_settings"].as_table()) {
    for (const auto& [id, node] : *table) {
      pluginSettings.emplace(std::string(id.str()), readSettings(node.as_table()));
    }
  }
  const DesktopWidgetFactory factory(DesktopWidgetRuntimeServices{
      .scriptDeps = {.scriptApi = &scriptApi, .pluginSettings = &pluginSettings},
  });

  std::vector<std::unique_ptr<Slot>> slots;
  if (const auto* array = start["slot"].as_array()) {
    for (const auto& node : *array) {
      const auto* table = node.as_table();
      if (table == nullptr) {
        continue;
      }
      auto slot = std::make_unique<Slot>((*table)["fd"].value_or(-1));
      const float width = (*table)["width"].value_or(0.0F);
      const float height = (*table)["height"].value_or(0.0F);
      const float scale = (*table)["scale"].value_or(1.0F);
      const std::string type = (*table)["type"].value_or(std::string{});
      if (slot->server.fd() < 0 || width < 1.0F || height < 1.0F) {
        kLog.warn("skipping slot '{}'", type);
        continue;
      }
      if (type == "shader" || type == "video") {
        const SettingsMap settings = readSettings((*table)["settings"].as_table());
        const auto it = settings.find("path");
        const std::string* path = it != settings.end() ? std::get_if<std::string>(&it->second) : nullptr;
        const bool video = type == "video";
        const std::string source = video ? std::string(LockVideo::kCoverShader)
            : path != nullptr            ? readFileText(FileUtils::expandUserPath(*path))
                                         : "";
        try {
          if (gl == nullptr) {
            throw std::runtime_error("no GL context for the shaders");
          }
          slot->shader = LockShader::shadertoy(
              *gl, source, static_cast<std::uint32_t>(std::lround(width * scale)),
              static_cast<std::uint32_t>(std::lround(height * scale))
          );
          if (video) {
            slot->video = std::make_unique<LockVideo>(
                path != nullptr ? FileUtils::expandUserPath(*path).string() : std::string{}, true
            );
            slot->dirty = false;
          }
        } catch (const std::exception& e) {
          slot->shader.reset();
          // The slot stays open with no frames, so the shell keeps its placeholder and does not restart.
          kLog.warn("shader slot '{}': {}", path != nullptr ? *path : std::string{}, e.what());
        }
        (void)context.backend().makeCurrentNoSurface();
        slots.push_back(std::move(slot));
        continue;
      }
      slot->widget = factory.create(
          type, readSettings((*table)["settings"].as_table()), (*table)["content_scale"].value_or(1.0F)
      );
      if (slot->widget == nullptr) {
        kLog.warn("skipping slot '{}'", type);
        continue;
      }
      Slot* raw = slot.get();
      slot->target.createOffscreen(context);
      slot->target.setContentScale(scale);
      slot->target.setLogicalSize(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
      slot->target.resize(
          static_cast<std::uint32_t>(std::lround(width * scale)), static_cast<std::uint32_t>(std::lround(height * scale))
      );
      slot->root.setSize(width, height);
      slot->widget->setAnimationManager(&slot->animations);
      slot->widget->setUpdateCallback([raw] { raw->needsUpdate = raw->dirty = true; });
      slot->widget->setLayoutCallback([raw] { raw->needsUpdate = raw->needsLayout = raw->dirty = true; });
      slot->widget->setRedrawCallback([raw] { raw->dirty = true; });
      slot->widget->setFrameTickRequestCallback([raw] { raw->dirty = true; });
      slot->widget->create();
      slot->widget->setBox(width, height);
      auto transform = ui::node({});
      transform->setAnimationManager(&slot->animations);
      slot->root.addChild(std::move(transform))->addChild(slot->widget->releaseRoot());
      if (slot->widget->wantsSecondTicks()) {
        slot->secondTimer.startRepeating(std::chrono::seconds(1), [raw] { raw->needsUpdate = raw->dirty = true; });
      }
      slots.push_back(std::move(slot));
    }
  }
  if (slots.empty()) {
    kLog.warn("no slots to render");
    return 0;
  }

  auto lastFrame = std::chrono::steady_clock::now();
  std::vector<pollfd> fds;
  PollLoop loop;
  // The helper's own fds come first: stdin, then each slot's server, then each slot's video (-1: none).
  while (loop.runDeferred()) {
    const auto now = std::chrono::steady_clock::now();
    const float deltaMs = std::chrono::duration<float, std::milli>(now - lastFrame).count();
    bool rendered = false;
    std::optional<std::chrono::milliseconds> wake;
    const auto wakeWithin = [&wake](std::chrono::milliseconds wait) {
      wake = std::min(wake.value_or(wait), std::max(wait, std::chrono::milliseconds{0}));
    };
    for (auto& slot : slots) {
      const auto due = slot->lastShaderFrame + frameInterval(*slot);
      const bool shaderDue = slot->shader == nullptr || now >= due;
      const bool wants = slot->server.requested() && !slot->server.paused() && (slot->dirty || animating(*slot));
      if (wants && shaderDue) {
        render(context, *slot, deltaMs, gl.get());
        rendered = true;
      }
      if (wants && !shaderDue) {
        // A frame held back by the pacing wakes the loop when it is due, rounded up so it is not early.
        wakeWithin(std::chrono::ceil<std::chrono::milliseconds>(due - now));
      } else if (animating(*slot) && slot->server.requested() && !slot->server.paused()) {
        wakeWithin(frameInterval(*slot));
      }
    }
    if (rendered) {
      lastFrame = now;
    }

    fds.clear();
    fds.push_back({.fd = STDIN_FILENO, .events = POLLIN, .revents = 0});
    for (const auto& slot : slots) {
      fds.push_back({.fd = slot->server.fd(), .events = POLLIN, .revents = 0});
    }
    for (const auto& slot : slots) {
      fds.push_back({.fd = slot->video != nullptr ? slot->video->wakeFd() : -1, .events = POLLIN, .revents = 0});
    }
    int timeout = loop.prepare(fds);
    if (wake) {
      const int wakeMs = static_cast<int>(wake->count());
      timeout = timeout < 0 ? wakeMs : std::min(timeout, wakeMs);
    }
    if (::poll(fds.data(), fds.size(), timeout) < 0 && errno != EINTR) {
      return 1;
    }
    loop.dispatch(fds);
    if ((fds[0].revents & (POLLERR | POLLNVAL)) != 0) {
      return 0;
    }
    if ((fds[0].revents & (POLLIN | POLLHUP)) != 0) {
      char byte = 0;
      if (::read(STDIN_FILENO, &byte, 1) <= 0) {
        return 0;
      }
    }
    for (std::size_t i = 0; i < slots.size(); ++i) {
      if (fds[i + 1].revents != 0 && !slots[i]->server.dispatch()) {
        kLog.info("a slot closed; exiting");
        return 0;
      }
      if (slots[i]->server.takeResend()) {
        slots[i]->dirty = true;
      }
      if (slots[i]->video != nullptr) {
        slots[i]->video->setPaused(slots[i]->server.paused());
      }
      if (fds[i + 1 + slots.size()].revents != 0) {
        if (slots[i]->video->dispatch()) {
          slots[i]->dirty = true;
        } else {
          // The shell keeps the last frame; without its video the shader has nothing new to draw.
          slots[i]->video.reset();
          slots[i]->shader.reset();
        }
      }
    }
  }
  return loop.exitCode();
}
