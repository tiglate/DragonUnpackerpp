// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include <string>

namespace Dup::Core
{
struct RigScene;

/// The sampled pose as Wavefront OBJ with UVs. Returns empty on invalid or oversized input.
[[nodiscard]] auto ExportSinObj(const RigScene &scene, double seconds) -> std::string;

/// Self-contained glTF 2.0 with the skin and timed vertex morph targets when available.
/// Returns empty on invalid or oversized input.
[[nodiscard]] auto ExportSinGltf(const RigScene &scene) -> std::string;
} // namespace Dup::Core
