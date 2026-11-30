#pragma once

#if NX_WITH_EDITOR
#include "app/debug/asset_previews.h"

namespace nxm::live2d {

/// The list of a Live2D preview's motions, shown as "Group N" with N from 1,
/// and of its expressions, an empty value for none.
inline constexpr nx::string_view PREVIEW_MOTION = "motion";
inline constexpr nx::string_view PREVIEW_EXPRESSION = "expression";

/// Previews `.model3.json` models (docs/systems/editor.md, "Asset
/// previews"): their motions and expressions to choose.
[[nodiscard]] nxe::AssetPreviewKind asset_preview_kind();

} // namespace nxm::live2d
#endif
