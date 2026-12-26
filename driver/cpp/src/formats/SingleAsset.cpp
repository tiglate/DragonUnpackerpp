// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "PathUtil.h"
#include "Registry.h"

#include <algorithm>
#include <array>

namespace Dud
{
namespace
{
// Present a standalone resource to the same Viewer and extraction paths as an
// archive member. Format-specific decoding remains in the Viewer.
class SingleAssetArchive : public Archive
{
  public:
    static auto RequiresExtension() -> bool { return true; }

    static auto Check(Reader &stream) -> bool
    {
        std::array<std::uint8_t, 4096> bytes{};
        stream.Seek(0);
        const auto read = stream.Read(bytes.data(), bytes.size());
        const std::string_view head(reinterpret_cast<const char *>(bytes.data()), read);
        const auto extension = ToLower(ExtensionOf(stream.Path()));
        const auto u16 = [&](std::size_t at) { return unsigned(bytes[at]) | (unsigned(bytes[at + 1]) << 8); };
        const auto u32 = [&](std::size_t at) { return u16(at) | (u16(at + 2) << 16); };
        if (extension == ".bsp")
        {
            if (read < 168 || !head.starts_with("RBSP") || u32(4) != 1)
                return false;
            for (std::size_t i = 0; i < 20; ++i)
            {
                const auto offset = u32(8 + i * 8), length = u32(12 + i * 8);
                if (offset > stream.Size() || length > stream.Size() - offset || (length != 0 && offset < 168))
                    return false;
            }
            return true;
        }
        if (extension == ".sbm" || extension == ".sam")
            return read >= 64 && head.starts_with(extension == ".sbm" ? "SBM " : "SAM ") && u32(4) == 1;
        if (extension == ".pth")
            return read >= 127 && u32(0) == 3 && u32(4) == 4 && head.substr(8, 4) == std::string_view("SIN\0", 4) &&
                   head.find("Sin Archive Version 2") != std::string_view::npos && head.find("PathSearch") != std::string_view::npos;
        if (extension == ".pal")
        {
            if (stream.Size() != 0x24300 || read < 256)
                return false;
            for (unsigned i = 1; i < 256; ++i)
                if (bytes[i] != i)
                    return false;
            return true;
        }
        if (extension == ".tga" || extension == ".med")
            return read >= 18 && bytes[1] <= 1 && (bytes[2] == 1 || bytes[2] == 2 || bytes[2] == 3 ||
                   bytes[2] == 9 || bytes[2] == 10 || bytes[2] == 11) && u16(12) != 0 && u16(14) != 0 &&
                   (bytes[16] == 8 || bytes[16] == 15 || bytes[16] == 16 || bytes[16] == 24 || bytes[16] == 32);
        if (extension == ".png")
            return head.starts_with("\x89PNG\r\n\x1a\n");
        if (extension == ".gif")
            return head.starts_with("GIF87a") || head.starts_with("GIF89a");
        if (extension == ".jpeg" || extension == ".jpg")
            return head.starts_with("\xff\xd8\xff");
        if (extension == ".dds")
            return read >= 128 && head.starts_with("DDS ") && u32(4) == 124;
        if (extension == ".wav" || extension == ".aif" || extension == ".aiff")
            return read >= 12 && ((head.starts_with("RIFF") && head.substr(8, 4) == "WAVE") ||
                (head.starts_with("FORM") && (head.substr(8, 4) == "AIFF" || head.substr(8, 4) == "AIFC")));
        if (extension == ".obj" || extension == ".gltf")
        {
            const auto first = head.find_first_not_of(" \t\r\n");
            if (first == std::string_view::npos)
                return false;
            if (extension == ".gltf")
                return head[first] == '{' && head.find("\"asset\"") != std::string_view::npos;
            return head.find("v ") != std::string_view::npos &&
                   std::ranges::all_of(head, [](unsigned char c) { return c >= 32 || c == '\t' || c == '\r' || c == '\n'; });
        }
        return false;
    }

    void Parse() override
    {
        _formatId = "SINGLEASSET";
        _dirSeparator = "";
        Add(FileNameOf(_stream->Path()), 0, _stream->Size());
    }
};
} // namespace

void RegisterSingleAsset()
{
    Register<SingleAssetArchive>("*.BSP;*.SBM;*.SAM;*.PTH;*.PAL;*.TGA;*.MED;*.PNG;*.GIF;*.JPEG;*.JPG;*.DDS;*.WAV;*.AIF;*.AIFF;*.OBJ;*.GLTF",
                                 "Standalone images, models, audio and SiN resources");
}
} // namespace Dud
