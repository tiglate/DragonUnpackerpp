// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include "Core/Converters.h"
#include "Core/OofRender.h"
#include "Core/OofTextures.h"
#include "Core/SinArchiveModels.h"
#include "Dudi7/IArchive.h"

#include <memory>
#include <string_view>

namespace Dup::Core
{
/// Turns the models (.sbm, .sam) and maps (.bsp) of SiN and the models of Descent 3 (.oof) into self-contained glTF
/// files during an extraction, with the parts and textures of the other entries. The indexes of the archive are made once, for the first entry that needs them.
class SceneConverter
{
  public:
    SceneConverter(const Dudi7::IArchive &archive, const ArchiveSource *source) : _archive(archive), _source(source)
    {
    }

    [[nodiscard]] static auto Handles(std::string_view name) -> bool;
    /// nullopt when the entry is not one of these formats or lacks a part: it is extracted as it is.
    [[nodiscard]] auto Convert(std::int64_t entry, std::size_t byteLimit) -> std::optional<ConvertedFile>;

  private:
    const Dudi7::IArchive &_archive;
    const ArchiveSource *_source;
    std::unique_ptr<SinArchiveModels> _models;
    OofTextureResolver _images; // of SiN
    ArchiveNames _names;
    OofTextureResolver _oofTextures;
};
} // namespace Dup::Core
