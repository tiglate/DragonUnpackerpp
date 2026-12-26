// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include <string>

namespace Dup::Core
{
struct OofScene;

/// Self-contained glTF 2.0 with all authored subobjects, geometry, materials and
/// resolved textures. Animated nodes use sampled OOF poses on the Viewer's
/// normalized four-second timeline; source track metadata is retained in extras.
/// Returns an empty string for invalid models or exports exceeding the limits.
[[nodiscard]] auto ExportOofGltf(const OofScene &scene) -> std::string;
} // namespace Dup::Core
