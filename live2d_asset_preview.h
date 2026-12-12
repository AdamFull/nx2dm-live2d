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

/// Previews `.model3.json` models (docs/systems/editor.md, "Asset
/// previews"): their motions and expressions to choose, and their
/// parameters and parts to hold.
[[nodiscard]] nxe::AssetPreviewKind asset_preview_kind();

} // namespace nxm::live2d
#endif
