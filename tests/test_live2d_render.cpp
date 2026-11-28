
#include "core/foundation/math/names.h"
#include "framework/nxtest.h"

#include "fixture.h"

#include "core/foundation/platform/filesystem.h"
#include "core/foundation/strings/format.h"
#include "core/foundation/vfs/vfs.h"
#include "live2d/live2d_animator.h"
#include "live2d/live2d_draw.h"
#include "nx/gfx/gfx.h"
#include "rendering/assets/image.h"
#include "rendering/owned_device.h"
#include "rendering/pipeline_test_utils.h"

#include <stb_image_write.h>

#include <cstdlib>
#include <cstring>

namespace gfx = nx::gfx;

namespace {

using namespace nxm::live2d;
using namespace nxm::live2d_test;

namespace r2d = nxe::r2d;
namespace rhi = nxe::rhi;

constexpr u32 TARGET = 256;

struct TestDevice {
  nxe::test::OwnedDevice device;
  bool ready = false;

  TestDevice() {
    gfx::device_desc desc{};
    desc.application_name = "nx live2d tests";
    ready = device.init(desc);
  }
  ~TestDevice() {
    if (ready)
      device.shutdown();
  }
  TestDevice(const TestDevice &) = delete;
  TestDevice &operator=(const TestDevice &) = delete;
};

[[nodiscard]] gfx::shader_handle load_mesh_shader(gfx::device &device) {
  const nx::string base = nx::string(NX_TEST_SHADER_DIR) + "/mesh";
  auto code = nx::fs::file_read(nx::fs::path_view(base + ".spv"));
  auto refl = nx::fs::file_read_text(nx::fs::path_view(base + ".refl.json"));
  if (!code.has_value() || !refl.has_value())
    return {};
  return nxe::test::create_shader(
      device, {.name = "mesh", .code = code->data(), .code_size = code->size()},
      refl->view());
}

[[nodiscard]] usize lit(const u8 *const pixels) noexcept {
  usize n = 0;
  for (usize i = 0; i < nx::cast<usize>(TARGET) * TARGET; ++i)
    if (pixels[i * 4] != 0u || pixels[i * 4 + 1] != 0u ||
        pixels[i * 4 + 2] != 0u)
      ++n;
  return n;
}

[[nodiscard]] usize differing(const u8 *const a, const u8 *const b) noexcept {
  usize n = 0;
  for (usize i = 0; i < nx::cast<usize>(TARGET) * TARGET; ++i)
    if (std::memcmp(a + i * 4, b + i * 4, 3) != 0)
      ++n;
  return n;
}

[[nodiscard]] usize painted(const nx::vector<u8> &pixels) noexcept {
  usize n = 0;
  for (usize i = 0; i < nx::cast<usize>(TARGET) * TARGET; ++i)
    if (pixels[i * 4] > 8u || pixels[i * 4 + 1] > 8u || pixels[i * 4 + 2] > 8u)
      ++n;
  return n;
}

void shrink(rhi::ImageData &image, const u32 max_side) {
  const u32 side = nx::max(image.width, image.height);
  const u32 step = side > max_side ? side / max_side : 1u;
  if (step <= 1u)
    return;

  const u32 w = image.width / step;
  const u32 h = image.height / step;
  u8 *const p = image.pixels.data();
  for (u32 y = 0; y < h; ++y)
    for (u32 x = 0; x < w; ++x) {
      const usize from = (nx::cast<usize>(y) * step * image.width +
                          nx::cast<usize>(x) * step) *
                         4;
      const usize to = (nx::cast<usize>(y) * w + x) * 4;
      std::memcpy(p + to, p + from, 4);
    }

  image.width = w;
  image.height = h;
  image.mip_levels = 1;
  image.subresources.resize(1);
  image.subresources[0] = {.offset = 0,
                           .size = nx::cast<u64>(w) * h * 4,
                           .mip = 0,
                           .layer = 0,
                           .width = w,
                           .height = h,
                           .depth = 1,
                           .row_pitch = w * 4};
}

void dump(const u8 *const pixels, const u32 pass) {
  const char *const dir = std::getenv("NX_LIVE2D_DUMP");
  if (dir == nullptr)
    return;
  const nx::string path = nx::format("{}/live2d_frame{}.png", dir, pass);
  (void)stbi_write_png(path.c_str(), nx::cast<int>(TARGET),
                       nx::cast<int>(TARGET), 4, pixels,
                       nx::cast<int>(TARGET) * 4);
}

} // namespace

TEST_CASE("live2d: a model reaches the framebuffer, and driving it changes "
          "what is on it") {
  NX_REQUIRE_FIXTURE();
  TestDevice fixture;
  if (!fixture.ready)
    SKIP("no usable RHI device");
  gfx::device &device = fixture.device;

  const gfx::shader_handle shader = load_mesh_shader(device);
  if (!shader.valid())
    SKIP_UNBUILT("shaders are not built in this configuration");

  nx::vfs::initialize();
  nx::vfs::Device *const host =
      nx::vfs::make_host_device(nx::fs::path_view(fixture_dir()));
  REQUIRE(host != nullptr);
  nx::vfs::mount("/", host);

  ModelAsset asset;
  nx::string error;
  REQUIRE(load_model(MODEL, {}, asset, error));
  Animator animator(asset);

  const gfx::texture_handle target = gfx::create_texture(
      device, {
                  .name = "live2d target",
                  .format = gfx::format::RGBA8_UNORM,
                  .width = TARGET,
                  .height = TARGET,
                  .usage = gfx::texture_usage::RenderTarget |
                           gfx::texture_usage::CopySrc,
              });
  REQUIRE(target.valid());

  const gfx::pipeline_handle pipeline = nxe::test::compile_pipeline(
      device,
      {
          .name = "mesh",
          .vertex = {.shader = shader, .entry_point = "vs_main"},
          .fragment = {.shader = shader, .entry_point = "fs_main"},
          .color_formats = {gfx::format::RGBA8_UNORM},
          .color_count = 1,
          .blend = {{.enabled = true, .mode = gfx::blend_mode::AlphaBlend}},
      });
  REQUIRE(pipeline.valid());

  GpuCamera2D camera = {};
  float4x4 proj = float4x4::identity();
  proj.columns[0][0] = 2.f;
  proj.columns[1][1] = 2.f;
  proj.columns[3][0] = -1.f;
  proj.columns[3][1] = -1.f;
  camera.view_proj = proj;

  ModelView view;
  view.world.columns[0][0] = 0.8f;
  view.world.columns[1][1] = 0.8f;
  view.world.columns[2][0] = 0.5f;
  view.world.columns[2][1] = 0.52f;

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

  nx::vector<u8> frames[2];
  for (u32 pass = 0; pass < 2; ++pass) {
    REQUIRE(animator.set_parameter("ParamAngleX", pass == 0 ? 0.f : 30.f));
    animator.refresh();

    r2d::MeshChannel channel;
    REQUIRE(emit_model(asset, view, channel) > 0u);
    REQUIRE(!channel.vertices.empty());

    const gfx::buffer_handle vertices = upload(
        "live2d vertices", channel.vertices.data(),
        nx::cast<u64>(channel.vertices.size()) * sizeof(r2d::MeshVertex));
    const gfx::buffer_handle indices =
        upload("live2d indices", channel.indices.data(),
               nx::cast<u64>(channel.indices.size()) * sizeof(u32));

    r2d::MeshStream stream;
    stream.build({channel.draws.data(), channel.draws.size()});
    const gfx::buffer_handle records =
        upload("live2d draws", stream.records.data(),
               nx::cast<u64>(stream.records.size()) * sizeof(GpuMeshDraw2D));
    const gfx::buffer_handle commands =
        upload("live2d draw commands", stream.commands.data(),
               nx::cast<u64>(stream.commands.size()) *
                   sizeof(gfx::draw_indirect_command));

    GpuMesh2DPush push;
    push.cameras = {gfx::buffer_address(device, cameras)};
    push.vertices = {gfx::buffer_address(device, vertices)};
    push.indices = {gfx::buffer_address(device, indices)};
    push.draws = {gfx::buffer_address(device, records)};

    gfx::command_list *cmd = nullptr;
    REQUIRE(((cmd = gfx::begin_headless_frame(device)) != nullptr));
    gfx::barrier(
        *cmd, gfx::texture_barrier{.texture = target,
                                   .from = gfx::resource_state::Undefined,
                                   .to = gfx::resource_state::ColorAttachment});
    gfx::render_pass_desc render = {};
    render.name = "live2d";
    render.color[0].texture = target;
    render.color[0].load = gfx::load_op::Clear;
    render.color[0].store = gfx::store_op::Store;
    render.color[0].clear = gfx::clear_color(0.f, 0.f, 0.f, 1.f);
    render.color_count = 1;
    gfx::begin_render_pass(*cmd, render);
    gfx::set_viewport(*cmd, {.width = nx::cast<f32>(TARGET),
                             .height = nx::cast<f32>(TARGET)});
    gfx::set_scissor(*cmd, {{0, 0}, {TARGET, TARGET}});
    gfx::bind_pipeline(*cmd, pipeline);
    gfx::push_constants(*cmd, &push, sizeof(push));
    gfx::draw_indirect(*cmd, commands, 0, nx::cast<u32>(stream.commands.size()),
                       sizeof(gfx::draw_indirect_command));
    gfx::end_render_pass(*cmd);
    gfx::barrier(
        *cmd, gfx::texture_barrier{.texture = target,
                                   .from = gfx::resource_state::ColorAttachment,
                                   .to = gfx::resource_state::CopySrc});
    REQUIRE(gfx::end_headless_frame(device));
    gfx::wait_idle(device);

    const gfx::readback_result pixels = gfx::read_texture(device, target);
    REQUIRE(pixels.data != nullptr);
    gfx::wait_upload(device, pixels.ticket);
    frames[pass].assign(pixels.data,
                        pixels.data + nx::cast<usize>(TARGET) * TARGET * 4);
    dump(frames[pass].data(), pass);

    gfx::destroy_buffer(device, commands);
    gfx::destroy_buffer(device, records);
    gfx::destroy_buffer(device, indices);
    gfx::destroy_buffer(device, vertices);
  }

  const usize covered = lit(frames[0].data());
  CHECK(covered > (TARGET * TARGET) / 20);
  CHECK(covered < (TARGET * TARGET * 4) / 5);

  CHECK(differing(frames[0].data(), frames[1].data()) > covered / 50);

  gfx::destroy_buffer(device, cameras);
  gfx::destroy_pipeline(device, pipeline);
  gfx::destroy_texture(device, target);
  gfx::destroy_shader(device, shader);
  asset = ModelAsset();
  nx::vfs::shutdown();
}

TEST_CASE("live2d: a model's own pages land on it, not on the empty half of "
          "the atlas") {
  NX_REQUIRE_FIXTURE();
  TestDevice fixture;
  if (!fixture.ready)
    SKIP("no usable RHI device");
  gfx::device &device = fixture.device;

  const gfx::shader_handle shader = load_mesh_shader(device);
  if (!shader.valid())
    SKIP_UNBUILT("shaders are not built in this configuration");

  nx::vfs::initialize();
  nx::vfs::Device *const host =
      nx::vfs::make_host_device(nx::fs::path_view(fixture_dir()));
  REQUIRE(host != nullptr);
  nx::vfs::mount("/", host);

  const gfx::sampler_handle sampler = gfx::create_sampler(
      device, {
                  .name = "live2d page",
                  .address_u = gfx::address_mode::ClampToEdge,
                  .address_v = gfx::address_mode::ClampToEdge,
              });
  REQUIRE(sampler.valid());

  nx::vector<gfx::texture_handle> pages;
  const auto resolve = [&](const nx::string_view path) -> NxTexture2D<float4> {
    const auto bytes = nx::vfs::read(path);
    if (!bytes)
      return NxTexture2D<float4>::none();
    auto image = rhi::load_image_from_memory(
        std::span<const u8>(bytes->data(), bytes->size()));
    if (!image || image->format != gfx::format::RGBA8_UNORM)
      return NxTexture2D<float4>::none();

    shrink(*image, 2048);
    const gfx::texture_handle page =
        gfx::create_texture(device, image->texture_desc(path));
    if (!page.valid())
      return NxTexture2D<float4>::none();
    if (!gfx::upload_texture(device, page, *image).ok()) {
      gfx::destroy_texture(device, page);
      return NxTexture2D<float4>::none();
    }
    pages.push_back(page);
    return NxTexture2D<float4>::from_indices(
        gfx::texture_index(device, page), gfx::sampler_index(device, sampler));
  };

  nx::string error;
  ModelAsset asset;
  REQUIRE(load_model(MODEL, TextureResolver(resolve), asset, error));
  if (pages.empty())
    SKIP("the fixture's pages are not RGBA8 images this can upload");
  for (const NxTexture2D<float4> page : asset.textures())
    REQUIRE(page.texture_index() != NX_TEXTURE_NONE);

  Animator animator(asset);
  animator.update(0.f);

  const gfx::texture_handle target = gfx::create_texture(
      device, {
                  .name = "live2d target",
                  .format = gfx::format::RGBA8_UNORM,
                  .width = TARGET,
                  .height = TARGET,
                  .usage = gfx::texture_usage::RenderTarget |
                           gfx::texture_usage::CopySrc,
              });
  REQUIRE(target.valid());

  const gfx::pipeline_handle pipeline = nxe::test::compile_pipeline(
      device,
      {
          .name = "mesh",
          .vertex = {.shader = shader, .entry_point = "vs_main"},
          .fragment = {.shader = shader, .entry_point = "fs_main"},
          .color_formats = {gfx::format::RGBA8_UNORM},
          .color_count = 1,
          .blend = {{.enabled = true, .mode = gfx::blend_mode::AlphaBlend}},
      });
  REQUIRE(pipeline.valid());

  GpuCamera2D camera = {};
  float4x4 proj = float4x4::identity();
  proj.columns[0][0] = 2.f;
  proj.columns[1][1] = 2.f;
  proj.columns[3][0] = -1.f;
  proj.columns[3][1] = -1.f;
  camera.view_proj = proj;

  ModelView view;
  view.world.columns[0][0] = 0.8f;
  view.world.columns[1][1] = 0.8f;
  view.world.columns[2][0] = 0.5f;
  view.world.columns[2][1] = 0.52f;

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

  r2d::MeshChannel channel;
  REQUIRE(emit_model(asset, view, channel) > 0u);
  const gfx::buffer_handle vertices =
      upload("live2d vertices", channel.vertices.data(),
             nx::cast<u64>(channel.vertices.size()) * sizeof(r2d::MeshVertex));
  const gfx::buffer_handle indices =
      upload("live2d indices", channel.indices.data(),
             nx::cast<u64>(channel.indices.size()) * sizeof(u32));

  r2d::MeshStream stream;
  stream.build({channel.draws.data(), channel.draws.size()});
  const gfx::buffer_handle textured =
      upload("live2d draws", stream.records.data(),
             nx::cast<u64>(stream.records.size()) * sizeof(GpuMeshDraw2D));
  for (GpuMeshDraw2D &record : stream.records)
    record.texture = NxTexture2D<float4>::none();
  const gfx::buffer_handle untextured =
      upload("live2d silhouette draws", stream.records.data(),
             nx::cast<u64>(stream.records.size()) * sizeof(GpuMeshDraw2D));
  const gfx::buffer_handle commands =
      upload("live2d draw commands", stream.commands.data(),
             nx::cast<u64>(stream.commands.size()) *
                 sizeof(gfx::draw_indirect_command));

  GpuMesh2DPush push;
  push.cameras = {gfx::buffer_address(device, cameras)};
  push.vertices = {gfx::buffer_address(device, vertices)};
  push.indices = {gfx::buffer_address(device, indices)};

  enum Pass : u32 { Pages, Silhouette, PassCount };
  nx::vector<u8> frames[PassCount];

  for (u32 pass = 0; pass < PassCount; ++pass) {
    gfx::command_list *cmd = nullptr;
    REQUIRE(((cmd = gfx::begin_headless_frame(device)) != nullptr));
    gfx::barrier(
        *cmd, gfx::texture_barrier{.texture = target,
                                   .from = gfx::resource_state::Undefined,
                                   .to = gfx::resource_state::ColorAttachment});
    gfx::render_pass_desc render = {};
    render.name = "live2d pages";
    render.color[0].texture = target;
    render.color[0].load = gfx::load_op::Clear;
    render.color[0].store = gfx::store_op::Store;
    render.color[0].clear = gfx::clear_color(0.f, 0.f, 0.f, 1.f);
    render.color_count = 1;
    gfx::begin_render_pass(*cmd, render);
    gfx::set_viewport(*cmd, {.width = nx::cast<f32>(TARGET),
                             .height = nx::cast<f32>(TARGET)});
    gfx::set_scissor(*cmd, {{0, 0}, {TARGET, TARGET}});
    gfx::bind_pipeline(*cmd, pipeline);
    push.draws = {
        gfx::buffer_address(device, pass == Pages ? textured : untextured)};
    gfx::push_constants(*cmd, &push, sizeof(push));
    gfx::draw_indirect(*cmd, commands, 0, nx::cast<u32>(stream.commands.size()),
                       sizeof(gfx::draw_indirect_command));
    gfx::end_render_pass(*cmd);
    gfx::barrier(
        *cmd, gfx::texture_barrier{.texture = target,
                                   .from = gfx::resource_state::ColorAttachment,
                                   .to = gfx::resource_state::CopySrc});
    REQUIRE(gfx::end_headless_frame(device));
    gfx::wait_idle(device);

    const gfx::readback_result pixels = gfx::read_texture(device, target);
    REQUIRE(pixels.data != nullptr);
    gfx::wait_upload(device, pixels.ticket);
    frames[pass].assign(pixels.data,
                        pixels.data + nx::cast<usize>(TARGET) * TARGET * 4);
    dump(frames[pass].data(), 2u + pass);
  }

  const usize shape = painted(frames[Silhouette]);
  const usize art = painted(frames[Pages]);
  REQUIRE(shape > (TARGET * TARGET) / 20);

  CHECK(art * 5 > shape * 3);

  for (const gfx::texture_handle page : pages)
    gfx::destroy_texture(device, page);
  gfx::destroy_buffer(device, commands);
  gfx::destroy_buffer(device, untextured);
  gfx::destroy_buffer(device, textured);
  gfx::destroy_buffer(device, indices);
  gfx::destroy_buffer(device, vertices);
  gfx::destroy_buffer(device, cameras);
  gfx::destroy_pipeline(device, pipeline);
  gfx::destroy_texture(device, target);
  gfx::destroy_sampler(device, sampler);
  gfx::destroy_shader(device, shader);
  asset = ModelAsset();
  nx::vfs::shutdown();
}
