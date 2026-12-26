// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include "Core/OofRender.h"
#include "Dudi7/IArchive.h"

#include <cstdint>
#include <string>
#include <unordered_map>

namespace Dup::Core
{
/// The entries of the archive by file name (lower case), built when a model needs its textures.
struct ArchiveNames
{
    bool Built{false};
    std::unordered_map<std::string, std::int64_t> ByName;
};

/// The picture of a texture of a model: the engine looks for a game texture whose bitmap is "name.OGF" (the material database
/// is not read here), so the entry of that name is used, or an OAF animation (its first frame).
/// Both the archive and the names must outlive the resolver.
[[nodiscard]] auto MakeTextureResolver(const Dudi7::IArchive &archive, ArchiveNames &names) -> OofTextureResolver;
} // namespace Dup::Core
