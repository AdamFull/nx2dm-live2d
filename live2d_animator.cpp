#include "live2d/live2d_animator.h"

#include "core/foundation/diagnostics/log.h"

#include <CubismDefaultParameterId.hpp>
#include <Effect/CubismBreath.hpp>
#include <Effect/CubismEyeBlink.hpp>
#include <Id/CubismIdManager.hpp>
#include <Model/CubismUserModel.hpp>
#include <Motion/CubismExpressionMotionManager.hpp>
#include <Motion/CubismMotion.hpp>
#include <Motion/CubismMotionManager.hpp>
#include <Physics/CubismPhysics.hpp>

#include <algorithm>
#include <cmath>

namespace nxm::live2d {
namespace {

namespace csm = Live2D::Cubism::Framework;

class Exposed final : public csm::CubismUserModel {
public:
  using csm::CubismUserModel::_breath;
  using csm::CubismUserModel::_expressionManager;
  using csm::CubismUserModel::_eyeBlink;
  using csm::CubismUserModel::_model;
  using csm::CubismUserModel::_motionManager;
  using csm::CubismUserModel::_physics;
  using csm::CubismUserModel::_pose;
};

[[nodiscard]] Exposed *reach(const ModelAsset *const asset) noexcept {
  if (asset == nullptr || !asset->valid())
    return nullptr;
  return static_cast<Exposed *>(asset->owner());
}

constexpr i32 MOTION_PRIORITY = 2;

[[nodiscard]] i32 parameter_index(csm::CubismModel &model,
                                  const nx::string_view id) {
  for (i32 i = 0; i < model.GetParameterCount(); ++i)
    if (nx::string_view(model.GetParameterId(nx::cast<csm::csmUint32>(i))
                            ->GetString()
                            .GetRawString()) == id)
      return i;
  return -1;
}

[[nodiscard]] i32 part_index(csm::CubismModel &model,
                             const nx::string_view id) {
  for (i32 i = 0; i < model.GetPartCount(); ++i)
    if (nx::string_view(model.GetPartId(nx::cast<csm::csmUint32>(i))
                            ->GetString()
                            .GetRawString()) == id)
      return i;
  return -1;
}
}

bool Animator::play(const nx::string_view group, const i32 index,
                    const bool loop, const f32 fade_seconds) {
  Exposed *const owner = reach(m_asset);
  if (owner == nullptr)
    return false;

  csm::ACubismMotion *const motion = m_asset->find_motion(group, index);
  if (motion == nullptr) {
    nx::logw("live2d: no motion '{}' at {}", group, index);
    return false;
  }
  motion->SetLoop(loop);
  if (fade_seconds >= 0.f) {
    motion->SetFadeInTime(fade_seconds);
    motion->SetFadeOutTime(fade_seconds);
  }
  owner->_motionManager->StartMotionPriority(motion, false, MOTION_PRIORITY);
  m_motion_group = nx::string(group);
  m_motion_index = index;
  m_motion_loop = loop;
  m_motion_start = m_elapsed;
  return true;
}

bool Animator::motion_duration(const nx::string_view group, const i32 index,
                               f32 &duration) const {
  if (reach(m_asset) == nullptr)
    return false;
  csm::ACubismMotion *const motion = m_asset->find_motion(group, index);
  if (motion == nullptr)
    return false;
  duration = motion->GetDuration();
  return duration >= 0.f;
}

bool Animator::set_expression(const nx::string_view name) {
  Exposed *const owner = reach(m_asset);
  if (owner == nullptr)
    return false;

  csm::ACubismMotion *const motion = m_asset->find_expression(name);
  if (motion == nullptr) {
    nx::logw("live2d: no expression '{}'", name);
    return false;
  }
  owner->_expressionManager->StartMotion(motion, false);
  m_expression = name;
  return true;
}

void Animator::set_expression_weight(const f32 weight,
                                     const f32 ease) noexcept {
  m_expression_target = nx::clamp(weight, 0.f, 1.f);
  m_expression_ease = nx::max(ease, 0.f);
  if (m_expression_ease == 0.f)
    m_expression_weight = m_expression_target;
}

void Animator::set_look(const f32 x, const f32 y, const bool eased) noexcept {
  m_look_target_x = nx::clamp(x, -1.f, 1.f);
  m_look_target_y = nx::clamp(y, -1.f, 1.f);
  if (!eased) {
    m_look_x = m_look_target_x;
    m_look_y = m_look_target_y;
  }
}

void Animator::set_lean(const f32 x, const f32 y) noexcept {
  m_lean_x = nx::clamp(x, -1.f, 1.f);
  m_lean_y = nx::clamp(y, -1.f, 1.f);
}

void Animator::update(const f32 dt) {
  Exposed *const owner = reach(m_asset);
  if (owner == nullptr)
    return;
  csm::CubismModel *const model = owner->_model;
  m_elapsed += dt;

  model->LoadParameters();
  owner->_motionManager->UpdateMotion(model, dt);
  model->SaveParameters();

  if (m_blinking && owner->_eyeBlink != nullptr)
    owner->_eyeBlink->UpdateParameters(model, dt);
  // After the blink, which sets the eyes outright: an expression that shuts
  // or widens them multiplies what the blink left.
  if (owner->_expressionManager != nullptr) {
    if (m_expression_weight != m_expression_target) {
      const f32 step = m_expression_ease > 0.f ? dt / m_expression_ease : 1.f;
      m_expression_weight =
          m_expression_weight < m_expression_target
              ? nx::min(m_expression_weight + step, m_expression_target)
              : nx::max(m_expression_weight - step, m_expression_target);
    }
    // At less than full weight the expression moves each parameter only
    // that far from where the motion and the blink left it.
    const bool partial = m_expression_weight < 1.f;
    const i32 count = model->GetParameterCount();
    if (partial) {
      m_unexpressed.resize(nx::cast<usize>(count));
      for (i32 i = 0; i < count; ++i)
        m_unexpressed[nx::cast<usize>(i)] = model->GetParameterValue(i);
    }
    owner->_expressionManager->UpdateMotion(model, dt);
    if (partial)
      for (i32 i = 0; i < count; ++i) {
        const f32 before = m_unexpressed[nx::cast<usize>(i)];
        model->SetParameterValue(i, before +
                                        (model->GetParameterValue(i) - before) *
                                            m_expression_weight);
      }
  }
  const f32 follow = 1.f - std::exp(-nx::max(dt, 0.f) / LOOK_SECONDS);
  m_look_x += (m_look_target_x - m_look_x) * follow;
  m_look_y += (m_look_target_y - m_look_y) * follow;
  if (m_look_x != 0.f || m_look_y != 0.f) {
    // The ranges the Cubism samples turn a model through when it follows a
    // drag.
    csm::CubismIdManager *const ids = csm::CubismFramework::GetIdManager();
    namespace id = csm::DefaultParameterId;
    model->AddParameterValue(ids->GetId(id::ParamAngleX), m_look_x * 30.f);
    model->AddParameterValue(ids->GetId(id::ParamAngleY), m_look_y * 30.f);
    model->AddParameterValue(ids->GetId(id::ParamAngleZ),
                             m_look_x * m_look_y * -30.f);
    model->AddParameterValue(ids->GetId(id::ParamBodyAngleX),
                             m_look_x * 10.f);
    model->AddParameterValue(ids->GetId(id::ParamEyeBallX), m_look_x);
    model->AddParameterValue(ids->GetId(id::ParamEyeBallY), m_look_y);
  }
  if (m_lean_x != 0.f || m_lean_y != 0.f) {
    csm::CubismIdManager *const ids = csm::CubismFramework::GetIdManager();
    namespace id = csm::DefaultParameterId;
    model->AddParameterValue(ids->GetId(id::ParamAngleX), m_lean_x * 15.f);
    model->AddParameterValue(ids->GetId(id::ParamAngleY), m_lean_y * 20.f);
    model->AddParameterValue(ids->GetId(id::ParamAngleZ), m_lean_x * 15.f);
    model->AddParameterValue(ids->GetId(id::ParamBodyAngleX), m_lean_x * 10.f);
    model->AddParameterValue(ids->GetId(id::ParamBodyAngleY), m_lean_y * 10.f);
    model->AddParameterValue(ids->GetId(id::ParamBodyAngleZ), m_lean_x * 10.f);
  }
  if (m_breathing && owner->_breath != nullptr)
    owner->_breath->UpdateParameters(model, dt);

  if (m_physics && owner->_physics != nullptr)
    owner->_physics->Evaluate(model, dt);

  for (const nx::string &id : m_asset->lip_sync())
    model->SetParameterValue(
        csm::CubismFramework::GetIdManager()->GetId(id.c_str()), m_mouth, 0.8f);
  for (const Holding &held : m_held_parameters)
    model->SetParameterValue(held.index, held.held.value);

  if (owner->_pose != nullptr)
    owner->_pose->UpdateParameters(model, dt);
  for (const Holding &held : m_held_parts)
    model->SetPartOpacity(held.index, held.held.value);

  model->Update();
}

bool Animator::set_parameter(const nx::string_view id, const f32 value) {
  Exposed *const owner = reach(m_asset);
  if (owner == nullptr)
    return false;
  const nx::string owned(id);
  owner->_model->SetParameterValue(
      csm::CubismFramework::GetIdManager()->GetId(owned.c_str()), value);
  return true;
}

f32 Animator::parameter(const nx::string_view id) const {
  const Exposed *const owner = reach(m_asset);
  if (owner == nullptr)
    return 0.f;
  const nx::string owned(id);
  return const_cast<Exposed *>(owner)->_model->GetParameterValue(
      csm::CubismFramework::GetIdManager()->GetId(owned.c_str()));
}

void Animator::hold(const std::span<const Held> parameters,
                    const std::span<const Held> parts) {
  Exposed *const owner = reach(m_asset);
  if (owner == nullptr) {
    m_held_parameters.clear();
    m_held_parts.clear();
    return;
  }
  csm::CubismModel *const model = owner->_model;
  const auto held_part = [&](const nx::string_view id) -> const Holding * {
    for (const Holding &was : m_held_parts)
      if (was.held.id == id)
        return &was;
    return nullptr;
  };
  for (const Holding &was : m_held_parts)
    if (std::none_of(parts.begin(), parts.end(),
                     [&](const Held &part) { return part.id == was.held.id; }))
      model->SetPartOpacity(was.index, was.before);

  nx::vector<Holding> now_parts;
  for (const Held &part : parts) {
    const i32 index = part_index(*model, part.id);
    if (index < 0)
      continue;
    const Holding *const was = held_part(part.id);
    now_parts.push_back({.held = {part.id, nx::clamp(part.value, 0.f, 1.f)},
                         .index = index,
                         .before = was != nullptr
                                       ? was->before
                                       : model->GetPartOpacity(index)});
  }
  m_held_parts = std::move(now_parts);

  m_held_parameters.clear();
  for (const Held &parameter : parameters) {
    const i32 index = parameter_index(*model, parameter.id);
    if (index < 0)
      continue;
    const auto at = nx::cast<csm::csmUint32>(index);
    m_held_parameters.push_back(
        {.held = {parameter.id, nx::clamp(parameter.value,
                                          model->GetParameterMinimumValue(at),
                                          model->GetParameterMaximumValue(at))},
         .index = index});
  }
}

nx::vector<Animator::Held> Animator::held_parameters() const {
  nx::vector<Held> out;
  for (const Holding &held : m_held_parameters)
    out.push_back(held.held);
  return out;
}

nx::vector<Animator::Held> Animator::held_parts() const {
  nx::vector<Held> out;
  for (const Holding &held : m_held_parts)
    out.push_back(held.held);
  return out;
}

void Animator::refresh() {
  Exposed *const owner = reach(m_asset);
  if (owner != nullptr)
    owner->_model->Update();
}

bool Animator::motion_finished() const noexcept {
  const Exposed *const owner = reach(m_asset);
  if (owner == nullptr)
    return true;
  return const_cast<Exposed *>(owner)->_motionManager->IsFinished();
}

void read_vertices(const ModelAsset &asset, nx::vector<f32> &out) {
  out.clear();
  const csm::CubismModel *const model = asset.model();
  if (model == nullptr)
    return;
  auto *const m = const_cast<csm::CubismModel *>(model);

  for (i32 d = 0; d < m->GetDrawableCount(); ++d) {
    if (!m->GetDrawableDynamicFlagIsVisible(d))
      continue;
    const i32 count = m->GetDrawableVertexCount(d);
    const f32 *const xy = m->GetDrawableVertices(d);
    if (count <= 0 || xy == nullptr)
      continue;
    out.insert(out.end(), xy, xy + nx::cast<usize>(count) * 2u);
  }
}

void read_parameters(const ModelAsset &asset, nx::vector<f32> &out) {
  out.clear();
  const csm::CubismModel *const model = asset.model();
  if (model == nullptr)
    return;
  auto *const m = const_cast<csm::CubismModel *>(model);
  out.reserve(nx::cast<usize>(m->GetParameterCount()));
  for (i32 i = 0; i < m->GetParameterCount(); ++i)
    out.push_back(m->GetParameterValue(i));
}

f32 uv_agreement(const ModelAsset &asset) noexcept {
  const csm::CubismModel *const model = asset.model();
  if (model == nullptr)
    return 0.f;
  auto *const m = const_cast<csm::CubismModel *>(model);

  f64 weighted = 0.0;
  f64 total = 0.0;
  for (i32 d = 0; d < m->GetDrawableCount(); ++d) {
    const i32 count = m->GetDrawableVertexCount(d);
    const Live2D::Cubism::Core::csmVector2 *const points =
        m->GetDrawableVertexPositions(d);
    const Live2D::Cubism::Core::csmVector2 *const uvs =
        m->GetDrawableVertexUvs(d);
    if (count < 3 || points == nullptr || uvs == nullptr)
      continue;

    f64 mean_y = 0.0;
    f64 mean_v = 0.0;
    for (i32 i = 0; i < count; ++i) {
      mean_y += points[i].Y;
      mean_v += uvs[i].Y;
    }
    mean_y /= count;
    mean_v /= count;

    f64 covariance = 0.0;
    f64 var_y = 0.0;
    f64 var_v = 0.0;
    for (i32 i = 0; i < count; ++i) {
      const f64 dy = points[i].Y - mean_y;
      const f64 dv = uvs[i].Y - mean_v;
      covariance += dy * dv;
      var_y += dy * dy;
      var_v += dv * dv;
    }
    if (var_y <= 0.0 || var_v <= 0.0)
      continue;

    weighted += (covariance / std::sqrt(var_y * var_v)) * count;
    total += count;
  }
  return total > 0.0 ? nx::cast<f32>(weighted / total) : 0.f;
}

Bounds visible_bounds(const ModelAsset &asset) noexcept {
  const csm::CubismModel *const model = asset.model();
  if (model == nullptr)
    return {};
  auto *const m = const_cast<csm::CubismModel *>(model);

  bool any = false;
  Bounds bounds;
  for (i32 d = 0; d < m->GetDrawableCount(); ++d) {
    if (!m->GetDrawableDynamicFlagIsVisible(d))
      continue;
    const i32 count = m->GetDrawableVertexCount(d);
    const Live2D::Cubism::Core::csmVector2 *const points =
        m->GetDrawableVertexPositions(d);
    if (count <= 0 || points == nullptr)
      continue;

    for (i32 v = 0; v < count; ++v) {
      const f32 x = points[v].X;
      const f32 y = points[v].Y;
      if (!any) {
        bounds = {x, y, x, y};
        any = true;
        continue;
      }
      bounds.min_x = nx::min(bounds.min_x, x);
      bounds.min_y = nx::min(bounds.min_y, y);
      bounds.max_x = nx::max(bounds.max_x, x);
      bounds.max_y = nx::max(bounds.max_y, y);
    }
  }
  return bounds;
}

}
