
#include "core/foundation/math/names.h"
#include "framework/nxtest.h"

#include "fixture.h"

#include "core/foundation/diagnostics/log.h"
#include "core/foundation/platform/filesystem.h"
#include "core/foundation/strings/format.h"
#include "core/foundation/vfs/vfs.h"
#include "live2d/live2d_animator.h"
#include "live2d/live2d_draw.h"
#include "live2d/live2d_mask.h"
#include "live2d/live2d_pass.h"
#include "nx/gfx/gfx.h"
#include "rendering/owned_device.h"
#include "rendering/pipeline_test_utils.h"

#include <cstdlib>
#include <cstring>

namespace gfx = nx::gfx;

namespace {

using namespace nxm::live2d;
using namespace nxm::live2d_test;

namespace r2d = nxe::r2d;
constexpr u32 TARGET = 256;
constexpr u32 ATLAS = 512;

struct TestDevice {
  nxe::test::OwnedDevice device;
  bool ready = false;

  TestDevice() {
    gfx::device_desc desc{};
    desc.application_name = "nx live2d clip tests";
    ready = device.init(desc);
  }
  ~TestDevice() {
    if (ready)
      device.shutdown();
  }
  TestDevice(const TestDevice &) = delete;
  TestDevice &operator=(const TestDevice &) = delete;
};

[[nodiscard]] gfx::shader_handle load_live2d_shader(gfx::device &device) {
  const nx::string base = nx::string(NX_TEST_SHADER_DIR) + "/live2d/live2d";
  auto code = nx::fs::file_read(nx::fs::path_view(base + ".spv"));
  auto refl = nx::fs::file_read_text(nx::fs::path_view(base + ".refl.json"));
  if (!code.has_value() || !refl.has_value())
    return {};
  return nxe::test::create_shader(
      device,
      {.name = "live2d", .code = code->data(), .code_size = code->size()},
      refl->view());
}

[[nodiscard]] usize lit(const nx::vector<u8> &pixels) noexcept {
  usize n = 0;
  for (usize i = 0; i < nx::cast<usize>(TARGET) * TARGET; ++i)
    if (pixels[i * 4] > 8u)
      ++n;
  return n;
}

[[nodiscard]] usize both(const nx::vector<u8> &a,
                         const nx::vector<u8> &b) noexcept {
  usize n = 0;
  for (usize i = 0; i < nx::cast<usize>(TARGET) * TARGET; ++i)
    if (a[i * 4] > 8u && b[i * 4] > 8u)
      ++n;
  return n;
}

[[nodiscard]] usize either(const nx::vector<u8> &a,
                           const nx::vector<u8> &b) noexcept {
  usize n = 0;
  for (usize i = 0; i < nx::cast<usize>(TARGET) * TARGET; ++i)
    if (a[i * 4] > 8u || b[i * 4] > 8u)
      ++n;
  return n;
}

} // namespace

TEST_CASE("live2d: a mask keeps what it covers, and its inverse keeps the "
          "rest") {
  NX_REQUIRE_FIXTURE();
  TestDevice fixture;
  if (!fixture.ready)
    SKIP("no usable RHI device");
  gfx::device &device = fixture.device;

  const gfx::shader_handle shader = load_live2d_shader(device);
  if (!shader.valid())
    SKIP_UNBUILT("the module's shaders are not built in this configuration");

  nx::vfs::initialize();
  nx::vfs::Device *const host =
      nx::vfs::make_host_device(nx::fs::path_view(fixture_dir()));
  REQUIRE(host != nullptr);
  nx::vfs::mount("/", host);

  ModelAsset asset;
  nx::string error;
  REQUIRE(load_model(MODEL, {}, asset, error));
  Animator animator(asset);
  MaskLayout masks;
  REQUIRE(masks.build(asset, ATLAS, 1));
  animator.update(0.f);
  masks.update(asset);
  REQUIRE(masks.active());

  ModelView view;
  view.world.columns[0][0] = 0.8f;
  view.world.columns[1][1] = 0.8f;
  view.world.columns[2][0] = 0.5f;
  view.world.columns[2][1] = 0.52f;

  // The model as the system hands it over: positions, draws and mask shapes.
  const ModelMesh &mesh = *asset.mesh();
  Frame posed;
  posed.models.push_back({.mesh = asset.mesh(), .world = view.world});
  posed.positions.resize(mesh.vertex_count());
  copy_positions(asset, posed.positions);
  nx::vector<ModelDraw> draws;
  REQUIRE(emit_draws(asset, view, &masks, 0, draws) > 0u);
  REQUIRE(emit_mask_shapes(asset, masks, 0, posed.masks) > 0u);
  posed.atlas_sizes.push_back(ATLAS);

  const auto indices_of = [&](const ModelDraw &draw) {
    return mesh.first_index[draw.drawable + 1u] -
           mesh.first_index[draw.drawable];
  };
  // The first clipped drawable of some size, or failing that the largest.
  usize subject = draws.size();
  usize largest = draws.size();
  for (usize i = 0; i < draws.size(); ++i) {
    if (!draws[i].clip.clipped())
      continue;
    if (subject == draws.size() && indices_of(draws[i]) > 60u)
      subject = i;
    if (largest == draws.size() ||
        indices_of(draws[i]) > indices_of(draws[largest]))
      largest = i;
  }
  if (subject == draws.size())
    subject = largest;
  REQUIRE(subject < draws.size());

  const gfx::texture_handle atlas = gfx::create_texture(
      device,
      {
          .name = "live2d masks",
          .format = gfx::format::RGBA8_UNORM,
          .width = ATLAS,
          .height = ATLAS,
          .usage = gfx::texture_usage::RenderTarget |
                   gfx::texture_usage::Sampled | gfx::texture_usage::CopySrc,
      });
  REQUIRE(atlas.valid());
  const gfx::texture_handle target = gfx::create_texture(
      device, {
                  .name = "live2d clip target",
                  .format = gfx::format::RGBA8_UNORM,
                  .width = TARGET,
                  .height = TARGET,
                  .usage = gfx::texture_usage::RenderTarget |
                           gfx::texture_usage::CopySrc,
              });
  REQUIRE(target.valid());

  const gfx::pipeline_handle mask_pipeline = nxe::test::compile_pipeline(
      device, {
                  .name = "live2d mask",
                  .vertex = {.shader = shader, .entry_point = "mask_vs"},
                  .fragment = {.shader = shader, .entry_point = "mask_fs"},
                  .color_formats = {gfx::format::RGBA8_UNORM},
                  .color_count = 1,
                  .blend = {{.enabled = true,
                             .mode = gfx::blend_mode::PremultipliedAdditive}},
              });
  REQUIRE(mask_pipeline.valid());

  const gfx::pipeline_handle model_pipeline = nxe::test::compile_pipeline(
      device,
      {
          .name = "live2d model",
          .vertex = {.shader = shader, .entry_point = "model_vs"},
          .fragment = {.shader = shader, .entry_point = "model_fs"},
          .color_formats = {gfx::format::RGBA8_UNORM},
          .color_count = 1,
          .blend = {{.enabled = true, .mode = gfx::blend_mode::AlphaBlend}},
      });
  REQUIRE(model_pipeline.valid());

  GpuCamera2D camera = {};
  float4x4 proj = float4x4::identity();
  proj.columns[0][0] = 2.f;
  proj.columns[1][1] = 2.f;
  proj.columns[3][0] = -1.f;
  proj.columns[3][1] = -1.f;
  camera.view_proj = proj;

  const auto upload = [&](const nx::string_view name, const void *const data,
                          const u64 bytes) {
    const gfx::buffer_handle b = gfx::create_buffer(
        device, {
                    .name = name,
                    .size = bytes,
                    .usage = gfx::buffer_usage::Storage |
                             gfx::buffer_usage::DeviceAddress |
                             gfx::buffer_usage::Indirect,
                    .memory = gfx::memory_usage::Upload,
                    .persistently_mapped = true,
                });
    REQUIRE(b.valid());
    std::memcpy(gfx::buffer_mapped(device, b), data, bytes);
    return b;
  };
  const gfx::buffer_handle cameras =
      upload("live2d cameras", &camera, sizeof(camera));
  const gfx::buffer_handle positions =
      upload("live2d positions", posed.positions.data(),
             nx::cast<u64>(posed.positions.size()) * sizeof(float2));
  const gfx::buffer_handle uvs =
      upload("live2d uvs", mesh.uvs.data(),
             nx::cast<u64>(mesh.uvs.size()) * sizeof(float2));
  const gfx::buffer_handle indices =
      upload("live2d indices", mesh.indices.data(),
             nx::cast<u64>(mesh.indices.size()) * sizeof(u32));
  const MeshAddress address = {
      .uvs = {gfx::buffer_address(device, uvs)},
      .indices = {gfx::buffer_address(device, indices)}};

  const gfx::sampler_handle sampler = gfx::create_sampler(
      device, {
                  .name = "live2d mask",
                  .address_u = gfx::address_mode::ClampToEdge,
                  .address_v = gfx::address_mode::ClampToEdge,
              });
  REQUIRE(sampler.valid());
  const NxTexture2D<float4> atlas_packed = NxTexture2D<float4>::from_indices(
      gfx::texture_index(device, atlas), gfx::sampler_index(device, sampler));
  REQUIRE(atlas_packed.texture_index() != NX_TEXTURE_NONE);
  REQUIRE((atlas_packed.value & 0xFFFFu) != 0xFFFFu);

  enum Pass : u32 { Unclipped, Clipped, Inverted, PassCount };
  nx::vector<u8> frames[PassCount];
  usize covered[4] = {};

  for (u32 pass = 0; pass < PassCount; ++pass) {
    // The subject alone, drawn and clipped the way the renderer does: one
    // record per draw, named by the indirect command's first instance.
    Frame frame = posed;
    ModelDraw draw = draws[subject];
    if (pass == Unclipped)
      draw.clip = {};
    draw.clip.inverted = pass == Inverted;
    frame.draws.push_back(draw);

    DrawStream stream;
    stream.build(frame, {&address, 1u}, ATLAS);
    REQUIRE(stream.atlases.size() == 1u);
    REQUIRE(stream.atlases[0] == uint2(ATLAS));
    const gfx::buffer_handle records =
        upload("live2d records", stream.records.data(),
               nx::cast<u64>(stream.records.size()) * sizeof(GpuLive2DDraw));
    const gfx::buffer_handle commands =
        upload("live2d commands", stream.commands.data(),
               nx::cast<u64>(stream.commands.size()) *
                   sizeof(gfx::draw_indirect_command));
    constexpr u64 STRIDE = sizeof(gfx::draw_indirect_command);

    gfx::command_list *cmd = nullptr;
    REQUIRE(((cmd = gfx::begin_headless_frame(device)) != nullptr));

    gfx::barrier(
        *cmd, gfx::texture_barrier{.texture = atlas,
                                   .from = gfx::resource_state::Undefined,
                                   .to = gfx::resource_state::ColorAttachment});
    gfx::render_pass_desc mask_pass = {};
    mask_pass.name = "live2d masks";
    mask_pass.color[0].texture = atlas;
    mask_pass.color[0].load = gfx::load_op::Clear;
    mask_pass.color[0].store = gfx::store_op::Store;
    mask_pass.color[0].clear = gfx::clear_color(0.f, 0.f, 0.f, 0.f);
    mask_pass.color_count = 1;
    gfx::begin_render_pass(*cmd, mask_pass);
    gfx::set_viewport(
        *cmd, {.width = nx::cast<f32>(ATLAS), .height = nx::cast<f32>(ATLAS)});
    gfx::set_scissor(*cmd, {{0, 0}, {ATLAS, ATLAS}});
    gfx::bind_pipeline(*cmd, mask_pipeline);
    {
      GpuLive2DPush push;
      push.positions = {gfx::buffer_address(device, positions)};
      push.draws = {gfx::buffer_address(device, records)};
      gfx::push_constants(*cmd, &push, sizeof(push));
      const u32 first = stream.atlas_first[0];
      gfx::draw_indirect(*cmd, commands, first * STRIDE,
                         stream.atlas_first[1] - first, STRIDE);
    }
    gfx::end_render_pass(*cmd);
    gfx::barrier(
        *cmd, gfx::texture_barrier{.texture = atlas,
                                   .from = gfx::resource_state::ColorAttachment,
                                   .to = gfx::resource_state::ShaderReadOnly});

    gfx::barrier(
        *cmd, gfx::texture_barrier{.texture = target,
                                   .from = gfx::resource_state::Undefined,
                                   .to = gfx::resource_state::ColorAttachment});
    gfx::render_pass_desc draw_pass = {};
    draw_pass.name = "live2d model";
    draw_pass.color[0].texture = target;
    draw_pass.color[0].load = gfx::load_op::Clear;
    draw_pass.color[0].store = gfx::store_op::Store;
    draw_pass.color[0].clear = gfx::clear_color(0.f, 0.f, 0.f, 1.f);
    draw_pass.color_count = 1;
    gfx::begin_render_pass(*cmd, draw_pass);
    gfx::set_viewport(*cmd, {.width = nx::cast<f32>(TARGET),
                             .height = nx::cast<f32>(TARGET)});
    gfx::set_scissor(*cmd, {{0, 0}, {TARGET, TARGET}});
    gfx::bind_pipeline(*cmd, model_pipeline);
    {
      GpuLive2DPush push;
      push.cameras = {gfx::buffer_address(device, cameras)};
      push.positions = {gfx::buffer_address(device, positions)};
      push.draws = {gfx::buffer_address(device, records)};
      push.masks[0] = atlas_packed;
      gfx::push_constants(*cmd, &push, sizeof(push));
      gfx::draw_indirect(*cmd, commands, 0, stream.model_count(), STRIDE);
    }
    gfx::end_render_pass(*cmd);
    gfx::barrier(
        *cmd, gfx::texture_barrier{.texture = target,
                                   .from = gfx::resource_state::ColorAttachment,
                                   .to = gfx::resource_state::CopySrc});
    REQUIRE(gfx::end_headless_frame(device));
    gfx::wait_idle(device);
    gfx::destroy_buffer(device, commands);
    gfx::destroy_buffer(device, records);

    if (pass == Clipped) {
      const gfx::readback_result mask = gfx::read_texture(device, atlas);
      REQUIRE(mask.data != nullptr);
      gfx::wait_upload(device, mask.ticket);
      for (usize c = 0; c < 4; ++c)
        for (usize i = 0; i < nx::cast<usize>(ATLAS) * ATLAS; ++i)
          covered[c] += mask.data[i * 4 + c] > 8u ? 1u : 0u;
    }

    const gfx::readback_result pixels = gfx::read_texture(device, target);
    REQUIRE(pixels.data != nullptr);
    gfx::wait_upload(device, pixels.ticket);
    frames[pass].assign(pixels.data,
                        pixels.data + nx::cast<usize>(TARGET) * TARGET * 4);

    if (const char *const dir = std::getenv("NX_LIVE2D_DUMP"); dir != nullptr) {
      const nx::string path = nx::format("{}/live2d_clip{}.raw", dir, pass);
      (void)nx::fs::file_write(
          nx::fs::path_view(path),
          std::span<const u8>(frames[pass].data(), frames[pass].size()));
    }
  }

  bool used[4] = {};
  for (const MaskGroup &group : masks.groups())
    used[nx::min(group.channel, 3u)] = true;
  for (usize c = 0; c < 4; ++c) {
    if (used[c])
      CHECK(covered[c] > 0u);
    else
      CHECK(covered[c] == 0u);
  }

  const usize whole = lit(frames[Unclipped]);
  const usize kept = lit(frames[Clipped]);
  const usize dropped = lit(frames[Inverted]);
  REQUIRE(whole > 200u);

  CHECK(kept > 0u);
  CHECK(kept < whole);
  CHECK(dropped > 0u);
  CHECK(dropped < whole);

  CHECK(either(frames[Clipped], frames[Inverted]) > whole * 95u / 100u);
  CHECK(both(frames[Clipped], frames[Inverted]) < whole / 10u);

  gfx::destroy_buffer(device, indices);
  gfx::destroy_buffer(device, uvs);
  gfx::destroy_buffer(device, positions);
  gfx::destroy_buffer(device, cameras);
  gfx::destroy_pipeline(device, model_pipeline);
  gfx::destroy_pipeline(device, mask_pipeline);
  gfx::destroy_texture(device, target);
  gfx::destroy_texture(device, atlas);
  gfx::destroy_shader(device, shader);
  asset = ModelAsset();
  nx::vfs::shutdown();
}
