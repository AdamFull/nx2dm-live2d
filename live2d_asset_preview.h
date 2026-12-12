#pragma once

#if NX_WITH_EDITOR
#include "app/debug/asset_previews.h"

namespace nxm::live2d {

/// The list of a Live2D preview's motions, shown as "Group N" with N from 1,
/// and of its expressions, an empty value for none.
inline constexpr nx::string_view PREVIEW_MOTION = "motion";
inline constexpr nx::string_view PREVIEW_EXPRESSION = "expression";
/// The groups of a Live2D preview's settings: each parameter by its id,
/// within its bounds, and each part's opacity by its id, from 0 to 1. One
/// set is held over what moves it until a choice leaves it out.
inline constexpr nx::string_view PREVIEW_PARAMETERS = "parameters";
inline constexpr nx::string_view PREVIEW_PARTS = "parts";
/// A Live2D preview's switches and number apart from those groups: whether
/// the model looks toward the pointer over the preview, blinks, breathes and
/// swings by its physics (offered only for a model that has them), and how
/// open its mouth is, from 0 to 1.
inline constexpr nx::string_view PREVIEW_LOOK = "look";
inline constexpr nx::string_view PREVIEW_BLINK = "blink";
inline constexpr nx::string_view PREVIEW_BREATHE = "breathe";
inline constexpr nx::string_view PREVIEW_PHYSICS = "physics";
inline constexpr nx::string_view PREVIEW_MOUTH = "mouth";
/// The overlay of the rectangle each hit area spans, as a tap tests it.
inline constexpr nx::string_view PREVIEW_HIT_AREAS = "hit areas";

/// Previews `.model3.json` models (docs/systems/editor.md, "Asset
/// previews"): their motions and expressions to choose, their parameters
/// and parts to hold, what drives them by itself to switch, and the hit
/// areas under the pointer named.
[[nodiscard]] nxe::AssetPreviewKind asset_preview_kind();

} // namespace nxm::live2d
#endif
