#include "live2d/live2d_asset_preview.h"

#if NX_WITH_EDITOR
#include "core/foundation/math/names.h"
#include "core/foundation/strings/format.h"

#include "live2d/live2d_component.h"

#include <Model/CubismModel.hpp>
#include <Motion/ACubismMotion.hpp>

#include <algorithm>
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
  if (csm::CubismModel *const shape = asset.model())
    describe_settings(*shape, out);

  const CanvasInfo canvas = asset.canvas();
  out.lo =
      float2(-canvas.origin_x_units(), -canvas.origin_y_units()) * model->scale;
  out.hi = float2(canvas.width_units() - canvas.origin_x_units(),
                  canvas.height_units() - canvas.origin_y_units()) *
           model->scale;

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

void apply(nxe::scene::Scene &scene, const nxe::scene::Entity e,
           const AssetPreviewChoice &choice) {
  Live2DRuntime *const runtime = shown(scene, e);
  Live2DModel *const model = scene.registry().try_get<Live2DModel>(e);
  if (runtime == nullptr || model == nullptr)
    return;
  model->time_scale = choice.speed;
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
  // A choice that changes only what is held keeps the motion's place.
  const bool held = shape != nullptr && hold_settings(*shape, animator, choice);
  const bool same = group == animator.motion_group() &&
                    index == animator.motion_index() &&
                    choice.loop == animator.motion_loop();
  if (!group.empty() && !(held && same))
    (void)animator.play(group.view(), index, choice.loop, 0.f);
}

} // namespace

nxe::AssetPreviewKind asset_preview_kind() {
  nxe::AssetPreviewKind kind;
  kind.suffixes.push_back(nx::string(".model3.json"));
  kind.spawn = nxe::AssetPreviewKind::Spawn(
      [](nxe::scene::Scene &scene, const nx::string_view path) {
        const nxe::scene::Entity e = scene.create_node("live2d preview");
        scene.registry().emplace<Live2DModel>(
            e, Live2DModel{.model = nx::string(path)});
        return e;
      });
  kind.describe = nxe::AssetPreviewKind::Describe(describe);
  kind.apply = nxe::AssetPreviewKind::Apply(apply);
  return kind;
}

} // namespace nxm::live2d
#endif
