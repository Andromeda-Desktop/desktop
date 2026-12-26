#include "capture/recording_interface.h"

#include "capture/screen_recorder.h"
#include "compositors/compositor_platform.h"
#include "platform/input_events.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cerrno>
#include <optional>
#include <utility>
#include <variant>
#include <wayland-client-protocol.h>

RecordingInterface::~RecordingInterface() {
  if (m_trimSync != nullptr) {
    wl_callback_destroy(m_trimSync);
    m_trimSync = nullptr;
  }
}

void RecordingInterface::initialize(
    WaylandConnection& wayland, const CompositorPlatform& platform, ConfigService* config, RenderContext* renderContext
) {
  m_wayland = &wayland;
  m_platform = &platform;
  const auto switchSound = [this](bool recording::Sound::* which) {
    if (m_recorder == nullptr) {
      return;
    }
    if (std::optional<recording::Sound> sound = m_recorder->sound(); sound.has_value()) {
      (*sound).*which = !((*sound).*which);
      m_recorder->setSound(*sound);
    }
  };
  m_controls.initialize(
      wayland, platform, config, renderContext,
      {.togglePause =
           [this] {
             if (m_recorder == nullptr) {
               return;
             }
             std::holds_alternative<recording::Paused>(m_recorder->state().phase) ? m_recorder->resume()
                                                                                  : m_recorder->pause();
           },
       .toggleMicrophone = [switchSound] { switchSound(&recording::Sound::microphone); },
       .toggleComputer = [switchSound] { switchSound(&recording::Sound::computer); },
       .toggleDrawing = [this] { toggleDrawing(); },
       .stop =
           [this] {
             if (m_recorder != nullptr) {
               m_recorder->stop();
             }
           },
       .onVisibilityChanged =
           [this] {
             if (m_onControlsChanged) {
               m_onControlsChanged();
             }
           }}
  );
  m_drawing.initialize(wayland, config, renderContext);
  m_trim.initialize(
      wayland, platform, config, renderContext,
      [this](const std::string& file, recording::Range range, recording::ExportFormat format) {
        if (m_recorder != nullptr) {
          m_recorder->save(file, range, format);
        }
      },
      [this] {
        if (m_recorder != nullptr) {
          m_recorder->tellSaved();
        }
      }
  );
}

void RecordingInterface::attach(ScreenRecorder& recorder) {
  m_recorder = &recorder;
  recorder.setTrimCallback([this](const std::string& file, std::chrono::nanoseconds length) {
    return offerTrim(file, length);
  });
  recorder.setBeforeStart([this](std::function<void()> ready) { hideTrimThen(std::move(ready)); });
}

void RecordingInterface::onTrimHidden(void* data, wl_callback* callback, std::uint32_t /*serial*/) {
  auto* self = static_cast<RecordingInterface*>(data);
  wl_callback_destroy(callback);
  self->m_trimSync = nullptr;
  auto waiting = std::exchange(self->m_afterTrimHide, {});
  for (auto& ready : waiting) {
    if (ready) {
      ready();
    }
  }
}

void RecordingInterface::hideTrimThen(std::function<void()> ready) {
  const bool hadTrim = m_trim.visible();
  if (!hadTrim && m_trimSync == nullptr) {
    ready();
    return;
  }
  if (hadTrim) {
    m_trim.hide();
  }
  wl_display* display = m_wayland != nullptr ? m_wayland->display() : nullptr;
  if (display == nullptr) {
    ready();
    return;
  }
  if (m_trimSync == nullptr) {
    static constexpr wl_callback_listener listener = {.done = &RecordingInterface::onTrimHidden};
    m_trimSync = wl_display_sync(display);
    if (m_trimSync == nullptr || wl_callback_add_listener(m_trimSync, &listener, this) != 0) {
      if (m_trimSync != nullptr) {
        wl_callback_destroy(m_trimSync);
        m_trimSync = nullptr;
      }
      ready();
      return;
    }
    if (wl_display_flush(display) < 0 && errno != EAGAIN) {
      wl_callback_destroy(m_trimSync);
      m_trimSync = nullptr;
      ready();
      return;
    }
  }
  m_afterTrimHide.push_back(std::move(ready));
}

void RecordingInterface::sync() {
  if (m_recorder == nullptr) {
    return;
  }
  RecordingControls::View view;
  const recording::Phase& phase = m_recorder->state().phase;
  // They come with the first picture, which is when the clock starts.
  if (const auto* paused = std::get_if<recording::Paused>(&phase)) {
    view.source = m_recorder->source();
    view.recorded = paused->recorded;
  } else if (std::holds_alternative<recording::Running>(phase)) {
    view.source = m_recorder->source();
    view.since = m_recorder->recordingSince();
  }
  if (!std::holds_alternative<recording::Idle>(phase)) {
    m_trim.hide();
  }
  if (view.source.has_value()) {
    view.sound = m_recorder->sound().value_or(recording::Sound{});
  } else {
    m_drawing.hide();
  }
  // A video of one window does not show what is drawn over it.
  view.canDraw = !view.source.has_value() || !std::holds_alternative<capture_session::WindowTarget>(*view.source);
  view.drawing = m_drawing.visible();
  m_controls.update(view);
}

void RecordingInterface::toggleDrawing() {
  if (m_drawing.visible()) {
    m_drawing.hide();
    sync();
    return;
  }
  const auto source = m_recorder != nullptr ? m_recorder->source() : std::nullopt;
  if (!source.has_value()) {
    return;
  }
  const auto* area = std::get_if<capture_session::AreaTarget>(&*source);
  const auto* screen = std::get_if<capture_session::ScreenTarget>(&*source);
  const std::string name = screen != nullptr ? screen->output : m_recorder->outputFor(*source);
  const auto& outputs = m_platform->outputs();
  const auto output = std::ranges::find(outputs, name, &WaylandOutput::connectorName);
  if (output == outputs.end()) {
    return;
  }
  LogicalRect sheet{
      .x = output->logicalX, .y = output->logicalY, .width = output->logicalWidth, .height = output->logicalHeight
  };
  if (area != nullptr) {
    // Only what is recorded of the area: the part on its screen.
    const int right = std::min(sheet.x + sheet.width, area->rect.x + area->rect.width);
    const int bottom = std::min(sheet.y + sheet.height, area->rect.y + area->rect.height);
    sheet.x = std::max(sheet.x, area->rect.x);
    sheet.y = std::max(sheet.y, area->rect.y);
    sheet.width = right - sheet.x;
    sheet.height = bottom - sheet.y;
  }
  m_drawing.show(*output, sheet);
  sync();
}

bool RecordingInterface::offerTrim(const std::string& file, std::chrono::nanoseconds length) {
  // A new recording may run already.
  if (m_recorder == nullptr || m_recorder->active()) {
    return false;
  }
  m_trim.show({.file = file, .length = length});
  return m_trim.visible();
}

void RecordingInterface::onOutputChange() {
  m_drawing.hide();
  m_controls.onPlacesChanged();
  sync();
}

void RecordingInterface::onWindowsChanged() {
  if (const auto source = m_recorder != nullptr && m_recorder->active() ? m_recorder->source() : std::nullopt;
      source.has_value() && std::holds_alternative<capture_session::WindowTarget>(*source)) {
    m_controls.onPlacesChanged();
  }
}

bool RecordingInterface::onPointerEvent(const PointerEvent& event) {
  return m_controls.onPointerEvent(event) || m_drawing.onPointerEvent(event) || m_trim.onPointerEvent(event);
}
