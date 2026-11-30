#include "live2d/live2d_asset_preview.h"

#if NX_WITH_EDITOR
#include "core/foundation/math/names.h"
#include "core/foundation/strings/format.h"

#include "live2d/live2d_component.h"

#include <Motion/ACubismMotion.hpp>

#include <charconv>
#include <cmath>

namespace nxm::live2d {

namespace {

using nxe::AssetPreviewChoice;
using nxe::AssetPreviewControl;
using nxe::AssetPreviewList;
using nxe::AssetPreviewState;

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
  if (!group.empty())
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
