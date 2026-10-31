#pragma once

#include "live2d/live2d_draw.h"
#include "live2d/live2d_interop.h"
#include "nx/gfx/gfx.h"
#include "rendering/gpu/upload_ring.h"
#include "rendering/graph/render_graph.h"

#include "core/foundation/core/callable.h"
#include "core/foundation/strings/utf8_string.h"

#include "core/foundation/math/names.h"

#include <span>

namespace nxm::live2d {

[[nodiscard]] nx::gfx::blend_mode
pipeline_blend(nxe::r2d::MeshBlend blend) noexcept;

struct FrameModel {
  nx::shared_ptr<const ModelMesh> mesh;
  /// Its first vertex in Frame::positions.
  u32 positions = 0;
  float3x3 world = float3x3::identity();
  u32 camera = 0;
};

struct Frame {
  nx::vector<FrameModel> models;
  nx::vector<float2> positions;
  nx::vector<ModelDraw> draws;
  nx::vector<MaskShape> masks;
  nx::small_vector<u32, 16> atlas_sizes;

  [[nodiscard]] bool empty() const noexcept { return draws.empty(); }

  void clear() {
    models.clear();
    positions.clear();
    draws.clear();
    masks.clear();
    atlas_sizes.clear();
  }
};

inline constexpr u32 MAX_MASK_ATLASES = NX_L2D_MASK_ATLASES;
inline constexpr u32 NO_MASK = NX_L2D_NO_MASK;
inline constexpr u32 DEFAULT_ATLAS_LIMIT = 2048;

// A model's static geometry on the GPU; zero until it is resident.
struct MeshAddress {
  NxPtr<float2> uvs = {};
  NxPtr<uint> indices = {};

  [[nodiscard]] bool resident() const noexcept {
    return uvs.is_valid() && indices.is_valid();
  }
};

// A mask placed as a tile of a shared atlas: its own atlas's unit square maps
// to [offset, offset + scale] of the shared one.
struct MaskTile {
  u32 atlas = 0;
  float2 scale{1.f};
  float2 offset{0.f};
};

// Packs the frame's per-model mask atlases as tiles of as few shared atlases as
// fit, each no wider or taller than @p limit. Tiles of one size share atlases;
// @p tiles is indexed like frame.atlas_sizes.
void pack_mask_atlases(std::span<const u32> sizes, u32 limit,
                       nx::small_vector<MaskTile, MAX_MASK_ATLASES> &tiles,
                       nx::small_vector<uint2, MAX_MASK_ATLASES> &atlases);

// One record and one indirect command per draw, the command naming its record
// by first_instance: the models' draws in order, then the mask shapes grouped
// by shared atlas.
struct DrawStream {
  nx::vector<GpuLive2DDraw> records;
  nx::vector<nx::gfx::draw_indirect_command> commands;
  nx::small_vector<u32, MAX_MASK_ATLASES + 1> atlas_first;
  nx::small_vector<MaskTile, MAX_MASK_ATLASES> tiles;
  nx::small_vector<uint2, MAX_MASK_ATLASES> atlases;

  [[nodiscard]] u32 model_count() const noexcept {
    return atlas_first.empty() ? nx::cast<u32>(records.size())
                               : atlas_first.front();
  }

  /// @p meshes is indexed like frame.models; a model whose mesh is not yet
  /// resident draws nothing, masks included.
  void build(const Frame &frame, std::span<const MeshAddress> meshes,
             u32 atlas_limit = DEFAULT_ATLAS_LIMIT);
};

static_assert(sizeof(GpuLive2DPush) <= nx::gfx::PUSH_CONSTANT_SIZE,
              "the Live2D push block must fit the guaranteed push range");

class ModelRenderer {
public:
  ModelRenderer() = default;
  ~ModelRenderer() = default;

  ModelRenderer(const ModelRenderer &) = delete;
  ModelRenderer &operator=(const ModelRenderer &) = delete;

  [[nodiscard]] bool init(nx::gfx::device &device, u32 sampler);
  void shutdown();

  void set_pipelines(nx::gfx::pipeline_handle mask,
                     std::span<const nx::gfx::pipeline_handle,
                               nx::cast<usize>(nxe::r2d::MeshBlend::Count)>
                         models,
                     nx::gfx::format format);

  [[nodiscard]] bool ready() const noexcept { return m_mask_pipeline.valid(); }

  /// Meshes held on the GPU, uploaded once each.
  [[nodiscard]] usize cached_meshes() const noexcept { return m_meshes.size(); }

  void set_atlas_limit(u32 limit) noexcept;
  /// What its graph passes are called, so two renderers' never share names.
  void set_name(nx::string_view name) { m_name = nx::string(name); }

  void draw(nx::gfx::device &device, nxe::rg::RenderGraph &graph,
            nxe::rg::TextureId target, nx::gfx::format format, u64 cameras,
            const Frame &frame);

private:
  enum Array : u32 { POSITIONS, DRAWS, COMMANDS, ARRAY_COUNT };

  static constexpr u32 MAX_MULTI_DRAW = 65535;
  /// Frames a mesh no frame names stays resident, past any still in flight.
  static constexpr u64 KEEP_FRAMES = 8;

  struct CachedMesh {
    nx::shared_ptr<const ModelMesh> mesh;
    nx::gfx::buffer_handle uvs;
    nx::gfx::buffer_handle indices;
    MeshAddress address;
    nx::gfx::upload_ticket uv_upload;
    nx::gfx::upload_ticket index_upload;
    bool resident = false;
    u64 used = 0;
  };

  [[nodiscard]] MeshAddress
  resolve(const nx::shared_ptr<const ModelMesh> &mesh);
  void release(CachedMesh &cached) noexcept;
  void release_unused() noexcept;

  nx::gfx::device *m_device = nullptr;
  nxe::rhi::UploadRing m_ring;
  DrawStream m_stream;
  nx::vector<CachedMesh> m_meshes;
  nx::vector<MeshAddress> m_addresses;
  u64 m_frame = 0;
  nx::gfx::pipeline_handle m_mask_pipeline;
  nx::gfx::pipeline_handle
      m_model_pipeline[nx::cast<usize>(nxe::r2d::MeshBlend::Count)];
  nx::gfx::format m_format = nx::gfx::format::Unknown;
  u32 m_sampler = 0;
  u32 m_atlas_limit = DEFAULT_ATLAS_LIMIT;
  nx::string m_name{"live2d"};
};

/// A renderer for each composition node the world pass draws for: one draws
/// once a frame, and a pipeline may serve several nodes.
class NodeRenderers {
public:
  static constexpr usize MAX_NODES = 8;
  using Make =
      nx::function_ref<nx::unique_ptr<ModelRenderer>(nx::string_view name)>;

  /// @p node's renderer (empty for the window's root), made by @p make under
  /// "live2d" or "live2d.<node>" the first time it draws; null past MAX_NODES
  /// or when making fails.
  [[nodiscard]] ModelRenderer *renderer(nx::string_view node, Make make);
  [[nodiscard]] usize size() const noexcept { return m_entries.size(); }

  template <class Fn> void for_each(Fn &&fn) {
    for (const Entry &entry : m_entries)
      fn(*entry.renderer);
  }
  void clear() noexcept { m_entries.clear(); }

private:
  struct Entry {
    nx::string node;
    nx::unique_ptr<ModelRenderer> renderer;
  };
  nx::vector<Entry> m_entries;
};

} // namespace nxm::live2d
