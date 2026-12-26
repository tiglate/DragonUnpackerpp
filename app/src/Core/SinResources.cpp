// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/SinResources.h"

#include "Core/ArchiveSource.h"
#include "Core/TextureConverters.h"
#include "Core/TgaDecoder.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Dup::Core
{
namespace
{
constexpr std::size_t MaxImageBytes = 64U * 1024 * 1024;

auto LowerName(std::string name) -> std::string
{
    std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return name;
}
} // namespace

auto MakeSinImageResolver(const Dudi7::IArchive &archive, const ArchiveSource *source) -> OofTextureResolver
{
    struct Lookup
    {
        std::vector<std::unique_ptr<Dudi7::IArchive>> Companions;
        std::unordered_map<std::string, std::pair<const Dudi7::IArchive *, std::int64_t>> Entries;
        std::unordered_map<std::string, std::weak_ptr<const DecodedImage>> Images; // still used by a preview
    };
    auto lookup = std::make_shared<Lookup>();
    const auto indexArchive = [&](const Dudi7::IArchive &pak) {
        for (std::int64_t i = 0; i < pak.GetEntryCount(); ++i)
        {
            auto name = LowerName(pak.GetEntry(i).Name);
            std::replace(name.begin(), name.end(), '\\', '/');
            lookup->Entries.emplace(std::move(name), std::pair{&pak, i});
        }
    };
    indexArchive(archive);
    const auto path = source != nullptr ? source->GetPath() : std::filesystem::path{};
    if (!path.empty())
    {
        const auto folder = path.parent_path();
        std::vector<std::filesystem::path> directories{folder};
        // Loose SDK files may sit several levels below the installation root.
        for (auto ancestor = folder; !ancestor.empty();)
        {
            std::error_code error;
            if (std::filesystem::is_regular_file(ancestor / "base" / "pak0.sin", error))
            {
                if (ancestor / "base" != folder)
                    directories.push_back(ancestor / "base");
                break;
            }
            const auto parent = ancestor.parent_path();
            if (parent == ancestor)
                break;
            ancestor = parent;
        }
        for (const auto &directory : directories)
            for (const auto *name : {"pak1.sin", "pak0.sin"})
            {
                const auto companion = directory / name;
                std::error_code pathError;
                if (companion == path || !std::filesystem::is_regular_file(companion, pathError))
                    continue;
                try
                {
                    if (auto pak = source->OpenFile(companion))
                    {
                        indexArchive(*pak);
                        lookup->Companions.push_back(std::move(pak));
                    }
                }
                catch (const std::exception &error)
                {
                    spdlog::debug("Cannot open SiN companion {}: {}", companion.string(), error.what());
                }
            }
    }
    return [lookup](const std::string &name) -> std::shared_ptr<const DecodedImage> {
        const auto key = LowerName(name);
        const auto entry = lookup->Entries.find(key);
        if (entry == lookup->Entries.end())
            return {};
        auto &known = lookup->Images[key];
        if (auto image = known.lock())
            return image;
        try
        {
            const auto &[pak, index] = entry->second;
            const auto bytes = pak->ExtractToMemory(index, MaxImageBytes);
            std::shared_ptr<const DecodedImage> picture;
            if (key.ends_with(".swl"))
            {
                if (auto wall = DecodeSinWallTexture(bytes))
                    picture = std::make_shared<const DecodedImage>(std::move(wall->Levels.front()));
            }
            else if (auto image = DecodeTga(bytes))
                picture = std::make_shared<const DecodedImage>(std::move(*image));
            known = picture;
            return picture;
        }
        catch (const std::exception &error)
        {
            spdlog::debug("Cannot decode SiN image {}: {}", name, error.what());
        }
        return {};
    };
}
} // namespace Dup::Core
