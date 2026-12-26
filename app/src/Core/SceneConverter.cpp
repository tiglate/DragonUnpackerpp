// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Core/SceneConverter.h"

#include "Core/OofExport.h"
#include "Core/OutrageModel.h"
#include "Core/SinBsp.h"
#include "Core/SinBspScene.h"
#include "Core/SinExport.h"
#include "Core/SinResources.h"

#include <cstring>

namespace Dup::Core
{
namespace
{
auto HasExtension(std::string_view name, std::string_view wanted) -> bool
{
    if (name.size() < 4)
        return false;
    std::string extension(name.substr(name.size() - 4));
    for (auto &c : extension)
        c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    return extension == wanted;
}
} // namespace

auto SceneConverter::Handles(std::string_view name) -> bool
{
    return IsSinModelEntry(name) || HasExtension(name, ".bsp") || HasExtension(name, ".oof");
}

auto SceneConverter::Convert(std::int64_t entry, std::size_t byteLimit) -> std::optional<ConvertedFile>
{
    std::string text;
    const auto name = _archive.GetEntry(entry).Name;
    if (HasExtension(name, ".oof"))
    {
        auto model = ParseOof(_archive.ExtractToMemory(entry, byteLimit));
        if (!model)
            return std::nullopt;
        if (!_oofTextures)
            _oofTextures = MakeTextureResolver(_archive, _names);
        if (const auto scene = MakeOofScene(std::make_shared<const OofModel>(std::move(*model)), _oofTextures))
            text = ExportOofGltf(*scene);
    }
    else if (HasExtension(name, ".bsp"))
    {
        const auto bytes = _archive.ExtractToMemory(entry, byteLimit);
        if (!IsSinBsp(bytes)) // the maps of the other games
            return std::nullopt;
        if (!_images)
            _images = MakeSinImageResolver(_archive, _source);
        if (const auto scene = DecodeSinBspScene(bytes, _images))
            text = ExportSinBspGltf(*scene);
    }
    else
    {
        if (!_models)
            _models = std::make_unique<SinArchiveModels>(_archive, _source);
        if (const auto scene = _models->Load(entry, byteLimit))
            text = ExportSinGltf(*scene);
    }
    if (text.empty())
        return std::nullopt;
    std::vector<std::byte> data(text.size());
    std::memcpy(data.data(), text.data(), text.size());
    return ConvertedFile{"gltf", std::move(data)};
}
} // namespace Dup::Core
