// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Registry.h"
#include "codecs/GltfWriter.h"

#include <cmath>

namespace Dud
{
namespace
{
void Require(bool valid)
{
    if (!valid)
        throw Error(DUDI7_ERR_NOTFORMAT, "Invalid Silver GBL template data");
}

class SilverGblArchive : public Archive
{
  public:
    static auto RequiresExtension() -> bool { return true; }

    static auto Check(Reader &file) -> bool
    {
        if (file.Size() < 4 || file.Size() > 16 * 1024 * 1024)
            return false;
        file.Seek(0);
        const auto templates = file.U32();
        return templates <= (file.Size() - 4) / 12;
    }

    void Parse() override
    {
        Require(Check(*_stream));
        _stream->Seek(0);
        const auto templates = _stream->U32();
        // load_global_template_file (0x4d6360) replaces these slots with
        // pointers to the templates, which follow in table order.
        const int64_t start = 4 + 4LL * templates;
        _stream->Seek(start);
        _summary = "Silver global character templates\n\nTemplates\t" + std::to_string(templates) +
                   "\n\nTemplate index\tStored ID\tNodes\tFile offset\n";
        _positions = "template_index,template_id,node,x,y,z\n";
        for (uint32_t index = 0; index < templates; ++index)
        {
            const auto offset = _stream->Pos();
            Require(_stream->Size() - offset >= 8);
            const auto id = _stream->U32();
            const auto nodes = _stream->U32();
            Require(nodes <= (_stream->Size() - _stream->Pos()) / 12);
            _summary += std::to_string(index) + '\t' + std::to_string(id) + '\t' +
                        std::to_string(nodes) + '\t' + std::to_string(offset) + '\n';
            const auto prefix = std::to_string(index) + ',' + std::to_string(id) + ',';
            // 0x4d5ed0 subtracts these XYZ reference positions from the live node positions.
            for (uint32_t node = 0; node < nodes; ++node)
            {
                _positions += prefix + std::to_string(node);
                for (int axis = 0; axis < 3; ++axis)
                {
                    const auto coordinate = std::bit_cast<float>(_stream->U32());
                    Require(std::isfinite(coordinate));
                    _positions += ',' + GltfWriter::Num(coordinate);
                }
                _positions += '\n';
            }
        }
        Require(_stream->Pos() == _stream->Size());

        _formatId = "SILVERGBL";
        _dirSeparator = "";
        _extractInternal = true;
        Add("templates.txt", 0, _summary.size());
        Add("positions.csv", 0, _positions.size());
        Add("header.bin", 0, start, 1);
        Add("templates.bin", start, _stream->Size() - start, 2);
    }

    auto Extract(int64_t index, const Sink &sink) -> int32_t override
    {
        if (index == 0)
            return ExtractBytes(_summary.data(), _summary.size(), sink);
        if (index == 1)
            return ExtractBytes(_positions.data(), _positions.size(), sink);
        return Archive::Extract(index, sink);
    }

  private:
    std::string _summary;
    std::string _positions;
};
} // namespace

void RegisterSilverGbl()
{
    Register<SilverGblArchive>("*.GBL", "Silver global character templates (*.GBL)");
}
} // namespace Dud
