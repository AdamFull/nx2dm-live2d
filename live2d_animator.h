#pragma once

#include "live2d/live2d_assets.h"

#include <span>

namespace nxm::live2d {

/// How long a change of expression weight takes to go all the way.
inline constexpr f32 EXPRESSION_WEIGHT_SECONDS = 0.5f;

/// How quickly the model turns to where it is asked to look: the time for
/// about two thirds of the way.
inline constexpr f32 LOOK_SECONDS = 0.15f;

class Animator {
public:
  /// A parameter's value or a part's opacity held over what drives it, by
  /// the parameter's or part's Cubism id.
  struct Held {
    nx::string id;
    f32 value = 0.f;
  };

  Animator() = default;
  explicit Animator(ModelAsset &asset) noexcept : m_asset(&asset) {}

  void bind(ModelAsset *asset) noexcept { m_asset = asset; }
  [[nodiscard]] ModelAsset *asset() const noexcept { return m_asset; }

  bool play(nx::string_view group, i32 index, bool loop = false,
            f32 fade_seconds = -1.f);
  [[nodiscard]] bool motion_duration(nx::string_view group, i32 index,
                                     f32 &duration) const;

  bool set_expression(nx::string_view name);
  /// How strongly the expression shows, from 0 (not at all) to 1, eased
  /// there over @p ease seconds of updates.
  void set_expression_weight(f32 weight,
                             f32 ease = EXPRESSION_WEIGHT_SECONDS) noexcept;
  [[nodiscard]] f32 expression_weight() const noexcept {
    return m_expression_weight;
  }

  void update(f32 dt);

  bool set_parameter(nx::string_view id, f32 value);
  [[nodiscard]] f32 parameter(nx::string_view id) const;

  /// Holds @p parameters, within their bounds, and @p parts' opacities over
  /// what motions, expressions, the look, physics and the pose set, until
  /// held again; an id the model lacks is left out. A part let go returns to
  /// the opacity it had when first held.
  void hold(std::span<const Held> parameters, std::span<const Held> parts);
  [[nodiscard]] nx::vector<Held> held_parameters() const;
  [[nodiscard]] nx::vector<Held> held_parts() const;

  void refresh();

  void set_blinking(bool on) noexcept { m_blinking = on; }
  [[nodiscard]] bool blinking() const noexcept { return m_blinking; }

  void set_breathing(bool on) noexcept { m_breathing = on; }
  [[nodiscard]] bool breathing() const noexcept { return m_breathing; }
  /// Whether the model's physics swing what they drive, for a model that
  /// has them.
  void set_physics(bool on) noexcept { m_physics = on; }
  [[nodiscard]] bool physics() const noexcept { return m_physics; }

  void set_mouth(f32 amount) noexcept { m_mouth = nx::clamp(amount, 0.f, 1.f); }
  /// Where the model looks, from -1 to 1 across and up, 0 straight ahead;
  /// it turns its head, body and eyes there over LOOK_SECONDS. @p eased
  /// false turns it there at once.
  void set_look(f32 x, f32 y, bool eased = true) noexcept;
  /// How far the model leans, from -1 to 1 across and up, on top of where
  /// it looks: head and body tilted and turned that way, at once. A game
  /// moves it frame by frame, as for a sway.
  void set_lean(f32 x, f32 y) noexcept;
  [[nodiscard]] f32 look_x() const noexcept { return m_look_x; }
  [[nodiscard]] f32 look_y() const noexcept { return m_look_y; }
  [[nodiscard]] f32 mouth() const noexcept { return m_mouth; }

  [[nodiscard]] bool motion_finished() const noexcept;
  [[nodiscard]] f32 elapsed() const noexcept { return m_elapsed; }
  /// Seconds since the motion playing started, as update() counts them.
  [[nodiscard]] f32 motion_time() const noexcept {
    return m_elapsed - m_motion_start;
  }
  [[nodiscard]] nx::string_view motion_group() const noexcept {
    return m_motion_group.view();
  }
  [[nodiscard]] i32 motion_index() const noexcept { return m_motion_index; }
  [[nodiscard]] bool motion_loop() const noexcept { return m_motion_loop; }
  [[nodiscard]] nx::string_view expression() const noexcept {
    return m_expression.view();
  }

private:
  struct Holding {
    Held held;
    i32 index = 0;
    /// A part's opacity before it was held.
    f32 before = 1.f;
  };

  ModelAsset *m_asset = nullptr;
  nx::vector<Holding> m_held_parameters;
  nx::vector<Holding> m_held_parts;
  nx::string m_expression;
  f32 m_expression_weight = 1.f;
  f32 m_expression_target = 1.f;
  f32 m_expression_ease = 0.f;
  /// The parameters as they were before the expression, while it shows at
  /// less than full weight.
  nx::vector<f32> m_unexpressed;
  nx::string m_motion_group;
  i32 m_motion_index = 0;
  bool m_motion_loop = false;
  f32 m_elapsed = 0.f;
  f32 m_motion_start = 0.f;
  f32 m_mouth = 0.f;
  f32 m_look_x = 0.f;
  f32 m_look_y = 0.f;
  f32 m_look_target_x = 0.f;
  f32 m_look_target_y = 0.f;
  f32 m_lean_x = 0.f;
  f32 m_lean_y = 0.f;
  bool m_blinking = false;
  bool m_breathing = false;
  bool m_physics = true;
};

/// Axis-aligned bounds of every visible drawable, in model units.
struct Bounds {
  f32 min_x = 0.f;
  f32 min_y = 0.f;
  f32 max_x = 0.f;
  f32 max_y = 0.f;

  [[nodiscard]] bool valid() const noexcept {
    return max_x > min_x && max_y > min_y;
  }
};

[[nodiscard]] Bounds visible_bounds(const ModelAsset &asset) noexcept;

void read_vertices(const ModelAsset &asset, nx::vector<f32> &out);

void read_parameters(const ModelAsset &asset, nx::vector<f32> &out);

[[nodiscard]] f32 uv_agreement(const ModelAsset &asset) noexcept;

}
