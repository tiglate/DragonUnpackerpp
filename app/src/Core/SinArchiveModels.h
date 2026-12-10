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
[[nodiscard]] auto IsSinModelEntry(std::string_view name) -> bool;

/// Resolves SiN model parts within one open archive. Keep one instance per archive handle.
class SinArchiveModels
{
  public:
    explicit SinArchiveModels(const Dudi7::IArchive &archive);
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

    const Dudi7::IArchive &_archive;
    std::map<std::string, std::int64_t, std::less<>> _entries;
    std::vector<Definition> _definitions;
};
} // namespace Dup::Core
