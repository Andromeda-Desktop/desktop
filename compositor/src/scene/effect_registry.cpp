#include "scene/effect_registry.h"

#include "config/change.h"
#include "config/config.h"
#include "core/animation_loop.h"
#include "core/log.h"
#include "core/render_device.h"
#include "model/model_context.h"
#include "model/model_events.h"
#include "scene/effect_screens.h"
#include "scene/effect_slots.h"
#include "scene/scene_layers.h"
#include "wlr.h"

#include <algorithm>

extern "C" {
#include <andromedafx/render/effect.h>
}

namespace andromeda {
  namespace {
    // Event loops here and in change.cpp end at Overview; the slot table must agree.
    static_assert(static_cast<unsigned>(AnimationEvent::Overview) + 1 == FX_ANIMATION_SLOTS);
    static_assert(static_cast<unsigned>(AnimationEvent::Window) == FX_SLOT_WINDOW);
    static_assert(static_cast<unsigned>(AnimationEvent::BorderEffect) == FX_SLOT_BORDER_EFFECT);
    static_assert(static_cast<unsigned>(AnimationEvent::Drag) == FX_SLOT_DRAG);
    static_assert(static_cast<unsigned>(AnimationEvent::WindowsIn) == FX_SLOT_WINDOWS_IN);
    static_assert(static_cast<unsigned>(AnimationEvent::WindowsOut) == FX_SLOT_WINDOWS_OUT);
    constexpr Logger kLog("effects");
    EffectRegistry* s_registry = nullptr;

    // Entering transitions fade in with progress and leaving ones fade out. Only alpha changes, uniformly, so the
    // window's shape and its analytic shadow are unaffected.
    constexpr const char* kBuiltinFade = R"(vec4 animation(vec2 uv) {
    float alpha = andromeda_direction < 0.0 ? 1.0 - andromeda_clamped_progress : andromeda_clamped_progress;
    return andromeda_sample(uv) * alpha;
})";

    // The drag slot's built-in program. uv spans the drawn rectangle (node plus
    // expand); the inverse lookup contracts by DragPhysics::kContraction per step,
    // so 22 steps reach 0.1 px on a 200 px displacement and most fragments stop
    // earlier. Uniform indices are constants for GLSL ES 1.00.
    constexpr const char* kDeformation = R"(uniform vec2 andromeda_deformation[16];
vec2 physics_row(float t, vec2 a, vec2 b, vec2 c, vec2 d) {
  float u = 1.0 - t;
  return u * u * (u * a + 3.0 * t * b) + t * t * (3.0 * u * c + t * d);
}
vec2 physics_offset(vec2 p) {
  p = clamp(p, 0.0, 1.0);
  vec2 a = physics_row(p.x, andromeda_deformation[0], andromeda_deformation[1], andromeda_deformation[2], andromeda_deformation[3]);
  vec2 b = physics_row(p.x, andromeda_deformation[4], andromeda_deformation[5], andromeda_deformation[6], andromeda_deformation[7]);
  vec2 c = physics_row(p.x, andromeda_deformation[8], andromeda_deformation[9], andromeda_deformation[10], andromeda_deformation[11]);
  vec2 d = physics_row(p.x, andromeda_deformation[12], andromeda_deformation[13], andromeda_deformation[14], andromeda_deformation[15]);
  return physics_row(p.y, a, b, c, d);
}
vec4 animation(vec2 uv) {
  vec2 inner = (uv - andromeda_expand) / (1.0 - 2.0 * andromeda_expand);
  vec2 source = inner;
  for (int i = 0; i < 22; i++) {
    vec2 next = inner - physics_offset(source);
    bool done = all(lessThan(abs(next - source), vec2(1e-5)));
    source = next;
    if (done) break;
  }
  return andromeda_sample(source * (1.0 - 2.0 * andromeda_expand) + andromeda_expand);
})";

    // Slide keeps per-buffer alpha: its opacity curve differs from the lifecycle progress.
    bool builtinFadeApplies(const AnimationSettings& settings, AnimationEvent event) {
      return settings.enabled
          && ((event == AnimationEvent::WindowsIn && settings.windowsIn.enabled && settings.windowsIn.style != "slide")
              || (event == AnimationEvent::WindowsOut
                  && settings.windowsOut.enabled
                  && settings.windowsOut.style != "slide"));
    }

    fx_effect_kind toFxKind(EffectKind kind) {
      switch (kind) {
      case EffectKind::Animation:
        return FX_EFFECT_ANIMATION;
      case EffectKind::Border:
        return FX_EFFECT_BORDER;
      case EffectKind::Window:
        return FX_EFFECT_WINDOW;
      case EffectKind::Screen:
        return FX_EFFECT_SCREEN;
      case EffectKind::Cursor:
        return FX_EFFECT_CURSOR;
      }
      return FX_EFFECT_ANIMATION;
    }

    template <typename Value>
    void bind(wlr_scene_node* node, AnimationEvent event, const Value& value, float progress, float direction) {
      if (node == nullptr) {
        return;
      }
      fx_animation_parameters parameters{};
      parameters.progress = progress;
      parameters.linear_progress = static_cast<float>(value.progress());
      parameters.direction = direction;
      parameters.transition_id = value.transitionId();
      std::ranges::copy(value.shaderSeed(), parameters.random_seed);
      EffectRegistry& registry = effectRegistry();
      fx_effect_shader* shader = value.animating() ? registry.lifecycleEffect(event) : nullptr;
      // A preset bound to this event gets the shared uniforms too: andromeda_time (when it reads it) and, for
      // palette = true, the [colors] palette. The built-in fade has no preset and reads neither.
      if (shader != nullptr) {
        if (const EffectPreset* preset = registry.animationPreset(event)) {
          registry.fillTimeUniforms(parameters, registry.clockSeconds(), *preset, shader);
        }
      }
      wlr_scene_node_set_animation(node, static_cast<unsigned>(event), shader, &parameters);
    }
  } // namespace

  EffectRegistry& effectRegistry() { return *s_registry; }

  EffectRegistry::EffectRegistry(const ModelContext& model) : m_model(model) { s_registry = this; }

  EffectRegistry::~EffectRegistry() {
    clear();
    if (s_registry == this) {
      s_registry = nullptr;
    }
  }

  void EffectRegistry::clear() {
    cancelPrepareWait();
    m_programs.clear();
    m_builtinFade.reset();
    dropDeformation();
    m_persistentReferenced = false;
    m_inPlaceReferenced = false;
    m_cursorActive = false;
    m_renderer = nullptr;
  }

  void EffectRegistry::updateCursorActive() {
    m_cursorActive = preset(m_model.effectSlots.cursorSlot().effectiveName(), EffectKind::Cursor) != nullptr
        && !m_ledger.suspended();
  }

  void EffectRegistry::setAudio(const EffectAudio& audio) {
    if (m_audio == audio) {
      return;
    }
    m_audio = audio;
    const EffectScreens& screens = *m_model.ports.effectScreens;
    for (size_t index = 0; index < screens.effectScreenCount(); ++index) {
      screens.effectScreen(index).scheduleAudioFrame();
    }
  }

  void EffectRegistry::setSuspended(bool suspended) {
    m_ledger.setSuspended(suspended);
    updateCursorActive();
  }

  void EffectRegistry::removeOutput(const Output* output, const wlr_output* wlrOutput) {
    m_ledger.removeOutput(output);
    if (m_pointerWlrOutput == wlrOutput) {
      m_pointerWlrOutput = nullptr;
    }
  }

  void EffectRegistry::referencedNames(std::vector<std::string>& names) const {
    const Config& settings = config();
    const auto add = [&](std::string_view name) {
      if (!name.empty() && name != kEffectOff && std::ranges::find(names, name) == names.end()) {
        names.emplace_back(name);
      }
    };
    add(settings.effects.border);
    add(settings.effects.window);
    add(settings.effects.screen);
    add(settings.effects.cursor);
    for (const WindowRule& rule : settings.windowRules) {
      add(rule.borderEffect.value_or(""));
      add(rule.windowEffect.value_or(""));
    }
    for (const OutputRule& rule : settings.outputs) {
      add(rule.screenEffect.value_or(""));
    }
    for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; ++slot) {
      const auto binding = settings.animation.eventEffect(static_cast<AnimationEvent>(slot));
      if (binding.effect != nullptr && settings.animation.enabled && binding.enabled) {
        add(*binding.effect);
      }
    }
    for (const std::string& name : configuredEffectActionRoots(settings)) {
      add(name);
    }
    for (const std::string& name : m_model.effectSlots.runtimeSelectors()) {
      add(name);
    }
    for (const EffectPool& pool : settings.effects.pools) {
      if (std::ranges::find(names, pool.name) != names.end()) {
        for (const std::string& member : pool.members) {
          add(member);
        }
      }
    }
    // A referenced border preset pulls its overlay in. Overlays name window presets, which carry none of their own.
    for (const EffectPreset& preset : settings.effects.presets) {
      if (!preset.overlay.empty() && std::ranges::find(names, preset.name) != names.end()) {
        add(preset.overlay);
      }
    }
  }

  void EffectRegistry::compile(const EffectPreset& preset) {
    auto [slot, inserted] = m_programs.try_emplace(preset.name);
    Entry& entry = slot->second;
    if (!inserted && entry.kind == preset.kind && entry.code == preset.shader.code) {
      return;
    }
    entry.kind = preset.kind;
    entry.code = preset.shader.code;
    entry.shader.reset();
    if (preset.inert()) {
      return;
    }
    const std::string label =
        preset.shader.file.empty() ? "effects.preset." + preset.name : preset.shader.file.string();
    entry.shader = {
        fx_effect_shader_create(m_renderer, toFxKind(preset.kind), preset.shader.code.c_str(), label.c_str()),
        fx_effect_shader_unref
    };
    if (entry.shader == nullptr) {
      kLog.error(
          "effect preset '{}' ({}) failed to compile; rendering plainly", preset.name, effectKindName(preset.kind)
      );
    }
  }

  void EffectRegistry::cancelPrepareWait() {
    if (m_prepareWaiting != nullptr) {
      fx_renderer_cancel_kick(m_prepareWaiting, onRendererHome, this);
      m_prepareWaiting = nullptr;
    }
  }

  void EffectRegistry::onRendererHome(void* data, bool /*ok*/) {
    auto* self = static_cast<EffectRegistry*>(data);
    self->m_prepareWaiting = nullptr;
    self->prepare(self->m_model.device.renderer());
    if (self->preparing()) {
      return;
    }
    self->m_model.ports.events->effectProgramsReady();
  }

  void EffectRegistry::prepare(wlr_renderer* renderer) {
    if (m_prepareWaiting != nullptr && m_prepareWaiting != renderer) {
      cancelPrepareWait();
    }
    // Compiling needs the GL context: while a render job holds it, compile when it returns instead of waiting for it.
    if (!fx_renderer_context_home(renderer)) {
      if (m_prepareWaiting != renderer) {
        m_prepareWaiting = renderer;
        fx_renderer_kick(renderer, onRendererHome, this);
      }
      return;
    }
    m_prepareWaiting = nullptr;
    if (renderer != m_renderer) {
      // Programs belong to one GL context. A new renderer starts from nothing.
      m_programs.clear();
      m_builtinFade.reset();
      dropDeformation();
      m_renderer = renderer;
    }
    const Config& settings = config();
    std::vector<std::string> names;
    referencedNames(names);
    std::erase_if(m_programs, [&](const auto& item) { return std::ranges::find(names, item.first) == names.end(); });
    for (const std::string& name : names) {
      if (const EffectPreset* preset = findEffectPreset(settings.effects, name)) {
        compile(*preset);
      }
    }
    m_persistentReferenced = std::ranges::any_of(m_programs, [](const auto& item) {
      return item.second.kind != EffectKind::Animation && item.second.shader != nullptr;
    });
    m_inPlaceReferenced = std::ranges::any_of(m_programs, [](const auto& item) {
      const EffectKind kind = item.second.kind;
      return (kind == EffectKind::Window || kind == EffectKind::Screen || kind == EffectKind::Cursor)
          && item.second.shader != nullptr;
    });
    updateCursorActive();
    const bool fadeNeeded = builtinFadeApplies(settings.animation, AnimationEvent::WindowsIn)
        || builtinFadeApplies(settings.animation, AnimationEvent::WindowsOut);
    if (fadeNeeded && m_builtinFade == nullptr) {
      m_builtinFade = {
          fx_effect_shader_create(m_renderer, FX_EFFECT_ANIMATION, kBuiltinFade, "animation.builtin_fade"),
          fx_effect_shader_unref
      };
      fx_effect_shader_set_shape_preserving(m_builtinFade.get(), true);
    } else if (!fadeNeeded) {
      m_builtinFade.reset();
    }
    if (!settings.animation.enabled || !settings.animation.windowsDrag.physics) {
      dropDeformation();
    } else if (!m_deformationCompiled) {
      m_deformationCompiled = true;
      m_deformation = {
          fx_effect_shader_create(m_renderer, FX_EFFECT_ANIMATION, kDeformation, "animation.windows_drag"),
          fx_effect_shader_unref
      };
      if (m_deformation == nullptr) {
        kLog.error("the drag physics program failed to compile; dragged windows stay rigid");
      }
    }
    syncLightLayer();
    applyOutputEffects();
    const EffectScreens& screens = *m_model.ports.effectScreens;
    for (size_t index = 0; index < screens.effectScreenCount(); ++index) {
      screens.effectScreen(index).requestFrame();
    }
  }

  void EffectRegistry::applyOutputEffects() {
    const EffectScreens& screens = *m_model.ports.effectScreens;
    for (size_t index = 0; index < screens.effectScreenCount(); ++index) {
      screens.effectScreen(index).applyOutputEffects();
    }
  }

  void EffectRegistry::pointerMoved(double lx, double ly, bool visible) {
    // History that starts here needs its instance re-bound so it asks for fade frames; while it lasts, those frames
    // re-bind it and drop the request once it expires.
    bool motionStarted = false;
    const EffectScreens& screens = *m_model.ports.effectScreens;
    for (size_t index = 0; index < screens.effectScreenCount(); ++index) {
      wlr_scene_output* sceneOutput = screens.effectScreen(index).sceneOutput();
      const bool motionBefore = wlr_scene_output_cursor_motion_active(sceneOutput);
      wlr_scene_output_set_effect_time(sceneOutput, m_model.animation.clockMsec());
      wlr_scene_output_set_effect_pointer(sceneOutput, lx, ly, visible);
      motionStarted = motionStarted || (!motionBefore && wlr_scene_output_cursor_motion_active(sceneOutput));
    }
    // The cursor instance's visibility follows the output under the pointer.
    const wlr_output* under = screens.outputUnder(lx, ly);
    if (under != m_pointerWlrOutput || visible != m_pointerVisible || motionStarted) {
      m_pointerWlrOutput = under;
      m_pointerVisible = visible;
      applyOutputEffects();
    }
  }

  void EffectRegistry::updateInstance(const void* owner, const EffectInstanceState& state) {
    const unsigned before = m_ledger.eligible(state.output);
    m_ledger.update(owner, state);
    if (before == 0 && m_ledger.eligible(state.output) > 0) {
      m_model.ports.effectScreens->scheduleEffectFrame(state.output);
    }
  }

  void EffectRegistry::removeInstance(const void* owner) { m_ledger.remove(owner); }

  void EffectRegistry::retainRequirements(const fx_effect_requirements& requirements) {
    m_retainedPersistent += requirements.persistent ? 1U : 0U;
    m_retainedInPlace += requirements.in_place ? 1U : 0U;
    m_retainedLight += requirements.light ? 1U : 0U;
    if (requirements.light) {
      syncLightLayer();
    }
  }

  void EffectRegistry::releaseRequirements(const fx_effect_requirements& requirements) {
    m_retainedPersistent -= requirements.persistent ? 1U : 0U;
    m_retainedInPlace -= requirements.in_place ? 1U : 0U;
    m_retainedLight -= requirements.light ? 1U : 0U;
    if (requirements.light) {
      syncLightLayer();
    }
  }

  void EffectRegistry::syncLightLayer() {
    const bool lit = std::ranges::any_of(config().effects.presets, [this](const EffectPreset& entry) {
      return entry.light && preset(entry.name, EffectKind::Border) != nullptr;
    });
    m_model.layers.setEffectLight(lit || m_retainedLight > 0);
  }

  fx_effect_shader* EffectRegistry::preset(std::string_view name, EffectKind kind) const {
    const auto entry = m_programs.find(name);
    return entry != m_programs.end() && entry->second.kind == kind ? entry->second.shader.get() : nullptr;
  }

  std::string_view EffectRegistry::programState(std::string_view name) const {
    const EffectPreset* configured = presetConfig(name);
    if (configured == nullptr || configured->inert()) {
      return "inert";
    }
    const auto entry = m_programs.find(name);
    if (entry == m_programs.end()
        || entry->second.kind != configured->kind
        || entry->second.code != configured->shader.code) {
      return "unreferenced";
    }
    return entry->second.shader != nullptr ? "compiled" : "failed";
  }

  const EffectPreset* EffectRegistry::presetConfig(std::string_view name) const {
    return findEffectPreset(config().effects, name);
  }

  fx_effect_shader* EffectRegistry::animationEffect(AnimationEvent event) const {
    const AnimationSettings& settings = config().animation;
    const auto binding = settings.eventEffect(event);
    if (binding.effect == nullptr || !settings.enabled || !binding.enabled || binding.effect->empty()) {
      return nullptr;
    }
    return preset(*binding.effect, EffectKind::Animation);
  }

  fx_effect_shader* EffectRegistry::lifecycleEffect(AnimationEvent event) const {
    if (fx_effect_shader* custom = animationEffect(event)) {
      return custom;
    }
    return builtinFadeApplies(config().animation, event) ? m_builtinFade.get() : nullptr;
  }

  void EffectRegistry::dropDeformation() {
    m_deformation.reset();
    m_deformationCompiled = false;
  }

  fx_effect_shader* EffectRegistry::deformationShader() const {
    const AnimationSettings& settings = config().animation;
    return settings.enabled && settings.windowsDrag.physics ? m_deformation.get() : nullptr;
  }

  const EffectPreset* EffectRegistry::animationPreset(AnimationEvent event) const {
    const auto binding = config().animation.eventEffect(event);
    return binding.effect != nullptr && !binding.effect->empty() ? findEffectPreset(config().effects, *binding.effect)
                                                                 : nullptr;
  }

  float EffectRegistry::clockSeconds() const {
    const uint64_t now = m_model.animation.clockMsec();
    if (!m_clockEpochSet) {
      m_clockEpochMsec = now;
      m_clockEpochSet = true;
    }
    return effectClockSeconds(now, m_clockEpochMsec);
  }

  void EffectRegistry::fillTimeUniforms(
      fx_animation_parameters& parameters, float seconds, const EffectPreset& preset, const fx_effect_shader* shader
  ) const {
    if (fx_effect_shader_reads(shader, "andromeda_time")) {
      if (fx_uniform* time = fx_parameters_add_uniform(&parameters, "andromeda_time", FX_UNIFORM_FLOAT, 1)) {
        time->floats[0] = seconds;
      }
    }
    if (!preset.palette) {
      return;
    }
    const auto palette = effectPalette(config().colors);
    if (fx_uniform* colors = fx_parameters_add_uniform(&parameters, "andromeda_palette", FX_UNIFORM_VEC4, 4)) {
      for (size_t i = 0; i < palette.size(); ++i) {
        std::ranges::copy(palette[i], &colors->floats[i * 4]);
      }
    }
    if (fx_uniform* count = fx_parameters_add_uniform(&parameters, "andromeda_palette_count", FX_UNIFORM_INT, 1)) {
      count->ints[0] = static_cast<int32_t>(palette.size());
    }
  }

  void bindAnimationEffect(wlr_scene_node* node, AnimationEvent event, const AnimatedValue& value, float direction) {
    const double distance = value.target() - value.from();
    const auto progress = static_cast<float>(
        distance != 0.0 ? (value.current() - value.from()) / distance : evaluateCurve(value.curve(), value.progress())
    );
    bind(node, event, value, progress, direction != 0.0F ? direction : (distance < 0.0 ? -1.0F : 1.0F));
  }

  void bindAnimationEffect(wlr_scene_node* node, AnimationEvent event, const AnimatedColor& value, float direction) {
    bind(node, event, value, static_cast<float>(value.travelled()), direction);
  }

} // namespace andromeda
