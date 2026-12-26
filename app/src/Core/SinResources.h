// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include "Core/OofRender.h"
#include "Dudi7/IArchive.h"

namespace Dup::Core
{
class ArchiveSource;

/// Finds the pictures (TGA and SWL) of SiN by their full path in the archive, then in pak1.sin and pak0.sin beside it and in
/// those of the base game. The archive must outlive the resolver; without a source only the archive is searched.
[[nodiscard]] auto MakeSinImageResolver(const Dudi7::IArchive &archive, const ArchiveSource *source) -> OofTextureResolver;
} // namespace Dup::Core
