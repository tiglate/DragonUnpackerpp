// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/OofTextures.h"

#include "Core/OutrageGraphics.h"

#include <algorithm>
#include <cctype>
#include <memory>

namespace Dup::Core
{
namespace
{
auto LowerName(std::string name) -> std::string
{
    std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return name;
}
} // namespace

auto MakeTextureResolver(const Dudi7::IArchive &archive, ArchiveNames &names) -> OofTextureResolver
{
    if (!names.Built)
    {
        names.Built = true;
        for (std::int64_t i = 0; i < archive.GetEntryCount(); ++i)
        {
            auto name = archive.GetEntry(i).Name;
            const auto slash = name.find_last_of("/\\");
            names.ByName.emplace(LowerName(slash == std::string::npos ? name : name.substr(slash + 1)), i);
        }
    }
    auto cache = std::make_shared<std::unordered_map<std::string, std::shared_ptr<const DecodedImage>>>();
    return [&archive, &names, cache](const std::string &name) -> std::shared_ptr<const DecodedImage> {
        const auto key = LowerName(name);
        if (const auto found = cache->find(key); found != cache->end())
        {
            return found->second;
        }
        std::shared_ptr<const DecodedImage> image;
        for (const char *suffix : {".ogf", ".oaf"})
        {
            const auto entry = names.ByName.find(key + suffix);
            if (entry == names.ByName.end())
            {
                continue;
            }
            try
            {
                const auto bytes = archive.ExtractToMemory(entry->second, 16U * 1024 * 1024);
                if (suffix[1] == 'o' && suffix[2] == 'g')
                {
                    if (auto ogf = DecodeOgf(bytes))
                    {
                        image = std::make_shared<const DecodedImage>(std::move(ogf->Levels.front()));
                    }
                }
                else if (auto oaf = DecodeOaf(bytes))
                {
                    image = std::make_shared<const DecodedImage>(std::move(oaf->Frames.front().Levels.front()));
                }
            }
            catch (const std::exception &)
            {
                // an unreadable texture is a missing one
            }
            if (image != nullptr)
            {
                break;
            }
        }
        cache->emplace(key, image);
        return image;
    };
}
} // namespace Dup::Core
