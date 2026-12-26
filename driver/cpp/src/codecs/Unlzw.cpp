// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

// See Unlzw.h for the format.
#include "codecs/Unlzw.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace Dud
{
namespace
{
constexpr uint32_t ClearCode = 256;
constexpr uint32_t FirstEntry = 257;
constexpr unsigned FirstWidth = 9;
constexpr unsigned LargestWidth = 32; // of this reader: it would take a stream of gigabytes to need more

/// Codes of a variable number of bits, from the least significant one.
class CodeReader
{
  public:
    CodeReader(const uint8_t *data, size_t size) : _data(data), _size(size)
    {
    }

    /// False at the end of the data. The bits that a last code lacks are 0.
    auto Read(unsigned width, uint32_t &code) -> bool
    {
        while (_count < width && _next < _size)
        {
            _bits |= static_cast<uint64_t>(_data[_next++]) << _count;
            _count += 8;
        }
        if (_count == 0)
            return false;
        code = static_cast<uint32_t>(_bits & ((uint64_t{1} << width) - 1));
        _bits >>= width;
        _count -= std::min(_count, width);
        return true;
    }

    void SkipToByte()
    {
        _bits >>= _count % 8;
        _count -= _count % 8;
    }

  private:
    const uint8_t *_data;
    size_t _size;
    size_t _next = 0;
    uint64_t _bits = 0;
    unsigned _count = 0; // valid bits in _bits
};

/// A string of the dictionary: all of them are parts of the output.
struct Slice
{
    size_t Start;
    size_t Length;
};
} // namespace

auto UnlzwDecode(const uint8_t *in, size_t inSize, uint8_t *out, size_t outSize) -> size_t
{
    CodeReader reader(in, inSize);
    std::vector<Slice> entries;
    unsigned width = FirstWidth;
    Slice previous{0, 0}; // the string of the last code, of length 0 when there is none to extend
    size_t written = 0;
    uint32_t code = 0;
    while (written < outSize && reader.Read(width, code))
    {
        if (code == ClearCode)
        {
            entries.clear();
            width = FirstWidth;
            previous.Length = 0;
            reader.SkipToByte();
            continue;
        }

        // The last string and the byte that follows it in the output, which is the first one of this code: written below, and
        // before it is read when the code is this same entry, as the copy goes forward.
        if (previous.Length != 0)
            entries.push_back({previous.Start, previous.Length + 1});

        const Slice current{written, 1};
        if (code < ClearCode)
        {
            out[written++] = static_cast<uint8_t>(code);
            previous = current;
        }
        else
        {
            const size_t index = code - FirstEntry;
            if (index >= entries.size())
                break; // not in the dictionary: the data is damaged
            const Slice source = entries[index];
            const size_t length = std::min(source.Length, outSize - written);
            if (source.Start + length <= written)
                std::memcpy(out + written, out + source.Start, length);
            else // the source overlaps the destination and is repeated in it
                for (size_t i = 0; i < length; ++i)
                    out[written + i] = out[source.Start + i];
            written += length;
            previous = {current.Start, length};
        }

        const uint64_t nextEntry = FirstEntry + static_cast<uint64_t>(entries.size());
        if (width < LargestWidth && ((nextEntry + 1) >> width) != 0)
            ++width;
    }
    return written;
}
} // namespace Dud
