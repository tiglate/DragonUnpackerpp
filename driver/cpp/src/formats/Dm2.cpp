// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "PathUtil.h"
#include "Registry.h"
#include "codecs/Dm2Demo.h"
#include "codecs/Dm2State.h"

#include <algorithm>
#include <array>

namespace Dud
{
namespace
{
class DemoArchive : public Archive
{
  public:
    static auto RequiresExtension() -> bool { return true; }

    static auto Check(Reader &stream) -> bool
    {
        std::array<std::byte, Dm2ProbeBytes> head{};
        stream.Seek(0);
        const auto read = stream.Read(head.data(), head.size());
        return ProbeDm2(std::span(head).first(read), static_cast<std::uint64_t>(stream.Size())).has_value();
    }

    void Parse() override
    {
        const auto length = static_cast<std::size_t>(std::min<int64_t>(_stream->Size(), Dm2ReportBytes));
        std::vector<std::byte> bytes(length);
        _stream->Seek(0);
        _stream->ReadBuffer(bytes.data(), bytes.size());
        // the frames are decoded for SiN; the demos of Quake II (protocol 34) have the report of their packets only
        const bool sin = ProbeDm2(bytes, static_cast<std::uint64_t>(_stream->Size())) == 4;
        if (sin)
            _state = DecodeSinDemo(bytes);
        auto report = DescribeDm2(bytes, static_cast<std::uint64_t>(_stream->Size()), _state.Summary);
        if (!report)
            Fail(DUDI7_ERR_NOTFORMAT, "Invalid or unsupported DM2 server header");
        _report = std::move(*report);
        _formatId = "DM2";
        _dirSeparator = "/";
        _extractInternal = true;
        Add("demo.json", 0, static_cast<int64_t>(_report.size()));
        if (sin)
        {
            Add("player.csv", 0, static_cast<int64_t>(_state.Player.size()));
            Add("entities.csv", 0, static_cast<int64_t>(_state.Entities.size()));
            Add("events.json", 0, static_cast<int64_t>(_state.Events.size()));
        }
        Add("source/" + FileNameOf(_stream->Path()), 0, _stream->Size());
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        const std::array<const std::string *, 4> texts{&_report, &_state.Player, &_state.Entities, &_state.Events};
        if (index >= 0 && index < Count() - 1)
        {
            const auto &text = *texts[static_cast<std::size_t>(index)];
            return ExtractBytes(text.data(), static_cast<int64_t>(text.size()), sink);
        }
        return Archive::Extract(index, sink);
    }

  private:
    std::string _report;
    Dm2State _state;
};
} // namespace

void RegisterDm2()
{
    Register<DemoArchive>("*.DM2", "SiN and Quake II demo recordings (*.DM2)");
}
} // namespace Dud
