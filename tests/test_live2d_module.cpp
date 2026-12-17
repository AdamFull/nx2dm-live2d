
#include "app/rendering/frame_capture_runtime.h"
#include "framework/nxtest.h"
#include "rendering/owned_device.h"

#include "engine/stub_platform.h"

#include "app/engine.h"
#if NX_WITH_EDITOR
#include "app/debug/editor_host.h"
#endif
#include "app/module_system/module.h"
#include "core/foundation/threading/thread.h"
#include "core/foundation/vfs/vfs.h"
#include "live2d/live2d_asset_preview.h"
#include "live2d/live2d_component.h"

#include <chrono>
#include <cstdlib>
#include <optional>

namespace gfx = nx::gfx;

namespace {

using namespace nxe;
using namespace nxm::live2d;

void quiet_configure(EngineConfig &config) {
  config.calibrate = false;
  config.action_map = {};
  config.physics_rules = {};
  config.audio = false;
  // Read back, so a test can see what a window drew.
  config.offscreen_render = true;
  config.swapchain_format = gfx::format::RGBA8_UNORM;
}

struct Harness {
  test::StubPlatform platform;
  std::unique_ptr<Engine> engine;
  bool ready = false;

  Harness() {
    engine = std::make_unique<Engine>(Game{.configure = quiet_configure});
    for (const ModuleFactory factory : enabled_module_factories())
      engine->add_module(factory());
    platform.set_assets_path(NX_TEST_RUNTIME_DIR);
    rt::AppConfig config;
    engine->configure(config);
    ready = engine->on_create(platform);
  }
  ~Harness() {
    if (engine && ready)
      engine->on_destroy();
  }

  Harness(const Harness &) = delete;
  Harness &operator=(const Harness &) = delete;
};

#if NX_WITH_EDITOR
/// @p state's list named @p name; null for none.
[[nodiscard]] const AssetPreviewList *list_named(const AssetPreviewState &state,
                                                 const nx::string_view name) {
  for (const AssetPreviewList &list : state.lists)
    if (list.name == name)
      return &list;
  return nullptr;
}

[[nodiscard]] bool lists(const AssetPreviewList &list,
                         const nx::string_view value) {
  for (const nx::string &each : list.values)
    if (each == value)
      return true;
  return false;
}

/// What @p window's preview shows once its asset is no longer loading.
[[nodiscard]] std::optional<AssetPreviews::Description>
settled(Harness &h, const rt::WindowId window) {
  std::optional<AssetPreviews::Description> seen;
  for (u32 frame = 0; frame < 3000; ++frame) {
    h.engine->on_tick(h.platform, 1.0 / 60.0);
    seen = h.engine->editor().asset_previews().describe(window);
    if (!seen.has_value() ||
        seen->state.status != AssetPreviewState::Status::Loading)
      return seen;
    nx::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return seen;
}
#endif

/// @p window's next frame, once no pipeline has been compiling for a while:
/// they compile asynchronously, and a frame drawn before is missing draws.
[[nodiscard]] std::optional<FrameCapture> capture(Harness &h,
                                                  const rt::WindowId window) {
  u32 quiet = 0;
  for (u32 tick = 0; tick < 5000 && quiet < 30u; ++tick) {
    h.engine->on_tick(h.platform, 1.0 / 60.0);
    const GpuPipelineLoadStats loads =
        h.engine->graphics().pipeline_load_stats();
    quiet = loads.pending_pipelines == 0 && loads.pending_shader_sources == 0
                ? quiet + 1u
                : 0u;
    nx::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  const u64 token = h.engine->frame_captures().request(window);
  for (u32 frame = 0; frame < 600 && token != 0; ++frame) {
    h.engine->on_tick(h.platform, 1.0 / 60.0);
    if (h.engine->frame_captures().status(token) == FrameCaptureStatus::Ready)
      return h.engine->frame_captures().take(token);
    nx::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return std::nullopt;
}

/// Pixels of @p image that are not the clear colour.
[[nodiscard]] usize drawn(const FrameCapture &image) {
  usize count = 0;
  for (usize i = 0; i + 3 < image.pixels.size(); i += 4)
    count += image.pixels[i] > 40u || image.pixels[i + 1] > 40u ||
                     image.pixels[i + 2] > 40u
                 ? 1u
                 : 0u;
  return count;
}

[[nodiscard]] bool ordered(const Engine &engine, const nx::string_view name) {
  for (const nx::string &pass : engine.passes().ordered())
    if (pass == name)
      return true;
  return false;
}

#if NX_WITH_EDITOR
/// The pixels of @p a and @p b that differ by more than a little.
[[nodiscard]] usize differ(const FrameCapture &a, const FrameCapture &b) {
  usize changed = 0;
  for (usize i = 0; i + 3 < a.pixels.size() && i + 3 < b.pixels.size(); i += 4)
    for (usize c = 0; c < 3; ++c)
      if (std::abs(nx::cast<int>(a.pixels[i + c]) -
                   nx::cast<int>(b.pixels[i + c])) > 40) {
        ++changed;
        break;
      }
  return changed;
}

/// @p window's frame once a few have been drawn since the last change.
[[nodiscard]] FrameCapture settled_capture(Harness &h,
                                           const rt::WindowId window) {
  std::optional<FrameCapture> image;
  for (u32 frame = 0; frame < 4; ++frame)
    image = capture(h, window);
  return image.value_or(FrameCapture{});
}

/// @p state's setting named @p name; null for none.
[[nodiscard]] const AssetPreviewSetting *
setting_named(const AssetPreviewState &state, const nx::string_view name) {
  for (const AssetPreviewSetting &setting : state.settings)
    if (setting.name == name)
      return &setting;
  return nullptr;
}
#endif
}

TEST_CASE("live2d: a scene made after the module knows its components and "
          "reads them from a scene file") {
  Harness h;
  if (!h.ready)
    SKIP_NO_DEVICE();
  const scene::SceneId id = h.engine->scenes().create();
  REQUIRE(id.valid());
  scene::Scene &made = *h.engine->scenes().find(id);
  CHECK(made.registry().component_metadata_named("Live2DModel") != nullptr);
  bool readable = false;
  for (const scene::ComponentIO &io : made.formats().entries())
    readable = readable || io.node_key == "live2d";
  CHECK(readable);
}

TEST_CASE("live2d: a preview scene's model loads while the game is paused, "
          "and a game scene's waits for it") {
  constexpr nx::string_view MODEL = "/live2d/Hiyori.model3.json";
  if (!nx::fs::exists(
          nx::fs::path_view(nx::string(nx::string_view(NX_LIVE2D_BUNDLED_DIR)) +
                            nx::string(MODEL))))
    SKIP("bundled Hiyori model absent from the build tree");
  Harness h;
  if (!h.ready)
    SKIP_NO_DEVICE();
  const nx::vfs::MountId bundled =
      nx::vfs::mount("/",
                     nx::vfs::make_host_device(nx::fs::path_view(
                         nx::string_view(NX_LIVE2D_BUNDLED_DIR))),
                     100);
  REQUIRE(bundled.valid());

  const auto shown = [&](const scene::SceneId id) {
    scene::Scene &held = *h.engine->scenes().find(id);
    const scene::Entity e = held.create_node("model");
    held.registry().emplace<Live2DModel>(
        e, Live2DModel{.model = nx::string(MODEL)});
    return e;
  };
  const auto ready = [&](const scene::SceneId id, const scene::Entity e) {
    const Live2DRuntime *const runtime =
        h.engine->scenes().find(id)->registry().try_get<Live2DRuntime>(e);
    return runtime != nullptr && runtime->ready();
  };
  const scene::SceneId game = h.engine->scenes().create();
  const scene::SceneId preview = h.engine->scenes().create_preview();
  const scene::Entity in_game = shown(game);
  const scene::Entity in_preview = shown(preview);

  h.engine->frame_control().set_paused(true);
  for (u32 frame = 0; frame < 3000 && !ready(preview, in_preview); ++frame) {
    h.engine->on_tick(h.platform, 1.0 / 60.0);
    nx::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(ready(preview, in_preview));
  CHECK(h.engine->scenes().find(game)->registry().try_get<Live2DRuntime>(
            in_game) == nullptr);

  h.engine->frame_control().set_paused(false);
  for (u32 frame = 0; frame < 3000 && !ready(game, in_game); ++frame) {
    h.engine->on_tick(h.platform, 1.0 / 60.0);
    nx::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(ready(game, in_game));
  // A scene that goes while its model loads leaves nothing behind.
  REQUIRE(h.engine->scenes().destroy(preview));
  h.engine->on_tick(h.platform, 1.0 / 60.0);
  nx::vfs::unmount(bundled);
}

TEST_CASE("live2d: the module is in the build's registry") {
  bool found = false;
  for (const ModuleFactory factory : enabled_module_factories()) {
    const std::unique_ptr<Module> module = factory();
    found = found || (module != nullptr && module->name() == "live2d");
  }
  CHECK(found);
}

TEST_CASE("live2d: attaching wires the systems, the pass and the slot") {
  Harness h;
  if (!h.ready)
    SKIP_NO_DEVICE();

  CHECK(h.engine->scene().registry().is_component_registered<Live2DModel>());
  CHECK(h.engine->scene().registry().is_component_registered<Live2DRuntime>());

  const nx::vector<nx::string> unplaced = h.engine->schedule().unplaced();
  for (const nx::string_view name :
       {"live2d.load", "live2d.update", "live2d.emit"}) {
    CHECK(h.engine->schedule().defined(name));
    bool forgotten = false;
    for (const nx::string &idle : unplaced)
      forgotten = forgotten || idle == name;
    CHECK_FALSE(forgotten);
  }

  CHECK(h.engine->passes().defined("live2d.draw"));
  REQUIRE(ordered(*h.engine, "live2d.draw"));

  usize scene = ~usize{0};
  usize model = ~usize{0};
  usize ui = ~usize{0};
  const std::span<const nx::string> order = h.engine->passes().ordered();
  for (usize i = 0; i < order.size(); ++i) {
    if (order[i] == "core.scene")
      scene = i;
    if (order[i] == "live2d.draw")
      model = i;
    if (order[i] == "core.ui")
      ui = i;
  }
  REQUIRE(scene != ~usize{0});
  CHECK(scene < model);
  if (ui != ~usize{0})
    CHECK(model < ui);

  // Into the textures cameras draw into, through the offscreen node they
  // bind, recorded before the UI shows them.
  CHECK(h.engine->passes().defined("live2d.targets"));
  usize offscreen = ~usize{0};
  for (usize i = 0; i < order.size(); ++i)
    if (order[i] == nxe::PASS_OFFSCREEN)
      offscreen = i;
  REQUIRE(offscreen != ~usize{0});
  if (ui != ~usize{0})
    CHECK(offscreen < ui);
  const std::span<const nx::string> cameras =
      h.engine->passes().offscreen_ordered("");
  bool targets = false;
  for (const nx::string &pass : cameras)
    targets = targets || pass == "live2d.targets";
  CHECK(targets);
}

TEST_CASE("live2d: its emit runs beside the other declared Present systems") {
  Harness h;
  if (!h.ready)
    SKIP_NO_DEVICE();

  // A stand-in for another module's draw system: it declared what it
  // touches, and that is none of Live2D's components.
  sys::Schedule &schedule = h.engine->schedule();
  REQUIRE(schedule.try_define("test.present",
                              sys::SystemFn([](const sys::Context &) {})));
  schedule.add(sys::Stage::Present, "test.present");
  schedule.declare<const scene::WorldTransform2D>("test.present");

  const auto systems = schedule.systems_in(sys::Stage::Present);
  const nx::vector<nx::vector<u32>> needs =
      schedule.dependencies(sys::Stage::Present);
  REQUIRE(needs.size() == systems.size());

  u32 emit = ~0u;
  for (u32 i = 0; i < systems.size(); ++i)
    if (systems.data()[i] == "live2d.emit")
      emit = i;
  REQUIRE(emit != ~0u);
  CHECK(schedule.access_of("live2d.emit").size() > 0u);

  const auto waits = [&](const u32 system, const u32 on) {
    for (const u32 before : needs[system])
      if (before == on)
        return true;
    return false;
  };
  usize beside = 0;
  for (u32 i = 0; i < systems.size(); ++i) {
    if (i == emit || schedule.access_of(systems.data()[i]).size() == 0u)
      continue;
    CHECK_FALSE(waits(i, emit));
    CHECK_FALSE(waits(emit, i));
    ++beside;
  }
  CHECK(beside > 0u);
}

TEST_CASE("live2d: the component reaches the scene format table") {
  Harness h;
  if (!h.ready)
    SKIP_NO_DEVICE();

  bool described = false;
  for (const scene::ComponentIO &io : h.engine->scene().formats().entries())
    described = described || io.node_key == "live2d";
  CHECK(described);
}

TEST_CASE("live2d: a frame with no model costs the module nothing") {
  Harness h;
  if (!h.ready)
    SKIP_NO_DEVICE();

  h.platform.advance(1.0 / 60.0);
  h.engine->on_tick(h.platform, 1.0 / 60.0);
  CHECK(h.engine->frame_index() == 1u);
}

TEST_CASE("live2d: its world and targets passes draw for every node") {
  Harness h;
  if (!h.ready)
    SKIP_NO_DEVICE();

  const nx::string_view twice[] = {"live2d.draw", "live2d.targets",
                                   "live2d.draw", "live2d.targets"};
  h.engine->passes().order(twice);
  CHECK(h.engine->passes().repeated().empty());
}

TEST_CASE("live2d: its passes draw only where there is a camera") {
  Harness h;
  if (!h.ready)
    SKIP_NO_DEVICE();

  const ComposedNode nodes[] = {{.name = "world"},
                                {.name = "post", .kind = FrameNodeKind::Group}};
  const FramePasses::OrderedPass order[] = {{"live2d.draw", 0},
                                            {"live2d.targets", 0},
                                            {"live2d.draw", 1},
                                            {"live2d.targets", 1}};
  h.engine->passes().order_from_frame(order, nodes);
  const nx::vector<nx::string> unmet = h.engine->passes().unmet();
  REQUIRE(unmet.size() == 2u);
  CHECK(unmet[0].view().starts_with("'live2d.draw' needs view, which node "
                                    "'post'"));
  CHECK(unmet[1].view().starts_with("'live2d.targets' needs view, which node "
                                    "'post'"));
}

TEST_CASE("live2d: a window layer bound to a scene draws its models") {
  constexpr nx::string_view MODEL = "/live2d/Hiyori.model3.json";
  if (!nx::fs::exists(
          nx::fs::path_view(nx::string(nx::string_view(NX_LIVE2D_BUNDLED_DIR)) +
                            nx::string(MODEL))))
    SKIP("bundled Hiyori model absent from the build tree");
  Harness h;
  if (!h.ready)
    SKIP_NO_DEVICE();
  const nx::vfs::MountId bundled =
      nx::vfs::mount("/",
                     nx::vfs::make_host_device(nx::fs::path_view(
                         nx::string_view(NX_LIVE2D_BUNDLED_DIR))),
                     100);
  REQUIRE(bundled.valid());

  const scene::SceneId id = h.engine->scenes().create_preview();
  scene::Scene &preview = *h.engine->scenes().find(id);
  const scene::Entity e = preview.create_node("model");
  preview.registry().emplace<Live2DModel>(
      e, Live2DModel{.model = nx::string(MODEL)});
  for (u32 frame = 0; frame < 3000; ++frame) {
    const Live2DRuntime *const runtime =
        preview.registry().try_get<Live2DRuntime>(e);
    if (runtime != nullptr && runtime->ready())
      break;
    h.engine->on_tick(h.platform, 1.0 / 60.0);
    nx::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  const rt::WindowId window =
      h.engine->windows().open({.title = "preview", .width = 64, .height = 64});
  REQUIRE(window.valid());
  REQUIRE(h.engine->windows().set_frame(window, WindowFrame::Preview));
  // Hiyori is a couple of units tall about the origin.
  REQUIRE(h.engine->bind_layer_view(window, PREVIEW_LAYER, id,
                                    {.eye = {0.f, 0.f}, .ortho_height = 4.f}));
  usize seen = 0;
  for (u32 attempt = 0; attempt < 10 && seen < 40u; ++attempt) {
    const std::optional<FrameCapture> image = capture(h, window);
    REQUIRE(image.has_value());
    seen = drawn(*image);
  }
  CHECK(seen >= 40u);
  h.engine->windows().close(window);
  nx::vfs::unmount(bundled);
}

#if NX_WITH_EDITOR
TEST_CASE("live2d: an asset preview lists Hiyori's motions and expressions "
          "and plays the ones chosen") {
  constexpr nx::string_view MODEL = "/live2d/Hiyori.model3.json";
  constexpr nx::string_view EXPRESSIVE =
      "/live2d/Hiyori.expression.model3.json";
  if (!nx::fs::exists(
          nx::fs::path_view(nx::string(nx::string_view(NX_LIVE2D_BUNDLED_DIR)) +
                            nx::string(EXPRESSIVE))))
    SKIP("bundled Hiyori model absent from the build tree");
  Harness h;
  if (!h.ready)
    SKIP_NO_DEVICE();
  const nx::vfs::MountId bundled =
      nx::vfs::mount("/",
                     nx::vfs::make_host_device(nx::fs::path_view(
                         nx::string_view(NX_LIVE2D_BUNDLED_DIR))),
                     100);
  REQUIRE(bundled.valid());
  AssetPreviews &previews = h.engine->editor().asset_previews();
  const rt::WindowId window =
      previews.open({.path = nx::string(MODEL), .size = {64.f, 64.f}});
  REQUIRE(window.valid());

  std::optional<AssetPreviews::Description> seen = settled(h, window);
  REQUIRE(seen.has_value());
  REQUIRE(seen->state.status == AssetPreviewState::Status::Shown);
  const AssetPreviewList *motions = list_named(seen->state, PREVIEW_MOTION);
  const AssetPreviewList *expressions =
      list_named(seen->state, PREVIEW_EXPRESSION);
  REQUIRE(motions != nullptr);
  REQUIRE(expressions != nullptr);
  REQUIRE(motions->values.size() >= 2u);
  CHECK(motions->values[0] == "Idle 1");
  CHECK(motions->values[1] == "Idle 2");
  // Nothing chosen plays the first motion.
  CHECK(motions->value == "Idle 1");
  // Hiyori has no expressions: none alone.
  REQUIRE(expressions->values.size() == 1u);
  CHECK(expressions->values[0].empty());
  const float2 extent = seen->state.hi - seen->state.lo;
  CHECK(extent.x > 0.f);
  CHECK(extent.y > 0.f);
  CHECK(previews.view_height(window) >= extent.y);

  AssetPreviewChoice second;
  second.set(PREVIEW_MOTION, "Idle 2");
  second.speed = 0.5f;
  REQUIRE(previews.set(window, MODEL, second));
  seen = previews.describe(window);
  REQUIRE(seen.has_value());
  motions = list_named(seen->state, PREVIEW_MOTION);
  REQUIRE(motions != nullptr);
  CHECK(motions->value == "Idle 2");
  CHECK(seen->speed == 0.5f);
  REQUIRE(seen->state.duration.has_value());
  CHECK(*seen->state.duration > 0.f);

  // Another model, an expression chosen while it loads.
  AssetPreviewChoice shut;
  shut.set(PREVIEW_EXPRESSION, "EyesShut");
  REQUIRE(previews.set(window, EXPRESSIVE, shut));
  seen = settled(h, window);
  REQUIRE(seen.has_value());
  REQUIRE(seen->state.status == AssetPreviewState::Status::Shown);
  expressions = list_named(seen->state, PREVIEW_EXPRESSION);
  REQUIRE(expressions != nullptr);
  REQUIRE(expressions->values.size() == 2u);
  CHECK(lists(*expressions, "EyesShut"));
  CHECK(expressions->value == "EyesShut");

  // None takes it away.
  AssetPreviewChoice none;
  none.set(PREVIEW_EXPRESSION, "");
  REQUIRE(previews.set(window, EXPRESSIVE, none));
  seen = previews.describe(window);
  REQUIRE(seen.has_value());
  expressions = list_named(seen->state, PREVIEW_EXPRESSION);
  REQUIRE(expressions != nullptr);
  CHECK(expressions->value.empty());

  REQUIRE(previews.close(window));
  h.engine->on_tick(h.platform, 1.0 / 60.0);
  nx::vfs::unmount(bundled);
}

TEST_CASE("live2d: an asset preview holds the parameters and parts set over "
          "its motion and lets them go") {
  constexpr nx::string_view MODEL = "/live2d/Hiyori.model3.json";
  if (!nx::fs::exists(
          nx::fs::path_view(nx::string(nx::string_view(NX_LIVE2D_BUNDLED_DIR)) +
                            nx::string(MODEL))))
    SKIP("bundled Hiyori model absent from the build tree");
  Harness h;
  if (!h.ready)
    SKIP_NO_DEVICE();
  const nx::vfs::MountId bundled =
      nx::vfs::mount("/",
                     nx::vfs::make_host_device(nx::fs::path_view(
                         nx::string_view(NX_LIVE2D_BUNDLED_DIR))),
                     100);
  REQUIRE(bundled.valid());
  AssetPreviews &previews = h.engine->editor().asset_previews();
  const rt::WindowId window =
      previews.open({.path = nx::string(MODEL), .size = {160.f, 160.f}});
  REQUIRE(window.valid());
  std::optional<AssetPreviews::Description> seen = settled(h, window);
  REQUIRE(seen.has_value());
  REQUIRE(seen->state.status == AssetPreviewState::Status::Shown);
  const AssetPreviewSetting *const angle =
      setting_named(seen->state, "ParamAngleX");
  REQUIRE(angle != nullptr);
  CHECK(angle->group == PREVIEW_PARAMETERS);
  CHECK(angle->lo == nxtest::Approx(-30.f));
  CHECK(angle->hi == nxtest::Approx(30.f));
  const AssetPreviewSetting *const body =
      setting_named(seen->state, "PartBody");
  REQUIRE(body != nullptr);
  CHECK(body->group == PREVIEW_PARTS);
  CHECK(body->lo == 0.f);
  CHECK(body->hi == 1.f);
  CHECK(body->value == nxtest::Approx(1.f));

  // At speed 0 the motion stands still, so only what is held moves it.
  AssetPreviewChoice still;
  still.speed = 0.f;
  REQUIRE(previews.set(window, MODEL, still));
  const FrameCapture rest = settled_capture(h, window);
  CHECK(drawn(rest) > 100u);
  CHECK(differ(rest, settled_capture(h, window)) == 0u);

  AssetPreviewChoice turned = still;
  turned.set_setting("ParamAngleX", 30.f);
  turned.set_setting("ParamNoSuch", 1.f);
  REQUIRE(previews.set(window, MODEL, turned));
  CHECK(differ(rest, settled_capture(h, window)) > 30u);
  seen = previews.describe(window);
  REQUIRE(seen.has_value());
  CHECK(setting_named(seen->state, "ParamAngleX")->value ==
        nxtest::Approx(30.f));
  CHECK(setting_named(seen->state, "ParamNoSuch") == nullptr);

  // The part alone: the angle left out is let go.
  AssetPreviewChoice hidden = still;
  hidden.set_setting("PartBody", 0.f);
  REQUIRE(previews.set(window, MODEL, hidden));
  CHECK(differ(rest, settled_capture(h, window)) > 30u);
  seen = previews.describe(window);
  REQUIRE(seen.has_value());
  CHECK(setting_named(seen->state, "PartBody")->value == 0.f);
  CHECK(setting_named(seen->state, "ParamAngleX")->value !=
        nxtest::Approx(30.f));

  // None held returns it to its motion.
  AssetPreviewChoice reset = still;
  reset.settings.emplace();
  REQUIRE(previews.set(window, MODEL, reset));
  CHECK(differ(rest, settled_capture(h, window)) == 0u);
  seen = previews.describe(window);
  REQUIRE(seen.has_value());
  CHECK(setting_named(seen->state, "PartBody")->value == nxtest::Approx(1.f));

  REQUIRE(previews.close(window));
  h.engine->on_tick(h.platform, 1.0 / 60.0);
  nx::vfs::unmount(bundled);
}

namespace {

/// Puts the pointer over @p window at @p at, a pixel, or takes it away.
void point_at(Harness &h, const rt::WindowId window,
              const std::optional<float2> at) {
  if (!at.has_value()) {
    h.platform.input().handle_event(
        rt::Event(rt::EventType::MouseLeave, window));
    return;
  }
  h.platform.input().handle_event(rt::Event(rt::EventType::MouseEnter, window));
  rt::Event move(rt::EventType::MouseMove, window);
  move.mouse_move.x = at->x;
  move.mouse_move.y = at->y;
  h.platform.input().handle_event(move);
}

} // namespace

TEST_CASE("live2d: an asset preview looks toward the pointer, names the hit "
          "area under it and switches what moves the model by itself") {
  constexpr nx::string_view MODEL = "/live2d/Hiyori.model3.json";
  if (!nx::fs::exists(
          nx::fs::path_view(nx::string(nx::string_view(NX_LIVE2D_BUNDLED_DIR)) +
                            nx::string(MODEL))))
    SKIP("bundled Hiyori model absent from the build tree");
  Harness h;
  if (!h.ready)
    SKIP_NO_DEVICE();
  const nx::vfs::MountId bundled =
      nx::vfs::mount("/",
                     nx::vfs::make_host_device(nx::fs::path_view(
                         nx::string_view(NX_LIVE2D_BUNDLED_DIR))),
                     100);
  REQUIRE(bundled.valid());
  AssetPreviews &previews = h.engine->editor().asset_previews();
  const rt::WindowId window =
      previews.open({.path = nx::string(MODEL), .size = {160.f, 160.f}});
  REQUIRE(window.valid());
  std::optional<AssetPreviews::Description> seen = settled(h, window);
  REQUIRE(seen.has_value());
  REQUIRE(seen->state.status == AssetPreviewState::Status::Shown);
  for (const nx::string_view name :
       {PREVIEW_LOOK, PREVIEW_BLINK, PREVIEW_BREATHE, PREVIEW_PHYSICS}) {
    const AssetPreviewSetting *const toggle = setting_named(seen->state, name);
    REQUIRE(toggle != nullptr);
    CHECK(toggle->toggle);
    CHECK(toggle->group.empty());
  }
  CHECK(setting_named(seen->state, PREVIEW_MOUTH)->value == 0.f);
  CHECK(seen->offers == AssetPreviewOverlays{nx::string(PREVIEW_HIT_AREAS)});

  AssetPreviewChoice still;
  still.speed = 0.f;
  REQUIRE(previews.set(window, MODEL, still));
  const FrameCapture rest = settled_capture(h, window);
  CHECK(drawn(rest) > 100u);

  // Somewhere down its middle is its body; its corner is nothing.
  bool named = false;
  for (f32 y = 16.f; y < 160.f && !named; y += 8.f) {
    point_at(h, window, float2(80.f, y));
    h.engine->on_tick(h.platform, 1.0 / 60.0);
    named = previews.describe(window)->under == "Body";
  }
  CHECK(named);
  point_at(h, window, float2(2.f, 2.f));
  h.engine->on_tick(h.platform, 1.0 / 60.0);
  CHECK(previews.describe(window)->under.empty());

  // It looks toward the pointer, and ahead once it leaves.
  point_at(h, window, float2(158.f, 2.f));
  CHECK(differ(rest, settled_capture(h, window)) > 30u);
  point_at(h, window, std::nullopt);
  CHECK(differ(rest, settled_capture(h, window)) == 0u);

  AssetPreviewChoice ahead = still;
  ahead.set_setting(PREVIEW_LOOK, 0.f);
  ahead.set_setting(PREVIEW_MOUTH, 1.f);
  REQUIRE(previews.set(window, MODEL, ahead));
  const FrameCapture open = settled_capture(h, window);
  point_at(h, window, float2(158.f, 2.f));
  CHECK(differ(open, settled_capture(h, window)) == 0u);
  seen = previews.describe(window);
  REQUIRE(seen.has_value());
  CHECK(setting_named(seen->state, PREVIEW_LOOK)->value == 0.f);
  CHECK(setting_named(seen->state, PREVIEW_MOUTH)->value == 1.f);

  // The hit areas' rectangles draw over it.
  AssetPreviewChoice boxed = ahead;
  boxed.overlays.push_back(nx::string(PREVIEW_HIT_AREAS));
  REQUIRE(previews.set(window, MODEL, boxed));
  CHECK(differ(open, settled_capture(h, window)) > 30u);

  // Over a colour the model still draws, the colour round it; at a scale
  // smaller than the one that fits it, it draws smaller.
  AssetPreviewChoice behind = ahead;
  behind.background = float3(0.f, 0.f, 1.f);
  REQUIRE(previews.set(window, MODEL, behind));
  const auto off_blue = [](const FrameCapture &image) {
    usize count = 0;
    for (usize i = 0; i + 3 < image.pixels.size(); i += 4)
      count += image.pixels[i] > 40u || image.pixels[i + 1] > 40u ||
                       image.pixels[i + 2] < 200u
                   ? 1u
                   : 0u;
    return count;
  };
  const FrameCapture blue = settled_capture(h, window);
  CHECK(blue.pixels[2] > 200u);
  CHECK(blue.pixels[0] < 40u);
  const usize fitted = off_blue(blue);
  CHECK(fitted > 100u);
  behind.pixels_per_unit = 160.f / (previews.view_height(window) * 2.f);
  REQUIRE(previews.set(window, MODEL, behind));
  const usize halved = off_blue(settled_capture(h, window));
  CHECK(halved > 50u);
  CHECK(halved * 2u < fitted);

  REQUIRE(previews.close(window));
  h.engine->on_tick(h.platform, 1.0 / 60.0);
  nx::vfs::unmount(bundled);
}

TEST_CASE("live2d: an asset preview speaks a chosen audio event over and "
          "over, and stops it when another is chosen or the preview goes") {
  constexpr nx::string_view MODEL = "/live2d/Hiyori.model3.json";
  if (!nx::fs::exists(
          nx::fs::path_view(nx::string(nx::string_view(NX_LIVE2D_BUNDLED_DIR)) +
                            nx::string(MODEL))))
    SKIP("bundled Hiyori model absent from the build tree");
  Harness h;
  if (!h.ready)
    SKIP_NO_DEVICE();
  const nx::vfs::MountId bundled =
      nx::vfs::mount("/",
                     nx::vfs::make_host_device(nx::fs::path_view(
                         nx::string_view(NX_LIVE2D_BUNDLED_DIR))),
                     100);
  REQUIRE(bundled.valid());

  nx::vector<nx::string> events{nx::string("greet"), nx::string("laugh")};
  nx::vector<nx::string> played;
  nx::vector<u32> stopped;
  u32 next = 7;
  const PreviewSpeech speech{
      .events = PreviewSpeech::Events([&](nx::vector<nx::string> &out) {
        for (const nx::string &event : events)
          out.push_back(event);
      }),
      .play = PreviewSpeech::Play([&](const nx::string_view event) {
        played.push_back(nx::string(event));
        return event == "mute" ? 0u : next++;
      }),
      .stop = PreviewSpeech::Stop(
          [&](const u32 voice) { stopped.push_back(voice); })};
  const AssetPreviewKind kind = asset_preview_kind(speech);

  const scene::SceneId id = h.engine->scenes().create_preview();
  scene::Scene &held = *h.engine->scenes().find(id);
  const scene::Entity e = kind.spawn(held, MODEL);
  AssetPreviewState state;
  for (u32 frame = 0;
       frame < 3000 && state.status != AssetPreviewState::Status::Shown;
       ++frame) {
    h.engine->on_tick(h.platform, 1.0 / 60.0);
    state = {};
    kind.describe(held, e, state);
    nx::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  REQUIRE(state.status == AssetPreviewState::Status::Shown);
  const AssetPreviewList *voices = list_named(state, PREVIEW_VOICE);
  REQUIRE(voices != nullptr);
  CHECK(voices->values.size() == 3u);
  CHECK(lists(*voices, ""));
  CHECK(lists(*voices, "laugh"));
  CHECK(voices->value.empty());
  Live2DModel &model = held.registry().get<Live2DModel>(e);

  AssetPreviewChoice greet;
  greet.set(PREVIEW_VOICE, "greet");
  kind.apply(held, e, greet);
  CHECK(played == nx::vector<nx::string>{nx::string("greet")});
  CHECK(model.voice == 7u);
  kind.apply(held, e, greet);
  CHECK(played.size() == 1u);
  state = {};
  kind.describe(held, e, state);
  voices = list_named(state, PREVIEW_VOICE);
  REQUIRE(voices != nullptr);
  CHECK(voices->value == "greet");

  // Once it ends it speaks again; a preview not speaking is left alone.
  CHECK(speak_previews(held.registry(), speech) == 0u);
  model.voice = 0;
  CHECK(speak_previews(held.registry(), speech) == 1u);
  CHECK(played.back() == "greet");
  CHECK(model.voice == 8u);

  AssetPreviewChoice laugh;
  laugh.set(PREVIEW_VOICE, "laugh");
  kind.apply(held, e, laugh);
  CHECK(stopped == nx::vector<u32>{8u});
  CHECK(played.back() == "laugh");
  CHECK(model.voice == 9u);

  // One that cannot be spoken is let go, and nothing speaks after.
  AssetPreviewChoice mute;
  mute.set(PREVIEW_VOICE, "mute");
  kind.apply(held, e, mute);
  CHECK(stopped.back() == 9u);
  CHECK(model.voice == 0u);
  state = {};
  kind.describe(held, e, state);
  CHECK(list_named(state, PREVIEW_VOICE)->value.empty());
  CHECK(speak_previews(held.registry(), speech) == 0u);
  CHECK(played.size() == 4u);

  kind.apply(held, e, greet);
  CHECK(model.voice == 10u);
  AssetPreviewChoice quiet;
  quiet.set(PREVIEW_VOICE, "");
  kind.apply(held, e, quiet);
  CHECK(stopped.back() == 10u);
  CHECK(model.voice == 0u);
  CHECK(played.size() == 5u);

  kind.apply(held, e, greet);
  REQUIRE(model.voice == 11u);
  kind.despawn(held, e);
  CHECK(stopped.back() == 11u);
  CHECK(model.voice == 0u);

  // A game with no events offers none.
  events.clear();
  state = {};
  kind.describe(held, e, state);
  CHECK(list_named(state, PREVIEW_VOICE) == nullptr);
  REQUIRE(h.engine->scenes().destroy(id));
  h.engine->on_tick(h.platform, 1.0 / 60.0);
  nx::vfs::unmount(bundled);
}
#endif
