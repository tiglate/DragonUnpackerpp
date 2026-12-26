// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include "Core/RigModel.h"
#include "Dudi7/Driver.h"

#include <map>
#include <string_view>

namespace Dup::Core
{
class ArchiveSource;

[[nodiscard]] auto IsSinModelEntry(std::string_view name) -> bool;

/// Resolves SiN model parts in the selected archive, then in sibling SiN PAKs
/// and the base game's PAKs when opened from CTF or Wages of SiN. A model file outside
/// the archives uses the files of its folder.
class SinArchiveModels
{
  public:
    explicit SinArchiveModels(const Dudi7::IArchive &archive, const ArchiveSource *source = nullptr);
    [[nodiscard]] auto Load(std::int64_t index, std::size_t byteLimit) const -> std::optional<RigScene>;

  private:
    struct Clip
    {
        std::string Path;
        std::string Name;
    };
    struct Definition
    {
        std::vector<std::string> Meshes;
        std::vector<Clip> Clips;
        std::string Skin;
    };
    struct Entry
    {
        const Dudi7::IArchive *Archive;
        std::int64_t Index;
    };

    const Dudi7::IArchive &_archive;
    std::vector<std::unique_ptr<Dudi7::IArchive>> _fallbackArchives;
    std::map<std::string, Entry, std::less<>> _entries;
    std::vector<Definition> _definitions;
};
} // namespace Dup::Core
