// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "PathUtil.h"
#include "Registry.h"
#include "codecs/LegacyScriptText.h"

#include <algorithm>
#include <array>

namespace Dud
{
namespace
{
constexpr auto TextMasks = "*.TXT;*.BAT;*.ERR;*.RST;*.SND";
constexpr auto StructuredMasks = "*.JSON;*.XML;*.YAML;*.YML";
constexpr auto DiskMasks = "*.1;*.2";
constexpr auto ScriptMasks = "*.DEF;*.SCR;*.MNU;*.MN1;*.HDH;*.HDL;*.IMH;*.IML;*.MSF;*.MUS;*.CFG;*.LST;*.SED;*.MAP;*.PRT;*.BAK;*.TMP;*.SAV;*.DEN;*.SPR;"
    "*.000;*.001;*.002;*.003;*.004;*.005;*.006;*.007;*.008;*.009;*.010;*.011;*.012;*.013;*.014;*.015;*.016;*.017;*.018;*.019;*.020;*.021;*.022;*.023;*.024;"
    "*.030;*.031;*.032;*.033;*.034;*.001A;*.006A;*.E31;*.E32;*.E33;*.E34;*.1A2A;*.1A2B;*.1B2A;*.1B2B";

class PlainTextArchive : public Archive
{
  public:
    static auto RequiresExtension() -> bool { return false; }

    static auto Check(Reader &file) -> bool
    {
        if (ExtensionMatches(DiskMasks, file.Path()))
        {
            // Silver's two disc markers contain just the ASCII sentinel and CRLF.
            file.Seek(0);
            return file.Size() == 3 && StartsWith(file, "!\r\n");
        }
        const bool extensionless = ExtensionMatches("*", file.Path());
        const bool structured = ExtensionMatches(StructuredMasks, file.Path());
        const auto extension = ToLower(ExtensionOf(file.Path()));
        const bool script = !extension.empty() && IsLegacyScriptExtension(std::string_view(extension).substr(1));
        if ((!script && !structured && !extensionless && !ExtensionMatches(TextMasks, file.Path())) || file.Size() == 0)
            return false;

        file.Seek(0);
        if (structured && file.Size() >= 2 && file.Size() % 2 == 0 &&
            (StartsWith(file, "\xFF\xFE") || StartsWith(file, "\xFE\xFF")))
            return true;
        file.Seek(0);
        std::array<uint8_t, 4096> buffer;
        bool multiline = false, ended = false;
        while (file.Pos() < file.Size())
        {
            const auto size = static_cast<size_t>(std::min<int64_t>(buffer.size(), file.Size() - file.Pos()));
            file.ReadBuffer(buffer.data(), size);
            for (size_t i = 0; i < size; ++i)
            {
                const auto c = buffer[i];
                if (script && c == 0x1A) // the end of the text for DOS: nothing follows but more of them
                {
                    ended = true;
                    continue;
                }
                if (ended)
                    return false;
                if (!(script ? IsLegacyScriptTextByte(c) : ((c >= 32 && c < 127) || (structured && c >= 128) || c == '\t' || c == '\r' || c == '\n')))
                    return false;
                multiline |= c == '\n';
            }
        }
        return !extensionless || multiline;
    }

    void Parse() override
    {
        _formatId = "PLAINTEXT";
        _dirSeparator = "";
        Add(FileNameOf(_stream->Path()), 0, _stream->Size());
    }
};
} // namespace

void RegisterPlainText()
{
    Register<PlainTextArchive>(std::string("*.TXT;*.BAT;*.ERR;*.RST;*.SND;*.1;*.2;*.JSON;*.XML;*.YAML;*.YML;") + ScriptMasks,
                               "Plain text (*.TXT, *.BAT, *.ERR, *.RST, *.SND, *.1, *.2, *.JSON, *.XML, *.YAML, *.YML)");
}
} // namespace Dud
