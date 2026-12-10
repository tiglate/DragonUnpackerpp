// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "PathUtil.h"
#include "Registry.h"
#include "codecs/MilesPlugin.h"

#include <vector>

namespace Dud
{
namespace
{
class MilesPluginArchive : public Archive
{
  public:
    static auto RequiresExtension() -> bool
    {
        return true;
    }

    static auto Check(Reader &stream) -> bool
    {
        if (stream.Size() < 0x40 || stream.Size() > static_cast<int64_t>(MilesPluginMaxBytes))
            return false;
        std::vector<std::byte> bytes(static_cast<std::size_t>(stream.Size()));
        stream.Seek(0);
        stream.ReadBuffer(bytes.data(), bytes.size());
        return ProbeMilesPlugin(bytes, stream.Path()).has_value();
    }

    void Parse() override
    {
        if (_stream->Size() < 0x40 || _stream->Size() > static_cast<int64_t>(MilesPluginMaxBytes))
            Fail(DUDI7_ERR_NOTFORMAT, "Invalid Miles Sound System plugin size");
        std::vector<std::byte> bytes(static_cast<std::size_t>(_stream->Size()));
        _stream->Seek(0);
        _stream->ReadBuffer(bytes.data(), bytes.size());
        auto report = DescribeMilesPlugin(bytes);
        if (!report)
            Fail(DUDI7_ERR_NOTFORMAT, "Invalid Miles Sound System RIB plugin");
        _report = std::move(*report);
        _formatId = "MILESRIB";
        _dirSeparator = "/";
        _extractInternal = true;
        Add("plugin.json", 0, static_cast<int64_t>(_report.size()));
        Add("source/" + FileNameOf(_stream->Path()), 0, _stream->Size());
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        if (index == 0)
            return ExtractBytes(_report.data(), static_cast<int64_t>(_report.size()), sink);
        return Archive::Extract(index, sink);
    }

  private:
    std::string _report;
};
} // namespace

void RegisterMilesPlugin()
{
    Register<MilesPluginArchive>("*.FLT;*.ASI;*.M3D", "Miles Sound System plugins (*.FLT;*.ASI;*.M3D)");
}
} // namespace Dud
