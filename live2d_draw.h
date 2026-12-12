#pragma once

#include "rendering/render2d/mesh_channel.h"
#include "live2d/live2d_assets.h"
#include "live2d/live2d_mask.h"

#include "core/foundation/containers/small_vector.h"
#include "live2d/live2d_component.h"
#include "scene/components.h"

#include "core/foundation/math/names.h"

#include <optional>
#include <span>

namespace nxm::live2d {

struct DrawableMesh {
  std::span<const float2> positions;
  std::span<const float2> uvs;
  std::span<const u16> indices;

  [[nodiscard]] bool valid() const noexcept {
    return !positions.empty() && positions.size() == uvs.size() &&
           !indices.empty();
  }
};

[[nodiscard]] DrawableMesh drawable_mesh(const ModelAsset &asset,
                                         i32 drawable) noexcept;

[[nodiscard]] bool drawable_visible(const ModelAsset &asset,
                                    i32 drawable) noexcept;

/// The rectangle a drawable spans in model space, in the pose the model was
/// last updated to; none for a drawable without positions.
struct ModelRect {
  float2 low;
  float2 high;
};
[[nodiscard]] std::optional<ModelRect> drawable_rect(const ModelAsset &asset,
                                                     i32 drawable) noexcept;

/// The hit areas covering @p local, a point in model space, in the order the
/// model lists them: each by its drawable's rectangle, as Cubism's own hit
/// test does.
[[nodiscard]] nx::small_vector<nx::string_view, 4>
hit_areas_at(const ModelAsset &asset, float2 local);

/// Whether a visible drawable of @p asset covers @p local, a point in model
/// space, by its triangles in the pose the model was last updated to.
[[nodiscard]] bool drawable_covers(const ModelAsset &asset,
                                   float2 local) noexcept;

/// The matrix that places @p model's units where @p node draws it.
[[nodiscard]] float3x3
model_placement(const Live2DModel &model,
                const nxe::scene::WorldTransform2D &node) noexcept;

/// @p world in the space of the model @p model draws where @p node places
/// it; nothing where that placement cannot be undone.
[[nodiscard]] std::optional<float2>
model_point(const Live2DModel &model, const nxe::scene::WorldTransform2D &node,
            float2 world) noexcept;

struct ModelView {
  float3x3 world = float3x3::identity();
  float4 color{1.f, 1.f, 1.f, 1.f};
  i32 layer = 0;
  u32 camera = 0;
  f32 depth_min = -1024.f;
  f32 depth_max = 1024.f;
  u32 batch = 0;
  u32 material = 0;
};

/// Expands a posed model into engine mesh draws, unclipped.
usize emit_model(const ModelAsset &asset, const ModelView &view,
                 nxe::r2d::MeshChannel &out);

struct DrawMask {
  i32 group = -1;
  u32 atlas = 0;
  u32 channel = 0;
  bool inverted = false;
  /// Model space to the mask atlas's 0..1 texture space.
  float3x3 to_mask = float3x3::identity();

  [[nodiscard]] bool clipped() const noexcept { return group >= 0; }
};

/// One visible drawable, drawn from its model's positions and its mesh.
struct ModelDraw {
  u32 model = 0;
  u32 drawable = 0;
  NxTexture2D<float4> texture{};
  u32 color = 0;
  nxe::r2d::MeshBlend blend = nxe::r2d::MeshBlend::Normal;
  DrawMask clip;
};

/// Appends the model's visible drawables in render order, naming @p model.
/// Each is clipped by @p masks when given, as if its atlases came first.
usize emit_draws(const ModelAsset &asset, const ModelView &view,
                 const MaskLayout *masks, u32 model,
                 nx::vector<ModelDraw> &out);

/// Writes every drawable's current positions, in model space, in the mesh's
/// vertex order. @p out holds the mesh's vertex_count().
void copy_positions(const ModelAsset &asset, std::span<float2> out) noexcept;

/// One mask shape: a drawable drawn into its group's tile of a mask atlas.
struct MaskShape {
  u32 model = 0;
  u32 drawable = 0;
  NxTexture2D<float4> texture{};
  u32 atlas = 0;
  u32 channel = 0;
  /// Model space to the atlas's -1..1 clip space.
  float3x3 to_mask = float3x3::identity();
  float4 tile{-1.f, -1.f, 1.f, 1.f};
};

usize emit_mask_shapes(const ModelAsset &asset, const MaskLayout &masks,
                       u32 model, nx::vector<MaskShape> &out);

[[nodiscard]] usize masked_drawable_count(const ModelAsset &asset) noexcept;

}
