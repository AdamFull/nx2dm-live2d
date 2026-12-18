#include "live2d/live2d_system.h"

#include "core/foundation/diagnostics/log.h"
#include "core/foundation/diagnostics/profiler.h"
#include "core/foundation/strings/format.h"
#include "core/foundation/vfs/vfs.h"
#include "rendering/render2d/material_system.h"
#include "scene/animation/animation_graph.h"
#include "scene/asset/assets.h"

#include "core/foundation/math/names.h"

#include <cmath>
#include <limits>
#include <optional>

namespace nxm::live2d {
namespace {

namespace scene = nxe::scene;

constexpr f32 LOAD_RETRY_BASE_SECONDS = 1.f;
constexpr f32 LOAD_RETRY_MAX_SECONDS = 30.f;
constexpr u32 MIN_MASK_RESOLUTION = 64;
constexpr u64 MASK_TEXEL_BYTES = 4;

[[nodiscard]] u64
source_stamp(const std::span<const nx::string> dependencies) noexcept {
  return nx::vfs::files_generation(dependencies);
}

struct MotionRef {
  nx::string_view group;
  i32 index = 0;
};

/// A graph slot names a motion group and may select an entry as `Group#2`.
/// Without a suffix the component's motion_index remains the project default.
[[nodiscard]] MotionRef motion_ref(const nx::string_view slot,
                                   const i32 fallback) noexcept {
  const usize hash = slot.find_last_of('#');
  if (hash == nx::string_view::npos || hash == 0 || hash + 1 >= slot.size())
    return {slot, fallback};
  i64 index = 0;
  for (usize i = hash + 1; i < slot.size(); ++i) {
    const char digit = slot[i];
    if (digit < '0' || digit > '9')
      return {slot, fallback};
    index = index * 10 + (digit - '0');
    if (index > std::numeric_limits<i32>::max())
      return {slot, fallback};
  }
  return {slot.substr(0, hash), nx::cast<i32>(index)};
}

} // namespace

void Live2DSystem::register_components(scene::registry_t &registry) {
  registry.register_component<Live2DModel>({.name = "Live2DModel"});
  registry.register_component<Live2DRuntime>({.name = "Live2DRuntime"});
  registry.register_component<Live2DPreviewLook>({.name = "Live2DPreviewLook"});
  registry.register_component<Live2DPreviewVoice>(
      {.name = "Live2DPreviewVoice"});
}

u32 Live2DSystem::mask_resolution(const u32 requested) const noexcept {
  return nx::clamp(requested, MIN_MASK_RESOLUTION, m_mask_resolution_limit);
}

void Live2DSystem::set_mask_limits(const u32 max_resolution, const u64 bytes,
                                   const u32 atlas_count) noexcept {
  m_mask_resolution_limit =
      nx::clamp(max_resolution, MIN_MASK_RESOLUTION, 16384u);
  m_mask_atlas_limit = nx::clamp(atlas_count, 1u, MAX_MASK_ATLASES);
  constexpr u64 smallest =
      u64{MIN_MASK_RESOLUTION} * MIN_MASK_RESOLUTION * MASK_TEXEL_BYTES;
  m_mask_budget = nx::max(bytes, smallest);
  m_budget_warned = false;
}

namespace {

class ContextReader final : public ModelReader {
public:
  explicit ContextReader(nx::vfs::AsyncIoContext &context) noexcept
      : m_context(context) {}

  [[nodiscard]] nx::vfs::FileInfo stat(const nx::string_view path) override {
    return m_context.stat(path);
  }
  [[nodiscard]] std::optional<nx::blob<u8>> read(const nx::string_view path,
                                                 const u64 max_bytes) override {
    auto bytes = m_context.read(path, max_bytes);
    if (!bytes)
      return std::nullopt;
    return std::move(bytes.value());
  }

private:
  nx::vfs::AsyncIoContext &m_context;
};

[[nodiscard]] bool in_flight(const nx::vfs::AssetPipelineStage stage) noexcept {
  using Stage = nx::vfs::AssetPipelineStage;
  return stage == Stage::Queued || stage == Stage::Acquiring ||
         stage == Stage::WaitingToPrepare || stage == Stage::Preparing;
}

} // namespace

void Live2DSystem::bind_loads(nx::vfs::AsyncIoService &io,
                              nx::thread_pool &workers) {
  m_loads.bind(io, workers);
  m_async = true;
}

void Live2DSystem::shutdown_loads() noexcept {
  for (const PendingLoad &pending : m_pending)
    (void)m_loads.release(pending.handle);
  m_pending.clear();
  m_loads.shutdown();
  m_async = false;
}

bool Live2DSystem::pending(const scene::registry_t &registry,
                           const scene::Entity entity) const noexcept {
  for (const PendingLoad &load : m_pending)
    if (load.registry == &registry && load.entity == entity)
      return true;
  return false;
}

void Live2DSystem::start_load(const scene::registry_t &registry,
                              const scene::Entity entity,
                              const Live2DModel &model,
                              const std::optional<u64> reload) {
  // Entities of different scenes share numbers, so the scene is in the key.
  const nx::string key =
      nx::format("{}#{}#{}", model.model,
                 reinterpret_cast<uintptr_t>(&registry), entity.raw());
  const nx::vfs::AssetLoadHandle handle = m_loads.request(
      {.key = key.view(), .generation = ++m_load_generation},
      ModelLoadPipeline::AcquireFn(
          [path = model.model](nx::vfs::AsyncIoContext &context,
                               const nx::string_view,
                               const nx::cancellation_token &cancellation) {
            cancellation.throw_if_requested();
            GatheredModel gathered;
            ContextReader reader(context);
            gathered.ok = gather_model(path.view(), reader, gathered.source,
                                       gathered.error);
            return gathered;
          }),
      ModelLoadPipeline::PrepareFn(
          [mocs = &m_mocs](GatheredModel &&gathered, const nx::string_view,
                           const nx::cancellation_token &cancellation) {
            cancellation.throw_if_requested();
            PreparedModel prepared;
            if (!gathered.ok) {
              prepared.error = std::move(gathered.error);
              return prepared;
            }
            prepared.ok = build_model(gathered.source, prepared.asset,
                                      prepared.error, mocs);
            return prepared;
          }));
  if (handle.valid())
    m_pending.push_back({&registry, entity, model.model, handle, reload});
}

void Live2DSystem::forget(const scene::registry_t &registry) {
  for (usize i = 0; i < m_pending.size();)
    if (m_pending[i].registry == &registry) {
      (void)m_loads.release(m_pending[i].handle);
      m_pending[i] = std::move(m_pending.back());
      m_pending.pop_back();
    } else {
      ++i;
    }
}

usize Live2DSystem::take_loads(scene::registry_t &registry) {
  m_loads.pump();
  usize taken = 0;
  for (usize i = 0; i < m_pending.size();) {
    PendingLoad &pending = m_pending[i];
    if (pending.registry != &registry) {
      ++i;
      continue;
    }
    const bool alive = registry.alive(pending.entity);
    const Live2DModel *const model =
        alive ? registry.try_get<Live2DModel>(pending.entity) : nullptr;
    Live2DRuntime *const runtime =
        alive ? registry.try_get<Live2DRuntime>(pending.entity) : nullptr;
    // A model asked for something else meanwhile, or went away: the result is
    // dropped and the pipeline cancels what is left of it.
    const bool wanted =
        model != nullptr && runtime != nullptr &&
        model->model == pending.path && runtime->requested == pending.path &&
        (!pending.reload.has_value() || runtime->loaded == pending.path);
    const nx::vfs::AssetPipelineStage stage = m_loads.stage(pending.handle);
    if (wanted && in_flight(stage)) {
      ++i;
      continue;
    }

    if (wanted) {
      nx::string why;
      bool published = false;
      if (stage == nx::vfs::AssetPipelineStage::ReadyToPublish)
        (void)m_loads.publish(
            pending.handle,
            [&](PreparedModel &&prepared, const nx::string_view, const u64) {
              if (!prepared.ok) {
                why = std::move(prepared.error);
                return false;
              }
              (void)resolve_textures(prepared.asset, m_resolve);
              if (pending.reload.has_value()) {
                adopt_reload(*model, *runtime, std::move(prepared.asset),
                             *pending.reload);
              } else {
                runtime->asset = std::move(prepared.asset);
                finish_load(*model, *runtime);
              }
              published = true;
              return true;
            });
      if (why.empty() && !published)
        why = nx::format("{}: the load did not finish", pending.path);
      if (published)
        ++taken;
      else if (pending.reload.has_value())
        refuse_reload(*model, *runtime, std::move(why));
      else
        fail_load(*runtime, why);
    }
    (void)m_loads.release(pending.handle);
    m_pending[i] = std::move(m_pending.back());
    m_pending.pop_back();
  }
  return taken;
}

void Live2DSystem::fail_load(Live2DRuntime &runtime, const nx::string &error) {
  nx::loge("live2d: {}", error);
  runtime.loaded.clear();
  runtime.error = error;
  const u32 exponent = nx::min(runtime.load_failures, 5u);
  runtime.retry_in =
      nx::min(LOAD_RETRY_BASE_SECONDS * nx::cast<f32>(u32{1} << exponent),
              LOAD_RETRY_MAX_SECONDS);
  runtime.load_failures = nx::min(runtime.load_failures + 1u, 32u);
}

void Live2DSystem::finish_load(const Live2DModel &model,
                               Live2DRuntime &runtime) {
  runtime.loaded = model.model;
  runtime.error.clear();
  runtime.retry_in = 0.f;
  runtime.load_failures = 0;
  runtime.animator.bind(&runtime.asset);
  if (!model.motion.empty() || model.motion_index != 0)
    (void)runtime.animator.play(model.motion.view(), model.motion_index,
                                model.motion_loop);
  runtime.animator.update(0.f);
  (void)runtime.masks.build(runtime.asset,
                            mask_resolution(model.mask_resolution), 1);
  runtime.masks.update(runtime.asset);
  runtime.source_stamp = source_stamp(runtime.asset.dependencies());
}

usize Live2DSystem::load_pending(scene::registry_t &registry, const f32 dt) {
  usize loaded = m_async ? take_loads(registry) : 0u;
  nx::vector<scene::Entity> wanted;
  const f32 elapsed = std::isfinite(dt) ? nx::max(dt, 0.f) : 0.f;

  registry.view<Live2DModel>().each(
      [&](const scene::Entity e, const Live2DModel &model) {
        if (model.model.empty()) {
          (void)registry.remove<Live2DRuntime>(e);
          return;
        }
        if (pending(registry, e))
          return;
        Live2DRuntime *const runtime = registry.try_get<Live2DRuntime>(e);
        if (runtime == nullptr || runtime->requested != model.model) {
          wanted.push_back(e);
          return;
        }
        if (runtime->ready() && runtime->loaded == model.model)
          return;
        runtime->retry_in = nx::max(runtime->retry_in - elapsed, 0.f);
        if (runtime->retry_in == 0.f)
          wanted.push_back(e);
      });

  for (const scene::Entity e : wanted) {
    const Live2DModel &model = registry.get<Live2DModel>(e);
    Live2DRuntime *runtime = registry.try_get<Live2DRuntime>(e);
    if (runtime == nullptr || runtime->requested != model.model)
      runtime =
          registry.try_emplace_or_replace<Live2DRuntime>(e, Live2DRuntime{});
    runtime->requested = model.model;
    runtime->animator.bind(nullptr);
    runtime->masks.clear();
    runtime->asset = ModelAsset{};

    if (m_async) {
      start_load(registry, e, model);
      continue;
    }
    nx::string error;
    if (!load_model(model.model.view(), m_resolve, runtime->asset, error,
                    &m_mocs)) {
      fail_load(*runtime, error);
      continue;
    }
    finish_load(model, *runtime);
    ++loaded;
  }
  // After the loads, so a model replacing one of the same file this frame
  // takes its moc rather than reviving it again.
  (void)m_mocs.prune();
  return loaded;
}

usize Live2DSystem::refresh_textures(scene::registry_t &registry) {
  usize changed = 0;
  registry.view<Live2DRuntime>().each(
      [&](const scene::Entity, Live2DRuntime &runtime) {
        if (runtime.ready())
          changed += resolve_textures(runtime.asset, m_resolve) != 0 ? 1u : 0u;
      });
  return changed;
}

usize Live2DSystem::textures_in_use(scene::registry_t &registry,
                                    nx::vector<nx::string_view> &out) const {
  usize models = 0;
  registry.view<Live2DRuntime>().each(
      [&](const scene::Entity, const Live2DRuntime &runtime) {
        ++models;
        for (const nx::string &path : runtime.asset.texture_paths())
          out.push_back(path.view());
      });
  return models;
}

usize Live2DSystem::reload_changed(scene::registry_t &registry) {
  usize reloaded = 0;
  registry.view<const Live2DModel, Live2DRuntime>().each(
      [&](const scene::Entity e, const Live2DModel &model,
          Live2DRuntime &runtime) {
        if (!runtime.ready() || runtime.loaded != model.model ||
            pending(registry, e))
          return;
        const u64 changed = source_stamp(runtime.asset.dependencies());
        if (changed == runtime.source_stamp)
          return;
        // Observe this failed generation once. A subsequent editor save has a
        // different stamp and retries; the current runtime remains untouched.
        runtime.source_stamp = changed;
        if (m_async) {
          start_load(registry, e, model, changed);
          ++reloaded;
          return;
        }
        ModelAsset fresh;
        nx::string error;
        if (!load_model(model.model.view(), m_resolve, fresh, error, &m_mocs)) {
          refuse_reload(model, runtime, std::move(error));
          return;
        }
        adopt_reload(model, runtime, std::move(fresh), changed);
        ++reloaded;
      });
  return reloaded;
}

void Live2DSystem::refuse_reload(const Live2DModel &model,
                                 Live2DRuntime &runtime, nx::string &&error) {
  nx::logw("live2d: '{}' changed but its last valid generation remains: {}",
           model.model, error);
  runtime.error = std::move(error);
}

void Live2DSystem::adopt_reload(const Live2DModel &model,
                                Live2DRuntime &runtime, ModelAsset &&asset,
                                const u64 stamp) {
  const Animator &old = runtime.animator;
  Live2DRuntime fresh;
  fresh.asset = std::move(asset);
  fresh.requested = model.model;
  fresh.loaded = model.model;
  fresh.animator.bind(&fresh.asset);
  fresh.animator.set_blinking(old.blinking());
  fresh.animator.set_breathing(old.breathing());
  fresh.animator.set_physics(old.physics());
  fresh.animator.set_mouth(old.mouth());
  fresh.animator.set_look(old.look_x(), old.look_y(), false);
  if (!old.motion_group().empty())
    (void)fresh.animator.play(old.motion_group(), old.motion_index(),
                              old.motion_loop(), 0.f);
  if (!old.expression().empty())
    (void)fresh.animator.set_expression(old.expression());
  fresh.animator.set_expression_weight(old.expression_weight(), 0.f);
  fresh.animator.hold(old.held_parameters(), old.held_parts());
  fresh.animator.update(old.elapsed());
  (void)fresh.masks.build(fresh.asset, mask_resolution(model.mask_resolution),
                          1);
  fresh.masks.update(fresh.asset);
  fresh.source_stamp = stamp;
  runtime = std::move(fresh);
  nx::logd("live2d: reloaded '{}'", model.model);
}

usize Live2DSystem::drive_lip_sync(scene::registry_t &registry,
                                   const VoiceLevel &level) {
  usize speaking = 0;
  registry.view<Live2DModel>().each(
      [&](const scene::Entity, Live2DModel &model) {
        if (model.voice == 0 || !level)
          return;
        const f32 amplitude = level(model.voice);
        if (amplitude < 0.f) {
          model.voice = 0;
          model.mouth = 0.f;
          return;
        }
        model.mouth = nx::clamp(amplitude * model.lip_sync_gain, 0.f, 1.f);
        ++speaking;
      });
  return speaking;
}

void Live2DSystem::step(const UpdateWork &work,
                        const scene::AssetRegistry &assets,
                        const f32 dt) const {
  NX_PROFILE_ZONE("live2d::step");
  const Live2DModel &model = *work.model;
  Live2DRuntime &runtime = *work.runtime;
  f32 animation_speed = 1.f;
  if (scene::AnimationGraphComponent *const controller = work.controller;
      controller != nullptr && !controller->clip_set.valid()) {
    const scene::AnimationGraph *const graph = assets.graph(controller->graph);
    if (graph != nullptr) {
      const auto duration = [&](const u32 slot, const u16, f32 &seconds) {
        const MotionRef motion =
            motion_ref(graph->clip_slot_name(slot), model.motion_index);
        return runtime.animator.motion_duration(motion.group, motion.index,
                                                seconds);
      };
      scene::GraphTick tick;
      if (scene::update_animation_state_machine(*controller, *graph, duration,
                                                dt * model.time_scale, tick)) {
        const scene::AnimationState *const state =
            graph->state(controller->state);
        if (state != nullptr) {
          animation_speed = state->speed * controller->speed;
          if (tick.entered != scene::INVALID_STATE) {
            const MotionRef motion = motion_ref(
                graph->clip_slot_name(state->clip_slot), model.motion_index);
            (void)runtime.animator.play(
                motion.group, motion.index,
                state->mode == scene::PlayMode::Loop,
                controller->blending() ? controller->blend_duration : 0.f);
          }
        }
        if (!controller->playing)
          animation_speed = 0.f;
      }
    }
  }
  runtime.animator.set_blinking(model.blink);
  runtime.animator.set_breathing(model.breathe);
  runtime.animator.set_mouth(model.mouth);
  runtime.animator.update(dt * model.time_scale * animation_speed);
  {
    NX_PROFILE_ZONE("live2d::masks");
    runtime.masks.update(runtime.asset);
  }
}

usize Live2DSystem::update(scene::registry_t &registry,
                           const scene::AssetRegistry &assets, const f32 dt) {
  m_updates.clear();
  registry.view<Live2DModel, Live2DRuntime>().each([&](const scene::Entity e,
                                                       const Live2DModel &model,
                                                       Live2DRuntime &runtime) {
    if (!runtime.ready() || runtime.loaded != model.model)
      return;
    m_updates.push_back({&model, &runtime,
                         registry.try_get<scene::AnimationGraphComponent>(e)});
  });

  // Cubism ids are registered when a model loads, so a step's lookups share
  // the id table's lock.
  const auto one = [&](const usize i) { step(m_updates[i], assets, dt); };
  if (m_threads != nullptr && m_threads->worker_count() > 0 &&
      m_updates.size() > 1)
    m_threads->parallel_for(0, m_updates.size(), 1, one);
  else
    for (usize i = 0; i < m_updates.size(); ++i)
      one(i);
  return m_updates.size();
}

usize Live2DSystem::update(scene::registry_t &registry, const f32 dt) {
  static const scene::AssetRegistry no_graph_assets;
  return update(registry, no_graph_assets, dt);
}

u32 mask_texels(const MaskLayout &masks, const CanvasInfo &canvas,
                const float3x3 &world, const float2 pixels_per_unit) noexcept {
  const u32 layout = masks.atlas_size();
  if (pixels_per_unit.x <= 0.f || pixels_per_unit.y <= 0.f)
    return layout;
  const f32 across = canvas.width_units() *
                     nx::math::length(world.columns[0].xy()) *
                     pixels_per_unit.x;
  const f32 down = canvas.height_units() *
                   nx::math::length(world.columns[1].xy()) * pixels_per_unit.y;
  const f32 extent = std::ceil(nx::max(across, down));
  if (!(extent < nx::cast<f32>(layout)))
    return layout;
  const u32 wanted = nx::next_pow2(nx::max(nx::cast<u32>(extent), 1u));
  return nx::clamp(wanted, nx::min(MIN_MASK_RESOLUTION, layout), layout);
}

void Live2DSystem::pick(const scene::registry_t &registry,
                        const float2 world_point, const PickFn found) const {
  registry
      .view<const Live2DModel, const Live2DRuntime,
            const scene::WorldTransform2D>()
      .each([&](const scene::Entity e, const Live2DModel &model,
                const Live2DRuntime &runtime,
                const scene::WorldTransform2D &node) {
        if (!model.visible || !runtime.ready())
          return;
        const std::optional<float2> local =
            model_point(model, node, world_point);
        if (local && drawable_covers(runtime.asset, *local))
          found(e, model.layer);
      });
}

void Live2DSystem::pick_within(const scene::registry_t &registry,
                               const float2 lo, const float2 hi,
                               const PickFn found) const {
  registry
      .view<const Live2DModel, const Live2DRuntime,
            const scene::WorldTransform2D>()
      .each([&](const scene::Entity e, const Live2DModel &model,
                const Live2DRuntime &runtime,
                const scene::WorldTransform2D &node) {
        if (!model.visible || !runtime.ready())
          return;
        const Bounds bounds = visible_bounds(runtime.asset);
        if (!bounds.valid())
          return;
        const float3x3 placed = model_placement(model, node);
        float2 min{std::numeric_limits<f32>::max()};
        float2 max{std::numeric_limits<f32>::lowest()};
        for (const float2 corner : {float2{bounds.min_x, bounds.min_y},
                                    float2{bounds.max_x, bounds.min_y},
                                    float2{bounds.max_x, bounds.max_y},
                                    float2{bounds.min_x, bounds.max_y}}) {
          const float2 world = nx::math::mul(placed, float3(corner, 1.f)).xy();
          min = nx::math::min(min, world);
          max = nx::math::max(max, world);
        }
        if (min.x <= hi.x && max.x >= lo.x && min.y <= hi.y && max.y >= lo.y)
          found(e, model.layer);
      });
}

usize Live2DSystem::emit(scene::registry_t &registry, Frame &out,
                         const SceneView &view) {
  u64 mask_bytes = 0;
  for (const u32 size : out.atlas_sizes)
    mask_bytes += nx::cast<u64>(size) * size * MASK_TEXEL_BYTES;
  usize over_budget = 0;

  m_emit_count = 0;
  registry
      .view<const Live2DModel, Live2DRuntime,
            const scene::WorldTransform2D>()
      .each(
      [&](const scene::Entity e, const Live2DModel &model,
          Live2DRuntime &runtime, const scene::WorldTransform2D &node) {
        if (!model.visible || !runtime.ready() ||
            runtime.loaded != model.model ||
            (scene::render_layers(registry, e) & view.layers) == 0)
          return;
        if (m_emit_count == m_emit.size())
          m_emit.emplace_back();
        EmitWork &work = m_emit[m_emit_count++];
        work.runtime = &runtime;
        work.wants_masks = runtime.masks.active();
        work.view = ModelView{};
        work.view.world = node.world;
        work.view.world.columns[0] *= model.scale;
        work.view.world.columns[1] *= model.scale;
        work.view.color = model.color;
        work.view.layer = model.layer;
        work.view.camera = view.camera;
        work.view.depth_min = view.depth_min;
        work.view.depth_max = view.depth_max;
        if (view.materials != nullptr && model.material != 0u) {
          work.view.batch = view.materials->batch_of(model.material);
          work.view.material = view.materials->offset_of(model.material);
        }
        work.mask_size =
            work.wants_masks
                ? mask_texels(runtime.masks, runtime.asset.canvas(),
                              work.view.world, view.pixels_per_unit)
                : 0u;
      });

  // Every model's positions have a fixed place in the frame, so each writes
  // its own straight into it. Its draws are built alone, masks included, as if
  // its masks were first in the frame's atlases; which of them keep their
  // masks is decided below, in order, against the frame's budget.
  const u32 model_base = nx::cast<u32>(out.models.size());
  usize positions = out.positions.size();
  for (usize i = 0; i < m_emit_count; ++i) {
    EmitWork &work = m_emit[i];
    const ModelMesh *const mesh = work.runtime->asset.mesh().get();
    work.positions = nx::cast<u32>(positions);
    positions += mesh != nullptr ? mesh->vertex_count() : 0u;
  }
  out.positions.resize(positions);

  const auto build = [&](const usize i) {
    NX_PROFILE_ZONE("live2d::build");
    EmitWork &work = m_emit[i];
    work.draws.clear();
    work.masks.clear();
    const Live2DRuntime &runtime = *work.runtime;
    const u32 model = model_base + nx::cast<u32>(i);
    const ModelMesh *const mesh = runtime.asset.mesh().get();
    if (mesh != nullptr)
      copy_positions(runtime.asset, {out.positions.data() + work.positions,
                                     mesh->vertex_count()});
    if (work.wants_masks)
      (void)emit_mask_shapes(runtime.asset, runtime.masks, model, work.masks);
    (void)emit_draws(runtime.asset, work.view,
                     work.wants_masks ? &runtime.masks : nullptr, model,
                     work.draws);
  };
  if (m_threads != nullptr && m_threads->worker_count() > 0 && m_emit_count > 1)
    m_threads->parallel_for(0, m_emit_count, 1, build);
  else
    for (usize i = 0; i < m_emit_count; ++i)
      build(i);

  usize drawn = 0;
  for (usize i = 0; i < m_emit_count; ++i) {
    EmitWork &work = m_emit[i];
    const Live2DRuntime &runtime = *work.runtime;
    const u32 size = work.mask_size;
    const u32 count = runtime.masks.atlas_count();
    const u64 per_atlas = nx::cast<u64>(size) * size * MASK_TEXEL_BYTES;
    const u64 required = per_atlas * count;
    const usize held_atlases = out.atlas_sizes.size();
    const bool has_atlas_room =
        held_atlases <= m_mask_atlas_limit &&
        count <= m_mask_atlas_limit - nx::cast<u32>(held_atlases);
    const bool has_byte_room =
        mask_bytes <= m_mask_budget && required <= m_mask_budget - mask_bytes;
    const bool can_mask = work.wants_masks && has_atlas_room && has_byte_room;
    if (work.wants_masks && !can_mask)
      ++over_budget;

    // A model the frame names even when it draws nothing, so each keeps the
    // index its draws were built with.
    out.models.push_back({.mesh = runtime.asset.mesh(),
                          .positions = work.positions,
                          .world = work.view.world,
                          .camera = work.view.camera});

    const bool masked = can_mask && !work.masks.empty() && !work.draws.empty();
    const u32 atlas_base = nx::cast<u32>(held_atlases);
    if (masked) {
      out.atlas_sizes.insert(out.atlas_sizes.end(), count, size);
      for (MaskShape shape : work.masks) {
        shape.atlas += atlas_base;
        out.masks.push_back(shape);
      }
      mask_bytes += required;
    }

    // Built with masks it may not get: those it does not are drawn whole.
    for (ModelDraw draw : work.draws) {
      if (!masked)
        draw.clip = {};
      else if (draw.clip.clipped())
        draw.clip.atlas += atlas_base;
      out.draws.push_back(draw);
    }
    if (!work.draws.empty())
      ++drawn;
  }

  if (over_budget > 0 && !m_budget_warned) {
    nx::logw("live2d: {} masked model(s) exceeded the frame's {} atlas / {} "
             "KiB mask budget and draw unclipped",
             over_budget, m_mask_atlas_limit, m_mask_budget >> 10);
    m_budget_warned = true;
  } else if (over_budget == 0) {
    m_budget_warned = false;
  }
  return drawn;
}

usize Live2DSystem::on_low_memory(scene::registry_t &registry) {
  u32 largest = 0;
  registry.view<Live2DModel, Live2DRuntime>().each(
      [&](const scene::Entity, const Live2DModel &model,
          const Live2DRuntime &runtime) {
        if (runtime.ready() && runtime.loaded == model.model &&
            runtime.masks.active())
          largest = nx::max(largest, runtime.masks.atlas_size());
      });

  const u32 relevant = largest != 0 ? nx::min(m_mask_resolution_limit, largest)
                                    : m_mask_resolution_limit;
  m_mask_resolution_limit = nx::max(MIN_MASK_RESOLUTION, relevant / 2u);
  constexpr u64 smallest =
      u64{MIN_MASK_RESOLUTION} * MIN_MASK_RESOLUTION * MASK_TEXEL_BYTES;
  m_mask_budget = nx::max(m_mask_budget / 2u, smallest);
  m_mask_atlas_limit = nx::max(m_mask_atlas_limit / 2u, 1u);

  usize reduced = 0;
  registry.view<Live2DModel, Live2DRuntime>().each([&](const scene::Entity,
                                                       const Live2DModel &model,
                                                       Live2DRuntime &runtime) {
    if (!runtime.ready() || runtime.loaded != model.model ||
        !runtime.masks.active())
      return;
    const u32 resolution = mask_resolution(model.mask_resolution);
    if (runtime.masks.atlas_size() <= resolution)
      return;
    if (runtime.masks.build(runtime.asset, resolution, 1)) {
      runtime.masks.update(runtime.asset);
      ++reduced;
    }
  });
  m_budget_warned = false;
  return reduced;
}

} // namespace nxm::live2d
