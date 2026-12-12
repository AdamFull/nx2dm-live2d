#include "live2d/live2d_asset_preview.h"

#if NX_WITH_EDITOR
#include "core/foundation/math/names.h"
#include "core/foundation/strings/format.h"

#include "live2d/live2d_component.h"
#include "live2d/live2d_draw.h"
#include "rendering/render2d/debug_lines.h"
#include "scene/components.h"

#include <Model/CubismModel.hpp>
#include <Motion/ACubismMotion.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>

namespace nxm::live2d {

namespace {

using nxe::AssetPreviewChoice;
using nxe::AssetPreviewControl;
using nxe::AssetPreviewList;
using nxe::AssetPreviewSetting;
using nxe::AssetPreviewState;
namespace csm = Live2D::Cubism::Framework;

constexpr u32 HIT_AREA_RGBA = 0xff60d0ffu;
/// What the preview drives apart from the model's parameters and parts.
constexpr std::array BEHAVIOURS{PREVIEW_LOOK, PREVIEW_BLINK, PREVIEW_BREATHE,
                                PREVIEW_PHYSICS, PREVIEW_MOUTH};

[[nodiscard]] bool behaviour(const nx::string_view name) noexcept {
  return std::find(BEHAVIOURS.begin(), BEHAVIOURS.end(), name) !=
         BEHAVIOURS.end();
}

[[nodiscard]] bool switched(const AssetPreviewChoice &choice,
                            const nx::string_view name) noexcept {
  return choice.setting(name).value_or(1.f) >= 0.5f;
}

[[nodiscard]] nx::string motion_label(const nx::string_view group,
                                      const i32 index) {
  return nx::format("{} {}", group, index + 1);
}

struct MotionRef {
  nx::string_view group;
  i32 index = 0;
};

[[nodiscard]] std::optional<MotionRef> motion_of(const nx::string_view label) {
  const usize space = label.rfind(' ');
  if (space == nx::string_view::npos)
    return std::nullopt;
  const nx::string_view number = label.substr(space + 1);
  i32 shown = 0;
  const auto [end, error] =
      std::from_chars(number.data(), number.data() + number.size(), shown);
  if (error != std::errc{} || end != number.data() + number.size() || shown < 1)
    return std::nullopt;
  return MotionRef{label.substr(0, space), shown - 1};
}

[[nodiscard]] nx::string_view parameter_id(csm::CubismModel &model,
                                           const i32 index) {
  return model.GetParameterId(nx::cast<csm::csmUint32>(index))
      ->GetString()
      .GetRawString();
}

[[nodiscard]] nx::string_view part_id(csm::CubismModel &model,
                                      const i32 index) {
  return model.GetPartId(nx::cast<csm::csmUint32>(index))
      ->GetString()
      .GetRawString();
}

[[nodiscard]] bool names_parameter(csm::CubismModel &model,
                                   const nx::string_view id) {
  for (i32 i = 0; i < model.GetParameterCount(); ++i)
    if (parameter_id(model, i) == id)
      return true;
  return false;
}

/// Adds the model's parameters and parts as settings. A part named as a
/// parameter is left out: a setting's name says which it sets.
void describe_settings(csm::CubismModel &model, AssetPreviewState &out) {
  for (i32 i = 0; i < model.GetParameterCount(); ++i) {
    const auto at = nx::cast<csm::csmUint32>(i);
    out.settings.push_back({.name = nx::string(parameter_id(model, i)),
                            .lo = model.GetParameterMinimumValue(at),
                            .hi = model.GetParameterMaximumValue(at),
                            .value = model.GetParameterValue(i),
                            .group = nx::string(PREVIEW_PARAMETERS)});
  }
  for (i32 i = 0; i < model.GetPartCount(); ++i) {
    const nx::string_view id = part_id(model, i);
    if (names_parameter(model, id))
      continue;
    out.settings.push_back({.name = nx::string(id),
                            .value = model.GetPartOpacity(i),
                            .group = nx::string(PREVIEW_PARTS)});
  }
}

/// Holds what @p choice sets; whether that changed what is held.
bool hold_settings(csm::CubismModel &model, Animator &animator,
                   const AssetPreviewChoice &choice) {
  nx::vector<Animator::Held> parameters;
  nx::vector<Animator::Held> parts;
  if (choice.settings.has_value())
    for (const AssetPreviewChoice::Setting &setting : *choice.settings)
      if (!behaviour(setting.name))
        (names_parameter(model, setting.name) ? parameters : parts)
            .push_back({setting.name, setting.value});
  const auto same = [](const nx::vector<Animator::Held> &a,
                       const nx::vector<Animator::Held> &b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                      [](const Animator::Held &x, const Animator::Held &y) {
                        return x.id == y.id && x.value == y.value;
                      });
  };
  const nx::vector<Animator::Held> held_parameters = animator.held_parameters();
  const nx::vector<Animator::Held> held_parts = animator.held_parts();
  animator.hold(parameters, parts);
  return !same(held_parameters, animator.held_parameters()) ||
         !same(held_parts, animator.held_parts());
}

[[nodiscard]] Live2DRuntime *shown(nxe::scene::Scene &scene,
                                   const nxe::scene::Entity e) {
  Live2DRuntime *const runtime = scene.registry().try_get<Live2DRuntime>(e);
  return runtime != nullptr && runtime->ready() ? runtime : nullptr;
}

/// The model's canvas in its scene, its node at the origin.
void canvas_extent(const Live2DModel &model, const ModelAsset &asset,
                   float2 &lo, float2 &hi) {
  const CanvasInfo canvas = asset.canvas();
  lo = float2(-canvas.origin_x_units(), -canvas.origin_y_units()) * model.scale;
  hi = float2(canvas.width_units() - canvas.origin_x_units(),
              canvas.height_units() - canvas.origin_y_units()) *
       model.scale;
}

[[nodiscard]] bool looks(nxe::scene::Scene &scene, const nxe::scene::Entity e) {
  const Live2DPreviewLook *const look =
      scene.registry().try_get<Live2DPreviewLook>(e);
  return look == nullptr || look->on;
}

void describe_behaviours(const Live2DModel &model, const Live2DRuntime &runtime,
                         const bool look, AssetPreviewState &out) {
  const auto toggle = [&out](const nx::string_view name, const bool on) {
    out.settings.push_back(
        {.name = nx::string(name), .value = on ? 1.f : 0.f, .toggle = true});
  };
  toggle(PREVIEW_LOOK, look);
  toggle(PREVIEW_BLINK, model.blink);
  toggle(PREVIEW_BREATHE, model.breathe);
  if (runtime.asset.has_physics())
    toggle(PREVIEW_PHYSICS, runtime.animator.physics());
  out.settings.push_back(
      {.name = nx::string(PREVIEW_MOUTH), .value = model.mouth});
}

void describe_voice(const PreviewSpeech &speech, nxe::scene::Scene &scene,
                    const nxe::scene::Entity e, AssetPreviewState &out) {
  const Live2DRuntime *const runtime = shown(scene, e);
  if (runtime == nullptr || runtime->asset.lip_sync().empty() || !speech.events)
    return;
  AssetPreviewList voices{.name = nx::string(PREVIEW_VOICE)};
  voices.values.push_back(nx::string());
  speech.events(voices.values);
  if (voices.values.size() == 1)
    return;
  if (const Live2DPreviewVoice *const voice =
          scene.registry().try_get<Live2DPreviewVoice>(e))
    voices.value = voice->event;
  out.lists.push_back(std::move(voices));
}

/// Speaks the voice the choice names in place of the one before; whether
/// it changed.
bool speak(const PreviewSpeech &speech, nxe::scene::Scene &scene,
           const nxe::scene::Entity e, Live2DModel &model,
           const AssetPreviewChoice &choice) {
  const std::optional<nx::string_view> said = choice.value(PREVIEW_VOICE);
  if (!said.has_value())
    return false;
  Live2DPreviewVoice *voice = scene.registry().try_get<Live2DPreviewVoice>(e);
  if (voice == nullptr)
    voice = scene.registry().try_emplace_or_replace<Live2DPreviewVoice>(e);
  if (voice == nullptr || voice->event == *said)
    return false;
  if (model.voice != 0 && speech.stop)
    speech.stop(model.voice);
  model.voice = 0;
  voice->event = nx::string(*said);
  if (!said->empty() && speech.play)
    model.voice = speech.play(*said);
  if (model.voice == 0)
    voice->event.clear();
  return true;
}

void describe(nxe::scene::Scene &scene, const nxe::scene::Entity e,
              AssetPreviewState &out) {
  const Live2DModel *const model = scene.registry().try_get<Live2DModel>(e);
  Live2DRuntime *const runtime = scene.registry().try_get<Live2DRuntime>(e);
  if (model == nullptr || runtime == nullptr)
    return;
  out.error = runtime->error;
  if (shown(scene, e) == nullptr) {
    if (!out.error.empty())
      out.status = AssetPreviewState::Status::Failed;
    return;
  }
  out.status = AssetPreviewState::Status::Shown;
  out.controls = AssetPreviewControl::Loop | AssetPreviewControl::Speed;
  const ModelAsset &asset = runtime->asset;
  const Animator &animator = runtime->animator;

  AssetPreviewList motions{.name = nx::string(PREVIEW_MOTION)};
  for (const MotionEntry &entry : asset.motions())
    motions.values.push_back(motion_label(entry.group.view(), entry.index));
  if (!animator.motion_group().empty())
    motions.value =
        motion_label(animator.motion_group(), animator.motion_index());
  out.lists.push_back(std::move(motions));

  AssetPreviewList expressions{.name = nx::string(PREVIEW_EXPRESSION)};
  expressions.values.push_back(nx::string());
  for (const ExpressionEntry &entry : asset.expressions())
    expressions.values.push_back(entry.name);
  if (animator.expression_weight() > 0.f)
    expressions.value = nx::string(animator.expression());
  out.lists.push_back(std::move(expressions));
  describe_behaviours(*model, *runtime, looks(scene, e), out);
  if (csm::CubismModel *const shape = asset.model())
    describe_settings(*shape, out);
  if (!asset.hit_areas().empty())
    out.overlays.push_back(nx::string(PREVIEW_HIT_AREAS));
  canvas_extent(*model, asset, out.lo, out.hi);

  if (!animator.motion_group().empty()) {
    out.time = animator.motion_time();
    if (Live2D::Cubism::Framework::ACubismMotion *const motion =
            asset.find_motion(animator.motion_group(),
                              animator.motion_index())) {
      const f32 duration = motion->GetLoopDuration();
      if (duration > 0.f) {
        out.duration = duration;
        out.time = animator.motion_loop() ? std::fmod(out.time, duration)
                                          : nx::min(out.time, duration);
      }
    }
  }
}

void apply(const PreviewSpeech &speech, nxe::scene::Scene &scene,
           const nxe::scene::Entity e, const AssetPreviewChoice &choice) {
  Live2DRuntime *const runtime = shown(scene, e);
  Live2DModel *const model = scene.registry().try_get<Live2DModel>(e);
  if (runtime == nullptr || model == nullptr)
    return;
  model->time_scale = choice.speed;
  const bool before_blink = model->blink;
  const bool before_breathe = model->breathe;
  const bool before_physics = runtime->animator.physics();
  const f32 before_mouth = model->mouth;
  model->blink = switched(choice, PREVIEW_BLINK);
  model->breathe = switched(choice, PREVIEW_BREATHE);
  runtime->animator.set_physics(switched(choice, PREVIEW_PHYSICS));
  model->mouth =
      nx::clamp(choice.setting(PREVIEW_MOUTH).value_or(0.f), 0.f, 1.f);
  const bool look = switched(choice, PREVIEW_LOOK);
  const bool before_look = looks(scene, e);
  if (Live2DPreviewLook *const kept =
          scene.registry().try_emplace_or_replace<Live2DPreviewLook>(e))
    kept->on = look;
  if (!look)
    runtime->animator.set_look(0.f, 0.f, false);
  const bool spoke = speak(speech, scene, e, *model, choice);
  const bool driven = look != before_look || model->blink != before_blink ||
                      model->breathe != before_breathe ||
                      runtime->animator.physics() != before_physics ||
                      model->mouth != before_mouth || spoke;
  if (const std::optional<nx::string_view> expression =
          choice.value(PREVIEW_EXPRESSION)) {
    if (expression->empty())
      runtime->animator.set_expression_weight(0.f, 0.f);
    else if (runtime->animator.set_expression(*expression))
      runtime->animator.set_expression_weight(1.f, 0.f);
  }

  Animator &animator = runtime->animator;
  nx::string group(animator.motion_group());
  i32 index = animator.motion_index();
  if (const std::optional<nx::string_view> chosen =
          choice.value(PREVIEW_MOTION)) {
    if (const std::optional<MotionRef> motion = motion_of(*chosen)) {
      group = nx::string(motion->group);
      index = motion->index;
    }
  }
  if (group.empty() && !runtime->asset.motions().empty()) {
    group = runtime->asset.motions()[0].group;
    index = runtime->asset.motions()[0].index;
  }
  csm::CubismModel *const shape = runtime->asset.model();
  // A choice that changes only settings keeps the motion's place.
  const bool held = shape != nullptr && hold_settings(*shape, animator, choice);
  const bool same = group == animator.motion_group() &&
                    index == animator.motion_index() &&
                    choice.loop == animator.motion_loop();
  if (!group.empty() && !((held || driven) && same))
    (void)animator.play(group.view(), index, choice.loop, 0.f);
}

nx::string point(nxe::scene::Scene &scene, const nxe::scene::Entity e,
                 const AssetPreviewChoice &choice,
                 const std::optional<float2> at) {
  Live2DRuntime *const runtime = shown(scene, e);
  const Live2DModel *const model = scene.registry().try_get<Live2DModel>(e);
  const nxe::scene::WorldTransform2D *const node =
      scene.registry().try_get<nxe::scene::WorldTransform2D>(e);
  if (runtime == nullptr || model == nullptr || node == nullptr)
    return {};
  const bool look = switched(choice, PREVIEW_LOOK);
  if (!at.has_value()) {
    if (look)
      runtime->animator.set_look(0.f, 0.f, false);
    return {};
  }
  if (look) {
    float2 lo;
    float2 hi;
    canvas_extent(*model, runtime->asset, lo, hi);
    const float2 half = (hi - lo) * 0.5f;
    if (half.x > 0.f && half.y > 0.f) {
      const float2 toward = (*at - (lo + hi) * 0.5f) / half;
      runtime->animator.set_look(nx::clamp(toward.x, -1.f, 1.f),
                                 nx::clamp(toward.y, -1.f, 1.f), false);
    }
  }
  const std::optional<float2> local = model_point(*model, *node, *at);
  if (!local.has_value())
    return {};
  nx::string out;
  for (const nx::string_view name : hit_areas_at(runtime->asset, *local)) {
    if (!out.empty())
      out += ", ";
    out += name;
  }
  return out;
}

void draw_flat(nxe::scene::Scene &scene, const nxe::scene::Entity e,
               const AssetPreviewChoice &choice, f32,
               nxe::r2d::DebugLines &lines) {
  Live2DRuntime *const runtime = shown(scene, e);
  const Live2DModel *const model = scene.registry().try_get<Live2DModel>(e);
  const nxe::scene::WorldTransform2D *const node =
      scene.registry().try_get<nxe::scene::WorldTransform2D>(e);
  if (runtime == nullptr || model == nullptr || node == nullptr ||
      !choice.draws(PREVIEW_HIT_AREAS))
    return;
  const float3x3 placed = model_placement(*model, *node);
  const auto world = [&placed](const float2 local) {
    return nx::math::mul(placed, float3(local, 1.f)).xy();
  };
  for (const HitArea &area : runtime->asset.hit_areas()) {
    const std::optional<ModelRect> rect =
        drawable_rect(runtime->asset, area.index);
    if (!rect.has_value())
      continue;
    const std::array corners{
        world(rect->low), world(float2(rect->high.x, rect->low.y)),
        world(rect->high), world(float2(rect->low.x, rect->high.y))};
    lines.polyline(corners, HIT_AREA_RGBA, true);
  }
}

} // namespace

usize speak_previews(nxe::scene::registry_t &registry,
                     const PreviewSpeech &speech) {
  usize spoken = 0;
  registry.view<Live2DPreviewVoice, Live2DModel>().each(
      [&](const nxe::scene::Entity, Live2DPreviewVoice &voice,
          Live2DModel &model) {
        if (voice.event.empty() || model.voice != 0)
          return;
        model.voice = speech.play ? speech.play(voice.event.view()) : 0u;
        if (model.voice == 0)
          voice.event.clear();
        else
          ++spoken;
      });
  return spoken;
}

nxe::AssetPreviewKind asset_preview_kind(const PreviewSpeech &speech) {
  nxe::AssetPreviewKind kind;
  kind.suffixes.push_back(nx::string(".model3.json"));
  kind.spawn = nxe::AssetPreviewKind::Spawn(
      [](nxe::scene::Scene &scene, const nx::string_view path) {
        const nxe::scene::Entity e = scene.create_node("live2d preview");
        scene.registry().emplace<Live2DModel>(
            e, Live2DModel{.model = nx::string(path)});
        return e;
      });
  kind.describe = nxe::AssetPreviewKind::Describe(
      [&speech](nxe::scene::Scene &scene, const nxe::scene::Entity e,
                AssetPreviewState &out) {
        describe(scene, e, out);
        describe_voice(speech, scene, e, out);
      });
  kind.apply = nxe::AssetPreviewKind::Apply(
      [&speech](nxe::scene::Scene &scene, const nxe::scene::Entity e,
                const AssetPreviewChoice &choice) {
        apply(speech, scene, e, choice);
      });
  kind.despawn = nxe::AssetPreviewKind::Despawn(
      [&speech](nxe::scene::Scene &scene, const nxe::scene::Entity e) {
        Live2DModel *const model = scene.registry().try_get<Live2DModel>(e);
        if (model != nullptr && model->voice != 0 && speech.stop)
          speech.stop(model->voice);
        if (model != nullptr)
          model->voice = 0;
      });
  kind.draw_flat = nxe::AssetPreviewKind::DrawFlat(draw_flat);
  kind.point = nxe::AssetPreviewKind::Point(point);
  return kind;
}

} // namespace nxm::live2d
#endif
