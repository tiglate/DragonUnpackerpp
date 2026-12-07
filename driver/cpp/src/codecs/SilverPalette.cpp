// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "SilverPalette.h"

#include "PathUtil.h"
#include "Reader.h"

namespace Dud
{
auto LoadSilverPalette(const std::string &path) -> SilverPalette
{
    SilverPalette palette{};
    auto directory = std::filesystem::absolute(PathOf(path)).parent_path();
    while (!directory.empty())
    {
        const auto candidate = Utf8Of(directory / "fixed.pal");
        if (FileExists(candidate))
        {
            Reader file(candidate);
            if (file.Size() == static_cast<int64_t>(palette.Colors.size()))
            {
                file.ReadBuffer(palette.Colors.data(), palette.Colors.size());
                std::fill_n(palette.Colors.begin(), 3, 0); // 0x4ceb10 clears the first palette entry.
                palette.FromGame = true;
                return palette;
            }
        }
        const auto parent = directory.parent_path();
        if (parent == directory)
            break;
        directory = parent;
    }
    for (size_t i = 0; i < 256; ++i)
        std::fill_n(palette.Colors.begin() + i * 3, 3, static_cast<uint8_t>(i));
    return palette;
}
} // namespace Dud
